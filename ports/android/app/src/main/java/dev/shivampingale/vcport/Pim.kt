package dev.shivampingale.vcport

/**
 * PIM field text to the value the native layer gets (#59).
 *
 * Desktop VeraCrypt caps the PIM at 2,147,468 so 15000 + PIM x 1000 fits a
 * signed 32-bit int. A blank field is the default (0). Anything else that is
 * not plain digits in 0..MAX becomes [INVALID]: the native call refuses it
 * with VC_ERR_ARGUMENT. It used to become 0 (`toIntOrNull() ?: 0`), so a
 * mistyped or too-long PIM silently created or opened with the default.
 */
object Pim {
    const val MAX = 2_147_468
    const val INVALID = -1

    fun value(text: String): Int {
        val t = text.trim()
        if (t.isEmpty()) return 0
        if (t.length > 7 || !t.all { it in '0'..'9' }) return INVALID
        val v = t.toInt()
        return if (v <= MAX) v else INVALID
    }

    fun isValid(text: String): Boolean = value(text) != INVALID

    const val RANGE_MESSAGE = "PIM must be a whole number from 0 to 2147468 (0 = default)."
}
