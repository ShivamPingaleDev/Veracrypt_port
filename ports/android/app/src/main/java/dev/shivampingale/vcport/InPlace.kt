package dev.shivampingale.vcport

import java.net.URLDecoder

/**
 * A picked container read where it is, read-only, without a copy in app
 * storage. The native side holds the descriptor and hands out a private path
 * (shared/vc_inplace.h) that only a read-only open accepts.
 */
object InPlace {
    private const val PREFIX = "/vcport-inplace/"

    const val HINT =
        "A container too big for app storage opens read-only from its own file, without a copy. " +
            "Tick Read-only before you choose one to skip the copy for any size."

    fun isPath(path: String): Boolean = path.startsWith(PREFIX)

    fun selected(label: String, tooBig: Boolean): String =
        if (tooBig)
            "Selected $label. It does not fit in app storage, so it opens read-only from its own file, without a copy."
        else
            "Selected $label. It opens read-only from its own file, without a copy."

    fun mounted(tooBig: Boolean): String =
        if (tooBig)
            "Read-only: this container does not fit in app storage, so it is read from its own file without a copy."
        else
            "Read-only, read from its own file without a copy."

    fun ejected(labels: List<String>): String {
        val which = if (labels.size == 1) labels[0] else "${labels.size} volumes"
        return "The drive was removed. Closed $which. Nothing on it was changed. Plug it back in and choose the container again."
    }

    /**
     * Is the document [uri] on the storage volume mounted at [root], such as
     * /storage/1A2B-3C4D? When the provider does not say where its files are,
     * the answer is yes: Android kills an app that keeps a file open on a
     * drive being ejected, so closing one too many is the safe mistake.
     */
    fun onDrive(uri: String, root: String?): Boolean {
        val authority = uri.substringAfter("content://", "").substringBefore('/')
        if (authority == "com.android.providers.downloads.documents") return false
        if (authority != "com.android.externalstorage.documents") return true
        val volume = try {
            URLDecoder.decode(uri.substringAfterLast("/document/", ""), "UTF-8").substringBefore(':', "")
        } catch (_: IllegalArgumentException) {
            ""
        }
        if (volume == "primary" || volume == "home") return false
        val ejected = root?.trimEnd('/')?.substringAfterLast('/').orEmpty()
        if (volume.isEmpty() || ejected.isEmpty()) return true
        return volume.equals(ejected, ignoreCase = true)
    }
}
