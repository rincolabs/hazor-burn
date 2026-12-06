#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

# shellcheck source=build/common.sh
source "$ROOT_DIR/scripts/build/common.sh"

TARGET="linux-x86_64"
CONFIG="Debug"
JOBS="${JOBS:-$(nproc)}"
DO_PREPARE=0
DO_CLEAN=0
DO_BUILD=1
DO_VERIFY=1
MIGRATE_ONLY=0
PACKAGE_FORMAT="none"
ALL_TARGETS=0

usage() {
    cat <<'EOF'
Usage: ./scripts/build.sh [options]

With no options, builds the Hazor Burn executable for the host (linux-x86_64,
Debug, no packaging) -- the developer build. Release and distributable
packages are opt-in: pass --config Release and/or --package.

Options:
  --target TARGET       linux-x86_64, windows-x86_64, macos-x86_64,
                        or macos-arm64
  --config CONFIG       Debug or Release (default: Debug)
  --prepare             prepare/reuse pinned third-party dependencies first
  --migrate-only        link valid legacy Linux dependencies into the new layout
  --package FORMAT      appimage, zip, bundle, all, or none
  --build-only          build the Hazor Burn executable without packaging
  --clean               remove this target/configuration's build artifacts first
  --verify-only         inspect an existing build/package without compiling
  --no-verify           skip post-build artifact checks
  --jobs N              maximum parallel build jobs
  --all                  run every configured target in sequence and summarize
  --help                 show this help

Examples:
  ./scripts/build.sh                     # developer build (Debug, no package)
  ./scripts/build.sh --target linux-x86_64 --prepare
  ./scripts/build.sh --target linux-x86_64 --config Release --package appimage
  ./scripts/build.sh --target windows-x86_64 --config Release --prepare --package zip
  OSXCROSS_TARGET_DIR=/opt/osxcross/target ./scripts/build.sh --target macos-arm64 --prepare
EOF
}

while [[ "$#" -gt 0 ]]; do
    case "$1" in
        --target)
            [[ "$#" -ge 2 ]] || die "--target requires a value"
            TARGET="$2"
            shift 2
            ;;
        --config)
            [[ "$#" -ge 2 ]] || die "--config requires a value"
            CONFIG="$2"
            shift 2
            ;;
        --prepare)
            DO_PREPARE=1
            shift
            ;;
        --migrate-only)
            DO_PREPARE=1
            DO_BUILD=0
            DO_VERIFY=0
            MIGRATE_ONLY=1
            shift
            ;;
        --package)
            [[ "$#" -ge 2 ]] || die "--package requires a format"
            PACKAGE_FORMAT="$2"
            shift 2
            ;;
        --build-only)
            PACKAGE_FORMAT="none"
            shift
            ;;
        --clean)
            DO_CLEAN=1
            shift
            ;;
        --verify-only)
            DO_BUILD=0
            DO_VERIFY=1
            shift
            ;;
        --no-verify)
            DO_VERIFY=0
            shift
            ;;
        --jobs)
            [[ "$#" -ge 2 ]] || die "--jobs requires a value"
            JOBS="$2"
            shift 2
            ;;
        --all)
            ALL_TARGETS=1
            shift
            ;;
        --help|-h)
            usage
            exit 0
            ;;
        *)
            die "unknown option: $1"
            ;;
    esac
done

[[ "$CONFIG" == "Debug" || "$CONFIG" == "Release" ]] \
    || die "--config must be Debug or Release"
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || die "--jobs must be a positive integer"

run_all_targets() {
    local -a targets=(linux-x86_64 windows-x86_64 macos-x86_64 macos-arm64)
    local -a command
    local current status=0
    for current in "${targets[@]}"; do
        command=("$0" --target "$current" --config "$CONFIG" --jobs "$JOBS")
        [[ "$DO_PREPARE" == "1" ]] && command+=(--prepare)
        [[ "$DO_CLEAN" == "1" ]] && command+=(--clean)
        [[ "$DO_BUILD" == "0" ]] && command+=(--verify-only)
        [[ "$DO_VERIFY" == "0" ]] && command+=(--no-verify)
        [[ "$PACKAGE_FORMAT" != "none" ]] && command+=(--package "$PACKAGE_FORMAT")
        log "all-targets: starting $current"
        if "${command[@]}"; then
            log "all-targets: $current complete"
        else
            log "all-targets: $current blocked or failed"
            status=1
        fi
    done
    return "$status"
}

if [[ "$ALL_TARGETS" == "1" ]]; then
    run_all_targets
    exit $?
fi


configure_target
export JOBS MIGRATE_ONLY

if [[ "$DO_CLEAN" == "1" ]]; then
    [[ -e "$BUILD_DIR" ]] && safe_remove_tree "$BUILD_DIR" "$ROOT_DIR"
    [[ -e "$DIST_DIR" ]] && safe_remove_tree "$DIST_DIR" "$ROOT_DIR"
    [[ -e "$ARTIFACT_DIR" ]] && safe_remove_tree "$ARTIFACT_DIR" "$ROOT_DIR"
    log "cleaned build/package outputs for $TARGET ($CONFIG); dependencies were preserved"
fi

if [[ "$DO_PREPARE" == "1" ]]; then
    # shellcheck source=build/prepare.sh
    source "$ROOT_DIR/scripts/build/prepare.sh"
