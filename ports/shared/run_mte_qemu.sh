#!/bin/sh
# Software MTE simulation: cross-build the native core for aarch64 Linux and
# run its tests under QEMU user-mode emulation of Arm MTE, with glibc's heap
# tagging on in sync mode. No MTE phone or Mac needed. CI job "mte-qemu".
#
#   ports/shared/run_mte_qemu.sh            # all tests below
#   ports/shared/run_mte_qemu.sh vc_memtag_test
#
# Needs (Debian/Ubuntu): qemu-user gcc-aarch64-linux-gnu g++-aarch64-linux-gnu cmake
#
# Order of trust:
#  1. vc_memtag_canary WITHOUT tagging must report MTE off (exit 77).
#  2. vc_memtag_canary with async tagging must catch every planted bug
#     (use-after-free, overflow, underflow, use after realloc) as
#     SEGV_MTEAERR, and with sync tagging as SEGV_MTESERR. If it does not,
#     nothing after it counts.
#  3. vc_memtag_test must see hw MTE and sync mode.
#  4. The real test binaries then run with tagging on; any tag fault fails.
#
# What this covers: heap tagging of every malloc/new in the core (glibc
# allocator, 16-byte granules). Not covered: stack tagging (glibc does not
# map stacks PROT_MTE; that needs the Android memtag build on a phone) and
# Android's Scudo allocator specifics.
set -eu
SHARED="$(cd "$(dirname "$0")" && pwd)"
if [ -d "$SHARED/../../src/Volume" ]; then
	SRC="$(cd "$SHARED/../../src" && pwd)"
else
	SRC="${VC_SRC:?Run from Veracrypt_port, or set VC_SRC.}"
fi
WORK="${VC_MTE_BUILD:-${TMPDIR:-/tmp}/vcport-mte-qemu}"
CROSS="${CROSS_PREFIX:-aarch64-linux-gnu-}"
QEMU="${QEMU:-qemu-aarch64}"
SYSROOT="${QEMU_SYSROOT:-/usr/aarch64-linux-gnu}"
TESTS="vc_memtag_canary vc_memtag_test vc_crypto_safety_test vc_close_race_test vc_lifecycle_test vc_volume_test vc_fs_integrity_test"
ONLY="${1:-}"

"$QEMU" --version | head -1
"${CROSS}g++" --version | head -1

cmake -S "$SHARED" -B "$WORK" -DVC_SRC="$SRC" \
	-DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
	-DCMAKE_C_COMPILER="${CROSS}gcc" -DCMAKE_CXX_COMPILER="${CROSS}g++" \
	-DCMAKE_BUILD_TYPE=RelWithDebInfo
JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"

run() { # name, then env assignments handled by caller
	"$QEMU" -cpu max -L "$SYSROOT" "$WORK/$1"
}

cmake --build "$WORK" --target vc_memtag_canary vc_memtag_test -j "$JOBS"

echo "::group::canary without tagging"
set +e
GLIBC_TUNABLES= run vc_memtag_canary
rc=$?
set -e
echo "::endgroup::"
if [ "$rc" -ne 77 ]; then
	echo "FAIL  canary without tagging exited $rc, want 77 (MTE off)"; exit 1
fi
echo "PASS  canary without tagging: MTE reported off"

# glibc.mem.tagging bits (glibc manual, Memory Related Tunables): bit 0 =
# tag malloc memory, bit 1 = precise (sync) faults, bit 2 = system-preferred.
# 1 = tagging with deferred (async) faults: the NDK's production mode.
echo "::group::canary, async tagging (glibc.mem.tagging=1)"
set +e
GLIBC_TUNABLES=glibc.mem.tagging=1 VC_EXPECT_MTE=async run vc_memtag_canary
rc=$?
set -e
echo "::endgroup::"
if [ "$rc" -ne 0 ]; then
	echo "FAIL  async canary exited $rc (every planted bug must be caught as SEGV_MTEAERR)"; exit 1
fi
echo "PASS  async canary: every planted bug caught as SEGV_MTEAERR"

export GLIBC_TUNABLES=glibc.mem.tagging=3
export VC_EXPECT_MTE=sync
failed=""
for t in $TESTS; do
	if [ -n "$ONLY" ] && [ "$ONLY" != "$t" ]; then
		continue
	fi
	cmake --build "$WORK" --target "$t" -j "$JOBS"
	echo "::group::$t (MTE sync)"
	start=$(date +%s)
	set +e
	(cd "$WORK" && TMPDIR="$WORK/tmp-$t" && mkdir -p "$TMPDIR" && export TMPDIR && run "$t")
	rc=$?
	set -e
	echo "::endgroup::"
	echo "      $t took $(( $(date +%s) - start ))s"
	if [ "$rc" -eq 0 ]; then
		echo "PASS  $t"
	else
		echo "FAIL  $t (exit $rc; 139 = SIGSEGV, look for a tag fault above)"
		failed="$failed $t"
		# Without a working canary the rest is meaningless.
		[ "$t" = "vc_memtag_canary" ] && break
	fi
done
if [ -n "$failed" ]; then
	echo "FAILED:$failed"
	exit 1
fi
echo "All MTE-emulated tests passed."
