package dev.shivampingale.vcport

import android.util.Log
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.io.RandomAccessFile
import android.os.ParcelFileDescriptor

/**
 * The native call that clears a stalled USB endpoint is present in the APK,
 * reaches the kernel, and reports errors as errors. No USB device is needed:
 * neither target here is one, so success would be a lie. Clearing a real
 * stall needs a real stick.
 */
@RunWith(AndroidJUnit4::class)
class UsbClearHaltTest {
    @Test
    fun errorsFromTheKernelAreReported() {
        assertEquals("closed descriptor must give EBADF", -9, NativeBridge.usbClearHalt(-1, 0x81))

        val dir = InstrumentationRegistry.getInstrumentation().targetContext.cacheDir
        val file = File.createTempFile("not-usb", null, dir)
        try {
            RandomAccessFile(file, "rw").use { raf ->
                ParcelFileDescriptor.dup(raf.fd).use {
                    val rc = NativeBridge.usbClearHalt(it.fd, 0x81)
                    Log.i("VcPortData", "data usb_clear_halt_on_file $rc errno")
                    assertTrue("a plain file is not a USB device: $rc", rc < 0)
                }
            }
        } finally {
            file.delete()
        }
    }
}
