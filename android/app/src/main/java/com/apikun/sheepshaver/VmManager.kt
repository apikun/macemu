/*
 * SheepShaver for Android - VM storage manager
 *
 * Everything the emulator needs lives inside the app-private directory:
 *
 *   files/sheepvm/            <- "vmdir" passed to the native side
 *     prefs                   <- textual preferences file (sheepshaver format)
 *     nvram                   <- written by the emulator (PRAM)
 *     ROM                     <- copied Mac OS ROM
 *     disks/                  <- copied disk / CD images
 *
 * Because the native emulator needs plain file paths (no SAF), imported
 * files are copied into this private storage.
 */
package com.apikun.sheepshaver

import android.content.Context
import android.net.Uri
import java.io.File
import java.io.IOException

object VmManager {

    const val ROM_SIZE = 4 * 1024 * 1024

    fun vmdir(context: Context): File = File(context.filesDir, "sheepvm")
    fun romFile(context: Context): File = File(vmdir(context), "ROM")
    fun disksDir(context: Context): File = File(vmdir(context), "disks")

    /**
     * Folder mounted inside Mac OS as the "Android" volume (SheepShaver
     * extfs): files copied here appear on the Mac desktop, and everything
     * the Mac writes to that volume lands here for sharing back out.
     */
    fun sharedDir(context: Context): File = File(vmdir(context), "shared")
    private fun prefsFile(context: Context): File = File(vmdir(context), "prefs")

    fun ensureLayout(context: Context) {
        vmdir(context).mkdirs()
        disksDir(context).mkdirs()
        sharedDir(context).mkdirs()
    }

    fun hasRom(context: Context): Boolean = romFile(context).let { it.exists() && it.length() > 0 }

    fun listDisks(context: Context): List<File> {
        val dir = disksDir(context)
        return dir.listFiles()
            ?.filter { it.isFile }
            ?.sortedBy { it.name.lowercase() }
            ?: emptyList()
    }

    private fun isCdImage(name: String): Boolean {
        val lower = name.lowercase()
        return lower.endsWith(".iso") || lower.endsWith(".cue") ||
                lower.endsWith(".toast") || lower.endsWith(".img") && lower.contains("cd")
    }

    /** Is at least one CD image attached (used for the automatic CD boot)? */
    fun hasCdImage(context: Context): Boolean =
        listDisks(context).any { isCdImage(it.name) }

    /**
     * Is at least one hard-disk image attached the Mac could actually
     * BOOT from? This needs a Mac file system WITH a System Folder,
     * detected via the volume's boot blocks ("LK" signature at the volume
     * start) - the Mac OS installer writes them when it installs a
     * system. A disk that was only initialized (Drive Setup done,
     * installer not yet run) has zeroed boot blocks and does NOT count:
     * the Mac would just show the flashing question mark, so we keep
     * booting the install CD for it.
     */
    fun hasBootableHardDisk(context: Context): Boolean =
        listDisks(context).any { !isCdImage(it.name) && hasBootBlocks(it) }

    /** Does the image contain an HFS/HFS+ volume whose boot blocks are present? */
    private fun hasBootBlocks(file: File): Boolean {
        if (!looksLikeMacDisk(file)) return false
        return try {
            java.io.RandomAccessFile(file, "r").use { raf ->
                fun u16(off: Long): Int {
                    raf.seek(off)
                    return raf.read() shl 8 or raf.read()
                }
                // Bare HFS/HFS+ volume: boot blocks at the very start
                if (u16(0) == 0x4C4B) return true    // "LK"
                // Apple Partition Map: find Apple_HFS partitions and check
                // the boot blocks at each partition start
                var entry = 512L
                while (entry + 88 <= file.length()) {
                    if (u16(entry) != 0x504D) break   // "PM"
                    val typeBytes = ByteArray(32)
                    raf.seek(entry + 48)
                    raf.readFully(typeBytes)
                    val type = String(typeBytes, 0, typeBytes.indexOf(0).takeIf { it >= 0 } ?: 32, Charsets.US_ASCII)
                    val start = u32At(raf, entry + 8) * 512
                    if (type == "Apple_HFS" && start > 0 && start + 2 <= file.length() &&
                        u16(start) == 0x4C4B
                    ) return true
                    entry += 512
                }
                false
            }
        } catch (e: IOException) {
            false // unreadable: assume not bootable (the boot log will tell)
        }
    }

