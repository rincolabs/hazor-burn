# Laser Workflow & CAM Pipeline

This document describes Hazor Burn's operation model, workspace panels,
toolpath generation, image preparation and tracing, machine control, safety
checks, and job visualization.

For vector design and preparation tools on the canvas, see
[DESIGN-TOOLS.md](DESIGN-TOOLS.md).

---

## Operations Model

Operations live alongside design layers in the document and reference objects by
stable `ObjectId`—reordering or renaming layers never breaks an assignment.

### Process vs. Mode

An operation's identity is split into a **process** (what the pass is for) and a
**mode** (the strategy that executes it):

| Process | Allowed Modes | Notes |
|---|---|---|
| **Cut** | Line | Vector contour with kerf compensation |
| **Score** | Line | Vector contour without kerf |
| **Engrave** | Line, Fill, Fill Offset, Image Raster | Switchable on the card without rebuilding the operation |

- **Semantic colours:** Each operation gets a persistent semantic colour
  (one palette per identity, with distinct hues for Engrave's four modes and
  stable lighter variants for repeated operations), synchronized across
  Operation Flow, Quick Operations, canvas chips, and CAM mode.
- **Mode-gated parameters:** Operations expose only parameters the pipeline
  honours, gated on the active mode:
  - **Shared (all modes):** passes, max power, speed, power mode (`M3`/`M4`),
    and air assist (emitted as `M8`/`M9` only when supported by the controller).
  - **Line:** kerf width and direction (auto from contour role, or forced
    inward/outward), cut direction, overcut, perforated cutting (cut/skip length
    along the path), and piercing/settling pause at each end.
  - **Fill:** line interval, continuous hatch angle, and cross-hatch.
  - **Image Raster:** interval, scan pattern, overscan, and min power (the low
    end of a Grayscale or Halftone burn range, with max power at the darkest
    pixel).
- **Separation of image prep and burn power:** How an image becomes burn
  intensities lives on the image object itself (in **Prepare Image for
  Engraving**), so swapping or duplicating operations never redefines the photo.
  The power range (`min power`–`max power`) lives on the operation.
- **Presets & Quick Operations:** Operation cards show mid-job shortcuts; the
  full parameter set is edited once per material in the Preset Manager's
  operation form, and applying a preset copies it field-for-field. A
  theme-aware **Quick Operations** strip beside the canvas mirrors existing
  operations and toggles the selected layer's membership with one checkbox.

---

## Workspace Panels & Controls

A persistent footer tab bar above the viewport status bar opens, closes, and
switches the shared bottom-panel area between **Operation Flow**, **Machine**,
and **Console**.

### Operation Flow

- Header actions: Add, Delete, Frame, Preview, Burn, and collapse.
- Cards can be reordered by dragging their title row and expose settings,
  assignment, ordering, enable/disable, and deletion in their context menu.
- Cards read left to right, and that order **is** the execution order down to
  the G-code. A disabled card keeps its place in the sequence and is skipped.

### Console

- Mirrors controller traffic with type filters, optional timestamps,
  auto-scroll, and an error counter.
- Displays one line per row (selectable, with Copy / Select All / Clear on its
  context menu and full text on hover for long lines).
- Provides command history plus guarded G-code and `$` command entry.

### Machine Panel

Acts on the connected device only (profiles, work areas, and machine origins
live in Machine Manager):

- Select a registered machine and connect/disconnect.
- Read controller, port, work area, state, and live `X`/`Y`/`Z` position.
- Jog `X`/`Y`/`Z` at a chosen step and feed rate, home, unlock, set and return
  to the user origin, go to a saved position (picked from the Preset Manager in
  selection mode), test-fire for focus, or stop and reset.
- Every motion/control action is disabled while a job owns the controller's
  channel.

### Go To Position Tool

- Click anywhere on the canvas to move the head (beam off) to that bed
  coordinate at the Jog speed set in the Machine panel (one shared speed field).
- Sent as an absolute jog so no modal `G1`/`F` state is left behind and the move
  stays cancellable.
- The reticle previews the work-space coordinates—or explains why the move is
  unavailable (no machine selected, disconnected, alarmed, job active, or point
  outside the usable work area).
- An unhomed machine with limit switches warns instead of blocking, matching
  the job validator.
- Leaves the document untouched and creates no undo entry; keeps the last sent
  target marked while active. The Machine tab's **Go to position** action uses
  the exact same move logic for saved machine positions.

### Burn Workspace

Clicking **Burn** in Operation Flow opens a confirm-before-firing dialog rather
than streaming immediately:

- Shares the live canvas renderer with the Virtual Machine window and Live
  Monitor.
