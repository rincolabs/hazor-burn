# Hazor Burn — Physical Hardware Validation Test

A self-contained hardware validation suite for testing **Hazor Burn** on real GRBL / grblHAL laser cutters — from **zero-risk dry runs (laser off)** to a **single-burn all-in-one test card** covering vector cutting, kerf, fill, live transforms, raster engraving, and safety controls.

## Quick Start

1. Open [`hazor-burn-hardware-test.hburn`](./hazor-burn-hardware-test.hburn) (`140 × 150 mm`) in Hazor Burn.
2. Connect your machine and finish **Part 1 (Dry Checks — Laser Off)** below.
3. Adjust speed and power in the **Operations** panel for your laser and sacrificial material (cardboard, cardstock, or thin MDF/plywood).
4. Enable **Settings → Optimization → Remove Overlapping Lines** (optional, validates operation 6 in the same run).
5. Run **Preview** → **Frame** → **Burn** — all 8 operations are ordered and spaced to run in **one single Burn**.

### Files

| File | Size | Purpose |
|---|---|---|
| [`hazor-burn-hardware-test.hburn`](./hazor-burn-hardware-test.hburn) | `140 × 150 mm` | Ready-to-run all-in-one project (vectors + live rotation/skew + dither & grayscale rasters + 8 pre-configured operations). |
| [`hazor-burn-hardware-test.svg`](./hazor-burn-hardware-test.svg) | `140 × 100 mm` | Raw vector-only SVG (6 layers, no `<text>`) for testing direct SVG true-scale import. |

> **Safety first:** wear goggles rated for your laser's wavelength, keep E-Stop / power cutoff within reach, and verify speed/power before burning — the saved parameters (`PowerMode::Default`) are generic starting points only.

---

## All-in-One Card Layout (`140 × 150 mm`)

```text
+---------------------------------------------------------------+  y = 0 mm
|  +------------------+   +-------------+   +-------+           |
|  |  50x50 mm Cut    |   | 30x20 R4    |   |  (O)  | Backlash  |
|  |   "F"    (O)     |   | Fill Offset |   |  + +  | Ø16+Cross |
|  |  |__|__|__|__|   |   +-------------+   +-------+           |
|  |  40 mm Ruler     |                                         |
|  +------------------+   +---------+---------+                 |
|                         | 25x25   |  25x25  | Shared Edge     |
|  +------------------+   |   Cut   |   Cut   | (x = 95 mm)     |
|  | (o) [  ]  ( O )  |   +---------+---------+                 |
|  | 50x25 Inner-First|   +------+   +------+                   |
|  +------------------+   |20x20 |   |20x20 | Kerf 0 vs 0.2 mm  |
|                         |Kerf 0|   | (O)  | (Auto Outer+Hole) |
|                         +------+   +------+                   |
| ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─  |  y ≈ 97 mm
|  +------------+  +------------+  +------------+               |
|  |   36x36    |  |   36x36    |  |   28x28    |               |
|  |   Raster   |  |   Raster   |  |   [/  /]   | Live 18° Rot  |
|  |   Dither   |  | Grayscale  |  |  Ref Box   | + 0.30 Skew   |
|  |  + Frame   |  |  + Frame   |  |            |               |
|  +------------+  +------------+  +------------+               |
+---------------------------------------------------------------+  y = 150 mm
```

### Pre-Configured Operations (Execution Order `1 → 8`)

Engravings run first, scores second, and cuts last so no part drops out before engraving completes.

| # | Operation | Mode | Default Speed / Power | What It Tests |
|---|---|---|---|---|
| 1 | `1. Engrave Fill` | Engrave / Fill | `50 mm/s` · `25%` (`127 DPI`) | **"F"** orientation (no X/Y flip) + hollow **"O"** ring (hole stays unfilled) |
| 2 | `2. Engrave Fill Offset` | Engrave / Fill Offset | `50 mm/s` · `25%` (`127 DPI`) | Concentric inset rings on `30 × 20 mm` (`R4`) pill |
| 3 | `3. Raster Dither` | Engrave / ImageRaster | `60 mm/s` · `30%` (`254 DPI`, `2 mm` overscan) | Floyd-Steinberg dither, bidirectional scan alignment, overscan, streaming |
| 4 | `4. Raster Grayscale` | Engrave / ImageRaster | `50 mm/s` · `5–40%` (`254 DPI`, `2 mm` overscan) | `M4` dynamic power modulation (continuous gradient + 5-step wedge) |
| 5 | `5. Score Calibration` | Score / Line | `40 mm/s` · `20%` | `40 mm` ruler, `Ø 16 mm` backlash circle, **exact 36×36 mm raster alignment frames**, and **live rotated (18°) + skewed (0.30) rectangle** |
| 6 | `6. Cut Shared Edge` | Cut / Line | `10 mm/s` · `80%` (Kerf `0`) | **Remove Overlapping Lines** — center line at `x = 95 mm` cut once |
| 7 | `7. Cut Main` | Cut / Line | `10 mm/s` · `80%` (Kerf `0`) | `50 × 50 mm` scale square, **Inner-First** `50 × 25 mm` plate (3 holes before outer), `20 × 20 mm` Kerf-0 reference |
| 8 | `8. Cut Kerf 0.2mm` | Cut / Line | `10 mm/s` · `80%` (Kerf `0.2 mm` Auto) | Outer `20 × 20 mm` compensates outward (+0.1 mm/side); `Ø 10 mm` hole compensates inward (−0.1 mm radius) |

---

## Part 1 — Dry Checks (Laser Off)

