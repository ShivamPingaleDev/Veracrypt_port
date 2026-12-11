package dev.shivampingale.vcport

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.provider.DocumentsContract
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.io.FileInputStream
import java.io.RandomAccessFile

/**
 * Medium bundle 4 (plaintext leaks), matching iOS PlaintextLeakTests:
 *  - #29 a preview over the cap never writes plaintext; a large plaintext
 *        temp is overwritten, not only unlinked.
 *  - #28 two files with the same name in different folders open through
 *        the Files provider as their own bytes, and each temp is wiped
 *        when its reader closes.
 *  - #60 Dismount clears the generated password this app copied, and only it.
 *  - #30 image and PDF budgets: PreviewBudgetTest (JVM) and here a
 *        header-only image that declares 10 gigapixels.
 * #65 #31 #20 are iOS-only (Android preview text is not selectable, there
 * is no PDF link handling in PdfRenderer, and FLAG_SECURE covers Recents).
 */
@RunWith(AndroidJUnit4::class)
class PlaintextLeakTest {
    @get:Rule
    val rule = createAndroidComposeRule<MainActivity>()

    private val ctx get() = InstrumentationRegistry.getInstrumentation().targetContext
    private val pw = "plaintext-leak-pw-1"

    private fun work(name: String): File = File(ctx.filesDir, "leak-$name").apply {
        deleteRecursively()
        mkdirs()
    }

    private fun volume(dir: File, fs: String, size: Long): Long {
        NativeBridge.resetEntropy()
        NativeBridge.addEntropy(ByteArray(256) { (it * 7).toByte() })
        val vol = File(dir, "leak-$fs.hc")
        assertEquals(
            "create", 0,
            NativeBridge.createVolume(
                vol.absolutePath, pw, 1, size, "AES", "HMAC-SHA-512",
                emptyArray(), "", 0, 0L, emptyArray(), fs
            )
        )
        val h = NativeBridge.openVolume(vol.absolutePath, pw, 1, false, emptyArray(), false)
        assertTrue("open", NativeBridge.isOpen(h))
        return h
    }

    private fun pattern(file: File, bytes: Long) {
        val chunk = ByteArray(1 shl 20) { ((it * 31 + 7) or 1).toByte() }
        RandomAccessFile(file, "rw").use { raf ->
            var left = bytes
            while (left > 0) {
                val n = minOf(left, chunk.size.toLong()).toInt()
                raf.write(chunk, 0, n)
                left -= n
            }
        }
    }

    @Test
    fun previewOverCapWritesNothing() {
        val dir = work("cap")
        val h = volume(dir, "exFAT", 80L shl 20)
        try {
            val big = File(dir, "BIG.TXT")
            pattern(big, InAppPreview.MAX_BYTES + 4096)
            assertEquals(0, NativeBridge.importFile(h, "/", big.absolutePath, "BIG.TXT"))
            big.delete()
            val (file, rc) = InAppPreview.materializeResult(ctx, h, "BIG.TXT", "BIG.TXT")
            assertNull(file)
            assertEquals(InAppPreview.RC_TOO_LARGE, rc)
            val left = InAppPreview.dir(ctx).listFiles()?.map { it.name } ?: emptyList()
            assertTrue("nothing of the over-cap file is on disk: $left", left.isEmpty())

            val small = File(dir, "SMALL.TXT").apply { writeText("under the cap\n") }
            assertEquals(0, NativeBridge.importFile(h, "/", small.absolutePath, "SMALL.TXT"))
            val (ok, okRc) = InAppPreview.materializeResult(ctx, h, "SMALL.TXT", "SMALL.TXT")
            assertEquals(0, okRc)
            assertEquals("under the cap\n", ok!!.readText())
            InAppPreview.wipe(ctx)
            assertFalse(File(ctx.cacheDir, InAppPreview.DIR).exists())
        } finally {
            NativeBridge.closeVolume(h)
            dir.deleteRecursively()
        }
    }

    @Test
    fun largePlaintextIsOverwrittenNotOnlyUnlinked() {
        val dir = File(ctx.cacheDir, "share").apply { mkdirs() }
        val file = File(dir, "leak-large.bin")
        val size = (64L shl 20) + (3L shl 20)
        pattern(file, size)
        FileInputStream(file).channel.use { reader ->
            Hardening.wipeFile(file)
            assertFalse("the name is gone at once", file.exists())
            val deadline = System.currentTimeMillis() + 30_000
            var zero = false
            val head = java.nio.ByteBuffer.allocate(4096)
            val tail = java.nio.ByteBuffer.allocate(4096)
            while (!zero && System.currentTimeMillis() < deadline) {
                head.clear(); tail.clear()
                reader.read(head, 0L)
                reader.read(tail, size - 4096)
                zero = head.array().all { it == 0.toByte() } && tail.array().all { it == 0.toByte() }
                if (!zero) Thread.sleep(200)
            }
            assertTrue("a plaintext temp over 64 MiB is overwritten, not only unlinked", zero)
        }
    }

