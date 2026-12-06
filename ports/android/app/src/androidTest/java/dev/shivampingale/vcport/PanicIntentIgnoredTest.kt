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

    @Test
    fun panicActionIsIgnored() {
        val ctx = InstrumentationRegistry.getInstrumentation().targetContext
        launch(Intent(ctx, MainActivity::class.java).setAction(PanicIntents.ACTION))
    }
}
