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

# Host device stubs (SCSI/serial/ethernet/clipboard are not supported on Android)
set(SS_DUMMY_SOURCES
    ${SSRC}/dummy/scsi_dummy.cpp
    ${SSRC}/dummy/serial_dummy.cpp
    ${SSRC}/dummy/ether_dummy.cpp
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
    ${log-lib}
    ${android-lib}
    ${opensles-lib}
)
