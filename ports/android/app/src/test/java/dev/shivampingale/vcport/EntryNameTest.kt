package dev.shivampingale.vcport

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** #74 #35 #82: a listed name is one entry, never a path. Swift twin: EntryNameTests. */
class EntryNameTest {
    @Test
    fun ordinaryNamesJoin() {
        assertEquals("a.txt", EntryName.join("", "a.txt"))
        assertEquals("docs/a.txt", EntryName.join("docs", "a.txt"))
        assertEquals("docs/sub/ü 📁", EntryName.join("docs/sub", "ü 📁"))
    }

    @Test
    fun namesWithTwoDotsAreOrdinary() {
        // #82: only a component that is exactly "." or ".." is special.
        for (n in listOf("a..b", "..lead", "trail..", "...", ".hidden", "x.y")) {
            assertTrue(n, EntryName.isSafe(n))
            assertEquals("d/$n", EntryName.join("d", n))
        }
    }

    @Test
    fun separatorsDotsAndControlsAreRefused() {
        for (n in listOf("", ".", "..", "ab/cd.txt", "/", "ee\\ff.txt", "..\\..\\x", "../../files/x",
            "a\u0000b", "tab\there", "line\nbreak", "del\u007f")) {
            assertFalse(n, EntryName.isSafe(n))
            assertNull(n, EntryName.join("docs", n))
            assertNull(n, EntryName.join("", n))
        }
    }

    @Test
    fun parentWalksUpOneLevel() {
        assertEquals("", EntryName.parent(""))
        assertEquals("", EntryName.parent("a"))
        assertEquals("a", EntryName.parent("a/b"))
        assertEquals("a..b", EntryName.parent("a..b/c"))
    }

    @Test
    fun listingTabsStayInsideTheName() {
        assertEquals(listOf("a.txt", "0", "12", "1", "2"), EntryName.splitListing("a.txt\t0\t12\t1\t2"))
        // A crafted name "evil\t1\t0" must not become a folder called "evil".
        val crafted = EntryName.splitListing("evil\t1\t0\t0\t5\t0\t0")!!
        assertEquals("evil\t1\t0", crafted[0])
        assertEquals("0", crafted[1])
        assertFalse(EntryName.isSafe(crafted[0]))
        assertEquals(listOf("!error!", "0", "-4"), EntryName.splitListing("!error!\t0\t-4"))
        assertNull(EntryName.splitListing("broken"))
        assertNull(EntryName.splitListing("\t0\t1\t2\t3"))
    }

    @Test
    fun shareNamesNeverNameAFolder() {
        assertEquals("file", ShareHelper.safeName(".."))
        assertEquals("file", ShareHelper.safeName("."))
        assertEquals("file", ShareHelper.safeName(""))
        assertEquals(".._.._x", ShareHelper.safeName("../../x"))
    }
}
