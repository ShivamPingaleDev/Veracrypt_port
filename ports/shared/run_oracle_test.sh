#!/bin/sh
# Cross-implementation check: volumes and wraps written by this library must
# open in an independent implementation (vc_oracle.py: OpenSSL through the
# Python `cryptography` package, hashlib), and the other way round.
#
#   ports/shared/run_oracle_test.sh            # build the peer, run all
#   VC_PEER=/path/vc_oracle_peer ports/shared/run_oracle_test.sh
#
# Needs python3 with cryptography >= 44 (Argon2id). Missing it is a failure,
# not a skip: a test that silently does not run proves nothing.
set -e
SHARED="$(cd "$(dirname "$0")" && pwd)"
PY="${PYTHON:-python3}"
if ! "$PY" -I -c "import cryptography.hazmat.primitives.kdf.argon2" 2>/dev/null; then
	echo "python3 'cryptography' >= 44 is missing: pip install 'cryptography>=44'" >&2
	exit 1
fi
if [ -z "$VC_PEER" ]; then
	if [ -d "$SHARED/../../src/Volume" ]; then
		SRC="$(cd "$SHARED/../../src" && pwd)"
	elif [ -n "$VC_SRC" ]; then
		SRC="$VC_SRC"
	else
		echo "Run from Veracrypt_port, or set VC_SRC." >&2
		exit 1
	fi
	WORK="${VC_ORACLE_BUILD:-${TMPDIR:-/tmp}/vcport-oracle}"
	cmake -S "$SHARED" -B "$WORK" -DVC_SRC="$SRC" -DCMAKE_BUILD_TYPE=RelWithDebInfo >/dev/null
	cmake --build "$WORK" --target vc_oracle_peer -j "$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"
	VC_PEER="$WORK/vc_oracle_peer"
fi
export VC_PEER
cd "$SHARED"
"$PY" -I vc_oracle.py selftest
# -I keeps the user's site-packages and cwd out of the import path; the
# test imports vc_oracle from this folder explicitly.
"$PY" -c "import sys; sys.path.insert(0, '$SHARED'); import unittest, test_oracle; \
r = unittest.TextTestRunner(verbosity=2).run(unittest.defaultTestLoader.loadTestsFromModule(test_oracle)); \
sys.exit(0 if r.wasSuccessful() and r.testsRun > 0 and not r.skipped else 1)"
