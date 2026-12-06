package dev.shivampingale.vcport

import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.channels.FileChannel

/**
 * Crash-safe save of an app-cache container back over its source.
 *
 * The old save opened the source with mode "w" and streamed the whole cache
 * over it. A kill, crash or full disk mid-save left the user's only copy
 * truncated. This object never truncates before the new bytes are on disk:
 *
 *  - `file:` sources get a real atomic replace: copy to `<name>.vcport-new`
 *    beside the source, fsync, then rename over it (same as the iOS app's
 *    replaceItemAt staging save).
 *  - `content:` (SAF) sources cannot be renamed through a single-document
 *    grant, so [syncInPlace] opens the document "rw" (no truncate), compares
 *    it chunk by chunk with the cache and rewrites only the chunks that
 *    differ. The VeraCrypt header groups (first and last 128 KiB) are written
 *    last, after the body is fsynced, so an interrupted save leaves the old
 *    headers over a body that the same master key still decrypts. Running the
 *    sync again finishes an interrupted save, since it is idempotent.
 *
 * This file has no Android imports so the core can be tested on a plain JVM.
 */
object SafeSave {
    /** VeraCrypt TC_VOLUME_HEADER_GROUP_SIZE: primary+hidden headers, and the backup group at the end. */
    const val HEADER_GROUP = 128L * 1024
    private const val CHUNK = 1 shl 20

    class SyncResult(val bytesWritten: Long, val chunksWritten: Int)

    /**
     * Make [dst] byte-identical to [src], writing only differing chunks.
     * Body first, then fsync, then the trailing and leading header groups,
     * then shrink [dst] if it was longer, then fsync again.
     * [sync] is called at each commit point (fsync of the destination).
     */
    fun syncInPlace(src: FileChannel, dst: FileChannel, sync: () -> Unit): SyncResult =
        syncInPlace(src, dst, dst, sync)

    /**
     * Same as above with separate read and write channels on one destination,
     * as a SAF ParcelFileDescriptor gives (FileInputStream / FileOutputStream).
     */
    fun syncInPlace(src: FileChannel, dstRead: FileChannel, dst: FileChannel, sync: () -> Unit): SyncResult {
        val n = src.size()
        if (n <= 0L) throw IOException("empty source")
        val headEnd = minOf(HEADER_GROUP, n)
        val tailStart = maxOf(headEnd, n - HEADER_GROUP)
        val srcBuf = ByteBuffer.allocate(CHUNK)
        val dstBuf = ByteBuffer.allocate(CHUNK)
        var written = 0L
        var chunks = 0

        fun syncRange(start: Long, end: Long) {
            var pos = start
            while (pos < end) {
                val len = minOf(CHUNK.toLong(), end - pos).toInt()
                readFully(src, srcBuf, pos, len, allowShort = false)
                val have = readFully(dstRead, dstBuf, pos, len, allowShort = true)
                if (have != len || srcBuf != dstBuf) {
                    srcBuf.rewind()
                    var at = pos
                    while (srcBuf.hasRemaining()) at += dst.write(srcBuf, at)
                    written += len
                    chunks++
                }
                pos += len
            }
        }

        syncRange(headEnd, tailStart)
        sync()
        syncRange(tailStart, n)
        syncRange(0L, headEnd)
        sync()
        if (dst.size() > n) {
            dst.truncate(n)
            sync()
        }
        if (dst.size() != n) throw IOException("size mismatch after save: ${dst.size()} != $n")
        return SyncResult(written, chunks)
    }

    /** Reads [len] bytes at [pos] into [buf] (flipped). Returns bytes read. */
    private fun readFully(ch: FileChannel, buf: ByteBuffer, pos: Long, len: Int, allowShort: Boolean): Int {
        buf.clear()
        buf.limit(len)
        var at = pos
        while (buf.hasRemaining()) {
            val r = ch.read(buf, at)
            if (r < 0) break
            at += r
        }
        val got = buf.position()
        if (got != len && !allowShort) throw IOException("short read at $pos")
        buf.flip()
        return got
    }

    /**
     * Atomic replace for a plain file path: staging copy beside [target],
     * fsync, rename. The rename is atomic on one filesystem; on failure the
     * staging file is removed and [target] is untouched.
     */
    fun replaceFileAtomically(src: File, target: File): Boolean {
        if (!src.isFile || src.length() <= 0L) return false
        val dir = target.absoluteFile.parentFile ?: return false
        val staging = File(dir, target.name + ".vcport-new")
        return try {
            if (staging.exists()) staging.delete()
            val expected = src.length()
            FileOutputStream(staging).use { out ->
                val copied = src.inputStream().use { it.copyTo(out) }
                out.flush()
                out.fd.sync()
                if (copied != expected) throw IOException("short copy")
            }
            if (!staging.renameTo(target)) throw IOException("rename failed")
            syncDir(dir)
            true
        } catch (_: Exception) {
            staging.delete()
            false
        }
    }

    /** Best-effort fsync of a directory so the rename itself is durable. */
    private fun syncDir(dir: File) {
        try {
            FileChannel.open(dir.toPath(), java.nio.file.StandardOpenOption.READ).use { it.force(true) }
        } catch (_: Exception) {
        }
    }

    /** Convenience for tests and file paths that are not SAF documents. */
    fun syncFileInPlace(src: File, dst: File): SyncResult =
        RandomAccessFile(src, "r").use { s ->
            RandomAccessFile(dst, "rw").use { d ->
                syncInPlace(s.channel, d.channel) { d.fd.sync() }
            }
        }
}
