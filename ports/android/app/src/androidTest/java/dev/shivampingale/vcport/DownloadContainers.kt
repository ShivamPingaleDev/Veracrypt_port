package dev.shivampingale.vcport

import android.content.ContentValues
import android.content.Context
import android.net.Uri
import android.provider.MediaStore
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import java.io.File

/** Test containers in the phone's Download folder, each with DATA.BIN inside. All are removed by [removeAll]. */
class DownloadContainers(private val ctx: Context) {
    private val made = mutableMapOf<File, Uri>()

    fun uri(vol: File): Uri = made.getValue(vol)

    fun make(name: String, size: Long, fs: String, password: String, payload: ByteArray): File =
        make(name, size, fs, password) { it.writeBytes(payload) }

    /** [fill] writes what DATA.BIN will hold. */
    fun make(name: String, size: Long, fs: String, password: String, fill: (File) -> Unit): File {
        NativeBridge.resetEntropy()
        NativeBridge.addEntropy(ByteArray(256) { (it * 13).toByte() })
        val row = ContentValues().apply {
            put(MediaStore.MediaColumns.DISPLAY_NAME, "vcport-test-${System.nanoTime()}-$name")
            put(MediaStore.MediaColumns.MIME_TYPE, "application/octet-stream")
            put(MediaStore.MediaColumns.RELATIVE_PATH, "Download/")
            put(MediaStore.MediaColumns.IS_PENDING, 1)
        }
        val uri = ctx.contentResolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, row)!!
        val vol = pathOf(uri)
        made[vol] = uri
        // Makes the file. Creating it by path first fails with EEXIST on Android 17.
        ctx.contentResolver.openFileDescriptor(uri, "rw")!!.close()
        assertEquals(
            "create $name", 0,
            NativeBridge.createVolume(
                vol.absolutePath, password, 1, size, "AES", "HMAC-SHA-512",
                emptyArray(), "", 0, 0L, emptyArray(), fs
            )
        )
        val h = NativeBridge.openVolume(vol.absolutePath, password, 1, false, emptyArray(), false)
        assertTrue("open $name to fill it", NativeBridge.isOpen(h))
        val src = File(ctx.cacheDir, "download-src.bin")
        try {
            fill(src)
            assertEquals(0, NativeBridge.importFile(h, "/", src.absolutePath, "DATA.BIN"))
        } finally {
            NativeBridge.closeVolume(h)
            src.delete()
        }
        // Finished: Android gives it its final name and records its size.
        ctx.contentResolver.update(uri, ContentValues().apply { put(MediaStore.MediaColumns.IS_PENDING, 0) }, null, null)
        made.remove(vol)
        return pathOf(uri).also { made[it] = uri }
    }

    fun removeAll() {
        made.values.forEach { ctx.contentResolver.delete(it, null, null) }
        made.clear()
    }

    @Suppress("DEPRECATION") // The native code creates containers by path.
    private fun pathOf(uri: Uri): File =
        ctx.contentResolver.query(uri, arrayOf(MediaStore.MediaColumns.DATA), null, null, null)!!.use {
            assertTrue(it.moveToFirst())
            File(it.getString(0))
        }
}
