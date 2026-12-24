package dev.shivampingale.vcport

import android.util.Log
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/** The simulated faulty sticks of [UsbFaultSoakTest], run by the phone's own runtime. No USB device is touched. */
@RunWith(AndroidJUnit4::class)
class UsbFaultSoakPhoneTest {
    @Test
    fun aFaultyStickMayFailButNeverLies() {
        // Gradle copies this folder to the computer before it uninstalls the app.
        val dir = InstrumentationRegistry.getArguments().getString("additionalTestOutputDir")?.let(::File)
            ?: InstrumentationRegistry.getInstrumentation().targetContext.cacheDir
        UsbFaultSoakTest().check(dir) { name, value -> Log.i("VcPortData", "data usb_soak_$name $value count") }
    }
}
