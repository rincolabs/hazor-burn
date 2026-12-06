# RmlUi GL3 renderer backend (vendored source)

Upstream: https://github.com/mikke89/RmlUi (tag 6.1), `Backends/` directory
License: MIT (`LICENSE`, also copied to `licenses/RmlUi-MIT.txt` at the repo
root).

Only the OpenGL 3 render-interface implementation is vendored:
`RmlUi_Renderer_GL3.h`/`.cpp` (implements `Rml::RenderInterface` against GL
3.3 core using its own compiled shaders/VAOs) and `RmlUi_Include_GL3.h` (the
bundled, header-only GLAD loader it includes — resolves GL entry points at
runtime via `dlopen`/`wglGetProcAddress`, so it needs no separate GL loader
dependency and no link-time GL symbols beyond `dl` on Unix).

One local change, marked `HAZOR:` at each site in `RmlUi_Renderer_GL3.h`/
`.cpp`: `EndFrame()` upstream blits the composited frame to hardcoded
framebuffer 0 ("the window"). There is no framebuffer 0 to blit to here —
`RmlUiPanel` renders offscreen into an FBO of its own, reallocated whenever
the panel is resized — so that assumption left the panel showing only
`Clear()`'s backdrop, with the real UI blitted to an unrelated target.
`SetDefaultFramebuffer()` (called from `RmlUiPanel::renderFrame()` with that
FBO's handle every frame) replaces the hardcoded 0. Every other framebuffer
binding in this file targets RmlUi's own offscreen layer textures and is
untouched.

Upstream ships this file as one of several interchangeable "backends" meant
to be compiled directly into a consuming application, not as part of the
installable RmlUi library — there is no `RmlCore`-style target for it, which
is why it lives under `3rdparty-src/` (tracked source, built by this
project's own CMake) rather than the prebuilt-artifact cache under the
gitignored `/3rdparty/` (`docs/BUILD.md`), exactly like `clipper2/` and
`lexbor/` here.

No windowing/platform backend (`RmlUi_Platform_*`, `RmlUi_Backend_*`) is
vendored: Hazor Burn supplies its own window, GL context and input handling
through Qt (`src/ui/rmlui/RmlUiPanel.cpp`), so only the renderer is needed.

Used by: the experimental **RmlUI** panel (`src/ui/rmlui/RmlUiPanel.cpp`),
driven on a private offscreen OpenGL context that shares nothing with the
editor's own GL widgets. `RmlCore` itself (the rest of RmlUi) is a
separate, prebuilt static library under `/3rdparty/targets/<target>/rmlui/`
(see `docs/BUILD.md`), the same way Qt/OpenCV/zlib are prebuilt — it has its
own CMake project and build system, unlike this single backend file.
