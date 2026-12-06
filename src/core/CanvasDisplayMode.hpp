#pragma once

// How the canvas DRAWS the document. Both modes are the same document, the
// same geometry and the same selection — only the visual style of vector
// objects differs, and neither mode touches persisted data.
enum class CanvasDisplayMode {
    Original, // fill/stroke exactly as created or imported
    Cam       // vector objects re-styled by the operations they belong to
};
