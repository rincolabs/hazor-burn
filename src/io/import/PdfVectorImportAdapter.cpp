#include "PdfVectorImportAdapter.hpp"

#include "io/import/PdfiumLibrary.hpp"
#include "shape/PathOps.hpp"

#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QPainterPath>
#include <QTransform>

#include <algorithm>
#include <cmath>

namespace {

// ── Coordinate conventions ──────────────────────────────────────────────────
// Three facts about PDFium's path API drive this whole file. All three were
// measured against the shipped library with hand-built PDFs carrying a known
// answer, because the public header states none of them:
//
//  1. A cubic is THREE consecutive FPDF_SEGMENT_BEZIERTO segments -- the two
//     control points and then the end point -- not one segment with the
//     controls hidden behind FPDFPath_GetBezierControlPoints(). That call is
//     only a convenience for reading back the two preceding segments, and is
//     marked experimental, so it is not used here.
//
//  2. FPDFPageObj_GetMatrix() on an object inside a Form XObject returns the
//     object's own matrix ALREADY composed with the form's /Matrix, but NOT
//     with the CTM in effect where the form was invoked (`cm ... /X Do`). The
//     form object reports exactly that missing piece as its own matrix, so
//     composing the FORM's matrix down the recursion is right and composing
//     the form's /Matrix again would double it.
//
//  3. Page geometry is in PDF user space, which is Y-UP from the MediaBox
//     origin -- it is NOT relative to the CropBox and it does NOT carry
//     /Rotate. The reported page SIZE, on the other hand, is both cropped and
//     rotated. So the box to normalize against comes from
//     FPDF_GetPageBoundingBox() and the rotation is applied here, by hand.
//     With no crop and no rotation every formula below collapses to the naive
//     one, which is exactly why getting it wrong stays invisible until a
//     cropped or rotated file arrives.
//
// The import IR is Y-down (ImportedVectorElement::path), so the normalization
// below also flips Y, putting the origin at the top-left of the page as it is
// displayed.

// PDF user space is 1/72 inch per unit, always: the "unit" a cut file is
// measured in is a point, and that is what makes physicalSizeMm exact instead
// of a guess (contrast DXF, where $INSUNITS may simply be absent).
constexpr double kMmPerPoint = 25.4 / 72.0;

// `w 0` in PDF means "thinnest line the device can render", which is a plot
// property rather than geometry. Same substitution the DXF adapter makes, and
// for the same reason: a visible hairline is more useful than a faithful zero
// that renders as nothing.
constexpr double kHairlineMm = 0.1;

// Form XObjects can reference each other. A cycle is malformed but readable,
// and without a ceiling it is an infinite expansion.
constexpr int kMaxFormDepth = 16;

// The page box in PDF user space. Spelled out instead of carried in a QRectF
// because Qt's rectangle is Y-DOWN -- QRectF::top() is its SMALLEST y -- while
// a PDF box is Y-up, so a QRectF's top() is this box's BOTTOM. Reading one as
// the other mirrors the whole page vertically, and on an uncropped page (where
// bottom is 0) it mirrors it about the wrong axis without changing its size,
// which is exactly the kind of wrong that survives a glance at the canvas.
struct PdfPageBox {
    double left = 0.0;
    double bottom = 0.0;
    double right = 0.0;
    double top = 0.0;

