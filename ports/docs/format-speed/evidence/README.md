# PR 106 evidence: full-format speed and volume encryption quality

Raw outputs behind PR 106 (desktop-style full-format fill, backup header with its own salt).
Every file is listed in `SHA256SUMS`; check with `sha256sum -c SHA256SUMS` in this folder.
Test volumes used throwaway passwords. Master keys are not included.

| Folder / file | What it shows | Where it ran | Commit |
|---|---|---|---|
| `mac_vm_format_bench.log` | Fill speed before/after, 512 MiB, 5 ciphers, 2 pool workers like the phones | Linux VM on Apple Silicon (aarch64) | old 285d82e6, new d2ec743a |
| `cloud/vc_volume_test_6be828e.txt` | Native volume tests incl. `test_full_format_fill` and `test_backup_header_distinct` (214 ok, 0 fail) | Linux x86_64 | 6be828e |
| `cloud/cryptsetup_xts_fsck.txt` | cryptsetup reads primary and backup header; independent Python AES-XTS decrypt; fsck.fat clean; file read back with identical SHA-256; front and back 128 KiB differ | Linux x86_64 | 6be828e |
| `cloud/ent_fips140-2.txt` | ent and rngtest (FIPS 140-2) on 7 data samples + 1000 headers | Linux x86_64 | e4fb0546 |
| `cloud/dieharder_*.txt` | dieharder -a on whole AES (1 GiB) and cascade (511 MiB) volumes, and on 198 MiB zero-file ciphertext (stopped early, see next row) | Linux x86_64 | e4fb0546 |
| `cloud/dieharder_lagged_sum_controls.txt` | The only dieharder failures (RGB lagged sum) come from small files re-read many times: reference OpenSSL AES-XTS fails the same way; 4 GiB VC Port samples read once pass every flagged lag | Linux x86_64 | e4fb0546 |
| `cloud/structural_checks.txt` | No repeated 16-byte block in 16M blocks of zero/text ciphertext; no key reuse between volumes; no plaintext strings in raw volumes; 1000 unique salts | Linux x86_64 | e4fb0546 / 6be828e |
| `cloud/tools/` | Scripts and helpers used for the cloud runs | | |
| `mac-nist/` | NIST STS 2.1.2 `finalAnalysisReport.txt` for 7 samples (incl. /dev/urandom control), per-test tables, SUMMARY.md, sample tools | Owner's Mac (Apple Silicon, hardware AES) | 6be828e |
| `mac-analysis/` | 591-check volume analysis against a desktop VeraCrypt 1.26.30 volume (own decoder, no VeraCrypt code); found the duplicated backup header fixed in 6be828e | Owner's Mac | e4fb0546 |

NIST STS was built unchanged from the terrillmoore/NIST-Statistical-Test-Suite mirror (`sts/`, NIST's code as shipped plus warning fixes), because nist.gov was not reachable from the build sandbox.

