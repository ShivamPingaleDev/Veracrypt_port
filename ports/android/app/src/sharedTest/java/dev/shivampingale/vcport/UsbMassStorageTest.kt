package dev.shivampingale.vcport

import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import kotlin.random.Random
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test

/**
 * A fake USB stick that speaks Bulk-Only Transport + SCSI over [UsbBulkPipe].
 * Storage is sparse (64 KiB pages) so a multi-TiB disk costs nothing.
 */
class FakeStick(
    val blockSize: Int = 512,
    val blockCount: Long = 8192,
    /** What READ CAPACITY(10) reports as block size; lets a test lie. */
    val reportedBlockSize: Int = blockSize,
    var unitAttentionOnce: Boolean = false,
    var syncCacheSupported: Boolean = true
) : UsbBulkPipe {
    private val pages = HashMap<Long, ByteArray>()
    val opcodes = mutableListOf<Int>()
    val lbas = mutableListOf<Long>()
    var resets = 0
    var unplugged = false
    var failNextDataIn = false
    /** Blocks inside a READ data stage until released (close-during-read tests). */
    var readGate: CountDownLatch? = null
    var readEntered: CountDownLatch? = null

    /** Why the last command was refused: key, additional code, qualifier. Read by REQUEST SENSE, then cleared. */
    var sense = Triple(0, 0, 0)
    /** Refuse the next command with [sense], the way a drive reports a changed card. */
    var refuseNext: Triple<Int, Int, Int>? = null
    /** Refuse commands with a data stage by stalling the pipe first, as the specification allows. */
    var stallOnRefuse = false
    private var stalled = false
    /** Refuse this many SYNCHRONIZE CACHE commands with [syncSense]. */
    var syncFailures = 0
    var syncSense = Triple(3, 0x0c, 0)
    var writeProtected = false
    /** READ sends this many bytes of padding at the end and says so in the residue. */
    var paddedBytes = 0
    /** Good data, nonsense residue. */
    var bogusResidue = 0
    var stallStatusOnce = false
    /** Fail this many data-in transfers. */
    var failDataIn = 0
    /** Acknowledged writes stay here until a cache flush; a reset drops them. */
    var volatileCache = false
    private val cached = LinkedHashMap<Long, ByteArray>()
    var writes = 0
    var onReset: () -> Unit = {}

    /** What READ CAPACITY(10) reports as the number of blocks. */
    var reportedBlocks = blockCount
    /** Acknowledge writes and throw them away. */
    var dropWrites = false
    /** Fail this many data-out transfers. */
    var failDataOut = 0
    /** Spoil the next status after the command ran. */
    var statusFault = StatusFault.NONE
    enum class StatusFault { NONE, PHASE_ERROR, WRONG_TAG, BAD_SIGNATURE, CUT_SHORT }
    private var deferredSense = false

    /** The stick lost power for a moment: its cache is empty and it says it was reset. */
    fun powerBlip() {
        cached.clear()
        refuseNext = Triple(6, 0x29, 0)
    }

    /** The stick could not store writes it had acknowledged, and says so on the next command, once. */
    fun lateWriteError() {
        cached.clear()
        refuseNext = Triple(3, 0x0c, 0)
        deferredSense = true
    }

    /** Put bytes straight into storage, as if written on another computer. */
    fun preload(pos: Long, data: ByteArray) = data.forEachIndexed { i, b -> put(pos + i, b) }

    /** Sticks also empty their cache when they feel like it. */
    fun storeCache() = drain()

    fun swapCard() {
        pages.clear()
        cached.clear()
        refuseNext = Triple(6, 0x28, 0)
    }

    /** What is really stored, without the drive's cache. */
    fun stored(pos: Long, len: Int): ByteArray {
        val out = ByteArray(len)
        var done = 0
        while (done < len) {
            val at = ((pos + done) % PAGE).toInt()
            val n = minOf(len - done, PAGE.toInt() - at)
            pages[(pos + done) / PAGE]?.copyInto(out, done, at, at + n)
            done += n
        }
        return out
    }

    private fun drain() {
        cached.forEach { (at, d) -> d.forEachIndexed { i, b -> put(at + i, b) } }
        cached.clear()
    }

    private var pending: Cmd? = null
    private var csw: ByteArray? = null

    private class Cmd(val tag: Int, val cdb: ByteArray, val len: Int, var data: ByteArray? = null, var got: Int = 0) {
        var refused = false
    }

    private fun byte(pos: Long): Byte {
        if (cached.isNotEmpty()) {
            val at = pos - pos % blockSize
            cached[at]?.let { return it[(pos - at).toInt()] }
        }
        return pages[pos / PAGE]?.get((pos % PAGE).toInt()) ?: 0
    }

    private fun put(pos: Long, b: Byte) {
        pages.getOrPut(pos / PAGE) { ByteArray(PAGE) }[(pos % PAGE).toInt()] = b
    }

    fun peek(pos: Long, len: Int) = ByteArray(len) { byte(pos + it) }
    fun poke(pos: Long, data: ByteArray) = data.forEachIndexed { i, b -> put(pos + i, b) }

    override fun bulkOut(buf: ByteArray, off: Int, len: Int, timeoutMs: Int): Int {
        if (unplugged) return -1
        val p = pending
        if (stalled) return -1
        if (p == null) {
            if (len != 31) return -1
            val b = ByteBuffer.wrap(buf, off, 31).order(ByteOrder.LITTLE_ENDIAN)
            if (b.int != 0x43425355) return -1
            val tag = b.int
            val dataLen = b.int
            val cdb = buf.copyOfRange(off + 15, off + 15 + buf[off + 14])
            val cmd = Cmd(tag, cdb, dataLen)
            opcodes.add(cdb[0].toInt() and 0xff)
            pending = cmd
            prepare(cmd)
            return 31
        }
        if (p.refused) return len
        if (failDataOut > 0) {
            failDataOut--
            pending = null
            return -1
        }
        val d = p.data ?: ByteArray(p.len).also { p.data = it }
        System.arraycopy(buf, off, d, p.got, len)
        p.got += len
        if (p.got >= p.len) finishWrite(p)
        return len
    }

    override fun bulkIn(buf: ByteArray, off: Int, len: Int, timeoutMs: Int): Int {
        if (unplugged || stalled) return -1
        csw?.let {
            if (len != 13) return 0 // zero-length packet ends the data stage early
            if (stallStatusOnce) {
                stallStatusOnce = false
                stalled = true
                return -1
            }
            when (statusFault) {
                StatusFault.PHASE_ERROR -> it[12] = 2
                StatusFault.WRONG_TAG -> it[4] = (it[4] + 1).toByte()
                StatusFault.BAD_SIGNATURE -> it[0] = 0
                StatusFault.NONE, StatusFault.CUT_SHORT -> {}
            }
            val cut = statusFault == StatusFault.CUT_SHORT
            statusFault = StatusFault.NONE
            System.arraycopy(it, 0, buf, off, 13)
            csw = null
            pending = null
            return if (cut) 7 else 13
        }
        val p = pending ?: return -1
        if (failNextDataIn || failDataIn > 0) {
            failNextDataIn = false
            if (failDataIn > 0) failDataIn--
            pending = null // the drive lost track: only a reset helps
            return -1
        }
        readEntered?.countDown()
        readGate?.await(5, TimeUnit.SECONDS)
        if (unplugged) return -1
        val d = p.data!!
        val n = minOf(len, d.size - p.got)
        System.arraycopy(d, p.got, buf, off, n)
        p.got += n
        if (p.got >= d.size) {
            if (p.cdb[0].toInt() == 0x03) { // cleared once it is delivered
                sense = Triple(0, 0, 0)
                deferredSense = false
            }
            val isRead = p.cdb[0].toInt() and 0xff in listOf(0x28, 0x88)
            csw = status(p.tag, 0, p.len - d.size + (if (isRead) paddedBytes else 0) + bogusResidue)
        }
        return n
    }

    /** The phone refuses to clear a stall. Only a reset helps then. */
    var clearHaltRefused = false

    override fun clearHalt(input: Boolean): Boolean {
        if (clearHaltRefused) return false
        stalled = false
        return !unplugged
    }

    override fun resetRecovery(): Boolean {
        resets++
        cached.clear()
        stalled = false
        pending = null
        csw = null
        onReset()
        return !unplugged
    }

    override fun close() {}

    private fun status(tag: Int, s: Int, residue: Int = 0): ByteArray {
        val b = ByteBuffer.allocate(13).order(ByteOrder.LITTLE_ENDIAN)
        b.putInt(0x53425355).putInt(tag).putInt(residue).put(s.toByte())
        return b.array()
    }

    private fun lba10(c: ByteArray) =
        ((c[2].toLong() and 0xff) shl 24) or ((c[3].toLong() and 0xff) shl 16) or
            ((c[4].toLong() and 0xff) shl 8) or (c[5].toLong() and 0xff)

    private fun lba16(c: ByteArray): Long {
        var v = 0L
        for (i in 2 until 10) v = (v shl 8) or (c[i].toLong() and 0xff)
        return v
    }

    private fun refuse(cmd: Cmd, why: Triple<Int, Int, Int>) {
        sense = why
        cmd.data = ByteArray(0)
        cmd.refused = true
        csw = status(cmd.tag, 1, cmd.len)
        if (stallOnRefuse && cmd.len > 0) stalled = true
    }

    private fun prepare(cmd: Cmd) {
        val c = cmd.cdb
        val why = refuseNext
        if (why != null && c[0].toInt() != 0x03) {
            refuseNext = null
            return refuse(cmd, why)
        }
        when (c[0].toInt() and 0xff) {
            0x25 -> {
                if (unitAttentionOnce) {
                    unitAttentionOnce = false
                    cmd.data = ByteArray(0)
                    csw = status(cmd.tag, 1)
                    return
                }
                val last = reportedBlocks - 1
                val b = ByteBuffer.allocate(8).order(ByteOrder.BIG_ENDIAN)
                b.putInt(if (last > 0xffffffffL) -1 else last.toInt()).putInt(reportedBlockSize)
                cmd.data = b.array()
            }
            0x9e -> {
                val b = ByteBuffer.allocate(32).order(ByteOrder.BIG_ENDIAN)
                b.putLong(blockCount - 1).putInt(reportedBlockSize)
                cmd.data = b.array()
            }
            0x03 -> {
                cmd.data = ByteArray(18).also {
                    it[0] = if (deferredSense) 0x71 else 0x70
                    it[2] = sense.first.toByte()
                    it[7] = 10
                    it[12] = sense.second.toByte()
                    it[13] = sense.third.toByte()
                }
            }
            0x00 -> csw = status(cmd.tag, 0)
            0x28, 0x88 -> {
                val is16 = c[0] == 0x88.toByte()
                val lba = if (is16) lba16(c) else lba10(c)
                val blocks = if (is16) ByteBuffer.wrap(c, 10, 4).int.toLong()
                else (((c[7].toInt() and 0xff) shl 8) or (c[8].toInt() and 0xff)).toLong()
                lbas.add(lba)
                if (lba + blocks > blockCount) {
                    cmd.data = ByteArray(0); csw = status(cmd.tag, 1); return
                }
                val start = lba * blockSize
                cmd.data = ByteArray((blocks * blockSize).toInt()) { byte(start + it) }
                cmd.data!!.fill(0, cmd.len - paddedBytes, cmd.len)
            }
            0x2a, 0x8a -> {
                val is16 = c[0] == 0x8a.toByte()
                lbas.add(if (is16) lba16(c) else lba10(c))
            }
            0x35 -> when {
                !syncCacheSupported -> refuse(cmd, Triple(5, 0x20, 0))
                syncFailures > 0 -> {
                    syncFailures--
                    cached.clear() // the data it could not store is gone
                    refuse(cmd, syncSense)
                }
                else -> {
                    drain()
                    csw = status(cmd.tag, 0)
                }
            }
            else -> csw = status(cmd.tag, 1)
        }
    }

    private fun finishWrite(p: Cmd) {
        val c = p.cdb
        if (writeProtected) {
            sense = Triple(7, 0x27, 0)
            csw = status(p.tag, 1, p.len)
            return
        }
        writes++
        if (dropWrites) {
            csw = status(p.tag, 0)
            return
        }
        val is16 = c[0] == 0x8a.toByte()
        val lba = if (is16) lba16(c) else lba10(c)
        val start = lba * blockSize
        if (volatileCache) {
            for (at in 0 until p.len step blockSize) cached[start + at] = p.data!!.copyOfRange(at, at + blockSize)
        } else {
            p.data!!.forEachIndexed { i, b -> put(start + i, b) }
        }
        csw = status(p.tag, 0, bogusResidue)
    }

    companion object {
        const val PAGE = 64 * 1024
    }
}

