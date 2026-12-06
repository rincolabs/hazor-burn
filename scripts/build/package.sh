#!/usr/bin/env bash
set -euo pipefail

find_hazor_binary() {
    local name="HazorBurn"
    target_is_windows && name="HazorBurn.exe"
    if target_is_macos && [[ -f "$BUILD_DIR/HazorBurn.app/Contents/MacOS/HazorBurn" ]]; then
        printf '%s\n' "$BUILD_DIR/HazorBurn.app/Contents/MacOS/HazorBurn"
        return
    fi
    if [[ -f "$BUILD_DIR/$name" ]]; then
        printf '%s\n' "$BUILD_DIR/$name"
        return
    fi
    find "$BUILD_DIR" -type f -name "$name" -print -quit
}

reset_package_directory() {
    local path="$1"
    if [[ -e "$path" ]]; then
        safe_remove_tree "$path" "$ROOT_DIR"
    fi
    mkdir -p "$path"
}

write_runtime_notices() {
    local destination="$1"
    mkdir -p "$destination"
    # The application's OWN licence first: this is a GPL-3.0 program, and the
    # terms have to travel with the binary rather than only with the source
    # tree a user may never see.
    if [[ -f "$ROOT_DIR/LICENSE" ]]; then
        cp -f "$ROOT_DIR/LICENSE" "$destination/HAZOR-BURN-LICENSE.txt"
    fi
    # Everything vendored or ported INTO the executable: Clipper2 (BSL-1.0),
    # Lexbor (Apache-2.0), libdxfrw and potrace (GPL-2.0-or-later), RmlUi,
    # MeerK40t and hitherdither (MIT), plus the LaserGRBL tables the builtin
    # preset catalogue is generated from. Unlike Qt/OpenCV/PDFium these ship
    # as no separate file, which is exactly why they are easy to forget --
    # they are inside the one binary being distributed, so by the same
    # reasoning the PDFium branch below spells out, they travel with it. The
    # whole directory is copied rather than a list repeated here: `licenses/`
    # is already one file per origin (AGENTS.md section 4), and a list in a
    # second place would silently omit the next one added.
    if [[ -d "$ROOT_DIR/licenses" ]]; then
        cp -rf "$ROOT_DIR/licenses/." "$destination/"
    fi
    printf '# Qt\n\nVersion: %s\nSource: https://www.qt.io\nLicense: LGPL-3.0 (Qt Open Source)\n' \
        "$HAZOR_QT_VERSION" > "$destination/QT-NOTICE.md"
    printf '# OpenCV\n\nVersion: %s\nSource: https://opencv.org\nLicense: Apache-2.0\n' \
        "$HAZOR_OPENCV_VERSION" > "$destination/OPENCV-NOTICE.md"
    printf '# Material Design Icons\n\nVersion: %s\nSource: https://github.com/google/material-design-icons\nLicense: Apache-2.0\n' \
        "$HAZOR_MATERIAL_ICONS_VERSION" > "$destination/MATERIAL-ICONS-NOTICE.md"
    # Only when this target actually bundles it -- see bundle_pdfium().
    if [[ -f "$PDFIUM_PREFIX/LICENSE" ]]; then
        printf '# PDFium\n\nVersion: %s\nSource: https://github.com/bblanchon/pdfium-binaries\nLicense: BSD-3-Clause\n\nUsed to read vector geometry from PDF and Illustrator files.\nIts own bundled dependencies are listed under PDFIUM-THIRD-PARTY/.\n' \
            "$HAZOR_PDFIUM_VERSION" > "$destination/PDFIUM-NOTICE.md"
        cp -f "$PDFIUM_PREFIX/LICENSE" "$destination/PDFIUM-LICENSE.txt"
        # PDFium statically links freetype, icu, lcms, libjpeg, libpng, zlib,
        # openjpeg, harfbuzz and more, and ships their licence texts. They are
        # inside the binary being distributed, so they travel with it.
        if [[ -d "$PDFIUM_PREFIX/licenses" ]]; then
            mkdir -p "$destination/PDFIUM-THIRD-PARTY"
            cp -rf "$PDFIUM_PREFIX/licenses/." "$destination/PDFIUM-THIRD-PARTY/"
        fi
    fi
    if [[ -f "$ROOT_DIR/src/resources/shapes/LICENSES/material-icons.txt" ]]; then
        cp -f "$ROOT_DIR/src/resources/shapes/LICENSES/material-icons.txt" \
            "$destination/MATERIAL-ICONS-LICENSE.txt"
    elif [[ -f "$ROOT_DIR/src/resources/shapes/material/LICENSE" ]]; then
        # Fallback for a checkout where only the prepared archive copy exists.
        cp -f "$ROOT_DIR/src/resources/shapes/material/LICENSE" \
            "$destination/MATERIAL-ICONS-LICENSE.txt"
    fi
}

