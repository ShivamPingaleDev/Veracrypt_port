# Apple: Memory Integrity Enforcement and Enhanced Security

Retrieved: 2026-12-09. Notes and short quotes. Apple developer pages were
read from their JSON form; security.apple.com and the forum thread through a
fetch tool.

## Sources

- MIE blog: https://security.apple.com/blog/memory-integrity-enforcement/
- Enabling Enhanced Security for your app:
  https://developer.apple.com/documentation/xcode/enabling-enhanced-security-for-your-app
- Entitlements:
  https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.security.hardened-process
  https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.security.hardened-process.enhanced-security-version-string
  https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.security.hardened-process.checked-allocations
  https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.security.hardened-process.checked-allocations.soft-mode
- Typed allocators:
  https://developer.apple.com/documentation/xcode/adopting-type-aware-memory-allocation
- Pointer authentication:
  https://developer.apple.com/documentation/security/preparing-your-app-to-work-with-pointer-authentication
- Enhanced Security helper extensions:
  https://developer.apple.com/documentation/xcode/creating-enhanced-security-helper-extensions
- DTS forum thread on MIE outside the debugger:
  https://developer.apple.com/forums/thread/811668

## MIE (security.apple.com)

- Combines typed allocators (kalloc_type, xzone malloc, libpas), Enhanced
  MTE (EMTE) in synchronous mode, and Tag Confidentiality Enforcement.
- Apple rejects async checking: protections "need to be strictly
  synchronous, on by default, and working continuously."
- On by default in iPhone 17 and iPhone Air (A19 / A19 Pro).
- Developers get EMTE through Xcode's Enhanced Security; "any developer can
  begin testing this powerful protection for their app".

## Enhanced Security capability (developer docs)

- Xcode: Signing & Capabilities > + Capability > Enhanced Security, then the
  checkboxes, plus "Enable Enhanced Security for All Targets" (turns on
  pointer authentication). Apple warns it can hurt performance and
  stability: adopt only if it fits the threat model, test thoroughly.
- Entitlement rules: every `com.apple.security.hardened-process.*` key needs
  `com.apple.security.hardened-process` and
  `...enhanced-security-version-string`; every `...checked-allocations.*`
  key needs `...checked-allocations`.
- Hardware memory tagging: `...checked-allocations`. Xcode also adds
  `...checked-allocations.soft-mode`: a tag mismatch makes a simulated crash
  report and the app keeps running. Apple's advice: review those reports,
  then turn soft mode off "to protect your users". Optional:
  `...enable-pure-data`, `...no-tagged-receive`.
- Supported hardware: iPhone and iPad with A19 or later, Mac and Vision Pro
  with M5 or later. Elsewhere the setting has no effect.
- Pointer tags live in bits 56-59: code doing pointer arithmetic must mask
  them, and must not store its own data there.
- Debug diagnostics: Scheme > Run > Diagnostics > Hardware Memory Tagging.
- Other parts: `CLANG_ENABLE_STACK_ZERO_INIT`, typed allocators
  (`CLANG_ENABLE_C_TYPED_ALLOCATOR_SUPPORT`,
  `CLANG_ENABLE_CPLUSPLUS_TYPED_ALLOCATOR_SUPPORT`, `...hardened-heap`),
  pointer authentication (`ENABLE_POINTER_AUTHENTICATION`, arm64e),
  `ENABLE_SECURITY_COMPILER_WARNINGS`, libc++ fast hardening and
  `-Wunsafe-buffer-usage` as errors (`ENABLE_CPLUSPLUS_BOUNDS_SAFE_BUFFERS`),
  `...platform-restrictions-string` (dylib and Mach IPC checks),
  `...dyld-ro`, guard objects (version string 2 or more; opt out with
  `...no-guard-objects`), optional `-fbounds-safety` for C
  (`ENABLE_C_BOUNDS_SAFETY`), and pointer-arithmetic overflow checks on the
  `arm64e.x1` slice.
- Typed allocators: the compiler rewrites malloc/calloc/realloc/
  posix_memalign/new to typed variants; custom allocator wrappers should be
  removed or annotated with `_MALLOC_TYPED`.

## What DTS said (forum 811668)

- Soft mode is enforced outside the debugger: on an iPhone 17 with iOS 26.2
  and Xcode 26.2, a use-after-free gave a simulated report
  (`EXC_GUARD`, `GUARD_EXC_MTE_SYNC_FAULT`,
  "SIMULATED (this is NOT a crash)") and the app kept running.
- Hard mode (crash on fault) was not yet supported for third-party apps;
  DTS expects it back but gave no date.
- No documented API, sysctl or Info.plist key tells an app whether tagging
  is active. The simulated report is the only signal.
- Testing was with development-signed builds. Nothing official on ad hoc,
  TestFlight, App Store, or free-account / AltStore signing.
