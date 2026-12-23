package dev.shivampingale.vcport

import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTextReplacement
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.io.RandomAccessFile
import java.security.MessageDigest

/**
 * Second round of the UI walk: edge cases that broke or were never tried.
 *  - A folder with 150 files on FAT and exFAT lists them all (exFAT folders
 *    used to stop at ~32 files; FAT 8.3 tails used to repeat after ~99).
 *  - The FAT16 root fills up with a clear error and stays readable.
 *  - Copying in a file bigger than the free space fails cleanly: no partial
 *    entry, no leaked space.
 *  - Read-only open leaves the container byte-for-byte unchanged.
 *  - Wrong password, then the right one.
 *  - The USB stick is pulled out while its volume is open (PR #92).
 */
@RunWith(AndroidJUnit4::class)
class MoreCasesUiWalkTest {
    @get:Rule
    val rule = createAndroidComposeRule<MainActivity>()

    private val ctx get() = InstrumentationRegistry.getInstrumentation().targetContext

    private fun work(name: String): File = File(ctx.filesDir, "ui-more-$name").apply {
        deleteRecursively()
        mkdirs()
    }

    private fun makeVolume(dir: File, name: String, pw: String, fs: String, mib: Long): File {
        NativeBridge.resetEntropy()
        NativeBridge.addEntropy(ByteArray(256) { (it * 11).toByte() })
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

    private fun typeAndOpen(pw: String) {
        rule.onNodeWithTag("volume_password").performScrollTo().performTextReplacement(pw)
        rule.onNodeWithTag("volume_pim").performScrollTo().performTextReplacement("1")
        rule.tapOpenVolume()
    }

    private fun openThroughUi(vol: File, pw: String) {
        rule.activity.testingSkipSystemPickers = true
        rule.onNodeWithTag("tab_volume").performClick()
        rule.waitForIdle()
        rule.activity.testingSelectContainer(vol)
        rule.waitForIdle()
        typeAndOpen(pw)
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

    private fun waitIdle(timeoutMs: Long = 120_000) {
        rule.waitUntil(timeoutMs) { !rule.activity.busyState.value }
        rule.waitForIdle()
    }

    private fun dismount() {
        rule.onNodeWithText("Dismount").performClick()
        rule.waitUntil(60_000) {
            rule.activity.mountedVolumesState.value.isEmpty() && !rule.activity.busyState.value
        }
        rule.waitForIdle()
    }

    private fun names(entries: Array<String>) = entries.map { it.substringBefore('\t') }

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

    @Test
    fun folderWith150FilesListsAllFat() = folderWith150FilesListsAll("FAT")

    @Test
    fun folderWith150FilesListsAllExfat() = folderWith150FilesListsAll("exFAT")

    private fun folderWith150FilesListsAll(fs: String) {
        val dir = work("many-$fs")
        val pw = "many-files-ok"
        val vol = makeVolume(dir, "many-$fs.hc", pw, fs, 32)
        openThroughUi(vol, pw)
        val handle = rule.activity.handleState.value
        val src = File(dir, "one.txt").apply { writeText("x\n") }
        assertEquals(0, NativeBridge.mkdir(handle, "/", "Docs"))
        for (i in 0 until 150) {
            val rc = NativeBridge.importFile(
                handle, "/Docs", src.absolutePath, "grown file %03d with a longer name.txt".format(i)
            )
            assertEquals("$fs import #$i into a folder", 0, rc)
        }
        rule.onNodeWithTag("tab_mounted").performClick()
        rule.waitForIdle()
        rule.activity.testingOpenDir("Docs")
        try {
            rule.waitUntil(20_000) { rule.activity.testingEntryNames().size == 150 }
        } catch (e: androidx.compose.ui.test.ComposeTimeoutException) {
            throw AssertionError(
                "$fs folder lists ${rule.activity.testingEntryNames().size} of 150. " +
                    "Status: '${rule.activity.testingStatus()}'", e
            )
        }
        val out = File(dir, "last.txt")
        assertTrue(rule.activity.testingExportNamed("grown file 149 with a longer name.txt", out))
        assertEquals("x\n", out.readText())
        rule.activity.testingGoParent()
        dismount()
        val h = NativeBridge.openVolume(vol.absolutePath, pw, 1, false, emptyArray(), false)
        assertTrue(NativeBridge.isOpen(h))
        val listed = names(NativeBridge.listDir(h, "/Docs"))
        assertEquals("$fs folder keeps 150 files after dismount", 150, listed.size)
        assertEquals("$fs names are unique", 150, listed.toSet().size)
        NativeBridge.closeVolume(h)
    }

    @Test
    fun fat16RootFillsUpWithClearErrorAndStaysReadable() {
        val dir = work("root-full")
        val pw = "root-full-ok"
        val vol = makeVolume(dir, "root.hc", pw, "FAT", 32)
        val h = NativeBridge.openVolume(vol.absolutePath, pw, 1, false, emptyArray(), false)
        assertTrue(NativeBridge.isOpen(h))
        val src = File(dir, "one.txt").apply { writeText("x\n") }
        var ok = 0
        var firstFail = 0
        for (i in 0 until 600) {
            val rc = NativeBridge.importFile(h, "/", src.absolutePath, "root file %03d.txt".format(i))
            if (rc != 0) {
                firstFail = rc
                break
            }
            ok++
        }
        NativeBridge.closeVolume(h)
        assertTrue("a FAT16 root holds a fixed number of entries ($ok imported)", ok in 100 until 600)
        assertTrue("root-full import reports an error code, got $firstFail", firstFail < 0)
        // The UI still opens it and lists what fit.
        openThroughUi(vol, pw)
        rule.onNodeWithTag("tab_mounted").performClick()
        rule.waitUntil(20_000) { rule.activity.testingEntryNames().size == ok }
        // Folders still work when the root is full of files? Only if a slot is
        // free, so just check a file in the root reads back.
        val out = File(dir, "first.txt")
        assertTrue(rule.activity.testingExportNamed("root file 000.txt", out))
        assertEquals("x\n", out.readText())
        dismount()
    }

    @Test
    fun fileBiggerThanFreeSpaceFailsCleanly() {
        for (fs in listOf("FAT", "exFAT")) {
            val dir = work("full-$fs")
            val pw = "full-volume-ok"
            val vol = makeVolume(dir, "full-$fs.hc", pw, fs, 4)
            openThroughUi(vol, pw)
            val big = File(dir, "TOO_BIG.BIN")
            RandomAccessFile(big, "rw").use { it.setLength(6L shl 20) }
            rule.onNodeWithTag("tab_mounted").performClick()
            rule.waitForIdle()
            rule.activity.testingImportFiles(listOf(big))
            rule.waitUntil(10_000) { rule.activity.busyState.value || rule.activity.testingEntryNames().isNotEmpty() }
            waitIdle()
            assertFalse(
                "$fs: no entry for a file that did not fit: ${rule.activity.testingEntryNames()}",
                rule.activity.testingEntryNames().any { it.contains("TOO_BIG") }
            )
            // The space was not leaked: a 1 MiB file still goes in.
            val fits = File(dir, "FITS.BIN").apply { writeBytes(ByteArray(1 shl 20) { 3 }) }
            rule.activity.testingImportFiles(listOf(fits))
            rule.waitUntil(30_000) { "FITS.BIN" in rule.activity.testingEntryNames() }
            waitIdle()
            dismount()
            val h = NativeBridge.openVolume(vol.absolutePath, pw, 1, false, emptyArray(), false)
            assertTrue("$fs volume still opens", NativeBridge.isOpen(h))
            val root = names(NativeBridge.listRoot(h))
            assertFalse("$fs: TOO_BIG absent after reopen: $root", root.any { it.contains("TOO_BIG") })
            assertTrue("$fs: FITS present after reopen: $root", "FITS.BIN" in root)
            NativeBridge.closeVolume(h)
        }
    }

    @Test
    fun readOnlyOpenLeavesContainerUnchanged() {
        val dir = work("read-only")
        val pw = "read-only-ok"
        val vol = makeVolume(dir, "ro.hc", pw, "FAT", 8)
        val before = sha(vol)
        rule.activity.testingSkipSystemPickers = true
        rule.onNodeWithTag("tab_volume").performClick()
        rule.waitForIdle()
        rule.activity.testingSelectContainer(vol)
        rule.waitForIdle()
        rule.runOnUiThread { rule.activity.readOnlyOpenState.value = true }
        rule.waitForIdle()
        typeAndOpen(pw)
        waitStatus("Mounted in this app", 120_000)
        rule.onNodeWithTag("tab_mounted").performClick()
        rule.waitForIdle()
        val note = File(dir, "NOTE.TXT").apply { writeText("must-not-land\n") }
        rule.activity.testingImportFiles(listOf(note))
        Thread.sleep(500)
        waitIdle()
        assertFalse(
            "read-only volume does not list a copied-in file",
            "NOTE.TXT" in rule.activity.testingEntryNames()
        )
        dismount()
        assertEquals("read-only open changes no byte of the container", before, sha(vol))
    }

    @Test
    fun wrongPasswordThenRight() {
        val dir = work("wrong-pw")
        val pw = "the-right-password"
        val vol = makeVolume(dir, "pw.hc", pw, "exFAT", 8)
        rule.activity.testingSkipSystemPickers = true
        rule.onNodeWithTag("tab_volume").performClick()
        rule.waitForIdle()
        rule.activity.testingSelectContainer(vol)
        rule.waitForIdle()
        typeAndOpen("the-wrong-password")
        waitStatus("Wrong password", 120_000)
        assertTrue(rule.activity.mountedVolumesState.value.isEmpty())
        typeAndOpen(pw)
        waitStatus("Mounted in this app", 120_000)
        assertEquals(1, rule.activity.mountedVolumesState.value.size)
        dismount()
    }

    /** Every other walk test uses PIM 1. This is the full-strength unlock people really wait for. */
    @Test
    fun defaultPimThreeCipherUnlockCompletes() {
        val dir = work("default-pim")
        val pw = "default-pim-password"
        val vol = File(dir, "full.hc")
        NativeBridge.addEntropy(ByteArray(256) { (it * 13).toByte() })
        assertEquals(
            0,
            NativeBridge.createVolume(
                vol.absolutePath, pw, 0, 8L shl 20, "AES(Twofish(Serpent))", "HMAC-SHA-512",
                emptyArray(), "", 0, 0L, emptyArray(), "FAT"
            )
        )
        rule.activity.testingSkipSystemPickers = true
        rule.onNodeWithTag("tab_volume").performClick()
        rule.waitForIdle()
        rule.activity.testingSelectContainer(vol)
        rule.waitForIdle()
        rule.onNodeWithTag("volume_password").performScrollTo().performTextReplacement(pw)
        rule.onNodeWithTag("volume_pim").performScrollTo().performTextReplacement("")
        rule.tapOpenVolume()
        waitStatus("Mounted in this app", 120_000)
        assertEquals(1, rule.activity.mountedVolumesState.value.size)
        dismount()
    }

    @Test
    fun usbStickPulledOutWhileOpenClosesVolume() {
        val dir = work("usb-pull")
        val pw = "usb-pull-ok"
        val part = makeVolume(dir, "part.bin", pw, "FAT", 2)
        val seed = NativeBridge.openVolume(part.absolutePath, pw, 1, false, emptyArray(), false)
        val note = File(dir, "NOTE.TXT").apply { writeText("before-unplug\n") }
        assertEquals(0, NativeBridge.importFile(seed, "/", note.absolutePath, "NOTE.TXT"))
        NativeBridge.closeVolume(seed)
        val start = 2048L * 512L
        val disk = File(dir, "usb.bin")
        RandomAccessFile(disk, "rw").use { raf ->
            raf.setLength(start + part.length() + 512)
            val mbr = ByteArray(512)
            mbr[510] = 0x55.toByte()
            mbr[511] = 0xAA.toByte()
            val secs = (part.length() / 512).toInt()
            mbr[446 + 4] = 0x0C
            mbr[446 + 8] = 0x00
            mbr[446 + 9] = 0x08
            for (k in 0 until 4) mbr[446 + 12 + k] = (secs shr (8 * k)).toByte()
            raf.write(mbr)
            raf.seek(start)
            raf.write(part.readBytes())
        }
        rule.activity.testingSkipSystemPickers = true
        rule.onNodeWithTag("tab_volume").performClick()
        rule.waitForIdle()
        rule.activity.testingInjectFakeUsb(disk, start, part.length(), "MBR partition 1")
        rule.waitForIdle()
        rule.onNodeWithTag("otg_partition").performScrollTo().performClick()
        waitStatus("Selected MBR partition 1", 8_000)
        typeAndOpen(pw)
        waitStatus("Mounted in this app", 120_000)
        assertEquals(1, rule.activity.mountedVolumesState.value.size)

        rule.activity.testingUnplugFakeUsb()
        rule.waitUntil(30_000) {
            rule.activity.mountedVolumesState.value.isEmpty() && !rule.activity.busyState.value
        }
        val status = rule.activity.testingStatus()
        assertTrue("status says the stick was unplugged: $status", status.contains("unplugged"))
        assertTrue("status says nothing reopens by itself: $status", status.contains("Nothing reopens by itself"))
        assertFalse("no USB slot stays bound", (0..7).any { OtgBlockStore.isReady(OtgBlockStore.pathFor(it)) })

        // Plugged back in: earlier data intact, opens only when asked.
        val again = OtgBlockStore.bindFile(disk, start, part.length(), "MBR partition 1")
        val h = NativeBridge.openVolume(again, pw, 1, false, emptyArray(), false)
        assertTrue(NativeBridge.isOpen(h))
        val out = File(dir, "out.txt")
        assertEquals(0, NativeBridge.exportFile(h, "NOTE.TXT", out.absolutePath))
        assertEquals("before-unplug\n", out.readText())
        NativeBridge.closeVolume(h)
        OtgBlockStore.release(again)
    }
}
