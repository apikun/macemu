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
static pthread_t slirp_thread;                      // Slirp reception thread
static bool slirp_thread_active = false;            // Flag: slirp thread installed
static int fd = -1;                                 // fd of slirp output pipe (Mac <- net)
static int slirp_output_fd = -1;                    // fd of slirp output pipe (net -> Mac)
static int slirp_input_fds[2] = { -1, -1 };         // fds of slirp input pipe (Mac -> net)
static bool net_open = false;                       // Flag: initialization succeeded
static uint8 ether_addr[6];                         // Our Ethernet address

// Interrupt acknowledge: pthread condvar instead of a POSIX semaphore
// (SheepShaver's Unix/semaphore.h compat header shadows <semaphore.h>
// and its userspace fallback has no sem_timedwait; bionic has perfectly
// good semaphores but we cannot reach them through sysdeps.h)
static pthread_mutex_t int_ack_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t int_ack_cond = PTHREAD_COND_INITIALIZER;
static bool int_ack_valid = false;
static uint32 int_ack_seq = 0;                      // incremented by every EtherIRQ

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
        pthread_condattr_t condattr;
        pthread_condattr_init(&condattr);
        pthread_condattr_setclock(&condattr, CLOCK_MONOTONIC);
        if (pthread_cond_init(&int_ack_cond, &condattr) != 0) {
                pthread_condattr_destroy(&condattr);
                printf("WARNING: Cannot init interrupt ack condvar\n");
                return false;
        }
        pthread_condattr_destroy(&condattr);
        int_ack_valid = true;
        int_ack_seq = 0;

        thread_active = (pthread_create(&ether_thread, NULL, receive_func, NULL) == 0);
        if (!thread_active) {
                printf("WARNING: Cannot start Ethernet thread\n");
                int_ack_valid = false;
                pthread_cond_destroy(&int_ack_cond);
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
                int_ack_valid = false;
                pthread_cond_destroy(&int_ack_cond);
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
        if (int_ack_valid) {
                int_ack_valid = false;
                pthread_cond_destroy(&int_ack_cond);
        }
}

/*
 *  Initialize ethernet
 */

static bool ether_init(void)
{
        int fds[2];

        // Don't raise SIGPIPE: slirp writes to sockets the guest just
        // closed (browsers do that constantly) and the default action -
        // killing the whole app - must never happen. Same as ether_unix.cpp.
        struct sigaction sa;
        if (sigaction(SIGPIPE, NULL, &sa) == 0) {
                if (sa.sa_handler == SIG_DFL || sa.sa_handler == SIG_IGN) {
                        sigfillset(&sa.sa_mask);
                        sa.sa_flags = 0;
                        sa.sa_handler = SIG_IGN;
                        sigaction(SIGPIPE, &sa, NULL);
                }
        }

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

        // Both pipes must be non-blocking: a blocking write on a full pipe
        // deadlocks (emulator thread writing tx vs slirp thread writing rx,
        // each waiting for the other's consumer). On EAGAIN we drop the
        // packet instead - TCP retransmits, and this is exactly how QEMU
        // handles slirp backpressure.
        int ofl = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, ofl | O_NONBLOCK);
        ofl = fcntl(slirp_output_fd, F_GETFL, 0);
        fcntl(slirp_output_fd, F_SETFL, ofl | O_NONBLOCK);
        ofl = fcntl(slirp_input_fds[0], F_GETFL, 0);
        fcntl(slirp_input_fds[0], F_SETFL, ofl | O_NONBLOCK);
        ofl = fcntl(slirp_input_fds[1], F_GETFL, 0);
        fcntl(slirp_input_fds[1], F_SETFL, ofl | O_NONBLOCK);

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
                        num_tx_packets++;
                        break;
                case excessCollsns:
                        num_tx_buffer_full++;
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
        if (int_ack_valid) {
                pthread_mutex_lock(&int_ack_lock);
                int_ack_seq++;
                pthread_cond_signal(&int_ack_cond);
                pthread_mutex_unlock(&int_ack_lock);
        }
}