    double width() const { return right - left; }
    double height() const { return top - bottom; }
    bool isValid() const { return width() > 0.0 && height() > 0.0; }
};

QTransform fromPdfMatrix(const FS_MATRIX& m)
{
    // FS_MATRIX maps x' = a*x + c*y + e, y' = b*x + d*y + f, which is exactly
    // QTransform's row-vector convention under the names (m11, m21, dx) and
    // (m12, m22, dy). No transposition.
    return QTransform(m.a, m.b, m.c, m.d, m.e, m.f);
}

// User space -> page-relative points, Y-down, with /Rotate applied. `box` is
// the page box in user space; `rotation` is FPDFPage_GetRotation()'s quarter
// turns clockwise.
QTransform pageMap(const PdfPageBox& box, int rotation, QSizeF& displayedSize)
{
    const double w = box.width();
    const double h = box.height();
    // Origin to the box's top-left corner, and Y downwards.
    const QTransform normalize(1.0, 0.0, 0.0, -1.0, -box.left, box.top);

    switch (((rotation % 4) + 4) % 4) {
    case 1: // 90 degrees clockwise: the top-left corner moves to the top-right.
        displayedSize = QSizeF(h, w);
        return normalize * QTransform(0.0, 1.0, -1.0, 0.0, h, 0.0);
    case 2:
        displayedSize = QSizeF(w, h);
        return normalize * QTransform(-1.0, 0.0, 0.0, -1.0, w, h);
    case 3: // 270 clockwise: the top-left corner moves to the bottom-left.
        displayedSize = QSizeF(h, w);
        return normalize * QTransform(0.0, -1.0, 1.0, 0.0, 0.0, w);
    default:
        displayedSize = QSizeF(w, h);
        return normalize;
    }
}

QColor pdfColor(unsigned int r, unsigned int g, unsigned int b, unsigned int a)
{
    return QColor(int(r & 0xFFu), int(g & 0xFFu), int(b & 0xFFu), int(a & 0xFFu));
}

// What the file asked for and this importer does not do. Counted per KIND
// rather than per object, because "18 text objects were skipped" is a
// diagnostic and eighteen identical warnings are noise.
struct SkipTally {
    int text = 0;
    int image = 0;
    int shading = 0;
    int unknown = 0;
    int emptyPath = 0;
    int unpainted = 0;
};

class PdfPageReader {
public:
    PdfPageReader(const PdfiumApi& api, ImportedVectorDocument& document)
        : m_api(api), m_doc(document) {}

    void read(FPDF_PAGE page, const QTransform& toPageSpace)
    {
        const int count = m_api.FPDFPage_CountObjects(page);
        for (int i = 0; i < count; ++i)
            visit(m_api.FPDFPage_GetObject(page, i), toPageSpace, {}, 0);
    }

    const SkipTally& skipped() const { return m_skipped; }

private:
    void visit(FPDF_PAGEOBJECT object, const QTransform& parent,
               const std::vector<ImportedVectorGroupRef>& trail, int depth)
    {
        if (!object)
            return;

        // An object PDFium reports as inactive is "treated as if it wasn't in
        // the document". It still arrives, as hidden geometry, because a cut
        // file's invisible contour is usually a construction line the user
        // wants to decide about rather than something to drop silently.
        FPDF_BOOL active = 1;
        if (!m_api.FPDFPageObj_GetIsActive(object, &active))
            active = 1;

        FS_MATRIX matrix;
        const QTransform own = m_api.FPDFPageObj_GetMatrix(object, &matrix)
                                   ? fromPdfMatrix(matrix)
                                   : QTransform();
        // Fact 2 above: the object's matrix already carries its ancestors'
        // /Matrix, and `parent` carries only the CTMs at the Do sites.
        const QTransform total = own * parent;

        switch (m_api.FPDFPageObj_GetType(object)) {
        case FPDF_PAGEOBJ_PATH:
            addPath(object, total, trail, active != 0);
            break;
        case FPDF_PAGEOBJ_FORM: {
            if (depth >= kMaxFormDepth)
                return;
            std::vector<ImportedVectorGroupRef> nested = trail;
            ImportedVectorGroupRef group;
            group.serial = ++m_groupSerial;
            // A form is a drawing container, not an organizational one: PDF's
            // equivalent of a layer is an optional content group, which the
            // public API does not expose per object. So it is a Group, never
            // GroupRole::Layer.
            group.label = QStringLiteral("Group");
            group.visible = active != 0;
            nested.push_back(group);

            // Signed, and -1 on failure: assigning that to the unsigned index
            // the getter takes would walk four billion children.
            const int children = m_api.FPDFFormObj_CountObjects(object);
            for (int i = 0; i < children; ++i) {
                visit(m_api.FPDFFormObj_GetObject(object, static_cast<unsigned long>(i)),
                      total, nested, depth + 1);
            }
            break;
        }
        case FPDF_PAGEOBJ_TEXT:
            // Not a gap that can be closed with more care here: turning a text
            // object into outlines needs its GLYPH INDICES, and the public API
            // exposes FPDFFont_GetGlyphPath(font, glyph, size) without ever
            // handing out the indices a text object actually uses
            // (FPDFTextObj_GetText returns Unicode, not glyphs). Rasterizing
            // it instead is the one thing not to do: a text that is not a path
            // is a text that will not cut like the drawing says.
            ++m_skipped.text;
            break;
        case FPDF_PAGEOBJ_IMAGE:
            ++m_skipped.image;
            break;
        case FPDF_PAGEOBJ_SHADING:
            ++m_skipped.shading;
            break;
        default:
            ++m_skipped.unknown;
            break;
        }
    }

