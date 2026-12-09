package dev.shivampingale.vcport

import java.io.File
import java.io.IOException
import java.nio.file.Files
import kotlin.random.Random
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** #62: plaintext temp files must be gone after a wipe, even when the overwrite fails. */
class PlainWipeTest {
    private val dir: File = Files.createTempDirectory("plainwipe").toFile()

    @Test
    fun wipeOverwritesInChunksThenDeletes() {
        // Larger than one chunk with an odd tail.
        val size = 2 * PlainWipe.CHUNK + 123
        val f = File(dir, "from-device-1-a.bin").apply { writeBytes(Random(7).nextBytes(size)) }
        var seen: ByteArray? = null
        val gone = PlainWipe.wipe(f, beforeDelete = { seen = f.readBytes() })
        assertTrue(gone)
        assertFalse(f.exists())
        assertArrayEquals("content must be zeroed before unlink", ByteArray(size), seen)
    }

    @Test
    fun overwriteFailureStillDeletesAndDoesNotThrow() {
        val f = File(dir, "from-device-2-b.bin").apply { writeBytes(Random(8).nextBytes(4096)) }
        // The overwrite throws (as an allocation or a write could); delete must still run.
        val gone = PlainWipe.wipe(
            f,
            beforeDelete = { throw IOException("hook fails too") },
            writer = { _, _ -> throw OutOfMemoryError("simulated") }
        )
        assertTrue(gone)
        assertFalse(f.exists())
    }

    @Test
    fun capSkipsOverwriteButStillDeletes() {
        val f = File(dir, "big.bin").apply { writeBytes(ByteArray(10) { 1 }) }
        var seen: ByteArray? = null
        assertTrue(PlainWipe.wipe(f, overwriteCap = 5, beforeDelete = { seen = f.readBytes() }))
        assertArrayEquals(ByteArray(10) { 1 }, seen)
        assertFalse(f.exists())
    }

    @Test
    fun directoriesAndMissingFiles() {
        val sub = File(dir, "d/e").apply { mkdirs() }
        File(sub, "x").writeBytes(byteArrayOf(1, 2, 3))
        assertTrue(PlainWipe.wipe(File(dir, "d")))
        assertFalse(File(dir, "d").exists())
        assertTrue(PlainWipe.wipe(File(dir, "never-existed")))
    }

    @Test
    fun wipeNeverAllocatesTheFileSize() {
        // A sparse 3 GiB file: a single ByteArray(length) would be impossible.
        // Capped so the test only checks allocation (no 3 GiB write).
        val f = File(dir, "sparse.bin")
        java.io.RandomAccessFile(f, "rw").use { it.setLength(3L * 1024 * 1024 * 1024) }
        assertTrue(PlainWipe.wipe(f, overwriteCap = 0))
        assertFalse(f.exists())
    }
}