class UsbMassStorageTest {
    @Test
    fun smallDiskUnalignedRoundTripUsesMultiBlockCommands() {
        val stick = FakeStick(blockCount = 4096)
        val dev = UsbMassStorage(stick, "/dev/bus/usb/001/002")
        assertEquals(512, dev.blockSize)
        assertEquals(4096L * 512, dev.sizeBytes)
        assertFalse(dev.uses16ByteCommands)
        val data = Random(7).nextBytes(200_000)
        stick.opcodes.clear()
        assertEquals(data.size, dev.write(1000, data))
        // 200 KB in 64 KiB commands plus head/tail RMW, not ~390 one-sector commands.
        assertTrue("commands=${stick.opcodes.size}", stick.opcodes.size < 24) // with read-back verify; was ~390 one-sector writes
        val back = ByteArray(data.size)
        dev.read(1000, back)
        assertArrayEquals(data, back)
        assertArrayEquals(data.copyOfRange(0, 24), stick.peek(1000, 24))
    }

    @Test
    fun hugeDiskUsesReadCapacity16AndSixteenByteLbas() {
        // 5 TiB at 512-byte sectors: READ CAPACITY(10) saturates at 0xFFFFFFFF.
        val blocks = 5L * 1024 * 1024 * 1024 * 1024 / 512
        val stick = FakeStick(blockCount = blocks)
        val dev = UsbMassStorage(stick, "big")
        assertEquals(blocks * 512, dev.sizeBytes)
        assertTrue(dev.uses16ByteCommands)
        val at = 4L * 1024 * 1024 * 1024 * 1024 + 4096 // past 2 TiB: READ(10) would wrap
        val data = Random(3).nextBytes(4096)
        dev.write(at, data)
        assertArrayEquals(data, stick.peek(at, 4096))
        assertTrue(stick.opcodes.contains(0x8a))
        assertTrue(stick.lbas.contains(at / 512))
        // Nothing landed at the wrapped (32-bit) address.
        val wrapped = (at / 512 and 0xffffffffL) * 512
        assertArrayEquals(ByteArray(4096), stick.peek(wrapped, 4096))
        val back = ByteArray(4096)
        dev.read(at, back)
        assertArrayEquals(data, back)
    }

