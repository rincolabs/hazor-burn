#pragma once

#include "core/ObjectOperationIndex.hpp"

class Document;
class LayerTreeNode;

// CAM display mode's answer for an IMAGE object (feat-canvas-cam-mode.md
// "Engrave / Raster"): where a vector gets re-styled by the operations it
// belongs to (renderer/CamStyleResolver.hpp), an image gets re-RENDERED as
// the engraving it is going to be -- the Prepare Image preparation baked, on
// the operation's own raster grid. Original mode keeps showing the photo.
//
// This is the resolution step only. It fills LayerTreeNode::camRasterBake,
// which both render paths then draw (see that struct's comment); nothing here
// touches a pixel of the document, an operation, or anything persisted.
//
// UI-thread only: it calls LayerTreeNode::computeEffectedImage(), which writes
// the node's mutable bake caches, and reads Document::operations for the DPI.
namespace camraster {

// The objects this applies to: a raster host, i.e. exactly what the Prepare
// Image dialog accepts (MainWindow::openImagePrepareDialog). Text and vector
// objects are cut from their outlines and belong to the vector pass.
bool isImageObject(const LayerTreeNode& node);

class Baker {
public:
    // Re-bakes the image objects whose preparation, DPI or pixels moved. A
    // cheap no-op on every other frame, and a no-op in Original mode.
    void refresh(Document& doc);

private:
    // Keyed on the operation vector's address and camGeneration, so it has to
    // be thrown away when the DOCUMENT changes: two freshly opened tabs both
    // sit at camGeneration 0, and a Document freed and reallocated at the same
    // address would otherwise be read through the previous one's index.
    const Document* m_doc = nullptr;
    objops::Index m_index;
};

} // namespace camraster
