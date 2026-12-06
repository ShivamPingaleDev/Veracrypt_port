package dev.shivampingale.vcport

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbManager
import android.os.Build
import androidx.core.content.ContextCompat

/**
 * USB host permission + mass-storage list. Never auto-mounts on plug-in.
 * Feature idea from OTG Master by moylali (https://github.com/moylali/OTGMaster).
 */
object OtgUsb {
    const val ACTION_PERMISSION = "dev.shivampingale.vcport.USB_PERMISSION"

    fun manager(context: Context): UsbManager =
        context.getSystemService(Context.USB_SERVICE) as UsbManager

    fun massStorageDevices(context: Context): List<UsbDevice> {
        return manager(context).deviceList.values.filter { OtgScsi.isMassStorage(it) }
    }

    fun sameDevice(a: UsbDevice, b: UsbDevice): Boolean = a.deviceName == b.deviceName

    /** Name the system already published. Null until USB permission on some API levels. */
    fun label(device: UsbDevice): String {
        val product = runCatching { device.productName }.getOrNull()?.trim()?.takeIf { it.isNotEmpty() }
        val maker = runCatching { device.manufacturerName }.getOrNull()?.trim()?.takeIf { it.isNotEmpty() }
        return when {
            product != null && maker != null && !product.startsWith(maker) -> "$maker $product"
            product != null -> product
            maker != null -> maker
            else -> "USB ${device.deviceId}"
        }
    }

    fun requestPermission(context: Context, device: UsbDevice) {
        val flags = PendingIntent.FLAG_UPDATE_CURRENT or
            if (Build.VERSION.SDK_INT >= 31) PendingIntent.FLAG_MUTABLE else 0
        val intent = Intent(ACTION_PERMISSION).setPackage(context.packageName)
        val pi = PendingIntent.getBroadcast(context, device.deviceId, intent, flags)
        manager(context).requestPermission(device, pi)
    }

    fun hasPermission(context: Context, device: UsbDevice): Boolean =
        manager(context).hasPermission(device)

    /** Device the system says was unplugged. Only the app's own USB slots react; nothing auto-mounts. */
    fun registerDetachReceiver(context: Context, onDetached: (UsbDevice) -> Unit): BroadcastReceiver {
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(ctx: Context, intent: Intent) {
                if (intent.action != UsbManager.ACTION_USB_DEVICE_DETACHED) return
                val device = if (Build.VERSION.SDK_INT >= 33) {
                    intent.getParcelableExtra(UsbManager.EXTRA_DEVICE, UsbDevice::class.java)
                } else {
                    @Suppress("DEPRECATION")
                    intent.getParcelableExtra(UsbManager.EXTRA_DEVICE)
                } ?: return
                onDetached(device)
            }
        }
        // System broadcast: delivered to a not-exported receiver.
        ContextCompat.registerReceiver(
            context,
            receiver,
            IntentFilter(UsbManager.ACTION_USB_DEVICE_DETACHED),
            ContextCompat.RECEIVER_NOT_EXPORTED
        )
        return receiver
    }

    /** Still plugged in and still allowed. False after unplug or a revoked grant. */
    fun stillUsable(context: Context, deviceName: String): Boolean {
        val dev = manager(context).deviceList.values.firstOrNull { it.deviceName == deviceName } ?: return false
        return manager(context).hasPermission(dev)
    }

    fun registerPermissionReceiver(
        context: Context,
        onResult: (UsbDevice, Boolean) -> Unit
    ): BroadcastReceiver {
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(ctx: Context, intent: Intent) {
                if (intent.action != ACTION_PERMISSION) return
                val device = if (Build.VERSION.SDK_INT >= 33) {
                    intent.getParcelableExtra(UsbManager.EXTRA_DEVICE, UsbDevice::class.java)
                } else {
                    @Suppress("DEPRECATION")
                    intent.getParcelableExtra(UsbManager.EXTRA_DEVICE)
                } ?: return
                val granted = intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)
                onResult(device, granted)
            }
        }
        val filter = IntentFilter(ACTION_PERMISSION)
        ContextCompat.registerReceiver(context, receiver, filter, ContextCompat.RECEIVER_NOT_EXPORTED)
        return receiver
    }
}
