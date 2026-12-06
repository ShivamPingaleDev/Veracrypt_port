package dev.shivampingale.vcport

import java.io.IOException

/** A whole disk the USB slots read and write: a real stick, or a disk image in tests. */
interface OtgBlockIo {
    val blockSize: Int
    val sizeBytes: Long
    fun read(offset: Long, dst: ByteArray, dstOff: Int = 0, length: Int = dst.size - dstOff): Int
    fun write(offset: Long, src: ByteArray, srcOff: Int = 0, length: Int = src.size - srcOff): Int
    fun flush(): Boolean
    fun close()
}

/** Disk image stand-in for a stick (emulator UI tests, JVM tests). */
class FileBlockIo(file: java.io.File, override val blockSize: Int = 512) : OtgBlockIo {
    private val raf = java.io.RandomAccessFile(file, "rw")
    override val sizeBytes: Long = raf.length()

    @Volatile
    var gone = false

    override fun read(offset: Long, dst: ByteArray, dstOff: Int, length: Int): Int = synchronized(raf) {
        if (gone) throw UsbGoneException()
        raf.seek(offset)
        var done = 0
        while (done < length) {
            val n = raf.read(dst, dstOff + done, length - done)
            if (n <= 0) break
            done += n
        }
        done
    }

    override fun write(offset: Long, src: ByteArray, srcOff: Int, length: Int): Int = synchronized(raf) {
        if (gone) throw UsbGoneException()
        raf.seek(offset)
        raf.write(src, srcOff, length)
        length
    }

    override fun flush(): Boolean = synchronized(raf) {
        if (gone) return false
        try {
            raf.fd.sync()
            true
        } catch (_: Exception) {
            false
        }
    }

    override fun close() {
        try {
            raf.close()
        } catch (_: Exception) {
        }
    }
}

/**
 * JNI target for overlay File.cpp USB slots. Paths are /vcport-otg-dev/N,
 * never /proc/self/fd.
 *
 * Each slot counts the reads and writes in flight. [release] stops new IO,
 * waits for the ones in flight (bounded), flushes the drive cache and only
 * then closes the device, so a close can no longer race a read that already
 * copied the slot (#19). [markDeviceGone] makes all IO on an unplugged drive
 * fail at once instead of waiting on USB timeouts.
 */
object OtgBlockStore {
    class Slot internal constructor(
        val io: OtgBlockIo,
        val byteOffset: Long,
        val byteLength: Long,
        val label: String,
        /** UsbDevice.deviceName, or "" for a disk image. */
        val deviceName: String
    ) {
        internal var active = 0
        internal var closing = false
        @Volatile
        internal var gone = false
    }

    const val MAX_SLOTS = 8
    private const val PREFIX = "/vcport-otg-dev/"

    private val lock = Object()
    private val slots = arrayOfNulls<Slot>(MAX_SLOTS)

    /** How long [release] waits for IO already in flight. One USB timeout plus margin. */
    var drainTimeoutMs = 10_000L

    fun bindFile(
        file: java.io.File,
        byteOffset: Long,
        byteLength: Long,
        label: String,
        blockSize: Int = 512,
        deviceName: String = ""
    ): String = bindIo(FileBlockIo(file, blockSize), byteOffset, byteLength, label, deviceName)

    fun bind(scsi: UsbMassStorage, candidate: OtgCandidate): String =
        bindIo(scsi, candidate.byteOffset, candidate.byteLength, candidate.label, scsi.deviceName)

    fun bindIo(io: OtgBlockIo, byteOffset: Long, byteLength: Long, label: String, deviceName: String): String {
        if (io.blockSize !in UsbMassStorage.SUPPORTED_BLOCK_SIZES) throw IOException("Unsupported block size")
        if (byteOffset < 0 || byteLength <= 0) throw IOException("Bad USB partition range")
        val end = try {
            Math.addExact(byteOffset, byteLength)
        } catch (_: ArithmeticException) {
            throw IOException("Bad USB partition range")
        }
        if (end > io.sizeBytes) throw IOException("USB partition is past the end of the disk")
        if (byteOffset % io.blockSize != 0L || byteLength % io.blockSize != 0L) {
            throw IOException("USB partition is not sector aligned")
        }
        synchronized(lock) {
            val index = slots.indexOfFirst { it == null }
            if (index < 0) throw IllegalStateException("No USB slot left")
            slots[index] = Slot(io, byteOffset, byteLength, label, deviceName)
            return pathFor(index)
        }
    }

    fun pathFor(slot: Int): String = "$PREFIX$slot"

    fun isPath(path: String): Boolean = path.startsWith(PREFIX)

    fun isReady(path: String): Boolean = synchronized(lock) {
        val s = slotOf(path)?.let { slots[it] } ?: return false
        !s.closing && !s.gone
    }

