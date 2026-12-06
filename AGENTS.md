# AGENTS.md

Instructions for AI coding agents working in the **Hazor Burn** repository.

This file is the single source of truth for agent behaviour. Assistant-specific
files ([`CLAUDE.md`](CLAUDE.md), and any future `.cursorrules`, `GEMINI.md`, …)
must stay thin and link here instead of duplicating rules.

> **Scope:** this file applies to the whole repository. If a nested `AGENTS.md`
> is ever added to a subdirectory, the closest one to the file being edited
> wins. Direct instructions from the user always override this file.

---

## 1. Project snapshot

**Hazor Burn** is a native, cross-platform foundation for a GRBL laser cutting
application, bootstrapped from the Hazor Studio canvas and document engine.

| | |
|-|-|
| Language | C++20 |
| UI | Qt 6 (Widgets) — `Widgets`, `OpenGLWidgets`, `Network`, `Concurrent` |
| Rendering | OpenGL 3.3 Core (optional QRhi backend behind `USE_RHI`) |
| Image processing | OpenCV 4 (`core`, `imgproc`, `imgcodecs`) |
| Build | CMake ≥ 3.16, `AUTOMOC` + `AUTORCC` |
| License | GPL-3.0 — see [`LICENSE`](LICENSE) |
| Platforms | Linux (primary, AppImage) and Windows (MinGW-w64, cross-compiled from Linux) |

Start with [`README.md`](README.md) for the feature set and
[`docs/BUILD.md`](docs/BUILD.md) for dependencies.

---

## 2. Hard rules

These are non-negotiable. They exist because this is a GPU desktop
application with long build times.

1. **Never launch the application.** Do not run `./scripts/run.sh`, the `Hazor`
   binary, or anything that opens the GUI. Verification is done by *building*,
   *running the headless unit tests*, and *reading code*, not by running the
   editor. If a change genuinely needs on-screen confirmation, say so and let
   the user do it.
2. **Build only through [`./scripts/build.sh`](scripts/build.sh).** Do not
   invent `cmake` invocations, alternative build directories, or compiler
   flags. The script is the contract.
3. **Verify with the bare developer build.** `./scripts/build.sh` with no
   arguments is Debug, host-only and produces no package; that is the command
   for checking that a change compiles. Never pass `--config Release`,
   `--package`, `--all`, or a cross `--target` to verify your own work — those
   exist to produce distributables and cost minutes to hours. Build them only
   when the user asks for an artifact.
4. **Never commit, push, tag, or open a PR unless asked.** Branching,
   committing and releasing are explicit user actions.

---

## 3. Build and verify

```bash
./scripts/build.sh          # configure + build the Hazor target (Debug, host)
./scripts/tests.sh          # configure + build the headless unit test suite
./scripts/run-tests.sh      # run the unit test suite via ctest (QT_QPA_PLATFORM=offscreen)
```

For the two opt-in firmware-backed tests (run serially since they share one
embedded grblHAL instance):

```bash
TESTS_GRBLHAL=ON ./scripts/tests.sh
./scripts/run-tests.sh -L grblhal -j1
```

Release and packaging are opt-in, and are the user's call rather than a
verification step:

```bash
./scripts/build.sh --target linux-x86_64 --config Release --package appimage
```

Everything the script needs lives under `3rdparty/` (not in git) and can be
overridden with environment variables:

| Variable | Default |
|----------|---------|
| `BUILD_DIR` | `<root>/build/<target>-<config>` |
| `THIRD_PARTY_DIR` | `<root>/3rdparty` |
| `QT_TARGET_DIR` | `$THIRD_PARTY_DIR/targets/<target>/qt/6.8.3/gcc_64` |

**A full build is slow.** Build once at the end of a coherent change rather
than after every edit, and report compiler errors verbatim.

Scripts that exist but that agents must not use on their own initiative:
[`run.sh`](scripts/run.sh) (launches the app — see rule 1).

---

## 4. Repository map

