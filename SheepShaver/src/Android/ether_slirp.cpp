/*
 *  ether_slirp.cpp - Ethernet device driver, Android implementation (slirp NAT)
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
 *  Android port (C) 2025 the macemu Android port contributors
 *
 *  Ports the slirp user-mode networking backend from the Unix port
 *  (ether_unix.cpp): packets sent by MacOS are written into a pipe, a
 *  reception thread feeds them to slirp, which NATs them through the
 *  host (Android) sockets; packets from the internet come back through
 *  slirp_output() into the receive pipe and on to the Mac via the
 *  Ethernet interrupt. The Mac gets its address (10.0.2.15) via BOOTP,
 *  just like the desktop port.
 *
 *  This program is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License as
 *  published by the Free Software Foundation; either version 2 of the
 *  License, or (at your option) any later version.
 */

#include "sysdeps.h"

#include <pthread.h>
#include <semaphore.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <map>

#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "prefs.h"
#include "user_strings.h"
#include "ether.h"
#include "ether_defs.h"
#include "android_glue.h"

extern "C" {
#include "libslirp.h"
}

#ifndef NO_STD_NAMESPACE
using std::map;
#endif

#define DEBUG 0
#include "debug.h"

// From the Android glue: override the DNS server slirp forwards to
// (there is no /etc/resolv.conf to parse on Android)
extern "C" int slirp_set_dns(const char *ip);
static bool slirp_dns_set(void)
{
        // dns_addr is exported by slirp.c; if it is zero no server was
        // injected yet
        extern struct in_addr dns_addr;
        return dns_addr.s_addr != 0;
}

// Global variables
static pthread_t ether_thread;                      // Packet reception thread
static bool thread_active = false;                  // Flag: thread installed
static sem_t int_ack;                               // Interrupt acknowledge semaphore
static pthread_t slirp_thread;                      // Slirp reception thread
static bool slirp_thread_active = false;            // Flag: slirp thread installed
static int fd = -1;                                 // fd of slirp output pipe (Mac <- net)
static int slirp_output_fd = -1;                    // fd of slirp output pipe (net -> Mac)
static int slirp_input_fds[2] = { -1, -1 };         // fds of slirp input pipe (Mac -> net)
static bool net_open = false;                       // Flag: initialization succeeded
static uint8 ether_addr[6];                         // Our Ethernet address

// Attached network protocols, maps protocol type to MacOS handler address
static map<uint16, uint32> net_protocols;

// Prototypes
static void *receive_func(void *arg);
static void *slirp_receive_func(void *arg);
static int16 ether_do_add_multicast(uint8 *addr);
static int16 ether_do_del_multicast(uint8 *addr);
static int16 ether_do_write(uint32 arg);
static void ether_do_interrupt(void);

/*
 *  Start packet reception threads
 */

static bool start_threads(void)
{
        if (sem_init(&int_ack, 0, 0) < 0) {
                printf("WARNING: Cannot init semaphore\n");
                return false;
        }

        thread_active = (pthread_create(&ether_thread, NULL, receive_func, NULL) == 0);
        if (!thread_active) {
                printf("WARNING: Cannot start Ethernet thread\n");
                sem_destroy(&int_ack);
                return false;
        }
        slirp_thread_active = (pthread_create(&slirp_thread, NULL, slirp_receive_func, NULL) == 0);
        if (!slirp_thread_active) {
                printf("WARNING: Cannot start slirp reception thread\n");
                // bionic has no pthread_cancel; the ether thread is shut
                // down through the pipe like in stop_threads()
                if (slirp_input_fds[0] >= 0) {
                        close(slirp_input_fds[0]);
                        slirp_input_fds[0] = -1;
                }
                if (slirp_input_fds[1] >= 0) {
                        close(slirp_input_fds[1]);
                        slirp_input_fds[1] = -1;
                }
                pthread_join(ether_thread, NULL);
                thread_active = false;
                sem_destroy(&int_ack);
                return false;
        }
        return true;
}

/*
 *  Stop packet reception threads
 */

static void stop_threads(void)
{
        // Closing the pipe fds makes both threads' select()/read() fail
        // and exit their loops (bionic has no pthread_cancel)
        if (slirp_input_fds[0] >= 0) {
                close(slirp_input_fds[0]);
                slirp_input_fds[0] = -1;
        }
        if (slirp_input_fds[1] >= 0) {
                close(slirp_input_fds[1]);
                slirp_input_fds[1] = -1;
        }
        if (slirp_thread_active) {
                pthread_join(slirp_thread, NULL);
                slirp_thread_active = false;
        }
        if (thread_active) {
                pthread_join(ether_thread, NULL);
                thread_active = false;
        }
        sem_destroy(&int_ack);
}

/*
 *  Initialize ethernet
 */

