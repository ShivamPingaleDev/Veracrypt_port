# AOSP: Arm Memory Tagging Extension (platform side)

Source: https://source.android.com/docs/security/test/memory-safety/arm-mte
Retrieved: 2026-12-09 through a fetch tool (the page host is blocked for
direct download here). Faithful notes, not the page text. Related pages:
https://source.android.com/docs/security/test/memory-safety/mte-report and
https://source.android.com/docs/security/test/memory-safety/bootloader-support

## Modes

- SYNC: SIGSEGV `SEGV_MTESERR` on the faulting access, full report with
  allocation and free stacks. Recommended for testing.
- ASYNC: checked at the next kernel entry, `SEGV_MTEAERR`, no fault
  address. Low overhead, for production.
- ASYMM: sync checks for reads, async for writes. Recommended over ASYNC
  where the CPU supports it.

## How a process opts in

- Platform build: `sanitize: { memtag_heap: true }` in Android.bp (or
  `LOCAL_SANITIZE := memtag_heap`); add `diag` for SYNC.
- System property `arm64.memtag.process.<basename>` = off|sync|async, read
  at process start. Does not apply to Java apps.
- `MEMTAG_OPTIONS` environment variable for native processes.
- Apps: `android:memtagMode` on `<application>` or `<process>`
  (off, default, sync, async). Test thoroughly on MTE devices before
  release.
- Compat changes `NATIVE_MEMTAG_SYNC` / `NATIVE_MEMTAG_ASYNC` in developer
  options or `adb shell am compat enable ...`.

## Other points

- Heap tuning through `mallopt` (bias toward overflow vs use-after-free
  detection, disabling memory init, one-way disabling of MTE). Code can
  briefly suspend tag checks via PSTATE.TCO.
- Kernel: `CONFIG_KASAN_HW_TAGS`, on by default in GKI kernels from
  android12-5.10.
- Per-SoC preferred check level:
  `/sys/devices/system/cpu/cpu<N>/mte_tcf_preferred`. When a process asks
  for both sync and async, the kernel uses the CPU's preferred level.
- Look for crashes in `/data/tombstones`, logcat, or Dropbox.
- Recommendation: SYNC for bring-up, development and testing; ASYNC in
  production for critical processes.
