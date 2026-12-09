# MTE testing: what the sources ask for, and what VC Port runs

Checked 2026-12-09 against the sources in this folder plus bionic's
`docs/mte.md` (https://android.googlesource.com/platform/bionic.git/+/refs/heads/main/docs/mte.md)
and the glibc manual's memory tunables
(https://www.sourceware.org/glibc/manual/2.38/html_node/Memory-Related-Tunables.html).

## Is there a formal testing standard?

No. None of Google, AOSP, Apple or GrapheneOS publish an app-level MTE test
standard, certification, or required test suite. What they give is
practice guidance:

| Source | What it asks |
|---|---|
| Android NDK guide | Test "thoroughly ... on an MTE-compatible device" before release. Use SYNC while testing. Turn MTE on per device with `am compat enable NATIVE_MEMTAG_SYNC`. Read tombstones (`SEGV_MTESERR` / `SEGV_MTEAERR`, `Cause: [MTE]`). If ASYNC finds a bug, switch to SYNC to get a precise report. A stack-instrumented build is for debugging only, on MTE devices. |
| AOSP | SYNC for bring-up, development and testing; ASYNC (or ASYMM) in production. Look for crashes in `/data/tombstones`, logcat and dropbox. |
| bionic docs/mte.md | How heap (Scudo) and stack (LLVM pass, PROT_MTE stacks) tagging work. Inspect a binary's memtag request with `llvm-readelf --memtag`. It names no test suite. |
| Apple | Start in soft mode. Review the simulated crash reports (`EXC_GUARD`, `GUARD_EXC_MTE_SYNC_FAULT`), fix them, then turn soft mode off. Use Scheme > Run > Diagnostics > Hardware Memory Tagging while debugging. Test on A19 / M5 hardware. Profile performance. |
| GrapheneOS | No developer test guide. Users see "Memory tagging detected an error in <app>" notifications. hardened_malloc's tag rules differ from Scudo's, so test on GrapheneOS too. |

## What VC Port runs, mapped to that guidance

| Guidance | Test | Where |
|---|---|---|
| Prove the detector works before trusting a pass | `vc_memtag_canary`: planted use-after-free, overflow, underflow and use-after-realloc must each fault | QEMU job, sync **and** async |
| Sync while testing | All native suites with glibc sync heap tagging | CI `mte-qemu` |
| Async (production mode) also detects | Canary with `glibc.mem.tagging=1` must get `SEGV_MTEAERR` for every case | CI `mte-qemu` |
| Verify the OS applied the mode | `vc_memtag_test` (`VC_EXPECT_MTE=sync`), `MemtagStatusTest` on device | CI, UI walk |
| Manifest really in the APK | `check-memtag.sh`: memtagMode, gwpAsanMode, pointer tagging | CI `android` |
| Stack instrumentation is debug only | Release: 0 `irg xN, sp` frames and no ELF memtag request. memtag build: frames > 0 and `llvm-readelf --memtag` shows sync + stack | CI `android` |
| Read tombstones after device runs | `check-mte-tombstones.sh` (crash log, dropbox, tombstones) | Device, before and after the walk |
| Test on MTE hardware | UI walk + `MemtagStatusTest` + memtag build on Pixel 8+ / GrapheneOS | **Open: needs a phone** |
| Apple soft mode | `EnhancedSecurity.xcconfig` build on an A19 iPhone; collect `.ips` reports | **Open: needs Xcode 26 + iPhone 17** |

Device order (one at a time on the Mac):
`check-mte-tombstones.sh --clear` → UI walk → `check-mte-tombstones.sh`.
