package dev.shivampingale.vcport

import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTextReplacement
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.filters.SdkSuppress
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.uiautomator.By
import androidx.test.uiautomator.UiDevice
import androidx.test.uiautomator.Until
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/**
 * Choose container through Android's own Files screen, as a person does. The
 * other tests hand the app a file directly and never see that screen.
 */
@RunWith(AndroidJUnit4::class)
@SdkSuppress(minSdkVersion = 30)
class RealFilesPickerTest {
    @get:Rule
    val rule = createAndroidComposeRule<MainActivity>()

    private val ctx get() = InstrumentationRegistry.getInstrumentation().targetContext
    private val device by lazy { UiDevice.getInstance(InstrumentationRegistry.getInstrumentation()) }
    private val downloads by lazy { DownloadContainers(ctx) }

    @After
    fun remove() {
        downloads.removeAll()
    }

    private fun make() = downloads.make("picked.hc", 8L shl 20, "FAT", PW, ByteArray(200_000) { (it * 7).toByte() })

    private fun waitStatus(text: String) {
        try {
            rule.waitUntil(120_000) {
                !rule.activity.busyState.value && rule.activity.testingStatus().contains(text, ignoreCase = true)
            }
        } catch (e: androidx.compose.ui.test.ComposeTimeoutException) {
            throw AssertionError("Timed out waiting for '$text'. Last status: '${rule.activity.testingStatus()}'", e)
        }
        rule.waitForIdle()
    }

    private fun chooseInFiles(vol: File) {
        rule.onNodeWithTag("tab_volume").performClick()
        rule.waitForIdle()
        rule.onNodeWithText("Choose container").performScrollTo().performClick()
        assertTrue("Android's Files screen opened", device.wait(Until.hasObject(By.pkg(FILES)), 15_000))
        var row = device.wait(Until.findObject(By.pkg(FILES).text(vol.name)), 5_000)
        if (row == null) {
            // Not under Recent: open the side menu and go to Downloads.
            device.findObject(By.pkg(FILES).desc("Show roots"))?.click()
            device.wait(Until.findObject(By.pkg(FILES).text("Downloads")), 5_000)?.click()
            row = device.wait(Until.findObject(By.pkg(FILES).text(vol.name)), 10_000)
        }
        assertNotNull("${vol.name} is listed in Files", row)
        row!!.click()
        assertTrue("back in VC Port", device.wait(Until.hasObject(By.pkg(ctx.packageName)), 15_000))
        waitStatus("Selected ${vol.name}")
    }

    private fun open() {
        rule.onNodeWithTag("volume_password").performScrollTo().performTextReplacement(PW)
        rule.onNodeWithTag("volume_pim").performScrollTo().performTextReplacement("1")
        rule.tapOpenVolume()
        waitStatus("Mounted in this app")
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

    private fun names(vol: File): List<String> {
        val h = NativeBridge.openVolume(vol.absolutePath, PW, 1, false, emptyArray(), true)
        assertTrue("the picked file still opens", NativeBridge.isOpen(h))
        return NativeBridge.listDir(h, "/").map { it.substringBefore('\t').uppercase() }.also { NativeBridge.closeVolume(h) }
    }

    @Test
    fun aChangeIsSavedToTheFilePickedInFiles() {
        val vol = make()
        chooseInFiles(vol)
        open()
        val mount = rule.activity.mountedVolumesState.value.single()
        assertFalse(mount.readOnly)
        assertEquals(0, NativeBridge.mkdir(mount.handle, "/", "FROMPHONE"))
        dismount()
        assertTrue("no unsaved copy is left", rule.activity.unsavedContainersState.value.isEmpty())
        assertTrue("the picked file has the new folder", "FROMPHONE" in names(vol))
        assertTrue("and still has its file", "DATA.BIN" in names(vol))
    }

    @Test
    fun readOnlyReadsTheFilePickedInFilesWithoutACopy() {
        val vol = make()
        val before = vol.readBytes()
        rule.activity.runOnUiThread { rule.activity.readOnlyOpenState.value = true }
        rule.waitForIdle()
        chooseInFiles(vol)
        assertTrue(rule.activity.testingStatus(), rule.activity.testingStatus().contains("without a copy"))
        open()
        val mount = rule.activity.mountedVolumesState.value.single()
        assertTrue(mount.readOnly)
        assertNotEquals("adding a folder is refused", 0, NativeBridge.mkdir(mount.handle, "/", "NO"))
        dismount()
        assertArrayEquals(before, vol.readBytes())
    }

    private companion object {
        const val PW = "files-picker-pw"
        val FILES: java.util.regex.Pattern = java.util.regex.Pattern.compile("com\\.(google\\.)?android\\.documentsui")
    }
}
