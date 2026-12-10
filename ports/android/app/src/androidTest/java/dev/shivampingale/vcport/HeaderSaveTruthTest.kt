package dev.shivampingale.vcport

import android.net.Uri
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTextReplacement
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.security.MessageDigest

/**
 * Medium bundle 1: the app must not report a save or password result that
 * did not happen. Every container here is picked "through Files": the app
 * works on a cache copy and the file in [work] is the person's file.
 *  - #44 a password change reaches the person's file before "Changed";
 *        a failed save says so and the old password still opens it.
 *  - #64 a file that arrives while a volume is mounted does not inherit the
 *        mounted volume's remembered password.
 *  - #55 rename, delete and wipe free space save to the person's file at once.
 *  - #80 a tool save that cannot write says "Could not save", never "Saved".
 */
@RunWith(AndroidJUnit4::class)
class HeaderSaveTruthTest {
    @get:Rule
    val rule = createAndroidComposeRule<MainActivity>()

    private val ctx get() = InstrumentationRegistry.getInstrumentation().targetContext

    private fun work(name: String): File = File(ctx.filesDir, "ui-truth-$name").apply {
        setWritable(true)
        deleteRecursively()
        mkdirs()
    }

    private fun makeVolume(dir: File, name: String, pw: String): File {
        NativeBridge.resetEntropy()
        NativeBridge.addEntropy(ByteArray(256) { (it * 13).toByte() })
        val vol = File(dir, name)
        assertEquals(
            "create volume",
            0,
            NativeBridge.createVolume(
                vol.absolutePath, pw, 1, 4L shl 20, "AES", "HMAC-SHA-512",
                emptyArray(), "", 0, 0L, emptyArray(), "FAT"
            )
        )
        return vol
    }

    private fun opens(vol: File, pw: String): Boolean {
        val h = NativeBridge.openVolume(vol.absolutePath, pw, 1, false, emptyArray(), true)
        if (!NativeBridge.isOpen(h)) return false
        NativeBridge.closeVolume(h)
        return true
    }

    private fun listing(vol: File, pw: String): List<String> {
        val h = NativeBridge.openVolume(vol.absolutePath, pw, 1, false, emptyArray(), true)
        assertTrue("source file opens with $pw", NativeBridge.isOpen(h))
        val names = NativeBridge.listDir(h, "/").map { it.substringBefore('\t') }
        NativeBridge.closeVolume(h)
        return names
    }

    private fun sha(f: File): String {
        val d = MessageDigest.getInstance("SHA-256")
        f.inputStream().use { input ->
            val buf = ByteArray(1 shl 16)
            while (true) {
                val n = input.read(buf)
                if (n < 0) break
                d.update(buf, 0, n)
            }
        }
        return d.digest().joinToString("") { "%02x".format(it) }
    }

    private fun waitStatus(substring: String, timeoutMs: Long) {
        try {
            rule.waitUntil(timeoutMs) {
                !rule.activity.busyState.value &&
                    rule.activity.testingStatus().contains(substring, ignoreCase = true)
            }
        } catch (e: androidx.compose.ui.test.ComposeTimeoutException) {
            throw AssertionError(
                "Timed out waiting for '$substring'. Last status: '${rule.activity.testingStatus()}'", e
            )
        }
        rule.waitForIdle()
    }

    private fun selectCopy(vol: File) {
        rule.activity.testingSkipSystemPickers = true
        rule.onNodeWithTag("tab_volume").performClick()
        rule.waitForIdle()
        assertTrue("copy ${vol.name} into app cache", rule.activity.testingSelectContainerCopy(vol))
        rule.waitForIdle()
        assertTrue(
            "app works on a cache copy, not the picked file",
            rule.activity.pathState.value != vol.absolutePath
        )
    }

    private fun typePassword(pw: String) {
        rule.onNodeWithTag("tab_volume").performClick()
        rule.waitForIdle()
        rule.onNodeWithTag("volume_password").performScrollTo().performTextReplacement(pw)
        rule.onNodeWithTag("volume_pim").performScrollTo().performTextReplacement("1")
    }

