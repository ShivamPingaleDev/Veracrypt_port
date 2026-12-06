package dev.shivampingale.vcport

import android.net.Uri
import android.provider.DocumentsContract
import android.view.WindowManager
import androidx.compose.ui.test.assert
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onAllNodesWithText
import androidx.compose.ui.test.onFirst
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTextReplacement
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.uiautomator.UiDevice
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.security.MessageDigest

/**
 * UI walk for the Dec 2026 fixes, through the real activity:
 *  - Panic wipe: labelled button, closes every volume, unpublishes Files-app
 *    roots, clears typed secrets (PR #89).
 *  - Quick Settings tile route (PanicBus) with a volume open (PR #89).
 *  - Emoji password typed into the Open form, long and emoji file names, the
 *    Files app provider walk with random root ids (PR #87), on FAT and exFAT.
 *  - Nested folder rename/delete leaves the root alone (PR #90).
 *  - Screen off during a large copy: volume closes, nothing partial left,
 *    volume still opens (PR #88).
 *  - Crash-safe save-back through a real ContentResolver "rw" document (PR #85).
 */
@RunWith(AndroidJUnit4::class)
class NewFeaturesUiWalkTest {
    @get:Rule
    val rule = createAndroidComposeRule<MainActivity>()

    private val ctx get() = InstrumentationRegistry.getInstrumentation().targetContext

    private fun work(name: String): File = File(ctx.filesDir, "ui-new-$name").apply {
        deleteRecursively()
        mkdirs()
    }

    private fun makeVolume(dir: File, name: String, pw: String, fs: String, mib: Long = 8): File {
        NativeBridge.resetEntropy()
        NativeBridge.addEntropy(ByteArray(256) { (it * 7).toByte() })
        val vol = File(dir, name)
        assertEquals(
            "create $fs volume",
            0,
            NativeBridge.createVolume(
                vol.absolutePath, pw, 1, mib shl 20, "AES", "HMAC-SHA-512",
                emptyArray(), "", 0, 0L, emptyArray(), fs
            )
        )
        return vol
    }

    /** Select the container and type the password into the Open form, then tap Open. */
    private fun openThroughUi(vol: File, pw: String) {
        rule.activity.testingSkipSystemPickers = true
        rule.onNodeWithTag("tab_volume").performClick()
        rule.waitForIdle()
        rule.activity.testingSelectContainer(vol)
        rule.waitForIdle()
        rule.onNodeWithTag("volume_password").performScrollTo().performTextReplacement(pw)
        rule.onNodeWithTag("volume_pim").performScrollTo().performTextReplacement("1")
        rule.onNodeWithTag("open_volume").performScrollTo().performClick()
        waitStatus("Mounted in this app", 120_000)
    }

    private fun waitStatus(substring: String, timeoutMs: Long) {
        try {
            rule.waitUntil(timeoutMs) {
                rule.activity.testingStatus().contains(substring, ignoreCase = true)
            }
        } catch (e: androidx.compose.ui.test.ComposeTimeoutException) {
            throw AssertionError(
                "Timed out waiting for '$substring'. Last status: '${rule.activity.testingStatus()}'", e
            )
        }
        rule.waitForIdle()
    }

    private fun waitIdle(timeoutMs: Long = 60_000) {
        rule.waitUntil(timeoutMs) { !rule.activity.busyState.value }
        rule.waitForIdle()
    }

    private fun sha(b: ByteArray) =
        MessageDigest.getInstance("SHA-256").digest(b).joinToString("") { "%02x".format(it) }

    private fun shareWithFiles() {
        rule.onNodeWithTag("tab_mounted").performClick()
        rule.waitForIdle()
        rule.onNodeWithText("Show this unlocked volume in the Files app").performClick()
        rule.waitUntil(8_000) { rule.activity.testingFilesAppRootIds().isNotEmpty() }
    }

