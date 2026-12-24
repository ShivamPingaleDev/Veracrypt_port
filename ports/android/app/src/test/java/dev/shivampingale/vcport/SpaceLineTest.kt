package dev.shivampingale.vcport

import org.junit.Assert.assertEquals
import org.junit.Test

/** Free space line. Swift twin: SpaceLineTests. */
class SpaceLineTest {
    private val mib = 1L shl 20
    private val gib = 1L shl 30

    @Test
    fun roundsDownSoItNeverPromisesRoomThatIsNotThere() {
        assertEquals("1.99 GiB free of 2.00 GiB", SizeUnits.spaceLine(2 * gib - 1, 2 * gib))
        assertEquals("1.05 GiB free of 64.00 GiB", SizeUnits.spaceLine(gib + gib / 20 + 1, 64 * gib))
        assertEquals("1023 MiB free of 1.00 GiB", SizeUnits.spaceLine(gib - 1, gib))
        assertEquals("9 MiB free of 10 MiB", SizeUnits.spaceLine(10 * mib - 1, 10 * mib))
    }

    @Test
    fun fullVolume() {
        assertEquals("0 KiB free of 2 MiB", SizeUnits.spaceLine(0, 2 * mib))
        assertEquals("0 KiB free of 2 MiB", SizeUnits.spaceLine(1023, 2 * mib))
    }
}
