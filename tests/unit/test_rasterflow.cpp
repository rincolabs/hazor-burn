#define BOOST_TEST_MODULE rasterflow
#include <boost/test/included/unit_test.hpp>

#include "cam/JobSnapshot.hpp"
#include "cam/ToolpathBuilder.hpp"
#include "cam/raster/DitheredRaster.hpp"
#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"

#include <algorithm>

// The import -> prepare -> generate half of the raster flow
// (feat-image-raster-flow.md B1/B2/D1), driven through the real
// resolveJobSnapshot()/buildToolpath() pair rather than a stand-in.
namespace {

// A plain raster layer filling the whole canvas, which is what an imported
// image placed by importImage() looks like: an identity node transform means
// its NDC quad [-1,1]^2 is the whole document.
LayerTreeNode* addImageLayer(Document& doc, const QColor& fill, int px)
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();
    QImage image(px, px, QImage::Format_RGBA8888);
    image.fill(fill);
    node->layer->cpuImage = image;
    node->layer->setLogicalSize(QSize(px, px));

    auto* raw = node.get();
    doc.insertNodeAt(-1, std::move(node));
    return raw;
}

// A clipped (Single Layer Mode) adjustment under `host`, the form the Prepare
// Image dialog commits.
void addClippedAdjustment(LayerTreeNode* host, const QString& type,
                          const QVariantMap& params)
{
    auto adj = std::make_unique<LayerTreeNode>();
    adj->type = LayerTreeNode::Type::Adjustment;
    adj->adjustment = std::make_shared<AdjustmentData>();
    adj->adjustment->type = type;
    adj->adjustment->params = params;
    adj->parent = host;
    host->children.push_back(std::move(adj));
    host->invalidateEffects();
}

Operation makeImageOperation(Document& doc, LayerTreeNode* node, double dpi)
{
    Operation op;
    op.id = doc.allocateOperationId();
    op.process = OperationProcess::Engrave;
    op.mode = OperationMode::ImageRaster;
    op.params.dpi = dpi;
    op.params.speedMmPerSec = 100.0;
    op.params.power01 = 1.0;
    op.objects.push_back(ObjectRef{node->id});
    return op;
}

const cam::JobObjectRaster& firstRaster(const cam::JobSnapshot& snapshot)
{
    BOOST_REQUIRE(!snapshot.operations.empty());
    BOOST_REQUIRE(!snapshot.operations[0].objects.empty());
    BOOST_REQUIRE(snapshot.operations[0].objects[0].raster.has_value());
    return *snapshot.operations[0].objects[0].raster;
}

} // namespace

// B2: the step is the OPERATION's line interval (25.4mm/dpi), not the source
// file's pixel pitch, and the buffer is sized from the physical extent. Before
// this, a photo's own resolution decided the scan spacing and the DPI field on
// the card did nothing.
BOOST_AUTO_TEST_CASE(buffer_is_resampled_to_the_operation_dpi)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 254.0;   // 1000px == 100mm
    auto* node = addImageLayer(doc, Qt::black, 1600);
    doc.operations.push_back(makeImageOperation(doc, node, 127.0));

    const cam::JobObjectRaster& raster = firstRaster(cam::resolveJobSnapshot(doc));
    // 25.4mm / 127dpi = 0.2mm = 200µm per scan line.
    BOOST_TEST(raster.stepXUm == 200);
    BOOST_TEST(raster.stepYUm == 200);
    // 100mm / 0.2mm = 500 pixels, from a 1600px source: the operation decides.
    BOOST_TEST(raster.width == 500);
    BOOST_TEST(raster.height == 500);
}

