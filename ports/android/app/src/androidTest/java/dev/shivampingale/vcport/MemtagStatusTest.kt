package dev.shivampingale.vcport

import android.os.Build
import android.os.Process
import androidx.test.ext.junit.runners.AndroidJUnit4
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/**
 * Checks that Android really applied android:memtagMode="sync" to this
 * process, instead of trusting the manifest. Runs in the app's own process.
 *
 * On an MTE phone (Pixel 8 and later, see ports/docs/mte/) mode must be sync.
 * A device without MTE must report it as absent, never as on. The hardware
 * answer is cross-checked against /proc/cpuinfo, the check the NDK guide uses.
 */
@RunWith(AndroidJUnit4::class)
class MemtagStatusTest {
    @Test
    fun manifestSyncModeIsApplied() {
        val s = NativeBridge.memtagStatus()
        assertNotNull("memtagStatus returned null", s)
        val st = s!!
        assertEquals(5, st.size)
        val platformProbe = st[0]
        val hw = st[1]
        val mode = st[2]
        val stackBuild = st[4]
        assertEquals("Android always lets the app probe", 1, platformProbe)

        val cpuinfoMte = runCatching {
            File("/proc/cpuinfo").readLines().any { line ->
                line.startsWith("Features") && line.substringAfter(':').trim().split(Regex("\\s+")).contains("mte")
            }
        }.getOrDefault(false)
        val is64 = Process.is64Bit()
        val text = NativeBridge.memtagStatusText()
        println("VCPORT_MEMTAG abi=${Build.SUPPORTED_ABIS.joinToString()} is64=$is64 cpuinfo_mte=$cpuinfoMte status=${st.joinToString()} text=$text")

        if (is64 && Build.SUPPORTED_ABIS.firstOrNull() == "arm64-v8a") {
            assertEquals("HWCAP2_MTE vs /proc/cpuinfo", if (cpuinfoMte) 1 else 0, hw)
        }
        if (hw == 1) {
            assertEquals("MTE phone: manifest asks for sync; got mode $mode", 1, mode)
            assertTrue(text, text.contains("sync"))
        } else {
            assertEquals("No MTE: must report off", 0, mode)
            assertEquals("Stack tagging build cannot run without MTE", 0, stackBuild)
            assertTrue(text, text.contains("not available"))
        }
        assertTrue(!text.contains("VeraCrypt"))
    }
}
