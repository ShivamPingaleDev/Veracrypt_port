package dev.shivampingale.vcport

import java.nio.ByteBuffer
import java.nio.ByteOrder

data class OtgCandidate(
    val label: String,
    val byteOffset: Long,
    val byteLength: Long
)

/**
 * MBR / GPT start offsets. Does not auto-mount.
 *
 * Everything read from the disk is untrusted (#19): entry counts and sizes are
 * capped, all offset math is exact (no Long overflow), and a partition that
 * does not lie fully inside the disk the drive reported is dropped.
 */
object OtgPartitions {
    /** GPT allows more, but 128 is what every real tool writes. */
    const val MAX_GPT_ENTRIES = 128
    const val MAX_GPT_ENTRY_SIZE = 1024
    const val MIN_PARTITION = 64L * 1024L

    fun probe(disk: OtgBlockIo): List<OtgCandidate> {
        val out = mutableListOf<OtgCandidate>()
        val diskSize = disk.sizeBytes
        out.add(OtgCandidate("Whole disk", 0L, diskSize))
        val sector0 = ByteArray(512)
        try {
            if (diskSize < 512 || disk.read(0, sector0) < 512) return out
        } catch (_: Exception) {
            return out
        }
        if (sector0[510] != 0x55.toByte() || sector0[511] != 0xAA.toByte()) return out
        try {
            if ((0 until 4).any { sector0[446 + it * 16 + 4].toInt() and 0xff == 0xEE }) {
                parseGpt(disk, out)
            } else {
                parseMbr(sector0, disk.blockSize.toLong(), diskSize, out)
            }
        } catch (_: Exception) {
            // Malformed table: still offer the whole disk.
        }
        return out.distinctBy { it.byteOffset }
    }

    internal fun parseMbr(sector0: ByteArray, sector: Long, diskSize: Long, out: MutableList<OtgCandidate>) {
        for (i in 0 until 4) {
            val off = 446 + i * 16
            val type = sector0[off + 4].toInt() and 0xff
            // Empty, or an extended-partition container (its logical volumes are not listed).
            if (type == 0 || type == 0x05 || type == 0x0f || type == 0x85) continue
            val lba = u32le(sector0, off + 8)
            val sectors = u32le(sector0, off + 12)
            if (lba == 0L || sectors == 0L) continue
            addChecked("MBR partition ${i + 1}", lba, sectors, sector, diskSize, out)
        }
    }

    private fun parseGpt(disk: OtgBlockIo, out: MutableList<OtgCandidate>) {
        val bs = disk.blockSize
        val hdr = ByteArray(bs)
        if (disk.read(bs.toLong(), hdr) < 92) return
        if (String(hdr, 0, 8, Charsets.US_ASCII) != "EFI PART") return
        val buf = ByteBuffer.wrap(hdr).order(ByteOrder.LITTLE_ENDIAN)
        val partLba = buf.getLong(72)
        val partCount = buf.getInt(80)
        val partSize = buf.getInt(84)
        if (partLba < 2L || partCount <= 0 || partCount > MAX_GPT_ENTRIES) return
        if (partSize < 128 || partSize > MAX_GPT_ENTRY_SIZE || partSize % 8 != 0) return
        val tableStart = Math.multiplyExact(partLba, bs.toLong())
        val tableLen = partCount * partSize // <= 128 KiB by the caps above
        if (tableStart > disk.sizeBytes - tableLen) return
        val table = ByteArray(tableLen)
        if (disk.read(tableStart, table) < table.size) return
        for (i in 0 until partCount) {
            val e = i * partSize
            if ((0 until 16).all { table[e + it] == 0.toByte() }) continue
            val first = ByteBuffer.wrap(table, e + 32, 8).order(ByteOrder.LITTLE_ENDIAN).long
            val last = ByteBuffer.wrap(table, e + 40, 8).order(ByteOrder.LITTLE_ENDIAN).long
            if (first <= 0L || last < first) continue
            addChecked("GPT partition ${i + 1}", first, last - first + 1, bs.toLong(), disk.sizeBytes, out)
        }
    }

    /** Adds a partition only if start and length are sane and it ends inside the disk. */
    internal fun addChecked(
        label: String,
        firstLba: Long,
        blocks: Long,
        blockSize: Long,
        diskSize: Long,
        out: MutableList<OtgCandidate>
    ) {
        val start: Long
        val len: Long
        try {
            start = Math.multiplyExact(firstLba, blockSize)
            len = Math.multiplyExact(blocks, blockSize)
            if (Math.addExact(start, len) > diskSize) return
        } catch (_: ArithmeticException) {
            return
        }
        if (start <= 0L || len < MIN_PARTITION) return
        out.add(OtgCandidate(label, start, len))
    }

    private fun u32le(b: ByteArray, off: Int): Long {
        return (b[off].toLong() and 0xff) or
            ((b[off + 1].toLong() and 0xff) shl 8) or
            ((b[off + 2].toLong() and 0xff) shl 16) or
            ((b[off + 3].toLong() and 0xff) shl 24)
    }
}
