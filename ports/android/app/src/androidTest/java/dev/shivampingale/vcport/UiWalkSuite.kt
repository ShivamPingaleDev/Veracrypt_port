package dev.shivampingale.vcport

import org.junit.runner.RunWith
import org.junit.runners.Suite

/**
 * One Android UI walk: 10-phase session, USB select + permission preview,
 * fake USB Open + View in app, in-app preview, then the Dec 2026 fixes
 * (NewFeaturesUiWalkTest taps Panic wipe on its own throwaway volumes) and
 * outside panic intents being ignored, and that Android applied the
 * manifest's MTE sync mode (MemtagStatusTest), and that the native USB stall
 * call answers (UsbClearHaltTest). Does not start Check for updates.
 * Not a physical OTG stick. Run both phones with ports/scripts/run-ui-walk.sh.
 */
@RunWith(Suite::class)
@Suite.SuiteClasses(
    AppInterfaceSessionTest::class,
    FakeUsbUiTest::class,
    InAppPreviewTest::class,
    NewFeaturesUiWalkTest::class,
    MoreCasesUiWalkTest::class,
    PanicIntentIgnoredTest::class,
    HeaderSaveTruthTest::class,
    WrongEntryTest::class,
    FsWriteOrderTest::class,
    PlaintextLeakTest::class,
    InPlaceOpenTest::class,
    RealFilesPickerTest::class,
    MemtagStatusTest::class,
    UsbClearHaltTest::class,
    UsbMassStorageTest::class,
    UsbFaultSoakPhoneTest::class,
)
class UiWalkSuite
