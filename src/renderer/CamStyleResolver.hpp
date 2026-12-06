#pragma once

#include "core/CanvasDisplayMode.hpp"
#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ObjectOperationIndex.hpp"
#include "operations/Operation.hpp"
#include "operations/OperationSemanticColors.hpp"
#include "shape/CamShapeStyle.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <limits>

// The visual-style resolution layer of CAM display mode: object -> operations
// -> semantic colour and pattern. The association is read through the one
// shared lookup (core/ObjectOperationIndex.hpp, which the Layers panel
// and the canvas operation chips use as well), never from a second mapping, a
// layer name or an object's original colour; the colour is Operation::color --
// the same persisted semantic shade the Operation Flow cards and the toolpath
// overlay already draw.
//
// UI-thread only: it reads the active Theme. The styles it resolves are baked
// into the shape sprites, which is what lets the off-thread CPU projection
// show the CAM look without touching operations or the theme itself.
namespace camstyle {

class Resolver {
public:
    // Rebuilds the index when the document's operation state, display mode or
    // theme moved. A cheap no-op on every other frame.
    void sync(const Document& doc)
    {
        const Theme* theme = ThemeManager::instance()->current();
        const QColor neutral = (theme && theme->canvasCamUnassigned.isValid())
            ? theme->canvasCamUnassigned
            : QColor(0, 0, 0);
        const bool active = doc.displayMode == CanvasDisplayMode::Cam;
        if (m_doc == &doc && m_active == active && m_neutral == neutral
            && m_camGeneration == doc.camGeneration)
            return;

        m_doc = &doc;
        m_active = active;
        m_neutral = neutral;
        m_camGeneration = doc.camGeneration;
        if (active)
            m_index.sync(doc.operations, doc.camGeneration);
    }

    bool active() const { return m_active; }

    // `node`'s style, taking the operations of the node itself AND of every
    // ancestor -- which is how a contour of a compound part reads the part's
    // operations, exactly as cam::appendResolvedObjects resolves it for the
    // toolpath. (A plain group holds no operation to inherit: assigning one
    // writes the paths inside it -- objops::isOperationTarget.)
    Style styleFor(const LayerTreeNode& node) const
    {
        Style style;
        if (!m_active || !m_doc)
            return style;

        // Execution order picks each role's owner: the first area-filling
        // operation paints the interior, the first of the outline processes
        // draws the single contour. One contour per object, never one per
        // operation -- stacking them would produce exactly the redundant
        // overlap the colours are there to disambiguate, and Fill + Cut stays
        // readable as dots in one colour inside a line in another.
        //
        // Which role an operation takes is its MODE's business (a hatch or an
        // inset spiral covers an area; a line pass and a raster burn are
        // drawn as the object's outline), and the contour PRIORITY is its
        // process's: a part that is both cut and engraved reads as the cut.
        const Operation* stippleOp = nullptr;
        const Operation* contourOp = nullptr;
        int contourRank = std::numeric_limits<int>::max();
        for (int index : m_index.operationsFor(node)) {
            const Operation& op = m_doc->operations[index];
            if (op.mode == OperationMode::Fill || op.mode == OperationMode::FillOffset) {
                if (!stippleOp)
                    stippleOp = &op;
                continue;
            }
            const int rank = op.process == OperationProcess::Cut   ? 0
                           : op.process == OperationProcess::Score ? 1
                                                                   : 2;
            if (rank < contourRank) {
                contourRank = rank;
                contourOp = &op;
            }
        }

        // No operation at all: solid black outline against the white canvas,
        // still clearly visible and selectable. Nothing is assigned on its behalf.
        if (!contourOp && !stippleOp) {
            style.hasContour = true;
            style.contour = m_neutral;
            style.contourWeight = 0.8;
            style.key = hash(style);
            return style;
        }

        if (stippleOp) {
            style.hasStipple = true;
            style.stipple = withAlpha(semanticColor(*stippleOp),
                                      stippleOp->enabled ? 120 : 55);
        }

        // A disabled operation keeps its colour and loses its weight: the link
        // is intact, it simply is not going to be cut.
        //
        // Dashed is Score and only Score -- a partial, non-separating pass.
        // A legacy "engrave" was an alias for Score and inherited the dashes
        // with it; Engrave/Line is its own process now and draws as the
        // continuous line it actually burns.
        const Operation& outline = contourOp ? *contourOp : *stippleOp;
        style.hasContour = true;
        style.contour = withAlpha(semanticColor(outline), outline.enabled ? 255 : 95);
        style.dashed = outline.process == OperationProcess::Score;
        style.contourWeight = outline.process == OperationProcess::Cut ? 1.4
                            : contourOp                               ? 1.0
                                                                      : 0.8;
        style.key = hash(style);
        return style;
    }

private:
    static QColor semanticColor(const Operation& op)
    {
        return op.color.isValid() ? op.color
                                  : operationSemanticPalette(op.process, op.mode)[0];
    }

    static QColor withAlpha(const QColor& color, int alpha)
    {
        QColor out = color.isValid() ? color : QColor(150, 150, 150);
        out.setAlpha(alpha);
        return out;
    }

    static quint64 hash(const Style& style)
    {
        quint64 key = 1469598103934665603ull;
        const auto mix = [&key](quint64 value) {
            key = (key ^ value) * 1099511628211ull;
        };
        mix(style.hasContour ? 1u : 0u);
        mix(style.hasStipple ? 1u : 0u);
        mix(style.dashed ? 1u : 0u);
        mix(static_cast<quint64>(std::lround(style.contourWeight * 1000.0)));
        mix(style.contour.rgba());
        mix(style.stipple.rgba());
        return key ? key : 1ull; // 0 is reserved for Original mode
    }

    const Document* m_doc = nullptr;
    bool m_active = false;
    uint64_t m_camGeneration = ~0ull;
    QColor m_neutral;
    objops::Index m_index;
};

} // namespace camstyle
