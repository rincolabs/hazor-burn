#pragma once

#include <QRectF>
#include <set>

class Document;

namespace BoxSelection {

// How much of an object the rubber band has to cover to claim it.
//
// Contain is the default because it is the only predictable answer when
// objects overlap: a band drawn to grab one part cannot drag in the sheet
// behind it. Touch is the escape hatch for the opposite need — sweeping a
// band across a row of objects without enclosing any of them — and is bound
// to a modifier rather than being the default (same split as Inkscape's
// getItemsInBox / getItemsPartiallyInBox).
enum class Mode {
    Contain,
    Touch
};

std::set<int> findLayersInRect(const Document* doc, const QRectF& canvasRect,
                               Mode mode = Mode::Contain);

} // namespace BoxSelection