    private fun openSelected(pw: String) {
        typePassword(pw)
        rule.onNodeWithTag("open_volume").performScrollTo().performClick()
        waitStatus("Mounted in this app", 120_000)
    }

    private fun clickChangePassword(newPw: String) {
        rule.onNodeWithTag("tab_tools").performClick()
        rule.waitForIdle()
        rule.onNodeWithTag("tools_new_password").performScrollTo().performTextReplacement(newPw)
        rule.onNodeWithTag("tools_new_pim").performScrollTo().performTextReplacement("1")
        rule.onNodeWithTag("tools_change_password").performScrollTo().performClick()
    }

    private fun dismount() {
        rule.onNodeWithTag("tab_tools").performClick()
        rule.waitForIdle()
        rule.onNodeWithText("Dismount").performClick()
        rule.waitUntil(60_000) {
            rule.activity.mountedVolumesState.value.isEmpty() && !rule.activity.busyState.value
        }
        rule.waitForIdle()
    }

    @Test
    fun passwordChangeReachesPickedFileBeforeSuccess() {
        val dir = work("change")
        val vol = makeVolume(dir, "picked.hc", "truth-old-1")
        selectCopy(vol)
        typePassword("truth-old-1")
        clickChangePassword("truth-new-1")
        waitStatus("Changed volume password", 120_000)
        assertTrue("picked file opens with the new password", opens(vol, "truth-new-1"))
        assertFalse("picked file rejects the old password", opens(vol, "truth-old-1"))
    }

    @Test
    fun passwordChangeWhileMountedSavesFirstThenReachesFile() {
        val dir = work("change-mounted")
        val vol = makeVolume(dir, "mounted.hc", "truth-old-2")
        selectCopy(vol)
        openSelected("truth-old-2")
        val src = File(dir, "note.txt").apply { writeText("kept\n") }
        assertEquals(0, NativeBridge.importFile(rule.activity.handleState.value, "/", src.absolutePath, "NOTE.TXT"))
        // Form is wiped after mount; the remembered secret belongs to this container.
        clickChangePassword("truth-new-2")
        waitStatus("Changed volume password", 180_000)
        assertTrue(rule.activity.mountedVolumesState.value.isEmpty())
        assertTrue("picked file opens with the new password", opens(vol, "truth-new-2"))
        assertFalse(opens(vol, "truth-old-2"))
        assertTrue(
            "edit made while mounted was saved before the header change",
            listing(vol, "truth-new-2").any { it.equals("NOTE.TXT", ignoreCase = true) }
        )
    }

    @Test
    fun failedSaveKeepsOldPasswordAndSaysSo() {
        val dir = work("readonly")
        val vol = makeVolume(dir, "locked.hc", "truth-old-3")
        val before = sha(vol)
        selectCopy(vol)
        typePassword("truth-old-3")
        try {
            assertTrue(vol.setWritable(false, false))
            assertTrue(dir.setWritable(false, false))
            clickChangePassword("truth-new-3")
            waitStatus("Header not changed", 120_000)
            assertFalse(rule.activity.testingStatus().contains("Changed volume password"))
        } finally {
            dir.setWritable(true, false)
            vol.setWritable(true, false)
        }
        assertEquals("picked file untouched", before, sha(vol))
        assertTrue("old password still opens the picked file", opens(vol, "truth-old-3"))
        assertFalse(opens(vol, "truth-new-3"))
        // The cache copy with the new header is gone; a retry reads the file again.
        typePassword("truth-old-3")
        clickChangePassword("truth-new-3")
        waitStatus("Changed volume password", 120_000)
        assertTrue(opens(vol, "truth-new-3"))
    }

