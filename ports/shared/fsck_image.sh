#!/bin/sh
# fsck_image.sh fat|exfat <image>
# Read-only check of a decrypted filesystem image with the OS's own tool.
# macOS: fsck_msdos / fsck_exfat on a read-only hdiutil device node
# (fsck_exfat cannot size a plain file). Linux: fsck.fat / fsck.exfat.
kind="$1"
img="$2"
[ -f "$img" ] || { echo "no image: $img" >&2; exit 2; }
if [ "$(uname)" = Darwin ]; then
	dev="$(hdiutil attach -readonly -nomount -imagekey diskimage-class=CRawDiskImage "$img" | awk 'NR==1{print $1}')"
	[ -n "$dev" ] || { echo "hdiutil attach failed" >&2; exit 2; }
	if [ "$kind" = fat ]; then
		fsck_msdos -n "$dev"
	else
		fsck_exfat -n "$dev"
	fi
	rc=$?
	hdiutil detach "$dev" >/dev/null 2>&1
	exit $rc
fi
if [ "$kind" = fat ]; then
	exec fsck.fat -n "$img"
fi
exec fsck.exfat -n "$img"