static bool ether_init(void)
{
        int fds[2];

        // Initialize slirp
        if (slirp_init() < 0) {
                printf("WARNING: Cannot initialize slirp\n");
                return false;
        }

        // The DNS server comes from the Java side (Android has no
        // /etc/resolv.conf); injected before EtherInit via JNI. If none
        // was set, fall back to a public resolver so name lookup still
        // works (slirp refuses to start without a DNS address).
        if (!slirp_dns_set())
                slirp_set_dns("8.8.8.8");
        // Open slirp output pipe (packets from the net to the Mac)
        if (pipe(fds) < 0)
                return false;
        fd = fds[0];
        slirp_output_fd = fds[1];

        // Open slirp input pipe (packets from the Mac to the net)
        if (pipe(slirp_input_fds) < 0) {
                close(fd); fd = -1;
                close(slirp_output_fd); slirp_output_fd = -1;
                return false;
        }

        // Make the output pipe large so bursts of packets don't stall
#ifdef F_SETPIPE_SZ
        fcntl(slirp_output_fd, F_SETPIPE_SZ, 64 * 1024);
#endif

        // Fixed Ethernet address for the slirp network
        ether_addr[0] = 0x52;
        ether_addr[1] = 0x54;
        ether_addr[2] = 0x00;
        ether_addr[3] = 0x12;
        ether_addr[4] = 0x34;
        ether_addr[5] = 0x56;
        D(bug("Ethernet address %02x %02x %02x %02x %02x %02x\n",
                ether_addr[0], ether_addr[1], ether_addr[2],
                ether_addr[3], ether_addr[4], ether_addr[5]));

        // Start packet reception threads
        if (!start_threads())
                goto open_error;

        printf("Using slirp user-mode networking (NAT)\n");
        android_bootlog("ethernet: slirp NAT started");
        return true;

open_error:
        stop_threads();
        if (fd >= 0) { close(fd); fd = -1; }
        if (slirp_output_fd >= 0) { close(slirp_output_fd); slirp_output_fd = -1; }
        if (slirp_input_fds[0] >= 0) { close(slirp_input_fds[0]); slirp_input_fds[0] = -1; }
        if (slirp_input_fds[1] >= 0) { close(slirp_input_fds[1]); slirp_input_fds[1] = -1; }
        return false;
}

/*
 *  Deinitialization
 */

static void ether_exit(void)
{
        stop_threads();
        if (fd >= 0) { close(fd); fd = -1; }
        if (slirp_output_fd >= 0) { close(slirp_output_fd); slirp_output_fd = -1; }
        if (slirp_input_fds[0] >= 0) { close(slirp_input_fds[0]); slirp_input_fds[0] = -1; }
        if (slirp_input_fds[1] >= 0) { close(slirp_input_fds[1]); slirp_input_fds[1] = -1; }
}

/*
 *  Glue to the SheepShaver ethernet driver (from ether_unix.cpp)
 */

// Error codes
enum {
        eMultiErr               = -91,
        eLenErr                 = -92,
        lapProtErr              = -94,
        excessCollsns   = -95
};

// Initialize ethernet
void EtherInit(void)
{
        net_open = false;

        // Do nothing if the user disabled the network
        if (PrefsFindBool("nonet"))
                return;

        net_open = ether_init();
        if (!net_open)
                D(bug("WARNING: Cannot open slirp network emulation\n"));
}

// Exit ethernet
void EtherExit(void)
{
        ether_exit();
        net_open = false;
}

// Get ethernet hardware address
void AO_get_ethernet_address(uint32 arg)
{
        uint8 *addr = Mac2HostAddr(arg);
        if (net_open)
                OTCopy48BitAddress(ether_addr, addr);
        else {
                addr[0] = 0x12;
                addr[1] = 0x34;
                addr[2] = 0x56;
                addr[3] = 0x78;
                addr[4] = 0x9a;
                addr[5] = 0xbc;
        }
        D(bug("AO_get_ethernet_address: got address %02x%02x%02x%02x%02x%02x\n", addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]));
}

// Add multicast address
void AO_enable_multicast(uint32 addr)
{
        // slirp handles multicast/broadcast internally
}

// Disable multicast address
void AO_disable_multicast(uint32 addr)
{
        // slirp handles multicast/broadcast internally
}

// Transmit one packet
void AO_transmit_packet(uint32 mp)
{
        if (net_open) {
                switch (ether_do_write(mp)) {
                case noErr:
                        break;
                case excessCollsns:
                        break;
                }
        }
}

// Copy packet data from message block to linear buffer
static inline int ether_arg_to_buffer(uint32 mp, uint8 *p)
{
        return ether_msgb_to_buffer(mp, p);
}

// Ethernet interrupt
void EtherIRQ(void)
{
        D(bug("EtherIRQ\n"));

        OTEnterInterrupt();
        ether_do_interrupt();
        OTLeaveInterrupt();

        // Acknowledge interrupt to reception thread
        D(bug(" EtherIRQ done\n"));
        sem_post(&int_ack);
}

