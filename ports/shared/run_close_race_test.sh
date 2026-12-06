#!/bin/sh
# Host simulation: panic / screen lock / idle close while a copy, export,
# or wipe is still running on another thread. Pass asan or tsan as $1 to
# build the library and test with that sanitizer.
set -e
SHARED="$(cd "$(dirname "$0")" && pwd)"
if [ -d "$SHARED/../../src/Volume" ]; then
	SRC="$(cd "$SHARED/../../src" && pwd)"
elif [ -n "$VC_SRC" ]; then
	SRC="$VC_SRC"
else
	echo "Clone ShivamPingaleDev/Veracrypt_port, or set VC_SRC." >&2
	exit 1
fi

MODE="${1:-plain}"
case "$MODE" in
	plain) FLAGS="" ;;
	asan) FLAGS="-DVC_ENABLE_ASAN=ON" ;;
	tsan) FLAGS="-DVC_ENABLE_TSAN=ON" ;;
	*) echo "usage: $0 [plain|asan|tsan]" >&2; exit 2 ;;
esac
BUILD="${VC_RACE_BUILD:-${TMPDIR:-/tmp}/vcport-race-build-$MODE}"
cmake -S "$SHARED" -B "$BUILD" -DVC_SRC="$SRC" -DCMAKE_BUILD_TYPE=RelWithDebInfo $FLAGS
cmake --build "$BUILD" --target vc_close_race_test
"$BUILD/vc_close_race_test"
