/*
 *  main_android.cpp - Emulation core, Android implementation
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
 *  Android port (C) 2025 the macemu Android port contributors
 *
 *  Boot sequence equivalent to main_unix.cpp for the EMULATED_PPC +
 *  MEM_BULK configuration (the same scheme the Windows port uses, since
 *  Android's bionic libc provides no SysV shared memory).
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "sysdeps.h"

#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

#include "cpu_emulation.h"
#include "emul_op.h"
#include "main.h"
#include "macos_util.h"
#include "prefs.h"
#include "sys.h"
#include "timer.h"
#include "user_strings.h"
#include "version.h"
#include "xlowmem.h"
#include "xpram.h"
#include "rom_patches.h"
#include "sigsegv.h"
#include "vm_alloc.h"
#include "thunks.h"
#include "video.h"
#include "android_glue.h"

#include <android/log.h>
#include <stdlib.h>

#define DEBUG 0
#include "debug.h"

// Constants
const char ROM_FILE_NAME[] = "ROM";
const char ROM_FILE_NAME2[] = "Mac OS ROM";

const uintptr ROM_BASE = 0x50000000;            // Base address of ROM
const uint32 SIG_STACK_SIZE = 0x10000;          // Size of signal stack

// Global variables (exported)
uint32 RAMBase;                                 // Base address of Mac RAM
uint32 RAMSize;                                 // Size of Mac RAM
uint32 ROMBase;                                 // Base address of Mac ROM
uint32 KernelDataAddr;                  // Address of Kernel Data
uint32 BootGlobsAddr;                   // Address of BootGlobs structure at top of Mac RAM
uint32 DRCacheAddr;                             // Address of DR Cache (not supported)
uint32 PVR;                                             // Theoretical PVR
int64 CPUClockSpeed;                    // Processor clock speed (Hz)
int64 BusClockSpeed;                    // Bus clock speed (Hz)
int64 TimebaseSpeed;                    // Timebase clock speed (Hz)
uint8 *RAMBaseHost;                             // Base address of Mac RAM (host address space)
uint8 *ROMBaseHost;                             // Base address of Mac ROM (host address space)
uint32 ROMEnd;

// Kernel Data aliasing arrays (MEM_BULK: both Mac addresses of the Kernel
// Data area map onto the single gKernelData array, no shared memory needed)
uint8 gZeroPage[0x3000], gKernelData[0x2000];

// Shared boot context (set up by the JNI layer)
extern "C" {
        sigjmp_buf android_boot_jmp;
        volatile bool android_boot_active = false;
}

bool tick_inhibit = false;                              // Flag: inhibit 60Hz interrupt generation ("pause")

// Set when MacOS asked for a reboot (OP_REBOOT) rather than a plain
// shutdown; the JNI layer turns this into an automatic re-boot of the
// Mac instead of dropping back to the "Mac OS has shutdown" screen.
static pthread_mutex_t reboot_lock = PTHREAD_MUTEX_INITIALIZER;
static bool reboot_requested = false;

extern "C" void android_set_reboot_requested(void)
{
        pthread_mutex_lock(&reboot_lock);
        reboot_requested = true;
        pthread_mutex_unlock(&reboot_lock);
        android_bootlog("Mac OS requested a reboot");
}

extern "C" int android_take_reboot_requested(void)
{
        pthread_mutex_lock(&reboot_lock);
        bool r = reboot_requested;
        reboot_requested = false;
        pthread_mutex_unlock(&reboot_lock);
        return r ? 1 : 0;
}
/*
 *  Memory management helpers
 */

static inline int vm_mac_acquire_fixed(uint32 addr, uint32 size)
{
        return vm_acquire_fixed(Mac2HostAddr(addr), size);
}

static inline int vm_mac_release(uint32 addr, uint32 size)
{
        return vm_release(Mac2HostAddr(addr), size);
}

// Global variables
static KernelData *kernel_data;
static EmulatorData *emulator_data;
static bool ram_area_mapped = false;            // Flag: Mac RAM mapped
static bool rom_area_mapped = false;            // Flag: Mac ROM mapped

static uint8 last_xpram[XPRAM_SIZE];            // Buffer for monitoring XPRAM changes

static bool nvram_thread_active = false;        // Flag: NVRAM watchdog installed
static volatile bool nvram_thread_cancel;
static pthread_t nvram_thread;                          // NVRAM watchdog
static bool tick_thread_active = false;         // Flag: 60Hz thread installed
static volatile bool tick_thread_cancel;
static pthread_t tick_thread;                           // 60Hz thread
static pthread_t emul_thread;                           // MacOS thread