// The same object in two operations resamples per operation: the grid belongs
// to the operation, which is the half of D1 that is NOT on the object.
BOOST_AUTO_TEST_CASE(each_operation_gets_its_own_grid)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 254.0;
    auto* node = addImageLayer(doc, Qt::black, 800);
    doc.operations.push_back(makeImageOperation(doc, node, 127.0));
    doc.operations.push_back(makeImageOperation(doc, node, 254.0));

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE(snapshot.operations.size() == 2u);
    BOOST_TEST(snapshot.operations[0].objects[0].raster->stepXUm == 200);
    BOOST_TEST(snapshot.operations[1].objects[0].raster->stepXUm == 100);
    BOOST_TEST(snapshot.operations[0].objects[0].raster->width == 500);
    BOOST_TEST(snapshot.operations[1].objects[0].raster->width == 1000);
}

// A half-canvas image stays a half-canvas burn: the placement is derived from
// the node, so the resample must not change where or how big the image is.
BOOST_AUTO_TEST_CASE(resample_preserves_placement_and_physical_size)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 254.0;
    auto* node = addImageLayer(doc, Qt::black, 400);
    // Half size, so the quad covers the middle half of the canvas: 50mm.
    node->transform = QTransform::fromScale(0.5, 0.5);
    doc.operations.push_back(makeImageOperation(doc, node, 254.0));

    const cam::JobObjectRaster& raster = firstRaster(cam::resolveJobSnapshot(doc));
    BOOST_TEST(raster.stepXUm == 100);
    BOOST_TEST(raster.width == 500);            // 50mm at 254dpi
    BOOST_TEST(raster.height == 500);
    BOOST_TEST(raster.originUm.x == 25000);     // centred: 25mm in
    BOOST_TEST(raster.originUm.y == 25000);
}

// B1, the bug that made the whole dialog pointless: a clipped adjustment that
// turns the layer white must leave NOTHING to burn. Reading cpuImage here
// burned the unadjusted original.
BOOST_AUTO_TEST_CASE(clipped_adjustments_reach_the_cam)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 254.0;
    auto* node = addImageLayer(doc, Qt::black, 200);
    doc.operations.push_back(makeImageOperation(doc, node, 127.0));

    const cam::JobObjectRaster before = firstRaster(cam::resolveJobSnapshot(doc));
    BOOST_TEST(*std::max_element(before.gray.begin(), before.gray.end()) == 0);

    // Exposure +5 EV on pure black is still black; Levels mapping output to
    // white is the unambiguous one.
    QVariantMap params;
    params[QStringLiteral("outBlack")] = 255;
    params[QStringLiteral("outWhite")] = 255;
    addClippedAdjustment(node, QStringLiteral("levels"), params);

    const cam::JobObjectRaster after = firstRaster(cam::resolveJobSnapshot(doc));
    BOOST_TEST(*std::min_element(after.gray.begin(), after.gray.end()) == 255);

    // ...and the toolpath that follows from it is a raster with nothing lit.
    const cam::Toolpath toolpath = cam::buildToolpath(cam::resolveJobSnapshot(doc));
    BOOST_REQUIRE(toolpath.segments.size() == 1u);
    const auto* seg = std::get_if<cam::RasterSeg>(&toolpath.segments[0].geom);
    BOOST_REQUIRE(seg != nullptr);
    BOOST_REQUIRE(seg->source != nullptr);
    for (std::uint8_t v : seg->source->pixels)
        BOOST_TEST(v == 0);
}

// A hidden adjustment is not applied, the same rule the canvas follows: the
// dialog's enable checkbox has to mean something to the laser too.
BOOST_AUTO_TEST_CASE(hidden_adjustments_are_skipped)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 254.0;
    auto* node = addImageLayer(doc, Qt::black, 200);
    doc.operations.push_back(makeImageOperation(doc, node, 127.0));

    QVariantMap params;
    params[QStringLiteral("outBlack")] = 255;
    params[QStringLiteral("outWhite")] = 255;
    addClippedAdjustment(node, QStringLiteral("levels"), params);
    node->children.back()->visible = false;
    node->invalidateEffects();

    const cam::JobObjectRaster raster = firstRaster(cam::resolveJobSnapshot(doc));
    BOOST_TEST(*std::max_element(raster.gray.begin(), raster.gray.end()) == 0);
}