    fun label(path: String): String? = synchronized(lock) { slotOf(path)?.let { slots[it]?.label } }

    fun deviceName(path: String): String? = synchronized(lock) { slotOf(path)?.let { slots[it]?.deviceName } }

    /** Paths bound to [deviceName] that are still in the table. */
    fun pathsForDevice(deviceName: String): List<String> = synchronized(lock) {
        slots.indices.filter { slots[it]?.deviceName == deviceName && deviceName.isNotEmpty() }.map { pathFor(it) }
    }

    /**
     * The drive was unplugged or its permission was revoked. IO on its slots
     * now fails at once. The slots stay in the table until [release] so the
     * caller can close the volume handles first. Returns the affected paths.
     */
    fun markDeviceGone(deviceName: String): List<String> {
        val hit = synchronized(lock) {
            slots.indices.filter { slots[it]?.deviceName == deviceName && deviceName.isNotEmpty() }
                .onEach { slots[it]?.gone = true }
        }
        hit.forEach { i -> synchronized(lock) { slots[i] }?.io?.let { if (it is UsbMassStorage) it.markGone() } }
        return hit.map { pathFor(it) }
    }

    /** Test hook: simulate unplug of a disk-image slot. */
    fun markPathGone(path: String) {
        val s = synchronized(lock) { slotOf(path)?.let { slots[it] } } ?: return
        s.gone = true
        (s.io as? FileBlockIo)?.gone = true
        (s.io as? UsbMassStorage)?.markGone()
    }

    /**
     * Close one slot: refuse new IO, wait for IO in flight, flush the drive
     * cache, close. Returns false when the flush failed or the drive was gone,
     * so the caller can say the last writes may not be on the stick.
     */
    fun release(path: String, flush: Boolean = true): Boolean {
        val index = slotOf(path) ?: return true
        val s = synchronized(lock) {
            val s = slots[index] ?: return true
            s.closing = true
            val deadline = System.currentTimeMillis() + drainTimeoutMs
            while (s.active > 0) {
                val left = deadline - System.currentTimeMillis()
                if (left <= 0) break
                lock.wait(left)
            }
            slots[index] = null
            s
        }
        val ok = when {
            s.gone -> false
            flush -> s.io.flush()
            else -> true
        }
        s.io.close()
        return ok
    }

    fun releaseAll(flush: Boolean = true) {
        for (i in 0 until MAX_SLOTS) release(pathFor(i), flush)
    }

    private fun slotOf(path: String): Int? {
        if (!isPath(path) || path.length != PREFIX.length + 1) return null
        val n = path.last() - '0'
        return n.takeIf { it in 0 until MAX_SLOTS }
    }

    private fun acquire(slot: Int): Slot? = synchronized(lock) {
        val s = slots.getOrNull(slot) ?: return null
        if (s.closing || s.gone) return null
        s.active++
        s
    }

    private fun done(s: Slot) = synchronized(lock) {
        s.active--
        if (s.active <= 0) lock.notifyAll()
    }

    @JvmStatic
    fun nativeReady(slot: Int): Boolean = synchronized(lock) {
        val s = slots.getOrNull(slot)
        s != null && !s.closing && !s.gone
    }

    @JvmStatic
    fun nativeSize(slot: Int): Long = synchronized(lock) { slots.getOrNull(slot)?.byteLength ?: -1L }

    @JvmStatic
    fun nativeSectorSize(slot: Int): Int = synchronized(lock) { slots.getOrNull(slot)?.io?.blockSize ?: 512 }

    @JvmStatic
    fun nativeRead(slot: Int, offset: Long, buf: ByteArray): Int {
        val s = acquire(slot) ?: return -1
        try {
            if (offset < 0 || offset >= s.byteLength) return -1
            val n = minOf(buf.size.toLong(), s.byteLength - offset).toInt()
            return s.io.read(s.byteOffset + offset, buf, 0, n)
        } catch (_: Exception) {
            return -1
        } finally {
            done(s)
        }
    }

    @JvmStatic
    fun nativeWrite(slot: Int, offset: Long, buf: ByteArray): Int {
        val s = acquire(slot) ?: return -1
        try {
            if (offset < 0 || offset >= s.byteLength) return -1
            // A write that would run past the partition is refused whole, never cut short.
            if (buf.size.toLong() > s.byteLength - offset) return -1
            return s.io.write(s.byteOffset + offset, buf, 0, buf.size)
        } catch (_: Exception) {
            return -1
        } finally {
            done(s)
        }
    }

    /** SYNCHRONIZE CACHE for native File::Flush. 0 on success, -1 on failure. */
    @JvmStatic
    fun nativeFlush(slot: Int): Int {
        val s = acquire(slot) ?: return -1
        try {
            return if (s.io.flush()) 0 else -1
        } finally {
            done(s)
        }
    }
}