```
src/
├── core/          Data model: Document, Layer, LayerTreeNode, tiles, selection,
│                  channels, adjustments, effects, guides, swatches, render
│                  scheduling. RasterProcessData — how an IMAGE OBJECT's pixels
│                  become burn intensities (mode + algorithm + pre-filters), on
│                  LayerTreeNode::rasterProcess: the object owns its
│                  PREPARATION, the operation owns EXECUTION
├── controller/    ImageController (app-level operations) + CommandHistory/Commands
│                  (undo/redo). Every destructive edit goes through a command.
│                  controller/backends/grbl/ — the GRBL IJobCompiler/IDeviceSession
│                  (grbl_lib); the only shipped machine controller family.
├── geometry/      CAM geometry (geom_lib): Units (the one px/mm/µm authority),
│                  PointUm/RectUm, Path/Flatten/PathConvert, WorkSpaceMapping,
│                  Offset (kerf, Clipper2-backed — see 3rdparty-src/clipper2/),
│                  Contour/ContourRole (which contour of a part is a HOLE —
│                  the one fact kerf cannot derive for itself once a hole is
│                  assigned to its own operation).
│                  Qt6::Core(+Gui for PathConvert) only — no Widgets/OpenGL/OpenCV.
├── operations/    Operation/ObjectRef/OperationParams + the back-index (ops_lib).
│                  An Operation is not a layer node — see Document::operations.
│                  Its identity is a PROCESS (Cut/Score/Engrave) and a MODE
│                  (Line/Fill/FillOffset/ImageRaster) — see invariant 13.
│                  OperationLabels.hpp is the one place either is named for a
│                  human; OperationSemanticColors.hpp the one place coloured.
├── cam/           Toolpath IR + stages (cam_lib): JobSnapshot (resolve),
│                  ToolpathBuilder (generate — vector contours + kerf + Fill's
│                  hatch + raster/dither), raster/ (Dither, RasterScan — both
│                  ported from MeerK40t, MIT, see licenses/ — plus
│                  RasterConvert, the ONE luminance -> burn-intensity
│                  conversion the toolpath AND the Prepare Image dialog run),
│                  vector/ (FillGen,
│                  the scanline hatch generator), planning/ (InnerFirst,
│                  TravelOptimize, OverlapRemove, Estimate — stage 4's
│                  optimization, applied to a built Toolpath, not inline in
│                  ToolpathBuilder — and Placement: the nine-dot JobOrigin
│                  anchor and the ONE shift that puts a built Toolpath where
│                  Start From says). OverlapRemove is the one pass that
│                  changes WHICH lines burn rather than their order (a shared
│                  edge, cut once), which is why it is the one the user can
│                  turn off — Settings > Optimization, ui/OptimizationSettings.
│                  Headless, Qt6::Core(+Gui).
├── machine/       Machine model + controller abstraction (machine_lib):
│                  profile/ (MachineProfile, MachineHardware, MachineView, MachineStore),
│                  capabilities/ (ControllerCapabilities), jobs/ (JobValidator;
│                  JobPlacement — Start From / Job Origin resolved from session
│                  facts by MachineController, and planJob(), the one
│                  generate→place→sequence→estimate pipeline a Burn AND a
│                  Preview both run — which is also where the cut planner's
│                  user settings enter, as an argument),
│                  controller/ (IJobCompiler, IDeviceSession, IControllerBackend,
│                  ControllerRegistry), execution/ (Spooler, DeviceLink --
│                  the device THREAD, owning transport+session+spooler --
│                  and MachineController, the UI-facing facade over it;
│                  invariant 14),
│                  transport/ (ITransport, Mock/Serial/Tcp/SimulatorTransport —
│                  transport_lib), simulator/ (the grblHAL firmware embedded in
│                  the app: the simulated MCU/HAL in C — grblhal_sim_lib, whose
│                  PROVENANCE.md records what came from grblHAL/Simulator, the
│                  local changes and the one core patch — plus SimulatorEngine
│                  (the Qt bridge, on its OWN `hazor-sim-bridge` thread, which
│                  also arbitrates who OWNS the one
│                  firmware instance), sim_trace (motion telemetry from the
│                  stepper ISR), SimDiagnostics (a firmware error/alarm code
│                  turned into something the user can act on) and
│                  OfflineSimulator (the Preview's accelerated run), sim_lib), simulation/ (SimulationTimeline +
│                  SimulationBuilder — a job's execution pre-calculated and
│                  addressable by time, simulation_lib), discovery/ (MachineDiscovery
│                  — drives GrblIdentifier across every USB candidate port
│                  DeviceDiscovery enumerates to find and classify GRBL
│                  controllers for the Add Machine wizard's Discover step;
│                  GUI-independent, discovery_lib). The firmware core
│                  itself is a fetched source dependency under 3rdparty/grblhal/
│                  (docs/BUILD.md). profile/VirtualMachine is the hardcoded
│                  Hazor Virtual Machine that drives it.
├── renderer/      Render pipeline: GPUViewport, LayerCompositor (GPU),
│                  DocumentCompositor (CPU), ProjectionCache, TileRenderer,
│                  CanvasView (input + overlays), shared blend spec
├── engine/        ImageEngine (OpenCV bridge), shape/vector rasterizers
├── processing/    FilterProcessor + PreviewRenderer (live filter preview)
├── brush/         Brush engine: BrushRenderer, dynamics, presets, import
├── trace/         Trace Image: ImageTracer (a bitmap -> VectorPaths) over the
│                  vendored potrace (3rdparty-src/potrace), with Inkscape's two
│                  single-scan preprocessors in front of it. Headless -- a
│                  QImage in, paths in the SOURCE IMAGE's pixel space out; the
│                  placement is ImageController::importTracedPaths's job
├── shape/ text/ gradient/ transform/ histogram/   Tool-specific subsystems
│                  shape/SvgCssStyleSheet — the CSS cascade (specificity,
│                  !important, selector matching) SVG import resolves styles
│                  through, Lexbor-backed.
│                  shape/CurveFit — the inverse of flattening: a polyline
│                  from an area engine refitted to lines and Béziers
│                  (Schneider). EVERY pathops operation that leaves Bézier
│                  space comes back through it (the booleans, Division, Cut
│                  Path, Offset Shapes), which is the difference between
│                  handing the user four handles and handing them a 130-node
│                  fence.
├── presets/       The preset library: machine MODELS, materials, operation
│                  presets, flows, positions and macros (PresetTypes.hpp),
│                  from THREE independent sources that coexist and never
│                  overwrite each other — BuiltinPresetCatalog (the compiled
│                  manufacturer table, generated offline from the vendored
│                  LaserGRBL reference by scripts/generate-builtin-presets.py),
│                  RuntimePresetGenerator + RuntimePresetService (a Cut and
│                  an Engrave ESTIMATED for every material from the active
│                  machine's own laser, in memory, never persisted) and
│                  PresetStore (what the user saves). The id's top bits say
│                  which source owns it, so a store cannot write one it does
│                  not own.
├── color/         Color management: profiles, display transforms, soft proof
├── io/            ImageIO (open/export), ImageCodec, ProjectFileService (.hburn).
│                  VectorImportTypes/IVectorImportAdapter/VectorImportManager +
│                  import/ — ONE importer for every vector interchange format:
│                  an adapter produces the neutral ImportedVectorDocument and
│                  ImageController::importVectorDocument does the rest (mm
│                  anchoring, groups, contour split, undo), so a new format is
│                  an adapter and nothing else
├── ai/            Remote image-generation providers (no local ONNX runtime)
├── agent/         Chat agent: AgentController, LLMClient, AgentPanel
├── tools/         ToolCatalog + ToolExecutor — the tool surface shared by the
│                  chat agent and the MCP server
├── mcp/           Local HTTP tool server (see docs/MCP.md)
├── ui/            Qt Widgets layer: MainWindow, panels, dialogs (largest module)
│                  ui/image/ — Prepare Image for Engraving: one image object's
│                  adjustment stack + Raster Processing, previewed through the
│                  same cam::resolveRasterObject + cam::convertRaster the job
│                  is generated from. Ported from Hazor Studio's Hazor Develop
│                  (UI layer only — no RAW/rtengine code).
│                  ui/viewport/MachineViewport — the ONE picture of a machine
│                  working (bed, trajectory, burn, head), shared by the three
│                  windows that differ only in where the numbers come from:
│                  preview/PreviewWindow (an offline timeline, played back,
│                  driven by preview/PreviewController -- the loading dialog,
│                  the off-thread calculation and its cancellation),
│                  machine/VirtualMachineWindow (the embedded firmware's own
│                  motion) and machine/LiveMonitorWindow (a physical machine's
│                  reports). All three OBSERVE; the controls stay in MachinePanel.
│                  ui/rmlui/ — the markup/CSS screen stack (RmlUi): RmlUiRuntime
│                  (library + fonts + the ONE private GL context every view
│                  renders on), RmlUiView (the Qt<->RmlUi bridge: document,
│                  data model, input, frames), RmlUiScreen (a document + its
│                  Rml::DataModel, the view model in C++), RmlUiDialog (a
│                  screen as a modal window) and RmlUiPanel (the dock-panel
│                  spike). Documents live in resources/rmlui/, styled by the
│                  one design system, resources/rmlui/hazor.rcss.
│                  ui/machine/rml/ — Add Machine (MachineWizardScreen, 4 steps)
│                  and Edit Machine (MachineEditScreen, 5 tabs): two screens
│                  over ONE set of panels (resources/rmlui/machine/panel-*.rml
│                  + MachineFormModels), because setting a machine up is a
│                  sequence and changing one is direct access.
├── theme/         Semantic theme system (Theme, ThemeManager, builders)
├── cache/ async/ memory/   RenderCache, AsyncJobSystem, memory helpers
└── resources/     Qt resources, generated shape SVGs

docs/              BUILD.md, MCP.md, RENDER-PIPELINE.md
scripts/           build.sh, run.sh, tests.sh, run-tests.sh
shaders/           Standalone GLSL files (most shaders are inline in C++)
tests/             Standalone CMake project (`tests/CMakeLists.txt`) for the
                   headless Boost.Test unit suite (CAM, geometry, document
                   structure, machine, GRBL, safety) — built via
                   `./scripts/tests.sh` and run via `./scripts/run-tests.sh`.
                   `tests/cam/` also holds BlobDeliveryProbe (a test-only
                   second IJobCompiler) and the MeerK40t G-code parser oracle
                   script, never linked into Hazor.
3rdparty/          Vendored deps, contents gitignored
3rdparty-src/      Vendored dependency SOURCE that IS tracked in git (unlike
                   /3rdparty/'s prebuilt-artifact cache): clipper2/ (BSL-1.0,
                   kerf/hatch geometry), lexbor/ (Apache-2.0, the CSS
                   cascade for SVG import — core+css only, see its
                   PROVENANCE.md for why selectors/ is not part of it),
                   libdxfrw/ (GPL-2.0-OR-LATER, DXF reading — vendored whole,
                   compiled as the DXF subset; its PROVENANCE.md says which
                   files and why three dwg* ones cannot be dropped) and
                   potrace/ (GPL-2.0-OR-LATER, the bitmap tracer behind Trace
                   Image — the library half only, four C files, with
                   configure's two relevant values passed as -D instead of a
                   config.h). Each
                   has its own PROVENANCE.md; all compile as their own
                   static target in the root CMakeLists.txt and none
                   touches /3rdparty/.
licenses/          Third-party license texts for ported/vendored code
                   (MeerK40t, hitherdither, Clipper2, Lexbor, libdxfrw,
                   potrace) — one file per origin. The WHOLE directory is
                   copied into every package (write_runtime_notices in
                   scripts/build/package.sh): this code is inside the one
                   binary being distributed, so dropping a file here is all a
                   new vendored dependency needs to be conveyed with it.
```