// D1: the OBJECT's Raster Processing is what generates, not
// OperationParams::dither. Grayscale is the visible proof -- it is the one
// mode no dither kernel can produce.
BOOST_AUTO_TEST_CASE(object_raster_process_drives_generation)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 254.0;
    auto* node = addImageLayer(doc, QColor(128, 128, 128), 200);
    Operation op = makeImageOperation(doc, node, 127.0);
    // Left at its default on purpose: nothing may read it any more.
    op.params.dither = DitherMethod::Bayer;
    doc.operations.push_back(op);

    node->rasterProcess = std::make_shared<RasterProcessData>();
    node->rasterProcess->mode = RasterMode::Grayscale;

    const cam::Toolpath toolpath = cam::buildToolpath(cam::resolveJobSnapshot(doc));
    BOOST_REQUIRE(toolpath.segments.size() == 1u);
    const auto* seg = std::get_if<cam::RasterSeg>(&toolpath.segments[0].geom);
    BOOST_REQUIRE(seg != nullptr);
    BOOST_REQUIRE(seg->source != nullptr);
    // Modulated, and flagged as such so JobValidator can warn about M4.
    BOOST_TEST(seg->modulated);
    for (std::uint8_t v : seg->source->pixels) {
        BOOST_TEST(v != 0);
        BOOST_TEST(v != 255);
    }
}

// An image that was never prepared still burns: the defaults are
// error-diffusion Floyd-Steinberg, which is exactly what the operation's own
// default used to produce.
BOOST_AUTO_TEST_CASE(unprepared_image_burns_with_the_defaults)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 254.0;
    auto* node = addImageLayer(doc, QColor(128, 128, 128), 200);
    doc.operations.push_back(makeImageOperation(doc, node, 127.0));

    const cam::Toolpath toolpath = cam::buildToolpath(cam::resolveJobSnapshot(doc));
    BOOST_REQUIRE(toolpath.segments.size() == 1u);
    const auto* seg = std::get_if<cam::RasterSeg>(&toolpath.segments[0].geom);
    BOOST_REQUIRE(seg != nullptr);
    BOOST_REQUIRE(seg->source != nullptr);
    BOOST_TEST(!seg->modulated);
    for (std::uint8_t v : seg->source->pixels)
        BOOST_TEST((v == 0 || v == 255));
}

// Transparency does not burn. Qt converts a transparent pixel to Grayscale8
// as 0 -- black -- and black is FULL power in the burn domain, so an image
// with an alpha channel used to burn its own background: the area around a
// logo, an erased hole, and the padding an effect adds around the layer. The
// resolve stage composites over white first, white being the one luminance
// the conversion reads as "leave the material alone".
BOOST_AUTO_TEST_CASE(transparent_pixels_do_not_burn)
{
    Document doc;
    doc.size = QSize(400, 400);
    doc.resolutionDpi = 254.0;
    // A black square on a transparent background, the shape of every logo
    // PNG: only the square may burn.
    auto* node = addImageLayer(doc, Qt::transparent, 200);
    QImage image = node->layer->cpuImage;
    for (int y = 50; y < 150; ++y)
        for (int x = 50; x < 150; ++x)
            image.setPixelColor(x, y, Qt::black);
    node->layer->cpuImage = image;
    node->layer->textureOutdated = true;
    node->invalidateEffects();
    doc.operations.push_back(makeImageOperation(doc, node, 254.0));

    const cam::JobObjectRaster& raster = firstRaster(cam::resolveJobSnapshot(doc));
    BOOST_REQUIRE(raster.width > 0);
    long opaque = 0, transparent = 0;
    for (int y = 0; y < raster.height; ++y) {
        for (int x = 0; x < raster.width; ++x) {
            const std::uint8_t lum =
                raster.gray[static_cast<std::size_t>(y) * raster.width + x];
            // The square covers the middle HALF of the source in each axis;
            // sampled well inside it, so the resample's own edge blend is
            // not what either assertion below is measuring.
            const bool inSquare = x > raster.width * 3 / 10 && x < raster.width * 7 / 10
                && y > raster.height * 3 / 10 && y < raster.height * 7 / 10;
            if (inSquare) { BOOST_TEST(lum < 16); ++opaque; }
            else if (x < raster.width / 8 || y < raster.height / 8) {
                BOOST_TEST(lum > 240); ++transparent;
            }
        }
    }
    BOOST_TEST(opaque > 0);
    BOOST_TEST(transparent > 0);
}