    @Test
    fun fourKSectorDiskWorks() {
        val stick = FakeStick(blockSize = 4096, blockCount = 1024)
        val dev = UsbMassStorage(stick, "4k")
        assertEquals(4096, dev.blockSize)
        val data = Random(5).nextBytes(10_000)
        dev.write(100, data)
        val back = ByteArray(10_000)
        dev.read(100, back)
        assertArrayEquals(data, back)
    }

    @Test
    fun oddOrHugeBlockSizeIsRefused() {
        for (bad in listOf(520, 0, -512, 1 shl 20, 8192)) {
            try {
                UsbMassStorage(FakeStick(blockSize = 512, reportedBlockSize = bad), "bad")
                fail("block size $bad accepted")
            } catch (_: IOException) {
            }
        }
    }

    @Test
    fun ioPastEndOfDiskIsRefusedWithoutACommand() {
        val stick = FakeStick(blockCount = 100)
        val dev = UsbMassStorage(stick, "x")
        stick.opcodes.clear()
        for (off in listOf(dev.sizeBytes - 10, Long.MAX_VALUE - 5, -1L)) {
            try {
                dev.read(off, ByteArray(512))
                fail("read at $off accepted")
            } catch (_: IOException) {
            }
        }
        assertTrue(stick.opcodes.isEmpty())
    }

