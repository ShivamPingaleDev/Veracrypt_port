package dev.shivampingale.vcport

/**
 * Issues #74 and #35: a name shown in a folder listing is one entry, never a
 * path. A crafted FAT long name or exFAT name can hold "/", "\" or be "..";
 * joined after the current folder it would walk to a different entry inside
 * the volume, or out of the app's cache on the device. Every action builds
 * its in-volume path with [join], which refuses such a name instead.
 * Pure JVM so it is unit tested (EntryNameTest). Swift twin: EntryName.swift.
 */
object EntryName {
    /** Return code used when a name is refused before any native call (VC_ERR_ARGUMENT). */
    const val RC_REFUSED = -4

    const val REFUSED =
        "VC Port will not act on this entry: its stored name holds a slash, a backslash, " +
            "or is . or .., so it could point at a different file. Repair the volume with a desktop disk checker."

    /**
     * True when [name] is exactly one component VC Port may act on: not
     * empty, not "." or "..", and free of "/", "\" and control characters
     * (FAT and exFAT forbid all of them, so only a crafted entry has one).
     */
    fun isSafe(name: String): Boolean {
        if (name.isEmpty() || name == "." || name == "..") return false
        return name.none { it == '/' || it == '\\' || it < ' ' || it == '\u007f' }
    }

    /**
     * Split one native listing line, "name\tdir\tsize\tdate\ttime". The
     * four numeric fields are taken from the end, so a tab inside a crafted
     * name stays in the name (and makes it unsafe) instead of shifting the
     * fields and naming a different entry. Null when the line is malformed.
     */
    fun splitListing(line: String): List<String>? {
        val parts = line.split('\t')
        if (parts.size < 3) return null
        val tail = if (parts.size >= 5) 4 else parts.size - 1
        val name = parts.dropLast(tail).joinToString("\t")
        if (name.isEmpty()) return null
        return listOf(name) + parts.takeLast(tail)
    }

    /** The in-volume path of [name] inside [dir], or null when the name is not one safe component. */
    fun join(dir: String, name: String): String? {
        if (!isSafe(name)) return null
        return if (dir.isEmpty()) name else "$dir/$name"
    }

    /** Parent of an in-volume folder path ("" is the root). */
    fun parent(dir: String): String {
        val slash = dir.lastIndexOf('/')
        return if (slash <= 0) "" else dir.substring(0, slash)
    }
}