# PDF/AI import resolves PDFium at runtime from beside the executable or from
# ../lib (PdfiumLibrary.cpp), so the package only has to put it in one of those
# two places. Absence is a supported state: the format drops out of the import
# filter and everything else works, which is why this warns instead of dying.
bundle_pdfium() {
    local destination="$1" name="$2"
    if [[ ! -f "$PDFIUM_PREFIX/$name" ]]; then
        log "pdfium: $name not found under $PDFIUM_PREFIX; packaging without PDF/AI import"
        return 1
    fi
    mkdir -p "$destination"
    cp -f "$PDFIUM_PREFIX/$name" "$destination/"
    log "pdfium: bundled $(basename "$name")"
}

package_appimage() {
    [[ "$TARGET" == "linux-x86_64" ]] || die "AppImage packaging is available only for linux-x86_64"
    require_command patchelf
    local binary tools appdir meta output
    binary="$(find_hazor_binary)"
    [[ -f "$binary" ]] || die "Hazor Burn binary not found under $BUILD_DIR"
    tools="$HAZOR_HOST_ROOT/appimage"
    require_file "$tools/linuxdeploy-x86_64.AppImage" linuxdeploy
    require_file "$tools/linuxdeploy-plugin-qt-x86_64.AppImage" linuxdeploy-plugin-qt
    require_file "$tools/appimagetool-x86_64.AppImage" appimagetool
    require_file "$tools/runtime-x86_64" "AppImage runtime"
    appdir="$DIST_DIR/AppDir"
    meta="$DIST_DIR/meta"
    reset_package_directory "$DIST_DIR"
    mkdir -p "$appdir" "$meta" "$ARTIFACT_DIR"
    cp -f "$ROOT_DIR/packaging/linux/com.rincolabs.HazorBurn.desktop" "$meta/"
    cp -f "$ROOT_DIR/src/resources/icons/app-icon.png" "$meta/com.rincolabs.HazorBurn.png"
    require_file "$QT_TARGET_DIR/plugins/platformthemes/libqxdgdesktopportal.so" \
        "Qt xdgdesktopportal platform theme plugin"
    mkdir -p "$appdir/usr/plugins/platformthemes"
    cp -f "$QT_TARGET_DIR/plugins/platformthemes/libqxdgdesktopportal.so" \
        "$appdir/usr/plugins/platformthemes/"

    export APPIMAGE_EXTRACT_AND_RUN=1
    export QMAKE="$QT_TARGET_DIR/bin/qmake"
    export EXTRA_QT_PLUGINS="svg"
    export LD_LIBRARY_PATH="$QT_TARGET_DIR/lib:$OPENCV_PREFIX/lib:${LD_LIBRARY_PATH:-}"
    "$tools/linuxdeploy-x86_64.AppImage" \
        --appdir "$appdir" \
        --executable "$binary" \
        --desktop-file "$meta/com.rincolabs.HazorBurn.desktop" \
        --icon-file "$meta/com.rincolabs.HazorBurn.png" \
        --plugin qt

    rm -f "$appdir/usr/plugins/platformthemes/libqgtk3.so" 2>/dev/null || true
    mkdir -p "$appdir/apprun-hooks"
    printf '%s\n' '#!/bin/sh' 'export QT_QPA_PLATFORMTHEME=xdgdesktopportal' \
        > "$appdir/apprun-hooks/qt-platformtheme.sh"
    require_file "$appdir/usr/plugins/platformthemes/libqxdgdesktopportal.so" \
        "packaged Qt xdgdesktopportal plugin"
    find "$appdir/usr/lib" -maxdepth 1 -name 'libQt6DBus.so*' -print -quit | grep -q . \
        || die "libQt6DBus was not bundled for the xdgdesktopportal plugin"

    bundle_pdfium "$appdir/usr/lib" "lib/libpdfium.so" || true

    write_runtime_notices "$appdir/usr/share/licenses/hazor-burn"
    local packaged_binary="$appdir/usr/bin/HazorBurn"
    require_file "$packaged_binary" "packaged Hazor Burn executable"
    patchelf --set-rpath '$ORIGIN/../lib' "$packaged_binary"

    output="$(artifact_path linux-x86_64 AppImage)"
    if [[ -f "$output" ]]; then
        rm -f -- "$output"
    fi
    ARCH=x86_64 "$tools/appimagetool-x86_64.AppImage" \
        --runtime-file "$tools/runtime-x86_64" "$appdir" "$output"
    chmod +x "$output"
    log "AppImage created: $output"
}