    @Test
    fun providerSameNameInTwoFoldersKeepsEachFile() {
        val dir = work("provider")
        val h = volume(dir, "FAT", 4L shl 20)
        val token = OtgMountShare.tokenFor(h)
        try {
            assertEquals(0, NativeBridge.mkdir(h, "/", "A"))
            assertEquals(0, NativeBridge.mkdir(h, "/", "B"))
            val a = File(dir, "a.txt").apply { writeText("contents of A/notes.txt") }
            val b = File(dir, "b.txt").apply { writeText("B has other text, longer than A's") }
            assertEquals(0, NativeBridge.importFile(h, "A", a.absolutePath, "notes.txt"))
            assertEquals(0, NativeBridge.importFile(h, "B", b.absolutePath, "notes.txt"))
            OtgMountShare.shareWithFiles = true
            OtgMountShare.publish(listOf(OtgMountShare.Root(token, h, "leak")))
            val authority = "${ctx.packageName}.documents"
            val uriA = DocumentsContract.buildDocumentUri(authority, "$token:A/notes.txt")
            val uriB = DocumentsContract.buildDocumentUri(authority, "$token:B/notes.txt")
            val share = File(ctx.cacheDir, "share")
            val pfdA = ctx.contentResolver.openFileDescriptor(uriA, "r")!!
            val pfdB = ctx.contentResolver.openFileDescriptor(uriB, "r")!!
            val readA = FileInputStream(pfdA.fileDescriptor).readBytes().decodeToString()
            val readB = FileInputStream(pfdB.fileDescriptor).readBytes().decodeToString()
            assertEquals("A/notes.txt is its own bytes while B is open", "contents of A/notes.txt", readA)
            assertEquals("B has other text, longer than A's", readB)
            val temps = { share.listFiles()?.filter { it.name.startsWith("prov-") } ?: emptyList() }
            assertEquals("one temp per open, never shared", 2, temps().size)
            pfdA.close()
            pfdB.close()
            val deadline = System.currentTimeMillis() + 10_000
            while (temps().isNotEmpty() && System.currentTimeMillis() < deadline) Thread.sleep(100)
            assertTrue("each temp is wiped when its reader closes", temps().isEmpty())
        } finally {
            OtgMountShare.shareWithFiles = false
            OtgMountShare.publish(emptyList())
            NativeBridge.closeVolume(h)
            dir.deleteRecursively()
        }
    }

    @Test
    fun dismountClearsOwnCopiedPassword() {
        val clipboard = ctx.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        rule.runOnUiThread {
            SensitiveClipboard.copyOnce(rule.activity, "generated-password-for-test")
        }
        rule.waitForIdle()
        assertTrue(SensitiveClipboard.holdsOwn())
        rule.runOnUiThread { rule.activity.closeOpenVolumes("Dismounted. Session cleared.") }
        rule.waitForIdle()
        assertFalse("Dismount clears the copied password before the 30 s timer", SensitiveClipboard.holdsOwn())
        rule.runOnUiThread {
            val clip = clipboard.primaryClip
            val text = clip?.takeIf { it.itemCount > 0 }?.getItemAt(0)?.text?.toString() ?: ""
            assertFalse(text.contains("generated-password-for-test"))
        }

        // The person's own copy is not ours: Dismount leaves it.
        rule.runOnUiThread {
            clipboard.setPrimaryClip(ClipData.newPlainText("note", "not from VC Port"))
            rule.activity.closeOpenVolumes("Dismounted. Session cleared.")
        }
        rule.waitForIdle()
        rule.runOnUiThread {
            assertEquals("not from VC Port", clipboard.primaryClip?.getItemAt(0)?.text?.toString())
        }
    }

    @Test
    fun declaredGigapixelImageIsRefusedBeforeDecode() {
        val dir = work("img")
        val bomb = File(dir, "bomb.png").apply { writeBytes(pngHeaderOnly(100_000, 100_000)) }
        assertTrue(bomb.length() < 100)
        assertNull(decodePreviewImage(bomb))
        dir.deleteRecursively()
    }

    private fun pngHeaderOnly(width: Int, height: Int): ByteArray {
        fun be32(v: Int) = byteArrayOf((v ushr 24).toByte(), (v ushr 16).toByte(), (v ushr 8).toByte(), v.toByte())
        fun chunk(type: String, body: ByteArray): ByteArray {
            val t = type.toByteArray()
            val crc = java.util.zip.CRC32().apply { update(t); update(body) }.value.toInt()
            return be32(body.size) + t + body + be32(crc)
        }
        val ihdr = be32(width) + be32(height) + byteArrayOf(8, 2, 0, 0, 0)
        return byteArrayOf(0x89.toByte(), 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A) +
            chunk("IHDR", ihdr) + chunk("IEND", ByteArray(0))
    }
}