Three files are very large and should be navigated with `grep`, never read
whole: [`CanvasView.cpp`](src/renderer/CanvasView.cpp) (~11k lines),
[`ImageController.cpp`](src/controller/ImageController.cpp) (~7k),
[`MainWindow.cpp`](src/ui/MainWindow.cpp) (~6k).

---

## 5. Architecture invariants

Break one of these and the bug shows up far from your change. Read
[`docs/RENDER-PIPELINE.md`](docs/RENDER-PIPELINE.md) before touching anything
under `src/renderer/`.

1. **The CPU compositor is the visual source of truth.**
   [`DocumentCompositor`](src/renderer/DocumentCompositor.cpp) produces export,
   flatten, merge, clone sampling and the idle projection.
   [`LayerCompositor`](src/renderer/LayerCompositor.cpp) exists only to make
   *interactive* frames fast and must match the CPU result pixel for pixel. Any
   divergence appears to the user as a "pop" when a stroke ends.

2. **Blend modes are specified in three files that change together:**
   [`BlendRules.hpp`](src/renderer/BlendRules.hpp) (mode → backend primitive),
   [`BlendMath.hpp`](src/renderer/BlendMath.hpp) (C++ formulas),
   [`BlendShaderLib.hpp`](src/renderer/BlendShaderLib.hpp) (the same formulas in
   GLSL). Adding or editing a mode in only one of them is a bug.

