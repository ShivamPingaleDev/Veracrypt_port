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
import org.junit.Assert.fail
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

class SafeSaveGuardTest {
    private val dir: File = Files.createTempDirectory("safeguard").toFile()
    private val size = 5 * 1024 * 1024 + 1536

    private fun file(name: String, bytes: ByteArray) = File(dir, name).apply { writeBytes(bytes) }

    private fun sync(src: File, dst: File, fp: SafeSave.Fingerprint?): SafeSave.SyncResult =
        RandomAccessFile(src, "r").use { s ->
            RandomAccessFile(dst, "rw").use { d -> SafeSave.syncInPlace(s.channel, d.channel, fp) { d.fd.sync() } }
        }

    @Test
    fun unchangedSourceSavesAndReturnsTheNextFingerprint() {
        val orig = Random(11).nextBytes(size)
        val source = file("usb.hc", orig)
        val cache = file("cache.hc", orig)
        val fp = SafeSave.fingerprint(cache)
        cache.writeBytes(orig.copyOf().also { it[3 * 1024 * 1024] = 7 })
        val r = sync(cache, source, fp)
        assertArrayEquals(cache.readBytes(), source.readBytes())
        // Second save with the returned fingerprint also passes the guard.
        cache.writeBytes(cache.readBytes().also { it[100] = 9 })
        sync(cache, source, r.fingerprint)
        assertArrayEquals(cache.readBytes(), source.readBytes())
    }

    @Test
    fun headerChangedElsewhereIsRefusedBeforeAnyWrite() {
        val orig = Random(12).nextBytes(size)
        val source = file("usb.hc", orig)
        val cache = file("cache.hc", orig)
        val fp = SafeSave.fingerprint(cache)
        cache.writeBytes(orig.copyOf().also { it[2 * 1024 * 1024] = 1; it[size - 10] = 1 })
        val rekeyed = orig.copyOf().also { it[64] = (it[64] + 1).toByte() } // password changed on a desktop
        source.writeBytes(rekeyed)
        try {
            sync(cache, source, fp)
            fail("stale cache overwrote a changed source")
        } catch (_: SafeSave.SourceChangedException) {
        }
        assertArrayEquals(rekeyed, source.readBytes())
    }

    @Test
    fun bodyChangedElsewhereStopsBeforeHeadersAreWritten() {
        val orig = Random(13).nextBytes(size)
        val source = file("usb.hc", orig)
        val cache = file("cache.hc", orig)
        val fp = SafeSave.fingerprint(cache)
        val edited = orig.copyOf().also { it[0] = 1; it[size - 1] = 1 }
        cache.writeBytes(edited)
        val other = orig.copyOf().also { it[4 * 1024 * 1024 + 3] = (it[4 * 1024 * 1024 + 3] + 1).toByte() }
        source.writeBytes(other)
        try {
            sync(cache, source, fp)
            fail("expected SourceChangedException")
        } catch (_: SafeSave.SourceChangedException) {
        }
        val now = source.readBytes()
        assertEquals(other[0], now[0])
        assertEquals(other[size - 1], now[size - 1])
    }

    @Test
    fun resizedSourceIsRefused() {
        val orig = Random(14).nextBytes(size)
        val cache = file("cache.hc", orig)
        val fp = SafeSave.fingerprint(cache)
        val source = file("usb.hc", orig + ByteArray(4096))
        try {
            sync(cache, source, fp)
            fail("expected SourceChangedException")
        } catch (_: SafeSave.SourceChangedException) {
        }
        assertEquals((size + 4096).toLong(), source.length())
    }

    @Test
    fun layoutCoversEveryByteOnce() {
        for (n in listOf(1L, 4096L, 128L * 1024, 300_000L, 5L * 1024 * 1024 + 7)) {
            var next = 0L
            for ((pos, len) in SafeSave.layout(n)) {
                assertEquals(next, pos)
                assertTrue(len > 0)
                next = pos + len
            }
            assertEquals(n, next)
        }
    }
}

class SafeSaveReadBackTest {
    @Test
    fun destinationThatDropsWritesFailsTheSave() {
        val dir = Files.createTempDirectory("readback").toFile()
        val size = 3 * 1024 * 1024
        val src = File(dir, "cache.hc").apply { writeBytes(Random(21).nextBytes(size)) }
        val dst = File(dir, "usb.hc").apply { writeBytes(ByteArray(size)) }
        RandomAccessFile(src, "r").use { s ->
            RandomAccessFile(dst, "rw").use { d ->
                val swallow = object : java.nio.channels.FileChannel() {
                    val real = d.channel
                    override fun read(dst: java.nio.ByteBuffer) = real.read(dst)
                    override fun read(dsts: Array<out java.nio.ByteBuffer>, offset: Int, length: Int) = real.read(dsts, offset, length)
                    override fun write(src: java.nio.ByteBuffer): Int { val n = src.remaining(); src.position(src.limit()); return n }
                    override fun write(srcs: Array<out java.nio.ByteBuffer>, offset: Int, length: Int) = 0L
                    override fun position() = real.position()
                    override fun position(newPosition: Long) = apply { real.position(newPosition) }
                    override fun size() = real.size()
                    override fun truncate(size: Long) = apply { real.truncate(size) }
                    override fun force(metaData: Boolean) = real.force(metaData)
                    override fun transferTo(position: Long, count: Long, target: java.nio.channels.WritableByteChannel) = 0L
                    override fun transferFrom(src: java.nio.channels.ReadableByteChannel, position: Long, count: Long) = 0L
                    override fun read(dst: java.nio.ByteBuffer, position: Long) = real.read(dst, position)
                    override fun write(src: java.nio.ByteBuffer, position: Long): Int { val n = src.remaining(); src.position(src.limit()); return n }
                    override fun map(mode: MapMode, position: Long, size: Long) = real.map(mode, position, size)
                    override fun lock(position: Long, size: Long, shared: Boolean) = real.lock(position, size, shared)
                    override fun tryLock(position: Long, size: Long, shared: Boolean) = real.tryLock(position, size, shared)
                    override fun implCloseChannel() {}
                }
                try {
                    SafeSave.syncInPlace(s.channel, d.channel, swallow, { })
                    fail("save reported success though nothing was written")
                } catch (_: IOException) {
                }
            }
        }
    }
}
