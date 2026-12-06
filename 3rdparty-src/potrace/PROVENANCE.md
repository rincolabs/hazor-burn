# Potrace (vendored source)

Upstream: https://potrace.sourceforge.net/ —
`potrace-1.16.tar.gz`
(sha256 `be8248a17dedd6ccbaab2fcc45835bb0502d062e40fbded3bc56028ce5eb7acc`)
Version: 1.16 (2019-01-15), by Peter Selinger
License: GNU GPL 2.0-or-later (`COPYING`, also copied to
`licenses/potrace-GPL-2.0-or-later.txt` at the repo root; authorship in
`AUTHORS`). Hazor Burn is GPL-3.0, which is a licence GPL-2.0-**or-later**
permits — this is the same way Inkscape links it.

## What is vendored

Only the **library** half of upstream, unmodified: exactly the files
`src/Makefile.am` lists as `libsources`.

| File | Why |
|---|---|
| `src/potracelib.c` / `.h` | the public API (`potrace_trace`, params, state) |
| `src/decompose.c` / `.h` | bitmap → closed paths (the turnpolicy/speckle stage) |
| `src/trace.c` / `.h` | paths → Bézier curves (alphamax, opticurve/opttolerance) |
| `src/curve.c` / `.h` | the curve/path containers those two allocate |
| `src/bitmap.h` | the `potrace_bitmap_t` accessor macros (`bm_new`, `BM_UPUT`) |
| `src/auxiliary.h`, `src/lists.h`, `src/progress.h` | internal helpers the three sources include |

Everything else upstream ships is **frontend** and is deliberately absent:
`main.c` and the command-line/getopt layer, the PBM/PGM/BMP readers
(`bitmap_io.c`, `greymap.c`), every output backend (`backend_eps`, `_pdf`,
`_svg`, `_dxf`, `_xfig`, `_pgm`, `_geojson`), the zlib/LZW compressors
(`flate.c`, `lzw.c`), `mkbitmap`, `bbox.c`, `trans.c`, `render.c` and the
autoconf/libtool machinery. Hazor Burn feeds the library a bitmap it builds
itself and reads `potrace_path_t` back directly
(`src/trace/ImageTracer.cpp`), so none of that has a caller here.

`src/bitmap.h` is upstream's own shared header — its comment says it is
"conveniently shared by the library and frontends" — and it carries the
`bm_new`/`bm_free`/`BM_UPUT` inline helpers the glue needs. It is NOT part
of `libsources` (nothing in the library proper includes it) but is vendored
for that reason, the same way Inkscape keeps its own copy.

## Local changes

**None.** The twelve files are byte-identical to the tarball. What upstream's
`configure` would have supplied is passed on the command line instead, from
the `potrace_lib` block in the root `CMakeLists.txt`:

- `VERSION="1.16"` — `potracelib.c` returns it from `potrace_version()`; the
  only hard `config.h` dependency in the subset.
- `HAVE_INTTYPES_H=1` — gets `<inttypes.h>` included for the `uint64_t`
  `decompose.c` accumulates path areas in.

Both are guarded by `#ifdef HAVE_CONFIG_H` / `#ifdef HAVE_INTTYPES_H`
upstream, so there is no `config.h` in this tree and nothing to keep in sync
on a version bump. `HAVE_GCC_LOOP_BUG` (a workaround for a gcc 2.x
optimizer bug) and `HAVE_I386` (SSE bit tricks used only by `mkbitmap`) stay
undefined on purpose.

## Why vendored as source here

Same reason as Clipper2 and libdxfrw: `/3rdparty/` holds PREBUILT artifacts
managed outside this repository (`docs/BUILD.md`), while this is small, pure
C with no build system of its own. Debian ships `libpotrace0` without a
`-dev` package, and no `potrace` exists for the MinGW cross toolchain at all
— vendoring the four C files is what makes
`./scripts/build.sh --target windows-x86_64` work with no new dependency.

Used by: `src/trace/ImageTracer.cpp` (Trace Image), compiled into the `Hazor`
target as `potrace_lib`.