3. **GPU adjustment passes mirror `adjustments::apply()`.** The `adjust` shader
   branches must match [`AdjustmentTypes.cpp`](src/core/AdjustmentTypes.cpp) —
   same LUT rule, same HSL model, same mask density ramp. The cheapest way to
   hold this is the one Curves and the four tone adjustments use: build the LUT
   once on the CPU and have the shader only sample it, so there is no second
   formula to drift.

4. **State changes bump a generation counter.** `Document::compositionGeneration`
   invalidates [`ProjectionCache`](src/renderer/ProjectionCache.cpp) and
   [`RenderCache`](src/cache/RenderCache.cpp); `displayGeneration` covers colour
   management changes; `camGeneration` covers `Document::operations` edits
   (toolpath recompute). Mutating pixels without bumping the right counter
   leaves the canvas stale; bumping needlessly kills the cache. **Editing an
   operation, reordering operations, or recomputing toolpaths must bump
   `camGeneration` only** — never `compositionGeneration`, which would
   invalidate every projection and composite cache on every power-slider drag.

5. **Destructive edits go through `ImageController` + a command.** Undo/redo and
   the non-linear history depend on it. Long operations use the async
   document-state path (COW snapshot → worker → apply + undo), not UI-thread
   blocking.

6. **One brush rasterizer.** Dabs are painted once on the CPU into
   [`RasterLayerStorage`](src/core/RasterLayerStorage.cpp) tiles; both render
   paths display those same pixels. Do not add a second dab path.

