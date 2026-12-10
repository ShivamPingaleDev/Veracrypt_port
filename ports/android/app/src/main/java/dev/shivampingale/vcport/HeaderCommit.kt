package dev.shivampingale.vcport

/**
 * Issues #44 and #64: when a header tool may say it worked, and which
 * remembered unlock secret it may use. Pure JVM so it is unit tested.
 *
 * A header tool rewrites the app's copy of the container. The person's own
 * file only has the new header once that copy is saved over it and read
 * back. Until then the old password is the one that opens their file, so
 * the app keeps it and says the change did not happen.
 */
object HeaderCommit {
    enum class Outcome {
        /** Native rewrite worked and the copy was saved to the person's file. */
        SAVED,
        /** Native rewrite went straight to the file (USB stick, real path, no source). */
        DIRECT,
        /** Native rewrite failed. Nothing changed (vc_mobile rolls both slots back). */
        NATIVE_FAILED,
        /** Native rewrite worked on the copy, but saving it to the file failed. */
        NOT_SAVED
    }

    enum class Why { MISSING, CHANGED, FAILED }

    fun outcome(nativeRc: Int, needsWriteBack: Boolean, savedToSource: Boolean): Outcome = when {
        nativeRc != 0 -> Outcome.NATIVE_FAILED
        !needsWriteBack -> Outcome.DIRECT
        savedToSource -> Outcome.SAVED
        else -> Outcome.NOT_SAVED
    }

    /** Only a header that reached the person's file may replace the remembered password. */
    fun succeeded(o: Outcome): Boolean = o == Outcome.SAVED || o == Outcome.DIRECT

    fun notSaved(why: Why): String = when (why) {
        // Nothing was written in these two cases.
        Why.MISSING -> "Header not changed: the drive or file is not reachable (unplugged?). " +
            "Your file is unchanged and still opens with the old password and keyfiles."
        Why.CHANGED -> "Header not changed: the file was changed elsewhere since VC Port read it. " +
            "Your file is unchanged and still opens with the old password and keyfiles."
        // A write may have started; say what to try, not that nothing changed.
        Why.FAILED -> "Header not changed: VC Port could not write to your file (shared or cloud files are " +
            "often read-only). Open it with the old password and keyfiles; if that fails, try the new ones."
    }

    /**
     * #64: a remembered unlock secret belongs to the container it unlocked.
     * It may be reused only while that same container is selected.
     */
    fun secretApplies(rememberedFor: String, selected: String): Boolean =
        rememberedFor.isNotEmpty() && rememberedFor == selected
}
