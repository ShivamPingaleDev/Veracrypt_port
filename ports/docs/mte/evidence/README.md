# MTE evidence (2026-12-09)

Raw CI logs behind the claims in [../README.md](../README.md), kept in the
repo so anyone can check them. GitHub deletes Actions logs after a while, so
copies are stored here; `SHA256SUMS` lists their hashes. Failed runs are kept
too: they show the checks can fail and what each fix changed.

Code: merged into `experimental` by PR #100 (merge b2041f11, PR head
b1d33f0e).

## 1. Software MTE simulation (QEMU + glibc heap tagging)

`ports/shared/run_mte_qemu.sh`, CI job `mte-qemu`. The native core is built
for aarch64 Linux and run under `qemu-aarch64 8.2.2 -cpu max` with
`GLIBC_TUNABLES=glibc.mem.tagging=3`.

Passing run, head b1d33f0e:
https://github.com/ShivamPingaleDev/Veracrypt_port/actions/runs/48245883556/job/148104177314
(log: `2026-12-09-mte-qemu-pass-b1d33f0e.log`)

| Step | Result |
|---|---|
| Canary without tagging | `memtag: hw=1 mode=0 ctrl=0x0`, MTE reported off (exit 77, as required) |
| Canary with tagging | `memtag: hw=1 mode=1 ctrl=0x7fff3` (sync; same value as the sample tombstone in Google's NDK guide) |
| Planted use-after-free | `CAUGHT (SEGV_MTESERR, sync)` |
| Planted overflow (first byte past `malloc_usable_size`) | `CAUGHT (SEGV_MTESERR, sync)` |
| `vc_memtag_test` (probe must see sync) | 3 tests, 0 failures |
| `vc_crypto_safety_test` | 8 tests, 0 failures (3 s) |
| `vc_close_race_test` | pass (1397 s) |
| `vc_lifecycle_test` | pass (1456 s) |
| `vc_volume_test` | VOLUME TESTS PASSED (303 s) |
| `vc_fs_integrity_test` | pass (127 s) |

No tag-check faults came from VC Port code while the tests ran.

Failed run kept for the record, head 9ca86652:
https://github.com/ShivamPingaleDev/Veracrypt_port/actions/runs/48245618234/job/148103349486
(log: `2026-12-09-mte-qemu-canary-fail-9ca86652.log`). The use-after-free
was caught. The overflow case wrote 64 bytes past a 32-byte block, landing
inside the neighbouring allocation, and was `NOT CAUGHT`. The script stopped
there, as designed. The fix writes the first byte past the usable size,
which is the next chunk header (tag 0). This was a flaw in the test, not in
the app.

What this covers: heap tagging of every malloc/new in the shared C/C++ core
(the same code both apps link). What it does not cover: stack tagging
(glibc does not map stacks with PROT_MTE), Android's Scudo allocator,
Kotlin/Swift code, and real silicon timing.

## 2. Android APK checks

`ports/scripts/check-memtag.sh` on the APKs built in CI, head b1d33f0e:
https://github.com/ShivamPingaleDev/Veracrypt_port/actions/runs/48245883556/job/148104176903
(log: `2026-12-09-android-apk-checks-pass-b1d33f0e.log`)

- foss and github release APKs: `memtagMode=sync (2)`,
  `gwpAsanMode=always (1)`, `allowNativeHeapPointerTagging=true`, and 0
  stack-tagged frames.
- memtag debug APK: same manifest values, and 357 stack-tagged frames
  (`irg xN, sp`, 5338 MTE-encoded instructions). It also passed the ARMv8
  AES/SHA-256 check.
- Open question: each release `libvcport.so` has one MTE-encoded word,
  `stg x8, [x8]` at 0x1fac2c, outside any stack-tagged frame. Its source is
  not identified yet (likely the NDK's static runtime). It is listed here
  instead of hidden.

Failed runs kept:
- 8118a295 (`2026-12-09-android-memtag-build-fail-8118a295.log`): the memtag
  build failed because `cpu.c`'s own `-march=armv8-a+crypto` dropped
  `+memtag`. Fixed in 4365f398.
  https://github.com/ShivamPingaleDev/Veracrypt_port/actions/runs/48243233617/job/148095368112
- 1686b717 (`2026-12-09-android-release-check-fail-1686b717.log`): the first
  release check counted any MTE-encoded word and failed on the `stg` above.
  The check now counts stack-tag frame starts and prints the raw matches.
  https://github.com/ShivamPingaleDev/Veracrypt_port/actions/runs/48244483287/job/148099610083

## 3. Android SDK emulator on the owner's Mac (2026-12-09)

Result: **the emulator cannot expose MTE**, so it cannot stand in for an MTE
phone.

- Host: Apple M4. `sysctl hw.optional.arm` reports FEAT_MTE, FEAT_MTE2,
  FEAT_MTE3 and FEAT_MTE4 all 0, so there is no hardware MTE to pass through.
- Emulator 37.3.10.0, AVD vcport-api35 (arm64-v8a): `/proc/cpuinfo`
  Features has no `mte`.
- Software CPU mode (`-accel off`, `ANDROID_I_WANT_MY_TCG=yes`) with
  `-qemu -cpu max,mte=on` or `-qemu -machine mte=on`: `Property '.mte' not
  found`. The emulator's bundled QEMU has no MTE support.
- `MemtagStatusTest` on that emulator: PASS on the no-MTE path. Log:
  `VCPORT_MEMTAG abi=arm64-v8a is64=true cpuinfo_mte=false status=1, 0, 0, 1, 0
  text=Memory tagging: not available on this phone (no Arm MTE). GWP-ASan
  sampling still runs.` `check-mte-tombstones.sh`: no MTE crash.

So the software options are the QEMU user-mode job above (upstream QEMU,
heap tagging), or a full upstream `qemu-system-aarch64 -machine virt,mte=on`
Android image. Hardware stays the real test.

## 4. Not yet shown

- A run on real MTE hardware (Pixel 8 or later, or GrapheneOS):
  `MemtagStatusTest`, the UI walk, and the memtag build.
- iOS: an Enhanced Security soft-mode run with Xcode 26 on an A19 iPhone.
  Apple gives apps no runtime check, so the app never claims tagging is on.

## Reproduce

```sh
# Ubuntu 24.04
sudo apt-get install qemu-user gcc-aarch64-linux-gnu g++-aarch64-linux-gnu cmake
ports/shared/run_mte_qemu.sh
```
