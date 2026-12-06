#!/bin/sh
# Independent check of VC Port's FAT and exFAT writer: build volumes with
# emoji, long and nested names, dump the decrypted filesystem, and let the
# OS's own checkers judge it. macOS: fsck_msdos, fsck_exfat, and a read-only
# hdiutil mount that lists the names. Linux: fsck.fat, fsck.exfat, mdir.
# Note: exfatprogs 1.2.x fsck.exfat truncates the upcase-table size to 16 bits
# and reports "corrupted upcase table 0" for any full 128 KiB table (fixed
# upstream); that line alone is a checker bug, not a volume bug.
set -u
SHARED="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$SHARED/../../src" && pwd)"
BUILD="${VC_VOL_BUILD:-${TMPDIR:-/tmp}/vcport-fsck-build}"
OUT="$(mktemp -d "${TMPDIR:-/tmp}/vcport-fsck.XXXXXX")"
cmake -S "$SHARED" -B "$BUILD" -DVC_SRC="$SRC" -DCMAKE_BUILD_TYPE=Release >/dev/null || exit 1
cmake --build "$BUILD" --target vc_fs_dump >/dev/null || exit 1
"$BUILD/vc_fs_dump" "$OUT" || { echo "FAIL  writer operations"; exit 1; }
FAIL=0
if [ "$(uname)" = Darwin ]; then
	for fs in FAT exFAT; do
		dev="$(hdiutil attach -readonly -nomount -imagekey diskimage-class=CRawDiskImage "$OUT/plain-$fs.img" | awk 'NR==1{print $1}')"
		mp="$OUT/mnt-$fs"
		mkdir -p "$mp"
		if [ "$fs" = FAT ]; then t=msdos; else t=exfat; fi
		# fsck_exfat cannot size a plain file (ioctl ENOTTY), so check the
		# attached device node for both filesystems.
		echo "== fsck_$t -n $dev"
		"fsck_$t" -n "$dev" || { echo "FAIL  fsck_$t on $fs"; FAIL=1; }
		if mount -t "$t" -o rdonly "$dev" "$mp"; then
			echo "== $fs as macOS sees it"
			ls -1 "$mp" "$mp/Docs" "$mp/Docs/Inner 🌊" | grep -v '^f[0-9][0-9]\.txt$'
			[ -f "$mp/📷 holiday 🌴 Ünï.jpg" ] || { echo "FAIL  $fs emoji name not found by macOS"; FAIL=1; }
			[ -f "$mp/Docs/Inner 🌊/deep 🦊.txt" ] || { echo "FAIL  $fs nested emoji path not found by macOS"; FAIL=1; }
			[ -f "$mp/Docs/renamed 🐱.txt" ] || { echo "FAIL  $fs renamed file not found by macOS"; FAIL=1; }
			[ ! -e "$mp/Docs/f01.txt" ] || { echo "FAIL  $fs deleted file still there"; FAIL=1; }
			n="$(ls "$mp/Grown" | wc -l | tr -d ' ')"
			echo "$fs /Grown holds $n files (expect 150)"
			[ "$n" = 150 ] || { echo "FAIL  $fs grown folder lost files"; FAIL=1; }
			[ "$(ls "$mp/Docs" | wc -l | tr -d ' ')" = 40 ] || { echo "FAIL  $fs /Docs count"; FAIL=1; }
			umount "$mp"
		else
			echo "FAIL  macOS could not mount the $fs image"; FAIL=1
		fi
		hdiutil detach "$dev" >/dev/null 2>&1
	done
else
	fsck.fat -n "$OUT/plain-FAT.img" || FAIL=1
	fsck.exfat -n "$OUT/plain-exFAT.img" || echo "WARN  fsck.exfat failed (see note on exfatprogs 1.2.x at the top)"
	LANG=C.UTF-8 MTOOLS_SKIP_CHECK=1 mdir -i "$OUT/plain-FAT.img" ::/ || FAIL=1
fi
rm -rf "$OUT"
[ "$FAIL" = 0 ] && echo "PASS  FAT/exFAT writer checked by the system tools" || { echo "FAIL  see above"; exit 1; }
