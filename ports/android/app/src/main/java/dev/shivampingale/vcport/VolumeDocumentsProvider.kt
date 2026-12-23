package dev.shivampingale.vcport

import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbManager
import android.os.CancellationSignal
import android.os.ParcelFileDescriptor
import android.provider.DocumentsContract
import android.provider.DocumentsProvider
import java.io.File
import java.io.FileNotFoundException
import java.security.SecureRandom

/**
 * Experimental DocumentsProvider so Files / Gallery can browse an unlocked
 * volume. This is a seizure leak compared to master. Opt-in per session.
 *
 * Feature idea from OTG Master by moylali
 * (https://github.com/moylali/OTGMaster, GPL-2.0-or-later). This file is
 * new Apache-2.0 code in VC Port, not a copy of that tree.
 */
class VolumeDocumentsProvider : DocumentsProvider() {
    override fun onCreate(): Boolean = true

    override fun queryRoots(projection: Array<out String>?): android.database.Cursor {
        val cols = projection ?: arrayOf(
            DocumentsContract.Root.COLUMN_ROOT_ID,
            DocumentsContract.Root.COLUMN_DOCUMENT_ID,
            DocumentsContract.Root.COLUMN_TITLE,
            DocumentsContract.Root.COLUMN_FLAGS,
            DocumentsContract.Root.COLUMN_MIME_TYPES
        )
        val cursor = android.database.MatrixCursor(cols)
        val ctx = context
        if (ctx != null) {
            cursor.setNotificationUri(
                ctx.contentResolver,
                DocumentsContract.buildRootsUri("${ctx.packageName}.documents")
            )
        }
        if (!OtgMountShare.shareWithFiles) return cursor
        for (root in OtgMountShare.roots()) {
            val row = cursor.newRow()
            for (col in cols) {
                when (col) {
                    DocumentsContract.Root.COLUMN_ROOT_ID -> row.add(root.id)
                    DocumentsContract.Root.COLUMN_DOCUMENT_ID -> row.add(docId(root.id, ""))
                    DocumentsContract.Root.COLUMN_TITLE -> row.add("VC Port · ${root.label}")
                    DocumentsContract.Root.COLUMN_ICON -> row.add(R.mipmap.ic_launcher)
                    DocumentsContract.Root.COLUMN_FLAGS -> row.add(
                        DocumentsContract.Root.FLAG_LOCAL_ONLY or
                            DocumentsContract.Root.FLAG_SUPPORTS_IS_CHILD
                    )
                    DocumentsContract.Root.COLUMN_MIME_TYPES -> row.add("*/*")
                    else -> row.add(null)
                }
            }
        }
        return cursor
    }

    override fun queryDocument(documentId: String, projection: Array<out String>?): android.database.Cursor {
        val cols = docCols(projection)
        val cursor = android.database.MatrixCursor(cols)
        if (!OtgMountShare.shareWithFiles) return cursor
        val (_, handle, path) = parse(documentId)
        if (path.isEmpty()) {
            addDoc(cursor, cols, documentId, "/", true, 0L)
            return cursor
        }
        val parent = parentOf(path)
        val name = path.substringAfterLast('/')
        val entries = NativeBridge.listDir(handle, parent).mapNotNull { parseLine(it) }
        val hit = entries.firstOrNull { it.first == name }
        if (hit != null) addDoc(cursor, cols, documentId, hit.first, hit.second, hit.third)
        return cursor
    }

    override fun queryChildDocuments(
        parentDocumentId: String,
        projection: Array<out String>?,
        sortOrder: String?
    ): android.database.Cursor {
        val cols = docCols(projection)
        val cursor = android.database.MatrixCursor(cols)
        if (!OtgMountShare.shareWithFiles) return cursor
        val (rootId, handle, path) = parse(parentDocumentId)
        val listed = NativeBridge.listDir(handle, path.ifEmpty { "/" })
        for (line in listed) {
            val e = parseLine(line) ?: continue
            // #74 #35: a crafted name holding "/", "\\" or ".." is not offered to
            // other apps; its document id would name a different entry.
            if (!EntryName.isSafe(e.first)) continue
            addDoc(cursor, cols, docId(rootId, join(path, e.first)), e.first, e.second, e.third)
        }
        return cursor
    }

    override fun openDocument(
        documentId: String,
        mode: String,
        signal: CancellationSignal?
    ): ParcelFileDescriptor {
        if (!OtgMountShare.shareWithFiles) throw IllegalStateException("sharing off")
        val (_, handle, path) = parse(documentId)
        if (path.isEmpty()) throw IllegalArgumentException("folder")
        val ctx = context ?: throw IllegalStateException("provider")
        val dest = File(ctx.cacheDir, "share").apply { mkdirs() }
        // #28: one fresh random name per open. The name used to be the
        // basename, so notes.txt from two folders shared one cache file and
        // the second open truncated it under the first reader. The display
        // name comes from queryDocument, not from this file.
        val out = ProviderTemp.newFile(dest)
        val rc = try {
            NativeBridge.exportFile(handle, path, out.absolutePath)
        } catch (_: Throwable) {
            -1
        }
        if (rc != 0 || !out.isFile) {
            Hardening.wipeFile(out)
            throw FileNotFoundException("export $rc")
        }
        return try {
            // Wipe this exact file (overwrite, then delete) once the reader
            // closes its descriptor. Panic and lock still wipe all of share/.
            ParcelFileDescriptor.open(out, ParcelFileDescriptor.MODE_READ_ONLY, ProviderTemp.handler) {
                Hardening.wipeFile(out)
            }
        } catch (e: Throwable) {
            Hardening.wipeFile(out)
            throw FileNotFoundException("open ${e.javaClass.simpleName}")
        }
    }

