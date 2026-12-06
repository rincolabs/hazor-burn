#!/usr/bin/env bash
set -euo pipefail

# Called by scripts/build.sh after common.sh has configured TARGET.

link_directory() {
    local source="$1"
    local destination="$2"
    [[ -d "$source" ]] || return 1
    mkdir -p "$(dirname "$destination")"
    if [[ -L "$destination" ]]; then
        [[ "$(real_path "$destination")" == "$(real_path "$source")" ]] \
            || die "existing link points at a different dependency: $destination"
    elif [[ -e "$destination" ]]; then
        return 0
    else
        ln -s "$(real_path "$source")" "$destination"
        log "migrated without copying: $destination -> $source"
    fi
}

migrate_legacy_linux() {
    [[ "$TARGET" == "linux-x86_64" ]] || return 0
    link_directory "$ROOT_DIR/3rdparty/Qt/$HAZOR_QT_VERSION/gcc_64" "$QT_HOST_DIR" || true
    link_directory "$ROOT_DIR/3rdparty/Qt/$HAZOR_QT_VERSION/gcc_64" "$QT_TARGET_DIR" || true
}

ensure_aqt() {
    local venv="$HAZOR_HOST_ROOT/aqt/$HAZOR_AQT_VERSION"
    local aqt="$venv/bin/aqt"
    if [[ ! -x "$aqt" ]]; then
        require_command python3
        python3 -m venv "$venv"
        # ensure_aqt is used through command substitution. Keep installer output
        # on stderr so stdout contains exactly the executable path.
        "$venv/bin/python" -m pip install --disable-pip-version-check \
            "aqtinstall==$HAZOR_AQT_VERSION" >&2
    fi
    # aqtinstall reports its banner through the logging module, i.e. on stderr.
    "$aqt" version 2>&1 | grep -F "$HAZOR_AQT_VERSION" >/dev/null \
        || die "aqt version mismatch under $venv"
    printf '%s\n' "$aqt"
}

# Qt 6 ships the code generators in libexec/ on Linux; bin/ only has the
# user-facing tools. Probing bin/moc made a complete host install look missing
# and triggered a redundant ~GB aqt download.
host_qt_tool() {
    local name="$1"
    local candidate
    for candidate in "$QT_HOST_DIR/libexec/$name" "$QT_HOST_DIR/bin/$name"; do
        if [[ -x "$candidate" ]]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    done
    return 1
}

prepare_qt_host() {
    if host_qt_tool moc >/dev/null && [[ -f "$QT_HOST_DIR/lib/cmake/Qt6/Qt6Config.cmake" ]]; then
        return
    fi
    local aqt
    aqt="$(ensure_aqt)"
    mkdir -p "$HAZOR_HOST_ROOT/qt"
    "$aqt" install-qt linux desktop "$HAZOR_QT_VERSION" linux_gcc_64 \
        --outputdir "$HAZOR_HOST_ROOT/qt"
    require_file "$QT_HOST_DIR/lib/cmake/Qt6/Qt6Config.cmake" "host Qt CMake package"
    host_qt_tool moc >/dev/null || die "host Qt has no moc under libexec/ or bin/: $QT_HOST_DIR"
    write_provenance "$QT_HOST_DIR" Qt "$HAZOR_QT_VERSION" \
        "aqt:$HAZOR_AQT_VERSION linux/desktop/linux_gcc_64"
}

# The official macOS package is a universal x86_64 + arm64 build: both macOS
# targets link the same install instead of fetching those archives per
# architecture. Builds stay separate; only the download is shared.
prepare_qt_macos_shared() {
    local aqt="$1"
    if [[ -f "$QT_SHARED_DIR/lib/cmake/Qt6/Qt6Config.cmake" ]]; then
        log "reusing shared macOS Qt install: $QT_SHARED_DIR"
        return
    fi
    "$aqt" install-qt mac desktop "$HAZOR_QT_VERSION" clang_64 \
        --outputdir "$HAZOR_COMMON_ROOT/qt"
    require_file "$QT_SHARED_DIR/lib/cmake/Qt6/Qt6Config.cmake" "shared macOS Qt CMake package"
    write_provenance "$QT_SHARED_DIR" Qt "$HAZOR_QT_VERSION" \
        "aqt:$HAZOR_AQT_VERSION mac/desktop/clang_64 (universal; shared by macos-x86_64 and macos-arm64)"
}

