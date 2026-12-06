# Hardware memory tagging (Android + iOS)

Status: planned, not scheduled. Kept on `test_before` until the save-back,
per-volume executor and native test/fuzz work land.

## Why

Several open review findings are memory-safety bugs in the native layer:
volume close while a copy-in thread still runs (use-after-free), raw
pointers used as JNI handles and DocumentsProvider IDs, and the `vc_wrap`
name buffer. Hardware memory tagging turns many of these into immediate,
deterministic crashes instead of silent corruption near key material.

## Android: Arm MTE

- Already on: `AndroidManifest.xml` sets `android:memtagMode="sync"` and
  `android:gwpAsanMode="always"`. MTE only takes effect on MTE hardware
  (Pixel 8 and later, other Armv9 devices); elsewhere GWP-ASan samples.
- Open items:
  - Decide whether release builds should use `async` (lower overhead) and
    keep `sync` for debug/beta builds through a manifest placeholder.
  - Run the instrumented tests on an MTE device, or with MTE turned on in
    developer options, and collect any tag-check crashes.
- Reference: https://developer.android.com/ndk/guides/arm-mte

## iOS: Memory Integrity Enforcement

- Not on yet: no Enhanced Security entitlements, native core built as a
  plain arm64 slice, project pinned to Xcode 15.
- Open items:
  - Move to an Xcode that offers the Enhanced Security capability, and
    turn on hardware memory tagging for the app and the C/C++ core.
  - Check that sideload/AltStore signing keeps the hardened-process
    entitlements; if not, it only helps App Store/TestFlight builds.
  - Test on A19 / iPhone 17 or later hardware.
- References:
  - https://security.apple.com/blog/memory-integrity-enforcement/
  - https://developer.apple.com/forums/thread/811668

## Order

After the per-volume executor and handle table, alongside ASan and fuzzing
in CI. Tagging catches on real phones what slips past those.
