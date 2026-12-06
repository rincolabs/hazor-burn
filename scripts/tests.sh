#!/usr/bin/env bash
# Configure and build the test suite (tests/CMakeLists.txt).
#
# A project of its own, not part of ./scripts/build.sh: it compiles only the
# src/ sources each test needs and reuses the third-party libraries already
# built under 3rdparty/targets (it never builds or downloads them). Run
# ./scripts/build.sh at least once first.
#
# Then run the tests with ./scripts/run-tests.sh.
#
# Builds the pure suite only. The two tests that drive the real grblHAL
# firmware (unit-offline-simulation, unit-safety-oracle) share one firmware
# instance and have hung parallel runs, so they are opt-in:
#
#   TESTS_GRBLHAL=ON ./scripts/tests.sh
#   ./scripts/run-tests.sh -L grblhal -j1
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

TESTS_BUILD_DIR="${TESTS_BUILD_DIR:-$ROOT_DIR/build/tests}"
TESTS_CONFIG="${TESTS_CONFIG:-Debug}"
TESTS_GRBLHAL="${TESTS_GRBLHAL:-OFF}"

generator=()
if command -v ninja >/dev/null 2>&1; then
    generator=(-G Ninja)
fi

cmake -S "$ROOT_DIR/tests" -B "$TESTS_BUILD_DIR" \
    "${generator[@]}" \
    -DCMAKE_BUILD_TYPE="$TESTS_CONFIG" \
    -DHAZOR_TESTS_GRBLHAL="$TESTS_GRBLHAL"

cmake --build "$TESTS_BUILD_DIR" -j"$(nproc)"

echo "✔ Tests built in $TESTS_BUILD_DIR"
