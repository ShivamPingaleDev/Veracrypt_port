package dev.shivampingale.vcport

import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTextReplacement
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/**
 * Medium bundle 2: an action must reach the entry shown, never another.
 *  - #78 a folder change clears the selection, and the folder only changes
 *        once its listing is in (Up, open folder, path-bar jump).
 *  - #82 an exFAT name with two dots opens, renames and deletes.
 * #74 / #35 (crafted names with "/" "\" "..") are covered natively in
 * vc_fs_integrity_test and by EntryNameTest; the app refuses such a name
 * before any path is built.
 */
@RunWith(AndroidJUnit4::class)
class WrongEntryTest {
    @get:Rule
    val rule = createAndroidComposeRule<MainActivity>()

    private val ctx get() = InstrumentationRegistry.getInstrumentation().targetContext
    private val pw = "wrong-entry-pw-1"

    private fun work(name: String): File = File(ctx.filesDir, "ui-entry-$name").apply {
        deleteRecursively()
        mkdirs()
    }

    private fun src(dir: File, name: String, body: String): File =
        File(dir, name).apply { writeText(body) }

    /** Build the volume natively, before the app sees it. */
    private fun makeVolume(dir: File, fs: String, fill: (Long) -> Unit): File {
        NativeBridge.resetEntropy()
        NativeBridge.addEntropy(ByteArray(256) { (it * 7).toByte() })
        val vol = File(dir, "entry-$fs.hc")
        assertEquals(
            "create $fs volume", 0,
            NativeBridge.createVolume(
                vol.absolutePath, pw, 1, 4L shl 20, "AES", "HMAC-SHA-512",
                emptyArray(), "", 0, 0L, emptyArray(), fs
            )
        )
        val h = NativeBridge.openVolume(vol.absolutePath, pw, 1, false, emptyArray(), false)
        assertTrue("open to fill", NativeBridge.isOpen(h))
        fill(h)
        NativeBridge.flushVolume(h)
        NativeBridge.closeVolume(h)
        return vol
    }

    private fun waitUntil(what: String, timeoutMs: Long = 60_000, cond: () -> Boolean) {
        try {
            rule.waitUntil(timeoutMs) { !rule.activity.busyState.value && cond() }
        } catch (e: androidx.compose.ui.test.ComposeTimeoutException) {
            throw AssertionError("Timed out: $what. Status: '${rule.activity.testingStatus()}'", e)
        }
        rule.waitForIdle()
    }

    private fun mount(vol: File) {
        rule.activity.testingSelectContainer(vol)
        rule.waitForIdle()
        rule.onNodeWithTag("tab_volume").performClick()
        rule.waitForIdle()
        rule.onNodeWithTag("volume_password").performScrollTo().performTextReplacement(pw)
        rule.onNodeWithTag("volume_pim").performScrollTo().performTextReplacement("1")
        rule.onNodeWithTag("open_volume").performScrollTo().performClick()
        waitUntil("mounted", 120_000) { rule.activity.testingStatus().contains("Mounted in this app", ignoreCase = true) }
    }

    private fun names() = rule.activity.testingEntryNames()

    @Test
    fun upClearsSelectionAndDeleteDoesNotHitTheParentTwin() {
        val dir = work("up")
        val vol = makeVolume(dir, "FAT") { h ->
            assertEquals(0, NativeBridge.mkdir(h, "/", "sub"))
            assertEquals(0, NativeBridge.importFile(h, "/", src(dir, "a", "root-twin\n").absolutePath, "same.txt"))
            assertEquals(0, NativeBridge.importFile(h, "sub", src(dir, "b", "sub-copy\n").absolutePath, "same.txt"))
        }
        mount(vol)
        rule.activity.testingOpenDir("sub")
        waitUntil("listing of sub") { rule.activity.testingDirPath() == "sub" && names() == listOf("same.txt") }
        rule.activity.testingSelectNames(setOf("same.txt"))
        rule.waitForIdle()
        rule.activity.testingGoParent()
        waitUntil("back at root") { rule.activity.testingDirPath() == "" && "sub" in names() }
        assertEquals("Up clears the selection (#78)", emptySet<String>(), rule.activity.testingSelectedNames())
        rule.activity.testingDeleteSelected()
        waitUntil("delete refused") { rule.activity.testingStatus().contains("Tap a file or folder") }
        assertTrue("root same.txt still listed", "same.txt" in names())
        val rootCopy = File(dir, "root-out.txt")
        assertTrue(rule.activity.testingExportNamed("same.txt", rootCopy))
        assertEquals("root same.txt untouched", "root-twin\n", rootCopy.readText())
        rule.activity.testingOpenDir("sub")
        waitUntil("into sub again") { rule.activity.testingDirPath() == "sub" }
        assertEquals(emptySet<String>(), rule.activity.testingSelectedNames())
        rule.activity.testingGoToPath("")
        waitUntil("path-bar jump to root") { rule.activity.testingDirPath() == "" && "sub" in names() }
        assertEquals(emptySet<String>(), rule.activity.testingSelectedNames())
    }

    @Test
    fun failedListingKeepsTheFolderAndRows() {
        val dir = work("fail")
        val vol = makeVolume(dir, "FAT") { h ->
            assertEquals(0, NativeBridge.importFile(h, "/", src(dir, "a", "keep\n").absolutePath, "keep.txt"))
        }
        mount(vol)
        waitUntil("root listed") { "keep.txt" in names() }
        rule.activity.testingSelectNames(setOf("keep.txt"))
        rule.waitForIdle()
        rule.activity.testingGoToPath("no-such-folder")
        waitUntil("listing error shown") { rule.activity.testingStatus().contains("Could not", ignoreCase = true) }
        assertEquals("folder unchanged after a failed listing", "", rule.activity.testingDirPath())
        assertEquals(listOf("keep.txt"), names())
        assertEquals("selection cleared on any folder change", emptySet<String>(), rule.activity.testingSelectedNames())
    }

    @Test
    fun exfatTwoDotNamesWork() {
        val dir = work("dots")
        val vol = makeVolume(dir, "exFAT") { h ->
            assertEquals(0, NativeBridge.mkdir(h, "/", "a..b"))
            assertEquals(0, NativeBridge.importFile(h, "a..b", src(dir, "a", "dots\n").absolutePath, "x..y.txt"))
        }
        mount(vol)
        rule.activity.testingOpenDir("a..b")
        waitUntil("opened a..b (#82)") { rule.activity.testingDirPath() == "a..b" && names() == listOf("x..y.txt") }
        val out = File(dir, "exported.txt")
        assertTrue("export a..b/x..y.txt", rule.activity.testingExportNamed("x..y.txt", out))
        assertEquals("dots\n", out.readText())
        rule.activity.testingRenameNamed("x..y.txt", "z..w.txt")
        waitUntil("renamed") { names() == listOf("z..w.txt") }
        rule.activity.testingDeleteNamed("z..w.txt")
        waitUntil("deleted") { names().isEmpty() }
        rule.activity.testingGoParent()
        waitUntil("root") { rule.activity.testingDirPath() == "" && "a..b" in names() }
        rule.activity.testingSelectNames(setOf("a..b"))
        rule.waitForIdle()
        rule.activity.testingDeleteSelected()
        waitUntil("rmdir a..b") { "a..b" !in names() }
    }
}
