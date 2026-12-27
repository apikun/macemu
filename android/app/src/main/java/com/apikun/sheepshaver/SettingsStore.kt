/*
 * SheepShaver for Android - settings storage
 */
package com.apikun.sheepshaver

import android.content.Context
import android.content.SharedPreferences

object SettingsStore {

    private const val PREFS = "sheepshaver_settings"

    private fun prefs(context: Context): SharedPreferences =
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    // Mac RAM size in megabytes
    val RAM_SIZES = intArrayOf(16, 32, 64, 128, 256, 512)

    // Standard Mac video modes
    data class ScreenMode(val w: Int, val h: Int, val label: String)
    val SCREEN_MODES = listOf(
        ScreenMode(640, 400, "640 × 400"),
        ScreenMode(640, 480, "640 × 480"),
        ScreenMode(800, 600, "800 × 600"),
        ScreenMode(1024, 768, "1024 × 768"),
        ScreenMode(1152, 870, "1152 × 870"),
        ScreenMode(1280, 1024, "1280 × 1024"),
        ScreenMode(1600, 1200, "1600 × 1200"),
    )

    val CPU_CLOCKS = intArrayOf(0, 100, 200, 400, 800)

    fun ramSizeMb(context: Context): Int =
        prefs(context).getInt("ramsize_mb", 64)

    fun setRamSizeMb(context: Context, mb: Int) =
        prefs(context).edit().putInt("ramsize_mb", mb).apply()

    fun screenModeIndex(context: Context): Int =
        prefs(context).getInt("screen_mode", 2) // default 800x600

    fun setScreenModeIndex(context: Context, index: Int) =
        prefs(context).edit().putInt("screen_mode", index).apply()

    fun soundEnabled(context: Context): Boolean =
        prefs(context).getBoolean("sound", true)

    fun setSoundEnabled(context: Context, on: Boolean) =
        prefs(context).edit().putBoolean("sound", on).apply()

    fun ignoreSegv(context: Context): Boolean =
        prefs(context).getBoolean("ignoresegv", false)

    fun setIgnoreSegv(context: Context, on: Boolean) =
        prefs(context).edit().putBoolean("ignoresegv", on).apply()

    fun ignoreIllegal(context: Context): Boolean =
        prefs(context).getBoolean("ignoreillegal", false)

    fun setIgnoreIllegal(context: Context, on: Boolean) =
        prefs(context).edit().putBoolean("ignoreillegal", on).apply()

    fun frameskip(context: Context): Int =
        prefs(context).getInt("frameskip", 1)

    fun setFrameskip(context: Context, n: Int) =
        prefs(context).edit().putInt("frameskip", n).apply()

    fun cpuClockMhz(context: Context): Int =
        prefs(context).getInt("cpuclock", 0)

    fun setCpuClockMhz(context: Context, mhz: Int) =
        prefs(context).edit().putInt("cpuclock", mhz).apply()

    /** Input mode: true = virtual touchpad (relative), false = direct touch. */
    fun touchpadEnabled(context: Context): Boolean =
        prefs(context).getBoolean("touchpad", true)

    fun setTouchpadEnabled(context: Context, on: Boolean) =
        prefs(context).edit().putBoolean("touchpad", on).apply()

    /** Start the emulator directly in full-screen mode. */
    fun fullscreenOnStart(context: Context): Boolean =
        prefs(context).getBoolean("fullscreen_on_start", true)

    fun setFullscreenOnStart(context: Context, on: Boolean) =
        prefs(context).edit().putBoolean("fullscreen_on_start", on).apply()

    /** In full screen, stretch the Mac display to fill the screen (ignore aspect ratio). */
    fun stretchFullscreen(context: Context): Boolean =
        prefs(context).getBoolean("stretch_fullscreen", false)

    fun setStretchFullscreen(context: Context, on: Boolean) =
        prefs(context).edit().putBoolean("stretch_fullscreen", on).apply()

    /** Mount the shared folder as the "Android" volume inside Mac OS (extfs). */
    fun sharedFolderEnabled(context: Context): Boolean =
        prefs(context).getBoolean("shared_folder", true)

    fun setSharedFolderEnabled(context: Context, on: Boolean) =
        prefs(context).edit().putBoolean("shared_folder", on).apply()

    /**
     * Fast shared-folder boot: large files (>= 4 MB) report a generic type
     * to the Finder so it does not read/decode them for preview icons at
     * startup - that can take minutes for big media files on the
     * interpreter-only Android build.
     */
    fun fastSharedBoot(context: Context): Boolean =
        prefs(context).getBoolean("fast_shared_boot", true)

    fun setFastSharedBoot(context: Context, on: Boolean) =
        prefs(context).edit().putBoolean("fast_shared_boot", on).apply()

    /**
     * Boot from the CD image instead of the first hard disk. Off by
     * default; the app still boots from CD automatically when no
     * initialized hard disk is attached (fresh-install scenario).
     */
    fun bootFromCd(context: Context): Boolean =
        prefs(context).getBoolean("boot_from_cd", false)

    fun setBootFromCd(context: Context, on: Boolean) =
        prefs(context).edit().putBoolean("boot_from_cd", on).apply()

    /**
     * slirp user-mode networking: the Mac appears as 10.0.2.15 behind a
     * NAT and reaches the internet through the phone's connection. Off
     * by default; needs INTERNET permission (present).
     */
    fun networkEnabled(context: Context): Boolean =
        prefs(context).getBoolean("network_enabled", false)

    fun setNetworkEnabled(context: Context, on: Boolean) =
        prefs(context).edit().putBoolean("network_enabled", on).apply()

    /** Wall clock of the last automatic (Mac-requested) reboot. */
    fun lastAutoRebootAt(context: Context): Long =
        prefs(context).getLong("last_auto_reboot_at", 0L)

    fun setLastAutoRebootAt(context: Context, at: Long) =
        prefs(context).edit().putLong("last_auto_reboot_at", at).apply()

    /** Build the boot configuration passed to the native side. */
    fun bootConfig(context: Context): VmManager.BootConfig {
        val mode = SCREEN_MODES[screenModeIndex(context).coerceIn(0, SCREEN_MODES.size - 1)]
        return VmManager.BootConfig(
            ramSizeMb = ramSizeMb(context).coerceIn(16, 512),
            screenWidth = mode.w,
            screenHeight = mode.h,
            frameskip = frameskip(context).coerceIn(1, 10),
            soundEnabled = soundEnabled(context),
            ignoreSegv = ignoreSegv(context),
            ignoreIllegal = ignoreIllegal(context),
            cpuClockMhz = cpuClockMhz(context),
            sharedFolderEnabled = sharedFolderEnabled(context),
            fastSharedBoot = fastSharedBoot(context),
            bootFromCd = bootFromCd(context),
            networkEnabled = networkEnabled(context),
        )
    }
}