7. **The tool catalog is shared.** The chat agent and the MCP server both drive
   [`ToolCatalog`](src/tools/ToolCatalog.cpp) /
   [`ToolExecutor`](src/tools/ToolExecutor.cpp). A new editor operation exposed
   to automation is registered once, there.

8. **No hardcoded colours in UI or canvas code.** Everything comes from the
   active [`Theme`](src/theme/Theme.hpp) via `ThemeManager::instance()->current()`.

9. **One source of version truth:** `project(... VERSION ...)` in
   [`CMakeLists.txt`](CMakeLists.txt) → generated `Version.hpp`. Never hardcode
   a version string.

10. **Studio-only dependencies stay removed.** PSD, camera RAW, ONNX Runtime,
    Real-ESRGAN and Qt WebEngine must not be reintroduced into the application
    or packaging dependency graph.

11. **Objects are referenced by id, never by flat index.** `LayerTreeNode::id`
    (an `ObjectId`, allocated by `Document::allocateObjectId()`) is what
    `Operation::objects` and any other cross-reference holds. `activeFlatIndex`
    / `selectedFlatIndices` are a UI selection cursor only — they change on
    every reorder/insert/delete and must never be stored as a reference.

12. **A controller backend is three interfaces, never one.**
    [`IJobCompiler`](src/machine/controller/IJobCompiler.hpp) (pure: no I/O,
    no sockets — a `Toolpath` in, a `CompiledJob` out),
    [`ITransport`](src/machine/transport/ITransport.hpp) (bytes and connection
    lifecycle only — no protocol knowledge), and
    [`IDeviceSession`](src/machine/controller/IDeviceSession.hpp) (execution +
    flow control for one family, built on top of a transport). Do not fold
    compilation into transport, or transport into a compiler: Ruida needs the
    whole job before it can emit a header; GRBL needs interleaved
    flow-control accounting. One family's constraint must not leak into the
    shared interfaces the way `plotplanner` almost did in MeerK40t.

13. **An operation's identity is a process AND a mode, read on the right
    axis.** `OperationProcess` (Cut/Score/Engrave) is what the operation is
    FOR; `OperationMode` (Line/Fill/FillOffset/ImageRaster, plus read-only
    legacy Dots) is the strategy that executes it. Which generator runs is a
    MODE question (`ToolpathBuilder`); kerf compensation, air assist defaults
    and the Score dashes are PROCESS questions. Asking the wrong axis
    compiles and then burns the wrong thing — the previous flat
    `OperationType` conflated them, and the price was that Engrave could not
    be represented at all. Only pairs `isOperationIdentityValid()` accepts
    may exist (Cut and Score are Line-only), every picker reads
    `selectableOperationModes()`, and both halves round-trip through
    `operations::io` — which also writes the legacy single-field `"type"`
    key so an older build still reads the file.

14. **The device thread is not reached by reading.** The `ITransport` +
    `IDeviceSession` + `Spooler` trio lives on
    [`DeviceLink`](src/machine/execution/DeviceLink.cpp)'s own thread, so
    the rate a job streams at is not a function of what the graphics
    toolkit is doing — a QTextDocument relaid out per line once took a
    live raster from ~100 lines/s to 2.5, and the controller's planner ran
    dry with the beam on. The shape that holds it:
    [`MachineController`](src/machine/execution/MachineController.cpp)
    issues every verb as a **queued invocation** (`onLink()`) and answers
    every "what is the machine doing" question from the mirrored
    `DeviceSnapshot` the link publishes. **Never add a getter that reads
    the session, and never a blocking-queued call in either direction** —
    the first is a race, the second puts the UI back in the machine's way
    and deadlocks against the thread join at shutdown. A verb's `bool`
    means "it went out"; the interlock's verdict arrives afterwards as
    `safetyEvent`. Per-G-code-line signals do not cross the boundary
    either: `protocolLine` is mirrored only while no job streams, and a
    view reads [`DeviceConsoleLog`](src/machine/controller/DeviceConsoleLog.hpp)
    on its own clock instead — as epoch milliseconds and UTF-8 bytes, so
    neither the timezone lookup nor the UTF-16 transcode a console wants
    happens on the device thread. The MAIN thread is not on the device's
    path at all, including for the virtual machine:
    [`SimulatorEngine`](src/machine/simulator/SimulatorEngine.hpp) runs on
    `hazor-sim-bridge` and hands the firmware's bytes straight to
    `hazor-device`. And because queued means LATE, every fact
    carries the **session epoch** it belongs to (`MachineController::
    m_sessionEpoch`, handed to `DeviceLink::open()`/`close()`): a new signal
    on that boundary takes the epoch as its last parameter and its slot
    drops anything that does not match, or the next machine inherits the
    last one's position, state and job outcome.

