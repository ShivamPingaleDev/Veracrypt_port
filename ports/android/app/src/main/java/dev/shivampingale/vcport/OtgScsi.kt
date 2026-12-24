package dev.shivampingale.vcport

import android.hardware.usb.UsbConstants
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbDeviceConnection
import android.hardware.usb.UsbEndpoint
import android.hardware.usb.UsbInterface
import android.hardware.usb.UsbManager
import java.io.IOException

/** Android USB host pipe for [UsbMassStorage]. All Android USB calls live here. */
private class AndroidBulkPipe(
    private val connection: UsbDeviceConnection,
    private val iface: UsbInterface,
    private val bulkIn: UsbEndpoint,
    private val bulkOut: UsbEndpoint
) : UsbBulkPipe {
    override fun bulkOut(buf: ByteArray, off: Int, len: Int, timeoutMs: Int): Int =
        connection.bulkTransfer(bulkOut, buf, off, len, timeoutMs)

    override fun bulkIn(buf: ByteArray, off: Int, len: Int, timeoutMs: Int): Int =
        connection.bulkTransfer(bulkIn, buf, off, len, timeoutMs)

    /** USB MSC Bulk-Only reset recovery: class reset, then clear HALT on both bulk endpoints. */
    override fun resetRecovery(): Boolean {
        val reset = connection.controlTransfer(0x21, 0xFF, 0, iface.id, null, 0, 2000)
        val a = clearHalt(input = true)
        val b = clearHalt(input = false)
        return reset >= 0 && a && b
    }

    /**
     * Through the kernel, not a plain CLEAR_FEATURE control transfer: that one
     * resets the packet toggle in the drive only, and the phone could then
     * drop the next packet as a repeat.
     */
    override fun clearHalt(input: Boolean): Boolean {
        val fd = connection.fileDescriptor
        if (fd < 0) return false
        return NativeBridge.usbClearHalt(fd, (if (input) bulkIn else bulkOut).address) == 0
    }

    override fun close() {
        try {
            connection.releaseInterface(iface)
        } catch (_: Exception) {
        }
        try {
            connection.close()
        } catch (_: Exception) {
        }
    }
}

/**
 * Opens a whole-disk USB mass-storage device. The protocol work (Bulk-Only
 * Transport, SCSI READ/WRITE 10 and 16, capacity checks, cache flush, unplug
 * handling) is in [UsbMassStorage] so it runs on a plain JVM against a fake
 * device in unit tests.
 */
object OtgScsi {
    fun open(manager: UsbManager, device: UsbDevice, onMediaLost: () -> Unit = {}): UsbMassStorage {
        val iface = massStorageInterface(device)
            ?: throw IOException("Not a USB mass-storage device")
        if (!manager.hasPermission(device)) throw IOException("USB permission not granted")
        val connection = manager.openDevice(device)
            ?: throw IOException("Could not open USB device")
        if (!connection.claimInterface(iface, true)) {
            connection.close()
            throw IOException("Could not claim USB interface")
        }
        var bulkIn: UsbEndpoint? = null
        var bulkOut: UsbEndpoint? = null
        for (i in 0 until iface.endpointCount) {
            val ep = iface.getEndpoint(i)
            if (ep.type != UsbConstants.USB_ENDPOINT_XFER_BULK) continue
            if (ep.direction == UsbConstants.USB_DIR_IN) bulkIn = ep
            else bulkOut = ep
        }
        if (bulkIn == null || bulkOut == null) {
            connection.releaseInterface(iface)
            connection.close()
            throw IOException("USB mass-storage endpoints missing")
        }
        val pipe = AndroidBulkPipe(connection, iface, bulkIn, bulkOut)
        return try {
            UsbMassStorage(pipe, device.deviceName, onMediaLost = onMediaLost)
        } catch (e: Exception) {
            pipe.close()
            throw e
        }
    }

    fun massStorageInterface(device: UsbDevice): UsbInterface? {
        for (i in 0 until device.interfaceCount) {
            val iface = device.getInterface(i)
            if (iface.interfaceClass == UsbConstants.USB_CLASS_MASS_STORAGE &&
                iface.interfaceSubclass == 6 &&
                iface.interfaceProtocol == 80
            ) {
                return iface
            }
        }
        return null
    }

    fun isMassStorage(device: UsbDevice): Boolean = massStorageInterface(device) != null
}