    @Test
    fun unitAttentionOnFirstCommandIsRetried() {
        val stick = FakeStick(unitAttentionOnce = true)
        val dev = UsbMassStorage(stick, "ua")
        assertEquals(8192L * 512, dev.sizeBytes)
        assertTrue(stick.opcodes.contains(0x03))
    }

    @Test
    fun flushSendsSynchronizeCacheAndToleratesSticksWithoutIt() {
        val stick = FakeStick()
        val dev = UsbMassStorage(stick, "f")
        assertTrue(dev.flush())
        assertTrue(stick.opcodes.contains(0x35))
        stick.syncCacheSupported = false
        assertTrue(dev.flush())
        dev.write(0, ByteArray(512) { 1 })
        assertEquals(1.toByte(), stick.peek(0, 1)[0])
    }

    @Test
    fun transportErrorRunsResetRecoveryAndIsRetried() {
        val stick = FakeStick()
        val dev = openUsed(stick, "r")
        val data = Random(1).nextBytes(4096)
        dev.write(0, data)
        stick.failNextDataIn = true
        val back = ByteArray(4096)
        dev.read(0, back)
        assertArrayEquals(data, back)
        assertEquals(1, stick.resets)
    }

    @Test
    fun driveThatKeepsFailingIsReportedAfterAFewTries() {
        val stick = FakeStick()
        val dev = UsbMassStorage(stick, "dead")
        stick.failDataIn = 100
        try {
            dev.read(0, ByteArray(512))
            fail("read from a dead drive accepted")
        } catch (_: IOException) {
        }
        assertTrue("resets=${stick.resets}", stick.resets in 1..5)
    }

    @Test
    fun failedCacheFlushIsNotSuccess() {
        val stick = FakeStick()
        stick.volatileCache = true
        val dev = openUsed(stick, "f")
        val data = Random(2).nextBytes(4096)
        dev.write(0, data)
        stick.syncFailures = 100
        assertFalse(dev.flush())
        // The error clears. Success now must mean the data is really stored.
        stick.syncFailures = 0
        assertTrue(dev.flush())
        assertArrayEquals(data, stick.stored(0, 4096))
    }

    @Test
    fun flushErrorReportedOnceDoesNotHideLostWrites() {
        val stick = FakeStick()
        stick.volatileCache = true
        val dev = openUsed(stick, "f1")
        val data = Random(2).nextBytes(4096)
        dev.write(0, data)
        stick.syncFailures = 1
        assertTrue(dev.flush())
        assertArrayEquals(data, stick.stored(0, 4096))
    }

    @Test
    fun lateWriteErrorAndPowerBlipWriteTheLostDataAgain() {
        for (blip in listOf(false, true)) for (nextIsFlush in listOf(false, true)) {
            val stick = FakeStick()
            stick.volatileCache = true
            val dev = openUsed(stick, "late")
            val data = Random(3).nextBytes(8192)
            dev.write(4096, data)
            if (blip) stick.powerBlip() else stick.lateWriteError()
            if (!nextIsFlush) dev.read(100_000, ByteArray(512))
            assertTrue(dev.flush())
            assertArrayEquals("blip=$blip flush=$nextIsFlush", data, stick.stored(4096, 8192))
        }
    }

    @Test
    fun abortedFlushIsNotRetriedWithoutTheData() {
        for (key in listOf(0, 0xB, 6)) {
            val stick = FakeStick()
            stick.volatileCache = true
            stick.syncSense = Triple(key, 0, 0)
            val dev = openUsed(stick, "abort")
            val data = Random(3).nextBytes(4096)
            dev.write(0, data)
            stick.syncFailures = 1
            assertTrue(dev.flush())
            assertArrayEquals("key=$key", data, stick.stored(0, 4096))
        }
    }