/*
 *  Packet reception (from ether_unix.cpp, slirp case)
 */

static void *receive_func(void *arg)
{
        for (;;) {
                // Wait for packets to arrive from slirp
                fd_set rfds;
                FD_ZERO(&rfds);
                if (fd < 0)
                        break;
                FD_SET(fd, &rfds);
                struct timeval tv = { 0, 20000 };   // wake up regularly so we notice a closed pipe
                int res = select(fd + 1, &rfds, NULL, NULL, &tv);
                if (res == 0 || (res == -1 && errno == EINTR))
                        continue;
                if (res < 0)
                        break;
                if (!FD_ISSET(fd, &rfds))
                        continue;

                if (ether_driver_opened) {
                        // Trigger Ethernet interrupt
                        D(bug(" packet received, triggering Ethernet interrupt\n"));
                        SetInterruptFlag(INTFLAG_ETHER);
                        TriggerInterrupt();

                        // Wait for interrupt acknowledge by EtherInterrupt()
                        sem_wait(&int_ack);
                } else
                        usleep(20000);
        }
        return NULL;
}

/*
 *  Ethernet interrupt - activate deferred tasks to call IODone or protocol handlers
 */

static void ether_do_interrupt(void)
{
        // Call protocol handler for received packets
        EthernetPacket ether_packet;
        uint32 packet = ether_packet.addr();
        ssize_t length;

        if (fd < 0)
                return;
        for (;;) {
                // Read packets from the slirp output pipe (as long as they last)
                length = read(fd, Mac2HostAddr(packet), 1514);
                if (length < 14)
                        break;

                // Dispatch packet
                ether_dispatch_packet(packet, length);
        }
}

/*
 *  Add multicast address (not needed for slirp)
 */

static int16 ether_do_add_multicast(uint8 *addr)
{
        return noErr;
}

static int16 ether_do_del_multicast(uint8 *addr)
{
        return noErr;
}

/*
 *  Transmit raw ethernet packet
 */

static int16 ether_do_write(uint32 arg)
{
        // Copy packet to buffer
        uint8 packet[1516], *p = packet;
        int len = 0;
        len += ether_arg_to_buffer(arg, p);

#if MONITOR
        bug("Sending Ethernet packet:\n");
        for (int i=0; i<len; i++)
                bug("%02x ", packet[i]);
        bug("\n");
#endif

        // Hand packet to slirp (length-prefixed)
        const int slirp_input_fd = slirp_input_fds[1];
        if (slirp_input_fd < 0)
                return excessCollsns;
        if (write(slirp_input_fd, &len, sizeof(len)) < 0 ||
                write(slirp_input_fd, packet, len) < 0)
                return excessCollsns;
        return noErr;
}

/*
 *  SLIRP output glue (called by slirp with packets for the Mac)
 */

extern "C" int slirp_can_output(void)
{
        return 1;
}

extern "C" void slirp_output(const uint8 *packet, int len)
{
        // Packets are written to a pipe and read by the emulation during
        // the Ethernet interrupt, so don't write if the pipe is gone
        if (slirp_output_fd >= 0)
                write(slirp_output_fd, packet, len);
}

/*
 *  Slirp reception thread (from ether_unix.cpp)
 */

extern "C" void *slirp_receive_func(void *arg)
{
        for (;;) {
                // Wait for packets to arrive
                fd_set rfds, wfds, xfds;
                int nfds;
                struct timeval tv;

                // ... in the input queue (packets from the Mac)
                FD_ZERO(&rfds);
                if (slirp_input_fds[0] < 0)
                        break;
                FD_SET(slirp_input_fds[0], &rfds);
                tv.tv_sec = 0;
                tv.tv_usec = 0;
                if (select(slirp_input_fds[0] + 1, &rfds, NULL, NULL, &tv) > 0) {
                        int len;
                        if (read(slirp_input_fds[0], &len, sizeof(len)) != sizeof(len))
                                break;
                        if (len < 0 || len > 1516)
                                break;
                        uint8 packet[1516];
                        ssize_t got = 0;
                        while (got < len) {
                                ssize_t n = read(slirp_input_fds[0], packet + got, len - got);
                                if (n <= 0)
                                        goto done;
                                got += n;
                        }
                        slirp_input(packet, len);
                }

                // ... in the output queue (internet sockets)
                nfds = -1;
                FD_ZERO(&rfds);
                FD_ZERO(&wfds);
                FD_ZERO(&xfds);
                int timeout = slirp_select_fill(&nfds, &rfds, &wfds, &xfds);
                tv.tv_sec = 0;
                tv.tv_usec = timeout > 0 ? timeout : 10000;
                if (select(nfds + 1, &rfds, &wfds, &xfds, &tv) >= 0)
                        slirp_select_poll(&rfds, &wfds, &xfds);
        }
done:
        return NULL;
}
