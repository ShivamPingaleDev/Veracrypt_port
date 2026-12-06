package dev.shivampingale.vcport

import android.os.Build
import android.os.Handler
import android.os.Looper
import android.service.quicksettings.Tile
import android.service.quicksettings.TileService

/**
 * Optional Quick Settings tile. Runs panic wipe in-process without opening
 * VC Port, so it works from the lock screen and leaves nothing on screen.
 * With the app open it closes every volume first; with no activity alive it
 * still wipes leftovers and the fingerprint key. Does not claim unbreakable.
 * Does not add INTERNET.
 */
class PanicTileService : TileService() {
    private val main = Handler(Looper.getMainLooper())

    override fun onStartListening() {
        show(Tile.STATE_INACTIVE, null)
    }

    override fun onClick() {
        if (!PanicBus.fire()) {
            Hardening.panic(applicationContext)
        }
        show(Tile.STATE_ACTIVE, "Done")
        main.postDelayed({ show(Tile.STATE_INACTIVE, null) }, 1500L)
    }

    private fun show(state: Int, subtitle: String?) {
        qsTile?.apply {
            this.state = state
            label = "Panic wipe"
            if (Build.VERSION.SDK_INT >= 29) this.subtitle = subtitle
            updateTile()
        }
    }
}