    private fun u32At(raf: java.io.RandomAccessFile, off: Long): Long {
        raf.seek(off)
        var v = 0L
        repeat(4) { v = (v shl 8) or raf.read().toLong() }
        return v
    }

    /**
     * Create a blank (uninitialized) disk image for installing Mac OS
     * onto. The file is created sparse - it consumes almost no storage
     * until the Mac actually writes data - and appears on the Mac as a
     * new hard disk that Drive Setup can initialize.
     * Returns the created file, or null on failure.
     */
    fun createBlankDisk(context: Context, name: String, sizeMb: Int): File? {
        ensureLayout(context)
        var safe = sanitizeFileName(name)
        if (!safe.endsWith(".img", ignoreCase = true)) safe += ".img"
        val dest = uniqueDestination(disksDir(context), safe)
        return try {
            java.io.RandomAccessFile(dest, "rw").use { raf ->
                raf.setLength(sizeMb.toLong() * 1024L * 1024L)
            }
            if (dest.length() != sizeMb.toLong() * 1024L * 1024L) {
                dest.delete()
                null
            } else dest
        } catch (e: IOException) {
            dest.delete()
            null
        }
    }

    /**
     * Copy the picked document into the VM directory.
     * Returns the number of bytes copied (0 on failure).
     */
    fun importFile(context: Context, uri: Uri, destination: File): Long {
        ensureLayout(context)
        val tmp = File(destination.absolutePath + ".part")
        try {
            context.contentResolver.openInputStream(uri)?.use { input ->
                tmp.outputStream().use { output ->
                    var total = 0L
                    val buf = ByteArray(1024 * 512)
                    while (true) {
                        val n = input.read(buf)
                        if (n < 0) break
                        output.write(buf, 0, n)
                        total += n
                    }
                }
            } ?: return 0
            if (tmp.length() == 0L) {
                tmp.delete()
                return 0
            }
            if (destination.exists()) destination.delete()
            if (!tmp.renameTo(destination)) {
                tmp.copyTo(destination, overwrite = true)
                tmp.delete()
            }
            return destination.length()
        } catch (e: IOException) {
            tmp.delete()
            return 0
        }
    }

    /**
     * Derive a display name for a picked document.
     */
    fun queryDisplayName(context: Context, uri: Uri, fallback: String): String {
        return try {
            context.contentResolver.query(uri, null, null, null, null)?.use { cursor ->
                val idx = cursor.getColumnIndex(android.provider.OpenableColumns.DISPLAY_NAME)
                if (idx >= 0 && cursor.moveToFirst()) cursor.getString(idx) else fallback
            } ?: fallback
        } catch (e: Exception) {
            fallback
        }
    }

    /**
     * Make a file name safe for the Mac shared folder: keep only characters
     * that both file systems accept, and never return a dot-file (extfs
     * hides those from Mac OS, so the file would be invisible on the Mac).
     * Names are also capped at 31 characters (the Mac OS limit).
     */
    fun sanitizeFileName(name: String): String {
        var cleaned = name.replace(Regex("[^A-Za-z0-9._ ()-]"), "_")
        cleaned = cleaned.trimStart('.').replace(Regex("^_+"), "")
        if (cleaned.isBlank()) return "file"
        // Keep the extension: truncate the base, not the suffix
        val dot = cleaned.lastIndexOf('.')
        return if (dot > 0 && cleaned.length > 31) {
            val ext = cleaned.substring(dot)
            val base = cleaned.substring(0, dot).take(31 - ext.length).trimEnd()
            (base + ext).ifBlank { "file" }
        } else if (dot <= 0 && cleaned.length > 31) {
            cleaned.take(31).trimEnd()
        } else {
            cleaned
        }
    }

    /** Boot log written by the native side (null if no boot happened yet). */
    fun bootLogFile(context: Context): File? =
        File(vmdir(context), "boot.log").takeIf { it.exists() && it.length() > 0 }

