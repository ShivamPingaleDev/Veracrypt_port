#!/bin/sh
# Verify memory tagging settings in a built APK instead of trusting the
# source manifest (ports/docs/mte/README.md).
#
#   ports/scripts/check-memtag.sh --release app-release.apk
#       merged manifest has memtagMode=sync, gwpAsanMode=always and
#       allowNativeHeapPointerTagging=true; libvcport.so has NO stack-tagging
#       instructions (that build runs only on MTE phones, so it never ships).
#   ports/scripts/check-memtag.sh --memtag app-memtag.apk
#       same manifest checks; libvcport.so DOES contain irg/st*g stack
#       tagging and still has the ARMv8 AES/SHA-256 paths.
#
# Needs aapt2 (ANDROID_HOME/build-tools/*/aapt2 or AAPT2) and llvm-objdump
# (OBJDUMP, or found the same way as check-arm-accel.sh).
set -eu
HERE="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
MODE="${1:-}"
APK="${2:-}"
case "$MODE" in
	--release|--memtag) ;;
	*) echo "usage: $0 --release|--memtag file.apk" >&2; exit 2 ;;
esac
[ -f "$APK" ] || { echo "check-memtag: no such APK: $APK" >&2; exit 2; }

AAPT2="${AAPT2:-}"
if [ -z "$AAPT2" ]; then
	AAPT2="$(ls -1 "${ANDROID_HOME:-/nonexistent}"/build-tools/*/aapt2 2>/dev/null | sort | tail -1 || true)"
fi
[ -n "$AAPT2" ] && [ -x "$AAPT2" ] || { echo "check-memtag: aapt2 not found (set AAPT2)" >&2; exit 2; }

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT INT TERM
"$AAPT2" dump xmltree --file AndroidManifest.xml "$APK" > "$TMP/manifest.txt"

fail=0
# attr value as aapt2 prints it: "=2", "=0x2" or "=(type 0x10)0x2".
attr_value() {
	grep -E "android:$1\(" "$TMP/manifest.txt" | head -1 | sed -E 's/.*\)=//; s/^\(type 0x[0-9a-f]+\)//; s/"//g'
}
is_int() { # value expected-int
	case "$1" in
		"$2"|"0x$2") return 0 ;;
	esac
	[ "$(printf '%d' "$1" 2>/dev/null || echo x)" = "$2" ]
}
v="$(attr_value memtagMode)"
if is_int "$v" 2; then echo "OK    memtagMode=sync ($v)"; else echo "FAIL  memtagMode is '$v', want sync (2)"; fail=1; fi
v="$(attr_value gwpAsanMode)"
if is_int "$v" 1; then echo "OK    gwpAsanMode=always ($v)"; else echo "FAIL  gwpAsanMode is '$v', want always (1)"; fail=1; fi
v="$(attr_value allowNativeHeapPointerTagging)"
case "$v" in
	0xffffffff|-1|true) echo "OK    allowNativeHeapPointerTagging=true ($v)" ;;
	*) echo "FAIL  allowNativeHeapPointerTagging is '$v', want true"; fail=1 ;;
esac

unzip -oq "$APK" 'lib/arm64-v8a/libvcport.so' -d "$TMP"
SO="$TMP/lib/arm64-v8a/libvcport.so"
[ -f "$SO" ] || { echo "FAIL  no arm64-v8a libvcport.so in $APK"; exit 1; }
OD="${OBJDUMP:-}"
if [ -z "$OD" ]; then
	for d in "${ANDROID_NDK_HOME:-}" "${ANDROID_HOME:-}/ndk/"*; do
		f="$d/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-objdump"
		[ -x "$f" ] && OD="$f"
	done
fi
[ -z "$OD" ] && OD="llvm-objdump"
"$OD" -d --mattr=+mte,+crypto "$SO" > "$TMP/dis.txt"
tags="$(grep -cE '[[:space:]](irg|stg|st2g|stzg|stz2g|addg|subg)[[:space:]]' "$TMP/dis.txt" || true)"
if [ "$MODE" = "--release" ]; then
	if [ "$tags" -eq 0 ]; then echo "OK    no stack tagging instructions in release libvcport.so"
	else echo "FAIL  release libvcport.so has $tags MTE tagging instructions (memtag build leaked into release)"; fail=1; fi
else
	if [ "$tags" -gt 0 ]; then echo "OK    $tags MTE stack tagging instructions in libvcport.so"
	else echo "FAIL  memtag build has no MTE tagging instructions"; fail=1; fi
	OBJDUMP="$OD" "$HERE/check-arm-accel.sh" "$SO" || fail=1
fi
exit "$fail"
