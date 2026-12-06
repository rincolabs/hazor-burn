#!/usr/bin/env bash

# Single source of truth for local dependency provisioning. Keep versions aligned
# with the existing GitHub workflows unless a target has a documented exception.
readonly HAZOR_QT_VERSION="6.8.3"
readonly HAZOR_AQT_VERSION="3.3.0"
readonly HAZOR_OPENCV_VERSION="4.5.4"
readonly HAZOR_OPENCV_COMMIT="4223495e6cd67011f86b8ecd9be1fa105018f3b1"
readonly HAZOR_ZLIB_VERSION="1.3.2"
readonly HAZOR_ZLIB_COMMIT="da607da739fa6047df13e66a2af6b8bec7c2a498"
# RmlUi integration test (docs/BUILD.md): prebuilt RmlCore, prepared manually
# the same way Qt/OpenCV/zlib are rather than through --prepare -- see that
# section for the exact cmake invocation. Only the version string lives here,
# to keep the default RMLUI_PREFIX path below in sync with what was built.
readonly HAZOR_RMLUI_VERSION="6.1"
readonly HAZOR_MATERIAL_ICONS_VERSION="3.0.1"
# PDFium, consumed as a PREBUILT shared library for reading .pdf/.ai vector
# geometry (src/io/import/PdfVectorImportAdapter.cpp). Prebuilt rather than
# built from source because upstream builds only through GN/depot_tools; the
# non-V8 variant, because a cut file has no business running JavaScript.
# Prepared manually into the per-target cache the same way Qt/OpenCV/zlib
# are -- see docs/BUILD.md "PDFium (PDF/AI import)".
readonly HAZOR_PDFIUM_VERSION="160.0.8179.0"
readonly HAZOR_PDFIUM_BUILD="8179"
readonly HAZOR_OSXCROSS_COMMIT="27d21e4977c9751d01199c7a226a6faf494c3dd9"

# grblHAL firmware consumed as SOURCE by the embedded simulator
# (src/machine/simulator/). Both commits are the pair the simulator's HAL layer
# was written against -- the Simulator repository moves in lockstep with core
# ("Updated for core change" commits), so these two are bumped together and
# never independently. Fetched by scripts/build/fetch-grblhal.sh.
readonly HAZOR_GRBLHAL_CORE_COMMIT="ffbb587ad527ca7caef2c2ec219a4f755dbd348e"
readonly HAZOR_GRBLHAL_SDCARD_COMMIT="25fc177a10a3adf0257412d61550e1ef43695f1d"

readonly HAZOR_OPENCV_GIT_URL="https://github.com/opencv/opencv.git"
readonly HAZOR_ZLIB_GIT_URL="https://github.com/madler/zlib.git"
readonly HAZOR_OSXCROSS_GIT_URL="https://github.com/tpoechtrager/osxcross.git"
readonly HAZOR_GRBLHAL_CORE_GIT_URL="https://github.com/grblHAL/core.git"
readonly HAZOR_GRBLHAL_SDCARD_GIT_URL="https://github.com/grblHAL/Plugin_SD_card.git"

# Linux-hosted MinGW-w64 cross toolchain, built from source because Ubuntu
# 22.04 only packages GCC 10 — whose libstdc++ ABI cannot consume Qt's
# win64_mingw libraries — and the 24.04 packages need a newer glibc than this
# host provides. The configuration mirrors the toolchain Qt published for its
# own Windows binaries (download.qt.io/development_releases/prebuilt/mingw_64
# ships MinGW-w64-x86_64-13.1.0-release-posix-seh-msvcrt-rt_v11-rev1):
# GCC 13.1.0, posix threads, SEH exceptions, MSVCRT runtime, mingw-w64 rt v11.
readonly HAZOR_MINGW_GCC_VERSION="13.1.0"
readonly HAZOR_MINGW_BINUTILS_VERSION="2.41"
readonly HAZOR_MINGW_W64_VERSION="11.0.1"
readonly HAZOR_MINGW_CRT="msvcrt"
readonly HAZOR_MINGW_TRIPLE="x86_64-w64-mingw32"

readonly HAZOR_MINGW_BINUTILS_ARCHIVE="binutils-${HAZOR_MINGW_BINUTILS_VERSION}.tar.xz"
readonly HAZOR_MINGW_BINUTILS_URL="https://ftp.gnu.org/gnu/binutils/${HAZOR_MINGW_BINUTILS_ARCHIVE}"
readonly HAZOR_MINGW_BINUTILS_SHA256="ae9a5789e23459e59606e6714723f2d3ffc31c03174191ef0d015bdf06007450"

