#!/bin/sh
# Build and run every native host test under AddressSanitizer + UBSan
# (LeakSanitizer on Linux). The CI job "native-sanitizers" runs this script.
#
#   ports/shared/run_native_sanitized.sh
#   CC=clang CXX=clang++ ports/shared/run_native_sanitized.sh
#   ports/shared/run_native_sanitized.sh vc_volume_test   # one test only
#
# Tests: vc_crypto_safety_test, vc_volume_test, vc_lifecycle_test,
# vc_otg_usb_test, vc_header_commit_test, vc_header_matrix_test, vc_fs_faults_test, vc_security_test,
# vc_hostile_meta_test, vc_memtag_test
# (CMake), the wrap test, the crypto-safety script (which also compiles
# android_jni.cpp against the host JNI shim), and the oracle cross-check
# (run_oracle_test.sh, needs python3 cryptography>=44).
#
# -fno-sanitize=alignment: upstream VeraCrypt src/ (VolumeHeader.cpp,
# EncryptionTest.cpp) reads and writes uint64 at unaligned offsets. That is
# fine on x86_64 and arm64, and src/ stays untouched, so the check is off.
# Every other UBSan check stops the run on the first report.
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

export CC="${CC:-cc}"
export CXX="${CXX:-c++}"
SAN="${VC_SANITIZE:--fsanitize=address,undefined -fno-sanitize=alignment -fno-sanitize-recover=undefined -fno-omit-frame-pointer}"
WORK="${VC_SAN_BUILD:-${TMPDIR:-/tmp}/vcport-sanitized}"
mkdir -p "$WORK"

# leak_report.sh keeps these if already set.
if [ "$(uname -s)" = "Darwin" ]; then
	LEAKS=0
else
	LEAKS=1
fi
export ASAN_OPTIONS="${ASAN_OPTIONS:-halt_on_error=1:abort_on_error=1:detect_leaks=$LEAKS:detect_stack_use_after_return=1:check_initialization_order=1:strict_string_checks=1:print_stats=0}"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}"
export VC_ASAN=1
export VC_LEAK_DIR="${VC_LEAK_DIR:-$WORK/logs}"

CMAKE_TESTS="vc_crypto_safety_test vc_volume_test vc_lifecycle_test vc_otg_usb_test vc_header_commit_test vc_header_matrix_test vc_fs_faults_test vc_security_test vc_hostile_meta_test vc_memtag_test"
ONLY="${1:-}"

cmake -S "$SHARED" -B "$WORK/cmake" -DVC_SRC="$SRC" \
	-DCMAKE_BUILD_TYPE=RelWithDebInfo \
	-DCMAKE_C_FLAGS="$SAN" -DCMAKE_CXX_FLAGS="$SAN" \
	-DCMAKE_EXE_LINKER_FLAGS="$SAN"

JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"
failed=""
for t in $CMAKE_TESTS; do
	if [ -n "$ONLY" ] && [ "$ONLY" != "$t" ]; then
		continue
	fi
	cmake --build "$WORK/cmake" --target "$t" -j "$JOBS"
	echo "::group::$t"
	if "$SHARED/leak_report.sh" "$WORK/cmake/$t"; then
		echo "::endgroup::"
		echo "PASS  $t"
	else
		echo "::endgroup::"
		echo "FAIL  $t"
		failed="$failed $t"
	fi
done

if [ -z "$ONLY" ] || [ "$ONLY" = "wrap" ]; then
	echo "::group::wrap"
	if VC_SANITIZE="$SAN" VC_WRAP_OBJ="$WORK/wrap" "$SHARED/run_wrap_test.sh"; then
		echo "::endgroup::"
		echo "PASS  wrap"
	else
		echo "::endgroup::"
		echo "FAIL  wrap"
		failed="$failed wrap"
	fi
fi

if [ -z "$ONLY" ] || [ "$ONLY" = "crypto_safety_script" ]; then
	echo "::group::crypto_safety_script"
	if VC_SANITIZE="$SAN" VC_CRYPTO_OBJ="$WORK/crypto" "$SHARED/run_crypto_safety_test.sh"; then
		echo "::endgroup::"
		echo "PASS  crypto_safety_script"
	else
		echo "::endgroup::"
		echo "FAIL  crypto_safety_script"
		failed="$failed crypto_safety_script"
	fi
fi

if [ -z "$ONLY" ] || [ "$ONLY" = "oracle" ]; then
	cmake --build "$WORK/cmake" --target vc_oracle_peer -j "$JOBS"
	echo "::group::oracle"
	if VC_PEER="$WORK/cmake/vc_oracle_peer" "$SHARED/run_oracle_test.sh"; then
		echo "::endgroup::"
		echo "PASS  oracle"
	else
		echo "::endgroup::"
		echo "FAIL  oracle"
		failed="$failed oracle"
	fi
fi

if [ -n "$failed" ]; then
	echo "Sanitized native tests failed:$failed" >&2
	echo "Logs: $VC_LEAK_DIR" >&2
	exit 1
fi
echo "All sanitized native tests passed."