    void addPath(FPDF_PAGEOBJECT object, const QTransform& total,
                 const std::vector<ImportedVectorGroupRef>& trail, bool visible)
    {
        const int segments = m_api.FPDFPath_CountSegments(object);
        if (segments <= 0) {
            ++m_skipped.emptyPath;
            return;
        }

        // Resolved BEFORE the geometry is built, because the fill mode is what
        // decides whether a subpath closes.
        //
        // A path PDF paints with neither a fill nor a stroke draws nothing --
        // in practice the remains of a clipping path. It is dropped rather
        // than imported invisibly, because an object nobody can see on the
        // canvas is an object nobody can decide not to cut; importing the
        // artboard's clip rectangle as a contour would quietly add a cut
        // around the part.
        Qt::FillRule fillRule = Qt::OddEvenFill;
        ShapeStyle style;
        if (!styleFor(object, total, fillRule, style)) {
            ++m_skipped.unpainted;
            return;
        }

        // ── Implicit closure (PDF 32000-1 §8.5.3.3.2) ───────────────────
        // `f` fills a path "as if each open subpath were closed", and
        // PDFium's per-segment close flag reports only the EXPLICIT `h`. So a
        // filled subpath written without `h` arrives open unless the fill
        // mode is consulted -- 177 of the 444 filled subpaths in
        // tmp/import-files-example/Apprentice_Maze_Puzzle_Box.pdf are exactly
        // that, and it is not a cosmetic difference: Offset passes a
        // non-closed range through unoffset so kerf does nothing
        // (geometry/Offset.cpp), FillGen skips it because an open subpath
        // bounds no area (cam/vector/FillGen.cpp), and it can never be read
        // as a hole (geometry/Contour.cpp). That is the same breakage an
        // exploded DXF causes by a different route
        // (io/import/DxfVectorImportAdapter.cpp).
        //
        // Stroke-only paths are left exactly as authored: `S` does not close,
        // so a contour the file draws open is open on purpose.
        //
        // A path that is BOTH filled and stroked (`B`) is the one place this
        // is a judgement rather than a reading: PDF closes such a path for
        // the fill but not for the stroke, and there is one closed flag to
        // carry both. It closes -- the geometry is what gets cut, and the cost
        // of being wrong the other way (a hole that cannot be a hole) is far
        // larger than one hairline segment of stroke the viewer would not
        // have drawn.
        const bool closesImplicitly = style.fillEnabled;

        // Built in the object's own space and mapped once, at the end: an
        // affine map of Bezier control points is exact, so the curves survive
        // the import unflattened.
        QPainterPath painter;
        bool open = false;
        for (int i = 0; i < segments; ++i) {
            FPDF_PATHSEGMENT segment = m_api.FPDFPath_GetPathSegment(object, i);
            float x = 0.0f;
            float y = 0.0f;
            if (!segment || !m_api.FPDFPathSegment_GetPoint(segment, &x, &y))
                continue;
            const QPointF point(x, y);
            const bool closes = m_api.FPDFPathSegment_GetClose(segment) != 0;

            switch (m_api.FPDFPathSegment_GetType(segment)) {
            case FPDF_SEGMENT_MOVETO:
                // A new subpath ends the previous one, which a fill closes.
                if (closesImplicitly && open)
                    painter.closeSubpath();
                painter.moveTo(point);
                open = true;
                break;
            case FPDF_SEGMENT_LINETO:
                if (!open) {
                    painter.moveTo(point);
                    open = true;
                } else {
                    painter.lineTo(point);
                }
                break;
            case FPDF_SEGMENT_BEZIERTO: {
                // Fact 1 above: control, control, end -- as three segments.
                // A trailing pair without its end point is a truncated path,
                // and stopping is better than inventing the missing point.
                if (i + 2 >= segments) {
                    i = segments;
                    break;
                }
                FPDF_PATHSEGMENT second = m_api.FPDFPath_GetPathSegment(object, i + 1);
                FPDF_PATHSEGMENT third = m_api.FPDFPath_GetPathSegment(object, i + 2);
                float x2 = 0.0f, y2 = 0.0f, x3 = 0.0f, y3 = 0.0f;
                if (!second || !third
                    || !m_api.FPDFPathSegment_GetPoint(second, &x2, &y2)
                    || !m_api.FPDFPathSegment_GetPoint(third, &x3, &y3)) {
                    i = segments;
                    break;
                }
                if (!open) {
                    painter.moveTo(point);
                    open = true;
                }
                painter.cubicTo(point, QPointF(x2, y2), QPointF(x3, y3));
                if (m_api.FPDFPathSegment_GetClose(third) != 0)
                    painter.closeSubpath();
                i += 2;
                continue;
            }
            default:
                continue;
            }
            if (closes)
                painter.closeSubpath();
        }
        // The last subpath has no following MoveTo to end it.
        if (closesImplicitly && open)
            painter.closeSubpath();

        if (painter.elementCount() <= 0) {
            ++m_skipped.emptyPath;
            return;
        }

        const QPainterPath mapped = total.map(painter);
        ImportedVectorElement element;
        element.path = pathops::fromPainterPath(mapped, pathops::Tolerance{0.0, 0.0});
        if (element.path.commands.empty()) {
            ++m_skipped.emptyPath;
            return;
        }
        element.style = style;
        element.path.fillRule = fillRule;
        pathops::refreshClosedFlag(element.path);
        element.path.localBounds = mapped.boundingRect();
        element.groupTrail = trail;
        element.visible = visible;
        m_doc.elements.push_back(std::move(element));
    }

