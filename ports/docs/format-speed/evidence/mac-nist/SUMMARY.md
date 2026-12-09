# PR 106 @ 6be828e: volume test re-run and NIST SP 800-22 (2026-12-09)

## Job 1: native tests at 6be828e ("backup header gets its own salt")
- run_volume_test.sh: VOLUME TESTS PASSED, 214 ok lines, 0 fail, leaks 0
- run_fs_integrity_test.sh: 151 passed, 0 failed, leaks 0
- test_backup_header_distinct: "backup header has its own salt", "backup header bytes differ",
  "backup hidden-header slot differs", "backup and primary headers unlock the same data": all ok.
- Independent header check (tools/hdrcheck.c: CommonCrypto PBKDF2 + hand-written AES-XTS + zlib CRC,
  no VeraCrypt or VC Port code) on 9 fresh volumes made by vc_crypt_gen with the PR library:
  last 128 KiB != first 128 KiB on all 9; primary and backup headers both decrypt (magic + both CRCs)
  on the 6 AES volumes; backup salt differs, same master key; hidden primary + hidden backup headers
  decrypt with the hidden password, own salt, key differs from outer key.
  (analyze.py itself could not run: this Mac has no Python with numpy/scipy/cryptography, and I did
  not install packages. hdrcheck.c re-does its header part.)

## Job 2: NIST STS 2.1.2
Built from format-speed/nist-sts.tgz with the shipped makefile (/usr/bin/gcc = Apple clang).
No source or makefile changes; only compiler warnings (unused vars, fabs on int, indentation).
Run: `./assess 1000000`, generator 0, all 15 tests, default parameters, binary input.
Minimum proportion = NIST's own integer threshold floor((0.99 - 3*sqrt(0.0099/n))*n): 96/100.
Uniformity: P-value of the 10-bin chi-square on p-values, fail if < 0.0001.

| sample | seqs | rows | below min proportion ('*') | uniformity fails | lowest P-value |
|---|---|---|---|---|---|
| a AES, zero file ciphertext | 100 | 188 | 0 | 0 | 0.019 |
| b AES free space, raw | 100 | 188 | 2 (NonOverlappingTemplate 94, 95/100) | 0 | 0.0072 |
| c AES(Twofish(Serpent)), zero file | 100 | 188 | 2 (NonOverlappingTemplate 95; ApproxEntropy 95/100) | 0 | 0.0012 |
| d AES free space, decrypted | 100 | 188 | 1 (NonOverlappingTemplate 94/100) | 0 | 0.0034 |
| e headers, default PIM (859 vols, 10 min) | 7 | 188 | 0 (NIST min 6/7) | n/a (needs >= 55 seqs) | n/a |
| e2 headers, PIM 1 (12,207 vols) | 100 | 188 | 1 (RandomExcursions 59/63, min 60) | 0 | 0.0028 |
| f /dev/urandom control | 100 | 188 | 0 | 0 | 0.00095 |

Reading: each sample has 188 result rows (148 of them non-overlapping templates). For a truly random
source NIST expects a few marginal flags across that many rows; 0-2 per sample, all just under the
line (94-95 of 100), none failing uniformity, matches the control. No test fails across samples.

Sample notes
- a/c: 13 MiB zero file in a 32 MiB full-format FAT volume; 12.5 MB of ciphertext from the longest
  all-zero plaintext run (13,647,360 bytes at data offset 261120).
- b/d: two separate 32 MiB full-format AES volumes; last 12.5 MB of the data area (offset 20791808),
  b = raw container bytes, d = the same region read through the volume (real key).
- e: 2 MiB quick-format AES/SHA-512 volumes, bytes 0-511 + 65536-66047 each. Only 859 volumes fit in
  10 min (10 processes; each create runs 500k-iteration PBKDF2 for two headers), so 7 sequences:
  proportion check only, too few for the uniformity test. e2 is an extra run I added with PIM 1
  (16,000 iterations) to reach the full 12,207 volumes / 100 sequences; the iteration count changes
  the header key, not how header bytes are produced.
- f: head -c 12500000 /dev/urandom.

Files: *.finalAnalysisReport.txt (NIST output per sample), per_test_tables.txt (per-test worst
proportion, threshold, min P-value), tools/ (sample generator, header checker, report parser, runner).