### 1. Discovery & Controller Connection
- [ ] **Add Machine → Discover:** plug in USB, run discovery, confirm port, baud rate, and firmware (`GRBL 1.1` / `grblHAL`).
- [ ] **Handshake & parameters:** connect in **Machine** panel and check state (`Idle`/`Alarm`), bed size (`$130`/`$131`), max feed (`$110`/`$111`), max power (`$30`), Laser Mode (`$32=1`), homing dir (`$23`).
- [ ] **Firmware tab & Console:** read `$$` settings in *Edit Machine → Firmware*, send `?` and `$I` in **Console**, test history arrows and filters.

### 2. Homing, Alarms & Offsets
- [ ] **Homing (`$H`):** run **Home**, confirm travel direction to limit switches and UI clears unhomed warning.
- [ ] **Alarm & Unlock (`$X`):** verify validator blocks motion/Burn in `Alarm` and **Unlock** clears it.
- [ ] **Work Offsets (`G54`/`G92`):** if a leftover offset exists, confirm app flags it and clears it cleanly (`G10 L2 P1` + `G92.1`).

### 3. Manual Motion, Placement & Framing
- [ ] **Jog & Limits:** test `1 / 10 / 50 mm` jogs (`+X/-X/+Y/-Y` match canvas origin marker), speed changes (`600` vs `3000 mm/min`), and bed-limit refusal.
- [ ] **Go To Position & Saved Positions:** click 3–4 bed points with *Go To Position*, save a position in Preset Manager, jog away, and return accurately.
- [ ] **Test Fire (goggles on):** fire a minimal pulse (`1–3%`, `50–100 ms`) and confirm beam turns off immediately after duration.
- [ ] **Start From & Frame:** test **Absolute Coords**, **User Origin** (+ stale warning after reset/reconnect), **Current Position** with 9-dot **Job Origin**, and out-of-bounds warning/blocking.

---

## Part 2 — Single-Burn Hardware Test Card

Run [`hazor-burn-hardware-test.hburn`](./hazor-burn-hardware-test.hburn) (and interact with the UI — zoom/pan, **Live Monitor**, **Console** — while the rasters stream to stress-test the device thread):

### Scale, Orientation & Transforms
- [ ] **`50 × 50 mm` square & `40 mm` ruler:** measure with calipers/ruler — outer `50.0 × 50.0 mm`, ticks every `10.0 mm`.
- [ ] **Letter "F" & hollow "O":** **"F"** points right with open side down (no X/Y flip); inside of **"O"** is not hatched.
- [ ] **Backlash target (`Ø 16 mm` + crosshair):** circle is round, closes cleanly, and stays centered on the crosshair.
- [ ] **Live Rotation + Skew (`28 × 28 mm` bottom-right box):** tilted parallelogram matches the canvas preview inside the upright reference box.

### Vector Operations & Optimizations
- [ ] **Operation order (`1 → 8`):** executes strictly left-to-right (engaves → score → cuts).
- [ ] **Fill Offset (`30 × 20 mm` R4):** clean concentric inset rings.
- [ ] **Remove Overlapping Lines:** center edge between the two `25 × 25 mm` squares cuts **only once**.
- [ ] **Inner-First (`50 × 25 mm` plate):** all 3 holes (`Ø 8`, `10×10`, `Ø 12 mm`) cut **before** the outer rectangle.
- [ ] **Kerf `0` vs `0.2 mm` Auto:** compare the two `20 × 20 mm` squares with calipers — `Cut Kerf 0.2mm` outer compensates outward and `Ø 10 mm` hole compensates inward.

### Raster Engraving & Streaming
- [ ] **Image × Vector alignment:** both `36 × 36 mm` Score frames land cleanly on the 2 px borders of the Dither and Grayscale rasters.
- [ ] **Dither + Bidirectional + Overscan:** vertical resolution bars align cleanly (no even/odd jagged offset) and edges are not overburned.
- [ ] **Grayscale `M4` (5%–40%):** smooth continuous shading on top half and 5 distinct steps on bottom half.
- [ ] **Streaming smoothness:** zero stutters or pauses with the beam on while opening **Live Monitor**, zooming/panning, or viewing **Console**.

---

## Part 3 — Safety, Interruptions & Extra Workflows

- [ ] **Burn confirmation:** open **Burn** dialog and close **without** clicking *Start now* → zero commands sent.
- [ ] **Concurrent lockout:** during a job, Jog, Home, Frame, Test Fire, and second Start are refused.
- [ ] **Pause (`!`) & Resume (`~`):** laser turns off immediately on Pause; resumes from the exact position after ~5 s without losing steps.
- [ ] **Stop / Abort:** laser turns off immediately, motion halts, and a new job starts cleanly without restarting the app.
- [ ] **Edit after planning:** run Preview/Frame, move an object, click Burn → burns at the **new** position.
- [ ] **Disconnect / USB unplug (low power / 0%):** disconnecting stops motion and turns laser off; abrupt USB unplug transitions cleanly to fault/disconnected and reconnects afterward.
- [ ] **Optional extras:** raw SVG import ([`hazor-burn-hardware-test.svg`](./hazor-burn-hardware-test.svg)), DXF/PDF import scale, Air Assist (`M8`/`M9`), multi-pass + overcut, Trace Image + Offset Shapes, Grid Array, and Preview vs. actual elapsed time.

---

## Test Session Notes

- **Date:** ____-____-________
- **Machine / Controller / Firmware:** ____________________________________________
- **Material:** __________________________________________________________________
- **Measured `50 × 50 mm` square:** X = ______ mm | Y = ______ mm
- **Measured Kerf `0 mm` (`20 × 20 mm`):** X = ______ mm | Y = ______ mm
- **Measured Kerf `0.2 mm` (`20 × 20 mm` / `Ø 10 mm` hole):** Outer = ______ mm | Hole = ______ mm
- **Raster × Vector alignment & Dither/Grayscale result:** _________________________
- **Notes / Issues found:**
  - 
