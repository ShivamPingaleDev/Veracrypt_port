package dev.shivampingale.vcport

import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

/** The two bulk endpoints of a USB mass-storage interface. A fake one drives the JVM tests. */
interface UsbBulkPipe {
    /** Bytes sent, or negative on error/stall/unplug. */
    fun bulkOut(buf: ByteArray, off: Int, len: Int, timeoutMs: Int): Int

    /** Bytes received, or negative on error/stall/unplug. */
    fun bulkIn(buf: ByteArray, off: Int, len: Int, timeoutMs: Int): Int

    /** Bulk-Only Mass Storage Reset plus clear HALT on both endpoints. */
    fun resetRecovery(): Boolean

    fun close()
}

/** Thrown once the drive is known to be unplugged or its permission is gone. */
class UsbGoneException(message: String = "USB drive removed") : IOException(message)

/**
 * USB Mass Storage Bulk-Only Transport with SCSI block commands.
 *
 * Hardening over the first version (issues #6 and #19):
 *  - Block size must be 512, 1024, 2048 or 4096. Anything else is refused.
 *  - READ CAPACITY(16) when READ CAPACITY(10) says the disk is 2 TiB or more,
 *    and READ/WRITE(16) for any LBA that does not fit 32 bits. READ(10) used
 *    to drop the high LBA bits and address the wrong place on large disks.
 *  - Every offset and length is checked against the disk size with exact
 *    arithmetic before a command is built.
 *  - Aligned runs go out as multi-block commands (up to [MAX_TRANSFER] bytes)
 *    instead of one command per sector. Only the unaligned head and tail of
 *    a write are read-modify-write.
 *  - [flush] sends SYNCHRONIZE CACHE so writes are on the stick before a
 *    slot is released.
 *  - After a transport error the Bulk-Only reset recovery runs once so the
 *    next command starts in sync, instead of every later command failing.
 *  - [markGone] makes every later call fail fast with [UsbGoneException]
 *    (unplug, permission revoked, panic). No command is sent after that.
 */