prepare_qt_target() {
    if [[ -f "$QT_TARGET_DIR/lib/cmake/Qt6/Qt6Config.cmake" ]]; then
        return
    fi
    prepare_qt_host
    local aqt
    aqt="$(ensure_aqt)"
    case "$TARGET" in
        linux-x86_64)
            # Host and target share the same ABI on the native Linux target.
            link_directory "$QT_HOST_DIR" "$QT_TARGET_DIR"
            ;;
        windows-x86_64)
            # SerialPort is an addon module for win64_mingw (unlike the Linux
            # desktop install, which bundles it) -- the GRBL backend's serial
            # transport needs Qt6::SerialPort, so request it explicitly.
            "$aqt" install-qt windows desktop "$HAZOR_QT_VERSION" win64_mingw \
                --outputdir "$TARGET_ROOT/qt" --modules qtserialport
            ;;
        macos-*)
            prepare_qt_macos_shared "$aqt"
            link_directory "$QT_SHARED_DIR" "$QT_TARGET_DIR"
            require_file "$QT_TARGET_DIR/lib/cmake/Qt6/Qt6Config.cmake" "target Qt CMake package"
            # The provenance of the shared install is written once, by the
            # install itself, and must not be rewritten per target.
            return
            ;;
    esac
    require_file "$QT_TARGET_DIR/lib/cmake/Qt6/Qt6Config.cmake" "target Qt CMake package"
    write_provenance "$QT_TARGET_DIR" Qt "$HAZOR_QT_VERSION" \
        "aqt:$HAZOR_AQT_VERSION target=$TARGET"
}


