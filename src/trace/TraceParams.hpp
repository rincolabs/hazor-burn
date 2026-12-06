#pragma once

// ── What Trace Image asks of the tracer ─────────────────────────────────────
// Everything on this struct is a control the user can reach in the dialog;
// nothing here is derived. It travels to a worker thread by value, so it
// deliberately holds no Qt object and no image.
//
// The model is built from Inkscape's filter set (src/trace/, GPL-2+), 
// which is the same
// potrace in front of the same two preprocessors.
namespace trace {

// Which black-and-white image potrace is handed.
//
// Only the two single-scan filters that mean something on a laser are here.
// A luminance cutoff is the one that reads line art, a logo or a stencil --
// where "ink" is a real, flat region. Edge detection is for a photograph,
// where no cutoff finds the subject's outline because the subject is not
// darker than its background, only different from it.
//
// Inkscape's multi-scan modes (Brightness steps / Colors / Grays) are not
// here: they produce one STACKED path per tone band, which is a thing to
// print and not a thing to cut -- the laser would burn every band's outline
// on top of the last.
enum class TraceMode {
    BrightnessCutoff = 0,
    EdgeDetect,
};

struct TraceParams {
    TraceMode mode = TraceMode::BrightnessCutoff;

    // ── Preprocessing ──
    // Luminance at or below which a pixel is ink, 0..1.  
    // Inkscape "Brightness cutoff"; same number either way.
    double threshold = 0.45;
    // Canny's HIGH threshold, 0..1 of the 3x3 Sobel L1 step-edge range. The
    // low one is derived from it (see ImageTracer.cpp): two coupled edge
    // sliders is a control nobody can aim.
    double edgeThreshold = 0.35;
    // Blur radius in source pixels applied before either filter, 0 = none.
    // The despeckle that works on the IMAGE, as opposed to `speckles`, which
    // works on the result: a JPEG's ringing becomes a thousand one-pixel
    // islands otherwise, and no turdsize setting puts the edge back.
    double smoothing = 0.0;
    // Trace the light regions instead of the dark ones.
    bool invert = false;

    // ── potrace's own parameters (potracelib.h) ──
    // turdsize: a traced area smaller than this many pixels is dropped.
    int speckles = 2;
    // alphamax: 0 keeps every corner a corner, 1.334 is upstream's maximum
    // "everything that can be a curve is one". Inkscape labels it
    // "Smooth corners".
    double smoothCorners = 1.0;
    // opttolerance: how far an optimized curve may stray from the segments it
    // replaces, in pixels. 0 turns curve joining off (opticurve = 0), which is
    // what makes the node count explode -- so the slider's bottom stop IS off.
    double optimize = 0.2;
};

} // namespace trace
