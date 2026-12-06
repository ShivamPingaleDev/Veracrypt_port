package dev.shivampingale.vcport

import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.channels.FileChannel
import java.security.MessageDigest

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

    class SyncResult(val bytesWritten: Long, val chunksWritten: Int, val fingerprint: Fingerprint? = null)

    /** The source no longer matches what was copied in: someone else wrote to it. Nothing was overwritten that we had not checked. */
    class SourceChangedException(message: String) : IOException(message)

    /**
     * SHA-256 of every chunk of a container as [syncInPlace] walks it, taken
     * when the container was copied in from its source. Before a save
     * overwrites a chunk on the source, that chunk must still hash to this
     * value. So a container that was changed on another device, replaced, or
     * re-keyed since it was opened here is never overwritten with the stale
     * copy. Kept in memory only.
     */
    class Fingerprint internal constructor(val size: Long, internal val hashes: Map<Long, ByteArray>) {
        internal fun matches(pos: Long, buf: ByteBuffer, len: Int): Boolean {
            val want = hashes[pos] ?: return false
            return MessageDigest.isEqual(want, sha256(buf, len))
        }
    }

    /** The (start, length) chunks [syncInPlace] uses for a container of [n] bytes, in file order. */
    fun layout(n: Long): List<Pair<Long, Int>> {
        if (n <= 0L) return emptyList()
        val headEnd = minOf(HEADER_GROUP, n)
        val tailStart = maxOf(headEnd, n - HEADER_GROUP)
        val out = mutableListOf<Pair<Long, Int>>()
        fun add(start: Long, end: Long) {
            var pos = start
            while (pos < end) {
                val len = minOf(CHUNK.toLong(), end - pos).toInt()
                out.add(pos to len)
                pos += len
            }
        }
        add(0L, headEnd)
        add(headEnd, tailStart)
        add(tailStart, n)
        return out
    }

    /** Fingerprint of a file as [syncInPlace] would see it. [onProgress] gets 0..100. */
    fun fingerprint(file: File, onProgress: (Int) -> Unit = {}): Fingerprint =
        RandomAccessFile(file, "r").use { raf ->
            val ch = raf.channel
            val n = ch.size()
            val buf = ByteBuffer.allocate(CHUNK)
            val map = HashMap<Long, ByteArray>()
            var last = -1
            for ((pos, len) in layout(n)) {
                readFully(ch, buf, pos, len, allowShort = false)
                map[pos] = sha256(buf, len)
                val pct = ((pos + len) * 100 / n).toInt()
                if (pct != last) {
                    last = pct
                    onProgress(pct)
                }
            }
            Fingerprint(n, map)
        }

    private fun sha256(buf: ByteBuffer, len: Int): ByteArray {
        val md = MessageDigest.getInstance("SHA-256")
        val dup = buf.duplicate()
        dup.position(0)
        dup.limit(len)
        md.update(dup)
        return md.digest()
    }

    /**
     * Make [dst] byte-identical to [src], writing only differing chunks.
     * Body first, then fsync, then the trailing and leading header groups,
     * then shrink [dst] if it was longer, then fsync again.
     * [sync] is called at each commit point (fsync of the destination).
     */
    fun syncInPlace(src: FileChannel, dst: FileChannel, sync: () -> Unit): SyncResult =
        syncInPlace(src, dst, dst, sync)

    fun syncInPlace(src: FileChannel, dst: FileChannel, expected: Fingerprint?, sync: () -> Unit): SyncResult =
        syncInPlace(src, dst, dst, sync, expected)

    /**
     * Same as above with separate read and write channels on one destination,
     * as a SAF ParcelFileDescriptor gives (FileInputStream / FileOutputStream).
     */
    fun syncInPlace(
        src: FileChannel,
        dstRead: FileChannel,
        dst: FileChannel,
        sync: () -> Unit,
        expected: Fingerprint? = null
    ): SyncResult {
        val n = src.size()
        if (n <= 0L) throw IOException("empty source")
        val headEnd = minOf(HEADER_GROUP, n)
        val tailStart = maxOf(headEnd, n - HEADER_GROUP)
        val srcBuf = ByteBuffer.allocate(CHUNK)
        val dstBuf = ByteBuffer.allocate(CHUNK)
        var written = 0L
        var chunks = 0
        val newHashes = HashMap<Long, ByteArray>()
        val writtenAt = mutableListOf<Pair<Long, Int>>()
        // Containers never change size here; if one did, only the pre-checks apply.
        val guard = expected?.takeIf { it.size == n }

        if (expected != null) {
            // Cheap checks before any write: size, then both header groups.
            // A re-key or password change elsewhere shows up here.
            if (dstRead.size() != expected.size) {
                throw SourceChangedException("size changed: ${dstRead.size()} != ${expected.size}")
            }
            for ((pos, len) in layout(expected.size)) {
                if (pos >= headEnd && pos < tailStart) continue
                val have = readFully(dstRead, dstBuf, pos, len, allowShort = true)
                if (have != len || !expected.matches(pos, dstBuf, len)) {
                    throw SourceChangedException("header group changed at $pos")
                }
            }
        }

        fun syncRange(start: Long, end: Long) {
            var pos = start
            while (pos < end) {
                val len = minOf(CHUNK.toLong(), end - pos).toInt()
                readFully(src, srcBuf, pos, len, allowShort = false)
                val have = readFully(dstRead, dstBuf, pos, len, allowShort = true)
                // Body chunks are checked as they are reached. The body goes out
                // before the headers, so a mismatch here stops the save with the
                // old headers still in place.
                if (guard != null && (have != len || !guard.matches(pos, dstBuf, len))) {
                    throw SourceChangedException("chunk changed at $pos")
                }
                val differs = have != len || srcBuf != dstBuf
                // Unchanged chunks keep their checked hash; only rewritten ones are hashed again.
                if (guard != null) newHashes[pos] = if (differs) sha256(srcBuf, len) else guard.hashes.getValue(pos)
                if (differs) {
                    srcBuf.rewind()
                    var at = pos
                    while (srcBuf.hasRemaining()) at += dst.write(srcBuf, at)
                    written += len
                    chunks++
                    writtenAt.add(pos to len)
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
        // Read back every chunk that was written and compare with the source.
        // A drive that acknowledged a write it did not keep fails the save here.
        for ((pos, len) in writtenAt) {
            readFully(src, srcBuf, pos, len, allowShort = false)
            val have = readFully(dstRead, dstBuf, pos, len, allowShort = true)
            if (have != len || srcBuf != dstBuf) throw IOException("read-back mismatch at $pos")
        }
        return SyncResult(written, chunks, if (guard != null) Fingerprint(n, newHashes) else null)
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
