package dev.shivampingale.vcport

import android.content.Intent
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertFalse
import org.junit.Test
import org.junit.runner.RunWith

/**
 * Issue #12. MainActivity is exported, so another app can send it the old
 * panic action or extra. Neither may trigger panic. Panic comes only from the
 * in-app button or the Quick Settings tile (in-process, through PanicBus).
 */
@RunWith(AndroidJUnit4::class)
class PanicIntentIgnoredTest {
    private fun launch(intent: Intent) {
        ActivityScenario.launch<MainActivity>(intent).use { scenario ->
            scenario.onActivity { activity ->
                assertFalse(
                    "an outside intent must not run panic",
                    activity.statusState.value.startsWith("Panic")
                )
            }
        }
    }

    @Test
    fun panicExtraOnMainIsIgnored() {
        val ctx = InstrumentationRegistry.getInstrumentation().targetContext
        launch(
            Intent(ctx, MainActivity::class.java)
                .setAction(Intent.ACTION_MAIN)
                .putExtra(PanicIntents.EXTRA, true)
        )
    }

    /**
     * MainActivity swaps an incoming PANIC intent for a plain MAIN one, so
     * ActivityScenario cannot launch with it directly (it waits for an activity
     * whose intent matches and times out). Launch normally, then deliver the
     * PANIC action the way another app would: startActivity, which reaches the
     * singleTask activity through onNewIntent.
     */
    @Test
    fun panicActionIsIgnored() {
        val inst = InstrumentationRegistry.getInstrumentation()
        val ctx = inst.targetContext
        ActivityScenario.launch<MainActivity>(
            Intent(ctx, MainActivity::class.java).setAction(Intent.ACTION_MAIN)
        ).use { scenario ->
            ctx.startActivity(
                Intent(ctx, MainActivity::class.java)
                    .setAction(PanicIntents.ACTION)
                    .putExtra(PanicIntents.EXTRA, true)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
            )
            inst.waitForIdleSync()
            Thread.sleep(1500)
            inst.waitForIdleSync()
            scenario.onActivity { activity ->
                assertFalse(
                    "an outside PANIC action must not run panic: ${activity.statusState.value}",
                    activity.statusState.value.startsWith("Panic")
                )
                assertFalse(
                    "the PANIC action is dropped from the activity intent",
                    PanicIntents.isPanicRequest(activity.intent)
                )
            }
        }
    }
}
