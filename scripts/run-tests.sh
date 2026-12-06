#!/usr/bin/env bash
# Run the test suite built by ./scripts/tests.sh.
#
# Any extra arguments are passed straight to ctest, so a single test is
#   ./scripts/run-tests.sh -R unit-toolpath
# and the whole suite with its output is the default.
#
# Only the tests that were configured are run: the firmware-backed pair is
# built just with TESTS_GRBLHAL=ON ./scripts/tests.sh, and is best run on its
# own, since one grblHAL instance is shared between them:
#   ./scripts/run-tests.sh -L grblhal -j1
#
# QT_QPA_PLATFORM=offscreen is exported because some tests lay text out and
# therefore need a font database but no screen.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

TESTS_BUILD_DIR="${TESTS_BUILD_DIR:-$ROOT_DIR/build/tests}"

if [ ! -f "$TESTS_BUILD_DIR/CTestTestfile.cmake" ]; then
    echo "No test build in $TESTS_BUILD_DIR -- run ./scripts/tests.sh first." >&2
    exit 1
fi

export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-offscreen}"

ctest --test-dir "$TESTS_BUILD_DIR" --output-on-failure -j"$(nproc)" "$@"