    @Test
    fun changedCardEndsTheDriveBeforeAnyOtherIo() {
        for (stall in listOf(false, true)) {
            val stick = FakeStick()
            var told = 0
            val dev = UsbMassStorage(stick, "card", onMediaLost = { told++ })
            dev.write(0, ByteArray(512) { 7 })
            stick.stallOnRefuse = stall
            stick.swapCard()
            val before = stick.writes
            for (attempt in 0 until 2) {
                try {
                    if (attempt == 0) dev.read(0, ByteArray(512)) else dev.write(4096, ByteArray(512) { 9 })
                    fail("IO on the new card accepted, stall=$stall")
                } catch (_: UsbGoneException) {
                }
            }
            assertEquals("nothing may reach the new card", before, stick.writes)
            assertFalse(dev.flush())
            assertEquals(1, told)
            assertTrue(dev.gone)
        }
    }

    @Test
    fun cardChangeWhoseReasonIsLostStillEndsTheDrive() {
        // The refusal arrives, but reading its reason fails once, or for good.
        for (failures in listOf(1, 100)) {
            val stick = FakeStick()
            val dev = UsbMassStorage(stick, "lost", sleep = {})
            dev.write(0, ByteArray(512) { 7 })
            val before = stick.writes
            stick.swapCard()
            stick.failDataIn = failures
            for (attempt in 0 until 3) {
                try {
                    dev.read(0, ByteArray(512))
                    fail("IO on the new card accepted")
                } catch (_: UsbGoneException) {
                }
            }
            assertEquals(before, stick.writes)
        }
    }

    @Test
    fun cardChangeSeenAfterAResetStopsTheReplay() {
        val stick = FakeStick()
        val dev = UsbMassStorage(stick, "card2")
        dev.write(0, ByteArray(512) { 7 })
        val before = stick.writes
        stick.failNextDataIn = true
        stick.onReset = { stick.swapCard() }
        try {
            dev.read(0, ByteArray(512))
            fail("read from the new card accepted")
        } catch (_: UsbGoneException) {
        }
        assertEquals(before, stick.writes)
    }

    @Test
    fun writesLostInAResetAreWrittenAgain() {
        val stick = FakeStick()
        stick.volatileCache = true
        val dev = openUsed(stick, "cache")
        val first = Random(4).nextBytes(8192)
        val second = Random(5).nextBytes(1000)
        dev.write(0, first)
        dev.write(300, second) // overlaps the first
        stick.failNextDataIn = true
        dev.read(1_000_000, ByteArray(512))
        assertEquals(1, stick.resets)
        val want = first.copyOf().also { System.arraycopy(second, 0, it, 300, 1000) }
        val back = ByteArray(8192)
        dev.read(0, back)
        assertArrayEquals(want, back)
        assertTrue(dev.flush())
        assertArrayEquals(want, stick.stored(0, 8192))
    }

    @Test
    fun longWritesFlushSoNothingUnkeptIsAtRisk() {
        val stick = FakeStick(blockCount = 40_000)
        stick.volatileCache = true
        val dev = UsbMassStorage(stick, "long")
        val data = Random(6).nextBytes(3 * UsbMassStorage.MAX_UNFLUSHED + 512)
        dev.write(0, data)
        assertTrue(stick.opcodes.count { it == 0x35 } >= 3)
        stick.failNextDataIn = true
        dev.read(0, ByteArray(512))
        assertTrue(dev.flush())
        assertArrayEquals(data, stick.stored(0, data.size))
    }

    @Test
    fun cardChangeReportLostInAGlitchIsSeenFromTheContents() {
        // The one refusal that names the new card never arrives. Same size, too.
        for (fault in listOf(FakeStick.StatusFault.CUT_SHORT, FakeStick.StatusFault.WRONG_TAG)) {
            for (written in listOf(false, true)) {
                val stick = FakeStick()
                stick.preload(0, Random(1).nextBytes(8192))
                val dev = UsbMassStorage(stick, "silent", sleep = {})
                if (written) {
                    dev.write(0, Random(2).nextBytes(8192))
                    assertTrue(dev.flush())
                } else {
                    dev.read(0, ByteArray(512))
                }
                dev.write(65_536, ByteArray(512) { 7 })
                val before = stick.writes
                stick.swapCard()
                stick.preload(0, Random(3).nextBytes(8192))
                stick.statusFault = fault
                try {
                    dev.read(0, ByteArray(512))
                    fail("the new card was accepted")
                } catch (_: UsbGoneException) {
                }
                assertEquals("$fault written=$written", before, stick.writes)
            }
        }
    }

    /**
     * Opens a stick that has something on it and reads that, as the app does
     * with the partition table and volume header before it writes.
     */
    private fun openUsed(stick: FakeStick, name: String): UsbMassStorage {
        val last = (stick.blockCount - 1) * stick.blockSize
        stick.preload(last, Random(77).nextBytes(stick.blockSize))
        return UsbMassStorage(stick, name, sleep = {}).also { it.read(last, ByteArray(stick.blockSize)) }
    }

    @Test
    fun ownRewriteOfARememberedBlockIsNotTakenForAnotherCard() {
        val stick = FakeStick()
        stick.preload(0, Random(1).nextBytes(2048))
        val dev = UsbMassStorage(stick, "own", sleep = {})
        for (block in 0L until 4L) dev.read(block * 512, ByteArray(512))
        val data = Random(2).nextBytes(512)
        dev.write(512, data)
        stick.failNextDataIn = true
        val back = ByteArray(512)
        dev.read(512, back)
        assertArrayEquals(data, back)
        assertFalse(dev.gone)
    }

