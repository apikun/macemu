/*
 *  android_glue.h - Small interface between the Android platform files
 *
 *  SheepShaver Android port (C) 2025
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef ANDROID_GLUE_H
#define ANDROID_GLUE_H

#include <setjmp.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Implemented in jni_bridge.cpp: notify the Java side */
void android_jni_error_alert(const char *text);
void android_jni_warning_alert(const char *text);
void android_jni_emulator_started(void);
void android_jni_emulator_quit(void);

/* Implemented in main_android.cpp: boot the emulator on the current thread.
   Returns only through Quit() (siglongjmp to the caller's saved context). */
int  sheepshaver_boot(const char *vmdir, int argc, char **argv);

/* Request that the currently running emulator instance quits */
void sheepshaver_request_quit(void);

/* Freeze/unfreeze the 60Hz interrupt source ("pause" the Mac) */
void android_emulator_set_tick_inhibit(int inhibit);

/* Shared boot context (longjmp target is set by the JNI layer before
   calling sheepshaver_boot()) */
extern sigjmp_buf android_boot_jmp;
extern volatile bool android_boot_active;

#ifdef __cplusplus
}
#endif

#endif /* ANDROID_GLUE_H */
