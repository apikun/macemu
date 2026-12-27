# CMakeLists.txt - SheepShaver for Android
#
# Builds the SheepShaver emulator core (PowerPC interpreter) together with
# the Android platform layer (video/audio drivers + JNI bridge) into a
# single shared library "libsheepshaver.so".
#
# The upstream sources are consumed in place from SheepShaver/src/ so the
# port stays in sync with the repository it lives in.

cmake_minimum_required(VERSION 3.22.1)
project(sheepshaver LANGUAGES C CXX)

# Root of the SheepShaver sources (../../../.. = repository root)
set(SS ${CMAKE_CURRENT_SOURCE_DIR}/../../../../..)
set(SSRC ${SS}/SheepShaver/src)
set(SS_ANDROID ${SSRC}/Android)

if(NOT EXISTS ${SSRC}/main.cpp)
    message(FATAL_ERROR "SheepShaver sources not found at ${SSRC}. "
            "Make sure the android/ project stays inside the macemu repository.")
endif()

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------

# Emulator core
set(SS_CORE_SOURCES
    ${SSRC}/main.cpp
    ${SSRC}/prefs.cpp
    ${SSRC}/prefs_items.cpp
    ${SSRC}/rom_patches.cpp
    ${SSRC}/rsrc_patches.cpp
    ${SSRC}/emul_op.cpp
    ${SSRC}/name_registry.cpp
    ${SSRC}/macos_util.cpp
    ${SSRC}/timer.cpp
    ${SSRC}/xpram.cpp
    ${SSRC}/adb.cpp
    ${SSRC}/sony.cpp
    ${SSRC}/disk.cpp
    ${SSRC}/cdrom.cpp
    ${SSRC}/scsi.cpp
    ${SSRC}/gfxaccel.cpp
    ${SSRC}/video.cpp
    ${SSRC}/audio.cpp
    ${SSRC}/ether.cpp
    ${SSRC}/thunks.cpp
    ${SSRC}/serial.cpp
    ${SSRC}/extfs.cpp
    ${SSRC}/user_strings.cpp
)

# Unix platform layer (Android/bionic is close enough to Linux for these)
set(SS_UNIX_SOURCES
    ${SSRC}/Unix/prefs_unix.cpp
    ${SSRC}/Unix/sys_unix.cpp
    ${SSRC}/Unix/timer_unix.cpp
    ${SSRC}/Unix/xpram_unix.cpp
    ${SSRC}/Unix/user_strings_unix.cpp
    ${SSRC}/Unix/extfs_unix.cpp
    ${SSRC}/Unix/disk_sparsebundle.cpp
    ${SSRC}/Unix/tinyxml2.cpp
)

# Host device stubs (SCSI/serial/clipboard are not supported on Android;
# ethernet is the real slirp NAT backend below)
set(SS_DUMMY_SOURCES
    ${SSRC}/dummy/scsi_dummy.cpp
    ${SSRC}/dummy/serial_dummy.cpp
    ${SSRC}/dummy/clip_dummy.cpp
    ${SSRC}/dummy/prefs_dummy.cpp
)

# Cross-platform helpers
set(SS_XPLAT_SOURCES
    ${SSRC}/CrossPlatform/vm_alloc.cpp
    ${SSRC}/CrossPlatform/sigsegv.cpp
    ${SSRC}/CrossPlatform/video_blit.cpp
)

# PowerPC CPU emulator (interpreter only; there is no ARM/ARM64 JIT backend)
set(SS_CPU_SOURCES
    ${SSRC}/kpx_cpu/sheepshaver_glue.cpp
    ${SSRC}/kpx_cpu/ppc-dis.c
    ${SSRC}/kpx_cpu/src/mathlib/ieeefp.cpp
    ${SSRC}/kpx_cpu/src/mathlib/mathlib.cpp
    ${SSRC}/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp
    ${SSRC}/kpx_cpu/src/cpu/ppc/ppc-decode.cpp
    ${SSRC}/kpx_cpu/src/cpu/ppc/ppc-execute.cpp
    ${SSRC}/kpx_cpu/src/cpu/ppc/ppc-translate.cpp
    ${SSRC}/kpx_cpu/src/utils/utils-cpuinfo.cpp
)

# Android platform layer
set(SS_ANDROID_SOURCES
    ${SS_ANDROID}/main_android.cpp
    ${SS_ANDROID}/video_android.cpp
    ${SS_ANDROID}/audio_android.cpp
    ${SS_ANDROID}/jni_bridge.cpp
    ${SS_ANDROID}/ether_slirp.cpp
)