    @Test
    fun stickThatCannotBeRecognisedGetsNoWritesAfterAReset() {
        // Blank and never flushed: nothing tells it apart from another blank card.
        val stick = FakeStick()
        val dev = UsbMassStorage(stick, "blank", sleep = {})
        dev.write(0, ByteArray(512) { it.toByte() })
        val before = stick.writes
        stick.failNextDataIn = true
        try {
            dev.read(4096, ByteArray(512))
            fail("went on without knowing the card")
        } catch (_: UsbGoneException) {
        }
        assertFalse(dev.flush())
        assertEquals(before, stick.writes)
    }

    @Test
    fun swapAfterRewritingTheSameBlockIsStillSeen() {
        // A directory block is written, flushed and written again: the block the
        // drive was recognised by is then no longer known to be stored.
        for (readFirst in listOf(false, true)) {
            val stick = FakeStick()
            stick.preload(0, Random(1).nextBytes(8192))
            val dev = UsbMassStorage(stick, "rewrite", sleep = {})
            if (readFirst) dev.read(0, ByteArray(512))
            for (round in 0 until 6) {
                dev.write(65_536, Random(10 + round).nextBytes(512))
                if (round < 5) assertTrue(dev.flush())
            }
            val before = stick.writes
            stick.swapCard()
            val other = Random(3).nextBytes(8192)
            stick.preload(0, other)
            stick.statusFault = FakeStick.StatusFault.CUT_SHORT
            for (attempt in 0 until 2) {
                try {
                    dev.read(0, ByteArray(512))
                    fail("the new card was accepted, readFirst=$readFirst")
                } catch (_: UsbGoneException) {
                }
            }
            assertFalse(dev.flush())
            assertEquals("readFirst=$readFirst", before, stick.writes)
            assertArrayEquals(other, stick.stored(0, 8192))
            assertArrayEquals(ByteArray(512), stick.stored(65_536, 512))
        }
    }

    @Test
    fun otherSizeAfterAResetMeansAnotherCard() {
        // This reader never reports the change. Only the size gives it away.
        val stick = FakeStick()
        val dev = UsbMassStorage(stick, "size", sleep = {})
        dev.write(0, ByteArray(512) { 7 })
        val before = stick.writes
        stick.failNextDataIn = true
        stick.onReset = { stick.reportedBlocks = 4096 }
        try {
            dev.read(0, ByteArray(512))
            fail("another card accepted")
        } catch (_: UsbGoneException) {
        }
        assertEquals(before, stick.writes)
    }

    @Test
    fun replayThatDoesNotStickIsAnError() {
        val stick = FakeStick()
        stick.volatileCache = true
        val dev = openUsed(stick, "norep")
        val data = ByteArray(512) { 7 }
        dev.write(0, data)
        stick.dropWrites = true
        stick.failNextDataIn = true
        try {
            dev.read(4096, ByteArray(512))
            fail("lost writes not noticed")
        } catch (_: IOException) {
        }
        assertFalse(dev.flush())
        stick.dropWrites = false
        assertTrue(dev.flush())
        assertArrayEquals(data, stick.stored(0, 512))
    }

    @Test
    fun reasonThatFailsToArriveIsAskedForAgain() {
        val stick = FakeStick()
        stick.volatileCache = true
        val dev = openUsed(stick, "again")
        val data = ByteArray(512) { 7 }
        dev.write(0, data)
        stick.powerBlip()
        stick.failDataIn = 1
        dev.read(4096, ByteArray(512))
        assertFalse("a power blip is not a card change", dev.gone)
        assertTrue(dev.flush())
        assertArrayEquals(data, stick.stored(0, 512))
    }

    @Test
    fun statusOfAnotherCommandIsNotAccepted() {
        for (fault in FakeStick.StatusFault.entries - FakeStick.StatusFault.NONE) {
            val stick = FakeStick()
            val dev = UsbMassStorage(stick, "csw", sleep = {})
            stick.statusFault = fault
            dev.read(0, ByteArray(512))
            assertEquals("$fault", 1, stick.resets)
        }
    }

    @Test
    fun paddingIsNotAcceptedAsData() {
        val stick = FakeStick()
        val dev = UsbMassStorage(stick, "pad")
        dev.write(0, ByteArray(4096) { 3 })
        stick.paddedBytes = 2048
        try {
            dev.read(0, ByteArray(4096))
            fail("padding returned as data")
        } catch (_: IOException) {
        }
        assertEquals("a complete exchange needs no reset", 0, stick.resets)
    }

    @Test
    fun goodStickWithNonsenseResidueStillWorks() {
        val stick = FakeStick()
        stick.bogusResidue = 8
        val dev = UsbMassStorage(stick, "odd")
        val data = Random(8).nextBytes(4096)
        dev.write(0, data)
        val back = ByteArray(4096)
        dev.read(0, back)
        assertArrayEquals(data, back)
    }

    @Test
    fun stalledStatusIsReadAgainWithoutAReset() {
        val stick = FakeStick()
        val dev = UsbMassStorage(stick, "st")
        stick.stallStatusOnce = true
        dev.read(0, ByteArray(512))
        assertEquals(0, stick.resets)
    }