    /**
     * Cheap heuristic: does this look like a Mac disk image at all?
     * Checks for a Driver Descriptor Map ("ER" at 0), an Apple Partition
     * Map ("PM" at 512) or an HFS/HFS+ volume header ("BD"/"H+"/"HX" at
     * 1024). Random files (photos, PDFs...) fail all three, and the Mac
     * would try to mount them as garbage disks - which can hang the boot.
     */
    fun looksLikeMacDisk(file: File): Boolean {
        if (file.length() < 1024 + 2) return false
        return try {
            java.io.RandomAccessFile(file, "r").use { raf ->
                fun sig(off: Long): Int {
                    raf.seek(off)
                    return raf.read() shl 8 or raf.read()
                }
                val dd = sig(0)
                if (dd == 0x4552) return true            // "ER" driver descriptor map
                if (file.length() >= 512 + 2 && sig(512) == 0x504d) return true  // "PM" partition map
                val vh = sig(1024)
                vh == 0x4244 || vh == 0x482b || vh == 0x4858  // "BD" HFS, "H+"/"HX" HFS+
            }
        } catch (e: IOException) {
            true // unreadable? don't block the import, the boot log will tell
        }
    }

    /** Avoid overwriting: "name.ext" -> "name (2).ext", "name (3).ext", … */
    fun uniqueDestination(dir: File, name: String): File {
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

    /**
     * Write the textual preferences file read by the native side.
     * This is regenerated right before every boot so it always matches
     * the current UI settings.
     */
    fun writePrefs(context: Context, config: BootConfig) {
        ensureLayout(context)
        // Boot from the CD when explicitly requested, or automatically
        // when there is nothing bootable on a hard disk but a CD image
        // is attached (the fresh-install scenario).
        val bootFromCd = config.bootFromCd ||
                (!hasBootableHardDisk(context) && hasCdImage(context))
        val sb = StringBuilder()
        sb.append("# SheepShaver for Android - generated by the app, do not edit\n")
        if (hasRom(context)) {
            sb.append("rom ").append(romFile(context).absolutePath).append('\n')
        }
        for (disk in listDisks(context)) {
            if (isCdImage(disk.name)) {
                sb.append("cdrom ").append(disk.absolutePath).append('\n')
            } else {
                sb.append("disk ").append(disk.absolutePath).append('\n')
            }
        }
        sb.append("screen win/").append(config.screenWidth).append('/').append(config.screenHeight).append('\n')
        sb.append("ramsize ").append(config.ramSizeMb * 1024 * 1024).append('\n')
        sb.append("frameskip ").append(config.frameskip).append('\n')
        sb.append("nosound ").append(if (config.soundEnabled) "false" else "true").append('\n')
        sb.append("nonet ").append(if (config.networkEnabled) "false" else "true").append('\n')
        if (config.sharedFolderEnabled) {
            // Mounted by the extfs driver as the "Android" volume on the
            // Mac desktop (files in both directions).
            sb.append("extfs ").append(sharedDir(context).absolutePath).append('\n')
            if (config.fastSharedBoot) {
                // Large files report a generic Finder type so the Mac does
                // not read/decode them for preview icons during startup
                sb.append("extfs_generic_icons true\n")
            }
        } else {
            sb.append("extfs \n")
        }
        if (bootFromCd) {
            // CDROMRefNum of the disk/cdrom driver: boots from the
            // attached CD image instead of the first hard disk.
            sb.append("bootdriver -62\n")
        } else {
            sb.append("bootdriver 0\n")
        }
        sb.append("bootdrive 0\n")
        sb.append("ignoresegv ").append(if (config.ignoreSegv) "true" else "false").append('\n')
        sb.append("ignoreillegal ").append(if (config.ignoreIllegal) "true" else "false").append('\n')
        if (config.cpuClockMhz > 0) {
            sb.append("cpuclock ").append(config.cpuClockMhz).append('\n')
        }
        prefsFile(context).writeText(sb.toString())
    }

    /** Snapshot of everything that goes into the prefs file. */
    data class BootConfig(
        val ramSizeMb: Int,
        val screenWidth: Int,
        val screenHeight: Int,
        val frameskip: Int,
        val soundEnabled: Boolean,
        val ignoreSegv: Boolean,
        val ignoreIllegal: Boolean,
        val cpuClockMhz: Int,
        val sharedFolderEnabled: Boolean = true,
        val fastSharedBoot: Boolean = true,
        val bootFromCd: Boolean = false,
        /** slirp NAT networking (Mac gets 10.0.2.15 via DHCP). */
        val networkEnabled: Boolean = false,
    )
}
