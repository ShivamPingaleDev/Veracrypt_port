#!/bin/sh
# Prove an arm64 native build really contains the ARMv8 crypto paths.
# Counts AES (aese/aesd) and SHA-256 (sha256h) instructions in the given
# linked app binaries: libvcport.so from an APK, or the iOS app binary.
# Fails if either is missing, so a flag change cannot silently drop them.
# Use linked, dead-stripped binaries (APK/IPA), not libvc_mobile.a: an
# archive keeps sha256_armv8.o even when nothing calls it.
#   ports/scripts/check-arm-accel.sh path/to/libvcport.so [more...]
#   ports/scripts/check-arm-accel.sh --apk app.apk | --ipa app.ipa
set -eu

find_objdump() {
	for c in "${OBJDUMP:-}" llvm-objdump llvm-objdump-18 llvm-objdump-17 llvm-objdump-16 llvm-objdump-15 llvm-objdump-14; do
		[ -n "$c" ] && command -v "$c" >/dev/null 2>&1 && { echo "$c"; return; }
	done
	for d in "${ANDROID_NDK_HOME:-}" "${ANDROID_NDK_ROOT:-}" "${ANDROID_HOME:-}/ndk/"*; do
		f="$d/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-objdump"
		[ -x "$f" ] && { echo "$f"; return; }
		f="$d/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-objdump"
		[ -x "$f" ] && { echo "$f"; return; }
	done
	if command -v xcrun >/dev/null 2>&1 && xcrun -f objdump >/dev/null 2>&1; then
		echo "xcrun objdump"; return
	fi
	echo "check-arm-accel: no llvm-objdump found (set OBJDUMP)" >&2
	exit 2
}

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT INT TERM
case "${1:-}" in
	--apk) unzip -oq "$2" 'lib/arm64-v8a/*.so' -d "$TMP"; set -- "$TMP"/lib/arm64-v8a/*.so ;;
	--ipa) unzip -oq "$2" 'Payload/*.app/*' -d "$TMP"; set -- "$TMP"/Payload/*.app/VCPort ;;
	"") echo "usage: $0 <binary>... | --apk file | --ipa file" >&2; exit 2 ;;
esac

OD="$(find_objdump)"
status=0
for f in "$@"; do
	# --mattr keeps older llvm-objdump from printing crypto ops as <unknown>.
	$OD -d --no-show-raw-insn --mattr=+aes,+sha2 "$f" > "$TMP/dis.txt" 2>/dev/null || $OD -d "$f" > "$TMP/dis.txt"
	aes=$(grep -cE '[[:space:]]aes[ed](\.16b)?[[:space:]]' "$TMP/dis.txt" || true)
	sha=$(grep -cE '[[:space:]]sha256h(\.4s)?[[:space:]]' "$TMP/dis.txt" || true)
	echo "$f: aese/aesd=$aes sha256h=$sha"
	[ "$aes" -gt 0 ] || { echo "  FAIL: no ARMv8 AES instructions (Aes_hw_armv8.c missing or dead-stripped)"; status=1; }
	[ "$sha" -gt 0 ] || { echo "  FAIL: no ARMv8 SHA-256 instructions (sha256_armv8.c unused: is CRYPTOPP_DISABLE_X86ASM set on arm64?)"; status=1; }
done
exit $status
