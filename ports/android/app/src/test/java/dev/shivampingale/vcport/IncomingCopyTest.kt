package dev.shivampingale.vcport

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayInputStream
import java.io.File
import java.io.InputStream
import java.nio.file.Files

/** #15: an incoming share stream is copied within a hard byte budget. */
class IncomingCopyTest {
    private fun tmp(): File = Files.createTempDirectory("incoming").toFile()

    /** Never ends, and counts how much was read. */
    private class Endless : InputStream() {
        var served = 0L
        override fun read(): Int { served++; return 0x41 }
        override fun read(b: ByteArray, off: Int, len: Int): Int {
            java.util.Arrays.fill(b, off, off + len, 0x41)
            served += len
            return len
        }
    }

    @Test
    fun endlessStreamStopsAtTheBudgetAndLeavesNothing() {
        val dir = tmp()
        val dest = File(dir, "big.hc")
        val src = Endless()
        val limit = 5L shl 20
        assertEquals(IncomingCopy.Outcome.TOO_LARGE, IncomingCopy.copy(src, null, limit, dest))
        assertFalse("no partial file is kept", dest.exists())
        assertTrue("read stops right after the budget", src.served <= limit + (1 shl 20))
        dir.deleteRecursively()
    }

    @Test
    fun declaredOversizeIsRefusedBeforeTheFileExists() {
        val dir = tmp()
        val dest = File(dir, "big.hc")
        val src = Endless()
        assertEquals(IncomingCopy.Outcome.TOO_LARGE, IncomingCopy.copy(src, 10L shl 30, 1L shl 30, dest))
        assertFalse(dest.exists())
        assertEquals("nothing was read", 0L, src.served)
        dir.deleteRecursively()
    }

    @Test
    fun aLyingDeclaredSizeDoesNotWin() {
        val dir = tmp()
        val dest = File(dir, "liar.hc")
        // Declares 1 KiB, sends forever.
        assertEquals(IncomingCopy.Outcome.TOO_LARGE, IncomingCopy.copy(Endless(), 1024L, 3L shl 20, dest))
        assertFalse(dest.exists())
        dir.deleteRecursively()
    }

    @Test
    fun normalFileCopiesExactly() {
        val dir = tmp()
        val dest = File(dir, "ok.hc")
        val body = ByteArray(3 * 1024 * 1024 + 17) { (it * 13).toByte() }
        assertEquals(IncomingCopy.Outcome.OK, IncomingCopy.copy(ByteArrayInputStream(body), body.size.toLong(), 8L shl 20, dest))
        assertTrue(dest.readBytes().contentEquals(body))
        dir.deleteRecursively()
    }

    @Test
    fun budgetKeepsHeadroomAndNeverGoesNegative() {
        assertEquals(0L, IncomingCopy.budget(0L))
        assertEquals(0L, IncomingCopy.budget(SizeUnits.APP_STORAGE_HEADROOM - 1))
        assertEquals(100L, IncomingCopy.budget(SizeUnits.APP_STORAGE_HEADROOM + 100))
        assertEquals(SizeUnits.MAX_VOLUME, IncomingCopy.budget(Long.MAX_VALUE / 2))
    }
}
