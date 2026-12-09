#!/bin/sh
# After a device run (UI walk, instrumented tests, manual use), fail if the
# phone recorded any MTE tag-check crash for VC Port. Google's NDK guide:
# MTE faults show as SIGSEGV with SEGV_MTESERR (sync) or SEGV_MTEAERR
# (async) and a "Cause: [MTE]" line; AOSP: look in tombstones, logcat and
# dropbox. GrapheneOS shows "Memory tagging detected an error in <app>".
#
#   ports/scripts/check-mte-tombstones.sh [--clear] [serial]
#     --clear   empty the crash log first (run before the test, then again
#               without --clear after it)
#
# Needs adb. Reading /data/tombstones needs a debuggable build or root; the
# crash log buffer and dropbox work on any device with USB debugging.
set -eu
PKG="${VC_PKG:-dev.shivampingale.vcport}"
CLEAR=0
if [ "${1:-}" = "--clear" ]; then CLEAR=1; shift; fi
ADB="adb"
[ -n "${1:-}" ] && ADB="adb -s $1"

if [ "$CLEAR" = 1 ]; then
	$ADB logcat -b crash -c
	echo "Cleared crash log on $($ADB shell getprop ro.product.model | tr -d '\r')."
	exit 0
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT INT TERM
echo "Device: $($ADB shell getprop ro.product.model | tr -d '\r'), MTE in cpuinfo: $($ADB shell 'grep -c " mte" /proc/cpuinfo' | tr -d '\r')"
$ADB logcat -b crash -d > "$TMP/crash.txt" 2>/dev/null || true
$ADB shell dumpsys dropbox --print data_app_native_crash 2>/dev/null > "$TMP/dropbox.txt" || true
$ADB shell "run-as $PKG true" >/dev/null 2>&1 && \
	$ADB shell 'cat /data/tombstones/tombstone_* 2>/dev/null' > "$TMP/tombstones.txt" 2>/dev/null || true

found=0
for f in crash dropbox tombstones; do
	[ -s "$TMP/$f.txt" ] || continue
	if grep -E "SEGV_MTE[SA]ERR|Cause: \\[MTE\\]" "$TMP/$f.txt" | grep -q . && grep -q "$PKG" "$TMP/$f.txt"; then
		echo "FAIL  MTE crash for $PKG in $f:"
		grep -nE "$PKG|SEGV_MTE|Cause: \\[MTE\\]|^ *#[0-9]+ pc" "$TMP/$f.txt" | head -40
		found=1
	fi
done
if [ "$found" = 0 ]; then
	echo "OK    no MTE tag-check crash for $PKG in crash log / dropbox / tombstones"
fi
exit "$found"
