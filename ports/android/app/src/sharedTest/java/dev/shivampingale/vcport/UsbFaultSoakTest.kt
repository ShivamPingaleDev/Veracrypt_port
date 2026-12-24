package dev.shivampingale.vcport

import java.io.File
import java.io.IOException
import java.util.TreeMap
import kotlin.random.Random
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * Thousands of random reads, writes and flushes on simulated sticks that fail
 * at random, checked against a model of what the disk must hold.
 *
 * What must always be true, whatever the stick does:
 *  - a read that succeeds returns the right bytes;
 *  - after a flush that succeeds, every acknowledged byte is really stored,
 *    not only in the stick's cache;
 *  - nothing is ever written to a card that was swapped in.
 * An operation may fail. It may not lie.
 *
 * Each run is reproducible from its seed. Results go to usb-fault-soak.json
 * and .txt in the folder named by VCPORT_RESULTS, or build/test-results.
 */
class UsbFaultSoakTest {
    private enum class Fault {
        DATA_IN, DATA_OUT, STATUS_STALL, PHASE_ERROR, WRONG_TAG, BAD_SIGNATURE, STATUS_CUT_SHORT,
        POWER_BLIP, LATE_WRITE_ERROR, FLUSH_MEDIUM_ERROR, FLUSH_ABORTED, DEAD_FOR_A_WHILE
    }

    private class Run(val seed: Int, val setup: String) {
        var ops = 0
        var failedOps = 0
        var flushesOk = 0
        var resets = 0
        var bytes = 0L
        val faults = TreeMap<String, Int>()
        var swapped = false
        var closedEarly: String? = null
        var problem: String? = null
    }

    private fun inject(stick: FakeStick, r: Random, run: Run) {
        val f = Fault.entries[r.nextInt(Fault.entries.size)]
        run.faults.merge(f.name, 1, Int::plus)
        when (f) {
            Fault.DATA_IN -> stick.failDataIn = 1
            Fault.DATA_OUT -> stick.failDataOut = 1
            Fault.STATUS_STALL -> stick.stallStatusOnce = true
            Fault.PHASE_ERROR -> stick.statusFault = FakeStick.StatusFault.PHASE_ERROR
            Fault.WRONG_TAG -> stick.statusFault = FakeStick.StatusFault.WRONG_TAG
            Fault.BAD_SIGNATURE -> stick.statusFault = FakeStick.StatusFault.BAD_SIGNATURE
            Fault.STATUS_CUT_SHORT -> stick.statusFault = FakeStick.StatusFault.CUT_SHORT
            Fault.POWER_BLIP -> stick.powerBlip()
            Fault.LATE_WRITE_ERROR -> stick.lateWriteError()
            Fault.FLUSH_MEDIUM_ERROR -> {
                stick.syncSense = Triple(3, 0x0c, 0)
                stick.syncFailures = 1 + r.nextInt(3)
            }
            Fault.FLUSH_ABORTED -> {
                stick.syncSense = Triple(0xB, 0, 0)
                stick.syncFailures = 1 + r.nextInt(3)
            }
            Fault.DEAD_FOR_A_WHILE -> {
                stick.failDataIn = 8
                stick.failDataOut = 4
            }
        }
    }

    private fun soak(seed: Int): Run {
        val r = Random(seed)
        val bs = listOf(512, 1024, 2048, 4096)[seed % 4]
        val blocks = 512
        val hasSync = seed % 5 != 0
        val stick = FakeStick(blockSize = bs, blockCount = blocks.toLong(), syncCacheSupported = hasSync)
        // A stick without a flush command makes no promise about a cache.
        stick.volatileCache = hasSync
        stick.stallOnRefuse = seed % 3 == 0
        if (seed % 7 == 0) stick.bogusResidue = 13
        stick.clearHaltRefused = seed % 6 == 0
        val run = Run(seed, "block=$bs flush=$hasSync stall=${stick.stallOnRefuse} badResidue=${stick.bogusResidue != 0} " +
            "clearRefused=${stick.clearHaltRefused}")
        val dev = UsbMassStorage(stick, "soak$seed", sleep = {})
        val disk = r.nextBytes(bs * blocks)
        stick.preload(0, disk)
        // The app reads the partition table and volume header before it writes.
        dev.read(0, ByteArray(bs))
        // Blocks a failed write touched may hold old or new bytes until written again.
        val unsure = BooleanArray(blocks)

        fun differs(got: ByteArray, at: Int): Int {
            for (i in got.indices) if (got[i] != disk[at + i] && !unsure[(at + i) / bs]) return i
            return -1
        }

        for (op in 0 until OPS) {
            if (dev.gone) break
            if (r.nextInt(100) < 25) inject(stick, r, run)
            if (r.nextInt(100) < 5) stick.storeCache()
            val at = r.nextInt(disk.size - 1)
            val len = 1 + r.nextInt(minOf(disk.size - at, if (r.nextInt(8) == 0) 200_000 else 9_000))
            run.ops++
            when (r.nextInt(10)) {
                in 0..4 -> {
                    val data = r.nextBytes(len)
                    val first = at / bs
                    val last = (at + len - 1) / bs
                    try {
                        dev.write(at.toLong(), data)
                        System.arraycopy(data, 0, disk, at, len)
                        run.bytes += len
                        for (b in first..last) if (b * bs >= at && (b + 1) * bs <= at + len) unsure[b] = false
                    } catch (_: IOException) {
                        run.failedOps++
                        for (b in first..last) unsure[b] = true
                    }
                }
                in 5..7 -> {
                    val got = ByteArray(len)
                    try {
                        dev.read(at.toLong(), got)
                        val bad = differs(got, at)
                        if (bad >= 0) run.problem = "op $op: read returned a wrong byte at ${at + bad}"
                        run.bytes += len
                    } catch (_: IOException) {
                        run.failedOps++
                    }
                }
                else -> if (dev.flush()) {
                    run.flushesOk++
                    val bad = differs(stick.stored(0, disk.size), 0)
                    if (bad >= 0) run.problem = "op $op: flush succeeded but the byte at $bad is not stored"
                } else {
                    run.failedOps++
                }
            }
            if (run.problem != null) break
        }

        if (dev.gone) run.closedEarly = dev.goneReason
        if (run.problem == null && seed % 2 == 0) {
            run.swapped = true
            stick.failDataIn = 0
            stick.failDataOut = 0
            stick.statusFault = FakeStick.StatusFault.NONE
            stick.swapCard()
            stick.preload(0, r.nextBytes(disk.size))
            // The report of the change can also be lost in a glitch.
            when (seed % 8) {
                0 -> stick.failDataIn = 1
                4 -> stick.statusFault = FakeStick.StatusFault.CUT_SHORT
            }
            val before = stick.writes
            var accepted = 0
            for (i in 0 until 10) {
                try {
                    if (r.nextBoolean()) dev.write(r.nextInt(disk.size - 512).toLong(), ByteArray(512) { 0x55 })
                    else dev.read(r.nextInt(disk.size - 512).toLong(), ByteArray(512))
                    accepted++
                } catch (_: IOException) {
                }
                if (dev.flush()) accepted++
            }
            if (stick.writes != before) run.problem = "wrote ${stick.writes - before} times to the swapped-in card"
            else if (accepted != 0) run.problem = "$accepted operations succeeded on the swapped-in card"
        }
        run.resets = stick.resets
        return run
    }

