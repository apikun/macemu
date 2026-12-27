/*
 *  jni_bridge.cpp - JNI entry points for the SheepShaver Android port
 *
 *  SheepShaver Android port (C) 2025
 *
 *  Exposes the emulator lifecycle, the video window and the input queue
 *  to the Java layer (com.apikun.sheepshaver.NativeBridge).
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include <jni.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>

#include "video_android.h"
#include "android_glue.h"

extern "C" void android_audio_set_paused(int paused);

static JavaVM *g_vm = NULL;
static jobject g_bridge = NULL;			// Global reference to the EmulatorBridge instance
static jmethodID g_on_started = NULL;
static jmethodID g_on_quit = NULL;
static jmethodID g_on_error = NULL;
static jmethodID g_on_warning = NULL;

static pthread_mutex_t g_state_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_running = false;
static pthread_t g_emul_thread;

// Emulator thread arguments
struct start_args {
	char vmdir[1024];
};

/*
 *  Helper: invoke a callback method on the bridge object. If the current
 *  thread is not attached to the JVM (emulator thread), attach it first.
 */

static void call_bridge_void(jmethodID mid, const char *string_arg)
{
	if (g_vm == NULL || g_bridge == NULL || mid == NULL)
		return;

	JNIEnv *env = NULL;
	bool attached = false;
	if (g_vm->GetEnv((void **)&env, JNI_VERSION_1_6) != JNI_OK) {
		if (g_vm->AttachCurrentThread(&env, NULL) != JNI_OK)
			return;
		attached = true;
	}

	jstring jstr = NULL;
	if (string_arg != NULL) {
		jstr = env->NewStringUTF(string_arg);
		if (jstr == NULL) {
			if (attached)
				g_vm->DetachCurrentThread();
			return;
		}
		env->CallVoidMethod(g_bridge, mid, jstr);
		env->DeleteLocalRef(jstr);
	} else {
		env->CallVoidMethod(g_bridge, mid);
	}

	if (attached)
		g_vm->DetachCurrentThread();
}

/*
 *  Alerts and state notifications (called from the emulator thread)
 */

extern "C" void android_jni_error_alert(const char *text)
{
	call_bridge_void(g_on_error, text);
}

extern "C" void android_jni_warning_alert(const char *text)
{
	call_bridge_void(g_on_warning, text);
}

extern "C" void android_jni_emulator_started(void)
{
}

extern "C" void android_jni_emulator_quit(void)
{
}

/*
 *  Emulator thread
 */

static void *emul_thread_main(void *arg)
{
	start_args *sa = (start_args *)arg;

	char *argv[2] = { (char *)"SheepShaver", NULL };
	int argc = 1;

	if (sigsetjmp(android_boot_jmp, 1) == 0) {
		android_boot_active = true;
		sheepshaver_boot(sa->vmdir, argc, argv);
	}
	android_boot_active = false;

	pthread_mutex_lock(&g_state_lock);
	g_running = false;
	pthread_mutex_unlock(&g_state_lock);

	// Notify Java (on the emulator thread, which is not attached; the
	// helper attaches it temporarily)
	call_bridge_void(g_on_quit, NULL);

	delete sa;
	return NULL;
}

/*
 *  JNI methods
 */

extern "C" JNIEXPORT void JNICALL
Java_com_apikun_sheepshaver_NativeBridge_nativeSetSurface(JNIEnv *env, jobject thiz, jobject surface)
{
	if (surface == NULL) {
		android_video_set_window(NULL);
		return;
	}
	ANativeWindow *win = ANativeWindow_fromSurface(env, surface);
	if (win == NULL)
		return;
	android_video_set_window(win);
	// Ownership transferred to the video driver (it acquired its own
	// reference); drop ours.
	ANativeWindow_release(win);
}