    @Test
    fun incomingFileDoesNotInheritMountedSecret() {
        val dir = work("incoming")
        val volA = makeVolume(dir, "a.hc", "truth-a")
        val volB = makeVolume(dir, "b.hc", "truth-b")
        val shaB = sha(volB)
        selectCopy(volA)
        openSelected("truth-a")
        rule.activity.testingReceiveFile(volB)
        waitStatus("Received", 30_000)
        assertEquals("mounted volume stays open", 1, rule.activity.mountedVolumesState.value.size)
        clickChangePassword("truth-hijack")
        waitStatus("Enter the current password", 30_000)
        assertEquals("mounted volume still open", 1, rule.activity.mountedVolumesState.value.size)
        assertEquals("arrived file untouched", shaB, sha(volB))
        assertTrue(opens(volB, "truth-b"))
        assertFalse(opens(volB, "truth-hijack"))
        dismount()
        assertTrue(opens(volA, "truth-a"))
    }

    @Test
    fun renameDeleteWipeSaveToPickedFileAtOnce() {
        val dir = work("autosave")
        val vol = makeVolume(dir, "edits.hc", "truth-edit")
        selectCopy(vol)
        openSelected("truth-edit")
        val cache = File(rule.activity.mountedVolumesState.value.single().path)
        val handle = rule.activity.handleState.value
        val src = File(dir, "a.txt").apply { writeText("payload\n".repeat(2000)) }
        assertEquals(0, NativeBridge.importFile(handle, "/", src.absolutePath, "A.TXT"))
        assertEquals(0, NativeBridge.importFile(handle, "/", src.absolutePath, "B.TXT"))
        rule.onNodeWithTag("tab_mounted").performClick()
        rule.waitForIdle()
        rule.activity.testingGoParent()
        rule.waitUntil(15_000) { rule.activity.testingEntryNames().any { it.equals("A.TXT", true) } }
        val aName = rule.activity.testingEntryNames().first { it.equals("A.TXT", true) }

        rule.activity.testingRenameNamed(aName, "RENAMED.TXT")
        waitStatus("Renamed", 60_000)
        assertFalse(rule.activity.testingStatus().contains("Not saved"))
        assertEquals("picked file matches cache after rename", sha(cache), sha(vol))
        assertTrue(listing(vol, "truth-edit").any { it.equals("RENAMED.TXT", true) })

        rule.waitUntil(15_000) { rule.activity.testingEntryNames().any { it.equals("B.TXT", true) } }
        val bName = rule.activity.testingEntryNames().first { it.equals("B.TXT", true) }
        rule.activity.testingDeleteNamed(bName)
        waitStatus("Deleted", 60_000)
        assertEquals("picked file matches cache after delete", sha(cache), sha(vol))
        assertFalse(listing(vol, "truth-edit").any { it.equals("B.TXT", true) })

        rule.activity.testingWipeFreeSpace()
        waitStatus("Wiped unused", 180_000)
        assertEquals("picked file matches cache after wipe", sha(cache), sha(vol))
        dismount()
    }

    @Test
    fun toolSaveNeverSaysSavedWhenNothingWasWritten() {
        val dir = work("toolsave")
        val file = File(ctx.cacheDir, "truth-keyfile.bin").apply { writeBytes(ByteArray(64) { it.toByte() }) }
        val bad = Uri.parse("content://dev.shivampingale.vcport.no-such-provider/doc/1")
        val badMsg = rule.activity.saveToolFile(file, bad)
        assertTrue(badMsg, badMsg.startsWith("Could not save"))
        val out = File(dir, "saved-keyfile.bin")
        val goodMsg = rule.activity.saveToolFile(file, Uri.fromFile(out))
        assertEquals("Saved ${file.name}.", goodMsg)
        assertArrayEquals(file.readBytes(), out.readBytes())
        val empty = File(ctx.cacheDir, "truth-empty.bin").apply { writeBytes(ByteArray(0)) }
        assertTrue(rule.activity.saveToolFile(empty, Uri.fromFile(File(dir, "e.bin"))).startsWith("Could not save"))
        file.delete()
        empty.delete()
    }
}