// A SKEWED image burns skewed. The grid a raster scan runs on is axis-aligned
// in work space and the payload has no field for an angle, so the node's shear
// has nowhere to go in the PLACEMENT -- it goes into the pixels, which are
// warped onto the grid with everything outside the placed quad left white.
// Before this the image was merely stretched over the quad's bounding box: the
// canvas drew the parallelogram the user had dragged and the laser burned an
// upright rectangle, 50% too wide here.
BOOST_AUTO_TEST_CASE(a_sheared_image_burns_sheared)
{
    Document doc;
    doc.size = QSize(400, 400);
    doc.resolutionDpi = 254.0;      // 400px == 40mm, and 254dpi == 100µm steps
    auto* node = addImageLayer(doc, Qt::black, 200);
    // The matrix TransformController::compose() writes for a shear-only
    // gesture (rotation 0, hw == hh == 1): the frame's Y axis leans, its X
    // axis does not.
    node->transform = QTransform(1.0, 0.0, 0.5, 1.0, 0.0, 0.0);
    doc.operations.push_back(makeImageOperation(doc, node, 254.0));

    const cam::JobObjectRaster& raster = firstRaster(cam::resolveJobSnapshot(doc));
    // The bounding box of the parallelogram: 40mm + the 20mm the lean adds.
    BOOST_TEST(raster.width == 600);
    BOOST_TEST(raster.height == 400);
    BOOST_TEST(raster.originUm.x == -10000);
    BOOST_TEST(raster.originUm.y == 0);

    const auto lum = [&raster](int x, int y) {
        return raster.gray[static_cast<std::size_t>(y) * raster.width + x];
    };
    // Y leaning +x means the TOP of the image slid right and the BOTTOM left,
    // so the two corners the box gained are empty and the two opposite ones
    // are solid. A stretched (unsheared) burn has all four black.
    BOOST_TEST(lum(100,  20) > 240);
    BOOST_TEST(lum(500,  20) < 16);
    BOOST_TEST(lum(100, 380) < 16);
    BOOST_TEST(lum(500, 380) > 240);
}

// The same warp, for the transform the scope note used to call out by name: a
// ROTATED image no longer degrades to its bounding box. A quarter turn of a
// square leaves the box alone, so the only thing this can be measuring is
// whether the PIXELS turned with it.
BOOST_AUTO_TEST_CASE(a_rotated_image_burns_rotated)
{
    Document doc;
    doc.size = QSize(400, 400);
    doc.resolutionDpi = 254.0;
    auto* node = addImageLayer(doc, Qt::white, 200);
    QImage image = node->layer->cpuImage;
    for (int y = 0; y < 200; ++y)
        for (int x = 0; x < 100; ++x)
            image.setPixelColor(x, y, Qt::black);   // left half black
    node->layer->cpuImage = image;
    node->layer->textureOutdated = true;
    node->invalidateEffects();
    // A quarter turn in canvas NDC (x' = -y, y' = x), which is Y-UP: the
    // image's left edge swings to the BOTTOM.
    node->transform = QTransform(0.0, 1.0, -1.0, 0.0, 0.0, 0.0);
    doc.operations.push_back(makeImageOperation(doc, node, 254.0));

    const cam::JobObjectRaster& raster = firstRaster(cam::resolveJobSnapshot(doc));
    BOOST_TEST(raster.width == 400);
    BOOST_TEST(raster.height == 400);

    const auto lum = [&raster](int x, int y) {
        return raster.gray[static_cast<std::size_t>(y) * raster.width + x];
    };
    BOOST_TEST(lum(200, 300) < 16);     // bottom: the turned left half
    BOOST_TEST(lum(200, 100) > 240);    // top: the turned right half
}