- Provides Job controls (**Start Job** with confirmation, **Pause**, **Stop**),
  a 3×3 jog pad with selectable step, **Frame**, and **Unlock** (shown only when
  alarmed).
- Nothing reaches the machine until **Start now** is pressed in the
  confirmation panel; closing the dialog any other way submits nothing.

---

## Job Placement

Configured in the Machine tab and remembered per machine:

- **Start From:**
  - **Absolute Coords:** Cuts the design where it sits on the bed and ignores
    Job Origin.
  - **User Origin:** Aligns the Job Origin point to the user origin captured
    with **Set origin**. Kept in the application and drawn as a canvas
    crosshair—never written via `G10 L20`, leaving the machine's `G54` intact.
  - **Current Position:** Aligns the Job Origin point to the head's last
    reported position when the job starts.
- **Job Origin:** Nine-dot anchor selecting which point of the job's bounding box
  lands on the reference.
- **Single placement pass:** Placement is applied once to the built toolpath
  before validation, Frame, Preview, and Burn so all of them agree. An active
  plan on screen updates live when the user origin moves or the head jogs.
- **Validator checks:** Flags missing references (no user origin set, no head
  position reported yet) or stale references (an origin captured before a
  disconnect or reset, until re-homed or re-set), and checks job bounds at the
  actual execution position.

---

## Canvas Display Modes & Preview Overlays

- **Original vs. CAM mode:** Toggled from an icon button next to Fit Canvas in
  the status bar.
  - **Original:** Draws artwork exactly as created or imported.
  - **CAM (default):** Draws each object in its operation's semantic colour—solid
    contour for Cut, dashed for Score, thin outline + discreet dotted fill for
    Fill and Fill Offset, muted for disabled operations, and neutral for
    unassigned objects. Raster images show their **Prepare Image** output baked
    at the operation's DPI in black at each pixel's burn intensity.
  - Both modes share one canvas, selection, and toolset; switching changes no
    geometry, style, operation assignment, export, or save data.
- **Operation chips:** Small coloured legend chips appear under the canvas
  selection frame and under each Layers row label in both modes via a shared
  semantic colour lookup.
- **Toolpath preview & origin marker:** In Prepare and Burn modes, the canvas
  overlays cuts in operation colour, raster lit pixel runs, travel moves, and
  the machine bed with its home corner and axis arrows. A persistent,
  non-selectable origin marker follows zoom/pan with screen-sized `+X`/`+Y`
  arrows so mirrored origin or axis settings are obvious before cutting.

---

## Toolpath Pipeline & Geometry Generation

- **Pipeline:** Machine-independent `resolve → generate → sequence` pipeline in
  work-space micrometres, paired with a GRBL backend (`grbl 1.1` and
  `grblHAL` as dialect-table entries) featuring modal-state minimization, staged
  connection handshake, character-counting flow control, and a resumable
  spooler (`pause`/`resume`/`stop`).
- **Mode generators:**
  - **Cut:** Clipper2-backed kerf compensation.
  - **Score / Engrave Line:** Vector contours without kerf.
  - **Engrave Fill:** Even-odd scanline interior hatching.
  - **Engrave Fill Offset:** Concentric inset contours.
  - **Engrave Image Raster:** 10 dither kernels ported from MeerK40t /
    hitherdither plus horizontal or vertical scanning (unidirectional or
    bidirectional).
- **Raster sampling & power modulation:** Images resample to `25.4 mm / DPI`
  from the layer's adjusted pixels. Grayscale and Newsprint modes modulate `S`
  per pixel run; the validator warns unless the operation uses dynamic (`M4`)
  power mode.

---

## Prepare Image & Trace Image

### Prepare Image for Engraving

Reachable by double-clicking an image layer, from an Image operation card, or
via `Image ▸ Edit Image for Engraving`:

- Non-destructive adjustment stack (Exposure, Brightness, Contrast, Levels,
  Curves, Grayscale, Hue/Saturation, Colour Balance) feeding a Raster Processing
  node (**Threshold**, **Grayscale**, **Ordered**, **Error Diffusion**, or
  **Newsprint**) with **Sharpen** and **Denoise** pre-filters.
- Includes an Original/Processed split view and histogram.
- Previews at the operation's own DPI using the exact conversion path used by
  toolpath generation, so what you see matches what burns.
- `Cancel` leaves the image untouched; `Apply` is a single Undo step.

### Trace Image

Reachable via `Image ▸ Trace Image` in the same frameless pan/zoom dialog:

- Live traced vector preview over the bitmap as sliders move, plus
  Image/Bitmap and split views.
