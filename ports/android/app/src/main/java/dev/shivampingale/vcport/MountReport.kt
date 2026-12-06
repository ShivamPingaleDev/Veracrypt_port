package dev.shivampingale.vcport

/** The only sentences the person sees for a save. The checks stay at the call site. */
object MountReport {
    fun saveFailure(failedLabels: List<String>): String? {
        if (failedLabels.isEmpty()) return null
        val which = if (failedLabels.size == 1) failedLabels[0] else failedLabels.size.toString()
        return "Not saved: $which. Original unchanged."
    }

    fun dismount(label: String, remaining: Int, hadSource: Boolean, saved: Boolean): String {
        if (hadSource && !saved) return "Dismounted $label. Not saved."
        if (hadSource && saved) {
            return if (remaining == 0) "Saved. Dismounted $label."
            else "Saved. Dismounted $label. $remaining still open."
        }
        return if (remaining == 0) "Dismounted $label."
        else "Dismounted $label. $remaining still open."
    }

    /**
     * A raw USB stick was pulled out or lost its grant while volumes were open.
     * Writes that had not reached the stick are gone; the volume header is
     * written only on create/password change, so the volume still opens, but
     * the file system may need a check on a desktop.
     */
    fun usbLost(labels: List<String>, why: String): String {
        val which = if (labels.size == 1) labels[0] else "${labels.size} volumes"
        return "USB disk $why. Closed $which. The last changes may not be on the stick; " +
            "plug it back in, open it again and check your files. Nothing reopens by itself."
    }

    fun lockStatus(finishStatus: String, failedLabels: List<String>): String {
        val fail = saveFailure(failedLabels) ?: return finishStatus
        return "$finishStatus $fail"
    }
}
