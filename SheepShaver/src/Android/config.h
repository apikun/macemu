/*
 *  config.h - SheepShaver configuration for Android (NDK / Bionic libc)
 *
 *  Android port of SheepShaver (C) 2025 the macemu Android port contributors
 *  Based on the Unix and Windows configurations by Christian Bauer.
 *
 *  Target ABIs: arm64-v8a, x86_64 (LP64) and armeabi-v7a (ILP32).
 *  All Android ABIs are little-endian (WORDS_BIGENDIAN is NOT defined).
 *
 *  Notes:
 *   - The PowerPC CPU is always emulated (interpreter; kpx_cpu has no
 *     ARM/ARM64 JIT backend, dyngen is disabled).
 *   - Bionic has no SysV shared memory, so the Kernel Data aliasing is
 *     handled through the MEM_BULK scheme borrowed from the Windows port:
 *     one big PROT_NONE mapping covers the whole Mac address space and is
 *     carved up with mprotect(), while gKernelData serves both alias
 *     addresses of the Kernel Data area.
 */

#ifndef CONFIG_H
#define CONFIG_H

/* Version reported by the emulator core */
#define VERSION "2.5"

/* Data type sizes */
#if defined(__LP64__) || (defined(__SIZEOF_LONG__) && __SIZEOF_LONG__ == 8)
#define SIZEOF_SHORT              2
#define SIZEOF_INT                4
#define SIZEOF_LONG               8
#define SIZEOF_LONG_LONG          8
#define SIZEOF_VOID_P             8
#else
#define SIZEOF_SHORT              2
#define SIZEOF_INT                4
#define SIZEOF_LONG               4
#define SIZEOF_LONG_LONG          8
#define SIZEOF_VOID_P             4
#endif

/* Available headers */
#define HAVE_UNISTD_H             1
#define HAVE_FCNTL_H              1
#define HAVE_SYS_STAT_H           1
#define HAVE_SYS_TIME_H           1
#define TIME_WITH_SYS_TIME        1
#define HAVE_MALLOC_H             1
#define HAVE_FENV_H               1

/* POSIX threads and timing */
#define HAVE_PTHREADS             1
#define HAVE_PTHREAD_COND_INIT    1
#define HAVE_CLOCK_GETTIME        1
#define HAVE_CLOCK_NANOSLEEP      1
/* NOTE: bionic does not implement pthread_cancel(); thread shutdown uses
   cooperative cancel flags (see main_android.cpp and timer.cpp) */

/* Signals */
#define HAVE_SIGACTION            1
#define HAVE_SIGINFO_T            1
/* arm32/aarch64 can decode and skip the faulting instruction from the
   SIGSEGV handler (needed to ignore writes to the write-protected ROM) */
#define HAVE_SIGSEGV_SKIP_INSTRUCTION 1

/* Virtual memory: anonymous mmap */
#define HAVE_MMAP_VM              1
#define HAVE_SYS_MMAN_H           1
#define HAVE_MMAP_ANON            1
#define HAVE_MMAP_ANONYMOUS       1

/* Use one bulk mapping for the whole Mac address space (no SysV SHM) */
#define MEM_BULK                  1

/* PowerPC is always emulated on Android (no PowerPC hosts, no JIT backend) */
#define EMULATED_PPC              1
#define ENABLE_DYNGEN             0

#endif /* CONFIG_H */
