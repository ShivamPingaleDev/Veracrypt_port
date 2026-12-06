package dev.shivampingale.vcport

import android.app.Activity
import android.content.Context
import android.os.Build
import android.view.View
import android.view.WindowManager
import java.io.File
import java.io.RandomAccessFile
import java.security.KeyStore
import java.util.concurrent.Executors

/**
 * High-threat defaults (MASVS storage/privacy, journalist/whistleblower profile).
 * Nothing here makes the app "unbreakable": a rooted implant, a compelled
 * password, or a hidden-volume tell still wins. These controls raise the cost
 * of a casual seizure and of forensic leftovers.
 *
 * No backdoor: this object never opens a socket, never listens, and never
 * phones home. Master builds have no INTERNET permission. This branch
 * stays offline too. experimental-biometrics is stale.
 */
object Hardening {
    fun protectWindow(activity: Activity) {
        activity.window.setFlags(
            WindowManager.LayoutParams.FLAG_SECURE,
            WindowManager.LayoutParams.FLAG_SECURE
        )
        activity.window.decorView.filterTouchesWhenObscured = true
        if (Build.VERSION.SDK_INT >= 31) {
            try {
                activity.window.setHideOverlayWindows(true)
            } catch (_: SecurityException) {
                // API 31+ requires HIDE_OVERLAY_WINDOWS; never crash the vault UI.
            }
        }
        // Deny Autofill/IME password history for every descendant field.
        activity.window.decorView.importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO_EXCLUDE_DESCENDANTS
    }

    /** Largest file that gets a zero overwrite. Bigger files are only unlinked. */
    private const val OVERWRITE_CAP = 64L * 1024L * 1024L
    private const val CHUNK = 1 shl 20
    /** Panic keeps at most this many unlinked files open for a background overwrite. */
    private const val MAX_PENDING_SHREDS = 512

    private val shredder = Executors.newSingleThreadExecutor { r ->
        Thread(r, "vc-shred").apply {
            isDaemon = true
            priority = Thread.MIN_PRIORITY
        }
    }

    /** Zero [length] bytes through [raf] in 1 MiB chunks. Never allocates the file size. */
    private fun zeroFill(raf: RandomAccessFile, length: Long) {
        val zeros = ByteArray(CHUNK)
        raf.seek(0L)
        var left = length
        while (left > 0L) {
            val n = if (left < CHUNK) left.toInt() else CHUNK
            raf.write(zeros, 0, n)
            left -= n
        }
        try {
            raf.fd.sync()
        } catch (_: Exception) {
        }
    }

    fun wipeFile(file: File) {
        if (!file.exists()) return
        if (file.isDirectory) {
            file.listFiles()?.forEach { wipeFile(it) }
            file.delete()
            return
        }
        val len = file.length().coerceAtLeast(0L)
        if (len in 1L..OVERWRITE_CAP) {
            try {
                RandomAccessFile(file, "rw").use { zeroFill(it, len) }
            } catch (_: Exception) {
            }
        }
        file.delete()
    }

    /**
     * Panic path. The name is gone before this returns: each file is opened,
     * unlinked, and only then overwritten through the open descriptor on a
     * low-priority thread. If the process dies mid-way the files are already
     * unlinked. [overwrite] false is for ciphertext (container copies), which
     * only needs unlinking.
     */
    fun shredFast(file: File, overwrite: Boolean, budget: IntArray = intArrayOf(MAX_PENDING_SHREDS)) {
        if (!file.exists()) return
        if (file.isDirectory) {
            file.listFiles()?.forEach { shredFast(it, overwrite, budget) }
            file.delete()
            return
        }
        val len = file.length().coerceAtLeast(0L)
        val raf = if (overwrite && len in 1L..OVERWRITE_CAP && budget[0] > 0) {
            try {
                RandomAccessFile(file, "rw")
            } catch (_: Exception) {
                null
            }
        } else {
            null
        }
        file.delete()
        if (raf == null) return
        budget[0]--
        shredder.execute {
            try {
                raf.use { zeroFill(it, len) }
            } catch (_: Exception) {
            }
        }
    }

    fun wipeDir(dir: File) {
        if (dir.exists()) wipeFile(dir)
    }

    /** Drop plaintext leftovers. Ciphertext copies in cache are wiped on panic. */
    fun wipeSessionFiles(context: Context) {
        wipeDir(File(context.cacheDir, "keyfiles"))
        wipeDir(File(context.cacheDir, "unwrapped"))
        wipeDir(File(context.cacheDir, "share"))
        wipeDir(File(context.cacheDir, "wraps"))
        wipeDir(File(context.cacheDir, InAppPreview.DIR))
        context.cacheDir.listFiles()?.forEach { file ->
            if (file.isFile && (
                    file.name.startsWith("wrap-in-") ||
                        file.name.startsWith("vcbio") ||
                        file.name.startsWith("vc-in-") ||
                        file.name.startsWith("xfer-") ||
                        file.name.startsWith("to-device-") ||
                        file.name.startsWith("from-device-") ||
                        file.name.startsWith("hash-")
                    )
            ) {
                wipeFile(file)
            }
        }
    }

    /** Delete the fingerprint-wrapped volume key and its prefs. */
    fun forgetDeviceUnlock(context: Context) {
        context.getSharedPreferences("vc_port_bio", Context.MODE_PRIVATE).edit().clear().apply()
        try {
            val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
            // Literal key aliases on purpose: Hardening must not load the biometric
            // vault class (host contract test_hardening_source_contracts).
            for (alias in listOf("vc_port_volume_key_v2", "vc_port_volume_key")) {
                if (store.containsAlias(alias)) {
                    store.deleteEntry(alias)
                }
            }
        } catch (_: Exception) {
        }
    }

    /** Cache entries that can hold plaintext. Only these get a zero overwrite on panic. */
    private val PLAINTEXT_DIRS = setOf("keyfiles", "unwrapped", "share", "wraps", InAppPreview.DIR)
    private val PLAINTEXT_PREFIXES = listOf(
        "wrap-in-", "vcbio", "xfer-", "to-device-", "from-device-", "hash-", "BASKET."
    )

    private fun mayHoldPlaintext(top: File): Boolean {
        if (top.isDirectory) return top.name in PLAINTEXT_DIRS
        return PLAINTEXT_PREFIXES.any { top.name.startsWith(it) }
    }

    /**
     * Leftovers only. Volumes must already be closed (keys gone) by the caller.
     * Returns after names are unlinked; zero overwrite continues in background.
     *
     * Container copies (inbox, containers, anything not known to be plaintext)
     * are ciphertext and are only unlinked, never overwritten: a save-back that
     * is still reading one keeps reading real ciphertext through its own open
     * descriptor, so panic can never turn the person's saved file into zeros
     * (issue #77).
     */
    fun panic(context: Context) {
        SensitiveClipboard.forget(context)
        forgetDeviceUnlock(context)
        val budget = intArrayOf(MAX_PENDING_SHREDS)
        context.cacheDir.listFiles()?.forEach { top ->
            shredFast(top, overwrite = mayHoldPlaintext(top), budget = budget)
        }
    }
}
