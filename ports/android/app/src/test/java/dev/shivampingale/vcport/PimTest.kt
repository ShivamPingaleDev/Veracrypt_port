package dev.shivampingale.vcport

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** #59: PIM text to native value. Swift twin: PimTests. */
class PimTest {
    @Test
    fun blankIsDefault() {
        assertEquals(0, Pim.value(""))
        assertEquals(0, Pim.value("   "))
        assertEquals(0, Pim.value("0"))
    }

    @Test
    fun inRangeDigitsPassThrough() {
        assertEquals(1, Pim.value("1"))
        assertEquals(485, Pim.value(" 485 "))
        assertEquals(2_147_468, Pim.value("2147468"))
    }

    @Test
    fun outOfRangeIsInvalidNotDefault() {
        // Used to be toIntOrNull() ?: 0 -> silently the default PIM.
        assertEquals(Pim.INVALID, Pim.value("2147469"))
        assertEquals(Pim.INVALID, Pim.value("4294968")) // 15000 + x*1000 wraps to 15704
        assertEquals(Pim.INVALID, Pim.value("99999999999"))
        assertEquals(Pim.INVALID, Pim.value("-5"))
        assertEquals(Pim.INVALID, Pim.value("+5"))
        assertEquals(Pim.INVALID, Pim.value("12a"))
        assertEquals(Pim.INVALID, Pim.value("١٢")) // non-ASCII digits
        assertFalse(Pim.isValid("2147469"))
        assertTrue(Pim.isValid("2147468"))
    }

    @Test
    fun largestPimCountFitsInt32() {
        val count = 15_000L + Pim.MAX.toLong() * 1_000L
        assertTrue(count <= Int.MAX_VALUE)
        assertTrue(15_000L + (Pim.MAX + 1).toLong() * 1_000L > Int.MAX_VALUE)
    }
}
