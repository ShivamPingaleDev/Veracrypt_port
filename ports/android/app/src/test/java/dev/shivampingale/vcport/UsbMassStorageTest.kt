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

    private var pending: Cmd? = null
    private var csw: ByteArray? = null

    private class Cmd(val tag: Int, val cdb: ByteArray, val len: Int, var data: ByteArray? = null, var got: Int = 0)

    private fun byte(pos: Long): Byte = pages[pos / PAGE]?.get((pos % PAGE).toInt()) ?: 0

    private fun put(pos: Long, b: Byte) {
        pages.getOrPut(pos / PAGE) { ByteArray(PAGE) }[(pos % PAGE).toInt()] = b
    }

    fun peek(pos: Long, len: Int) = ByteArray(len) { byte(pos + it) }
    fun poke(pos: Long, data: ByteArray) = data.forEachIndexed { i, b -> put(pos + i, b) }

    override fun bulkOut(buf: ByteArray, off: Int, len: Int, timeoutMs: Int): Int {
        if (unplugged) return -1
        val p = pending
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
        val d = p.data ?: ByteArray(p.len).also { p.data = it }
        System.arraycopy(buf, off, d, p.got, len)
        p.got += len
        if (p.got >= p.len) finishWrite(p)
        return len
    }

    override fun bulkIn(buf: ByteArray, off: Int, len: Int, timeoutMs: Int): Int {
        if (unplugged) return -1
        csw?.let {
            if (len != 13) return 0 // zero-length packet ends the data stage early
            System.arraycopy(it, 0, buf, off, 13)
            csw = null
            pending = null
            return 13
        }
        val p = pending ?: return -1
        if (failNextDataIn) {
            failNextDataIn = false
            return -1
        }
        readEntered?.countDown()
        readGate?.await(5, TimeUnit.SECONDS)
        if (unplugged) return -1
        val d = p.data!!
        val n = minOf(len, d.size - p.got)
        System.arraycopy(d, p.got, buf, off, n)
        p.got += n
        if (p.got >= d.size) csw = status(p.tag, 0, p.len - d.size)
        return n
    }

    override fun resetRecovery(): Boolean {
        resets++
        pending = null
        csw = null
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

    private fun prepare(cmd: Cmd) {
        val c = cmd.cdb
        when (c[0].toInt() and 0xff) {
            0x25 -> {
                if (unitAttentionOnce) {
                    unitAttentionOnce = false
                    cmd.data = ByteArray(0)
                    csw = status(cmd.tag, 1)
                    return
                }
                val last = blockCount - 1
                val b = ByteBuffer.allocate(8).order(ByteOrder.BIG_ENDIAN)
                b.putInt(if (last > 0xffffffffL) -1 else last.toInt()).putInt(reportedBlockSize)
                cmd.data = b.array()
            }
            0x9e -> {
                val b = ByteBuffer.allocate(32).order(ByteOrder.BIG_ENDIAN)
                b.putLong(blockCount - 1).putInt(reportedBlockSize)
                cmd.data = b.array()
            }
            0x03 -> cmd.data = ByteArray(18)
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
            }
            0x2a, 0x8a -> {
                val is16 = c[0] == 0x8a.toByte()
                lbas.add(if (is16) lba16(c) else lba10(c))
            }
            0x35 -> csw = status(cmd.tag, if (syncCacheSupported) 0 else 1)
            else -> csw = status(cmd.tag, 1)
        }
    }

    private fun finishWrite(p: Cmd) {
        val c = p.cdb
        val is16 = c[0] == 0x8a.toByte()
        val lba = if (is16) lba16(c) else lba10(c)
        val start = lba * blockSize
        p.data!!.forEachIndexed { i, b -> put(start + i, b) }
        csw = status(p.tag, 0)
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
    fun transportErrorRunsResetRecoveryAndNextCommandWorks() {
        val stick = FakeStick()
        val dev = UsbMassStorage(stick, "r")
        stick.failNextDataIn = true
        try {
            dev.read(0, ByteArray(512))
            fail("expected IOException")
        } catch (_: IOException) {
        }
        assertEquals(1, stick.resets)
        dev.read(0, ByteArray(512))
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
