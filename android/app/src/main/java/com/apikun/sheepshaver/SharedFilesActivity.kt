/*
 * SheepShaver for Android - shared files screen (Material Design 1)
 *
 * The shared folder (VmManager.sharedDir) is mounted inside Mac OS as the
 * "Android" volume by the extfs driver. This screen manages it:
 *   - add any files from Android (multi-select document picker)
 *   - list everything currently in the folder (files saved from the Mac
 *     to the Android volume appear here)
 *   - share a file back into any Android app (SAF share)
 *   - delete files
 */
package com.apikun.sheepshaver

import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.text.format.Formatter
import android.view.LayoutInflater
import android.view.MenuItem
import android.view.View
import android.view.ViewGroup
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.appcompat.widget.Toolbar
import androidx.core.content.FileProvider
import androidx.recyclerview.widget.LinearLayoutManager
import androidx.recyclerview.widget.RecyclerView
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.floatingactionbutton.FloatingActionButton
import com.google.android.material.snackbar.Snackbar
import java.io.File
import java.io.IOException

class SharedFilesActivity : AppCompatActivity() {

    private lateinit var list: RecyclerView
    private lateinit var empty: View
    private lateinit var fab: FloatingActionButton
    private lateinit var adapter: SharedFileAdapter
    private var importing = false

    private val pickFiles = registerForActivityResult(
        ActivityResultContracts.OpenMultipleDocuments()
    ) { uris ->
        if (!uris.isNullOrEmpty()) importFiles(uris)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_shared_files)

        val toolbar = findViewById<Toolbar>(R.id.toolbar)
        setSupportActionBar(toolbar)
        supportActionBar?.setDisplayHomeAsUpEnabled(true)
        supportActionBar?.setTitle(R.string.shared_title)

        list = findViewById(R.id.shared_list)
        empty = findViewById(R.id.shared_empty)
        fab = findViewById(R.id.fab_add_files)

        adapter = SharedFileAdapter { file, action ->
            when (action) {
                SharedFileAdapter.ACTION_SHARE -> shareFile(file)
                SharedFileAdapter.ACTION_DELETE -> confirmDelete(file)
            }
        }
        list.layoutManager = LinearLayoutManager(this)
        list.adapter = adapter

        fab.setOnClickListener { pickFiles.launch(arrayOf("*/*")) }