    @Test
    fun panicWipeButtonClosesVolumesAndHidesFilesRoots() {
        val dir = work("panic")
        val pw = "panic-walk-ok"
        val vol = makeVolume(dir, "panic.hc", pw, "FAT")
        openThroughUi(vol, pw)
        val handle = rule.activity.handleState.value
        assertTrue(NativeBridge.isOpen(handle))
        shareWithFiles()

        rule.onNodeWithTag("panic_wipe").assertIsDisplayed()
        rule.onNodeWithText("Panic wipe").assertIsDisplayed()
        rule.onNodeWithTag("panic_wipe").performClick()
        waitStatus("Panic wipe complete. Volumes closed", 15_000)

        assertTrue("panic unpublishes Files roots", rule.activity.testingFilesAppRootIds().isEmpty())
        assertFalse("panic turns Files sharing off", OtgMountShare.shareWithFiles)
        assertTrue("panic empties the mounted list", rule.activity.mountedVolumesState.value.isEmpty())
        assertEquals(0L, rule.activity.handleState.value)
        assertEquals("closing again after panic is harmless", 0, NativeBridge.closeAllVolumes())
        rule.onNodeWithTag("tab_volume").performClick()
        rule.waitForIdle()
        rule.onNodeWithTag("volume_password").assert(hasText(""))
        assertTrue(
            "FLAG_SECURE stays on after panic",
            rule.activity.window.attributes.flags and WindowManager.LayoutParams.FLAG_SECURE != 0
        )
        // The volume file itself survives panic and still opens.
        val again = NativeBridge.openVolume(vol.absolutePath, pw, 1, false, emptyArray(), false)
        assertTrue(NativeBridge.isOpen(again))
        NativeBridge.closeVolume(again)
    }

    @Test
    fun quickSettingsTileRouteClosesOpenVolume() {
        val dir = work("tile")
        val pw = "tile-walk-ok"
        val vol = makeVolume(dir, "tile.hc", pw, "FAT")
        openThroughUi(vol, pw)
        var fired = false
        rule.runOnUiThread { fired = PanicBus.fire() }
        assertTrue("the tile reaches the live activity in-process", fired)
        waitStatus("Panic wipe complete. Volumes closed", 15_000)
        assertTrue(rule.activity.mountedVolumesState.value.isEmpty())
        assertEquals(0, NativeBridge.closeAllVolumes())
    }

    @Test
    fun emojiPasswordLongNamesFilesProviderAndNestedFoldersFat() =
        emojiPasswordLongNamesFilesProviderAndNestedFolders("FAT")

    @Test
    fun emojiPasswordLongNamesFilesProviderAndNestedFoldersExfat() =
        emojiPasswordLongNamesFilesProviderAndNestedFolders("exFAT")

