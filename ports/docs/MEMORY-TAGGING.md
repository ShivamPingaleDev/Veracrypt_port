# Hardware memory tagging (Android + iOS)

Status: in progress on `test_before` (Dec 2026). Official Google, AOSP,
GrapheneOS and Apple guidance, and a table of what is done, are in
[mte/README.md](mte/README.md). Each step is hardening of existing paths, so
it fits the freeze's "still allowed" list once it has a test
([FEATURE-BACKLOG.md](FEATURE-BACKLOG.md)).

## Why

Several open review findings are memory-safety bugs in the native layer:
volume close while a copy-in thread still runs (use-after-free), raw
pointers used as JNI handles and DocumentsProvider IDs, and the `vc_wrap`
name buffer. Hardware memory tagging turns many of these into immediate,
deterministic crashes instead of silent corruption near key material.

Fixed since this plan was written (hardening PR on `test_before`):

- `vc_wrap_file` name overflow: names over 255 bytes are shortened on a
  UTF-8 boundary instead of overflowing `namebuf[256]`.
- DocumentsProvider IDs: random per-mount tokens, looked up in-process;
  no native pointer leaves the app through the Files app.

Still open: raw `VcVolume*` as the JNI handle between Kotlin and native,
and the close-during-copy use-after-free.

## Android: Arm MTE

- Already on: `AndroidManifest.xml` sets `android:memtagMode="sync"`,
  `android:gwpAsanMode="always"` and `allowNativeHeapPointerTagging="true"`.
  Native code builds with `-ftrivial-auto-var-init=zero`. MTE only takes
  effect on MTE hardware (Pixel 8 and later, other Armv9 devices);
  elsewhere GWP-ASan samples.
- Open items:
  - Decide whether release builds should use `async` (lower overhead) and
    keep `sync` for debug/beta builds through a manifest placeholder.
    Measure with the in-app benchmark before switching; for this threat
    model precise sync faults are worth some speed.
  - Run the instrumented tests on an MTE device, or with MTE turned on in
    developer options, and collect any tag-check crashes. Per device:
    `adb shell grep mte /proc/cpuinfo`, then
    `adb shell am compat enable NATIVE_MEMTAG_SYNC dev.shivampingale.vcport`.
    Treat any `SEGV_MTESERR` tombstone as a bug, not a flake.
  - Stack tagging in a debug/CI flavor only (Android 14 QPR3+): compile
    with `-fsanitize=memtag -fno-omit-frame-pointer -march=armv8-a+memtag`,
    link with `-fsanitize=memtag -fsanitize-memtag-mode=sync`. That build
    runs only on MTE hardware, so it never ships. It is the build that
    would have caught the `namebuf[256]` overflow on the first long name.
  - Replace raw pointers in `NativeBridge` with a native handle table
    (index + generation). With pointer tagging the top byte of a
    `VcVolume*` is a tag, which is why `jni_live_handle` treats negative
    values as live; a table makes a stale handle fail a lookup instead of
    depending on a tag fault after `vc_close`.
  - If a pooled or `mmap`-based secure allocator is ever added, map with
    `PROT_MTE`, align to 16 bytes and retag on free, or it silently opts
    out of MTE.
- Reference: https://developer.android.com/ndk/guides/arm-mte

## iOS: Memory Integrity Enforcement

- On in soft mode for builds signed in Xcode, but never run on real
  hardware (the developer has no A19 device). The native core is still a
  plain arm64 slice, so pointer authentication is off.
- Open items:
  - Move to an Xcode that offers the Enhanced Security capability, and
    turn on hardware memory tagging for the app and the C/C++ core. The
    capability also brings pointer authentication (`arm64e`), typed
    allocators, zeroed stack variables, libc++ fast hardening and guard
    objects for freed memory.
  - Start in soft mode (`com.apple.security.hardened-process.checked-allocations`
    plus `...checked-allocations.soft-mode`): tag faults become simulated
    crash reports. Run `VCPortTests` and a UI walk, fix what shows up,
    then drop soft mode.
  - Build the VeraCrypt core for `arm64e` in `build-native.sh` and check
    the crypto assembly still links and `vc_test_vectors` passes before
    enabling pointer authentication target-wide.
  - `ENABLE_CPLUSPLUS_BOUNDS_SAFE_BUFFERS` turns raw-pointer indexing into
    errors. Upstream `src/` stays untouched, so scope it to `ports/shared`.
  - Check that sideload/AltStore signing keeps the hardened-process
    entitlements; if not, it only helps App Store/TestFlight builds, and
    `THREAT-MODEL.md` should say so.
  - Test on A19 / iPhone 17 or later hardware. Older devices ignore the
    tagging entitlement but keep the rest of Enhanced Security.
- References:
  - https://security.apple.com/blog/memory-integrity-enforcement/
  - https://developer.apple.com/documentation/xcode/enabling-enhanced-security-for-your-app
  - https://developer.apple.com/forums/thread/811668

## What tagging does not do

It does not protect RAM while a volume is open or a compelled password, and
it misses overflows that stay inside one 16-byte granule. It is a crash on
a bad access, not proof the code is correct. Host ASan/UBSan
(`run_crypto_safety_test.sh`) and the wrap fuzzer stay the first line.

## Order

After the per-volume executor and handle table, alongside ASan and fuzzing
in CI. Tagging catches on real phones what slips past those.
