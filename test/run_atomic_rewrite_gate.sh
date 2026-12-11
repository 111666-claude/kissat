#!/bin/sh
#
# Reproducible acceptance runner for the atomic DIMACS rewrite
# (`kissat -o <target>`).
#
#   test/run_atomic_rewrite_gate.sh [args passed to atomic_rewrite_check.py]
#
# It configures and builds the default kissat/tissat binaries if they are
# missing, runs the in-process atomic-writer unit tests, and then executes
# the end-to-end lifecycle gate (success / readback / cancellation /
# unwritable target / concurrent readers / retry).
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
cd "$ROOT"

if [ ! -f makefile ] || [ ! -f build/makefile ]; then
  echo "==> configuring kissat"
  ./configure
fi

echo "==> building kissat and tissat"
make -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)" kissat tissat

echo "==> running C unit tests (file + atomic writer)"
./build/tissat -s atomic file

echo "==> running end-to-end atomic rewrite gate"
python3 "$SCRIPT_DIR/atomic_rewrite_check.py" "$@"