# ---------------------------------------------------------------------------
# slirp user-mode networking (vendored from Basilisk II, QEMU 0.9.0 base)
# Built as a static library with an isolated include path: slirp.h does
# "#include <config.h>" which must NOT pick up SheepShaver's Android
# config.h. slirp_shim.c provides the prefs hooks it expects.
# ---------------------------------------------------------------------------

set(SLIRP_DIR ${SSRC}/slirp)
set(SLIRP_SOURCES
    ${SLIRP_DIR}/bootp.c
    ${SLIRP_DIR}/cksum.c
    ${SLIRP_DIR}/debug.c
    ${SLIRP_DIR}/if.c
    ${SLIRP_DIR}/ip_icmp.c
    ${SLIRP_DIR}/ip_input.c
    ${SLIRP_DIR}/ip_output.c
    ${SLIRP_DIR}/mbuf.c
    ${SLIRP_DIR}/misc.c
    ${SLIRP_DIR}/sbuf.c
    ${SLIRP_DIR}/slirp.c
    ${SLIRP_DIR}/socket.c
    ${SLIRP_DIR}/tcp_input.c
    ${SLIRP_DIR}/tcp_output.c
    ${SLIRP_DIR}/tcp_subr.c
    ${SLIRP_DIR}/tcp_timer.c
    ${SLIRP_DIR}/tftp.c
    ${SLIRP_DIR}/udp.c
    ${SS_ANDROID}/slirp_shim.c
)

add_library(slirp STATIC ${SLIRP_SOURCES})
target_include_directories(slirp PRIVATE ${SLIRP_DIR})
# bionic defines everything slirp_config.h expects on Linux
target_compile_definitions(slirp PRIVATE
    HAVE_STDINT_H
    HAVE_SYS_BITYPES_H
    HAVE_UNISTD_H
    HAVE_SYS_TIME_H
    TIME_WITH_SYS_TIME
    HAVE_MEMMOVE
    HAVE_STRDUP
    HAVE_STRING_H
    HAVE_STRERROR
    HAVE_SYS_SELECT_H
    HAVE_ARPA_INET_H
    HAVE_SYS_IOCTL_H
    HAVE_SYS_SOCKET_H
    HAVE_NETINET_IN_H
    HAVE_INET_ATON
    # NDEBUG: slirp's asserts (DNS parser bounds checks etc.) must never
    # abort the whole app in the field - failures degrade to a dropped
    # packet instead of a native crash
    NDEBUG
)
target_compile_options(slirp PRIVATE
    -O2
    -fno-strict-aliasing
    -Wno-unused-variable
    -Wno-unused-but-set-variable
    -Wno-sign-compare
    -Wno-parentheses
    -Wno-format
)

add_library(sheepshaver SHARED
    ${SS_CORE_SOURCES}
    ${SS_UNIX_SOURCES}
    ${SS_DUMMY_SOURCES}
    ${SS_XPLAT_SOURCES}
    ${SS_CPU_SOURCES}
    ${SS_ANDROID_SOURCES}
)

target_include_directories(sheepshaver PRIVATE
    ${SS_ANDROID}             # config.h, android_glue.h, ppc-execute-impl.cpp
    ${SSRC}/include
    ${SSRC}/Unix
    ${SSRC}/CrossPlatform
    ${SSRC}/kpx_cpu/include
    ${SSRC}/kpx_cpu/src
    ${SLIRP_DIR}              # libslirp.h for the slirp NAT backend
)

set_source_files_properties(${SS_CPU_SOURCES} PROPERTIES
    COMPILE_OPTIONS "-O2;-fno-strict-aliasing;-fno-omit-frame-pointer"
)

target_compile_options(sheepshaver PRIVATE
    -O2
    -fno-strict-aliasing
    -fno-omit-frame-pointer   # sane backtraces when the emulator faults
    -Wno-unused-variable
    -Wno-unused-but-set-variable
    -Wno-sign-compare
    -Wno-parentheses
    -Wno-format
    -Wno-deprecated-register
    -Wno-deprecated-declarations
)

target_compile_definitions(sheepshaver PRIVATE
    HAVE_CONFIG_H
    _REENTRANT
)

# Keep per-function sections so the linker can drop what
# ppc-execute.cpp does not instantiate
target_compile_options(sheepshaver PRIVATE -ffunction-sections -fdata-sections)
target_link_options(sheepshaver PRIVATE
    -Wl,--gc-sections
    -Wl,-z,max-page-size=16384
)

find_library(log-lib log)
find_library(android-lib android)
find_library(opensles-lib OpenSLES)
target_link_libraries(sheepshaver
    slirp
    ${log-lib}
    ${android-lib}
    ${opensles-lib}
)
