# Memory tagging: official guidance and what VC Port does

Collected 2026-12-09 for the MTE hardening work on `test_before`. The plan
and history are in [../MEMORY-TAGGING.md](../MEMORY-TAGGING.md).

| File | Source |
|---|---|
| [android-ndk-arm-mte.md](android-ndk-arm-mte.md) | Android NDK guide (Google) |
| [aosp-arm-mte.md](aosp-arm-mte.md) | AOSP platform MTE docs (Google) |
| [grapheneos.md](grapheneos.md) | GrapheneOS features, usage, releases, hardened_malloc |
| [apple-enhanced-security.md](apple-enhanced-security.md) | Apple MIE blog, Enhanced Security docs, entitlements, DTS forum |
| [testing.md](testing.md) | What each source asks for in testing, and the test matrix |
| [evidence/](evidence/README.md) | Raw CI logs: QEMU MTE run, APK checks, and the failed runs |

## What the sources require or recommend

1. **Opt in explicitly.** Android: `android:memtagMode` on the
   application. Apple: the Enhanced Security entitlements. GrapheneOS keeps
   MTE on for an app that opted in even when the user picks compatibility
   mode for it.
2. **Sync mode while testing.** All three say so. Google allows async for
   production on well-tested code, but also says sync is fine in production
   for an app that "represents a vulnerable attack surface". Apple uses only
   synchronous checking.
3. **Test on real MTE hardware before shipping.** Google: "thoroughly
   tested on an MTE-compatible device". Apple: soft mode first, read the
   simulated reports, then drop soft mode.
4. **Treat every tag fault as a bug.** `SEGV_MTESERR` tombstones on Android,
   `GUARD_EXC_MTE_SYNC_FAULT` reports on iOS, "Memory tagging detected an
   error" notifications on GrapheneOS.
5. **Stack tagging is a debug build only** (`-fsanitize=memtag`), and that
   build runs only on MTE phones.
6. **Custom allocators must tag** (`PROT_MTE`, 16-byte granules) or they
   silently opt out. Apple: mask tag bits 56-59 in pointer arithmetic.

## Where VC Port stands

| Item | Android | iOS |
|---|---|---|
| Opt-in | `memtagMode="sync"` in all builds, plus `gwpAsanMode="always"` and `allowNativeHeapPointerTagging="true"` | Enhanced Security with tagging, soft mode, in every build signed in Xcode (`EnhancedSecurity.xcconfig`). **Not tested on real hardware.** The unsigned IPA does not have it |
| Mode | sync in release too (attack surface: passwords, keys, untrusted volume data) | sync (Apple only has sync); soft mode until Apple supports hard mode for third-party apps |
| App checks what was applied | `vc_memtag_status` reads `HWCAP2_MTE` and `PR_GET_TAGGED_ADDR_CTRL`; Tools > Memory tagging status | No Apple API; the button says so and reports only what the build asked for |
| Device test | `MemtagStatusTest` (in the UI walk): MTE phone must report sync; cross-checks `/proc/cpuinfo` | `AppInterfaceSessionTests` checks the line never claims tagging is on |
| Software simulation | CI job `mte-qemu` (`run_mte_qemu.sh`): native core under QEMU MTE emulation with glibc heap tagging, sync. A planted use-after-free and overflow must be caught first (`vc_memtag_canary`), then the real tests run tagged. Heap only | Same native core (shared code); no iOS-specific simulation |
| Stack tagging | `memtag` build type (`assembleFossMemtag`), arm64 only, never published; CI checks it has tagging instructions and still has ARMv8 AES/SHA | Not available to apps |
| Shipped-APK check | `ports/scripts/check-memtag.sh`: manifest values in the built APK, and no stack-tagging code in release | n/a (unsigned IPA has no entitlements) |
| Custom allocators | None: upstream `Memory::Allocate*` uses malloc/posix_memalign, `VcWipingAllocator` uses `operator new`, `lock_secret` only mlocks heap memory. The system allocator tags all of it | Same |
| Hardware | Pixel 8 to 10 series (NDK list); GrapheneOS on those | A19 / iPhone 17 and later |

## Still open

- Run the UI walk on the `memtag` build. `MemtagStatusTest` and the native
  tests have run on a Pixel 10a with tagging on.
- iOS: run a signed build on an iPhone 17 (the developer has none),
  check soft-mode reports; check whether AltStore/SideStore re-signing keeps
  the hardened-process entitlements (nothing official says).
- iOS pointer authentication needs an arm64e build of `libvc_mobile.a`.
- Raw `VcVolume*` JNI handles to a handle table (see MEMORY-TAGGING.md).
