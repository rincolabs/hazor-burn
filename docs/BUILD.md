# Building Hazor Burn

Hazor Burn uses CMake and C++20. Builds must go through `scripts/build.sh`.

## Dependencies

Only these application dependencies are required:

| Dependency | Version/layout |
|---|---|
| Qt | 6.8.3; Core, Gui, Widgets, OpenGL, OpenGLWidgets, Network, SerialPort and Concurrent |
| OpenCV | 4.5.4; core, imgproc and imgcodecs |
| zlib | 1.3.2 |
| RmlUi | 6.1; see "RmlUi screens" below |
| PDFium | 160.0.8179.0; **optional**, see "PDFium" below |

`Qt6::SerialPort` is the GRBL backend's serial transport (`transport_lib`,
`src/machine/transport/SerialTransport.cpp`) — already vendored under
`3rdparty/targets/<target>/qt/6.8.3/<arch>/lib/cmake/Qt6SerialPort`, so it
needs no separate download, only the `find_package` component.

PSD, camera RAW, ONNX Runtime, Real-ESRGAN and Qt WebEngine are not used.

Four dependencies are vendored as plain **source** rather than as prebuilt
artifacts, under `3rdparty-src/` (tracked in git, unlike `/3rdparty/`'s
gitignored prebuilt-artifact cache). `CMakeLists.txt` builds each as its own
static target; nothing downloads or configures any of them, and none touches
`/3rdparty/`:

| Target | Source | What for |
|---|---|---|
| `clipper2_lib` | `3rdparty-src/clipper2/` (BSL-1.0) | Kerf offsetting and hatch-fill containment — `geom_lib`'s `Offset`/`Contour` |
| `lexbor_lib` | `3rdparty-src/lexbor/` (Apache-2.0) | The CSS cascade for SVG import — `shape/SvgCssStyleSheet` |
| `dxfrw_lib` | `3rdparty-src/libdxfrw/` (GPL-2.0-**or-later**) | Reading DXF — `io/import/DxfVectorImportAdapter` |
| `potrace_lib` | `3rdparty-src/potrace/` (GPL-2.0-**or-later**) | Tracing a bitmap into outlines — `trace/ImageTracer` (Trace Image) |

Only Lexbor's `core/` and `css/` modules plus one platform port are vendored
(`css/` depends on `core/` and nothing else), so `html/`, `dom/`,
`selectors/`, `encoding/` and `unicode/` — 19 MB with no caller here — stay
out. `3rdparty-src/lexbor/PROVENANCE.md` records the subset and why selector
MATCHING is implemented in this repository rather than taken from
`lexbor/selectors`. These targets need the C language enabled, which is why
the root project is `LANGUAGES C CXX`.

libdxfrw is vendored whole but **compiled as a subset**: the DXF reader only,
not the DWG one, because the application registers `.dxf` and nothing else.
`3rdparty-src/libdxfrw/PROVENANCE.md` records which files that is, why three
`dwg*` files are nevertheless in the list (the DXF entity classes reach them
through a virtual `parseDwg`, so dropping them is a link error), and why the
"or later" in its licence is the thing that makes it usable in a GPL-3.0
project at all. It has no dependency beyond the standard library — its DXF
codepage tables are its own, with no libiconv — so the MinGW cross build gets
it for free, with no change to `scripts/build/prepare.sh`.

Potrace is vendored as its **library half only** — the four C sources upstream
calls `libsources`, plus the headers they include — so none of the frontend
(PBM readers, the EPS/PDF/SVG/DXF backends, zlib compression, `mkbitmap`)
comes along. It needs nothing but libm, and `configure`'s two relevant
`config.h` values are passed as `-DVERSION=` / `-DHAVE_INTTYPES_H=1` from the
`potrace_lib` block instead of generating a `config.h` in-tree, so there is
nothing to re-sync on a version bump. Debian ships `libpotrace0` with no
`-dev` package and the MinGW toolchain has no potrace at all, which is the
other half of why it is vendored: `--target windows-x86_64` builds it from
the same four files as the host.
`3rdparty-src/potrace/PROVENANCE.md` records the file list and the two
defines.

## PDFium (PDF/AI import, fetched once)

