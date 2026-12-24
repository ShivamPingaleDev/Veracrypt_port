package dev.shivampingale.vcport

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.provider.OpenableColumns
import android.webkit.MimeTypeMap
import androidx.core.app.ShareCompat
import androidx.core.content.FileProvider
import java.io.File

/**
 * System share. A decrypted file is a temp the caller wipes. Share encrypted
 * file sends the locked container as-is, with no password attached.
 */
object ShareHelper {
    fun authority(context: Context): String = "${context.packageName}.share"

    fun shareDir(context: Context): File {
        return File(context.cacheDir, "share").apply { mkdirs() }
    }

    fun inboxDir(context: Context): File {
        return File(context.cacheDir, "inbox").apply { mkdirs() }
    }

    fun safeName(name: String): String {
        // #35: "." and ".." would name the folder itself or its parent.
        val flat = name.replace(Regex("[\\\\/\\x00]+"), "_")
        return if (flat.isEmpty() || flat == "." || flat == "..") "file" else flat
    }

    fun mimeFor(name: String): String {
        val ext = name.substringAfterLast('.', "").lowercase()
        if (ext.isEmpty()) return "application/octet-stream"
        return MimeTypeMap.getSingleton().getMimeTypeFromExtension(ext)
            ?: when (ext) {
                "hc", "tc", "vera" -> "application/octet-stream"
                else -> "application/octet-stream"
            }
    }

    fun uriFor(context: Context, file: File): Uri {
        return FileProvider.getUriForFile(context, authority(context), file)
    }

    fun shareFiles(context: Context, files: List<File>, title: String = "Share") {
        if (files.isEmpty()) return
        val staged = files.mapNotNull { stageInShareDir(context, it) }
        if (staged.isEmpty()) return
        shareUris(context, staged.map { uriFor(context, it) }, title, staged.firstOrNull()?.let { mimeFor(it.name) })
    }

    /** FileProvider only exposes cache/share/. Copy here before any share Intent. */
    fun stageInShareDir(context: Context, file: File): File? {
        if (!file.isFile) return null
        val dir = shareDir(context)
        var dest = File(dir, safeName(file.name).ifEmpty { "file.bin" })
        if (dest.exists() && dest.canonicalPath != file.canonicalPath) {
            dest = File(dir, "${System.nanoTime()}-${safeName(file.name)}")
        }
        if (dest.canonicalPath == file.canonicalPath) return file
        return try {
            file.inputStream().use { input -> dest.outputStream().use { input.copyTo(it) } }
            dest
        } catch (_: Exception) {
            dest.delete()
            null
        }
    }

    fun shareUris(
        context: Context,
        uris: List<Uri>,
        title: String = "Share encrypted file",
        mime: String? = null
    ) {
        if (uris.isEmpty()) return
        val type = mime ?: "application/octet-stream"
        val builder = ShareCompat.IntentBuilder(context)
            .setType(type)
            .setChooserTitle(title)
        uris.forEach { builder.addStream(it) }
        val intent = builder.createChooserIntent()
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        try {
            context.startActivity(intent)
        } catch (_: Exception) {
        }
    }

    fun sanitizeKeyfileName(raw: String): String {
        var name = safeName(raw.trim()).substringAfterLast('/').substringAfterLast('\\')
        if (name.isEmpty() || name == "." || name == "..") return "keyfile.bin"
        return name.take(120)
    }

    fun displayName(context: Context, uri: Uri): String? {
        return context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { cursor ->
            if (cursor.moveToFirst()) {
                val idx = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                if (idx >= 0) cursor.getString(idx) else null
            } else null
        } ?: uri.lastPathSegment
    }

    fun persistRead(context: Context, uri: Uri) {
        // High-threat: do not persist URI grants across reboots (SAF leftover on seizure).
        try {
            context.contentResolver.releasePersistableUriPermission(
                uri,
                Intent.FLAG_GRANT_READ_URI_PERMISSION
            )
        } catch (_: Exception) {
        }
    }