copy_mingw_runtime() {
    local destination="$1"
    local compiler="$HAZOR_MINGW_TRIPLE-g++"
    local runtime path sysroot
    sysroot="$("$compiler" -print-sysroot 2>/dev/null || true)"
    for runtime in libstdc++-6.dll libgcc_s_seh-1.dll libwinpthread-1.dll; do
        # -print-file-name searches GCC's library directories and returns the
        # name unchanged when it finds nothing. libstdc++ and libgcc do live
        # there, but the winpthreads DLL is installed under the target's bin/,
        # so that one needs the sysroot sweep below.
        path="$("$compiler" -print-file-name="$runtime")"
        if [[ ! -f "$path" && -n "$sysroot" ]]; then
            path="$(find "$sysroot" -name "$runtime" -print -quit 2>/dev/null || true)"
        fi
        [[ -f "$path" ]] || die "MinGW runtime not found: $runtime"
        cp -f "$path" "$destination/"
    done
}

package_windows_zip() {
    [[ "$TARGET" == "windows-x86_64" ]] || die "Windows ZIP packaging currently supports windows-x86_64 only"
    require_command zip
    local binary
    binary="$(find_hazor_binary)"
    [[ -f "$binary" ]] || die "HazorBurn.exe not found under $BUILD_DIR"
    reset_package_directory "$DIST_DIR"
    mkdir -p "$ARTIFACT_DIR"
    cp -f "$binary" "$DIST_DIR/HazorBurn.exe"

    find "$QT_TARGET_DIR/bin" -maxdepth 1 -type f -name 'Qt6*.dll' -exec cp -f {} "$DIST_DIR/" \;
    local plugin
    for plugin in platforms imageformats iconengines styles; do
        if [[ -d "$QT_TARGET_DIR/plugins/$plugin" ]]; then
            mkdir -p "$DIST_DIR/$plugin"
            find "$QT_TARGET_DIR/plugins/$plugin" -maxdepth 1 -type f -name '*.dll' \
                -exec cp -f {} "$DIST_DIR/$plugin/" \;
        fi
    done
    find "$OPENCV_PREFIX" -type f -name 'libopencv*.dll' -exec cp -f {} "$DIST_DIR/" \;
    find "$DIST_DIR" -maxdepth 1 -name 'libopencv_core*.dll' -print -quit | grep -q . \
        || die "OpenCV DLLs not found under $OPENCV_PREFIX"
    copy_mingw_runtime "$DIST_DIR"
    bundle_pdfium "$DIST_DIR" "bin/pdfium.dll" || true

    write_runtime_notices "$DIST_DIR/licenses"
    require_file "$DIST_DIR/platforms/qwindows.dll" "Qt Windows platform plugin"

    # Debug sections carry the build machine's directory layout — not from
    # Hazor's own sources (-ffile-prefix-map already covers those) but from
    # the libgcc and mingw-w64 CRT objects every PE links, which were compiled
    # when prepare.sh built the cross toolchain. A distribution build has no
    # use for them either way.
    #
    # pdfium.dll is excluded: it is the one PE here not built by this GNU
    # toolchain (upstream builds it with clang targeting MSVC), it already
    # ships stripped, and running GNU strip over a foreign PE risks damaging a
    # binary that nothing in this build could reproduce.
    local binary
    while IFS= read -r -d '' binary; do
        "$HAZOR_MINGW_TRIPLE-strip" --strip-all "$binary" 2>/dev/null || true
    done < <(find "$DIST_DIR" -maxdepth 2 -type f \
        \( -name '*.exe' -o -name '*.dll' \) -not -name 'pdfium.dll' -print0)

    local output
    output="$(artifact_path Windows-x64 zip)"
    if [[ -f "$output" ]]; then
        rm -f -- "$output"
    fi
    (cd "$DIST_DIR" && zip -q -r "$output" .)
    log "Windows ZIP created: $output"
}

