/*
 * SheepShaver for Android - About dialog (Material Design 1)
 */
package com.apikun.sheepshaver

import android.content.Context
import android.text.method.LinkMovementMethod
import android.widget.TextView
import com.google.android.material.dialog.MaterialAlertDialogBuilder

object AboutDialog {

    fun show(context: Context) {
        val message = """
            ${context.getString(R.string.about_body)}

            ${context.getString(R.string.about_credits)}

            ${context.getString(R.string.about_license)}
        """.trimIndent()

        MaterialAlertDialogBuilder(context)
            .setTitle(R.string.about_title)
            .setMessage(message)
            .setPositiveButton(android.R.string.ok, null)
            .show()
            .apply {
                findViewById<TextView>(android.R.id.message)?.movementMethod = LinkMovementMethod.getInstance()
            }
    }
}
