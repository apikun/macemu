# SheepShaver for Android

A port of [SheepShaver](https://en.wikipedia.org/wiki/SheepShaver) — the
PowerPC Mac OS run-time environment — to Android, built on top of the
[macemu](https://github.com/cebix/macemu) source tree with a
**Material Design 1** user interface (per the classic
[m1.material.io](https://m1.material.io/) guidelines).

It boots Mac OS 7.5.2 through 9.0.4 on emulated PowerPC hardware,
entirely on-device, with no JIT and no root required.

```
android/                          Gradle + Android Studio project
├── app/
│   ├── build.gradle              app module (NDK, CMake, Material)
│   └── src/main/
│       ├── cpp/CMakeLists.txt    builds the native emulator from ../.. sources
│       ├── java/…/               Kotlin UI + JNI bridge
│       └── res/                  Material Design 1 layouts, theme, icons
SheepShaver/src/Android/          C/C++ platform layer
├── config.h                      bionic configuration (EMULATED_PPC, MEM_BULK)
├── main_android.cpp              boot sequence, threads, quit, alerts
├── video_android.cpp             ANativeWindow video driver + ADB input
├── audio_android.cpp             OpenSL ES audio driver
├── jni_bridge.cpp                JNI entry points
├── android_glue.h                small shared interface
└── ppc-execute-impl.cpp          pre-generated kpx_cpu execute templates
```

## Getting the pieces you must supply

Apple's licensing does not allow distributing Mac OS or ROM images, so you
need to provide two files yourself:

1. **A PowerPC Mac OS ROM** (4 MB, "New World" or "Old World").
   Dump it from a real Power Mac or use a ROM you are licensed to use.
   The ROM picker accepts the raw file; it is copied into the app storage.
2. **A disk image with Mac OS installed** (`.img`, `.dsk`, `.hfv` …).
   The friendliest way is to install Mac OS once with SheepShaver or
   Basilisk II on your desktop machine and copy the finished volume into
   the app. Files named `*.iso` are attached as CD-ROMs.

Both are imported through the Material cards on the home screen; the app
copies them into its private storage (`files/sheepvm/`) because the
emulator core needs plain file paths.

## Using the app

* **Home screen** — ROM card, disk image list, **file transfer** card,
  configuration summary and the pink FAB that boots the Mac.
* **File transfer (Android ⇄ Mac)** — the shared folder is mounted inside
  Mac OS as the **"Android" volume** on the desktop (SheepShaver's extfs
  driver), so files flow in both directions without any disk juggling:
  * **Android → Mac**: pick files with the *Add files* FAB on the Shared
    files screen, or share anything to "SheepShaver" from any Android app
    (browser, gallery, file manager — multi-file works too).
  * **Mac → Android**: inside Mac OS, save or drag files onto the
    "Android" volume; they appear on the Shared files screen immediately,
    where each file has a share button (send it to any Android app or
    save it to the device) and a delete button.
  * Files added while the Mac is running appear on the volume at once —
    no reboot needed. The volume can be disabled in *Settings → Input &
    output → Shared folder*.
  * Imported names are sanitized for Mac OS (31-character limit, no
    leading dots), and importing a file that does not look like a Mac
    disk image as a *disk image* now asks for confirmation.
  * **Fast shared-folder boot** (on by default): large files (≥ 4 MB)
    report a generic type to the Finder so startup does not wait while
    QuickTime reads and decodes big media files just to draw their
    icons — on the interpreter-only build that could take minutes for a
    single 80 MB file. Turn it off in *Settings → Input & output* if
    you want real previews back. Small reads from the shared folder are
    also served through a read-ahead cache to cut emulation overhead.
* **Boot log** — every boot writes a technical log (`boot.log` in the VM
  directory) with milestones from the native emulator (ROM load, driver
  init, ExtFS install, volume mount, File Manager activity, per-file
  read accounting). If the Mac ever fails to start or boots slowly,
  *Settings → Boot log → Share* (or the button on the failure screen)
  sends it along for diagnosis.
* **Emulator screen** — the Mac display fills the available space
  (letter-boxed to the video mode's aspect ratio, or stretched edge to
  edge — see *Settings → Touch input*). A translucent app bar offers
  pause, soft-keyboard, full-screen and shutdown; a bottom strip provides
  sticky Ctrl/Alt/Cmd/Shift modifiers plus Esc, Del, arrows and Enter.
  A *Shared files* action opens the file transfer screen without leaving
  the Mac.
* **Full screen** — the full-screen toolbar action (or *Settings →
  Touch input → Full screen*) hides the app bar and the modifier bar so
  the Mac display covers the whole screen. A small chevron at the top
  right, or the BACK key, brings the bars back. *Stretch to fill the
  screen* scales the display to the exact screen size instead of keeping
  the 4:3 letterbox.
* **Virtual touchpad** (default) — the emulator surface behaves like a
  laptop touchpad:
  * glide one finger to move the mouse pointer (relative, the pointer
    stays where you left it);
  * tap to click, double-tap to double-click;
  * press and hold, then glide, to drag with the button held;
  * tap with two fingers to right-click, glide with two fingers to
    scroll;
  * tap with three fingers to middle-click.
  Prefer the pointer to jump to your finger? Switch *Settings → Touch
  input → Input mode* to *Direct touch*.
* **Input**
  * Touch: virtual touchpad (default) or direct touch — see above.
  * Hardware keyboards and mice work as on a desktop (including hover
    and scroll wheels).
  * The soft keyboard is typed through a hidden input field.
* **Video modes** — the Monitors control panel inside Mac OS can switch
  between all classic resolutions up to your device's screen size and
  1/2/4/8/16/32-bit depths.
* **Pause** — leaving the emulator screen (or the Pause action) freezes
  the 60 Hz interrupt source, silences audio and stops video updates.
* **Shut down** — use *Special → Shut Down* inside Mac OS (the friendly
  way) or the toolbar action. After a shutdown, use *Boot again* to
  restart the app process (one emulator boot per process, like the
  desktop ports' single-instance model).

## Building

Requirements:

* Android Studio Ladybug (or newer) **or** the command line tools
* Android SDK: platform 34, build-tools 34.0.0, NDK 27.0.12077973,
  CMake 3.22.1
* JDK 17+

```bash
cd android
./gradlew :app:assembleDebug      # debug APK
./gradlew :app:assembleRelease    # unsigned release APK
```

Point `local.properties` at your SDK (`sdk.dir=…`). The Gradle project
consumes the emulator sources directly from `../SheepShaver/src`, so the
port always builds the exact tree it ships with.

### Regenerating ppc-execute-impl.cpp

The kpx_cpu interpreter needs `ppc-execute-impl.cpp`, which upstream
generates at build time with the host compiler and Perl. The generated
file is committed under `SheepShaver/src/Android/` so the Android build
stays self-contained. If you change `kpx_cpu` you can regenerate it:

```bash
cd SheepShaver/src/Unix
g++ -E -I../Android -I../include -I. -I../CrossPlatform \
    -I../kpx_cpu/include -I../kpx_cpu/src -DGENEXEC \
    ../kpx_cpu/src/cpu/ppc/ppc-decode.cpp \
  | perl ../kpx_cpu/src/cpu/ppc/genexec.pl > ../Android/ppc-execute-impl.cpp
```

## How the port works

| Concern            | Approach |
| ------------------ | -------- |
| CPU                | kpx_cpu PowerPC **interpreter** (`EMULATED_PPC`, no dyngen — there is no ARM JIT backend) |
| Memory             | `MEM_BULK` scheme (as on Windows): one big `PROT_NONE` reservation covers the Mac address space, carved with `mprotect`; Kernel Data is aliased through `gKernelData`, avoiding SysV SHM which bionic lacks |
| ROM write protect  | `SIGSEGV` handler with instruction skipping (`aarch64_skip_instruction`) |
| Video              | Custom driver renders the Mac frame buffer into an `ANativeWindow` (RGB_565) at 60 Hz, change-detected against a shadow copy; palette expansion through `video_blit` |
| Input              | Java events are queued and drained on the refresh thread into the ADB emulation (same threading model as the SDL driver) |
| Audio              | OpenSL ES buffer queue; the callback triggers the Mac audio interrupt and converts the big-endian Mac samples |
| Threading          | Emulator thread + 60 Hz tick thread + NVRAM watchdog + video refresh thread; quit unwinds through `sigsetjmp/siglongjmp` instead of `exit(0)` so the app process survives |

Known limitations:

* Networking (slirp), SCSI, serial ports and host clipboard are stubbed.
* The interpreter is slower than a JIT; expect comfortable speeds on
  recent ARM64 hardware and slower performance on old devices.
* One emulator boot per app process (use *Boot again* after a shutdown).
* Runtime disk mounting is not supported yet; disks are attached at boot.

## Licensing

SheepShaver is free software under the **GNU GPL v2 or later** — see
`../SheepShaver/COPYING`. This Android port follows the same license.
Mac OS, the Mac OS ROM and Apple trademarks remain Apple's property;
you must supply your own legally obtained ROM and system software.