// Read the network statistics for the Settings screen (packets since boot)
extern "C" void android_net_stats(int *rx, int *tx, int *dropped)
{
        *rx = num_rx_packets;
        *tx = num_tx_packets + num_tx_buffer_full;      // sent + dropped-on-full
        *dropped = num_rx_dropped;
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

                        // Wait for interrupt acknowledge by EtherInterrupt(),
                        // but never forever: if the emulator is shutting
                        // down (or wedged) an ack may never come, and
                        // blocking here would hang EtherExit() on join().
                        if (int_ack_valid) {
                                struct timespec deadline;
                                clock_gettime(CLOCK_MONOTONIC, &deadline);
                                deadline.tv_sec += 2;
                                pthread_mutex_lock(&int_ack_lock);
                                uint32 want = int_ack_seq + 1;
                                while (int_ack_seq < want) {
                                        if (pthread_cond_timedwait(&int_ack_cond, &int_ack_lock, &deadline) == ETIMEDOUT)
                                                break;
                                }
                                pthread_mutex_unlock(&int_ack_lock);
                        }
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
        // Call protocol handler for received packets. The pipe carries
        // length-framed packets (see slirp_output): read whole frames and
        // dispatch until the burst is drained (EAGAIN) or the pipe is
        // gone. Partial frames only occur when the writer died mid-frame
        // and are held over for the next interrupt.
        EthernetPacket ether_packet;
        uint32 packet = ether_packet.addr();
        static uint8 framebuf[4 + 1514];
        static size_t framehave = 0;

        if (fd < 0)
                return;
        for (;;) {
                // Top up the frame buffer
                ssize_t n = read(fd, framebuf + framehave, sizeof(framebuf) - framehave);
                if (n > 0) {
                        framehave += n;
                } else if (n < 0 && errno == EINTR) {
                        continue;
                } else if (n < 0 && errno == EAGAIN) {
                        break;          // burst drained
                } else {
                        return;         // pipe closed or worse: stop
                }

                // Dispatch as many whole frames as are buffered
                for (;;) {
                        if (framehave < 4)
                                break;
                        uint32 flen;
                        memcpy(&flen, framebuf, sizeof(flen));
                        if (flen < 14 || flen > 1514) {
                                // Bogus frame: drop everything buffered -
                                // only possible after a writer-side bug
                                framehave = 0;
                                break;
                        }
                        if (framehave < 4 + flen)
                                break;  // wait for the rest of the frame
                        num_rx_packets++;
                        ether_dispatch_packet(packet, flen);
                        memmove(framebuf, framebuf + 4 + flen, framehave - 4 - flen);
                        framehave -= 4 + flen;
                }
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

        // Hand packet to slirp (length-prefixed). Single atomic write:
        // non-blocking pipe writes up to PIPE_BUF are all-or-nothing, so
        // the framing (4-byte length + packet) can never be torn by an
        // EAGAIN halfway through. On a full pipe we drop the packet
        // (excessCollsns) rather than stall the emulator; the Mac's TCP
        // retransmits.
        static_assert(sizeof(int) + 1516 <= 4096, "frame must stay under PIPE_BUF");
        uint8 frame[sizeof(int) + 1516];
        memcpy(frame, &len, sizeof(len));
        memcpy(frame + sizeof(len), packet, len);
        const int slirp_input_fd = slirp_input_fds[1];
        if (slirp_input_fd < 0)
                return excessCollsns;
        if (write(slirp_input_fd, frame, sizeof(len) + len) < 0)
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
        // the Ethernet interrupt. Frames are length-prefixed and written
        // in one atomic write (<= PIPE_BUF): pipes are byte streams, so
        // unframed packets could be read merged or torn when several are
        // buffered - exactly what a browser page load produces.
        // Non-blocking: dropping a frame here backpressures TCP (the
        // sender retransmits) instead of wedging the slirp thread against
        // a pipe nobody drains mid-burst.
        if (slirp_output_fd < 0)
                return;
        if (len < 14 || len > 1514)
                return;
        uint32 flen = len;
        uint8 frame[4 + 1514];
        memcpy(frame, &flen, sizeof(flen));
        memcpy(frame + sizeof(flen), packet, len);
        if (write(slirp_output_fd, frame, sizeof(flen) + len) < 0) {
                if (errno == EAGAIN)
                        num_rx_dropped++;
                else if (errno == EPIPE)
                        slirp_output_fd = -1;    // receive side is gone
        }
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
                        ssize_t n = read(slirp_input_fds[0], &len, sizeof(len));
                        if (n == 0 || (n < 0 && errno == EPIPE))
                                break;          // emulator closed the pipe: shut down
                        if (n != sizeof(len)) {
                                // EAGAIN (spurious wakeup) or torn frame:
                                // the writer's single atomic write means a
                                // torn frame can only follow a dropped one,
                                // and the stream resyncs on the next frame.
                                // Back off briefly rather than spin.
                                usleep(1000);
                                continue;
                        }
                        if (len < 0 || len > 1516)
                                continue;       // bogus length: drop, resync via select
                        uint8 packet[1516];
                        ssize_t got = 0;
                        while (got < len) {
                                ssize_t r = read(slirp_input_fds[0], packet + got, len - got);
                                if (r < 0 && errno == EINTR)
                                        continue;
                                if (r <= 0)
                                        goto done;
                                got += r;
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