15. **The automation surface may plan, never execute.** `ToolCatalog` /
    `ToolExecutor` (invariant 7) may register CAM *planning* operations
    (create an operation, assign objects, set parameters, generate a
    toolpath, estimate time). **Never register a tool that connects, jogs,
    homes, frames, fires, or submits a job** — a local HTTP server
    ([`McpServer`](src/mcp/McpServer.cpp)) that can move a gantry or fire a
    laser is a different class of thing from one that can apply a blur, and
    needs an explicit, separately-designed opt-in if that is ever wanted.

---

## 6. Code style

Match the surrounding file; the codebase is consistent.

- **Formatting:** 4 spaces, no tabs. No `.clang-format` in the repo — do not
  reformat existing code, and never reformat code you are not otherwise editing.
- **Headers:** `#pragma once`, forward-declare instead of including where it
  works, project includes (`"core/Document.hpp"`) before Qt/OpenCV/std.
- **Naming:** `PascalCase` types and file names, `camelCase` functions and
  variables, `m_` prefix for members, `k` prefix for file-scope constants
  (`kGroupFboPoolCap`), lowercase namespaces (`core`, `blendmath`, `blend`).
- **Comments explain *why*, not *what*.** This codebase documents hard-won
  reasoning (coordinate conventions, cache-invalidation pitfalls, Qt/GL
  quirks) in dense block comments. Preserve them; when you change the
  behaviour they describe, update them in the same edit.
- **Qt idioms:** signals/slots for cross-module notification, `QImage`
  `Format_RGBA8888` for layer pixels and `Format_ARGB32_Premultiplied` for
  compositing stages, `QSettings` for persistence.
- **Keep diffs minimal and scoped.** No opportunistic refactors, no renames, no
  dependency additions without being asked.

---

## 7. Git conventions

- **Branches:** `main` is the default branch and committing straight to it is
  fine. Use a topic branch only when the user asks for one.
- **Commits:** Conventional Commits with a subsystem scope, as in the existing
  history:

  ```
  fix(render): rebuild composite caches on layer sync so loaded layers aren't invisible
  feat(MCP): MCP settings
  docs(render): the render path
  ```

  Common scopes: `render`, `MCP`, `brush`, `ui`, `ai`, `io`, `color`, `core`,
  `build`. Subject in imperative mood, lower case, no trailing period. Explain
  *why* in the body when the change is not self-evident.
- **One logical change per commit.** Do not mix a fix with unrelated cleanup.

---

## 8. Documentation expectations

Update docs in the same change as the code:

| You changed | Also update |
|---|---|
| Render pipeline, compositors, blend spec, sampling | [`docs/RENDER-PIPELINE.md`](docs/RENDER-PIPELINE.md) |
| Dependencies, CMake options, build steps | [`docs/BUILD.md`](docs/BUILD.md) |
| MCP endpoints, tool schemas, default port | [`docs/MCP.md`](docs/MCP.md) |
| User-visible features | [`README.md`](README.md) |

---

## 9. Working agreement

- **Investigate before editing.** `grep` for the real call sites; this codebase
  has several near-identical coordinate/transform chains and editing the wrong
  one silently breaks another path.
- **Report honestly.** If the build fails, paste the error. If part of the task
  was skipped or blocked, say which part and why. Never claim verification that
  did not happen — and given rule 1, "I ran it and it looks right" is never a
  valid claim here.
- **Ask only when it matters.** Resolve routine ambiguity with a sensible
  default and state the assumption; stop and ask when two readings of the
  request lead to materially different work.
- **Use markdown links for code references** so they are clickable:
  `[DocumentCompositor.cpp:93](src/renderer/DocumentCompositor.cpp#L93)`.

---

## 10. Where to look first

