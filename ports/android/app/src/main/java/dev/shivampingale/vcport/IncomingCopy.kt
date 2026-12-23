package dev.shivampingale.vcport

import java.io.File
import java.io.FileOutputStream
import java.io.InputStream

/**
 * Bounded copy of a stream another app hands us through the exported SEND /
 * VIEW path (#15). Pure java.io so JVM tests can feed it an endless stream.
 *
 * - A declared size over the budget is refused before the file exists.
 * - The copy stops the moment it passes the budget, whatever was declared.
 * - Any failure or refusal wipes the partial file (overwrite, then delete).
 */
object IncomingCopy {
    enum class Outcome { OK, TOO_LARGE, FAILED, CANCELLED }

    /** Leave app storage this much room; never more than the largest volume Create makes. */
    fun budget(free: Long): Long =
        minOf(SizeUnits.MAX_VOLUME, free - SizeUnits.APP_STORAGE_HEADROOM).coerceAtLeast(0L)

    fun copy(
        input: InputStream,
        declared: Long?,
        limit: Long,
        dest: File,
        cancelled: () -> Boolean = { false },
    ): Outcome {
        if (declared != null && declared > limit) return Outcome.TOO_LARGE
        var outcome = Outcome.FAILED
        try {
            FileOutputStream(dest).use { out ->
                val buf = ByteArray(1 shl 20)
                var total = 0L
                while (true) {
                    if (cancelled()) {
                        outcome = Outcome.CANCELLED
                        return@use
                    }
                    val n = input.read(buf)
                    if (n < 0) break
                    if (n > limit - total) {
                        outcome = Outcome.TOO_LARGE
                        return@use
                    }
                    out.write(buf, 0, n)
                    total += n
                }
                out.fd.sync()
                outcome = if (total > 0) Outcome.OK else Outcome.FAILED
            }
        } catch (_: Throwable) {
            outcome = Outcome.FAILED
        }
        if (outcome != Outcome.OK) PlainWipe.wipe(dest)
        return outcome
    }
}
