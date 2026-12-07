# Hazor Burn

**Hazor Burn** is a native, cross-platform desktop application for preparing and
running GRBL laser cutting and engraving jobs. Built in C++20 with Qt 6, OpenGL
3.3, and OpenCV, it pairs a full vector and raster canvas with an integrated CAM
pipeline, machine controller, and physics-accurate job preview.

🌐 **Website & Documentation:** https://rincolabs.org/projects/hazor-burn/

---

## Highlights

- **Design & Vector Preparation** — Layered documents with non-destructive undo,
  Pen/Node Bézier editing, shapes, boolean path operations, Offset Shapes,
  Grid/Radial Arrays, Material Test matrices, duplicate path cleanup, editable
  text-as-toolpath, Inkscape-style transform handles, snapping, and millimetre
  SVG/DXF/PDF/AI import and SVG export.
- **Operations & Image Engraving** — Process-and-mode operations (`Cut`, `Score`,
  and `Engrave` across Line, Fill, Fill Offset, and Image Raster), Clipper2 kerf
  compensation, non-destructive image adjustment + dithering (*Prepare Image*),
  bitmap-to-vector tracing (*Trace Image*), inner-first cut planning, and
  optional shared-edge deduplication.
- **GRBL Control, Validation & Simulation** — Direct serial/network control for
  GRBL 1.1 with pre-flight safety checks, live console,
  **Go To Position** canvas tool, confirm-before-firing **Burn** workspace, and
  three ways to watch a job: an accelerated embedded-firmware **Preview**, the
  live **Virtual Machine**, and **Live Monitor**.

---

## Building & Testing

Dependencies are prebuilt under `3rdparty/targets/<target>`. Build and run the
headless test suite through the project scripts:

```bash
./scripts/build.sh          # Debug host build
./scripts/tests.sh          # Build headless unit tests
./scripts/run-tests.sh      # Run unit tests via ctest
```

See [docs/BUILD.md](docs/BUILD.md) for dependency details, cross-compilation,
and packaging (`AppImage`, Windows ZIP, macOS bundle).

---

## Documentation

| Topic | Document |
|---|---|
| Vector, layout, import/export, and canvas design tools | [docs/DESIGN-TOOLS.md](docs/DESIGN-TOOLS.md) |
| Operations, toolpath pipeline, image prep, GRBL control, and previews | [docs/LASER-WORKFLOW.md](docs/LASER-WORKFLOW.md) |
| Physically tested machines and how to submit yours | [docs/TESTED-MACHINES.md](docs/TESTED-MACHINES.md) |
| Physical hardware validation checklist & test card | [docs/hardware-test/README.md](docs/hardware-test/README.md) |
| Dependencies, build targets, and packaging | [docs/BUILD.md](docs/BUILD.md) |
| CPU/GPU compositor and render pipeline | [docs/RENDER-PIPELINE.md](docs/RENDER-PIPELINE.md) |
| Smart Objects data model and storage | [docs/SMART-OBJECTS.md](docs/SMART-OBJECTS.md) |
| Local HTTP MCP tool server | [docs/MCP.md](docs/MCP.md) |
| Contributor and AI agent guide | [AGENTS.md](AGENTS.md) |

---

## Tested Machines

See [docs/TESTED-MACHINES.md](docs/TESTED-MACHINES.md) for the list of laser
machines that have already been tested with **Hazor Burn**.

If you test Hazor Burn on your own machine (you can use the
[hardware validation test](docs/hardware-test/README.md) or open it directly in
the app via **Help → Open Hardware Test Project**), please post your results in
[GitHub Issues](https://github.com/rincolabs/hazor-burn/issues) so we can keep
the list updated.

---

## Current Scope & What's Next

**Supported today:** GRBL-family controllers (`grbl 1.1`, `grblHAL`).
The controller architecture isolates compilation, transport, and execution so
additional families can be added cleanly.

**Next up:**
- Supervised validation on physical hardware (axis/origin combinations, feed
  hold behaviour, and `grblHAL` dialect)
- Material library and Z-stepped multi-pass cuts
- Ruida and galvo controller backends once hardware is available to test against

---

## License

GPL-3.0. See [LICENSE](LICENSE).