| Task | Entry points |
|---|---|
| Canvas looks wrong / blurry / stale | [`GPUViewport.cpp`](src/renderer/GPUViewport.cpp), [`GPUViewport_Shaders.cpp`](src/renderer/GPUViewport_Shaders.cpp), [`DocumentCompositor.cpp`](src/renderer/DocumentCompositor.cpp), [`ProjectionCache.cpp`](src/renderer/ProjectionCache.cpp) |
| Zoom / pan / input mapping | [`CanvasView.cpp`](src/renderer/CanvasView.cpp), [`ViewportCamera.cpp`](src/core/ViewportCamera.cpp), [`CanvasInputMapper.hpp`](src/renderer/CanvasInputMapper.hpp) |
| Blend mode / opacity / mask semantics | [`BlendRules.hpp`](src/renderer/BlendRules.hpp) + [`BlendMath.hpp`](src/renderer/BlendMath.hpp) + [`BlendShaderLib.hpp`](src/renderer/BlendShaderLib.hpp) |
| Channels panel, channel view, channel editing | [`DocumentChannel.hpp`](src/core/DocumentChannel.hpp), [`ChannelView.cpp`](src/renderer/ChannelView.cpp), [`ImageController_Channels.cpp`](src/controller/ImageController_Channels.cpp), [`ChannelsPanel.cpp`](src/ui/ChannelsPanel.cpp) |
| Layer tree, groups, adjustments, effects | [`LayerTreeNode.hpp`](src/core/LayerTreeNode.hpp), [`Layer.hpp`](src/core/Layer.hpp), [`LayerEffect.cpp`](src/core/LayerEffect.cpp) |
| Undo/redo, merge, flatten, destructive ops | [`ImageController.cpp`](src/controller/ImageController.cpp), [`CommandHistory.cpp`](src/controller/CommandHistory.cpp) |
| Brush behaviour | [`BrushRenderer.cpp`](src/brush/BrushRenderer.cpp), [`BrushEngine.cpp`](src/brush/BrushEngine.cpp), [`DynamicsEvaluator.cpp`](src/brush/DynamicsEvaluator.cpp) |
| Filters and live preview | [`FilterProcessor.cpp`](src/processing/FilterProcessor.cpp), [`PreviewRenderer.cpp`](src/processing/PreviewRenderer.cpp) |
| Open / export / project files | [`ImageIO.cpp`](src/io/ImageIO.cpp), [`ProjectFileService.cpp`](src/io/ProjectFileService.cpp) |
| Trace Image (bitmap -> outlines), a trace that comes out wrong | [`ImageTracer.cpp`](src/trace/ImageTracer.cpp), [`TraceParams.hpp`](src/trace/TraceParams.hpp), [`ImageTraceDialog.cpp`](src/ui/image/ImageTraceDialog.cpp), `importTracedPaths()` in [`ImageController_Vector.cpp`](src/controller/ImageController_Vector.cpp). The upstream reference is Inkscape's `src/trace/` (same potrace, same two filters) |
| Vector import (SVG, DXF, PDF/AI, a new format) | [`VectorImportManager.cpp`](src/io/VectorImportManager.cpp), [`IVectorImportAdapter.hpp`](src/io/IVectorImportAdapter.hpp), [`src/io/import/`](src/io/import/), `importVectorDocument()` in [`ImageController_Vector.cpp`](src/controller/ImageController_Vector.cpp). PDF is the one format whose library is OPTIONAL and loaded at runtime — see [`PdfiumLibrary.hpp`](src/io/import/PdfiumLibrary.hpp) and "PDFium" in [`docs/BUILD.md`](docs/BUILD.md) before touching it |
| Colour management | [`src/color/`](src/color/) |
| Menus, panels, dialogs, shortcuts | [`MainWindow.cpp`](src/ui/MainWindow.cpp), [`MainWindow_Menus.cpp`](src/ui/MainWindow_Menus.cpp), [`src/ui/`](src/ui/) |
| Agent / automation surface | [`ToolCatalog.cpp`](src/tools/ToolCatalog.cpp), [`ToolExecutor.cpp`](src/tools/ToolExecutor.cpp), [`AgentController.cpp`](src/agent/AgentController.cpp), [`McpServer.cpp`](src/mcp/McpServer.cpp) |
| CAM planning, operations, toolpaths | [`Operation.hpp`](src/operations/Operation.hpp), [`Toolpath.hpp`](src/cam/Toolpath.hpp), [`JobSnapshot.cpp`](src/cam/JobSnapshot.cpp), [`ToolpathBuilder.cpp`](src/cam/ToolpathBuilder.cpp), [`OperationsPanel.cpp`](src/ui/OperationsPanel.cpp) |
| An image that burns wrong (too dark, wrong size, wrong line spacing) | [`RasterProcessData.hpp`](src/core/RasterProcessData.hpp), [`RasterConvert.cpp`](src/cam/raster/RasterConvert.cpp), `resolveRasterObject()` in [`JobSnapshot.cpp`](src/cam/JobSnapshot.cpp), [`ImageEditDialog.cpp`](src/ui/image/ImageEditDialog.cpp) |
| Preset library, materials, machine models, calculated presets | [`PresetTypes.hpp`](src/presets/PresetTypes.hpp), [`PresetStore.cpp`](src/presets/PresetStore.cpp), [`BuiltinPresetCatalog.cpp`](src/presets/BuiltinPresetCatalog.cpp), [`RuntimePresetGenerator.cpp`](src/presets/RuntimePresetGenerator.cpp), [`RuntimePresetService.cpp`](src/presets/RuntimePresetService.cpp), [`PresetManagerScreen.cpp`](src/ui/presets/PresetManagerScreen.cpp) |
| Machine profile, capabilities, controller backend, GRBL | [`MachineProfile.hpp`](src/machine/profile/MachineProfile.hpp), [`ControllerCapabilities.hpp`](src/machine/capabilities/ControllerCapabilities.hpp), [`IControllerBackend.hpp`](src/machine/controller/IControllerBackend.hpp), [`JobValidator.cpp`](src/machine/jobs/JobValidator.cpp), [`Spooler.cpp`](src/machine/execution/Spooler.cpp), [`MachineController.cpp`](src/machine/execution/MachineController.cpp), [`src/controller/backends/grbl/`](src/controller/backends/grbl/) |
| A job that streams slowly, stalls, or holds itself | [`DeviceLink.cpp`](src/machine/execution/DeviceLink.cpp) (the device thread, invariant 14), `pumpJobStream()`/`noteStarvation()` in [`GrblSession.cpp`](src/controller/backends/grbl/GrblSession.cpp), [`DeviceConsoleLog.hpp`](src/machine/controller/DeviceConsoleLog.hpp) |
| Machine discovery/recognition, the wizard's Connect step | [`MachineDiscovery.cpp`](src/machine/discovery/MachineDiscovery.cpp), [`GrblIdentifier.cpp`](src/controller/backends/grbl/GrblIdentifier.cpp), [`DeviceDiscovery.cpp`](src/machine/transport/DeviceDiscovery.cpp), [`MachineWizardScreen.cpp`](src/ui/machine/rml/MachineWizardScreen.cpp) |
| Add Machine / Edit Machine screens, their markup or design system | [`MachineWizardScreen.cpp`](src/ui/machine/rml/MachineWizardScreen.cpp), [`MachineEditScreen.cpp`](src/ui/machine/rml/MachineEditScreen.cpp), [`MachineFormModels.cpp`](src/ui/machine/rml/MachineFormModels.cpp), [`src/resources/rmlui/machine/`](src/resources/rmlui/machine/), [`hazor.rcss`](src/resources/rmlui/hazor.rcss) |
| An RmlUi screen that will not open, render, or take input | [`RmlUiView.cpp`](src/ui/rmlui/RmlUiView.cpp), [`RmlUiRuntime.cpp`](src/ui/rmlui/RmlUiRuntime.cpp), [`RmlUiMarkup.cpp`](src/ui/rmlui/RmlUiMarkup.cpp), [`RmlUiElements.cpp`](src/ui/rmlui/RmlUiElements.cpp) |
| Burn view (Machine/Job panels, `ViewMode`) | [`MachinePanel.cpp`](src/ui/MachinePanel.cpp), [`JobProgressPanel.cpp`](src/ui/JobProgressPanel.cpp), `MainWindow::setViewMode()`/`panelDocks()` in [`MainWindow.cpp`](src/ui/MainWindow.cpp) |
| Preview, virtual machine window, live monitor | [`MachineViewport.cpp`](src/ui/viewport/MachineViewport.cpp), [`PreviewWindow.cpp`](src/ui/preview/PreviewWindow.cpp), [`VirtualMachineWindow.cpp`](src/ui/machine/VirtualMachineWindow.cpp), [`LiveMonitorWindow.cpp`](src/ui/machine/LiveMonitorWindow.cpp), `MainWindow::openPreviewWindow()` |
| Offline simulation (the Preview's timing) | [`OfflineSimulator.cpp`](src/machine/simulator/OfflineSimulator.cpp), [`sim_trace.c`](src/machine/simulator/sim_trace.c), [`SimulationTimeline.cpp`](src/machine/simulation/SimulationTimeline.cpp), [`SimulationBuilder.cpp`](src/machine/simulation/SimulationBuilder.cpp) |