fi

if [[ "$DO_BUILD" == "1" ]]; then
    require_command cmake
    require_command ninja
    require_dir "$QT_TARGET_DIR" "target Qt"
    require_dir "$OPENCV_PREFIX" "target OpenCV"
    require_dir "$ZLIB_PREFIX" "target zlib"
    require_dir "$RMLUI_PREFIX" "target RmlUi"
    require_dir "$QT_HOST_DIR" "host Qt tools"
    validate_cross_toolchain

    OPENCV_DIR="$(find_opencv_dir)" || die "OpenCVConfig.cmake not found under $OPENCV_PREFIX"
    ZLIB_LIBRARY="$(find_zlib_library)" || die "zlib library not found under $ZLIB_PREFIX/lib"
    mkdir -p "$BUILD_DIR"
    # Keep ccache's temporary files inside the writable build tree. Some
    # sandboxed developer environments expose XDG_RUNTIME_DIR read-only.
    export CCACHE_DIR="$BUILD_DIR/.ccache"
    export CCACHE_TEMPDIR="$BUILD_DIR/.ccache-tmp"
    mkdir -p "$CCACHE_DIR" "$CCACHE_TEMPDIR"
    cmake_args=(
        -S "$ROOT_DIR"
        -B "$BUILD_DIR"
        -G Ninja
        "-DCMAKE_BUILD_TYPE=$CONFIG"
        "-DCMAKE_TOOLCHAIN_FILE=$TOOLCHAIN_FILE"
        "-DCMAKE_PREFIX_PATH=$QT_TARGET_DIR;$OPENCV_PREFIX;$ZLIB_PREFIX"
        "-DQt6_DIR=$QT_TARGET_DIR/lib/cmake/Qt6"
        "-DQT_HOST_PATH=$QT_HOST_DIR"
        "-DOpenCV_DIR=$OPENCV_DIR"
        "-DZLIB_ROOT=$ZLIB_PREFIX"
        "-DZLIB_INCLUDE_DIR=$ZLIB_PREFIX/include"
        "-DZLIB_LIBRARY=$ZLIB_LIBRARY"
        "-DRMLUI_PREFIX=$RMLUI_PREFIX"
        # Optional (see CMakeLists.txt): an absent prefix configures cleanly
        # with PDF/AI import switched off rather than failing the build.
        "-DPDFIUM_PREFIX=$PDFIUM_PREFIX"
        "-DHAZOR_DEPENDENCY_ROOT=$TARGET_ROOT"
        -DHAZOR_STRICT_DEPENDENCIES=ON
        -DHAZOR_DEVELOPMENT_PATHS=OFF
        # Keep this machine's paths out of the shipped binary: Q_ASSERT/CV_Assert
        # and friends bake __FILE__ in, which the package verification rejects.
        "-DCMAKE_C_FLAGS=-ffile-prefix-map=$ROOT_DIR=."
        "-DCMAKE_CXX_FLAGS=-ffile-prefix-map=$ROOT_DIR=."
    )
    if command -v ccache >/dev/null 2>&1; then
        cmake_args+=(
            -DCMAKE_C_COMPILER_LAUNCHER=ccache
            -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
        )
    fi
    if [[ "$TARGET" == "windows-x86_64" ]]; then
        # No system Freetype exists for the mingw cross toolchain; reuse Qt's
        # own bundled copy instead of vendoring a second Freetype, the same
        # way docs/BUILD.md's RmlUi Windows cross-compile does. That archive
        # was itself built against Qt's bundled libpng (for embedded-bitmap
        # glyphs), which has to be named explicitly for the same reason.
        cmake_args+=(
            "-DFREETYPE_INCLUDE_DIR_ft2build=$QT_TARGET_DIR/include/QtFreetype"
            "-DFREETYPE_INCLUDE_DIR_freetype2=$QT_TARGET_DIR/include/QtFreetype"
            "-DFREETYPE_LIBRARY=$QT_TARGET_DIR/lib/libQt6BundledFreetype.a"
            "-DFREETYPE_EXTRA_LIBRARIES=$QT_TARGET_DIR/lib/libQt6BundledLibpng.a"
        )
    fi

    log "target: $TARGET ($TARGET_ARCH)"
    log "configuration: $CONFIG"
    log "build dir: $BUILD_DIR"
    log "target prefix: $TARGET_ROOT"
    log "Qt target: $QT_TARGET_DIR"
    log "Qt host tools: $QT_HOST_DIR"
    log "OpenCV: $OPENCV_DIR"
    log "zlib: $ZLIB_LIBRARY"
    HAZOR_TARGET_ROOT="$TARGET_ROOT" HAZOR_TARGET_ARCH="$TARGET_ARCH" \
        cmake "${cmake_args[@]}"
    cmake --build "$BUILD_DIR" --parallel "$JOBS" --target Hazor
fi

if [[ "$PACKAGE_FORMAT" != "none" ]]; then
    # shellcheck source=build/package.sh
    source "$ROOT_DIR/scripts/build/package.sh"
fi

if [[ "$DO_VERIFY" == "1" ]]; then
    # shellcheck source=build/verify.sh
    source "$ROOT_DIR/scripts/build/verify.sh"
fi
