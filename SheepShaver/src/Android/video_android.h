/*
 *  video_android.h - Interface between the JNI layer and the SheepShaver
 *                    Android video driver / emulator glue
 *
 *  SheepShaver Android port (C) 2025
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef VIDEO_ANDROID_H
#define VIDEO_ANDROID_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 *  Window management (called from JNI, i.e. a Java thread)
 *  The ANativeWindow pointer is acquired by the caller with
 *  ANativeWindow_fromSurface() and released with ANativeWindow_release().
 */
void android_video_set_window(void *anative_window);
void android_video_set_display_size(int width, int height);

/*
 *  Input injection (queued here, consumed on the refresh thread so that the
 *  ADB calls happen from a single thread, exactly like the SDL driver does)
 */
void android_input_mouse_motion(int x, int y);           /* absolute: 1/10000 of screen */
void android_input_mouse_motion_rel(int dx, int dy);     /* relative: Mac pixel deltas */
void android_input_set_mouse_mode(int relative);         /* 0 = absolute, 1 = relative */
void android_input_mouse_button(int button, int down);   /* 0 = left, 1 = right, 2 = middle */
void android_input_key(int android_keycode, int down);   /* android/keycodes.h codes */
void android_input_text(uint32_t unicode);               /* soft keyboard text */
void android_input_mouse_wheel(int dy);                  /* +1 = up, -1 = down */

/*
 *  Lifecycle control
 */
void android_video_set_paused(int paused);               /* stop posting frames while paused */
int  android_video_is_ready(void);                       /* driver opened a mode */
void android_emulator_request_quit(void);                /* graceful quit via VideoVBL() */

#ifdef __cplusplus
}
#endif

#endif /* VIDEO_ANDROID_H */
