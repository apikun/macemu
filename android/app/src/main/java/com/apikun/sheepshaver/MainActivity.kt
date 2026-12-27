/*
 * SheepShaver for Android - home screen
 *
 * Material Design 1 launcher: app bar, cards for the ROM and the disk
 * images, and a floating action button to boot the Mac.
 */
package com.apikun.sheepshaver

import android.app.Activity
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.text.format.Formatter
import android.view.Menu
import android.view.MenuItem
import android.view.View
import android.widget.Toast
import java.io.File
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.ActionBar
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.recyclerview.widget.LinearLayoutManager
import androidx.recyclerview.widget.RecyclerView
import com.google.android.material.appbar.AppBarLayout
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.floatingactionbutton.FloatingActionButton
import com.google.android.material.snackbar.Snackbar

class MainActivity : AppCompatActivity() {

    private lateinit var romStatus: android.widget.TextView
    private lateinit var disksList: RecyclerView
    private lateinit var disksEmpty: View
    private lateinit var summaryText: android.widget.TextView
    private lateinit var fab: FloatingActionButton
    private lateinit var disksAdapter: DiskAdapter

    private var importTarget: File? = null

    // Document pickers
    private val pickRom = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) importRom(uri)
    }
    private val pickDisk = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) importDisk(uri)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)

        val toolbar = findViewById<androidx.appcompat.widget.Toolbar>(R.id.toolbar)
        setSupportActionBar(toolbar)
        supportActionBar?.displayOptions = ActionBar.DISPLAY_SHOW_TITLE

        romStatus = findViewById(R.id.rom_status)
        disksList = findViewById(R.id.disks_list)
        disksEmpty = findViewById(R.id.disks_empty)
        summaryText = findViewById(R.id.boot_summary)
        fab = findViewById(R.id.fab_start)

        disksAdapter = DiskAdapter { file, action ->
            if (action == DiskAdapter.ACTION_REMOVE) {
                confirmRemoveDisk(file)
            }
        }
        disksList.layoutManager = LinearLayoutManager(this)
        disksList.adapter = disksAdapter

        findViewById<View>(R.id.rom_row).setOnClickListener { pickRom.launch(arrayOf("*/*")) }
        findViewById<View>(R.id.add_disk_button).setOnClickListener { pickDisk.launch(arrayOf("*/*")) }
        findViewById<View>(R.id.create_disk_button).setOnClickListener { showCreateDiskDialog() }
        findViewById<View>(R.id.shared_row).setOnClickListener {
            startActivity(Intent(this, SharedFilesActivity::class.java))
        }
        findViewById<View>(R.id.summary_row).setOnClickListener {
            startActivity(Intent(this, SettingsActivity::class.java))
        }
        fab.setOnClickListener { startEmulator() }

        refreshUi()
    }

    override fun onResume() {
        super.onResume()
        refreshUi()
        // Coming back from a Mac-requested Restart: drop straight into
        // the emulator again instead of the home screen.
        if (intent?.getBooleanExtra(EmulatorActivity.EXTRA_AUTO_BOOT, false) == true &&
            VmManager.hasRom(this)
        ) {
            intent.removeExtra(EmulatorActivity.EXTRA_AUTO_BOOT)
            startEmulator()
        }
    }

    override fun onCreateOptionsMenu(menu: Menu): Boolean {
        menuInflater.inflate(R.menu.menu_main, menu)
        return true
    }

    override fun onOptionsItemSelected(item: MenuItem): Boolean {
        return when (item.itemId) {
            R.id.action_settings -> {
                startActivity(Intent(this, SettingsActivity::class.java))
                true
            }
            R.id.action_about -> {
                AboutDialog.show(this)
                true
            }
            else -> super.onOptionsItemSelected(item)
        }
    }

    // ------------------------------------------------------------------
    // UI state
    // ------------------------------------------------------------------

    private fun refreshUi() {
        val context = this

        // ROM status
        if (VmManager.hasRom(context)) {
            val size = Formatter.formatFileSize(context, VmManager.romFile(context).length())
            romStatus.text = getString(R.string.rom_installed, size)
            romStatus.setTextColor(ContextCompat.getColor(context, R.color.textSecondary))
        } else {
            romStatus.text = getString(R.string.rom_missing)
            romStatus.setTextColor(ContextCompat.getColor(context, R.color.textSecondary))
        }

        // Disk images
        val disks = VmManager.listDisks(context)
        disksAdapter.submit(disks)
        disksEmpty.visibility = if (disks.isEmpty()) View.VISIBLE else View.GONE
        disksList.visibility = if (disks.isEmpty()) View.GONE else View.VISIBLE
        // Fresh-install hint: disks are attached but none is a bootable
        // system volume (e.g. a blank disk + an install CD).
        findViewById<View>(R.id.disks_install_hint).visibility =
            if (disks.isNotEmpty() && !VmManager.hasBootableHardDisk(context)) View.VISIBLE
            else View.GONE

        // Boot summary
        val cfg = SettingsStore.bootConfig(context)
        summaryText.text = getString(
            R.string.boot_summary,
            cfg.ramSizeMb, "${cfg.screenWidth} × ${cfg.screenHeight}",
            if (cfg.soundEnabled) getString(R.string.on) else getString(R.string.off)
        )

        // File-transfer card
        findViewById<android.widget.TextView>(R.id.shared_status).setText(
            if (SettingsStore.sharedFolderEnabled(context)) R.string.shared_card_summary_on
            else R.string.shared_card_summary_off
        )
    }

    // ------------------------------------------------------------------
    // Import
    // ------------------------------------------------------------------

    private fun importRom(uri: Uri) {
        performImport(uri, VmManager.romFile(this), R.string.importing_rom)
    }

    private fun importDisk(uri: Uri) {
        val name = VmManager.queryDisplayName(this, uri, "disk.img")
        val dest = java.io.File(VmManager.disksDir(this), sanitize(name))
        performImport(uri, dest, R.string.importing_disk, checkDisk = true)
    }

    private fun sanitize(name: String): String =
        name.replace(Regex("[^A-Za-z0-9._ ()-]"), "_").ifBlank { "disk.img" }

    private fun performImport(uri: Uri, destination: File, messageRes: Int, checkDisk: Boolean = false) {
        val dialog = android.app.ProgressDialog(this).apply {
            setMessage(getString(messageRes))
            isIndeterminate = true
            setCancelable(false)
        }
        dialog.show()
        Thread {
            val bytes = VmManager.importFile(this, uri, destination)
            runOnUiThread {
                dialog.dismiss()
                if (bytes > 0) {
                    if (checkDisk && !VmManager.looksLikeMacDisk(destination)) {
                        // Imported fine, but there is no Apple disk signature -
                        // warn instead of letting the Mac choke on it silently
                        destination.delete()
                        com.google.android.material.dialog.MaterialAlertDialogBuilder(this)
                            .setTitle(R.string.disk_suspicious_title)
                            .setMessage(getString(R.string.disk_suspicious_message, destination.name))
                            .setPositiveButton(R.string.disk_import_anyway) { _, _ ->
                                performImport(uri, destination, messageRes, checkDisk = false)
                            }
                            .setNegativeButton(android.R.string.cancel, null)
                            .show()
                    } else {
                        Snackbar.make(fab, getString(R.string.import_done, destination.name), Snackbar.LENGTH_SHORT)
                            .show()
                    }
                } else {
                    Snackbar.make(fab, R.string.import_failed, Snackbar.LENGTH_LONG).show()
                }
                refreshUi()
            }
        }.start()
    }

    private fun confirmRemoveDisk(file: File) {
        com.google.android.material.dialog.MaterialAlertDialogBuilder(this)
            .setTitle(R.string.remove_disk_title)
            .setMessage(getString(R.string.remove_disk_message, file.name))
            .setPositiveButton(R.string.remove) { _, _ ->
                file.delete()
                refreshUi()
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    // ------------------------------------------------------------------
    // Create a blank disk (for installing Mac OS onto)
    // ------------------------------------------------------------------

    // Sizes offered for a new blank disk (MB)
    private val blankDiskSizes = intArrayOf(256, 512, 1024, 2048, 4096)

    private fun showCreateDiskDialog() {
        val sizes = blankDiskSizes
        val labels = sizes.map { android.text.format.Formatter.formatShortFileSize(this, it.toLong() * 1024 * 1024) }.toTypedArray()
        var chosenSize = sizes[1] // default 512 MB
        val nameInput = android.widget.EditText(this).apply {
            hint = getString(R.string.create_disk_hint)
            setText("Mac OS")
            setSelection(text.length)
        }
        val padding = (resources.displayMetrics.density * 20).toInt()
        val nameBox = android.widget.LinearLayout(this).apply {
            setPadding(padding, padding / 2, padding, 0)
            addView(nameInput)
        }
        MaterialAlertDialogBuilder(this)
            .setTitle(R.string.create_disk_title)
            .setView(nameBox)
            .setSingleChoiceItems(labels, 1) { _, which -> chosenSize = sizes[which] }
            .setPositiveButton(R.string.create_disk) { _, _ ->
                createBlankDisk(nameInput.text.toString().trim().ifBlank { "Mac OS" }, chosenSize)
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    private fun createBlankDisk(name: String, sizeMb: Int) {
        // Enough free space? The file is sparse, but the Mac will write
        // real data into it, so check against the full size.
        val free = VmManager.disksDir(this).usableSpace
        if (free in 1 until sizeMb.toLong() * 1024L * 1024L) {
            Snackbar.make(
                fab,
                getString(R.string.create_disk_no_space, android.text.format.Formatter.formatShortFileSize(this, sizeMb.toLong() * 1024L * 1024L)),
                Snackbar.LENGTH_LONG
            ).show()
            return
        }
        val dialog = android.app.ProgressDialog(this).apply {
            setMessage(getString(R.string.importing_disk))
            isIndeterminate = true
            setCancelable(false)
        }
        dialog.show()
        Thread {
            val created = VmManager.createBlankDisk(this, name, sizeMb)
            runOnUiThread {
                dialog.dismiss()
                if (created != null) {
                    Snackbar.make(fab, getString(R.string.create_disk_done, created.name), Snackbar.LENGTH_LONG).show()
                } else {
                    Snackbar.make(fab, R.string.create_disk_failed, Snackbar.LENGTH_LONG).show()
                }
                refreshUi()
            }
        }.start()
    }

    // ------------------------------------------------------------------
    // Boot
    // ------------------------------------------------------------------

    private fun startEmulator() {
        if (!VmManager.hasRom(this)) {
            Snackbar.make(fab, R.string.need_rom, Snackbar.LENGTH_LONG)
                .setAction(R.string.add_rom) { pickRom.launch(arrayOf("*/*")) }
                .show()
            return
        }
        VmManager.writePrefs(this, SettingsStore.bootConfig(this))
        startActivity(Intent(this, EmulatorActivity::class.java))
    }
}

/** RecyclerView adapter for the imported disk images (Material two-line list). */
class DiskAdapter(private val listener: (File, Int) -> Unit) :
    RecyclerView.Adapter<DiskAdapter.Holder>() {

    companion object {
        const val ACTION_REMOVE = 1
    }

    private var items: List<File> = emptyList()

    fun submit(files: List<File>) {
        items = files
        notifyDataSetChanged()
    }

    override fun onCreateViewHolder(parent: android.view.ViewGroup, viewType: Int): Holder {
        val view = android.view.LayoutInflater.from(parent.context)
            .inflate(R.layout.item_disk, parent, false)
        return Holder(view)
    }

    override fun getItemCount(): Int = items.size

    override fun onBindViewHolder(holder: Holder, position: Int) {
        val file = items[position]
        val context = holder.itemView.context
        holder.title.text = file.name
        holder.subtitle.text = Formatter.formatFileSize(context, file.length())
        holder.remove.setOnClickListener { listener(file, ACTION_REMOVE) }
    }

    class Holder(view: android.view.View) : RecyclerView.ViewHolder(view) {
        val title: android.widget.TextView = view.findViewById(R.id.disk_name)
        val subtitle: android.widget.TextView = view.findViewById(R.id.disk_size)
        val remove: android.view.View = view.findViewById(R.id.disk_remove)
    }
}
