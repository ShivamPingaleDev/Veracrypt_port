package dev.shivampingale.vcport

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.PersistableBundle
import android.view.Window
import android.view.WindowManager

/**
 * Clipboard for a generated password. Cleared after 30 seconds. Marked
 * sensitive so the lock screen does not show it.
 */
object SensitiveClipboard {
    private const val CLEAR_MS = 30_000L
    private val handler = Handler(Looper.getMainLooper())
    private var clearToken: Any? = null

    fun copyOnce(context: Context, secret: String) {
        try {
            val clipboard = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
            val clip = ClipData.newPlainText("VC Port", secret)
            val extras = PersistableBundle()
            extras.putBoolean("android.content.extra.IS_SENSITIVE", true)
            clip.description.extras = extras
            clipboard.setPrimaryClip(clip)
            scheduleClear(clipboard)
        } catch (_: Exception) {
            // Emulator / locked clipboard must not freeze the Create/Open click.
        }
    }

    fun forget(context: Context) {
        val clipboard = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        clearNow(clipboard)
    }

    /** True while a password this app copied may still be on the clipboard. */
    fun holdsOwn(): Boolean = clearToken != null

    /**
     * Dismount, idle, screen lock and Wipe cached passwords (#60): clear the
     * generated password now instead of waiting for the 30-second timer.
     * Only our own item: if the timer already fired, the clipboard holds
     * something else and is left alone. Home keeps it (dismountOnLeave does
     * not call this) so the password can still be pasted into Notes.
     */
    fun forgetOwn(context: Context) {
        if (clearToken == null) return
        try {
            val clipboard = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
            clearNow(clipboard)
        } catch (_: Exception) {
        }
    }

    fun setScreenshotBlocked(window: Window, blocked: Boolean) {
        if (blocked) {
            window.setFlags(WindowManager.LayoutParams.FLAG_SECURE, WindowManager.LayoutParams.FLAG_SECURE)
        }
        // Never clear FLAG_SECURE. Recents / screenshots are a seizure risk.
    }

    private fun scheduleClear(clipboard: ClipboardManager) {
        clearToken?.let { handler.removeCallbacksAndMessages(it) }
        val token = Any()
        clearToken = token
        handler.postAtTime({
            if (clearToken === token) {
                clearNow(clipboard)
            }
        }, token, android.os.SystemClock.uptimeMillis() + CLEAR_MS)
    }

    private fun clearNow(clipboard: ClipboardManager) {
        clearToken = null
        if (Build.VERSION.SDK_INT >= 28) {
            clipboard.clearPrimaryClip()
        } else {
            clipboard.setPrimaryClip(ClipData.newPlainText("", ""))
        }
    }
}
