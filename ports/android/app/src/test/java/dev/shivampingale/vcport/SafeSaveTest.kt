package dev.shivampingale.vcport

import java.io.File
import java.io.IOException
import java.io.RandomAccessFile
import java.nio.file.Files
import kotlin.random.Random
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class SafeSaveTest {
    private val dir: File = Files.createTempDirectory("safesave").toFile()
    private val size = 3 * 1024 * 1024 + 4096 // body + header groups, odd tail chunk

    private fun file(name: String, bytes: ByteArray) = File(dir, name).apply { writeBytes(bytes) }

    @Test
    fun syncMakesDestinationIdenticalAndWritesOnlyChangedChunks() {
        val old = Random(1).nextBytes(size)
        val new = old.copyOf().also { it[2 * 1024 * 1024 + 5] = (it[2 * 1024 * 1024 + 5] + 1).toByte() }
        val src = file("cache.hc", new)
        val dst = file("source.hc", old)
        val r = SafeSave.syncFileInPlace(src, dst)
        assertArrayEquals(new, dst.readBytes())
        assertEquals(1, r.chunksWritten)
        assertEquals(0, SafeSave.syncFileInPlace(src, dst).chunksWritten)
    }

    @Test
    fun syncShrinksAndGrowsDestination() {
        val new = Random(2).nextBytes(size)
        val src = file("cache.hc", new)
        val longer = file("long.hc", Random(3).nextBytes(size + 777_000))
        SafeSave.syncFileInPlace(src, longer)
        assertArrayEquals(new, longer.readBytes())
        val empty = file("empty.hc", ByteArray(0))
        SafeSave.syncFileInPlace(src, empty)
        assertArrayEquals(new, empty.readBytes())
        val tiny = file("tiny.hc", ByteArray(10))
        val small = file("small.hc", Random(4).nextBytes(50_000))
        SafeSave.syncFileInPlace(small, tiny)
        assertArrayEquals(small.readBytes(), tiny.readBytes())
    }

    /** Simulates a kill mid-save: the destination keeps its length and its old headers. */
    @Test
    fun interruptedSyncNeverTruncatesAndWritesHeadersLast() {
        val old = Random(5).nextBytes(size)
        val new = Random(6).nextBytes(size)
        val src = file("cache.hc", new)
        val dst = file("source.hc", old)
        var syncs = 0
        try {
            RandomAccessFile(src, "r").use { s ->
                RandomAccessFile(dst, "rw").use { d ->
                    SafeSave.syncInPlace(s.channel, d.channel) {
                        if (++syncs == 1) throw IOException("killed")
                    }
                }
            }
        } catch (_: IOException) {
        }
        val after = dst.readBytes()
        assertEquals(size, after.size)
        val h = SafeSave.HEADER_GROUP.toInt()
        assertArrayEquals(old.copyOfRange(0, h), after.copyOfRange(0, h))
        assertArrayEquals(old.copyOfRange(size - h, size), after.copyOfRange(size - h, size))
        assertArrayEquals(new.copyOfRange(h, size - h), after.copyOfRange(h, size - h))
        // Running the save again completes it.
        SafeSave.syncFileInPlace(src, dst)
        assertArrayEquals(new, dst.readBytes())
    }

    @Test
    fun emptySourceIsRejectedWithoutTouchingDestination() {
        val old = Random(7).nextBytes(1000)
        val dst = file("source.hc", old)
        try {
            SafeSave.syncFileInPlace(file("cache.hc", ByteArray(0)), dst)
        } catch (_: IOException) {
        }
        assertArrayEquals(old, dst.readBytes())
        assertFalse(SafeSave.replaceFileAtomically(File(dir, "cache.hc"), dst))
        assertArrayEquals(old, dst.readBytes())
    }

    @Test
    fun atomicReplaceSwapsWholeFileAndLeavesNoStaging() {
        val new = Random(8).nextBytes(size)
        val dst = file("source.hc", Random(9).nextBytes(size / 2))
        assertTrue(SafeSave.replaceFileAtomically(file("cache.hc", new), dst))
        assertArrayEquals(new, dst.readBytes())
        assertFalse(File(dir, "source.hc.vcport-new").exists())
    }
}
