package dev.shivampingale.vcport

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** #30: preview decode budget. Swift twin: PlaintextLeakTests.testImageBudget. */
class PreviewBudgetTest {
    @Test
    fun hugeDeclaredImagesAreRefused() {
        assertNull(PreviewBudget.sampleSize(100_000, 100_000))
        assertNull(PreviewBudget.sampleSize(0, 10))
        assertNull(PreviewBudget.sampleSize(-1, 10))
    }

    @Test
    fun normalPhotosDecodeWithinBudget() {
        assertEquals(1, PreviewBudget.sampleSize(4000, 3000))
        for ((w, h) in listOf(8000 to 6000, 12_000 to 9_000, 16_000 to 16_000)) {
            val s = PreviewBudget.sampleSize(w, h)
            assertNotNull(s)
            assertTrue((w.toLong() / s!!) * (h.toLong() / s) <= PreviewBudget.MAX_DECODED_PIXELS)
            assertEquals(0, s and (s - 1)) // power of two
        }
    }

    @Test
    fun pdfPagesAreScaledOrRefused() {
        assertEquals(612 to 792, PreviewBudget.pageBitmapSize(612, 792))
        val big = PreviewBudget.pageBitmapSize(14_000, 7_000)!!
        assertEquals(PreviewBudget.MAX_PAGE_EDGE, big.first)
        assertEquals(PreviewBudget.MAX_PAGE_EDGE / 2, big.second)
        assertNull(PreviewBudget.pageBitmapSize(200_000, 200_000))
        assertNull(PreviewBudget.pageBitmapSize(0, 100))
    }
}