    // Returns false when the path has no paint at all -- see the caller.
    bool styleFor(FPDF_PAGEOBJECT object, const QTransform& total,
                  Qt::FillRule& fillRule, ShapeStyle& style)
    {
        int fillMode = FPDF_FILLMODE_NONE;
        FPDF_BOOL stroked = 0;
        if (!m_api.FPDFPath_GetDrawMode(object, &fillMode, &stroked)) {
            // Unreadable draw mode: paint it as a stroked contour rather than
            // dropping it, and say so. An outline is what a cutter follows,
            // so this is the reading that loses the least.
            ++m_doc.diagnostics.stylesSkipped;
            style.fillEnabled = false;
            style.strokeEnabled = true;
            return true;
        }

        if (fillMode == FPDF_FILLMODE_NONE && !stroked)
            return false;

        style.fillEnabled = fillMode != FPDF_FILLMODE_NONE;
        fillRule = fillMode == FPDF_FILLMODE_ALTERNATE ? Qt::OddEvenFill
                                                       : Qt::WindingFill;
        style.strokeEnabled = stroked != 0;

        unsigned int r = 0, g = 0, b = 0, a = 255;
        if (style.fillEnabled && m_api.FPDFPageObj_GetFillColor(object, &r, &g, &b, &a))
            style.fillColor = pdfColor(r, g, b, a);
        r = g = b = 0;
        a = 255;
        if (style.strokeEnabled && m_api.FPDFPageObj_GetStrokeColor(object, &r, &g, &b, &a))
            style.strokeColor = pdfColor(r, g, b, a);

        // Stroke width is in the object's own space, so it scales with the
        // same matrix the coordinates did. |det| is the area factor, hence the
        // square root for a length.
        const double scale = std::sqrt(std::abs(total.determinant()));
        float width = 0.0f;
        const double hairline = kHairlineMm / kMmPerPoint;
        if (m_api.FPDFPageObj_GetStrokeWidth(object, &width) && width > 0.0f)
            style.strokeWidth = std::max(double(width) * scale, hairline);
        else
            style.strokeWidth = hairline;
        return true;
    }

