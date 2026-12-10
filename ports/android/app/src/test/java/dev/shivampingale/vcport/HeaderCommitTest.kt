package dev.shivampingale.vcport

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** #44 / #64: header tools report success only when the person's file has the new header. */
class HeaderCommitTest {
    @Test
    fun successNeedsTheSaveWhenTheFileIsACopy() {
        assertEquals(HeaderCommit.Outcome.SAVED, HeaderCommit.outcome(0, needsWriteBack = true, savedToSource = true))
        assertEquals(HeaderCommit.Outcome.NOT_SAVED, HeaderCommit.outcome(0, needsWriteBack = true, savedToSource = false))
        assertFalse(HeaderCommit.succeeded(HeaderCommit.Outcome.NOT_SAVED))
        assertTrue(HeaderCommit.succeeded(HeaderCommit.Outcome.SAVED))
    }

    @Test
    fun directWritesNeedNoSave() {
        assertEquals(HeaderCommit.Outcome.DIRECT, HeaderCommit.outcome(0, needsWriteBack = false, savedToSource = false))
        assertTrue(HeaderCommit.succeeded(HeaderCommit.Outcome.DIRECT))
    }

    @Test
    fun nativeFailureWinsOverEverything() {
        for (needs in listOf(true, false)) for (saved in listOf(true, false)) {
            val o = HeaderCommit.outcome(-2, needs, saved)
            assertEquals(HeaderCommit.Outcome.NATIVE_FAILED, o)
            assertFalse(HeaderCommit.succeeded(o))
        }
    }

    @Test
    fun notSavedSaysTheOldPasswordStillWorks() {
        for (why in HeaderCommit.Why.values()) {
            val msg = HeaderCommit.notSaved(why)
            assertTrue(msg, msg.startsWith("Header not changed"))
            assertTrue(msg, msg.contains("old password"))
            assertFalse(msg, msg.contains("Changed volume password"))
        }
    }

    @Test
    fun rememberedSecretOnlyForItsOwnContainer() {
        val a = "content://docs/a.hc"
        val b = "content://docs/b.hc"
        assertTrue(HeaderCommit.secretApplies(a, a))
        assertFalse(HeaderCommit.secretApplies(a, b))
        assertFalse(HeaderCommit.secretApplies("", ""))
        assertFalse(HeaderCommit.secretApplies("", a))
    }
}
