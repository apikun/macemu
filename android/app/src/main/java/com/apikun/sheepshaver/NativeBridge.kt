/*
 * SheepShaver for Android - JNI bridge
 *
 * Thin wrapper around the native emulator library. All configuration is
 * passed through the preferences file written by VmManager; the native
 * side only needs the VM directory and the display bounds.
 */
package com.apikun.sheepshaver

import android.view.Surface

object NativeBridge {

    init {
        System.loadLibrary("sheepshaver")
    }

    /** Set the target surface (pass null to detach). */
    external fun nativeSetSurface(surface: Surface?)

    /** Display bounds used to filter the offered Mac video modes. */
    external fun nativeSetDisplaySize(width: Int, height: Int)

    /** Boot the Mac. Returns false if an instance is already running. */
    external fun nativeStart(vmdir: String): Boolean

    /** Ask the running Mac to shut down (graceful). */
    external fun nativeStop()

    /** Pause/unpause the 60 Hz interrupt source, audio and video. */
    external fun nativePause(paused: Boolean)

    external fun nativeIsRunning(): Boolean

    /**
     * True when the last stop was the Mac asking to Restart (e.g. after a
     * disk check) rather than a plain shutdown. Read-and-clear: a second
     * call returns false.
     */
    external fun nativeWasReboot(): Boolean

    /**
     * Set the upstream DNS server used by the slirp NAT (read from the
     * device's active network). Call before nativeStart().
     */
    external fun nativeSetDns(dns: String)

    /**
     * Packet counters of the slirp NAT since boot: [rx, tx, dropped].
     * tx includes packets dropped because the pipe was full (the Mac's
     * TCP retransmits them); dropped counts packets from the network we
     * had to drop. Zeroes when networking is off - a live way to see
     * the Mac is actually talking.
     */
    external fun nativeNetStats(): IntArray

    /**
     * True when the previous emulator session died from a native crash
     * (fatal-signal marker found). Read-and-clear; the details go to the
     * boot log.
     */
    external fun nativeHadCrash(): Boolean

    /** Mouse position in 1/10000 fractions of the Mac screen (absolute mode). */
    external fun nativeMouseMotion(x: Int, y: Int)

    /**
     * Mouse movement in Mac pixels, relative (touchpad mode). Apps that
     * grab the mouse (games, 3D programs like Bryce) read relative motion;
     * only this mode works for them.
     */
    external fun nativeMouseRel(dx: Int, dy: Int)

    /**
     * Pointer semantics: false = absolute (direct touch), true = relative
     * (virtual touchpad). Can be switched while the Mac is running.
     */
    external fun nativeSetMouseMode(relative: Boolean)

    /** button: 0 = left, 1 = right, 2 = middle */
    external fun nativeMouseButton(button: Int, down: Boolean)

    /** Android keycode (from android.view.KeyEvent), e.g. KeyEvent.KEYCODE_A. */
    external fun nativeKey(keycode: Int, down: Boolean)

    /** Unicode character from the soft keyboard. */
    external fun nativeText(code: Int)

    /** Mouse wheel: +1 scrolls up, -1 scrolls down. */
    external fun nativeWheel(dy: Int)

    // ------------------------------------------------------------------
    // Callbacks invoked from the native emulator thread. The listener is
    // responsible for switching to the main thread where needed.
    // ------------------------------------------------------------------

    @Volatile
    var listener: Listener? = null

    interface Listener {
        fun onStarted()
        fun onQuit()
        fun onError(message: String)
        fun onWarning(message: String)
    }

    fun onNativeStarted() {
        listener?.onStarted()
    }

    fun onNativeQuit() {
        listener?.onQuit()
    }

    fun onNativeError(message: String) {
        listener?.onError(message)
    }

    fun onNativeWarning(message: String) {
        listener?.onWarning(message)
    }
}
