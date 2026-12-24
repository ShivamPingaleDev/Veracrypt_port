package dev.shivampingale.vcport

import android.app.KeyguardManager
import android.content.Context
import android.os.SystemClock
import androidx.compose.ui.test.junit4.AndroidComposeTestRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.test.platform.app.InstrumentationRegistry

/**
 * A real phone with a PIN stays locked after the screen comes back on, and
 * no test may bypass that. Wait for the person to unlock it, or fail saying
 * so, instead of letting the next test break behind the lock screen.
 */
fun waitForUnlockedPhone(timeoutMs: Long = 120_000) {
    val ctx = InstrumentationRegistry.getInstrumentation().targetContext
    val guard = ctx.getSystemService(Context.KEYGUARD_SERVICE) as KeyguardManager
    val deadline = SystemClock.uptimeMillis() + timeoutMs
    while (guard.isKeyguardLocked) {
        if (SystemClock.uptimeMillis() > deadline) {
            throw AssertionError("The phone is still on its lock screen. Unlock it and run this test again.")
        }
        Thread.sleep(250)
    }
}

/**
 * Tap Open volume and prove the tap landed. Clearing the status first means
 * a later wait cannot match text left over from an earlier step.
 */
fun AndroidComposeTestRule<*, MainActivity>.tapOpenVolume() {
    // The keyboard resizes the form while it slides away; close it first.
    InstrumentationRegistry.getInstrumentation().uiAutomation
        .executeShellCommand("input keyevent 111").close()
    waitForIdle()
    runOnUiThread { activity.statusState.value = "" }
    waitForIdle()
    onNodeWithTag("open_volume").performScrollTo().performClick()
    try {
        waitUntil(10_000) { activity.busyState.value || activity.testingStatus().isNotEmpty() }
    } catch (e: androidx.compose.ui.test.ComposeTimeoutException) {
        throw AssertionError("The tap on Open volume did not reach the button.", e)
    }
}