static uintptr sig_stack = 0;                           // Stack for PowerPC interrupt routine

static pthread_mutex_t quit_lock = PTHREAD_MUTEX_INITIALIZER;
static bool quit_in_progress = false;

// Boot diagnostics: everything interesting is appended to <vmdir>/boot.log
// (and logcat) so a hang or crash can be located from the file alone.
static pthread_mutex_t bootlog_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *bootlog_file = NULL;

extern "C" void android_bootlog_reset(void)
{
        pthread_mutex_lock(&bootlog_lock);
        if (bootlog_file) {
                fclose(bootlog_file);
                bootlog_file = NULL;
        }
        // Start fresh: drop the previous boot's log
        const char *vmdir = getenv("SHEEPVM_DIR");
        if (vmdir && *vmdir) {
                char path[1024];
                snprintf(path, sizeof(path), "%s/boot.log", vmdir);
                remove(path);
        }
        pthread_mutex_unlock(&bootlog_lock);
}

extern "C" void android_bootlog(const char *fmt, ...)
{
        va_list ap;

        // Logcat line (bounded)
        char line[512];
        va_start(ap, fmt);
        vsnprintf(line, sizeof(line), fmt, ap);
        va_end(ap);
        __android_log_print(ANDROID_LOG_INFO, "SheepShaver", "%s", line);

        // File line with timestamp (best effort, never fatal)
        pthread_mutex_lock(&bootlog_lock);
        if (bootlog_file == NULL) {
                const char *vmdir = getenv("SHEEPVM_DIR");
                if (vmdir && *vmdir) {
                        char path[1024];
                        snprintf(path, sizeof(path), "%s/boot.log", vmdir);
                        bootlog_file = fopen(path, "a");
                }
        }
        if (bootlog_file) {
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                fprintf(bootlog_file, "[%8ld.%03ld] %s\n",
                        ts.tv_sec, ts.tv_nsec / 1000000, line);
                fflush(bootlog_file);
        }
        pthread_mutex_unlock(&bootlog_lock);
}

// SheepShaver data area (Mac side globals)
uint32  SheepMem::page_size;                            // Size of a native page
uintptr SheepMem::zero_page = 0;                        // Address of ro page filled in with zeros
uintptr SheepMem::base = 0x60000000;            // Address of SheepShaver data
uintptr SheepMem::proc;                                         // Bottom address of SheepShave procedures
uintptr SheepMem::data;                                         // Top of SheepShaver data (stack like storage)

/*
 *  SheepShaver data area (Mac side globals)
 */

bool SheepMem::Init(void)
{
        // Size of a native page
        page_size = getpagesize();

        // Allocate SheepShaver globals
#if defined(NATMEM_OFFSET) || defined(MEM_BULK)
        if (vm_mac_acquire_fixed(ROM_BASE + ROM_AREA_SIZE + SIG_STACK_SIZE, size) < 0)
                return false;
        uint8 *adr = Mac2HostAddr(ROM_BASE + ROM_AREA_SIZE + SIG_STACK_SIZE);
        if (vm_init_reserved(adr + size) < 0)
                return false;
#else
        uint8 *adr = (uint8 *)vm_acquire(size, VM_MAP_DEFAULT);
#endif
        if (adr == VM_MAP_FAILED)
                return false;
        proc = base = Host2MacAddr(adr);

        // Allocate page with all bits set to 0, right in the middle
        // This is also used to catch undesired overlaps between proc and data areas
        zero_page = proc + (size / 2);
        Mac_memset(zero_page, 0, page_size);
        if (vm_protect(Mac2HostAddr(zero_page), page_size, VM_PAGE_READ) < 0)
                return false;

#if EMULATED_PPC
        // Alternate stack for the PowerPC interrupt routine (just below SheepMem)
        sig_stack = ROMEnd;
#endif

        data = base + size;
        return true;
}

void SheepMem::Exit(void)
{
        if (data) {
                // Delete SheepShaver globals
                vm_mac_release(base, size);

#if EMULATED_PPC
                // Delete alternate stack for PowerPC interrupt routine
                vm_mac_release(sig_stack, SIG_STACK_SIZE);
#endif
        }
}