readonly HAZOR_MINGW_GCC_ARCHIVE="gcc-${HAZOR_MINGW_GCC_VERSION}.tar.xz"
readonly HAZOR_MINGW_GCC_URL="https://ftp.gnu.org/gnu/gcc/gcc-${HAZOR_MINGW_GCC_VERSION}/${HAZOR_MINGW_GCC_ARCHIVE}"
# GPG-verified against the GCC release signature (Jakub Jelinek, 6C35B99309B5FA62).
readonly HAZOR_MINGW_GCC_SHA256="61d684f0aa5e76ac6585ad8898a2427aade8979ed5e7f85492286c4dfc13ee86"

readonly HAZOR_MINGW_W64_ARCHIVE="mingw-w64-v${HAZOR_MINGW_W64_VERSION}.tar.bz2"
readonly HAZOR_MINGW_W64_URL="https://downloads.sourceforge.net/project/mingw-w64/mingw-w64/mingw-w64-release/${HAZOR_MINGW_W64_ARCHIVE}"
readonly HAZOR_MINGW_W64_SHA256="3f66bce069ee8bed7439a1a13da7cb91a5e67ea6170f21317ac7f5794625ee10"

readonly HAZOR_MATERIAL_ICONS_ARCHIVE="material-design-icons-${HAZOR_MATERIAL_ICONS_VERSION}.zip"
readonly HAZOR_MATERIAL_ICONS_URL="https://github.com/google/material-design-icons/releases/download/${HAZOR_MATERIAL_ICONS_VERSION}/${HAZOR_MATERIAL_ICONS_ARCHIVE}"
readonly HAZOR_MATERIAL_ICONS_SHA256="722e3b09121b82a3746f3da2ecd3a2db8d7d24153b8433324315695a45f06a90"

readonly HAZOR_PDFIUM_RELEASE_URL="https://github.com/bblanchon/pdfium-binaries/releases/download/chromium/${HAZOR_PDFIUM_BUILD}"
readonly HAZOR_PDFIUM_LINUX_ARCHIVE="pdfium-linux-x64.tgz"
readonly HAZOR_PDFIUM_LINUX_URL="${HAZOR_PDFIUM_RELEASE_URL}/${HAZOR_PDFIUM_LINUX_ARCHIVE}"
readonly HAZOR_PDFIUM_LINUX_SHA256="b4766a6bf2856efbcc6c3cc7d6ae9022bdc6bb36ddc1acdd92d1f1873f773f4b"
readonly HAZOR_PDFIUM_WINDOWS_ARCHIVE="pdfium-win-x64.tgz"
readonly HAZOR_PDFIUM_WINDOWS_URL="${HAZOR_PDFIUM_RELEASE_URL}/${HAZOR_PDFIUM_WINDOWS_ARCHIVE}"
readonly HAZOR_PDFIUM_WINDOWS_SHA256="836a77c9053f624839c66010cddea7b675628a36b8831d2330178bb169d241b6"

# Pinned replacements for the workflows' floating AppImage tool URLs.
readonly HAZOR_LINUXDEPLOY_VERSION="1-alpha-20251107-1"
readonly HAZOR_LINUXDEPLOY_URL="https://github.com/linuxdeploy/linuxdeploy/releases/download/${HAZOR_LINUXDEPLOY_VERSION}/linuxdeploy-x86_64.AppImage"
readonly HAZOR_LINUXDEPLOY_SHA256="c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d"
readonly HAZOR_LINUXDEPLOY_QT_VERSION="1-alpha-20240109-1"
readonly HAZOR_LINUXDEPLOY_QT_URL="https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/${HAZOR_LINUXDEPLOY_QT_VERSION}/linuxdeploy-plugin-qt-x86_64.AppImage"
readonly HAZOR_LINUXDEPLOY_QT_SHA256="f53349093d333a6558c560844c1a0f64a3b6bd077bf02740af3ad3dbb8827433"
readonly HAZOR_APPIMAGETOOL_VERSION="1.9.1"
readonly HAZOR_APPIMAGETOOL_URL="https://github.com/AppImage/appimagetool/releases/download/${HAZOR_APPIMAGETOOL_VERSION}/appimagetool-x86_64.AppImage"
readonly HAZOR_APPIMAGETOOL_SHA256="ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0"
readonly HAZOR_APPIMAGE_RUNTIME_URL="https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-x86_64"
readonly HAZOR_APPIMAGE_RUNTIME_SHA256="617aa77314d57c8b8e4fae9c3f0b35af7b30d5529cb69e98f64f92510ed98a46"