    const PdfiumApi& m_api;
    ImportedVectorDocument& m_doc;
    SkipTally m_skipped;
    int m_groupSerial = 0;
};

QString loadErrorMessage(const PdfiumApi& api, const QString& fileName, bool isIllustrator)
{
    switch (api.FPDF_GetLastError()) {
    case FPDF_ERR_PASSWORD:
        return QObject::tr("\"%1\" is password protected. Open it in a PDF reader and "
                           "save an unprotected copy to import it.")
            .arg(fileName);
    case FPDF_ERR_SECURITY:
        return QObject::tr("\"%1\" uses a security handler this application cannot read.")
            .arg(fileName);
    case FPDF_ERR_FORMAT:
        // The usual cause for .ai, and the one the user can actually fix:
        // Illustrator only writes a readable PDF when asked to.
        if (isIllustrator) {
            return QObject::tr("\"%1\" was not saved as a PDF-compatible Illustrator file. "
                               "Re-save it from Illustrator with \"Create PDF Compatible "
                               "File\" enabled, or export it as PDF or SVG.")
                .arg(fileName);
        }
        return QObject::tr("\"%1\" is not a readable PDF.").arg(fileName);
    default:
        return QObject::tr("\"%1\" could not be opened as a PDF.").arg(fileName);
    }
}

void reportSkipped(ImportedVectorDocument& doc, const SkipTally& tally)
{
    if (tally.text > 0) {
        doc.diagnostics.elementsSkipped += tally.text;
        doc.diagnostics.warnings
            << QObject::tr("%n text object(s) were skipped: this PDF stores them as text "
                           "rather than outlines. Convert the text to paths/outlines in "
                           "the authoring application and export again.",
                           nullptr, tally.text);
    }
    if (tally.image > 0) {
        doc.diagnostics.elementsSkipped += tally.image;
        doc.diagnostics.warnings
            << QObject::tr("%n raster image(s) were skipped. Import the image file itself "
                           "to engrave it.", nullptr, tally.image);
    }
    if (tally.shading > 0) {
        doc.diagnostics.elementsSkipped += tally.shading;
        doc.diagnostics.warnings
            << QObject::tr("%n gradient/shading fill(s) were skipped; they have no vector "
                           "equivalent to cut.", nullptr, tally.shading);
    }
    if (tally.unknown > 0) {
        doc.diagnostics.elementsSkipped += tally.unknown;
        doc.diagnostics.warnings
            << QObject::tr("%n object(s) of a kind this importer does not read were skipped.",
                           nullptr, tally.unknown);
    }
    if (tally.unpainted > 0) {
        doc.diagnostics.elementsSkipped += tally.unpainted;
        doc.diagnostics.warnings
            << QObject::tr("%n path(s) that this PDF neither fills nor strokes were "
                           "skipped; they draw nothing, and are usually leftover "
                           "clipping outlines.", nullptr, tally.unpainted);
    }
    if (tally.emptyPath > 0) {
        doc.diagnostics.elementsSkipped += tally.emptyPath;
        doc.diagnostics.warnings
            << QObject::tr("%n path(s) carried no usable geometry and were skipped.",
                           nullptr, tally.emptyPath);
    }
}

} // namespace

QString PdfVectorImportAdapter::adapterName() const
{
    return QObject::tr("PDF and Illustrator drawings");
}

QStringList PdfVectorImportAdapter::supportedExtensions() const
{
    return { QStringLiteral("pdf"), QStringLiteral("ai") };
}

bool PdfVectorImportAdapter::canImport(const QString& filePath) const
{
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    // .ai is claimed on its extension alone, deliberately. An Illustrator file
    // saved WITHOUT "Create PDF Compatible File" is pure PostScript with no
    // %PDF- header, so sniffing would refuse it here and the user would get
    // the manager's generic "not a vector format" line -- when the one thing
    // worth telling them is precisely that this file needs re-saving. Nothing
    // else uses the extension, so claiming it costs nothing.
    if (suffix == QLatin1String("ai"))
        return true;
    if (suffix != QLatin1String("pdf"))
        return false;
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    // %PDF- heads the file, but real ones carry preambles, and the
    // specification itself lets a reader look within the first kilobyte.
    return file.read(1024).contains("%PDF-");
}