# ── MinGW-w64 cross toolchain ────────────────────────────────────────────────
# Built from the pinned sources above because no usable GCC 13 MinGW exists for
# this host: Ubuntu 22.04 packages GCC 10, whose libstdc++ ABI cannot consume
# Qt's win64_mingw libraries, and the Ubuntu 24.04 packages need glibc 2.38.
# The stages are the standard cross-toolchain bootstrap, each one skipped when
# its output is already installed, so an interrupted run resumes.
mingw_toolchain_requirements() {
    local missing=() tool header
    for tool in make flex bison makeinfo; do
        command -v "$tool" >/dev/null 2>&1 || missing+=("$tool")
    done
    # Probe GCC's arithmetic libraries by compiling, the way its own configure
    # does: on Debian/Ubuntu these headers live in the multiarch include dir,
    # so looking them up by path finds nothing.
    for header in gmp.h mpfr.h mpc.h; do
        printf '#include <%s>\nint main(void){return 0;}\n' "$header" \
            | cc -x c -fsyntax-only - >/dev/null 2>&1 || missing+=("$header")
    done
    if (( ${#missing[@]} > 0 )); then
        die "building the MinGW-w64 toolchain needs ${missing[*]}; on Debian/Ubuntu: sudo apt install flex bison texinfo libgmp-dev libmpfr-dev libmpc-dev"
    fi
}

# libstdc++, libwinpthreads and the mingw-w64 CRT bake __FILE__ into their
# assert() strings, and every Windows binary links them — so without this the
# build machine's directory layout ends up inside each shipped .exe/.dll, which
# verify_no_local_paths() reports and no amount of stripping removes (the
# strings live in .rdata, not in debug sections). The *_FOR_TARGET variants are
# the ones that reach the runtime libraries; plain CFLAGS would only affect the
# build-host tools.
#
# -g -O2 is not decoration: autoconf substitutes that pair only when CFLAGS is
# unset in the environment, so assigning CFLAGS here to the prefix map alone
# silently drops the optimisation level and builds the CRT and winpthreads at
# -O0.
mingw_target_cflags() {
    printf '%s' "-g -O2 -ffile-prefix-map=$ROOT_DIR=."
}

mingw_configure_and_make() {
    local stage="$1" build="$2" configure="$3"
    shift 3
    local map
    map="$(mingw_target_cflags)"
    mkdir -p "$build"
    log "MinGW toolchain: configuring $stage"
    ( cd "$build" && PATH="$MINGW_TOOLCHAIN_DIR/bin:$PATH" \
        CFLAGS_FOR_TARGET="$map" CXXFLAGS_FOR_TARGET="$map" \
        CFLAGS="$map" CXXFLAGS="$map" \
        "$configure" "$@" )
    log "MinGW toolchain: building $stage"
    ( cd "$build" && PATH="$MINGW_TOOLCHAIN_DIR/bin:$PATH" make -j"$JOBS" )
    ( cd "$build" && PATH="$MINGW_TOOLCHAIN_DIR/bin:$PATH" make install )
}

prepare_mingw_toolchain() {
    [[ "$TARGET" == "windows-x86_64" ]] || return 0
    local tc="$MINGW_TOOLCHAIN_DIR"
    local triple="$HAZOR_MINGW_TRIPLE"
    if [[ -f "$tc/$triple/lib/libstdc++.a" && -x "$tc/bin/$triple-g++" ]]; then
        log "reusing the provisioned MinGW-w64 toolchain: $tc"
        return
    fi
    mingw_toolchain_requirements

    local dl="$HAZOR_DOWNLOAD_DIR/toolchains"
    fetch_checked "$HAZOR_MINGW_BINUTILS_URL" "$dl/$HAZOR_MINGW_BINUTILS_ARCHIVE" "$HAZOR_MINGW_BINUTILS_SHA256"
    fetch_checked "$HAZOR_MINGW_GCC_URL" "$dl/$HAZOR_MINGW_GCC_ARCHIVE" "$HAZOR_MINGW_GCC_SHA256"
    fetch_checked "$HAZOR_MINGW_W64_URL" "$dl/$HAZOR_MINGW_W64_ARCHIVE" "$HAZOR_MINGW_W64_SHA256"

    local build="$THIRD_PARTY_DIR/build-deps/$TARGET/toolchain"
    local src="$build/src"
    local binutils_src="$src/binutils-$HAZOR_MINGW_BINUTILS_VERSION"
    local gcc_src="$src/gcc-$HAZOR_MINGW_GCC_VERSION"
    local mingw_src="$src/mingw-w64-v$HAZOR_MINGW_W64_VERSION"
    mkdir -p "$src" "$tc"
    [[ -d "$binutils_src" ]] || tar -xf "$dl/$HAZOR_MINGW_BINUTILS_ARCHIVE" -C "$src"
    [[ -d "$gcc_src" ]] || tar -xf "$dl/$HAZOR_MINGW_GCC_ARCHIVE" -C "$src"
    [[ -d "$mingw_src" ]] || tar -xf "$dl/$HAZOR_MINGW_W64_ARCHIVE" -C "$src"

    # mingw-w64's configure checks expect <sysroot>/mingw to reach the target
    # tree when the sysroot is the toolchain prefix.
    ln -sfn "$triple" "$tc/mingw"

    if [[ ! -x "$tc/bin/$triple-ld" ]]; then
        mingw_configure_and_make "binutils $HAZOR_MINGW_BINUTILS_VERSION" \
            "$build/binutils" "$binutils_src/configure" \
            --target="$triple" --prefix="$tc" --with-sysroot="$tc" \
            --disable-multilib --disable-nls --disable-werror
    fi

    if [[ ! -f "$tc/$triple/include/windows.h" ]]; then
        mingw_configure_and_make "mingw-w64 headers $HAZOR_MINGW_W64_VERSION" \
            "$build/headers" "$mingw_src/mingw-w64-headers/configure" \
            --host="$triple" --prefix="$tc/$triple" \
            --with-default-msvcrt="$HAZOR_MINGW_CRT"
    fi

    # Stage 1 builds only the compiler: libstdc++ needs the CRT and winpthreads,
    # which do not exist yet.
    #
    # This stage cannot go through mingw_configure_and_make(): it runs configure
    # and make separately so that stage 1 can stop at all-gcc. The target flags
    # therefore have to be repeated here, and they matter more here than
    # anywhere else — libstdc++ is built by stage 2 below, and it is the runtime
    # library that carries the most __FILE__ assert strings into every binary.
    if [[ ! -x "$tc/bin/$triple-gcc" ]]; then
        mkdir -p "$build/gcc"
        log "MinGW toolchain: configuring gcc $HAZOR_MINGW_GCC_VERSION"
        ( cd "$build/gcc" && PATH="$tc/bin:$PATH" \
            CFLAGS_FOR_TARGET="$(mingw_target_cflags)" \
            CXXFLAGS_FOR_TARGET="$(mingw_target_cflags)" \
            "$gcc_src/configure" \
            --target="$triple" --prefix="$tc" --with-sysroot="$tc" \
            --enable-languages=c,c++ --enable-threads=posix \
            --disable-sjlj-exceptions --enable-fully-dynamic-string \
            --enable-libstdcxx-time=yes --enable-lto \
            --disable-multilib --disable-nls --disable-werror )
        log "MinGW toolchain: building gcc stage 1 (compiler only)"
        ( cd "$build/gcc" && PATH="$tc/bin:$PATH" make -j"$JOBS" all-gcc )
        ( cd "$build/gcc" && PATH="$tc/bin:$PATH" make install-gcc )
    fi

    if [[ ! -f "$tc/$triple/lib/libmsvcrt.a" ]]; then
        mingw_configure_and_make "mingw-w64 CRT" \
            "$build/crt" "$mingw_src/mingw-w64-crt/configure" \
            --host="$triple" --prefix="$tc/$triple" \
            --with-default-msvcrt="$HAZOR_MINGW_CRT" \
            --disable-lib32 --enable-lib64
    fi

    if [[ ! -f "$tc/$triple/lib/libwinpthread.a" ]]; then
        mingw_configure_and_make "winpthreads" \
            "$build/winpthreads" "$mingw_src/mingw-w64-libraries/winpthreads/configure" \
            --host="$triple" --prefix="$tc/$triple"
    fi

    # Repeating the flags on the make line is what makes a resumed run correct:
    # configure bakes them into the generated Makefile, so a build directory
    # left behind by an earlier run without them would otherwise rebuild
    # libstdc++ at the stock "-g -O2" and re-embed the local paths.
    log "MinGW toolchain: building gcc stage 2 (libgcc, libstdc++)"
    ( cd "$build/gcc" && PATH="$tc/bin:$PATH" make -j"$JOBS" \
        CFLAGS_FOR_TARGET="$(mingw_target_cflags)" \
        CXXFLAGS_FOR_TARGET="$(mingw_target_cflags)" )
    ( cd "$build/gcc" && PATH="$tc/bin:$PATH" make install )
    require_file "$tc/$triple/lib/libstdc++.a" "cross libstdc++"
    write_provenance "$tc" "MinGW-w64 cross toolchain" \
        "gcc $HAZOR_MINGW_GCC_VERSION / binutils $HAZOR_MINGW_BINUTILS_VERSION / mingw-w64 $HAZOR_MINGW_W64_VERSION" \
        "$HAZOR_MINGW_GCC_URL (posix threads, SEH, $HAZOR_MINGW_CRT)" \
        "$HAZOR_MINGW_GCC_SHA256"
    log "MinGW-w64 toolchain ready: $tc"
}

dependency_cmake_args() {
    local -n output_ref="$1"
    output_ref=(
        -G Ninja
        -DCMAKE_BUILD_TYPE=Release
        -DCMAKE_INSTALL_PREFIX="__PREFIX__"
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON
        # Distributable libraries must not carry this machine's paths: assert
        # macros bake __FILE__ into the binary, and the artifact verification
        # rejects any reference to the local source tree.
        "-DCMAKE_C_FLAGS=-ffile-prefix-map=$ROOT_DIR=."
        "-DCMAKE_CXX_FLAGS=-ffile-prefix-map=$ROOT_DIR=."
    )
    if [[ "$TARGET" != "linux-x86_64" ]]; then
        output_ref+=("-DCMAKE_TOOLCHAIN_FILE=$TOOLCHAIN_FILE")
    fi
}

prepare_zlib() {
    if find_zlib_library >/dev/null 2>&1 && [[ -f "$ZLIB_PREFIX/include/zlib.h" ]]; then
        return
    fi
    validate_cross_toolchain
    local source="$HAZOR_DOWNLOAD_DIR/sources/zlib-$HAZOR_ZLIB_COMMIT"
    local build="$THIRD_PARTY_DIR/build-deps/$TARGET/zlib-$HAZOR_ZLIB_VERSION"
    checkout_pinned_source "$HAZOR_ZLIB_GIT_URL" "$HAZOR_ZLIB_COMMIT" "$source"
    mkdir -p "$build"
    local -a args
    dependency_cmake_args args
    args[3]="-DCMAKE_INSTALL_PREFIX=$ZLIB_PREFIX"
    HAZOR_TARGET_ROOT="$TARGET_ROOT" HAZOR_TARGET_ARCH="$TARGET_ARCH" \
        cmake -S "$source" -B "$build" "${args[@]}" \
            -DZLIB_BUILD_SHARED=OFF \
            -DZLIB_BUILD_EXAMPLES=OFF
    cmake --build "$build" --parallel "$JOBS"
    cmake --install "$build"
    write_provenance "$ZLIB_PREFIX" zlib "$HAZOR_ZLIB_VERSION" \
        "$HAZOR_ZLIB_GIT_URL@$HAZOR_ZLIB_COMMIT"
}

prepare_opencv() {
    if find_opencv_dir >/dev/null 2>&1; then
        return
    fi
    validate_cross_toolchain
    local source="$HAZOR_DOWNLOAD_DIR/sources/opencv-$HAZOR_OPENCV_COMMIT"
    local build="$THIRD_PARTY_DIR/build-deps/$TARGET/opencv-$HAZOR_OPENCV_VERSION"
    checkout_pinned_source "$HAZOR_OPENCV_GIT_URL" "$HAZOR_OPENCV_COMMIT" "$source"
    mkdir -p "$build"
    local -a args
    dependency_cmake_args args
    args[3]="-DCMAKE_INSTALL_PREFIX=$OPENCV_PREFIX"
    # cv::getBuildInformation() embeds the whole configuration dump — compiler
    # command line included — into libopencv_core, which puts this machine's
    # paths in a distributable library. Hazor never calls it, the pinned
    # provenance lives in .hazor-provenance, and OPENCV_SKIP_STATUS_FINALIZATION
    # below leaves this file as the single source of that string.
    #
    # It has to exist before configuring, not after: with status finalization
    # skipped OpenCV never generates it, and modules/core/CMakeLists.txt lists
    # it as a source, so the generate step fails outright without it.
    mkdir -p "$build/modules/core"
    printf '"Hazor Burn local build of OpenCV %s (commit %s)\\n"\n' \
        "$HAZOR_OPENCV_VERSION" "$HAZOR_OPENCV_COMMIT" \
        > "$build/modules/core/version_string.inc"
    HAZOR_TARGET_ROOT="$TARGET_ROOT" HAZOR_TARGET_ARCH="$TARGET_ARCH" \
        cmake -S "$source" -B "$build" "${args[@]}" \
            -DBUILD_LIST=core,imgproc,imgcodecs \
            -DBUILD_SHARED_LIBS=ON \
            -DCMAKE_SKIP_INSTALL_RPATH=ON \
            -DOPENCV_SKIP_STATUS_FINALIZATION=ON \
            -DBUILD_JPEG=ON \
            -DBUILD_PNG=ON \
            -DBUILD_TIFF=ON \
            -DBUILD_WEBP=ON \
            -DBUILD_ZLIB=OFF \
            -DBUILD_TESTS=OFF \
            -DBUILD_PERF_TESTS=OFF \
            -DBUILD_EXAMPLES=OFF \
            -DBUILD_opencv_apps=OFF \
            -DBUILD_JAVA=OFF \
            -DBUILD_opencv_python2=OFF \
            -DBUILD_opencv_python3=OFF \
            -DWITH_OPENEXR=OFF \
            -DWITH_JASPER=OFF \
            -DWITH_OPENJPEG=OFF \
            -DWITH_FFMPEG=OFF \
            -DWITH_GSTREAMER=OFF \
            -DWITH_GTK=OFF \
            -DWITH_QT=OFF \
            -DWITH_1394=OFF \
            -DWITH_V4L=OFF \
            "-DZLIB_ROOT=$ZLIB_PREFIX" \
            "-DZLIB_INCLUDE_DIR=$ZLIB_PREFIX/include" \
            "-DZLIB_LIBRARY=$(find_zlib_library)"
    cmake --build "$build" --parallel "$JOBS"
    cmake --install "$build"
    write_provenance "$OPENCV_PREFIX" OpenCV "$HAZOR_OPENCV_VERSION" \
        "$HAZOR_OPENCV_GIT_URL@$HAZOR_OPENCV_COMMIT"
}

foreign_shape_svgs_present() {
    local base="$ROOT_DIR/src/resources/shapes"
    [[ -d "$base" ]] || return 1
    find "$base" -mindepth 1 -name '*.svg' -not -path "$base/material/*" -print -quit | grep -q .
}

prepare_material_icons() {
    local marker="$ROOT_DIR/src/resources/shapes/.hazor-material-icons-$HAZOR_MATERIAL_ICONS_VERSION"
    [[ -f "$marker" ]] && return

    if foreign_shape_svgs_present; then
        log "shape SVGs that this script did not install are already present under src/resources/shapes"
        log "keeping them: Material Design Icons $HAZOR_MATERIAL_ICONS_VERSION was NOT installed, because both sets would be compiled into the same resource tree"
        log "move those folders out of src/resources/shapes to switch to the pinned set used by the workflows"
        return
    fi

    require_command unzip
    local archive="$HAZOR_DOWNLOAD_DIR/material-icons/$HAZOR_MATERIAL_ICONS_ARCHIVE"
    local destination="$ROOT_DIR/src/resources/shapes/material"
    local temp root production category
    fetch_checked "$HAZOR_MATERIAL_ICONS_URL" "$archive" "$HAZOR_MATERIAL_ICONS_SHA256"
    temp="$(mktemp -d)"
    unzip -q "$archive" -d "$temp"
    root="$(find "$temp" -mindepth 1 -maxdepth 1 -type d -name 'material-design-icons-*' -print -quit)"
    [[ -n "$root" ]] || die "material icon archive has no material-design-icons-* root"

    if [[ -e "$destination" ]]; then
        safe_remove_tree "$destination" "$ROOT_DIR"
    fi
    mkdir -p "$destination"
    while IFS= read -r -d '' production; do
        category="$(basename "$(dirname "$(dirname "$production")")")"
        mkdir -p "$destination/$category"
        find "$production" -maxdepth 1 -type f -name '*.svg' \
            -exec cp -f {} "$destination/$category/" \;
    done < <(find "$root" -type d -path '*/svg/production' -print0)
    find "$destination" -type f -name '*.svg' -print -quit | grep -q . \
        || die "material icon archive did not yield production SVG files"
    # Apache-2.0 license / notice files live at the archive root; the reference
    # workflow copies them next to the icons and packaging looks for them there.
    find "$root" -maxdepth 1 -type f \
        \( -iname 'LICENSE*' -o -iname 'NOTICE*' -o -iname 'README*' \) \
        -exec cp -f {} "$destination/" \;
    safe_remove_tree "$temp" "${TMPDIR:-/tmp}"
    printf 'version=%s\nsource=%s\nsha256=%s\n' \
        "$HAZOR_MATERIAL_ICONS_VERSION" "$HAZOR_MATERIAL_ICONS_URL" \
        "$HAZOR_MATERIAL_ICONS_SHA256" > "$marker"
    log "Material Design Icons $HAZOR_MATERIAL_ICONS_VERSION prepared"
}

prepare_appimage_tools() {
    # "return 0", not a bare "return": a bare one propagates the failed test's
    # status, and under `set -e` that aborts the whole prepare run on every
    # non-Linux target right at the end of a successful provisioning.
    [[ "$TARGET" == "linux-x86_64" ]] || return 0
    local tools="$HAZOR_HOST_ROOT/appimage"
    fetch_checked "$HAZOR_LINUXDEPLOY_URL" "$tools/linuxdeploy-x86_64.AppImage" "$HAZOR_LINUXDEPLOY_SHA256"
    fetch_checked "$HAZOR_LINUXDEPLOY_QT_URL" "$tools/linuxdeploy-plugin-qt-x86_64.AppImage" "$HAZOR_LINUXDEPLOY_QT_SHA256"
    fetch_checked "$HAZOR_APPIMAGETOOL_URL" "$tools/appimagetool-x86_64.AppImage" "$HAZOR_APPIMAGETOOL_SHA256"
    fetch_checked "$HAZOR_APPIMAGE_RUNTIME_URL" "$tools/runtime-x86_64" "$HAZOR_APPIMAGE_RUNTIME_SHA256"
    chmod +x "$tools"/*.AppImage
}

# The grblHAL firmware the embedded simulator compiles into Hazor
# (src/machine/simulator/). Unlike Qt/OpenCV/zlib this is SOURCE, not a
# prebuilt artifact, but it is validated the same way for the same reason:
# preparation never downloads. scripts/build/fetch-grblhal.sh populates it.
validate_grblhal_sources() {
    local root="$THIRD_PARTY_DIR/grblhal"
    local -a missing=()
    local name commit current

    for name in grbl sdcard; do
        if [[ "$name" == "grbl" ]]; then
            commit="$HAZOR_GRBLHAL_CORE_COMMIT"
        else
            commit="$HAZOR_GRBLHAL_SDCARD_COMMIT"
        fi

        if [[ ! -d "$root/$name/.git" ]]; then
            missing+=("$name")
            continue
        fi

        current="$(git -C "$root/$name" rev-parse HEAD)"
        [[ "$current" == "$commit" ]] \
            || die "grblHAL $name is at $current, expected $commit — rerun ./scripts/build/fetch-grblhal.sh"
    done

    [[ "${#missing[@]}" -eq 0 ]] \
        || die "grblHAL sources missing (${missing[*]}) under $root — run ./scripts/build/fetch-grblhal.sh once"
}

# PDF/AI import is the one OPTIONAL dependency, so this reports instead of
# dying: the adapter is compiled out when the headers are missing and the
# format simply does not appear in the import filter. Fetched by
# scripts/build/fetch-pdfium.sh, never by preparation (see that script).
validate_pdfium() {
    case "$TARGET" in
        linux-x86_64)   local runtime="lib/libpdfium.so" ;;
        windows-x86_64) local runtime="bin/pdfium.dll" ;;
        *)
            log "pdfium: not published for $TARGET; PDF/AI import will be disabled"
            return
            ;;
    esac
    if [[ -f "$PDFIUM_PREFIX/include/fpdfview.h" && -f "$PDFIUM_PREFIX/$runtime" ]]; then
        log "pdfium $HAZOR_PDFIUM_VERSION validated for $TARGET"
        return
    fi
    # Headers without the runtime library still build a working adapter -- it
    # just finds nothing to load -- so the two are reported apart.
    [[ -f "$PDFIUM_PREFIX/include/fpdfview.h" ]] \
        || log "pdfium: headers missing under $PDFIUM_PREFIX; PDF/AI import will be compiled out (run ./scripts/build/fetch-pdfium.sh $TARGET)"
    [[ -f "$PDFIUM_PREFIX/$runtime" ]] \
        || log "pdfium: $runtime missing under $PDFIUM_PREFIX; PDF/AI import will build but find no library to load (run ./scripts/build/fetch-pdfium.sh $TARGET)"
}

prepare_dependencies() {
    mkdir -p "$TARGET_ROOT" "$HAZOR_DOWNLOAD_DIR" "$HAZOR_COMMON_ROOT"
    migrate_legacy_linux
    if [[ "${MIGRATE_ONLY:-0}" == "1" ]]; then
        log "legacy dependency migration complete"
        return
    fi
    # Hazor Burn consumes the prebuilt cache copied into 3rdparty. Preparation
    # is validation-only: it must never download or rebuild third-party code.
    validate_cross_toolchain
    require_file "$QT_HOST_DIR/lib/cmake/Qt6/Qt6Config.cmake" "host Qt CMake package"
    host_qt_tool moc >/dev/null || die "host Qt has no moc under libexec/ or bin/: $QT_HOST_DIR"
    require_file "$QT_TARGET_DIR/lib/cmake/Qt6/Qt6Config.cmake" "target Qt CMake package"
    find_zlib_library >/dev/null || die "zlib library not found under $ZLIB_PREFIX"
    [[ -f "$ZLIB_PREFIX/include/zlib.h" ]] || die "zlib headers not found under $ZLIB_PREFIX"
    find_opencv_dir >/dev/null || die "OpenCVConfig.cmake not found under $OPENCV_PREFIX"
    validate_grblhal_sources
    validate_pdfium
    log "prebuilt dependencies validated for $TARGET"
}

prepare_dependencies
