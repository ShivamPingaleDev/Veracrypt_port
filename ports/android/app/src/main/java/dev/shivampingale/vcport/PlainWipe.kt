package dev.shivampingale.vcport

import java.io.File
import java.io.RandomAccessFile

/**
 * Overwrite-then-delete for plaintext temp files (#62). Pure java.io so the
 * JVM unit tests can run it.
 *
 * Rules:
 * - The overwrite goes through a fixed 1 MiB buffer. It never allocates a
 *   buffer the size of the file, so a large file cannot fail the wipe with
 *   OutOfMemoryError.
 * - The file is always deleted, even when the overwrite fails part-way.
 * - [wipe] never throws, so a caller's `finally` block keeps going (for
 *   example the transfer queue still finishes the rest of a multi-file copy).
 */
object PlainWipe {
    const val CHUNK = 1 shl 20

    /**
     * Zero up to [overwriteCap] bytes of [file], then delete it. Directories
     * are wiped recursively. Returns true when nothing is left at that path.
     * [beforeDelete] and [writer] are test hooks.
     */
    fun wipe(
        file: File,
        overwriteCap: Long = Long.MAX_VALUE,
        beforeDelete: (() -> Unit)? = null,
        writer: (File, Long) -> Unit = ::overwrite
    ): Boolean {
        try {
            if (!file.exists()) return true
            if (file.isDirectory) {
                file.listFiles()?.forEach { wipe(it, overwriteCap, null, writer) }
            } else {
                val len = file.length().coerceAtLeast(0L)
                if (len in 1L..overwriteCap) writer(file, len)
            }
        } catch (_: Throwable) {
            // Fall through to delete. An overwrite failure must not keep the name.
        } finally {
            try {
                beforeDelete?.invoke()
            } catch (_: Throwable) {
            }
            try {
                file.delete()
            } catch (_: Throwable) {
            }
        }
        return try {
            !file.exists()
        } catch (_: Throwable) {
            false
        }
    }

    /** Zero [length] bytes from the start of [file] in [CHUNK] steps, then fsync. */
    fun overwrite(file: File, length: Long) {
        RandomAccessFile(file, "rw").use { raf -> zeroFill(raf, length) }
    }

    fun zeroFill(raf: RandomAccessFile, length: Long) {
        val zeros = ByteArray(CHUNK)
        raf.seek(0L)
        var left = length
        while (left > 0L) {
            val n = if (left < CHUNK) left.toInt() else CHUNK
            raf.write(zeros, 0, n)
            left -= n
        }
        try {
            raf.fd.sync()
        } catch (_: Exception) {
        }
    }
}
