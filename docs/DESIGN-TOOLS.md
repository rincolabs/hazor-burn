# Design & Vector Tools

Hazor Burn builds on the Hazor Studio Qt/OpenGL canvas, layered document model,
and non-destructive history. This document covers the design, vector, layout,
and interchange features available on the canvas before work reaches an
operation.

For the CAM pipeline, operation model, and machine execution, see
[LASER-WORKFLOW.md](LASER-WORKFLOW.md).

---

## Foundation & Scope

- **Core stack:** C++20, Qt 6 Widgets, OpenGL 3.3 Core rendering, and OpenCV 4
  image processing.
- **Document model:** Layered raster and vector document with non-destructive
  undo/redo history.
- **Packaging & targets:** Linux and Windows dependency layouts (with macOS
  target directories kept for future prepared SDKs), plus AppImage, Windows
  ZIP, and macOS bundle packaging paths. See [BUILD.md](BUILD.md).
- **Intentionally excluded Studio stacks:** PSD, camera RAW, local ONNX
  inference, Real-ESRGAN, and embedded Qt WebEngine are not part of Hazor Burn.
  Remote image-generation providers remain independent of those local runtimes.

---

## Layers, Groups & Selection Contexts

- **Layers organize, groups unite:** A Layer holds work (for example, *"all the
  3 mm parts"* or *"engraving"*) and is traversed by clicks instead of becoming a
  selectable, resizable object, so organizing a job never adds extra containers
  to click past. Layers round-trip with Inkscape's `inkscape:groupmode="layer"`
  in both directions.
- **Hierarchical objects and groups:** Clicking selects at the level currently
  being edited, double-clicking descends into a group, `Esc` climbs back out,
  and a group transforms as one unit without being ungrouped.
- **Selection vs. editing context:** A single click keeps the primary Move
  context for every layer type, while double-clicking a Text or Shape object
  opens its content-specific context until that edit mode is left.
- **Omitted raster tools:** Selection groups, Crop, Fill Bucket/Gradient, and
  Eyedropper remain implemented in the engine but are intentionally omitted from
  the lateral toolbar.

---

## Vector Drawing, Shapes & Path Operations

- **Pen & Node tools:** Editable SVG vector paths with Bézier handles and
  undoable node and segment operations.
- **Shapes:** Six direct Shape buttons in the lateral toolbar select Rectangle,
  Ellipse, Line, Polygon, Star, or Custom Shape while sharing the same Shape
  context bar.
- **Geometry-based path operations:** Real vector geometry operations (never
  raster masks):
  - Combine / Break Apart
  - Union / Difference / Intersection / Exclusion
  - Division, Cut Path, Reverse, and Object to Path
  - Offset Shapes (detailed below)

### Offset Shapes

Offset Shapes builds the body of a part out of the artwork on it: a contour at a
fixed distance in millimetres around everything selected—outward, inward, or
both—with round, sharp, or bevelled corners.

- Overlapping offsets **merge**, so the letters of a name come out as one
  cuttable body rather than one outline per letter.
- Holes automatically move opposite to the outline around them, so a ring grows
  outward while its hole closes in.
- Open paths (such as a signature or single drawn stroke) are outlined into a
  closed ribbon twice the distance wide instead of being skipped.
- The original artwork is kept by default and the new outline lands behind it,
  ready to assign to a Cut while the artwork engraves—a keychain in two
  gestures.
- A live preview on the canvas follows the distance as it is typed, and the
  entire operation is a single Undo step.

---

## Production & Cleanup Tools

### Array

Turns one part into a sheet or ring of parts. Ask for a quantity rather than a
manual layout:

- **Grid:** Fills each row as wide as the material allows before starting the
  next and reports what it resolved to (e.g., `"20 parts · 7 per row"`). Spacing
  is given as free material between parts rather than centre-to-centre pitch—zero
  butts parts edge to edge so **Remove overlapping lines** can burn the shared
  edge once instead of twice. Stops when the material runs out.
- **Radial:** Wraps copies around a centre using a bolt-circle radius and an arc
  sweep that spreads parts evenly over the arc, so changing quantity refills the
  same ring rather than expanding past it. Copies can rotate with the ring (for
  a rosette) or stay upright (for a circle of tags whose text must stay
  readable). A ring is always created whole and warns if it reaches past the
  bed edge.
- **Operation inheritance & undo:** The original never moves, and every copy
  joins the exact operations the original belongs to. A live canvas overlay
  previews the slots before anything is created, and the whole sheet is one
  Undo step.

### Material Test

Burns the calibration matrix every material needs before a real job:

- Pick two of **speed**, **power**, **passes**, or **interval** for columns and
  rows (e.g., speed × power, power × passes, or interval × speed).
- Each cell becomes its own Operation at that cell's values, keeping the
  Operation Flow card and the sheet in agreement on every recipe.
- Axis values are burned as labels beside the rows and columns so you can read
  the winning cell directly off the material.
- Up to 100 cells per matrix, created in a single Undo step.

### Delete Duplicates

Finds paths stacked directly on top of another path and removes the copies,
keeping one:

- Catches identical contours even when written with a different start vertex or
  opposite winding direction (common in CAD exports), while ignoring position so
  grids of identical parts are left untouched.
- Prevents double-burning the same contour (which scorches edges and doubles cut
  time).
- Runs on the current selection or, when nothing is selected, on the whole
  document, and is offered automatically after an import if duplicates are
  detected.
- Any operation pointing at a removed duplicate is automatically re-pointed to
  the surviving copy so cleanup never drops geometry from a job.

---

## Text for Cutting & Engraving

- **Direct operation assignment:** A Text object can be assigned directly to
  Cut, Score, or Engrave with no conversion step, and stays fully editable
  afterwards—changing wording or font updates the toolpath automatically.
- **True glyph geometry:** Uses the real glyph outlines drawn on the canvas
  (including kerning, ligatures, accents, alignment, leading, and inner counters
  such as `A`, `B`, `O`, `8`), so a filled `O` engraves as a ring rather than a
  solid disc.
- **Explicit conversion:** **Object to Path** converts a Text object into
  editable contours in place while preserving position, style, and operation
  assignments; a single Undo restores the editable text.
- **Missing font protection:** A font requested by the document that is not
  installed on the system is reported before the job runs—substitute outlines
  are never sent to the laser silently.

---

## Canvas Transforms, Handles, Grid & Snapping

- **Transforms & alignment:** Transform, align, and distribute from the canvas
  or numeric millimetre fields with a nine-position reference point.
- **Inkscape-style dual handle modes:** On a single selection frame, the first
  click shows **scale** handles; clicking the selection again swaps to
  **rotate** (curved corner arrows rotating about the frame centre) and
  **skew** (double side arrows with the opposite side anchored); clicking again
  returns to scale. `Alt` pivots either gesture about the frame centre; `Shift`
  snaps angles to 15°.
- **Canvas Properties:** Controls for an undoable document background colour and
  configurable reference-grid visibility, spacing, and colour.
- **Snapping:**
  - **Snap to Grid:** Snaps to the reference grid's millimetre spacing, origin,
    and per-axis pitch; works independently of grid visibility so a hidden grid
    still snaps.
  - **Snap to Objects:** Snaps to centres, bounding-box corners and edges, real
    path nodes, nearest point on a line or Bézier curve, and path crossings.
  - Capture distance is measured in screen pixels (consistent feel at any zoom),
    and competing references resolve by type priority rather than distance alone
    so grid and object snapping never fight over a drag.
  - Both modes toggle from the Status Bar and `View > Snap`; holding `Alt`
    temporarily suspends snapping for the current gesture without changing any
    toggle. Applies to Move, Transform/Resize (only dragged edges snap; the
    anchor stays fixed), Rectangle/Ellipse creation, Pen drawing, and Node
    editing.

---

## Vector Import & Export

One unified importer powers `File > Import Vector` and drag-and-drop, placing
files in millimetres:

| Format | Details |
|---|---|
| **SVG** | Preserves `<g>` nesting, subpaths, Bézier curves, fill rules, and `inkscape:groupmode="layer"` |
| **DXF** | Layers arrive as layers, `$INSUNITS` honoured, bulged polylines kept as true arcs, and cubic splines converted exactly rather than sampled |
| **PDF & `.ai`** | PDF and PDF-compatible Illustrator `.ai` files; honours page cropping and `/Rotate`, imports Form XObjects as groups, and preserves Bézier curves |

- **Sizing & unsupported entities:** A file that declares its physical size is
  placed at that size; one without physical units is fitted to the document.
  Entities a laser cutter cannot follow (text in imported vector files,
  dimensions, hatches, gradients) are reported rather than silently
  approximated.
- **SVG Export:** Exports drawings in millimetres so artwork round-trips at its
  stated physical dimensions.
