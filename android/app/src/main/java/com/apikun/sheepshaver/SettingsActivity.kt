/*
 * SheepShaver for Android - settings screen (Material Design 1)
 */
package com.apikun.sheepshaver

import android.os.Bundle
import android.view.MenuItem
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.appcompat.widget.Toolbar
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.switchmaterial.SwitchMaterial

class SettingsActivity : AppCompatActivity() {

    /** Refreshes the network activity row twice a second while open. */
    private val netStatsRefresh = object : android.os.Handler(android.os.Looper.getMainLooper()) {
        override fun handleMessage(msg: android.os.Message) {
            refreshNetworkStats()
            if (!isFinishing) {
                sendEmptyMessageDelayed(0, 500)
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_settings)

        val toolbar = findViewById<Toolbar>(R.id.toolbar)
        setSupportActionBar(toolbar)
        supportActionBar?.setDisplayHomeAsUpEnabled(true)

        bindRamSize()
        bindScreenMode()
        bindBootDevice()
        bindSound()
        bindNetwork()
        bindNetworkStats()
        bindCpuClock()
        bindFrameskip()
        bindIgnoreSegv()
        bindIgnoreIllegal()
        bindSharedFolder()
        bindBootLog()
        bindInputMode()
        bindFullscreen()
        bindStretch()
    }

    override fun onResume() {
        super.onResume()
        netStatsRefresh.sendEmptyMessage(0)
    }

    override fun onPause() {
        super.onPause()
        netStatsRefresh.removeMessages(0)
    }

    override fun onOptionsItemSelected(item: MenuItem): Boolean {
        return if (item.itemId == android.R.id.home) {
            finish()
            true
        } else super.onOptionsItemSelected(item)
    }

    private fun summary(resId: Int): TextView = findViewById(resId)

    private fun bindRamSize() {
        val view = findViewById<android.view.View>(R.id.row_ram)
        val text = summary(R.id.row_ram_summary)
        fun refresh() {
            text.text = getString(R.string.ram_summary, SettingsStore.ramSizeMb(this))
        }
        refresh()
        view.setOnClickListener {
            val sizes = SettingsStore.RAM_SIZES
            val labels = sizes.map { getString(R.string.ram_option, it) }.toTypedArray()
            val current = sizes.indexOf(SettingsStore.ramSizeMb(this))
            MaterialAlertDialogBuilder(this)
                .setTitle(R.string.ram_title)
                .setSingleChoiceItems(labels, current.coerceAtLeast(0)) { dialog, which ->
                    SettingsStore.setRamSizeMb(this, sizes[which])
                    refresh()
                    dialog.dismiss()
                }
                .setNegativeButton(android.R.string.cancel, null)
                .show()
        }
    }

    private fun bindScreenMode() {
        val view = findViewById<android.view.View>(R.id.row_screen)
        val text = summary(R.id.row_screen_summary)
        fun refresh() {
            val mode = SettingsStore.SCREEN_MODES[SettingsStore.screenModeIndex(this)]
            text.text = mode.label
        }
        refresh()
        view.setOnClickListener {
            val modes = SettingsStore.SCREEN_MODES
            val labels = modes.map { it.label }.toTypedArray()
            val current = SettingsStore.screenModeIndex(this)
            MaterialAlertDialogBuilder(this)
                .setTitle(R.string.screen_title)
                .setSingleChoiceItems(labels, current.coerceIn(0, labels.size - 1)) { dialog, which ->
                    SettingsStore.setScreenModeIndex(this, which)
                    refresh()
                    dialog.dismiss()
                }
                .setNegativeButton(android.R.string.cancel, null)
                .show()
        }
    }

    private fun bindBootDevice() {
        val view = findViewById<android.view.View>(R.id.row_boot_device)
        val text = summary(R.id.row_boot_device_summary)
        fun refresh() {
            text.text = getString(
                if (SettingsStore.bootFromCd(this)) R.string.boot_device_summary_cd
                else R.string.boot_device_summary_auto
            )
        }
        refresh()
        view.setOnClickListener {
            val options = booleanArrayOf(false, true)  // auto, cd
            val labels = arrayOf(
                getString(R.string.boot_device_auto),
                getString(R.string.boot_device_cd)
            )
            val current = if (SettingsStore.bootFromCd(this)) 1 else 0
            MaterialAlertDialogBuilder(this)
                .setTitle(R.string.boot_device_title)
                .setSingleChoiceItems(labels, current) { dialog, which ->
                    SettingsStore.setBootFromCd(this, options[which])
                    refresh()
                    dialog.dismiss()
                }
                .setNegativeButton(android.R.string.cancel, null)
                .show()
        }
    }

    private fun bindNetworkStats() {
        // Live rx/tx packet counters of the slirp NAT (see refreshNetworkStats)
        refreshNetworkStats()
    }

    private fun refreshNetworkStats() {
        val text = summary(R.id.row_network_stats_summary)
        if (!SettingsStore.networkEnabled(this) || !NativeBridge.nativeIsRunning()) {
            text.text = getString(R.string.network_stats_off)
            return
        }
        // The counters are only meaningful with the emulator running
        val stats = try {
            NativeBridge.nativeNetStats()
        } catch (e: UnsatisfiedLinkError) {
            intArrayOf(0, 0, 0)
        }
        val dropped = stats.getOrElse(2) { 0 }
        text.text = if (dropped > 0)
            getString(R.string.network_stats_drop_fmt, stats[0], stats[1], dropped)
        else
            getString(R.string.network_stats_fmt, stats[0], stats[1])
    }

    private fun bindSound() {
        val switch = findViewById<SwitchMaterial>(R.id.switch_sound)
        switch.isChecked = SettingsStore.soundEnabled(this)
        switch.setOnCheckedChangeListener { _, checked ->
            SettingsStore.setSoundEnabled(this, checked)
        }
    }

    private fun bindNetwork() {
        val switch = findViewById<SwitchMaterial>(R.id.switch_network)
        switch.isChecked = SettingsStore.networkEnabled(this)
        switch.setOnCheckedChangeListener { _, checked ->
            SettingsStore.setNetworkEnabled(this, checked)
        }
        // Long-press the switch for the Mac-side setup instructions
        switch.setOnLongClickListener {
            MaterialAlertDialogBuilder(this)
                .setTitle(R.string.network_help_title)
                .setMessage(R.string.network_help_message)
                .setPositiveButton(android.R.string.ok, null)
                .show()
            true
        }
    }

    private fun bindCpuClock() {
        val view = findViewById<android.view.View>(R.id.row_cpu)
        val text = summary(R.id.row_cpu_summary)
        fun refresh() {
            val mhz = SettingsStore.cpuClockMhz(this)
            text.text = if (mhz == 0) getString(R.string.cpu_auto) else getString(R.string.cpu_mhz, mhz)
        }
        refresh()
        view.setOnClickListener {
            val clocks = SettingsStore.CPU_CLOCKS
            val labels = clocks.map {
                if (it == 0) getString(R.string.cpu_auto) else getString(R.string.cpu_mhz, it)
            }.toTypedArray()
            val current = clocks.indexOf(SettingsStore.cpuClockMhz(this))
            MaterialAlertDialogBuilder(this)
                .setTitle(R.string.cpu_title)
                .setSingleChoiceItems(labels, current.coerceAtLeast(0)) { dialog, which ->
                    SettingsStore.setCpuClockMhz(this, clocks[which])
                    refresh()
                    dialog.dismiss()
                }
                .setNegativeButton(android.R.string.cancel, null)
                .show()
        }
    }

    private fun bindFrameskip() {
        val view = findViewById<android.view.View>(R.id.row_frameskip)
        val text = summary(R.id.row_frameskip_summary)
        fun refresh() {
            val n = SettingsStore.frameskip(this)
            text.text = if (n <= 1) getString(R.string.frameskip_every) else getString(R.string.frameskip_n, n)
        }
        refresh()
        view.setOnClickListener {
            val options = intArrayOf(1, 2, 3)
            val labels = options.map {
                if (it <= 1) getString(R.string.frameskip_every) else getString(R.string.frameskip_n, it)
            }.toTypedArray()
            val current = options.indexOf(SettingsStore.frameskip(this))
            MaterialAlertDialogBuilder(this)
                .setTitle(R.string.frameskip_title)
                .setSingleChoiceItems(labels, current.coerceAtLeast(0)) { dialog, which ->
                    SettingsStore.setFrameskip(this, options[which])
                    refresh()
                    dialog.dismiss()
                }
                .setNegativeButton(android.R.string.cancel, null)
                .show()
        }
    }

    private fun bindIgnoreSegv() {
        val switch = findViewById<SwitchMaterial>(R.id.switch_ignoresegv)
        switch.isChecked = SettingsStore.ignoreSegv(this)
        switch.setOnCheckedChangeListener { _, checked ->
            SettingsStore.setIgnoreSegv(this, checked)
        }
    }

    private fun bindIgnoreIllegal() {
        val switch = findViewById<SwitchMaterial>(R.id.switch_ignoreillegal)
        switch.isChecked = SettingsStore.ignoreIllegal(this)
        switch.setOnCheckedChangeListener { _, checked ->
            SettingsStore.setIgnoreIllegal(this, checked)
        }
    }

    private fun bindSharedFolder() {
        val switch = findViewById<SwitchMaterial>(R.id.switch_shared_folder)
        switch.isChecked = SettingsStore.sharedFolderEnabled(this)
        switch.setOnCheckedChangeListener { _, checked ->
            SettingsStore.setSharedFolderEnabled(this, checked)
        }
        val fast = findViewById<SwitchMaterial>(R.id.switch_fast_shared_boot)
        fast.isChecked = SettingsStore.fastSharedBoot(this)
        fast.setOnCheckedChangeListener { _, checked ->
            SettingsStore.setFastSharedBoot(this, checked)
        }
    }

    private fun bindBootLog() {
        findViewById<android.view.View>(R.id.row_bootlog).setOnClickListener {
            val log = VmManager.bootLogFile(this)
            if (log == null) {
                android.widget.Toast.makeText(this, R.string.bootlog_missing, android.widget.Toast.LENGTH_SHORT).show()
                return@setOnClickListener
            }
            val uri = androidx.core.content.FileProvider.getUriForFile(
                this, "$packageName.fileprovider", log
            )
            val intent = android.content.Intent(android.content.Intent.ACTION_SEND).apply {
                type = "text/plain"
                putExtra(android.content.Intent.EXTRA_STREAM, uri)
                addFlags(android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION)
            }
            startActivity(android.content.Intent.createChooser(intent, getString(R.string.share_bootlog)))
        }
    }

    private fun bindInputMode() {
        val view = findViewById<android.view.View>(R.id.row_touchpad)
        val text = summary(R.id.row_touchpad_summary)
        fun refresh() {
            text.text = getString(
                if (SettingsStore.touchpadEnabled(this)) R.string.input_mode_touchpad
                else R.string.input_mode_direct
            )
        }
        refresh()
        view.setOnClickListener {
            val options = booleanArrayOf(true, false)  // touchpad, direct
            val labels = arrayOf(
                getString(R.string.input_mode_touchpad),
                getString(R.string.input_mode_direct)
            )
            val current = if (SettingsStore.touchpadEnabled(this)) 0 else 1
            MaterialAlertDialogBuilder(this)
                .setTitle(R.string.input_mode_title)
                .setSingleChoiceItems(labels, current) { dialog, which ->
                    SettingsStore.setTouchpadEnabled(this, options[which])
                    refresh()
                    dialog.dismiss()
                }
                .setNegativeButton(android.R.string.cancel, null)
                .show()
        }
    }

    private fun bindFullscreen() {
        val switch = findViewById<SwitchMaterial>(R.id.switch_fullscreen)
        switch.isChecked = SettingsStore.fullscreenOnStart(this)
        switch.setOnCheckedChangeListener { _, checked ->
            SettingsStore.setFullscreenOnStart(this, checked)
        }
    }

    private fun bindStretch() {
        val switch = findViewById<SwitchMaterial>(R.id.switch_stretch)
        switch.isChecked = SettingsStore.stretchFullscreen(this)
        switch.setOnCheckedChangeListener { _, checked ->
            SettingsStore.setStretchFullscreen(this, checked)
        }
    }
}