// Prototypes
static void Quit(void);
static void *emul_func(void *arg);
static void *nvram_func(void *arg);
static void *tick_func(void *arg);
#if EMULATED_PPC
extern void emul_ppc(uint32 start);
extern void init_emul_ppc(void);
extern void exit_emul_ppc(void);
sigsegv_return_t sigsegv_handler(sigsegv_info_t *sip);
#endif

/*
 *  Ethernet reset (host side; nothing to do for the slirp backend - the
 *  NAT state survives a Mac-side reset, just like a real router would)
 */

void ether_reset(void)
{
}

/*
 *  System information
 */

static void get_system_info(void)
{
        PVR = 0x000c0000;                                               // Default: 7400 (with AltiVec)
        CPUClockSpeed = 100000000;                              // Default: 100MHz
        BusClockSpeed = 100000000;                              // Default: 100MHz
        TimebaseSpeed =  25000000;                              // Default:  25MHz

        int pref_cpu_clock = PrefsFindInt32("cpuclock");
        if (pref_cpu_clock)
                CPUClockSpeed = 1000000 * pref_cpu_clock;
        D(bug("PVR: %08x (assumed)\n", PVR));
}

/*
 *  Load Mac ROM
 */

static bool load_mac_rom(void)
{
        uint32 rom_size, actual;
        uint8 *rom_tmp;
        const char *rom_path = PrefsFindString("rom");
        int rom_fd = open(rom_path && *rom_path ? rom_path : ROM_FILE_NAME, O_RDONLY);
        if (rom_fd < 0) {
                rom_fd = open(ROM_FILE_NAME2, O_RDONLY);
                if (rom_fd < 0) {
                        ErrorAlert(GetString(STR_NO_ROM_FILE_ERR));
                        return false;
                }
        }
        printf("%s", GetString(STR_READING_ROM_FILE));
        rom_size = lseek(rom_fd, 0, SEEK_END);
        lseek(rom_fd, 0, SEEK_SET);
        rom_tmp = new uint8[ROM_SIZE];
        actual = read(rom_fd, (void *)rom_tmp, ROM_SIZE);
        close(rom_fd);

        // Decode Mac ROM
        if (!DecodeROM(rom_tmp, actual)) {
                if (rom_size != 4*1024*1024) {
                        ErrorAlert(GetString(STR_ROM_SIZE_ERR));
                        return false;
                } else {
                        ErrorAlert(GetString(STR_ROM_FILE_READ_ERR));
                        return false;
                }
        }
        delete[] rom_tmp;
        return true;
}

/*
 *  Install signal handlers
 */

static bool install_signal_handlers(void)
{
        char str[256];

        // Install SIGSEGV handler for CPU emulator (e.g. to ignore writes to ROM)
        if (!sigsegv_install_handler(sigsegv_handler)) {
                snprintf(str, sizeof(str), GetString(STR_SIG_INSTALL_ERR), "SIGSEGV", strerror(errno));
                ErrorAlert(str);
                return false;
        }
        return true;
}

/*
 *  Main program (equivalent of main() in main_unix.cpp)
 */