    override fun isChildDocument(parentDocumentId: String, documentId: String): Boolean {
        val parent = splitId(parentDocumentId) ?: return false
        val child = splitId(documentId) ?: return false
        if (parent.first != child.first) return false
        if (parent.second.isEmpty()) return true
        return child.second == parent.second || child.second.startsWith(parent.second + "/")
    }

    private fun docCols(projection: Array<out String>?) = projection ?: arrayOf(
        DocumentsContract.Document.COLUMN_DOCUMENT_ID,
        DocumentsContract.Document.COLUMN_DISPLAY_NAME,
        DocumentsContract.Document.COLUMN_MIME_TYPE,
        DocumentsContract.Document.COLUMN_FLAGS,
        DocumentsContract.Document.COLUMN_SIZE
    )

    private fun addDoc(
        cursor: android.database.MatrixCursor,
        cols: Array<out String>,
        id: String,
        name: String,
        dir: Boolean,
        size: Long
    ) {
        val row = cursor.newRow()
        for (col in cols) {
            when (col) {
                DocumentsContract.Document.COLUMN_DOCUMENT_ID -> row.add(id)
                DocumentsContract.Document.COLUMN_DISPLAY_NAME -> row.add(name)
                DocumentsContract.Document.COLUMN_MIME_TYPE -> row.add(
                    if (dir) DocumentsContract.Document.MIME_TYPE_DIR else "application/octet-stream"
                )
                DocumentsContract.Document.COLUMN_FLAGS -> row.add(
                    if (dir) DocumentsContract.Document.FLAG_DIR_SUPPORTS_CREATE else 0
                )
                DocumentsContract.Document.COLUMN_SIZE -> row.add(if (dir) null else size)
                else -> row.add(null)
            }
        }
    }

    /**
     * Document IDs are "<root token>:<path>". The token is random per mount
     * and maps to the native handle only inside this process, so IDs never
     * carry a native pointer, and an ID for a closed or made-up volume is
     * refused instead of reaching native code.
     */
    private fun parse(documentId: String): Triple<String, Long, String> {
        val (rootId, path) = splitId(documentId)
            ?: throw FileNotFoundException("bad document id")
        val handle = OtgMountShare.handleFor(rootId)
            ?: throw FileNotFoundException("volume not shared")
        return Triple(rootId, handle, path)
    }

    private fun splitId(documentId: String): Pair<String, String>? {
        val colon = documentId.indexOf(':')
        if (colon <= 0) return null
        val path = documentId.substring(colon + 1)
        if (path.isNotEmpty() && path.split('/').any { !EntryName.isSafe(it) }) return null
        return documentId.substring(0, colon) to path
    }

    private fun docId(rootId: String, path: String) = "$rootId:$path"

    private fun join(dir: String, name: String) = if (dir.isEmpty()) name else "$dir/$name"

    private fun parentOf(path: String): String {
        val slash = path.lastIndexOf('/')
        return if (slash <= 0) "/" else path.substring(0, slash)
    }

    private fun parseLine(line: String): Triple<String, Boolean, Long>? {
        val parts = EntryName.splitListing(line) ?: return null
        if (parts[0] == "!error!" || parts[0] == "!truncated!") return null
        return Triple(parts[0], parts.getOrNull(1) == "1", parts.getOrNull(2)?.toLongOrNull() ?: 0L)
    }
}

object OtgMountShare {
    /** [id] is an opaque random token, never derived from [handle]. */
    data class Root(val id: String, val handle: Long, val label: String)

    @Volatile
    var shareWithFiles: Boolean = false

    private val live = mutableListOf<Root>()

    @Synchronized
    fun publish(roots: List<Root>) {
        live.clear()
        live.addAll(roots)
    }

    @Synchronized
    fun roots(): List<Root> = live.toList()

    @Synchronized
    fun handleFor(rootId: String): Long? = live.firstOrNull { it.id == rootId }?.handle

    private val random = SecureRandom()

    /** Tokens stay the same while a volume stays mounted, so Files keeps its place. */
    private val tokens = HashMap<Long, String>()

    @Synchronized
    fun tokenFor(handle: Long): String = tokens.getOrPut(handle) {
        val b = ByteArray(16)
        random.nextBytes(b)
        "r" + b.joinToString("") { "%02x".format(it) }
    }

    /** Forget tokens of volumes no longer mounted, so a reused handle gets a new one. */
    @Synchronized
    fun retainTokens(handles: Collection<Long>) {
        tokens.keys.retainAll(handles.toSet())
    }

    fun notify(context: android.content.Context) {
        val uri = DocumentsContract.buildRootsUri("${context.packageName}.documents")
        context.contentResolver.notifyChange(uri, null)
    }
}

/** Provider export temps: random names, wiped on a background looper (#28). */
internal object ProviderTemp {
    private val random = SecureRandom()
    private val thread = android.os.HandlerThread("vc-provider-wipe").apply { start() }
    val handler = android.os.Handler(thread.looper)

    fun newName(): String {
        val b = ByteArray(16)
        random.nextBytes(b)
        return "prov-" + b.joinToString("") { "%02x".format(it.toInt() and 0xFF) }
    }

    fun newFile(dir: File): File {
        while (true) {
            val f = File(dir, newName())
            if (f.createNewFile()) return f
        }
    }
}