class UsbMassStorage(
    private val pipe: UsbBulkPipe,
    val deviceName: String,
    /**
     * Read every written run back and compare before reporting success.
     * Never trust that a stick stored what it acknowledged: cheap fakes,
     * failing flash and loose cables all ACK writes that never land. Costs
     * one extra read per write.
     */
    val verifyWrites: Boolean = true
) : OtgBlockIo {
    override val blockSize: Int
    val blockCount: Long
    override val sizeBytes: Long
    val uses16ByteCommands: Boolean

    private val lock = ReentrantLock()
    private var tag = 1

    @Volatile
    var gone = false
        private set

    @Volatile
    private var closed = false

    init {
        var cap10: ByteArray? = null
        var lastError: IOException? = null
        // Many sticks report UNIT ATTENTION on the first command after attach.
        for (attempt in 0 until 3) {
            try {
                cap10 = command(cdb10(OP_READ_CAPACITY_10, 0L, 0), 8, null)
                break
            } catch (e: ScsiCheckCondition) {
                lastError = e
                requestSenseQuietly()
            } catch (e: UsbGoneException) {
                throw e
            } catch (e: IOException) {
                // Data stage stalled; reset recovery already ran inside command().
                lastError = e
            }
        }
        val c10 = cap10 ?: throw (lastError ?: IOException("USB READ CAPACITY failed"))
        val b10 = ByteBuffer.wrap(c10).order(ByteOrder.BIG_ENDIAN)
        val last32 = b10.int.toLong() and 0xffffffffL
        var size = b10.int
        var lastLba = last32
        if (last32 == 0xffffffffL) {
            val cdb = ByteArray(16)
            cdb[0] = OP_SERVICE_ACTION_IN_16
            cdb[1] = SA_READ_CAPACITY_16
            cdb[13] = 32
            val c16 = command(cdb, 32, null, minIn = 12)
            val b16 = ByteBuffer.wrap(c16).order(ByteOrder.BIG_ENDIAN)
            lastLba = b16.long
            size = b16.int
        }
        if (size !in SUPPORTED_BLOCK_SIZES) throw IOException("USB block size $size not supported")
        if (lastLba < 0L || lastLba >= MAX_BLOCKS) throw IOException("USB capacity out of range")
        blockSize = size
        blockCount = lastLba + 1
        sizeBytes = Math.multiplyExact(blockCount, blockSize.toLong())
        uses16ByteCommands = lastLba > 0xffffffffL || last32 == 0xffffffffL
    }

    fun markGone() {
        gone = true
    }

    override fun read(offset: Long, dst: ByteArray, dstOff: Int, length: Int): Int {
        checkRange(offset, dst.size, dstOff, length)
        if (length == 0) return 0
        lock.withLock {
            ensureLive()
            var done = 0
            while (done < length) {
                val abs = offset + done
                val lba = abs / blockSize
                val skip = (abs % blockSize).toInt()
                if (skip == 0 && length - done >= blockSize) {
                    val blocks = minOf((length - done) / blockSize, MAX_TRANSFER / blockSize)
                    val n = blocks * blockSize
                    readBlocks(lba, blocks, dst, dstOff + done)
                    done += n
                } else {
                    val chunk = minOf(length - done, blockSize - skip)
                    val block = ByteArray(blockSize)
                    readBlocks(lba, 1, block, 0)
                    System.arraycopy(block, skip, dst, dstOff + done, chunk)
                    done += chunk
                }
            }
            return done
        }
    }

    override fun write(offset: Long, src: ByteArray, srcOff: Int, length: Int): Int {
        checkRange(offset, src.size, srcOff, length)
        if (length == 0) return 0
        lock.withLock {
            ensureLive()
            var done = 0
            while (done < length) {
                val abs = offset + done
                val lba = abs / blockSize
                val skip = (abs % blockSize).toInt()
                if (skip == 0 && length - done >= blockSize) {
                    val blocks = minOf((length - done) / blockSize, MAX_TRANSFER / blockSize)
                    writeBlocks(lba, blocks, src, srcOff + done)
                    done += blocks * blockSize
                } else {
                    val chunk = minOf(length - done, blockSize - skip)
                    val block = ByteArray(blockSize)
                    readBlocks(lba, 1, block, 0)
                    System.arraycopy(src, srcOff + done, block, skip, chunk)
                    writeBlocks(lba, 1, block, 0)
                    done += chunk
                }
            }
            return done
        }
    }

    /**
     * SYNCHRONIZE CACHE(10). A stick that does not implement it answers
     * CHECK CONDITION; that is treated as "nothing cached" (true). A transport
     * failure or an unplugged drive is false.
     */
    override fun flush(): Boolean {
        if (gone || closed) return false
        return lock.withLock {
            try {
                ensureLive()
                command(cdb10(OP_SYNCHRONIZE_CACHE_10, 0L, 0), 0, null)
                true
            } catch (_: ScsiCheckCondition) {
                requestSenseQuietly()
                true
            } catch (_: Exception) {
                false
            }
        }
    }

    override fun close() {
        if (closed) return
        // Unplug: a transfer still waiting on its timeout holds the lock. Do not
        // wait for it; closing the connection makes that transfer return.
        if (gone) {
            closed = true
            pipe.close()
            return
        }
        lock.withLock {
            closed = true
            pipe.close()
        }
    }

    private fun ensureLive() {
        if (gone) throw UsbGoneException()
        if (closed) throw IOException("USB device closed")
    }

    private fun checkRange(offset: Long, arraySize: Int, arrayOff: Int, length: Int) {
        if (offset < 0 || length < 0 || arrayOff < 0 || arrayOff > arraySize - length) {
            throw IOException("USB IO argument out of range")
        }
        val end = try {
            Math.addExact(offset, length.toLong())
        } catch (_: ArithmeticException) {
            throw IOException("USB IO past end of disk")
        }
        if (end > sizeBytes) throw IOException("USB IO past end of disk")
    }

    private fun readBlocks(lba: Long, blocks: Int, dst: ByteArray, dstOff: Int) {
        val n = blocks * blockSize
        val data = command(rwCdb(read = true, lba = lba, blocks = blocks), n, null)
        System.arraycopy(data, 0, dst, dstOff, n)
    }

    private fun writeBlocks(lba: Long, blocks: Int, src: ByteArray, srcOff: Int) {
        val n = blocks * blockSize
        val data = if (srcOff == 0 && src.size == n) src else src.copyOfRange(srcOff, srcOff + n)
        command(rwCdb(read = false, lba = lba, blocks = blocks), 0, data)
        if (verifyWrites) {
            val back = command(rwCdb(read = true, lba = lba, blocks = blocks), n, null)
            if (!java.security.MessageDigest.isEqual(back, data)) {
                throw IOException("USB write did not read back the same at LBA $lba")
            }
        }
    }

    private fun rwCdb(read: Boolean, lba: Long, blocks: Int): ByteArray {
        if (blocks <= 0 || lba < 0 || lba + blocks > blockCount) throw IOException("USB LBA out of range")
        val needs16 = uses16ByteCommands || lba + blocks - 1 > 0xffffffffL
        return if (needs16) {
            val cdb = ByteArray(16)
            cdb[0] = if (read) OP_READ_16 else OP_WRITE_16
            for (i in 0 until 8) cdb[2 + i] = ((lba ushr (56 - 8 * i)) and 0xff).toByte()
            for (i in 0 until 4) cdb[10 + i] = ((blocks.toLong() ushr (24 - 8 * i)) and 0xff).toByte()
            cdb
        } else {
            cdb10(if (read) OP_READ_10 else OP_WRITE_10, lba, blocks)
        }
    }

    private fun cdb10(op: Byte, lba: Long, blocks: Int): ByteArray {
        if (blocks > 0xffff) throw IOException("USB transfer too large")
        val cdb = ByteArray(10)
        cdb[0] = op
        cdb[2] = ((lba ushr 24) and 0xff).toByte()
        cdb[3] = ((lba ushr 16) and 0xff).toByte()
        cdb[4] = ((lba ushr 8) and 0xff).toByte()
        cdb[5] = (lba and 0xff).toByte()
        cdb[7] = ((blocks ushr 8) and 0xff).toByte()
        cdb[8] = (blocks and 0xff).toByte()
        return cdb
    }

    private fun requestSenseQuietly() {
        try {
            val cdb = ByteArray(6)
            cdb[0] = OP_REQUEST_SENSE
            cdb[4] = 18
            command(cdb, 18, null, minIn = 0)
        } catch (_: Exception) {
        }
    }

    private class ScsiCheckCondition : IOException("USB SCSI check condition")

    /**
     * One Bulk-Only command: CBW, optional data stage, CSW. A transport
     * failure (short transfer, stall, bad CSW, phase error) runs reset
     * recovery once and then throws, so the next command starts clean.
     */
    private fun command(cdb: ByteArray, dataInLen: Int, dataOut: ByteArray?, minIn: Int = dataInLen): ByteArray {
        if (gone) throw UsbGoneException()
        val t = nextTag()
        val dataLen = dataOut?.size ?: dataInLen
        try {
            val cbw = ByteArray(31)
            val buf = ByteBuffer.wrap(cbw).order(ByteOrder.LITTLE_ENDIAN)
            buf.putInt(CBW_SIGNATURE)
            buf.putInt(t)
            buf.putInt(dataLen)
            buf.put(if (dataOut == null && dataInLen > 0) 0x80.toByte() else 0x00)
            buf.put(0)
            buf.put(cdb.size.toByte())
            System.arraycopy(cdb, 0, cbw, 15, cdb.size)
            if (pipe.bulkOut(cbw, 0, 31, TIMEOUT_MS) != 31) throw IOException("USB CBW")
            val data = ByteArray(dataInLen)
            var received = 0
            if (dataOut != null && dataOut.isNotEmpty()) {
                transferAll(dataOut, out = true)
            } else if (dataInLen > 0) {
                received = transferAll(data, out = false)
            }
            val csw = ByteArray(13)
            if (pipe.bulkIn(csw, 0, 13, TIMEOUT_MS) != 13) throw IOException("USB CSW")
            val cb = ByteBuffer.wrap(csw).order(ByteOrder.LITTLE_ENDIAN)
            if (cb.int != CSW_SIGNATURE) throw IOException("USB CSW signature")
            if (cb.int != t) throw IOException("USB CSW tag")
            val residue = cb.int
            when (csw[12].toInt() and 0xff) {
                0 -> {
                    if (dataOut != null && residue != 0) throw IOException("USB short write ($residue left)")
                    if (received < minIn) throw IOException("USB short read ($received < $minIn)")
                }
                1 -> throw ScsiCheckCondition()
                else -> throw IOException("USB phase error")
            }
            return data
        } catch (e: ScsiCheckCondition) {
            throw e
        } catch (e: IOException) {
            if (gone) throw UsbGoneException()
            if (!closed) {
                try {
                    pipe.resetRecovery()
                } catch (_: Exception) {
                }
            }
            throw e
        }
    }

    /** Returns bytes moved. A short packet on the IN pipe ends the data stage early. */
    private fun transferAll(buf: ByteArray, out: Boolean): Int {
        var done = 0
        while (done < buf.size) {
            if (gone) throw UsbGoneException()
            val len = minOf(buf.size - done, PIPE_CHUNK)
            val n = if (out) pipe.bulkOut(buf, done, len, TIMEOUT_MS) else pipe.bulkIn(buf, done, len, TIMEOUT_MS)
            if (n < 0 || (out && n == 0)) throw IOException(if (out) "USB data out" else "USB data in")
            done += n
            if (!out && n < len) break
        }
        return done
    }

    private fun nextTag(): Int {
        tag += 1
        if (tag == 0) tag = 1
        return tag
    }

    companion object {
        val SUPPORTED_BLOCK_SIZES = setOf(512, 1024, 2048, 4096)

        /** Largest single SCSI data stage. Fits every Android USB host stack. */
        const val MAX_TRANSFER = 64 * 1024

        /** One bulkTransfer call. 16 KiB is the safe size on all Android USB host stacks. */
        private const val PIPE_CHUNK = 16 * 1024

        /** 2^47 blocks: 64 PiB at 512 B, far past real drives, and no Long overflow at 4 KiB. */
        private const val MAX_BLOCKS = 1L shl 47

        private const val TIMEOUT_MS = 8000
        private const val CBW_SIGNATURE = 0x43425355
        private const val CSW_SIGNATURE = 0x53425355

        private const val OP_REQUEST_SENSE: Byte = 0x03
        private const val OP_READ_CAPACITY_10: Byte = 0x25
        private const val OP_READ_10: Byte = 0x28
        private const val OP_WRITE_10: Byte = 0x2a
        private const val OP_SYNCHRONIZE_CACHE_10: Byte = 0x35
        private const val OP_READ_16: Byte = 0x88.toByte()
        private const val OP_WRITE_16: Byte = 0x8a.toByte()
        private const val OP_SERVICE_ACTION_IN_16: Byte = 0x9e.toByte()
        private const val SA_READ_CAPACITY_16: Byte = 0x10
    }
}