extern "C" int sheepshaver_boot(const char *vmdir, int argc, char **argv)
{
        char str[256];

        // Initialize variables
        RAMBase = 0;
        tzset();

        // Start a fresh boot log (the JNI layer keeps SHEEPVM_DIR in the
        // environment; getenv() here is enough and re-entrant safe)
        setenv("SHEEPVM_DIR", vmdir, 1);
        android_bootlog_reset();
        android_bootlog("=== SheepShaver %s (Android) boot ===", VERSION);

        // Print some info
        printf(GetString(STR_ABOUT_TEXT1), VERSION_MAJOR, VERSION_MINOR);
        printf(" %s\n", GetString(STR_ABOUT_TEXT2));
        printf("Android port, SheepShaver %s\n", VERSION);

        // Read preferences (the Java side wrote vmdir/prefs before starting)
        PrefsInit(vmdir, argc, argv);
        android_bootlog("prefs read from %s", vmdir);

        // Initialize VM system (reserves the Mac address space in one piece)
        vm_init();

        // Install signal handlers
        if (!install_signal_handlers())
                goto quit;

        // Get system info
        get_system_info();

        // Init system routines
        SysInit();

        // Kernel Data is aliased through gKernelData with MEM_BULK
        kernel_data = (KernelData *)Mac2HostAddr(KERNEL_DATA_BASE);
        emulator_data = &kernel_data->ed;
        KernelDataAddr = KERNEL_DATA_BASE;
        D(bug("Kernel Data at %p (%08x)\n", kernel_data, KERNEL_DATA_BASE));
        D(bug("Emulator Data at %p (%08x)\n", emulator_data, KERNEL_DATA_BASE + offsetof(KernelData, ed)));

        // Create area for Mac RAM (at Mac address 0, covering the Low Memory
        // Globals, exactly like the Windows port does with MEM_BULK)
        RAMSize = PrefsFindInt32("ramsize");
        if (RAMSize <= 1000)
                RAMSize *= 1024 * 1024;
        if (RAMSize < 16 * 1024 * 1024) {
                WarningAlert(GetString(STR_SMALL_RAM_WARN));
                RAMSize = 16 * 1024 * 1024;
        }
        RAMBase = 0;
        if (vm_mac_acquire_fixed(RAMBase, RAMSize) < 0) {
                snprintf(str, sizeof(str), GetString(STR_RAM_MMAP_ERR), strerror(errno));
                ErrorAlert(str);
                goto quit;
        }
        ram_area_mapped = true;
        RAMBaseHost = Mac2HostAddr(RAMBase);
        D(bug("RAM area at %p (%08x)\n", RAMBaseHost, RAMBase));

        // Create area for Mac ROM
        if (vm_mac_acquire_fixed(ROM_BASE, ROM_AREA_SIZE + SIG_STACK_SIZE) < 0) {
                snprintf(str, sizeof(str), GetString(STR_ROM_MMAP_ERR), strerror(errno));
                ErrorAlert(str);
                goto quit;
        }
        rom_area_mapped = true;
        ROMBase = ROM_BASE;
        ROMBaseHost = Mac2HostAddr(ROMBase);
        ROMEnd = ROMBase + ROM_AREA_SIZE;
        D(bug("ROM area at %p (%08x)\n", ROMBaseHost, ROMBase));

        if (RAMBase > ROMBase) {
                ErrorAlert(GetString(STR_RAM_HIGHER_THAN_ROM_ERR));
                goto quit;
        }

        // Create area for SheepShaver data
        if (!SheepMem::Init()) {
                snprintf(str, sizeof(str), GetString(STR_SHEEP_MEM_MMAP_ERR), strerror(errno));
                ErrorAlert(str);
                goto quit;
        }

        // Load Mac ROM
        android_bootlog("loading ROM");
        if (!load_mac_rom())
                goto quit;
        android_bootlog("ROM loaded");

        // Initialize everything
        android_bootlog("InitAll() starting");
        if (!InitAll(vmdir))
                goto quit;
        android_bootlog("InitAll() complete");

        // Write protect ROM
        vm_protect(ROMBaseHost, ROM_AREA_SIZE, VM_PAGE_READ | VM_PAGE_EXECUTE);
        android_bootlog("ROM write-protected");

        // Start 60Hz thread
        tick_thread_cancel = false;
        tick_thread_active = (pthread_create(&tick_thread, NULL, tick_func, NULL) == 0);
        D(bug("Tick thread installed (%ld)\n", tick_thread));

        // Start NVRAM watchdog thread
        memcpy(last_xpram, XPRAM, XPRAM_SIZE);
        nvram_thread_cancel = false;
        nvram_thread_active = (pthread_create(&nvram_thread, NULL, nvram_func, NULL) == 0);
        D(bug("NVRAM thread installed (%ld)\n", nvram_thread));

        // Tell Java we are up
        android_bootlog("handing control to Mac OS");
        android_jni_emulator_started();

        // Get my thread ID and execute MacOS thread function
        emul_thread = pthread_self();
        D(bug("MacOS thread is %ld\n", emul_thread));
        emul_func(NULL);

quit:
        android_bootlog("boot finished (Quit)");
        Quit();
        return 0;
}

/*
 *  Cleanup and quit (longjmps back to the JNI thread wrapper instead of
 *  exiting the process)
 */