    @Test
    fun stallThatCannotBeClearedFallsBackToAReset() {
        val stick = FakeStick()
        stick.volatileCache = true
        stick.clearHaltRefused = true
        val dev = openUsed(stick, "noclear")
        val data = Random(9).nextBytes(4096)
        dev.write(0, data)
        stick.stallStatusOnce = true
        val back = ByteArray(4096)
        dev.read(0, back)
        assertArrayEquals(data, back)
        assertEquals(1, stick.resets)
        assertTrue(dev.flush())
        assertArrayEquals(data, stick.stored(0, 4096))
    }

    @Test
    fun writeProtectedDriveSaysSoAtOnce() {
        val stick = FakeStick()
        val dev = UsbMassStorage(stick, "wp")
        stick.writeProtected = true
        stick.opcodes.clear()
        try {
            dev.write(0, ByteArray(512) { 1 })
            fail("write to a protected drive accepted")
        } catch (e: UsbRefusedException) {
            assertTrue(e.writeProtected)
            assertTrue(e.message!!.contains("write-protected"))
        }
        assertEquals(1, stick.opcodes.count { it == 0x2a })
        assertEquals(0, stick.resets)
    }

    @Test
    fun goneDriveFailsFastAndSendsNothing() {
        val stick = FakeStick()
        val dev = UsbMassStorage(stick, "g")
        dev.markGone()
        stick.opcodes.clear()
        try {
            dev.write(0, ByteArray(512))
            fail("write after unplug accepted")
        } catch (_: UsbGoneException) {
        }
        assertFalse(dev.flush())
        assertTrue(stick.opcodes.isEmpty())
        dev.close()
    }
}

class OtgPartitionsTest {
    private fun mbr(stick: FakeStick, lba: Long, sectors: Long, type: Int = 0x83) {
        val m = ByteArray(512)
        m[510] = 0x55; m[511] = 0xAA.toByte()
        m[446 + 4] = type.toByte()
        for (i in 0 until 4) {
            m[446 + 8 + i] = (lba ushr (8 * i)).toByte()
            m[446 + 12 + i] = (sectors ushr (8 * i)).toByte()
        }
        stick.poke(0, m)
    }

    private fun gpt(stick: FakeStick, count: Int, size: Int, entries: List<Pair<Long, Long>>) {
        val bs = stick.blockSize
        val m = ByteArray(512)
        m[510] = 0x55; m[511] = 0xAA.toByte(); m[446 + 4] = 0xEE.toByte()
        stick.poke(0, m)
        val h = ByteBuffer.allocate(bs).order(ByteOrder.LITTLE_ENDIAN)
        h.put("EFI PART".toByteArray())
        h.putLong(72, 2L).putInt(80, count).putInt(84, size)
        stick.poke(bs.toLong(), h.array())
        entries.forEachIndexed { i, (first, last) ->
            val e = ByteBuffer.allocate(128).order(ByteOrder.LITTLE_ENDIAN)
            e.put(0, 1).putLong(32, first).putLong(40, last)
            stick.poke(2L * bs + i.toLong() * size, e.array())
        }
    }

    @Test
    fun mbrPartitionInsideDiskIsListed() {
        val stick = FakeStick(blockCount = 8192)
        mbr(stick, 2048, 4096)
        val c = OtgPartitions.probe(UsbMassStorage(stick, "m"))
        assertEquals(listOf(0L, 2048L * 512), c.map { it.byteOffset })
        assertEquals(4096L * 512, c[1].byteLength)
    }

    @Test
    fun mbrPartitionPastEndOfDiskIsDropped() {
        val stick = FakeStick(blockCount = 8192)
        mbr(stick, 2048, 0xffffffffL)
        val c = OtgPartitions.probe(UsbMassStorage(stick, "m"))
        assertEquals(1, c.size)
    }

    @Test
    fun gptWithHostileCountsIsIgnored() {
        for ((count, size) in listOf(100_000 to 128, 4 to (1 shl 20), -1 to 128, 4 to 100)) {
            val stick = FakeStick(blockCount = 8192)
            gpt(stick, count, size, listOf(34L to 4000L))
            val c = OtgPartitions.probe(UsbMassStorage(stick, "g"))
            assertEquals("count=$count size=$size", 1, c.size)
        }
    }

    @Test
    fun gptEntryWithOverflowingLbaIsDropped() {
        val stick = FakeStick(blockCount = 8192)
        gpt(stick, 4, 128, listOf(34L to 4000L, Long.MAX_VALUE / 4 to Long.MAX_VALUE / 2, 100L to 100_000L))
        val c = OtgPartitions.probe(UsbMassStorage(stick, "g"))
        assertEquals(listOf(0L, 34L * 512), c.map { it.byteOffset })
    }

    @Test
    fun gptOnFourKSectorDiskUsesFourKLbas() {
        val stick = FakeStick(blockSize = 4096, blockCount = 4096)
        gpt(stick, 4, 128, listOf(256L to 2047L))
        val c = OtgPartitions.probe(UsbMassStorage(stick, "g"))
        assertEquals(256L * 4096, c[1].byteOffset)
        assertEquals(1792L * 4096, c[1].byteLength)
    }
}

