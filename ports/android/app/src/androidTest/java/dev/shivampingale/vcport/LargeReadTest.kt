package dev.shivampingale.vcport

import android.os.SystemClock
import android.util.Log
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.filters.SdkSuppress
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.security.MessageDigest
import java.util.Random

/**
 * 1 GiB of real data read out of a container in shared storage, in place and
 * by path. No screen. Run it on its own: it writes about 3 GiB to the phone.
 */
@RunWith(AndroidJUnit4::class)
@SdkSuppress(minSdkVersion = 30)
class LargeReadTest {
    private val ctx = InstrumentationRegistry.getInstrumentation().targetContext
    private val downloads = DownloadContainers(ctx)
    private val out = File(ctx.cacheDir, "large-read-out.bin")

    @After
    fun remove() {
        out.delete()
        downloads.removeAll()
    }

    @Test
    fun oneGibibyteReadsBackUnchanged() {
        assumeTrue("needs 8 GiB free", ctx.cacheDir.usableSpace > (8L shl 30))
        val want = MessageDigest.getInstance("SHA-256")
        val vol = downloads.make("large.hc", 2L shl 30, "exFAT", PW) { src ->
            val random = Random(2026)
            val block = ByteArray(1 shl 20)
            src.outputStream().use { o ->
                repeat(1024) {
                    random.nextBytes(block)
                    want.update(block)
                    o.write(block)
                }
            }
        }
        val digest = want.digest()

        val path = ctx.contentResolver.openFileDescriptor(downloads.uri(vol), "r")!!.use { NativeBridge.inPlaceAdd(it.fd) }!!
        try {
            read(path, "in_place", digest)
        } finally {
            NativeBridge.inPlaceRemove(path)
        }
        read(vol.absolutePath, "by_path", digest)
    }

    private fun read(path: String, how: String, digest: ByteArray) {
        val h = NativeBridge.openVolume(path, PW, 1, false, emptyArray(), true)
        assertTrue("open $how", NativeBridge.isOpen(h))
        try {
            val start = SystemClock.elapsedRealtime()
            assertEquals(0, NativeBridge.exportFile(h, "DATA.BIN", out.absolutePath))
            val ms = SystemClock.elapsedRealtime() - start
            Log.i("VcPortData", "data read_1_gib_$how ${1024_000L / ms.coerceAtLeast(1)} MiB/s")
        } finally {
            NativeBridge.closeVolume(h)
        }
        val got = MessageDigest.getInstance("SHA-256")
        out.inputStream().use { i ->
            val buf = ByteArray(1 shl 20)
            while (true) {
                val n = i.read(buf)
                if (n < 0) break
                got.update(buf, 0, n)
            }
        }
        assertArrayEquals("same bytes $how", digest, got.digest())
        assertTrue(out.delete())
    }

    private companion object {
        const val PW = "large-read-pw"
    }
}