ImportedVectorDocument PdfVectorImportAdapter::importFile(const QString& filePath)
{
    ImportedVectorDocument doc;
    const QString fileName = QFileInfo(filePath).fileName();

    const PdfiumApi* api = pdfiumApi();
    if (!api) {
        // Reachable only if the library disappeared after registration, since
        // the adapter does not register without it.
        doc.errorMessage = QObject::tr("PDF support is unavailable: %1")
                               .arg(pdfiumLoadDiagnostic());
        return doc;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        doc.errorMessage = QObject::tr("\"%1\" could not be opened for reading.").arg(fileName);
        return doc;
    }
    // Loaded from memory rather than by path on purpose: FPDF_LoadDocument
    // takes a narrow char* whose encoding is the platform's, which mangles any
    // non-ASCII path on Windows. The buffer has to outlive the document.
    const QByteArray bytes = file.readAll();
    file.close();
    if (bytes.isEmpty()) {
        doc.errorMessage = QObject::tr("\"%1\" is empty.").arg(fileName);
        return doc;
    }

    FPDF_DOCUMENT pdf = api->FPDF_LoadMemDocument64(bytes.constData(),
                                                    size_t(bytes.size()), nullptr);
    if (!pdf) {
        const bool isIllustrator = QFileInfo(filePath).suffix()
                                       .compare(QLatin1String("ai"), Qt::CaseInsensitive) == 0;
        doc.errorMessage = loadErrorMessage(*api, fileName, isIllustrator);
        return doc;
    }

    const int pages = api->FPDF_GetPageCount(pdf);
    FPDF_PAGE page = pages > 0 ? api->FPDF_LoadPage(pdf, 0) : nullptr;
    if (!page) {
        api->FPDF_CloseDocument(pdf);
        doc.errorMessage = QObject::tr("\"%1\" has no page that could be read.").arg(fileName);
        return doc;
    }
    if (pages > 1) {
        // Importing every page onto one canvas would stack unrelated sheets on
        // top of each other, so this takes the first and says so. Choosing a
        // page is a UI question, not a parser one.
        doc.diagnostics.warnings
            << QObject::tr("Only page 1 of %1 was imported.").arg(pages);
    }

    // Fact 3 above: the box to normalize against is the user-space bounding
    // box (MediaBox intersected with CropBox), NOT the reported page size,
    // which is already cropped and rotated.
    PdfPageBox box;
    FS_RECTF bounds;
    int rotation = api->FPDFPage_GetRotation(page);
    if (api->FPDF_GetPageBoundingBox(page, &bounds)) {
        // A box may arrive with its corners in either order, and only the
        // extents are meaningful.
        box.left = std::min(bounds.left, bounds.right);
        box.right = std::max(bounds.left, bounds.right);
        box.bottom = std::min(bounds.bottom, bounds.top);
        box.top = std::max(bounds.bottom, bounds.top);
    }
    if (!box.isValid()) {
        // No bounding box: the reported size is all there is, and it is
        // already cropped and rotated -- so the rotation must not be applied
        // a second time here.
        box = PdfPageBox{ 0.0, 0.0, api->FPDF_GetPageWidthF(page),
                          api->FPDF_GetPageHeightF(page) };
        rotation = 0;
    }

    QSizeF displayedPoints;
    const QTransform toPageSpace = pageMap(box, rotation, displayedPoints);

    PdfPageReader reader(*api, doc);
    reader.read(page, toPageSpace);
    reportSkipped(doc, reader.skipped());

    api->FPDF_ClosePage(page);
    api->FPDF_CloseDocument(pdf);

    if (doc.elements.empty()) {
        doc.errorMessage = QObject::tr("This PDF contains no geometry that can be cut. "
                                       "Text, images and gradients are not imported as "
                                       "paths — convert them to outlines and export again.");
        return doc;
    }

    // The page IS the viewBox, so the geometry lands where it sits on the
    // sheet, at its true size: PDF user units are points by definition, which
    // makes this an exact conversion rather than the fit-to-document fallback.
    doc.viewBox = QRectF(QPointF(0.0, 0.0), displayedPoints);
    doc.hasViewBox = true;
    doc.physicalSizeMm = QSizeF(displayedPoints.width() * kMmPerPoint,
                                displayedPoints.height() * kMmPerPoint);
    doc.hasPhysicalSize = true;
    doc.success = true;
    return doc;
}