extern "C" JNIEXPORT void JNICALL
Java_com_apikun_sheepshaver_NativeBridge_nativeSetDisplaySize(JNIEnv *env, jobject thiz, jint width, jint height)
{
	android_video_set_display_size(width, height);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_apikun_sheepshaver_NativeBridge_nativeIsRunning(JNIEnv *env, jobject thiz)
{
	pthread_mutex_lock(&g_state_lock);
	bool running = g_running;
	pthread_mutex_unlock(&g_state_lock);
	return running ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_apikun_sheepshaver_NativeBridge_nativeWasReboot(JNIEnv *env, jobject thiz)
{
	// True when the last stop was a MacOS "Restart" (OP_REBOOT) rather
	// than a shutdown; read-and-clear.
	return android_take_reboot_requested() ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_apikun_sheepshaver_NativeBridge_nativeSetDns(JNIEnv *env, jobject thiz, jstring dns)
{
	// Upstream DNS server for the slirp NAT (Android has no
	// /etc/resolv.conf; the Java side reads the device's resolver).
	// Must be called before nativeStart() so EtherInit() sees it.
	if (dns == NULL)
		return;
	const char *str = env->GetStringUTFChars(dns, NULL);
	if (str == NULL)
		return;
	extern int slirp_set_dns(const char *ip);
	if (slirp_set_dns(str) != 0)
		android_bootlog("slirp: ignoring invalid DNS server \"%s\"", str);
	else
		android_bootlog("slirp: DNS server set to %s", str);
	env->ReleaseStringUTFChars(dns, str);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_apikun_sheepshaver_NativeBridge_nativeStart(JNIEnv *env, jobject thiz, jstring vmdir)
{
	// Cache the bridge instance and callback method IDs
	if (g_bridge == NULL) {
		g_bridge = env->NewGlobalRef(thiz);
		jclass cls = env->GetObjectClass(thiz);
		g_on_started = env->GetMethodID(cls, "onNativeStarted", "()V");
		g_on_quit = env->GetMethodID(cls, "onNativeQuit", "()V");
		g_on_error = env->GetMethodID(cls, "onNativeError", "(Ljava/lang/String;)V");
		g_on_warning = env->GetMethodID(cls, "onNativeWarning", "(Ljava/lang/String;)V");
		env->DeleteLocalRef(cls);
		if (g_bridge == NULL || g_on_started == NULL || g_on_quit == NULL ||
			g_on_error == NULL || g_on_warning == NULL) {
			printf("FATAL: cannot bind EmulatorBridge callbacks\n");
			return JNI_FALSE;
		}
	}

	pthread_mutex_lock(&g_state_lock);
	if (g_running) {
		pthread_mutex_unlock(&g_state_lock);
		return JNI_FALSE;
	}
	g_running = true;
	pthread_mutex_unlock(&g_state_lock);

	start_args *sa = new start_args;
	const char *dir = env->GetStringUTFChars(vmdir, NULL);
	snprintf(sa->vmdir, sizeof(sa->vmdir), "%s", dir ? dir : "");
	env->ReleaseStringUTFChars(vmdir, dir);

	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 16 * 1024 * 1024);	// generous stack for the emulator
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	if (pthread_create(&g_emul_thread, &attr, emul_thread_main, sa) != 0) {
		delete sa;
		pthread_mutex_lock(&g_state_lock);
		g_running = false;
		pthread_mutex_unlock(&g_state_lock);
		return JNI_FALSE;
	}
	return JNI_TRUE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_apikun_sheepshaver_NativeBridge_nativeStop(JNIEnv *env, jobject thiz)
{
	sheepshaver_request_quit();
}

extern "C" JNIEXPORT void JNICALL
Java_com_apikun_sheepshaver_NativeBridge_nativePause(JNIEnv *env, jobject thiz, jboolean paused)
{
	int p = paused ? 1 : 0;
	android_emulator_set_tick_inhibit(p);
	android_video_set_paused(p);
	android_audio_set_paused(p);
}

extern "C" JNIEXPORT void JNICALL
Java_com_apikun_sheepshaver_NativeBridge_nativeMouseMotion(JNIEnv *env, jobject thiz, jint x, jint y)
{
	android_input_mouse_motion(x, y);
}

extern "C" JNIEXPORT void JNICALL
Java_com_apikun_sheepshaver_NativeBridge_nativeMouseButton(JNIEnv *env, jobject thiz, jint button, jboolean down)
{
	android_input_mouse_button(button, down ? 1 : 0);
}

extern "C" JNIEXPORT void JNICALL
Java_com_apikun_sheepshaver_NativeBridge_nativeKey(JNIEnv *env, jobject thiz, jint keycode, jboolean down)
{
	android_input_key(keycode, down ? 1 : 0);
}

extern "C" JNIEXPORT void JNICALL
Java_com_apikun_sheepshaver_NativeBridge_nativeText(JNIEnv *env, jobject thiz, jint code)
{
	android_input_text((uint32_t)code);
}

extern "C" JNIEXPORT void JNICALL
Java_com_apikun_sheepshaver_NativeBridge_nativeWheel(JNIEnv *env, jobject thiz, jint dy)
{
	android_input_mouse_wheel(dy);
}

/*
 *  Library load
 */

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved)
{
	g_vm = vm;
	return JNI_VERSION_1_6;
}
