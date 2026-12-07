# Overlay on official VeraCrypt

`src/` is unmodified VeraCrypt at `ports/UPSTREAM_COMMIT`. Do not edit it for phone work.

| Layer | Path | Role |
| --- | --- | --- |
| 0 | `src/` | Official VeraCrypt |
| 1 | `ports/overlay/src/` | Same relative paths; CMake compiles these instead, and their headers win on the include path |
| 2 | `ports/` | Android, iOS, wrap, tests |

Replacements today:

| Overlay path | Why |
| --- | --- |
| `Platform/Unix/File.cpp` | `TC_IOS` must not use macOS `sys/disk.h` / DKIOC. On this experimental branch, `/vcport-otg-dev/N` is a USB callback (not `/proc/self/fd`). |
| `Common/Token.cpp` | No PKCS#11 / EMV smart-card keyfiles |
| `Common/SecurityToken.h` | Same: official `Keyfile.cpp` includes this name |
| `Common/EMVToken.h` | Same |
| `Volume/EncryptionThreadPool.cpp` | Pool stop flag uses atomics (TSan clean) |
| `Volume/VolumeHeader.cpp` | Sets the key-derivation abort flag with an atomic release store |
| `Common/Pkcs5.c`, `Crypto/Argon2/src/ref.c`, `opt_sse2.c`, `opt_avx2.c` | Read the abort flag with atomic acquire loads, so a worker racing the header match is not a data race (TSan) |

File keyfiles still use official `src/Volume/Keyfile.cpp`. Phone builds define `TC_PORT_NO_TOKEN`.

Upstream warnings left in `src/` (do not patch them here): `typeid` side effects in `Volume.cpp`, `VolumeHeader.cpp`, and `Pkcs5Kdf.cpp`. Phone Swift warnings in `ContentView.swift` and the deprecated Keychain prompt in `BiometricStore.swift` are fixed in this tree.

When VeraCrypt publishes:

```bash
scripts/sync-upstream.sh --check
scripts/sync-upstream.sh
scripts/refresh-overlay.sh
scripts/check-upstream-layout.sh
```

If they change a replaced file, rebase the copy under `ports/overlay/src/` (`src-port.patch` is the last snapshot) and leave `src/` as theirs.

This repo does not ship a computer GUI. On a PC or Mac, use official VeraCrypt. `src/` here is that official tree so phone volumes stay compatible.
