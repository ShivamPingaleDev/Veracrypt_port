#!/bin/sh
# FAT/exFAT write ordering under injected faults (#22 #50 #51 #70 #84).
# Builds vc_fs_faults_test and runs it. Every write, crash point, flush and
# read of each operation is failed in turn on FAT12, FAT16, FAT32 (made by
# mkfs.fat or newfs_msdos when present) and exFAT; each result is reopened
# and walked by the test's own checker. The OS checkers judge the clean
# states: fsck.fat / fsck.exfat on Linux, fsck_msdos / fsck_exfat on macOS.
#   ports/shared/run_fs_fault_test.sh
#   VC_FAULT_ONLY=exFAT ports/shared/run_fs_fault_test.sh   # one filesystem
set -e
SHARED="$(cd "$(dirname "$0")" && pwd)"
if [ -d "$SHARED/../../src/Volume" ]; then
	SRC="$(cd "$SHARED/../../src" && pwd)"
elif [ -n "$VC_SRC" ]; then
	SRC="$VC_SRC"
else
	echo "Run from Veracrypt_port, or set VC_SRC." >&2
	exit 1
fi
BUILD="${VC_VOL_BUILD:-${TMPDIR:-/tmp}/vcport-faults-build}"
cmake -S "$SHARED" -B "$BUILD" -DVC_SRC="$SRC" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$BUILD" --target vc_fs_faults_test -j "$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)" >/dev/null
if [ "$(uname)" = Darwin ]; then
	export VC_FSCK_FAT="${VC_FSCK_FAT:-sh $SHARED/fsck_image.sh fat}"
	export VC_FSCK_EXFAT="${VC_FSCK_EXFAT:-sh $SHARED/fsck_image.sh exfat}"
else
	if command -v fsck.fat >/dev/null 2>&1; then
		export VC_FSCK_FAT="${VC_FSCK_FAT:-sh $SHARED/fsck_image.sh fat}"
	else
		echo "WARN  fsck.fat not installed (dosfstools): FAT images not checked by the OS tool"
	fi
	if command -v fsck.exfat >/dev/null 2>&1; then
		export VC_FSCK_EXFAT="${VC_FSCK_EXFAT:-sh $SHARED/fsck_image.sh exfat}"
	else
		echo "WARN  fsck.exfat not installed (exfatprogs): exFAT images not checked by the OS tool"
	fi
fi
"$BUILD/vc_fs_faults_test"
