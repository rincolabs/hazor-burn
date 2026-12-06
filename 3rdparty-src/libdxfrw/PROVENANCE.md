# libdxfrw (vendored source)

Upstream: https://github.com/LibreCAD/libdxfrw
Version: 1.1.0-rc1 (commit `8378f3918d72953794ab4d42feb6617af308f5c9`)
License: GNU General Public License, version 2 **or later** (`COPYING` is the
GPLv2 text; every source file's header grants "either version 2 of the
License, or (at your option) any later version"). Also copied to
`licenses/libdxfrw-GPL-2.0-or-later.txt` at the repo root.

The "or later" is what makes this usable here: Hazor Burn is GPL-3.0, and
GPL-2.0-only would be incompatible with it. Do not re-sync from a fork that
drops the "or later" clause.

## What is vendored

The whole upstream `src/` tree, unmodified, with upstream's own layout
preserved so a re-sync is a plain copy. `src/Makefile.am` is the only file
dropped (an autotools artifact this build has no use for).

## What is COMPILED, and why that is a subset

`CMakeLists.txt` builds the DXF reader/writer only — the explicit file list in
the `dxfrw_lib` target. The DWG reader (`src/libdwgr.cpp`,
`src/intern/dwgreader*.cpp`) is vendored but **not compiled**: Hazor Burn
registers `.dxf` and nothing else, so linking a binary DWG parser would be
attack surface with no caller.

Three `dwg*` files ARE compiled even though DWG is not supported:
`intern/dwgbuffer.cpp`, `intern/dwgutil.cpp` and `intern/rscodec.cpp`. They are
the bit-level buffer primitives, and the DXF entity classes reach them through
`DRW_Entity::parseDwg()` — a virtual, so it is in the vtable and emitted
whether or not anything calls it. Dropping those three is a link error, not a
size win; dropping them *properly* would mean patching upstream, which would
cost more on every re-sync than the ~60 KB they add. Verified by link, not
assumed.

`src/intern/drw_textcodec.cpp` carries its own DXF codepage tables
(`intern/drw_cptable*.h`) and does **not** use libiconv, so this adds no
dependency beyond the standard library — which is the whole reason it can be
built in-tree by the MinGW cross toolchain with no change to
`scripts/build/prepare.sh`.

## Why source here rather than under `3rdparty/`

`/3rdparty/` holds PREBUILT artifacts (Qt/OpenCV/zlib/RmlUi) prepared outside
this repository (`docs/BUILD.md`). libdxfrw is plain C++ with no build-system
dependency of its own, so it compiles in-tree with the same toolchain as the
app — which is what makes the Windows cross build free. `3rdparty-src/` is
tracked in git (unlike `/3rdparty/`) for exactly this reason, the same as
`clipper2/` and `lexbor/`.

Used by: `src/io/import/DxfVectorImportAdapter.cpp`.