- Brightness cutoff (line art, logos, stencils), Canny edge detection
  (photographs), pre-blur for compressed sources, and potrace controls (*Ignore
  less than*, *Smooth corners*, *Optimize*).
- Each traced part arrives as a `CompoundPath` group (preserving holes) placed
  directly over the source pixels in one Undo step; the original bitmap remains
  intact underneath for hybrid engrave-and-cut jobs.

---

## Cut Planning & Optimization

Planning sequences the built toolpath per operation (never reordering across
operation cards, so Preview, Virtual Machine, and physical Burn match the
Operation Flow strip):

- **Inner-first ordering:** Cuts holes before the outer contours that would let
  a part drop loose.
- **Travel minimization:** Greedy nearest-neighbour ordering within each
  operation, plus a time/distance estimate shown beside Submit.
- **Remove overlapping lines (optional):** Off by default; tolerance and
  thresholds live in `Settings > Optimization`. When parts are butted edge to
  edge, shared edges are burned once instead of twice without altering canvas
  geometry. Scoped to one operation and one pass—multi-pass jobs and
  score-then-cut on the same line keep every pass—and Preview reports how much
  shared edge was removed.

---

## Machine Profiles, Validation & Safety

- **Machine profiles:** Store bed dimensions, origin corner (named for the
  canvas corner, defaulting to bottom-left), axis inversion/swap, and transport.
  Manual jog arrows, reported head position, travel sequencing, framing, and
  compiled jobs all share this same profile transform.
- **Pre-flight validator:** Checks job bounds (bed minus margin inset at the
  home corner), speed (against profile limit or detected `$110`/`$111`), power
  range, `$30`/`$32`, alarm state, connection, bed vs. `$130`/`$131` travel
  limits, `$23` vs. profile axis orientation, `G54`/`G92` offset reachability,
  and assigned objects that resolve to empty geometry.
- **Execution safeguards:**
  - Any `error:` or `ALARM` reply mid-job halts the stream and faults the job.
  - Disconnect stops the controller before releasing the port.
  - Jog, home, and frame are refused while a job streams; Frame requires a
    validated plan; a second Submit during a run is refused.
  - Job preamble asserts `M5`/`G21`/`G90`/`G94`/`G54` before the first move.
  - Submit always re-plans from the live document so stale plans cannot run.
  - Unresponsive controllers fault the run rather than hanging in `"Running"`.
  - `Unlock` clears controller alarms.

---

## Job Visualization

Three windows share the same machine-bed canvas (`MachineViewport`), differing
only in where motion data comes from. None carries machine controls—jog, home,
frame, connect, start, pause, and stop stay in the Machine panel, and closing
any visualization window leaves hardware untouched:

- **Preview:** Pre-calculates the run by streaming the real G-code through the
  embedded grblHAL firmware as fast as the host allows (~130 ms for a 56 s job)
  using the firmware's own acceleration, junction speeds, and lookahead (so a
  5 mm move at 6000 mm/min takes the real 0.14 s rather than a naive 0.05 s).
  Plays back on a scrubbable timeline up to 16×, starting from the reported
  head position (or job reference offline).
- **Virtual Machine window:** Runs the embedded grblHAL firmware live, animated
  from the stepper ISR trace in the commanded work frame net of controller
  offsets.
- **Live Monitor:** Follows a physical machine using status reports already
  collected by the active session (no extra connection or polling; interpolates
  only between reported positions, never ahead of the controller).

Shared viewing options above the work area:

- **Overlay toggle:** Shows faint planned trajectory, rapids, and pending raster
  images ahead of the beam, or hides them to show only burned marks.
- **Appearance (`Dark` / `Wood`):** `Dark` gives an instrument view; `Wood`
  renders scorch-brown-to-char burns on a board. Independent of the application
  theme and remembered across sessions. Every mark follows commanded power per
  pixel and per cut (distinguishing binary dither from modulated grayscale),
  though feed rate is not yet modelled in burn darkness.

---

## Current Scope & Known Gaps

- **GRBL only:** GRBL (`grbl 1.1`, `grblHAL`) is the only
  implemented controller family. Ruida and galvo backends are accommodated by
  the backend interfaces (see [`AGENTS.md`](../AGENTS.md) §5, invariant 12) and
  will be built when hardware is available for validation.
- **Known raster gaps:** Rotated images currently engrave as their axis-aligned
  bounding box, and laser-spot overlap compensation is not yet implemented.
- **Phase 5 items:** 2-opt travel refinement, additional raster traversals
  (crosshatch, diagonal, spiral), path modulators (tabs, dashes), and a
  material library.