    fun copyIncoming(context: Context, uri: Uri, nameHint: String?): File? =
        copyIncomingBounded(context, uri, nameHint).first

    /**
     * Any app can send us a link. Opened in this process, a file:// link or
     * one to our own providers would read VC Port's private files, so only
     * another app's content:// link is accepted. The authority may carry a
     * "user@" prefix; compare what follows it.
     */
    fun isForeignContent(packageName: String, scheme: String?, authority: String?): Boolean {
        if (!scheme.equals("content", ignoreCase = true)) return false
        val host = authority?.substringAfterLast('@')?.lowercase().orEmpty()
        val own = packageName.lowercase()
        return host.isNotEmpty() && host != own && !host.startsWith("$own.")
    }

    /**
     * #15: the exported SEND / VIEW path. Declared size and free space are
     * checked first, the copy stops at [IncomingCopy.budget], every arrival
     * gets its own folder (no name clash with an earlier one), and a refused
     * or failed copy leaves nothing behind.
     */
    fun copyIncomingBounded(
        context: Context,
        uri: Uri,
        nameHint: String?,
        allowOwnFiles: Boolean = false,
    ): Pair<File?, IncomingCopy.Outcome> {
        if (!allowOwnFiles && !isForeignContent(context.packageName, uri.scheme, uri.authority)) {
            return null to IncomingCopy.Outcome.FAILED
        }
        val resolver = context.contentResolver
        var queried: String? = null
        var declared: Long? = null
        try {
            resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE), null, null, null)?.use { cursor ->
                if (cursor.moveToFirst()) {
                    val n = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                    if (n >= 0) queried = cursor.getString(n)
                    val s = cursor.getColumnIndex(OpenableColumns.SIZE)
                    if (s >= 0 && !cursor.isNull(s)) declared = cursor.getLong(s).takeIf { it >= 0 }
                }
            }
        } catch (_: Exception) {
        }
        val name = safeName(nameHint ?: queried ?: uri.lastPathSegment ?: "incoming.bin")
        val inbox = inboxDir(context)
        val limit = IncomingCopy.budget(inbox.usableSpace)
        if (declared != null && declared!! > limit) return null to IncomingCopy.Outcome.TOO_LARGE
        val slot = File(inbox, "in-" + java.util.UUID.randomUUID().toString()).apply { mkdirs() }
        val dest = File(slot, name)
        val outcome = try {
            resolver.openInputStream(uri)?.use { input ->
                IncomingCopy.copy(input, declared, limit, dest)
            } ?: IncomingCopy.Outcome.FAILED
        } catch (_: Exception) {
            IncomingCopy.Outcome.FAILED
        }
        if (outcome != IncomingCopy.Outcome.OK) {
            Hardening.wipeFile(slot)
            return null to outcome
        }
        return dest to outcome
    }

    fun sanitizeDisguiseName(raw: String): String {
        val trimmed = raw.trim()
        if (trimmed.isEmpty() || trimmed == "." || trimmed == "..") return "volume.hc"
        var name = safeName(trimmed).substringAfterLast('/').substringAfterLast('\\')
        if (name.isEmpty() || name == "." || name == "..") return "volume.hc"
        if (name.lowercase().endsWith(".vcpw")) name = name.dropLast(5)
        if (name.isEmpty()) return "volume.hc"
        return name.take(120)
    }

    val DISGUISE_NAMES = listOf(
        "volume.hc",
        "photo.jpg",
        "image.png",
        "clip.mp4",
        "notes.pdf",
        "model.safetensors",
        "adapter.lora",
        "weights.bin"
    )

    fun looksLikeContainer(name: String): Boolean {
        val lower = name.lowercase()
        return lower.endsWith(".hc") || lower.endsWith(".tc") || lower.endsWith(".vera")
    }
}