class OtgBlockStoreTest {
    @Test
    fun releaseWaitsForReadInFlightThenClosesDevice() {
        val stick = FakeStick(blockCount = 8192)
        val dev = UsbMassStorage(stick, "dev-a")
        val path = OtgBlockStore.bind(dev, OtgCandidate("p", 1024L * 512, 4096L * 512))
        val slot = path.last() - '0'
        stick.readGate = CountDownLatch(1)
        stick.readEntered = CountDownLatch(1)
        var readResult = 0
        val reader = Thread { readResult = OtgBlockStore.nativeRead(slot, 0, ByteArray(4096)) }
        reader.start()
        assertTrue(stick.readEntered!!.await(5, TimeUnit.SECONDS))
        var released = false
        val closer = Thread { OtgBlockStore.release(path); released = true }
        closer.start()
        Thread.sleep(200)
        assertFalse("release must wait for the read in flight", released)
        assertFalse(OtgBlockStore.nativeReady(slot))
        assertEquals(-1, OtgBlockStore.nativeRead(slot, 0, ByteArray(512)))
        stick.readGate!!.countDown()
        reader.join(5000)
        closer.join(5000)
        assertEquals(4096, readResult)
        assertTrue(released)
        assertFalse(OtgBlockStore.isReady(path))
        assertTrue(stick.opcodes.contains(0x35)) // flushed before close
    }

    @Test
    fun unplugFailsIoAtOnceAndReleaseReportsNotFlushed() {
        val stick = FakeStick(blockCount = 8192)
        val dev = UsbMassStorage(stick, "dev-b")
        val path = OtgBlockStore.bind(dev, OtgCandidate("p", 1024L * 512, 4096L * 512))
        val slot = path.last() - '0'
        assertEquals(listOf(path), OtgBlockStore.markDeviceGone("dev-b"))
        stick.opcodes.clear()
        assertEquals(-1, OtgBlockStore.nativeWrite(slot, 0, ByteArray(512)))
        assertEquals(-1, OtgBlockStore.nativeFlush(slot))
        assertFalse(OtgBlockStore.nativeReady(slot))
        assertTrue(stick.opcodes.isEmpty())
        assertFalse(OtgBlockStore.release(path))
        assertTrue(OtgBlockStore.pathsForDevice("dev-b").isEmpty())
    }

    @Test
    fun writePastPartitionIsRefusedWhole() {
        val stick = FakeStick(blockCount = 8192)
        val dev = UsbMassStorage(stick, "dev-c")
        val path = OtgBlockStore.bind(dev, OtgCandidate("p", 1024L * 512, 8L * 512))
        val slot = path.last() - '0'
        assertEquals(-1, OtgBlockStore.nativeWrite(slot, 7L * 512, ByteArray(1024) { 9 }))
        assertArrayEquals(ByteArray(1024), stick.peek(1024L * 512 + 7 * 512, 1024))
        assertEquals(512, OtgBlockStore.nativeWrite(slot, 7L * 512, ByteArray(512) { 9 }))
        assertTrue(OtgBlockStore.release(path))
    }

    @Test
    fun partitionOutsideDiskOrMisalignedCannotBind() {
        val dev = UsbMassStorage(FakeStick(blockCount = 100), "dev-d")
        for (c in listOf(
            OtgCandidate("past end", 50L * 512, 51L * 512),
            OtgCandidate("overflow", Long.MAX_VALUE - 10, 100),
            OtgCandidate("unaligned", 100, 512)
        )) {
            try {
                OtgBlockStore.bind(dev, c)
                fail("${c.label} bound")
            } catch (_: IOException) {
            }
        }
    }
}

class UsbWriteVerifyTest {
    @Test
    fun stickThatDropsWritesIsCaughtByReadBack() {
        val lying = FakeStick(blockCount = 4096)
        val dev = UsbMassStorage(DroppingPipe(lying), "liar")
        try {
            dev.write(0, ByteArray(4096) { 5 })
            fail("write that never landed was reported as success")
        } catch (_: IOException) {
        }
    }

    @Test
    fun honestStickPassesReadBack() {
        val dev = UsbMassStorage(FakeStick(blockCount = 4096), "ok")
        assertEquals(4096, dev.write(0, ByteArray(4096) { 5 }))
    }
}

/** ACKs every write but stores nothing: a fake-capacity or dying stick. */
class DroppingPipe(private val inner: FakeStick) : UsbBulkPipe by inner {
    private var dropping = false
    override fun bulkOut(buf: ByteArray, off: Int, len: Int, timeoutMs: Int): Int {
        if (len == 31 && (buf[off + 15].toInt() and 0xff) in listOf(0x2a, 0x8a)) dropping = true
        else if (len == 31) dropping = false
        if (dropping && len != 31) {
            // Pretend to deliver the data stage, but hand the stick zeros.
            inner.bulkOut(ByteArray(len), 0, len, timeoutMs)
            return len
        }
        return inner.bulkOut(buf, off, len, timeoutMs)
    }
}