static void Quit(void)
{
        pthread_mutex_lock(&quit_lock);
        if (quit_in_progress) {
                // Nested quit request (e.g. an error during cleanup); just unwind
                pthread_mutex_unlock(&quit_lock);
                if (android_boot_active)
                        siglongjmp(android_boot_jmp, 1);
                return;
        }
        quit_in_progress = true;
        pthread_mutex_unlock(&quit_lock);

#if EMULATED_PPC
        // Exit PowerPC emulation
        exit_emul_ppc();
#endif

        // Stop 60Hz thread (bionic has no pthread_cancel; the loop checks the
        // cancel flag at least every ~17ms, so a plain join is quick enough)
        if (tick_thread_active) {
                tick_thread_cancel = true;
                pthread_join(tick_thread, NULL);
                tick_thread_active = false;
        }

        // Stop NVRAM watchdog thread (checks the cancel flag once per second)
        if (nvram_thread_active) {
                nvram_thread_cancel = true;
                pthread_join(nvram_thread, NULL);
                nvram_thread_active = false;
        }

        // Deinitialize everything
        ExitAll();

        // Delete SheepShaver globals
        SheepMem::Exit();

        // Delete RAM area
        if (ram_area_mapped)
                vm_mac_release(RAMBase, RAMSize);

        // Delete ROM area (the trailing SIG_STACK_SIZE pages are released by
        // SheepMem::Exit, like on Unix)
        if (rom_area_mapped)
                vm_mac_release(ROMBase, ROM_AREA_SIZE);

        // Exit system routines
        SysExit();

        // Exit preferences
        PrefsExit();

        quit_in_progress = false;

        if (android_boot_active)
                siglongjmp(android_boot_jmp, 1);
}

extern "C" void sheepshaver_request_quit(void)
{
        // Handled by the video driver (VideoVBL) so that QuitEmulator() runs
        // on the emulation thread; direct call as a fallback for early stages
        extern void android_emulator_request_quit(void);
        android_emulator_request_quit();
}

/*
 *  Freeze/unfreeze the 60Hz interrupt source ("pause" the Mac when the
 *  emulator activity goes to the background)
 */

extern "C" void android_emulator_set_tick_inhibit(int inhibit)
{
        tick_inhibit = inhibit != 0;
}

/*
 *  Jump into Mac ROM, start PowerPC emulator
 */

#if EMULATED_PPC
void jump_to_rom(uint32 entry)
{
        init_emul_ppc();
        emul_ppc(entry);
}
#endif

/*
 *  Emulator thread function (runs on the thread that called
 *  sheepshaver_boot(), i.e. the dedicated emulator pthread)
 */

static void *emul_func(void *arg)
{
        // Decrease priority, so more time-critical things like audio will work better
        nice(1);

        // Jump to ROM boot routine
        D(bug("Jumping to ROM\n"));
#if EMULATED_PPC
        jump_to_rom(ROMBase + 0x310000);
#endif
        D(bug("Returned from ROM\n"));
        return NULL;
}

/*
 *  Quit emulator (cause return from jump_to_rom)
 */

void QuitEmulator(void)
{
        Quit();
}

/*
 *  Dump 68k registers
 */

void Dump68kRegs(M68kRegisters *r)
{
        for (int i=0; i<8; i++) {
                printf("d%d: %08x", i, r->d[i]);
                if (i == 3 || i == 7)
                        printf("\n");
                else
                        printf(", ");
        }
        for (int i=0; i<8; i++) {
                printf("a%d: %08x", i, r->a[i]);
                if (i == 3 || i == 7)
                        printf("\n");
                else
                        printf(", ");
        }
}

/*
 *  Make code executable
 */

void MakeExecutable(int dummy, uint32 start, uint32 length)
{
        if ((start >= ROMBase) && (start < (ROMBase + ROM_SIZE)))
                return;
#if EMULATED_PPC
        FlushCodeCache(start, start + length);
#endif
}

/*
 *  Return signal stack base (used by the PowerPC interrupt routine)
 */

#if EMULATED_PPC
uintptr SignalStackBase(void)
{
        return sig_stack + SIG_STACK_SIZE;
}
#endif

/*
 *  Atomic operations (safe on all Android ABIs, including ARM64 where the
 *  generic testandset spinlock in sysdeps.h is not available)
 */

int atomic_add(int *var, int v)
{
        return __atomic_fetch_add(var, v, __ATOMIC_SEQ_CST);
}

int atomic_and(int *var, int v)
{
        return __atomic_fetch_and(var, v, __ATOMIC_SEQ_CST);
}

int atomic_or(int *var, int v)
{
        return __atomic_fetch_or(var, v, __ATOMIC_SEQ_CST);
}

/*
 *  NVRAM watchdog thread (saves NVRAM every minute)
 */

static void nvram_watchdog(void)
{
        if (memcmp(last_xpram, XPRAM, XPRAM_SIZE)) {
                memcpy(last_xpram, XPRAM, XPRAM_SIZE);
                SaveXPRAM();
        }
}