        refresh()
    }

    override fun onResume() {
        super.onResume()
        refresh()
    }

    override fun onOptionsItemSelected(item: MenuItem): Boolean {
        return if (item.itemId == android.R.id.home) {
            finish()
            true
        } else super.onOptionsItemSelected(item)
    }

    private fun refresh() {
        val files = sharedFiles()
        adapter.submit(files)
        empty.visibility = if (files.isEmpty()) View.VISIBLE else View.GONE
        list.visibility = if (files.isEmpty()) View.GONE else View.VISIBLE
    }

    private fun sharedFiles(): List<File> =
        VmManager.sharedDir(this).listFiles()
            ?.filter { it.isFile && !it.name.startsWith(".") }
            ?.sortedBy { it.name.lowercase() }
            ?: emptyList()

    // ------------------------------------------------------------------
    // Import (Android -> Mac)
    // ------------------------------------------------------------------

    private fun importFiles(uris: List<Uri>) {
        if (importing) return
        importing = true
        val dialog = android.app.ProgressDialog(this).apply {
            setMessage(getString(R.string.shared_importing))
            isIndeterminate = true
            setCancelable(false)
        }
        dialog.show()
        Thread {
            var ok = 0
            for (uri in uris) {
                val name = VmManager.queryDisplayName(this, uri, "file")
                val dest = uniqueDestination(VmManager.sharedDir(this), sanitize(name))
                if (VmManager.importFile(this, uri, dest) > 0) ok++
            }
            runOnUiThread {
                importing = false
                dialog.dismiss()
                if (ok > 0) {
                    Snackbar.make(
                        fab,
                        getString(R.string.shared_import_done, "$ok"),
                        Snackbar.LENGTH_SHORT
                    ).show()
                } else {
                    Snackbar.make(fab, R.string.shared_import_failed, Snackbar.LENGTH_LONG).show()
                }
                refresh()
            }
        }.start()
    }

    private fun sanitize(name: String): String =
        name.replace(Regex("[^A-Za-z0-9._ ()-]"), "_").ifBlank { "file" }

    /** Avoid overwriting: "name.ext" -> "name (2).ext", "name (3).ext", … */
    private fun uniqueDestination(dir: File, name: String): File {
        var candidate = File(dir, name)
        if (!candidate.exists()) return candidate
        val dot = name.lastIndexOf('.')
        val base = if (dot > 0) name.substring(0, dot) else name
        val ext = if (dot > 0) name.substring(dot) else ""
        var n = 2
        while (candidate.exists()) {
            candidate = File(dir, "$base ($n)$ext")
            n++
        }
        return candidate
    }

    // ------------------------------------------------------------------
    // Export (Mac -> Android)
    // ------------------------------------------------------------------

    private fun shareFile(file: File) {
        val uri = try {
            FileProvider.getUriForFile(this, "$packageName.fileprovider", file)
        } catch (e: IllegalArgumentException) {
            Toast.makeText(this, R.string.shared_import_failed, Toast.LENGTH_SHORT).show()
            return
        }
        val intent = Intent(Intent.ACTION_SEND).apply {
            type = guessType(file)
            putExtra(Intent.EXTRA_STREAM, uri)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        startActivity(Intent.createChooser(intent, getString(R.string.shared_share)))
    }

    private fun guessType(file: File): String {
        val name = file.name.lowercase()
        return when {
            name.endsWith(".txt") || name.endsWith(".html") || name.endsWith(".htm") -> "text/plain"
            name.endsWith(".jpg") || name.endsWith(".jpeg") -> "image/jpeg"
            name.endsWith(".png") -> "image/png"
            name.endsWith(".gif") -> "image/gif"
            name.endsWith(".pdf") -> "application/pdf"
            name.endsWith(".zip") || name.endsWith(".sit") || name.endsWith(".hqx") -> "application/octet-stream"
            else -> "application/octet-stream"
        }
    }

    private fun confirmDelete(file: File) {
        MaterialAlertDialogBuilder(this)
            .setTitle(R.string.shared_delete_title)
            .setMessage(getString(R.string.shared_delete_message, file.name))
            .setPositiveButton(R.string.shared_delete) { _, _ ->
                file.delete()
                refresh()
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }
}

/** RecyclerView adapter for the shared folder (Material two-line list with actions). */
class SharedFileAdapter(private val listener: (File, Int) -> Unit) :
    RecyclerView.Adapter<SharedFileAdapter.Holder>() {

    companion object {
        const val ACTION_SHARE = 1
        const val ACTION_DELETE = 2
    }

    private var items: List<File> = emptyList()

    fun submit(files: List<File>) {
        items = files
        notifyDataSetChanged()
    }

    override fun onCreateViewHolder(parent: ViewGroup, viewType: Int): Holder {
        val view = LayoutInflater.from(parent.context)
            .inflate(R.layout.item_shared_file, parent, false)
        return Holder(view)
    }

    override fun getItemCount(): Int = items.size

    override fun onBindViewHolder(holder: Holder, position: Int) {
        val file = items[position]
        val context = holder.itemView.context
        holder.title.text = file.name
        holder.subtitle.text = Formatter.formatFileSize(context, file.length())
        holder.share.setOnClickListener { listener(file, ACTION_SHARE) }
        holder.delete.setOnClickListener { listener(file, ACTION_DELETE) }
    }

    class Holder(view: View) : RecyclerView.ViewHolder(view) {
        val title: TextView = view.findViewById(R.id.shared_file_name)
        val subtitle: TextView = view.findViewById(R.id.shared_file_size)
        val share: View = view.findViewById(R.id.shared_file_share)
        val delete: View = view.findViewById(R.id.shared_file_delete)
    }
}
