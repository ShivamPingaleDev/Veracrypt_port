package dev.shivampingale.vcport

import android.content.Intent

/**
 * Old panic intent fields. MainActivity is exported, so another app could send
 * them: they are now recognised only to be ignored (issue #12).
 */
object PanicIntents {
    const val ACTION = "dev.shivampingale.vcport.PANIC"
    const val EXTRA = "panic"

    fun isPanicRequest(intent: Intent): Boolean =
        intent.action == ACTION || intent.hasExtra(EXTRA)
}

/** Device name the emulator's simulated USB stick is bound under (tests only). */
const val FAKE_USB_DEVICE = "/dev/bus/usb/fake/001"

const val PANIC_DONE = "Panic wipe complete. Volumes closed. Cache, clipboard, and leftovers are gone."

/**
 * In-process route from the Quick Settings tile to the live activity, so panic
 * does not have to open the app (which cannot show over the lock screen).
 * Main thread only: TileService.onClick and Activity callbacks both run there.
 */
object PanicBus {
    private var target: (() -> Unit)? = null

    fun register(t: () -> Unit) {
        target = t
    }

    fun unregister(t: () -> Unit) {
        if (target === t) target = null
    }

    /** True when a live activity ran the full panic (close volumes, clear secrets, leftovers). */
    fun fire(): Boolean {
        val t = target ?: return false
        t()
        return true
    }
}