Reading `.pdf` and `.ai` geometry needs PDFium, which is the one **optional**
dependency: the build configures, compiles and runs without it, and the only
difference is that PDF and Illustrator files do not appear in the import
filter. Upstream only builds through GN/depot_tools, so it is consumed as a
prebuilt from [pdfium-binaries](https://github.com/bblanchon/pdfium-binaries),
pinned by SHA256 in `versions.sh` — the **non-V8** variant, because a cut file
has no business running JavaScript.

Like the grblHAL fetch above, it is a separate script rather than a
`--prepare` step, because preparation here is validation-only:

```bash
./scripts/build/fetch-pdfium.sh                  # linux-x86_64 and windows-x86_64
./scripts/build/fetch-pdfium.sh windows-x86_64   # just one target
```

That populates `3rdparty/targets/<target>/pdfium/<version>/` with the headers,
the runtime library and the licence texts. `--prepare` then reports whether it
is there; it never downloads.

**PDFium is not linked.** `src/io/import/PdfiumLibrary.cpp` resolves the ~27
entry points the importer uses through `QLibrary` at runtime, and that is a
deliberate design decision with two payoffs:

- **The MinGW cross build is free.** The published Windows binary is built with
  clang targeting MSVC. Its public API is C, so there is no C++ ABI to
  disagree about, but its header declares every function
  `__declspec(dllimport)` on Windows — so merely taking a function's address
  would demand an import library, and the GNU linker cannot read the MSVC
  `.lib` in the package. Nothing enters the link line, so nothing needs
  teaching. (`generate_mingw_import_library()` in `scripts/build/common.sh`
  exists for the alternative, and is unused.)
- **A missing library costs the format, not the application.** The adapter
  simply does not register, instead of the loader refusing to start an
  executable whose 8 MB optional dependency is absent.

Only the headers are consumed at build time, and they must come from the same
release as the binary: the loader derives every function pointer type from
`decltype` of the vendor declaration, so there is no hand-written prototype
anywhere in this repository and a mismatched header/binary pair cannot compile.

The build stages the library beside the executable (a `POST_BUILD` step), which
is the one place the loader looks, so a developer build opens PDFs with no
further setup. `scripts/build/package.sh` puts it in the same relative place in
both packages — next to `HazorBurn.exe` in the Windows ZIP, and in `usr/lib`
for the AppImage, which is what `../lib` resolves to from `usr/bin`.

## grblHAL firmware (source dependency, fetched once)

The Hazor Virtual Machine runs the real grblHAL firmware compiled into the
application, so the firmware is a **source** dependency. It is not in git and
not downloaded by the build:

```bash
./scripts/build/fetch-grblhal.sh     # once per checkout
```

That populates `3rdparty/grblhal/grbl` (grblHAL/core) and
`3rdparty/grblhal/sdcard` (grblHAL/Plugin_SD_card) at the commits pinned in
`scripts/build/versions.sh`, both GPL-3.0, and then applies the patches in
`scripts/build/patches/` — upstream defects that only an embedded firmware
reaches, kept as tracked files because `3rdparty/` is not in git. Re-running
the script over an existing checkout is safe: an applied patch is recognised
and skipped, and one that no longer applies stops the script instead of being
forced. `./scripts/build.sh --prepare` verifies the commits and fails with
instructions if they are missing, in keeping with preparation being
validation-only — it never downloads.

The simulated hardware layer those sources run on is not a dependency: it is
incorporated into the repository at `src/machine/simulator/`, which Hazor owns
and modifies. See its `PROVENANCE.md` for what was taken from
`grblHAL/Simulator`, what was left out (`main.c` above all) and the local
changes. CMake builds all of it as `grblhal_sim_lib`, with the Qt bridge over
it as `sim_lib`.

## Prebuilt cache layout

Third-party libraries are copied as already-built artifacts. The application
build does not configure or compile them.

```text
3rdparty/
├── host/linux-x86_64/
│   ├── appimage/
│   └── qt/6.8.3/gcc_64 -> ../../../../targets/linux-x86_64/qt/6.8.3/gcc_64
├── targets/
│   ├── linux-x86_64/{qt,opencv,zlib,rmlui}/...
│   ├── windows-x86_64/{qt,opencv,zlib,rmlui}/...
│   ├── macos-x86_64/
│   └── macos-arm64/
└── toolchains/
    └── mingw-w64-x86_64-w64-mingw32-gcc-13.1.0-msvcrt/
```

The macOS directories are placeholders until prepared Qt/OpenCV/zlib and an
OSXCross SDK are supplied. No macOS dependency artifacts were available in the
source cache used to bootstrap this repository.

## RmlUi screens

[RmlUi](https://github.com/mikke89/RmlUi) (MIT) renders Hazor Burn's
markup/CSS screens without Qt WebEngine (invariant #10). It is not part of
the regular dependency provisioning (no `--prepare` support, no CI
artifact) — `RmlCore` was built once, by hand, the same way Qt/OpenCV/zlib
are prepared outside this repository, and the result copied into the
prebuilt-cache layout above so `scripts/build.sh` finds it like any other
target dependency.

It carries the markup/CSS screens such as Add Machine, Edit Machine
(`src/ui/machine/rml/`), Burn Workspace, and Preset Manager. Three
pieces make that reusable:

- **`RmlUiRuntime`** owns everything process-global: `Rml::Initialise()`/
  `Shutdown()`, the file/system interfaces (Qt resources, clipboard, cursors,
  and RmlUi's log routed into `qWarning`), the fonts, the custom `<button>`
  element — and the single OpenGL context every view renders on. One context
  and one `RenderInterface_GL3` for all of them, because RmlUi's teardown is
  process-wide: `Rml::ReleaseRenderManagers()` drops the font textures of
  every manager no context uses any more, so a second render interface would
  eventually have its GPU objects deleted with another view's context current.
- **`RmlUiView`** is the Qt↔RmlUi bridge: one `Rml::Context`, the document,
  its data model, mouse/keyboard/IME input, and frames drawn on demand (after
  each one it asks `Context::GetNextUpdateDelay()` how long it may sleep, which
  is what keeps a CSS animation or a blinking caret going without a timer
  spinning behind an idle screen). It is deliberately **not** a
  `QOpenGLWidget` — those share one context group with `CanvasView` and have
  their context destroyed and recreated on every reparent (docking, floating,
  tabbing), so a third-party renderer's raw GL there can take the editor's
  viewport down with it. Instead it renders into its own FBO on the runtime's
  unshared context and paints the readback image.
- **`RmlUiScreen`** is a document plus its `Rml::DataModel` — the view model,
  in C++ — and **`RmlUiDialog`** puts one in a window. Markup lives in
  `src/resources/rmlui/`, styled by the one design system there,
  `hazor.rcss`; `<include src="..."/>` (expanded by `RmlUiMarkup` before the
  parse) is what lets two screens share a panel.

One RmlUi constraint is worth knowing before writing a document: put
`data-model="..."` on an element **inside** `<body>`, never on `<body>`
itself. Structural views (`data-for`) are built once, while the parser still
holds the element's raw inner markup, and at that point `<body>`'s own
attributes have not been applied — the loop then silently stays an ordinary
element while every other binding keeps working.

Only `rmlui_core` is built (not `RmlDebugger`, Lua bindings, the Lottie/SVG
plugins, or the samples/tests), as a static, position-independent, Release
library, with its default FreeType font engine:

```bash
RMLUI_SRC=3rdparty/sources/rmlui   # a shallow checkout of the 6.1 tag

# Linux x86_64 (system Freetype, found via find_package)
cmake -S "$RMLUI_SRC" -B 3rdparty/build/rmlui-linux-x86_64-release -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DRMLUI_FONT_ENGINE=freetype \
    -DRMLUI_SAMPLES=OFF -DRMLUI_LUA_BINDINGS=OFF -DRMLUI_LOTTIE_PLUGIN=OFF \
    -DRMLUI_SVG_PLUGIN=OFF -DRMLUI_TRACY_PROFILING=OFF
cmake --build 3rdparty/build/rmlui-linux-x86_64-release --target rmlui_core
# -> install librmlui.a + Include/RmlUi into
#    3rdparty/targets/linux-x86_64/rmlui/6.1/{lib,include}/

# Windows x86_64 (MinGW-w64 cross-compiler, already vendored in
# 3rdparty/toolchains/; Freetype comes from Qt's own bundled build rather
# than compiling a second new third-party library for this spike)
QTDIR=3rdparty/targets/windows-x86_64/qt/6.8.3/mingw_64
HAZOR_TARGET_ROOT=3rdparty/targets/windows-x86_64 \
PATH="3rdparty/toolchains/mingw-w64-x86_64-w64-mingw32-gcc-13.1.0-msvcrt/bin:$PATH" \
cmake -S "$RMLUI_SRC" -B 3rdparty/build/rmlui-windows-x86_64-release -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/windows-mingw-x86_64.cmake \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DRMLUI_FONT_ENGINE=freetype \
    -DFREETYPE_INCLUDE_DIRS="$QTDIR/include/QtFreetype" \
    -DFREETYPE_LIBRARY="$QTDIR/lib/libQt6BundledFreetype.a" \
    -DRMLUI_SAMPLES=OFF -DRMLUI_LUA_BINDINGS=OFF -DRMLUI_LOTTIE_PLUGIN=OFF \
    -DRMLUI_SVG_PLUGIN=OFF -DRMLUI_TRACY_PROFILING=OFF
cmake --build 3rdparty/build/rmlui-windows-x86_64-release --target rmlui_core
# -> install into 3rdparty/targets/windows-x86_64/rmlui/6.1/{lib,include}/
```

That Windows archive proves the cross-compile only — it is not linked into a
Windows build of Hazor Burn itself in this test (out of scope; see the task
notes). `RMLUI_PREFIX` (default `<target-root>/rmlui/6.1`, see
`scripts/build/versions.sh`'s `HAZOR_RMLUI_VERSION`) can be overridden like
`OPENCV_PREFIX`/`ZLIB_PREFIX` if a different prefix or version is prepared.

The GL3 render-interface backend RmlUi ships as source for applications to
compile directly (`Backends/RmlUi_Renderer_GL3.*`) is vendored instead under
`3rdparty-src/rmlui-backend/` (tracked, like `clipper2/`/`lexbor/` — see its
`PROVENANCE.md`) and built by the root `CMakeLists.txt` as `rmlui_backend_lib`.

## Developer build

```bash
./scripts/build.sh
```

This creates a Debug Linux build under `build/linux-x86_64-debug` and validates
the resulting `HazorBurn` executable. The application must not be launched as
part of automated verification.

## Cross-platform builds

```bash
./scripts/build.sh --target windows-x86_64 --config Release --package zip
./scripts/build.sh --target linux-x86_64 --config Release --package appimage
OSXCROSS_TARGET_DIR=/opt/osxcross/target \
  ./scripts/build.sh --target macos-arm64 --config Release --package bundle
```

`--prepare` only checks or reuses the pinned layout. Do not use it to rebuild
third-party libraries for this repository; copy compatible prepared artifacts
into the target directories instead.

Every package carries a licence folder, written by `write_runtime_notices()`
in [`scripts/build/package.sh`](../scripts/build/package.sh) (`licenses/` in
the ZIP, `usr/share/licenses/hazor-burn/` in the AppImage,
`Contents/Resources/licenses/` in the bundle). It holds three kinds of thing:
the application's own GPL-3.0 text, a short NOTICE per *separately shipped*
dependency (Qt, OpenCV, the Material icons, PDFium when that target bundles
it — plus PDFium's own statically linked deps under `PDFIUM-THIRD-PARTY/`),
and the whole of the repository's `licenses/` directory, because everything
in there is vendored or ported **into the executable** and so is being
distributed with it. That last copy is a directory copy and not a list, so
adding a file to `licenses/` is all a new vendored dependency needs.

## CAM unit tests (`cam-tests/`)

`scripts/build.sh` hardcodes `-DBUILD_TESTS=OFF` and builds only the `Hazor`
target; `tests/CMakeLists.txt` is the legacy Studio suite. The CAM/machine/
GRBL unit tests (`geom_lib`, `ops_lib`, `cam_lib`, `machine_lib`, `grbl_lib`,
`clipper2_lib` and `lexbor_lib`, built from `3rdparty-src/` the same way the
root `CMakeLists.txt` does) instead live in the standalone `cam-tests/` project,
which only locates the already-built Qt/OpenCV under `3rdparty/targets/`
(never rebuilds them) plus the system `libboost-dev` package:

```bash
cmake -S cam-tests -B build/cam-tests -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/cam-tests
ctest --test-dir build/cam-tests --output-on-failure
```

One of these (`test-grblemulator`) spawns `python3` to run compiled G-code
through MeerK40t's own parser (`tests/cam/grbl_emulator_oracle.py`) as an
independent correctness oracle; it skips cleanly if `python3` or the vendored
`tmp/meerk40t/` checkout (gitignored) is not present.

Some targets lay text out and therefore need a font database: run `ctest` (or
those binaries) with `QT_QPA_PLATFORM=offscreen` on a headless machine.

## Overrides

The main paths may be overridden with environment variables:

| Variable | Default |
|---|---|
| `THIRD_PARTY_DIR` | `<root>/3rdparty` |
| `BUILD_DIR` | `<root>/build/<target>-<config>` |
| `QT_TARGET_DIR` | `<target>/qt/6.8.3/<arch>` |
| `QT_HOST_DIR` | `3rdparty/host/linux-x86_64/qt/6.8.3/gcc_64` |
| `OPENCV_PREFIX` | `<target>/opencv/4.5.4` |
| `ZLIB_PREFIX` | `<target>/zlib/1.3.2` |