find_osxcross_tool() {
    local name="$1"
    local tool=""
    if [[ -x "$OSXCROSS_TARGET_DIR/bin/xcrun" ]]; then
        tool="$(PATH="$OSXCROSS_TARGET_DIR/bin:$PATH" \
            "$OSXCROSS_TARGET_DIR/bin/xcrun" -f "$name" 2>/dev/null || true)"
    fi
    if [[ -z "$tool" || ! -x "$tool" ]]; then
        tool="$(find "$OSXCROSS_TARGET_DIR/bin" -maxdepth 1 \
            \( -type f -o -type l \) -name "*-$name" -print -quit)"
    fi
    [[ -n "$tool" && -x "$tool" ]] || die "OSXCross tool not found: $name"
    printf '%s\n' "$tool"
}

copy_macos_framework() {
    local name="$1"
    local source="$QT_TARGET_DIR/lib/$name.framework"
    [[ -d "$source" ]] || return
    cp -a "$source" "$MACOS_FRAMEWORKS_DIR/"
}

copy_macos_plugins() {
    local plugin
    for plugin in platforms imageformats iconengines styles networkinformation tls; do
        if [[ -d "$QT_TARGET_DIR/plugins/$plugin" ]]; then
            mkdir -p "$MACOS_PLUGINS_DIR/$plugin"
            cp -a "$QT_TARGET_DIR/plugins/$plugin/." "$MACOS_PLUGINS_DIR/$plugin/"
        fi
    done
    require_file "$MACOS_PLUGINS_DIR/platforms/libqcocoa.dylib" \
        "Qt Cocoa platform plugin"
}

patch_macos_binary() {
    local binary="$1"
    local install_name_tool="$2"
    local otool="$3"
    local dependency suffix framework replacement
    while IFS= read -r dependency; do
        [[ -n "$dependency" ]] || continue
        replacement=""
        if [[ "$dependency" == *'.framework/'* ]]; then
            framework="${dependency%%.framework/*}.framework"
            framework="$(basename "$framework")"
            suffix="${dependency#*.framework/}"
            if [[ -d "$MACOS_FRAMEWORKS_DIR/$framework" ]]; then
                replacement="@rpath/$framework/$suffix"
            fi
        elif [[ -f "$MACOS_FRAMEWORKS_DIR/$(basename "$dependency")" ]]; then
            replacement="@rpath/$(basename "$dependency")"
        fi
        if [[ -n "$replacement" && "$replacement" != "$dependency" ]]; then
            "$install_name_tool" -change "$dependency" "$replacement" "$binary"
        fi
    done < <("$otool" -L "$binary" | tail -n +2 | awk '{print $1}')
}

