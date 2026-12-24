#!/bin/sh
# Host test for wrap/unwrap. Works on macOS and Linux (CI).
# Object files stay in $VC_WRAP_OBJ (default /tmp) so a second run only
# recompiles what changed.
set -e
SHARED="$(cd "$(dirname "$0")" && pwd)"
if [ -d "$SHARED/../../src/Volume" ]; then
	ROOT="$(cd "$SHARED/../.." && pwd)"
	SRC="$ROOT/src"
elif [ -d "$SHARED/../veracrypt/src/Volume" ]; then
	SRC="$(cd "$SHARED/../veracrypt/src" && pwd)"
elif [ -n "$VC_SRC" ]; then
	SRC="$VC_SRC"
else
	echo "Clone ShivamPingaleDev/Veracrypt_port next to this tree as veracrypt/, or set VC_SRC." >&2
	exit 1
fi

CC="${CC:-cc}"
CXX="${CXX:-c++}"
OBJ="${VC_WRAP_OBJ:-${TMPDIR:-/tmp}/vcport-wrap-obj}"
mkdir -p "$OBJ"
OUT="$OBJ/vcport-wrap-test"

UNAME_S="$(uname -s)"
UNAME_M="$(uname -m)"
# Optional sanitizers, e.g. VC_SANITIZE="-fsanitize=address,undefined -fno-omit-frame-pointer".
# Empty by default so valgrind/leaks still work through leak_report.sh.
SAN="${VC_SANITIZE:-}"
CFLAGS="-O1 -g -fno-strict-aliasing -fstack-protector-strong -fno-common -DVC_WRAP_TEST_HOOKS -DTC_UNIX -DTC_PORT_NO_TOKEN -DARGON2_NO_THREADS -DCRYPTOPP_DISABLE_X86ASM -D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE $SAN"
case "$UNAME_S" in
	Darwin) CFLAGS="$CFLAGS -DTC_MACOSX" ;;
	*) CFLAGS="$CFLAGS -DTC_LINUX" ;;
esac
case "$UNAME_M" in
	x86_64|amd64|i686|i386)
		CFLAGS="$CFLAGS -DCRYPTOPP_DISABLE_AESNI -DCRYPTOPP_DISABLE_SHANI"
		;;
esac

printf '%s\n' "$CC $CXX $CFLAGS $UNAME_M $SRC" > "$OBJ/flags.new"
if [ ! -f "$OBJ/flags" ] || ! cmp -s "$OBJ/flags" "$OBJ/flags.new"; then
	rm -f "$OBJ"/*.o "$OUT"
	mv "$OBJ/flags.new" "$OBJ/flags"
else
	rm -f "$OBJ/flags.new"
fi

compile_c() {
	dest=$1
	src=$2
	shift 2
	if [ ! -f "$dest" ] || [ "$src" -nt "$dest" ]; then
		$CC -c $CFLAGS -I"$SHARED" -I"$SRC" -I"$SRC/Crypto" -I"$SRC/Crypto/Argon2/include" "$@" -o "$dest" "$src"
	fi
}

compile_cxx() {
	dest=$1
	src=$2
	if [ ! -f "$dest" ] || [ "$src" -nt "$dest" ]; then
		$CXX -std=c++14 -c $CFLAGS -I"$SHARED" -I"$SRC" -I"$SRC/Crypto" -I"$SRC/Crypto/Argon2/include" -o "$dest" "$src"
	fi
}

compile_c "$OBJ/Aescrypt.o" "$SRC/Crypto/Aescrypt.c"
compile_c "$OBJ/Aeskey.o" "$SRC/Crypto/Aeskey.c"
compile_c "$OBJ/Aestab.o" "$SRC/Crypto/Aestab.c"
compile_c "$OBJ/Sha2.o" "$SRC/Crypto/Sha2.c"
compile_c "$OBJ/blake2b.o" "$SRC/Crypto/Argon2/src/blake2/blake2b.c"
compile_c "$OBJ/argon2.o" "$SRC/Crypto/Argon2/src/argon2.c"
compile_c "$OBJ/argon2core.o" "$SRC/Crypto/Argon2/src/core.c"
compile_c "$OBJ/argon2ref.o" "$SRC/Crypto/Argon2/src/ref.c"

# CPU-specific objects, kept as arguments so paths may contain spaces.
set --
case "$UNAME_M" in
	arm64|aarch64)
		compile_c "$OBJ/Aes_hw.o" "$SRC/Crypto/Aes_hw_armv8.c" -march=armv8-a+crypto -mbranch-protection=standard
		compile_c "$OBJ/sha256_armv8.o" "$SRC/Crypto/sha256_armv8.c" -march=armv8-a+crypto -mbranch-protection=standard
		set -- "$OBJ/Aes_hw.o" "$OBJ/sha256_armv8.o"
		;;
	x86_64|amd64)
		compile_c "$OBJ/cpu.o" "$SRC/Crypto/cpu.c"
		compile_c "$OBJ/opt_sse2.o" "$SRC/Crypto/Argon2/src/opt_sse2.c"
		compile_c "$OBJ/opt_avx2.o" "$SRC/Crypto/Argon2/src/opt_avx2.c"
		set -- "$OBJ/cpu.o" "$OBJ/opt_sse2.o" "$OBJ/opt_avx2.o"
		;;
	i686|i386)
		compile_c "$OBJ/cpu.o" "$SRC/Crypto/cpu.c"
		compile_c "$OBJ/opt_sse2.o" "$SRC/Crypto/Argon2/src/opt_sse2.c"
		set -- "$OBJ/cpu.o" "$OBJ/opt_sse2.o"
		;;
esac

compile_cxx "$OBJ/vc_wrap.o" "$SHARED/vc_wrap.cpp"
compile_cxx "$OBJ/vc_progress.o" "$SHARED/vc_progress.cpp"
compile_cxx "$OBJ/test_wrap.o" "$SHARED/test_wrap_main.cpp"

need_link=0
if [ ! -x "$OUT" ]; then
	need_link=1
else
	for o in "$OBJ"/*.o; do
		if [ "$o" -nt "$OUT" ]; then
			need_link=1
			break
		fi
	done
fi
if [ "$need_link" -eq 1 ]; then
	# shellcheck disable=SC2086
	$CXX $SAN -o "$OUT" "$OBJ/test_wrap.o" "$OBJ/vc_wrap.o" "$OBJ/vc_progress.o" "$OBJ/Aescrypt.o" "$OBJ/Aeskey.o" "$OBJ/Aestab.o" \
		"$OBJ/Sha2.o" "$@" "$OBJ/blake2b.o" "$OBJ/argon2.o" "$OBJ/argon2core.o" "$OBJ/argon2ref.o"
fi
"$SHARED/leak_report.sh" "$OUT"
