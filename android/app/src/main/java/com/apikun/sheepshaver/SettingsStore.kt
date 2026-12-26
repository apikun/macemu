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
        )
    }
}
