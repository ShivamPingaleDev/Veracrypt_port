package dev.shivampingale.vcport

import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/**
 * Medium bundle 3: FAT/exFAT silent corruption (#22 #50 #51 #70 #84).
 * The write ordering, rollback and whole-folder reads are native and are
 * fault-tested on the host (vc_fs_faults_test: every write, crash point,
 * flush and read of each operation, checked by an independent walker and
 * fsck). This runs the phone build of that code: a folder grows over many
 * clusters, takes renames to longer names, deletes and an rmdir, then is
 * reopened and read back byte for byte on FAT and exFAT. It also checks the
 * text the app shows for the new code -12 (folder damaged, nothing changed).
 */
@RunWith(AndroidJUnit4::class)
class FsWriteOrderTest {
    @get:Rule
    val rule = createAndroidComposeRule<MainActivity>()

    private val ctx get() = InstrumentationRegistry.getInstrumentation().targetContext
    private val pw = "write-order-pw-1"

    private fun work(name: String): File = File(ctx.filesDir, "fs-order-$name").apply {
        deleteRecursively()
        mkdirs()
    }

    private fun open(vol: File): Long {
        val h = NativeBridge.openVolume(vol.absolutePath, pw, 1, false, emptyArray(), false)
        assertTrue("open ${vol.name}", NativeBridge.isOpen(h))
        return h
    }

    private fun names(h: Long, dir: String): Map<String, Boolean> {
        val page = NativeBridge.listDir(h, dir, 0)
        page.firstOrNull { it.startsWith("!") }?.let { throw AssertionError("list $dir: $it") }
        return page.associate { line ->
            val parts = line.split('\t')
            parts[0] to (parts[1] == "1")
        }
    }

    private fun churn(fs: String) {
        val dir = work(fs)
        NativeBridge.resetEntropy()
        NativeBridge.addEntropy(ByteArray(256) { (it * 13).toByte() })
        val vol = File(dir, "order-$fs.hc")
        assertEquals(
            "create $fs", 0,
            NativeBridge.createVolume(
                vol.absolutePath, pw, 1, 4L shl 20, "AES", "HMAC-SHA-512",
                emptyArray(), "", 0, 0L, emptyArray(), fs
            )
        )
        val expected = sortedMapOf<String, String>()
        var h = open(vol)
        assertEquals(0, NativeBridge.mkdir(h, "/", "G"))
        val count = 120
        for (i in 0 until count) {
            val name = "file %03d with a longer name.txt".format(i)
            val body = "body-$fs-$i\n".repeat(1 + i % 5)
            val src = File(dir, "src").apply { writeText(body) }
            assertEquals("import $name", 0, NativeBridge.importFile(h, "G", src.absolutePath, name))
            expected[name] = body
        }
        assertEquals(0, NativeBridge.mkdir(h, "G", "inner"))
        for (i in 0 until count step 3) {
            val old = "file %03d with a longer name.txt".format(i)
            val neu = "renamed %03d to an even longer name than before so it needs more slots.txt".format(i)
            assertEquals("rename $old", 0, NativeBridge.renameFile(h, "G/$old", neu))
            expected[neu] = expected.remove(old)!!
        }
        for (i in 1 until count step 3) {
            val name = "file %03d with a longer name.txt".format(i)
            assertEquals("delete $name", 0, NativeBridge.deleteFile(h, "G/$name"))
            expected.remove(name)
        }
        assertEquals("rmdir inner", 0, NativeBridge.rmdir(h, "G/inner"))
        NativeBridge.flushVolume(h)
        NativeBridge.closeVolume(h)

        h = open(vol)
        try {
            val listed = names(h, "G")
            assertEquals("$fs folder lists exactly what is left", expected.keys, listed.keys)
            assertTrue("$fs no folders left in G", listed.values.none { it })
            for ((name, body) in expected) {
                val out = File(dir, "out")
                assertEquals("export $name", 0, NativeBridge.exportFile(h, "G/$name", out.absolutePath))
                assertEquals("$fs content of $name", body, out.readText())
            }
            assertEquals("$fs a name that is gone stays gone", true,
                NativeBridge.renameFile(h, "G/file 001 with a longer name.txt", "x.txt") != 0)
        } finally {
            NativeBridge.closeVolume(h)
            dir.deleteRecursively()
        }
    }

    @Test
    fun fatFolderChurnReadsBackAfterReopen() = churn("FAT")

    @Test
    fun exfatFolderChurnReadsBackAfterReopen() = churn("exFAT")

    @Test
    fun damagedFolderCodeSaysNothingChanged() {
        rule.waitForIdle()
        val a = rule.activity
        val texts = listOf(
            a.listErrorMessage(-12),
            a.importErrorMessage("x.txt", -12),
            a.extractErrorMessage("x.txt", -12)
        )
        for (t in texts) {
            assertTrue(t, t.contains("damaged"))
            assertTrue(t, t.endsWith("(code -12)"))
        }
        assertTrue(texts[0], texts[0].contains("Nothing was changed"))
        assertTrue(texts[1], texts[1].contains("nothing was changed"))
    }
}
