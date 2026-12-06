# Lexbor (vendored source)

Upstream: https://github.com/lexbor/lexbor
Version: 3.1.0 (see `version`)
License: Apache License 2.0 (`LICENSE` + `NOTICE`, also copied to
`licenses/Lexbor-Apache-2.0.txt` at the repo root).

## What is vendored, and what is deliberately not

Only three modules of the upstream `source/lexbor/` tree, unmodified, with
upstream's own directory layout preserved so a re-sync is a plain copy:

| Module | Why |
|---|---|
| `core/` | Lexbor's own allocator, string and hash primitives. `css/` needs it. |
| `css/`  | The CSS tokenizer, stylesheet/declaration parser, selector grammar and specificity calculator — the whole reason for vendoring this. |
| `ports/posix/`, `ports/windows_nt/` | `core/`'s three platform calls (memory, fs, perf). Both are kept so a Windows/MinGW cross build has its port without a second checkout; `CMakeLists.txt` compiles exactly one of them. |

**Not vendored:** `html/`, `dom/`, `selectors/`, `style/`, `encoding/`,
`unicode/`, `tag/`, `ns/`, `url/`, `punycode/`, `engine/`, `utils/` — 19 MB of
source with no caller here. `css/` depends on `core/` and nothing else
(verified: no `#include "lexbor/dom/…"` or `"lexbor/html/…"` anywhere under
`css/`), which is what makes this subset self-contained.

The omission that matters is **`selectors/`**: that module matches selectors
against a `lxb_dom_node_t` tree, i.e. it requires the document to have been
parsed by Lexbor's HTML parser. Hazor's SVG importer is a one-pass
`QXmlStreamReader` walk that builds geometry as it goes
(`shape/SvgShapeConverter.cpp`), so using `selectors/` would mean parsing every
file twice and then correlating two trees built by two different grammars —
HTML5 foreign content is not XML, and any divergence between the two walks
applies a style to the wrong path, silently, in a file that is about to be cut.
So `shape/SvgCssStyleSheet.cpp` compiles Lexbor's parsed `lxb_css_selector_t`
chains into a small C++ form once, and matches them against the open-element
trail the XML walk already maintains. Lexbor keeps the part that is hard to get
right (tokenizing, the selector grammar, specificity); the matching is ours
because only we know the element tree.

## Why source here rather than under `3rdparty/`

Same reasoning as `3rdparty-src/clipper2/`: `/3rdparty/` is a cache of
PREBUILT artifacts (Qt/OpenCV/zlib) managed outside this repository
(`docs/BUILD.md`), and nothing in this tree may trigger a rebuild of it.
Lexbor's needed subset is 52 C files of plain C99 with no build-system
dependency of its own — no generated config header, no code generation step —
so it compiles as one more static library in this project's own CMake
(`lexbor_lib`), exactly like `clipper2_lib`. `3rdparty-src/` is tracked in git
(unlike `/3rdparty/`) for exactly this reason.

`-DLEXBOR_STATIC` is required on every translation unit that includes a Lexbor
header: without it `core/def.h` declares the public API `__declspec(dllimport)`
on Windows. `lexbor_lib` sets it PUBLIC so consumers inherit it.

Used by: `shape/SvgCssStyleSheet.{hpp,cpp}` — the CSS cascade for SVG import.
