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

    /** Clear HALT on one endpoint, so a status that follows a stalled data stage can be read. */
    fun clearHalt(input: Boolean): Boolean

    fun close()
}

/** Thrown once the drive is known to be unplugged, its card changed, or its permission is gone. */
class UsbGoneException(message: String = "USB drive removed") : IOException(message)

/** The drive took the command and refused it, with the reason it gave (SCSI sense data). */
class UsbRefusedException(
    val key: Int,
    val asc: Int,
    val ascq: Int,
    /** The reason belongs to an earlier write the drive had already acknowledged. */
    val deferred: Boolean = false
) : IOException(reason(key, asc, ascq)) {
    val writeProtected get() = key == KEY_DATA_PROTECT
    val unsupported get() = key == KEY_ILLEGAL_REQUEST

    companion object {
        const val KEY_NONE = 0
        const val KEY_RECOVERED = 1
        const val KEY_NOT_READY = 2
        const val KEY_ILLEGAL_REQUEST = 5
        const val KEY_UNIT_ATTENTION = 6
        const val KEY_DATA_PROTECT = 7
        const val KEY_ABORTED = 0xB

        private fun reason(key: Int, asc: Int, ascq: Int): String {
            val what = when (key) {
                KEY_NOT_READY -> if (asc == 0x3A) "no card or disk inserted" else "drive is not ready"
                3 -> "drive reports damaged storage"
                4 -> "drive reports a hardware fault"
                KEY_ILLEGAL_REQUEST -> "drive does not support this command"
                KEY_UNIT_ATTENTION -> "drive state changed"
                KEY_DATA_PROTECT -> "drive is write-protected"
                else -> "drive refused the command"
            }
            return "USB $what (%x/%02x/%02x)".format(key, asc, ascq)
        }
    }
}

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
 *    slot is released. Only "command not supported" counts as nothing to
 *    flush; every other refusal is a failure.
 *  - After a transport error the Bulk-Only reset recovery runs and the
 *    command is tried again, a bounded number of times.
 *  - A reset can make a stick drop writes it acknowledged but still held in
 *    its cache. Every write since the last successful flush is kept (it is
 *    ciphertext) and written again after a reset, before anything else runs.
 *  - A changed card (UNIT ATTENTION) ends the drive like an unplug: nothing
 *    is ever read from or written to the new card.
 *  - Bytes the drive marks as padding (CSW residue) are not accepted as data.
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
    val verifyWrites: Boolean = true,
    /** Called once, on the IO thread, when the drive itself says its card changed or is missing. */
    private val onMediaLost: () -> Unit = {},
    /** Waits between tries. Tests pass a no-op. */
    private val sleep: (Long) -> Unit = Thread::sleep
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

    /** Why the drive was given up, when it was not simply unplugged. */
    @Volatile
    var goneReason: String? = null
        private set

    @Volatile
    private var closed = false

    /** Set at the end of init. Before that, "medium changed" only means the card was just inserted. */
    private var opened = false

    private class Written(val lba: Long, val blocks: Int, val data: ByteArray)

    /** Writes the drive acknowledged since its last successful cache flush, oldest first. */
    private val unflushed = ArrayDeque<Written>()
    private var unflushedBytes = 0

    /**
     * After a reset or a failed flush: before the next command, check that this
     * is still the same medium and write [unflushed] again.
     */
    private var replayNeeded = false
    private var syncSupported = true

    /**
     * A few blocks known to be stored, by LBA, to recognise this medium after a
     * reset. A drive reports a card change once; if a glitch swallows that
     * report, only the contents can tell. Volume data is ciphertext, so no two
     * cards share it. A write to one of these blocks drops it, so there are
     * several, and without any a replay is refused.
     */
    private val landmarks = HashMap<Long, ByteArray>()

    /** A write failed since the last flush: its data may sit in the drive's cache, readable but not stored. */
    private var strayWrite = false

    /** The drive puts nonsense in the CSW residue, seen on READ CAPACITY(10), whose length is fixed. */
    private var ignoreResidue = false
    private val capacity10: ByteArray

    init {
        val c10 = command(cdb10(OP_READ_CAPACITY_10, 0L, 0), 8, null)
        capacity10 = c10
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
        opened = true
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
     * SYNCHRONIZE CACHE(10). True only when the drive says its cache is stored,
     * or that it has no such command. A write error it reports here is false:
     * the last writes may not be on the drive.
     */
    override fun flush(): Boolean {
        if (gone || closed) return false
        return lock.withLock {
            try {
                ensureLive()
                syncCache()
                true
            } catch (_: Exception) {
                false
            }
        }
    }

    /** Throws when the cache could not be stored. The writes stay in [unflushed] and are sent again. */
    private fun syncCache() {
        var last: IOException? = null
        for (attempt in 0 until 2) {
            try {
                command(cdb10(OP_SYNCHRONIZE_CACHE_10, 0L, 0), 0, null)
                val newest = unflushed.lastOrNull()
                unflushed.clear()
                strayWrite = false
                newest?.let { remember(it) }
                unflushedBytes = 0
                return
            } catch (e: UsbRefusedException) {
                if (e.unsupported) {
                    syncSupported = false
                    return
                }
                if (e.writeProtected && unflushed.isEmpty()) return
                last = e
            }
        }
        throw last!!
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
        if (landmarks.size < MAX_LANDMARKS && !strayWrite) remember(Written(lba, blocks, data))
        System.arraycopy(data, 0, dst, dstOff, n)
    }

    /**
     * Keeps one block of a run the drive has stored. Blocks still waiting for a
     * flush are skipped, and so are blocks of one repeated byte: blank areas
     * look the same on every card.
     */
    private fun remember(run: Written) {
        if (landmarks.size >= MAX_LANDMARKS) return
        for (i in 0 until run.blocks) {
            val lba = run.lba + i
            if (lba in landmarks || unflushed.any { lba in it.lba until it.lba + it.blocks }) continue
            val block = run.data.copyOfRange(i * blockSize, (i + 1) * blockSize)
            if (block.all { it == block[0] }) continue
            landmarks[lba] = block
            return
        }
    }

    private fun writeBlocks(lba: Long, blocks: Int, src: ByteArray, srcOff: Int) {
        val n = blocks * blockSize
        if (unflushedBytes + n > MAX_UNFLUSHED) {
            if (syncSupported) syncCache()
            // No flush command: the newest writes are the ones a reset can still lose.
            while (unflushedBytes + n > MAX_UNFLUSHED) {
                val oldest = unflushed.removeFirst()
                unflushedBytes -= oldest.data.size
                remember(oldest)
            }
        }
        val data = src.copyOfRange(srcOff, srcOff + n)
        landmarks.keys.removeAll { it in lba until lba + blocks }
        try {
            command(rwCdb(read = false, lba = lba, blocks = blocks), 0, data)
        } catch (e: IOException) {
            strayWrite = true
            throw e
        }
        // Kept before the read-back: that read can itself need a reset.
        unflushed.addLast(Written(lba, blocks, data))
        unflushedBytes += n
        if (verifyWrites) {
            checkSame(lba, command(rwCdb(read = true, lba = lba, blocks = blocks), n, null), data)
        }
    }

    private fun checkSame(lba: Long, back: ByteArray, data: ByteArray) {
        if (!java.security.MessageDigest.isEqual(back, data)) {
            throw IOException("USB write did not read back the same at LBA $lba")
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

    /** CSW status 1: the drive refused the command. Its reason is one REQUEST SENSE away. */
    private class CheckCondition : IOException("USB SCSI check condition")

    /** A complete exchange that carried too few valid bytes. The pipes are still in step. */
    private class ShortTransfer(message: String) : IOException(message)

    /**
     * Runs one command to its end: replays writes a reset may have dropped,
     * sends it, reads the reason when it is refused, and tries again after
     * failures that a retry can cure. Reads and writes are safe to repeat: the
     * same bytes go to the same blocks.
     */
    private fun command(cdb: ByteArray, dataInLen: Int, dataOut: ByteArray?, minIn: Int = dataInLen): ByteArray {
        val deadline = System.nanoTime() + RETRY_WINDOW_NS
        var attempt = 0
        while (true) {
            try {
                if (replayNeeded) replayUnflushed()
                return exchange(cdb, dataInLen, dataOut, minIn)
            } catch (e: UsbGoneException) {
                throw e
            } catch (e: IOException) {
                val refused = e as? UsbRefusedException
                // The drive may report a write it could not store only once. Trying
                // the flush again without the data could "succeed" with it lost.
                if (refused != null && cdb[0] == OP_SYNCHRONIZE_CACHE_10 && !refused.unsupported) replayNeeded = opened
                if (refused != null && !worthRetrying(refused)) throw e
                if (++attempt >= ATTEMPTS || System.nanoTime() > deadline) throw e
                pause(attempt)
            }
        }
    }

    private fun worthRetrying(e: UsbRefusedException): Boolean = e.deferred || when (e.key) {
        UsbRefusedException.KEY_NONE, UsbRefusedException.KEY_RECOVERED,
        UsbRefusedException.KEY_UNIT_ATTENTION, UsbRefusedException.KEY_ABORTED -> true
        UsbRefusedException.KEY_NOT_READY -> e.asc != ASC_NO_MEDIUM
        else -> false
    }

    private fun pause(attempt: Int) {
        try {
            sleep(50L * attempt)
        } catch (e: InterruptedException) {
            Thread.currentThread().interrupt()
            throw IOException("USB IO interrupted", e)
        }
    }

    /** One [transact], with a refusal turned into its reason and a transport failure followed by a reset. */
    private fun exchange(cdb: ByteArray, dataInLen: Int, dataOut: ByteArray?, minIn: Int = dataInLen): ByteArray {
        try {
            return try {
                transact(cdb, dataInLen, dataOut, minIn)
            } catch (_: CheckCondition) {
                throw refusal()
            }
        } catch (e: UsbRefusedException) {
            throw e
        } catch (e: UsbGoneException) {
            throw e
        } catch (e: ShortTransfer) {
            throw e
        } catch (e: IOException) {
            if (gone) throw UsbGoneException()
            if (!closed) {
                // Set first: the reset counts as sent even when its answer is lost.
                replayNeeded = opened
                try {
                    pipe.resetRecovery()
                } catch (_: Exception) {
                }
            }
            throw e
        }
    }

    /** REQUEST SENSE for the command just refused. Ends the drive when its card changed or left. */
    private fun refusal(): UsbRefusedException {
        val cdb = ByteArray(6)
        cdb[0] = OP_REQUEST_SENSE
        cdb[4] = SENSE_LEN.toByte()
        var asked = 1
        val b = try {
            senseData(cdb)
        } catch (e: UsbGoneException) {
            throw e
        } catch (e: IOException) {
            if (!opened) throw e
            // The reason may have been a card change. Ask once more after a reset.
            asked = 2
            replayNeeded = true
            try {
                pipe.resetRecovery()
                senseData(cdb)
            } catch (_: Exception) {
                ByteArray(SENSE_LEN)
            }
        }
        // 70h/71h: fixed format. 72h/73h: descriptor format.
        // 71h/73h: deferred, about a write acknowledged earlier.
        val code = b[0].toInt() and 0x7f
        val e = when (code) {
            0x70, 0x71 -> UsbRefusedException(b[2].toInt() and 0xf, b[12].toInt() and 0xff, b[13].toInt() and 0xff, code == 0x71)
            0x72, 0x73 -> UsbRefusedException(b[1].toInt() and 0xf, b[2].toInt() and 0xff, b[3].toInt() and 0xff, code == 0x73)
            else -> UsbRefusedException(0, 0, 0)
        }
        if (opened) {
            // Still no reason, and it may have been a card change. The replay
            // compares the contents first; without any to compare, stop here.
            if (asked == 2 && e.key == UsbRefusedException.KEY_NONE && landmarks.isEmpty()) {
                mediaLost("USB drive refused a command and could not say why")
            }
            val changed = e.key == UsbRefusedException.KEY_UNIT_ATTENTION &&
                (e.asc == ASC_MEDIUM_CHANGED || (e.asc == ASC_PARAMETERS_CHANGED && e.ascq == ASCQ_CAPACITY_CHANGED))
            if (changed || e.asc == ASC_NO_MEDIUM) mediaLost()
            // Powered up again or reset on its own: its cache is gone too.
            if (e.deferred || (e.key == UsbRefusedException.KEY_UNIT_ATTENTION && e.asc == ASC_RESET)) {
                replayNeeded = true
            }
        }
        return e
    }

    private fun senseData(cdb: ByteArray): ByteArray = try {
        transact(cdb, SENSE_LEN, null, minIn = 0)
    } catch (_: CheckCondition) {
        ByteArray(SENSE_LEN)
    }

    private fun mediaLost(why: String = "USB card or disk was changed or taken out"): Nothing {
        goneReason = why
        gone = true
        onMediaLost()
        throw UsbGoneException(why)
    }

    /**
     * Writes [unflushed] again, oldest first, and reads each run back. First it
     * makes sure this is still the same medium: a reset can hide a card change.
     */
    private fun replayUnflushed() {
        for (attempt in 0 until ATTEMPTS) {
            try {
                exchange(ByteArray(6), 0, null) // TEST UNIT READY: reports a pending card change
                break
            } catch (e: UsbRefusedException) {
                if (e.unsupported) break
                if (attempt == ATTEMPTS - 1) throw e
                pause(attempt + 1)
            }
        }
        if (!exchange(cdb10(OP_READ_CAPACITY_10, 0L, 0), 8, null).contentEquals(capacity10)) mediaLost()
        if (unflushed.isNotEmpty() && landmarks.isEmpty()) {
            mediaLost("USB drive was reset and cannot be recognised as the same one")
        }
        for ((lba, want) in landmarks) {
            if (!exchange(rwCdb(read = true, lba = lba, blocks = 1), blockSize, null).contentEquals(want)) mediaLost()
        }
        for (w in unflushed) {
            exchange(rwCdb(read = false, lba = w.lba, blocks = w.blocks), 0, w.data)
        }
        // Runs can overlap, so compare only after the last one is written.
        val newest = HashMap<Long, Pair<Written, Int>>()
        for (w in unflushed) for (i in 0 until w.blocks) newest[w.lba + i] = w to i
        for (w in unflushed) {
            val back = exchange(rwCdb(read = true, lba = w.lba, blocks = w.blocks), w.data.size, null)
            for (i in 0 until w.blocks) {
                val (from, at) = newest.getValue(w.lba + i)
                for (k in 0 until blockSize) {
                    if (back[i * blockSize + k] != from.data[at * blockSize + k]) {
                        throw IOException("USB drive lost writes in a reset and did not take them again")
                    }
                }
            }
        }
        replayNeeded = false
    }

    /**
     * One Bulk-Only exchange: CBW, optional data stage, CSW. Any exception
     * other than [CheckCondition] and [ShortTransfer] leaves the pipes out of
     * step and needs a reset.
     */
    private fun transact(cdb: ByteArray, dataInLen: Int, dataOut: ByteArray?, minIn: Int = dataInLen): ByteArray {
        if (gone) throw UsbGoneException()
        val t = nextTag()
        val dataLen = dataOut?.size ?: dataInLen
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
        val data = dataOut ?: ByteArray(dataInLen)
        val out = dataOut != null
        val moved = if (dataLen > 0) transferAll(data, out) else 0
        val slow = out || cdb[0] == OP_SYNCHRONIZE_CACHE_10
        val csw = readStatus(if (slow) STORE_TIMEOUT_MS else TIMEOUT_MS)
        val cb = ByteBuffer.wrap(csw).order(ByteOrder.LITTLE_ENDIAN)
        if (cb.int != CSW_SIGNATURE) throw IOException("USB CSW signature")
        if (cb.int != t) throw IOException("USB CSW tag")
        val residue = cb.int
        when (csw[12].toInt() and 0xff) {
            0 -> {}
            1 -> throw CheckCondition()
            else -> throw IOException("USB phase error")
        }
        if (cdb[0] == OP_READ_CAPACITY_10 && moved == dataLen && residue != 0) ignoreResidue = true
        if (out) {
            if (moved != dataLen) throw ShortTransfer("USB short write ($moved of $dataLen)")
            // Some good sticks report a wrong residue on writes. The read-back decides.
            if (residue != 0 && !ignoreResidue && !verifyWrites) throw ShortTransfer("USB short write ($residue left)")
            return NO_DATA
        }
        var valid = moved.toLong()
        if (!ignoreResidue) valid = minOf(valid, dataLen - (residue.toLong() and 0xffffffffL))
        if (valid < minIn) throw ShortTransfer("USB short read ($valid < $minIn)")
        return data
    }

    /**
     * The 13-byte CSW. A stalled pipe is cleared and read once more, as the
     * Bulk-Only specification asks; an extra empty packet is skipped.
     */
    private fun readStatus(timeoutMs: Int): ByteArray {
        val csw = ByteArray(CSW_LEN)
        var n = pipe.bulkIn(csw, 0, CSW_LEN, timeoutMs)
        if (n < 0) {
            if (gone) throw UsbGoneException()
            pipe.clearHalt(input = true)
            n = pipe.bulkIn(csw, 0, CSW_LEN, RETRY_STATUS_TIMEOUT_MS)
        } else if (n == 0) {
            n = pipe.bulkIn(csw, 0, CSW_LEN, timeoutMs)
        }
        if (n != CSW_LEN) throw IOException("USB CSW")
        return csw
    }

    /**
     * Returns bytes moved. A short packet on the IN pipe ends the data stage
     * early. So does a stall, which is how a drive refuses a command that has
     * data: the CSW that follows says why.
     */
    private fun transferAll(buf: ByteArray, out: Boolean): Int {
        var done = 0
        while (done < buf.size) {
            if (gone) throw UsbGoneException()
            val len = minOf(buf.size - done, PIPE_CHUNK)
            val n = if (out) pipe.bulkOut(buf, done, len, TIMEOUT_MS) else pipe.bulkIn(buf, done, len, TIMEOUT_MS)
            if (n < 0 || (out && n == 0)) {
                if (gone) throw UsbGoneException()
                if (!pipe.clearHalt(input = !out)) throw IOException(if (out) "USB data out" else "USB data in")
                break
            }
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

        /** Sticks can pause this long to store a write or empty their cache. Same as Linux. */
        private const val STORE_TIMEOUT_MS = 30_000
        private const val RETRY_STATUS_TIMEOUT_MS = 2000

        /** Tries per command, and no new try once this much time has passed. */
        private const val ATTEMPTS = 3
        private const val RETRY_WINDOW_NS = 20_000_000_000L

        /** Acknowledged writes kept for a replay. When full, the drive's cache is flushed. */
        const val MAX_UNFLUSHED = 4 * 1024 * 1024

        private const val MAX_LANDMARKS = 4

        private val NO_DATA = ByteArray(0)
        private const val CSW_LEN = 13
        private const val SENSE_LEN = 18
        private const val ASC_MEDIUM_CHANGED = 0x28
        private const val ASC_RESET = 0x29
        private const val ASC_PARAMETERS_CHANGED = 0x2A
        private const val ASCQ_CAPACITY_CHANGED = 0x09
        private const val ASC_NO_MEDIUM = 0x3A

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
