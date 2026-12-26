/*
 * SheepShaver for Android - receive shared files from other apps
 *
 * Registered for ACTION_SEND / ACTION_SEND_MULTIPLE: anything shared to
 * "SheepShaver" from an Android app is copied into the shared folder and
 * therefore appears on the Mac desktop as part of the "Android" volume.
 */
package com.apikun.sheepshaver

import android.content.Intent
import android.net.Uri
import android.os.Bundle
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.IntentCompat
import java.io.File

/**
 * Transparent activity: consumes the share intent, copies the streams into
 * the shared folder, shows a toast and finishes back to the sender.
 */
class ReceiveShareActivity : AppCompatActivity() {

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val uris: List<Uri> = when (intent?.action) {
            Intent.ACTION_SEND ->
                listOfNotNull(
                    IntentCompat.getParcelableExtra(intent, Intent.EXTRA_STREAM, Uri::class.java)
                )
            Intent.ACTION_SEND_MULTIPLE ->
                IntentCompat.getParcelableArrayListExtra(
                    intent, Intent.EXTRA_STREAM, Uri::class.java
                ) ?: emptyList()
            else -> emptyList()
        }
        if (uris.isEmpty()) {
            finish()
            return
        }
        Thread {
            var ok = 0
            for (uri in uris) {
                val name = VmManager.queryDisplayName(this, uri, "file")
                val dest = File(VmManager.sharedDir(this), sanitize(name))
                if (VmManager.importFile(this, uri, dest) > 0) ok++
            }
            runOnUiThread {
                android.widget.Toast.makeText(
                    this,
                    getString(R.string.shared_import_done, "$ok"),
                    android.widget.Toast.LENGTH_SHORT
                ).show()
                finish()
            }
        }.start()
    }

    private fun sanitize(name: String): String =
        name.replace(Regex("[^A-Za-z0-9._ ()-]"), "_").ifBlank { "file" }
}