static void *nvram_func(void *arg)
{
        while (!nvram_thread_cancel) {
                for (int i=0; i<60 && !nvram_thread_cancel; i++)
                        Delay_usec(999999);             // Only wait 1 second so we quit promptly when nvram_thread_cancel becomes true
                nvram_watchdog();
        }
        return NULL;
}

/*
 *  60Hz thread (really 60.15Hz)
 */

static void *tick_func(void *arg)
{
        int tick_counter = 0;
        uint64 start = GetTicks_usec();
        int64 ticks = 0;
        uint64 next = start;

        while (!tick_thread_cancel) {

                // Wait
                next += 16625;
                int64 delay = next - GetTicks_usec();
                if (delay > 0)
                        Delay_usec(delay);
                else if (delay < -16625)
                        next = GetTicks_usec();
                if (tick_inhibit) continue;
                ticks++;

                // Pseudo Mac 1Hz interrupt, update local time
                if (++tick_counter > 60) {
                        tick_counter = 0;
                        WriteMacInt32(0x20c, TimerDateTime());
                }

                // Trigger 60Hz interrupt
                if (ReadMacInt32(XLM_IRQ_NEST) == 0) {
                        SetInterruptFlag(INTFLAG_VIA);
                        TriggerInterrupt();
                }
        }

        D(uint64 end = GetTicks_usec());
        D(bug("%lld ticks in %lld usec = %f ticks/sec\n", ticks, end - start, ticks * 1000000.0 / (end - start)));
        return NULL;
}

/*
 *  Pthread configuration
 */

void Set_pthread_attr(pthread_attr_t *attr, int priority)
{
        pthread_attr_init(attr);
        // No realtime scheduling on Android
}

/*
 *  Mutexes
 */

struct B2_mutex {
        B2_mutex() {
                pthread_mutexattr_t attr;
                pthread_mutexattr_init(&attr);
#if defined(HAVE_PTHREAD_MUTEXATTR_SETPROTOCOL) && !defined(__CYGWIN__)
                pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
#endif
#if defined(HAVE_PTHREAD_MUTEXATTR_SETTYPE) && defined(PTHREAD_MUTEX_NORMAL)
                pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_NORMAL);
#endif
                pthread_mutex_init(&m, &attr);
                pthread_mutexattr_destroy(&attr);
        }
        ~B2_mutex() {
                pthread_mutex_trylock(&m);      // Make sure it's locked before
                pthread_mutex_unlock(&m);       // unlocking it.
                pthread_mutex_destroy(&m);
        }
        pthread_mutex_t m;
};

B2_mutex *B2_create_mutex(void)
{
        return new B2_mutex;
}

void B2_lock_mutex(B2_mutex *mutex)
{
        pthread_mutex_lock(&mutex->m);
}

void B2_unlock_mutex(B2_mutex *mutex)
{
        pthread_mutex_unlock(&mutex->m);
}

void B2_delete_mutex(B2_mutex *mutex)
{
        delete mutex;
}

/*
 *  Interrupt flags (must be handled atomically!)
 */

volatile uint32 InterruptFlags = 0;

void SetInterruptFlag(uint32 flag)
{
        atomic_or((int *)&InterruptFlags, flag);
}

void ClearInterruptFlag(uint32 flag)
{
        atomic_and((int *)&InterruptFlags, ~flag);
}

/*
 *  Disable interrupts
 */

void DisableInterrupt(void)
{
#if EMULATED_PPC
        WriteMacInt32(XLM_IRQ_NEST, int32(ReadMacInt32(XLM_IRQ_NEST)) + 1);
#else
        atomic_add((int *)XLM_IRQ_NEST, 1);
#endif
}

/*
 *  Enable interrupts
 */

void EnableInterrupt(void)
{
#if EMULATED_PPC
        WriteMacInt32(XLM_IRQ_NEST, int32(ReadMacInt32(XLM_IRQ_NEST)) - 1);
#else
        atomic_add((int *)XLM_IRQ_NEST, -1);
#endif
}

/*
 *  Display alerts (forwarded to the Java UI through JNI)
 */

void ErrorAlert(const char *text)
{
        printf(GetString(STR_SHELL_ERROR_PREFIX), text);
        VideoQuitFullScreen();
        android_jni_error_alert(text);
}

void WarningAlert(const char *text)
{
        printf(GetString(STR_SHELL_WARNING_PREFIX), text);
        android_jni_warning_alert(text);
}

bool ChoiceAlert(const char *text, const char *pos, const char *neg)
{
        printf(GetString(STR_SHELL_WARNING_PREFIX), text);
        return false;
}