    private fun emojiPasswordLongNamesFilesProviderAndNestedFolders(fs: String) {
        val dir = work("names-$fs")
        val pw = "🔐 vc-port ключ 🦊 密码"
        val vol = makeVolume(dir, "names-$fs.hc", pw, fs, mib = 16)
        openThroughUi(vol, pw)
        rule.onNodeWithTag("tab_volume").performClick()
        rule.waitForIdle()
        rule.onNodeWithTag("volume_password").assert(hasText(""))

        val longName = "L".repeat(120) + "-long-name-" + "x".repeat(80) + ".txt" // 215 chars
        val emojiName = "📷 holiday 🌴 Ünïcödé.jpg"
        val longBytes = "long-name-ok\n".toByteArray()
        val emojiBytes = ByteArray(70_000) { (it % 251).toByte() }
        val src = File(dir, "src").apply { mkdirs() }
        val longFile = File(src, longName).apply { writeBytes(longBytes) }
        val emojiFile = File(src, emojiName).apply { writeBytes(emojiBytes) }

        rule.onNodeWithTag("tab_mounted").performClick()
        rule.waitForIdle()
        rule.activity.testingImportFiles(listOf(longFile, emojiFile))
        try {
            rule.waitUntil(60_000) {
                val n = rule.activity.testingEntryNames()
                longName in n && emojiName in n
            }
        } catch (e: androidx.compose.ui.test.ComposeTimeoutException) {
            throw AssertionError(
                "Imported names not listed. entries=${rule.activity.testingEntryNames()} " +
                    "native=${NativeBridge.listRoot(rule.activity.handleState.value).map { it.substringBefore('\t') }} " +
                    "status='${rule.activity.testingStatus()}'",
                e
            )
        }
        waitIdle()
        val outLong = File(dir, "out-long.txt")
        val outEmoji = File(dir, "out-emoji.jpg")
        assertTrue(rule.activity.testingExportNamed(longName, outLong))
        assertTrue(rule.activity.testingExportNamed(emojiName, outEmoji))
        assertEquals("long name round trip", sha(longBytes), sha(outLong.readBytes()))
        assertEquals("emoji name round trip", sha(emojiBytes), sha(outEmoji.readBytes()))

        // Files app walk through the DocumentsProvider, as the system Files app does it.
        shareWithFiles()
        val handle = rule.activity.handleState.value
        val rootId = rule.activity.testingFilesAppRootIds().single()
        assertFalse("root id must not leak the native handle", rootId.contains(handle.toString()))
        assertFalse("root id is not the old v<handle> form", rootId == "v$handle")
        val authority = "${ctx.packageName}.documents"
        val titles = mutableListOf<String>()
        ctx.contentResolver.query(DocumentsContract.buildRootsUri(authority), null, null, null, null)!!.use { c ->
            val idCol = c.getColumnIndexOrThrow(DocumentsContract.Root.COLUMN_ROOT_ID)
            while (c.moveToNext()) titles += c.getString(idCol)
        }
        assertEquals(listOf(rootId), titles)
        val rootDoc = "$rootId:"
        val children = mutableMapOf<String, String>()
        ctx.contentResolver.query(
            DocumentsContract.buildChildDocumentsUri(authority, rootDoc), null, null, null, null
        )!!.use { c ->
            val idCol = c.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_DOCUMENT_ID)
            val nameCol = c.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_DISPLAY_NAME)
            while (c.moveToNext()) children[c.getString(nameCol)] = c.getString(idCol)
        }
        assertTrue("Files app lists the long name: ${children.keys}", longName in children)
        assertTrue("Files app lists the emoji name: ${children.keys}", emojiName in children)
        val emojiUri: Uri = DocumentsContract.buildDocumentUri(authority, children.getValue(emojiName))
        val viaFiles = ctx.contentResolver.openInputStream(emojiUri)!!.use { it.readBytes() }
        assertEquals("Files app open returns the same bytes", sha(emojiBytes), sha(viaFiles))
        // Turn sharing back off: the provider must stop answering.
        rule.onNodeWithText("Show this unlocked volume in the Files app").performClick()
        rule.waitUntil(8_000) { rule.activity.testingFilesAppRootIds().isEmpty() }
        ctx.contentResolver.query(DocumentsContract.buildRootsUri(authority), null, null, null, null)!!.use { c ->
            assertEquals("no roots once sharing is off", 0, c.count)
        }

        // Nested folders: rename and delete inside a subfolder, root untouched (PR #90).
        assertEquals(0, NativeBridge.mkdir(handle, "/", "Docs"))
        assertEquals(0, NativeBridge.mkdir(handle, "/Docs", "Inner"))
        val note = File(src, "NOTE.TXT").apply { writeText("nested-ok\n") }
        assertEquals(0, NativeBridge.importFile(handle, "/Docs", note.absolutePath, "NOTE.TXT"))
        assertEquals(0, NativeBridge.importFile(handle, "/Docs/Inner", note.absolutePath, "deep 🌊.txt"))
        assertEquals(0, NativeBridge.renameFile(handle, "/Docs/NOTE.TXT", "Renamed note.txt"))
        assertEquals(0, NativeBridge.deleteFile(handle, "/Docs/Inner/deep 🌊.txt"))
        assertEquals(0, NativeBridge.rmdir(handle, "/Docs/Inner"))
        val docs = NativeBridge.listDir(handle, "/Docs").joinToString("|")
        assertTrue("rename landed in /Docs: $docs", docs.contains("Renamed note.txt"))
        assertFalse("Inner removed: $docs", docs.contains("Inner"))
        val root = NativeBridge.listRoot(handle).joinToString("|")
        assertTrue("root keeps the long name: $root", root.contains(longName))
        assertTrue("root keeps the emoji name: $root", root.contains(emojiName))
        assertTrue("root keeps Docs: $root", root.contains("Docs"))

        rule.onNodeWithText("Dismount").performClick()
        waitStatus("Dismounted", 60_000)
        // Reopen with the emoji password: everything survived the dismount.
        val h = NativeBridge.openVolume(vol.absolutePath, pw, 1, false, emptyArray(), false)
        assertTrue("emoji password reopens after dismount", NativeBridge.isOpen(h))
        val again = NativeBridge.listRoot(h).joinToString("|")
        assertTrue(again.contains(longName) && again.contains(emojiName))
        assertTrue(NativeBridge.listDir(h, "/Docs").joinToString("|").contains("Renamed note.txt"))
        NativeBridge.closeVolume(h)
    }

    @Test
    fun screenOffDuringLargeCopyClosesSafely() {
        val dir = work("copy-close")
        val pw = "copy-close-ok"
        val vol = makeVolume(dir, "copy.hc", pw, "FAT", mib = 96)
        openThroughUi(vol, pw)
        val big = File(dir, "BIG.BIN")
        big.outputStream().use { out ->
            val chunk = ByteArray(1 shl 20) { (it % 253).toByte() }
            repeat(64) { out.write(chunk) }
        }
        rule.onNodeWithTag("tab_mounted").performClick()
        rule.waitForIdle()
        rule.activity.testingImportFiles(listOf(big))
        rule.waitUntil(10_000) { rule.activity.busyState.value }
        Thread.sleep(300)
        // Real screen off: the SCREEN_OFF receiver closes volumes mid-copy.
        val device = UiDevice.getInstance(InstrumentationRegistry.getInstrumentation())
        device.executeShellCommand("input keyevent KEYCODE_SLEEP")
        try {
            rule.waitUntil(60_000) {
                rule.activity.mountedVolumesState.value.isEmpty() && !rule.activity.busyState.value
            }
        } finally {
            device.executeShellCommand("input keyevent KEYCODE_WAKEUP")
            device.executeShellCommand("wm dismiss-keyguard")
            Thread.sleep(1500)
        }
        assertTrue(
            "screen off closed the volume: ${rule.activity.testingStatus()}",
            rule.activity.mountedVolumesState.value.isEmpty()
        )
        val h = NativeBridge.openVolume(vol.absolutePath, pw, 1, false, emptyArray(), false)
        assertTrue("volume still opens after close during copy", NativeBridge.isOpen(h))
        val names = NativeBridge.listRoot(h).toList()
        val out = File(dir, "BIG.out")
        if (names.any { it.contains("BIG.BIN") }) {
            // The copy finished before the close: it must then be whole.
            assertEquals(0, NativeBridge.exportFile(h, "BIG.BIN", out.absolutePath))
            assertEquals("no partial file left", big.length(), out.length())
        }
        NativeBridge.closeVolume(h)
    }

    @Test
    fun crashSafeSaveThroughContentResolverDocument() {
        // A real "rw" document from the app's FileProvider stands in for the
        // picked container. syncInPlace must leave the target equal to the
        // source without truncating it first.
        val dir = work("safe-save")
        val pw = "safe-save-ok"
        val vol = makeVolume(dir, "orig.hc", pw, "FAT", mib = 4)
        val target = File(ctx.cacheDir, "share/target.hc").apply { parentFile!!.mkdirs(); delete() }
        vol.copyTo(target)
        val h = NativeBridge.openVolume(vol.absolutePath, pw, 1, false, emptyArray(), false)
        val note = File(dir, "SAVED.TXT").apply { writeText("saved-back-ok\n") }
        assertEquals(0, NativeBridge.importFile(h, "/", note.absolutePath, "SAVED.TXT"))
        NativeBridge.closeVolume(h)
        val uri = ShareHelper.uriFor(ctx, target)
        val pfd = ctx.contentResolver.openFileDescriptor(uri, "rw")
        if (pfd == null) {
            SafeSave.syncFileInPlace(vol, target)
        } else {
            pfd.use { p ->
                java.io.RandomAccessFile(vol, "r").use { s ->
                    java.io.FileInputStream(p.fileDescriptor).use { dIn ->
                        java.io.FileOutputStream(p.fileDescriptor).use { dOut ->
                            SafeSave.syncInPlace(s.channel, dIn.channel, dOut.channel, { p.fileDescriptor.sync() })
                        }
                    }
                }
            }
        }
        assertEquals(sha(vol.readBytes()), sha(target.readBytes()))
        val t = NativeBridge.openVolume(target.absolutePath, pw, 1, false, emptyArray(), false)
        assertTrue("saved-back container opens", NativeBridge.isOpen(t))
        assertTrue(NativeBridge.listRoot(t).any { it.contains("SAVED.TXT") })
        NativeBridge.closeVolume(t)
        target.delete()
    }
}
