# Android NDK: Arm Memory Tagging Extension (MTE)

Source: https://developer.android.com/ndk/guides/arm-mte
Retrieved: 2026-12-09. Notes and short quotes; the page is licensed CC BY 4.0
(code samples Apache 2.0). Read the source for the full text.

## What it is for

- Armv9 hardware feature that catches use-after-free and buffer-overflow
  bugs in native code.
- Available on select devices from Android 13.

## Check a device

- `adb shell grep mte /proc/cpuinfo` → `Features : [...] mte` means MTE is on.
- Some devices allow an experimental reboot with MTE on:
  Developer options > Memory Tagging Extension. Not for normal use.
- Devices the page lists as supporting MTE: Pixel 8, 8 Pro, 8a, Pixel 9,
  9 Pro, 9 Pro XL, 9 Pro Fold, 9a, Pixel 10, 10 Pro, 10 Pro XL, 10 Pro Fold,
  10a. (Pixel 11 is not listed. Press reports from 2026-09 say its firmware
  passes `arm64.nomte`; see grapheneos.md.)

## Modes

- **SYNC**: faults on the offending load/store with `SIGSEGV`
  `SEGV_MTESERR` and the faulting address. The allocator records
  allocation and free stacks, so the tombstone names the bug type
  (use-after-free / overflow) and both stacks. Quote: "useful during
  testing ... or in production, when the your app represents a vulnerable
  attack surface." Also "acts as a security mitigation".
- **ASYNC**: continues until the next kernel entry, then `SEGV_MTEAERR`
  without the faulting address. For "well tested codebases where the density
  of memory safety bugs is known to be low, which is achieved by using the
  SYNC mode during testing."

## Turning it on

- Manifest, per app or per process:
  `android:memtagMode=(off|default|sync|async)` on `<application>` or
  `<process>`. Off by default.
- Warning from the page: apps that enable MTE "should be thoroughly tested
  on an MTE-compatible device before being shipped".
- One device, no rebuild: Developer options > App Compatibility Changes,
  `NATIVE_MEMTAG_SYNC` / `NATIVE_MEMTAG_ASYNC`, or
  `adb shell am compat enable NATIVE_MEMTAG_SYNC <package>`. Applies only
  when the manifest leaves memtagMode unset or `default`.
- Debug builds only: `app/src/debug/AndroidManifest.xml` with
  `android:memtagMode="sync" tools:replace="android:memtagMode"`, or the
  same under a custom buildType directory.

## Stack tagging (build with instrumentation)

- From Android 14 QPR3. "Apps built with MTE instrumentation are for
  debugging purposes only." The app "will only run on MTE-capable devices".
- CMake, per target:
  `target_compile_options(... -fsanitize=memtag -fno-omit-frame-pointer -march=armv8-a+memtag)`
  `target_link_options(... -fsanitize=memtag -fsanitize-memtag-mode=sync -march=armv8-a+memtag)`
- Use an up-to-date NDK.

## Reading a crash

- Tombstone shows `signal 11 (SIGSEGV), code 9 (SEGV_MTESERR)`,
  `tagged_addr_ctrl: ...`, a `Cause: [MTE]: Use After Free ...` line, and
  "deallocated by" / "allocated by" stacks in SYNC mode.
- More: https://source.android.com/docs/security/test/memory-safety/mte-report

## Own allocators

- Pages must be mapped with `PROT_MTE` (mmap/mprotect); allocations 16-byte
  aligned (one tag per 16-byte granule).
- Tag with `IRG` then `STG`/`ST2G`/`DC GVA` (or the zeroing `STZG`,
  `STZ2G`, `DC GZVA`). Only when MTE is on for the process:
  `prctl(PR_GET_TAGGED_ADDR_CTRL, 0, 0, 0, 0)`, check `PR_MTE_TCF_MASK`.
- Scudo is the reference implementation.