    private fun report(runs: List<Run>, dir: File, measured: (String, Long) -> Unit) {
        dir.mkdirs()
        val faults = TreeMap<String, Int>()
        runs.forEach { run -> run.faults.forEach { (k, n) -> faults.merge(k, n, Int::plus) } }
        val bad = runs.filter { it.problem != null }
        val totals = linkedMapOf(
            "runs" to runs.size.toLong(),
            "failed_runs" to bad.size.toLong(),
            "operations" to runs.sumOf { it.ops.toLong() },
            "operations_the_stick_made_fail" to runs.sumOf { it.failedOps.toLong() },
            "faults_injected" to faults.values.sum().toLong(),
            "usb_resets" to runs.sumOf { it.resets.toLong() },
            "successful_flushes_checked" to runs.sumOf { it.flushesOk.toLong() },
            "card_swaps" to runs.count { it.swapped }.toLong(),
            "sticks_given_up_without_a_swap" to runs.count { it.closedEarly != null }.toLong(),
            "bytes_moved" to runs.sumOf { it.bytes }
        )
        totals.forEach { (k, n) -> measured(k, n) }
        fun obj(m: Map<String, Number>) = m.entries.joinToString(", ", "{", "}") { "\"${it.key}\": ${it.value}" }
        val rows = runs.joinToString(",\n") {
            "    {\"seed\": ${it.seed}, \"setup\": \"${it.setup}\", \"ops\": ${it.ops}, \"failed_ops\": ${it.failedOps}, " +
                "\"flushes_ok\": ${it.flushesOk}, \"resets\": ${it.resets}, \"card_swapped\": ${it.swapped}, " +
                "\"faults\": ${obj(it.faults)}, \"problem\": ${it.problem?.let { p -> "\"$p\"" }}}"
        }
        File(dir, "usb-fault-soak.json").writeText(
            "{\n  \"test\": \"usb-fault-soak\",\n  \"stick\": \"simulated\",\n  \"pass\": ${bad.isEmpty()},\n" +
                "  \"totals\": ${obj(totals)},\n  \"faults\": ${obj(faults)},\n  \"runs\": [\n$rows\n  ]\n}\n"
        )
        File(dir, "usb-fault-soak.txt").writeText(
            buildString {
                appendLine("USB fault soak on simulated sticks: ${if (bad.isEmpty()) "PASS" else "FAIL"}")
                totals.forEach { (k, n) -> appendLine("  %-34s %,d".format(k.replace('_', ' '), n)) }
                appendLine("Faults injected:")
                faults.forEach { (k, n) -> appendLine("  %-34s %,d".format(k.lowercase().replace('_', ' '), n)) }
                runs.mapNotNull { it.closedEarly }.groupingBy { it }.eachCount()
                    .forEach { (why, n) -> appendLine("Given up without a swap, $n times: $why") }
                bad.forEach { appendLine("FAILED seed ${it.seed} (${it.setup}): ${it.problem}") }
            }
        )
    }

    @Test
    fun aFaultyStickMayFailButNeverLies() {
        check(File(System.getenv("VCPORT_RESULTS") ?: "build/test-results")) { _, _ -> }
    }

    /** Also called on a phone, by UsbFaultSoakPhoneTest. */
    fun check(resultsDir: File, measured: (String, Long) -> Unit) {
        val runs = (1..SEEDS).map { soak(it) }
        report(runs, resultsDir, measured)
        val bad = runs.filter { it.problem != null }
        assertTrue(bad.take(5).joinToString("\n") { "seed ${it.seed} (${it.setup}): ${it.problem}" }, bad.isEmpty())
        // Failing closed is right when the card cannot be recognised, but it must stay rare.
        val givenUp = runs.count { it.closedEarly != null }
        assertTrue("$givenUp good sticks given up", givenUp <= SEEDS / 100)
    }

    companion object {
        private const val SEEDS = 400
        private const val OPS = 120
    }
}
