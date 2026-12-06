# Clipper2 (vendored source)

Upstream: https://github.com/AngusJohnson/Clipper2
Version: 2.0.1 (see `include/clipper2/clipper.version.h`)
License: Boost Software License 1.0 (`LICENSE`, also copied to
`licenses/Clipper2-BSL-1.0.txt` at the repo root).

Only the C++ core library (`CPP/Clipper2Lib/`) is vendored, unmodified:
the clipping/offsetting engine, the offset builder, rect-clip and
triangulation helpers, and the facade header. The C-API wrapper
(`clipper.export.h`/its `.cpp`) is NOT vendored — nothing in this repo
calls it, Hazor Burn links the C++ API directly (`geometry/Offset.hpp`).

Why vendored as source here rather than under the gitignored `3rdparty/`
tree: that tree holds PREBUILT artifacts (Qt/OpenCV/zlib) managed outside
this repository (`docs/BUILD.md`); Clipper2 is small, pure C++ with no
build-system dependency of its own, and CAM-ARCHITECTURE.md §G.4
specifies vendoring it as source. `3rdparty-src/` is tracked in git (unlike
`/3rdparty/`) for exactly this reason.

Used by: `geom_lib`'s `Offset.hpp`/`.cpp` (kerf, §F phase 2) and
`cam/vector/FillGen` (hatch containment/clip).