deploy_macos_bundle() {
    local bundle="$1"
    local install_name_tool otool macho framework_name
    install_name_tool="$(find_osxcross_tool install_name_tool)"
    otool="$(find_osxcross_tool otool)"
    MACOS_FRAMEWORKS_DIR="$bundle/Contents/Frameworks"
    MACOS_PLUGINS_DIR="$bundle/Contents/PlugIns"
    export MACOS_FRAMEWORKS_DIR MACOS_PLUGINS_DIR
    mkdir -p "$MACOS_FRAMEWORKS_DIR" "$MACOS_PLUGINS_DIR"

    for framework_name in QtCore QtGui QtWidgets QtOpenGL QtOpenGLWidgets \
        QtNetwork QtConcurrent QtDBus QtSvg; do
        copy_macos_framework "$framework_name"
    done
    copy_macos_plugins

    find "$OPENCV_PREFIX/lib" -maxdepth 1 \
        \( -type f -o -type l \) -name 'libopencv*.dylib*' \
        -exec cp -a {} "$MACOS_FRAMEWORKS_DIR/" \;

    local executable="$bundle/Contents/MacOS/HazorBurn"
    require_file "$executable" "macOS bundle executable"
    if ! "$otool" -l "$executable" | grep -Fq '@executable_path/../Frameworks'; then
        "$install_name_tool" -add_rpath '@executable_path/../Frameworks' "$executable"
    fi

    while IFS= read -r -d '' macho; do
        if file -b "$macho" | grep -Fq 'Mach-O'; then
            patch_macos_binary "$macho" "$install_name_tool" "$otool"
            case "$macho" in
                *.framework/Versions/*/*)
                    framework_name="${macho%%.framework/*}.framework"
                    framework_name="$(basename "$framework_name" .framework)"
                    "$install_name_tool" -id \
                        "@rpath/$framework_name.framework/${macho#*.framework/}" "$macho"
                    ;;
                *.dylib|*.dylib.*)
                    "$install_name_tool" -id "@rpath/$(basename "$macho")" "$macho"
                    ;;
            esac
        fi
    done < <(find "$bundle/Contents/MacOS" "$MACOS_FRAMEWORKS_DIR" \
        "$MACOS_PLUGINS_DIR" -type f -print0)
}

package_macos() {
    target_is_macos || die "macOS packaging requires a macos-* target"
    local bundle="$BUILD_DIR/HazorBurn.app"
    require_dir "$bundle" "cross-compiled HazorBurn.app"
    require_command file
    require_command zip
    validate_cross_toolchain
    reset_package_directory "$DIST_DIR"
    cp -a "$bundle" "$DIST_DIR/HazorBurn.app"
    deploy_macos_bundle "$DIST_DIR/HazorBurn.app"
    write_runtime_notices "$DIST_DIR/HazorBurn.app/Contents/Resources/licenses"
    mkdir -p "$ARTIFACT_DIR"
    local output
    output="$(artifact_path "macOS-$TARGET_ARCH" zip)"
    [[ ! -f "$output" ]] || rm -f -- "$output"
    (cd "$DIST_DIR" && zip -q -r -y "$output" HazorBurn.app)
    log "unsigned macOS $TARGET_ARCH bundle created locally: $output"
    log "codesign, notarization and runtime validation on macOS were not performed"
}

package_target() {
    case "$PACKAGE_FORMAT" in
        appimage) package_appimage ;;
        zip) package_windows_zip ;;
        bundle) package_macos ;;
        all)
            case "$TARGET_OS" in
                linux) package_appimage ;;
                windows) package_windows_zip ;;
                macos) package_macos ;;
            esac
            ;;
        none) return ;;
        *) die "unknown package format '$PACKAGE_FORMAT'" ;;
    esac
}

package_target
