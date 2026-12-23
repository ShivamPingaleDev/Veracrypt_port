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
# Stack tagging always starts a frame with "irg xN, sp" (random tag for the
# frame). Count that signature; a lone stg/addg can be a constant pool word
# decoded as code, which is why the raw matches are printed too.
grep -E '[[:space:]](irg|stg|st2g|stzg|stz2g|addg|subg)[[:space:]]' "$TMP/dis.txt" > "$TMP/mte.txt" || true
tags="$(wc -l < "$TMP/mte.txt" | tr -d ' ')"
frames="$(grep -cE '[[:space:]]irg[[:space:]]+x[0-9]+, sp' "$TMP/mte.txt" || true)"
echo "      MTE-encoded instructions: $tags, stack-tag frame starts (irg xN, sp): $frames"
head -5 "$TMP/mte.txt" | sed 's/^/      /'
if [ "$MODE" = "--release" ]; then
	if [ "$frames" -eq 0 ]; then echo "OK    no stack tagging (no irg xN, sp) in release libvcport.so"
	else echo "FAIL  release libvcport.so has $frames stack-tagged frames (memtag build leaked into release)"; fail=1; fi
else
	if [ "$frames" -gt 0 ]; then echo "OK    $frames stack-tagged frames in libvcport.so"
	else echo "FAIL  memtag build has no stack-tagged frames"; fail=1; fi
	OBJDUMP="$OD" "$HERE/check-arm-accel.sh" "$SO" || fail=1
fi

# bionic docs/mte.md: the linker records the build's memtag mode and stack
# tagging in the ELF; "llvm-readelf --memtag" shows it. The memtag build
# must say sync + stack; the release library must carry no memtag request.
RE="$(dirname "$OD")/llvm-readelf"
[ -x "$RE" ] || RE="llvm-readelf"
if "$RE" --memtag "$SO" > "$TMP/memtag-elf.txt" 2>&1; then
	sed 's/^/      /' "$TMP/memtag-elf.txt" | head -20
	if [ "$MODE" = "--memtag" ]; then
		if grep -qiE 'sync' "$TMP/memtag-elf.txt" && grep -qiE 'stack' "$TMP/memtag-elf.txt"; then
			echo "OK    ELF memtag note asks for sync mode and stack tagging"
		else
			echo "FAIL  memtag build ELF has no sync/stack memtag request"; fail=1
		fi
	elif grep -qiE 'sync|async|stack:? *(enabled|1)' "$TMP/memtag-elf.txt"; then
		echo "FAIL  release library ELF carries a memtag request"; fail=1
	else
		echo "OK    release library ELF carries no memtag request"
	fi
else
	echo "      llvm-readelf --memtag not supported here; ELF note not checked"
	sed 's/^/      /' "$TMP/memtag-elf.txt" | head -3
fi
exit "$fail"
