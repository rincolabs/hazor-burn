#define BOOST_TEST_MODULE blob_delivery_probe
#include <boost/test/included/unit_test.hpp>

#include "../cam/BlobDeliveryProbe.hpp"
#include "controller/backends/grbl/GrblCompiler.hpp"

// Pins §G.5's `blob_delivery_probe` and `abstraction_is_backend_agnostic`
// (Phase 1 step 17, §F). BlobDeliveryProbe is test-target-only; this file
// is its own test, kept in tests/unit/ alongside every other G.5 test
// rather than in tests/cam/ with the probe itself.

namespace {

MachineProfile makeProfile()
{
    MachineProfile profile;
    profile.hardware.bed.widthUm = 100000;
    profile.hardware.bed.heightUm = 100000;
    profile.hardware.origin = machine::OriginCorner::TopLeft;
    return profile;
}

// A rectangle -- 4 line segments with a non-trivial, non-origin bounding
// box, so the header really does depend on more than one segment.
cam::Toolpath rectangleToolpath()
{
    cam::Toolpath tp;
    OperationParams params;
    params.speedMmPerSec = 10.0;
    tp.settings.push_back(params);
    const cam::SettingsIndex idx{0};

    const std::array<geometry::PointUm, 5> corners = {
        geometry::PointUm{5000, 5000}, geometry::PointUm{25000, 5000},
        geometry::PointUm{25000, 15000}, geometry::PointUm{5000, 15000},
        geometry::PointUm{5000, 5000},
    };
    for (std::size_t i = 0; i + 1 < corners.size(); ++i) {
        cam::SegmentRecord rec;
        rec.geom = cam::LineSeg{corners[i], corners[i + 1]};
        rec.settings = idx;
        tp.segments.push_back(rec);
        tp.bounds = tp.bounds.united(geometry::RectUm::fromPoints(corners[i], corners[i + 1]));
    }
    return tp;
}

} // namespace

BOOST_AUTO_TEST_CASE(blob_round_trips_bounds_and_every_segment)
{
    const cam::Toolpath tp = rectangleToolpath();

    BlobDeliveryProbe probe;
    BOOST_TEST(probe.capabilities().delivery == ControllerCapabilities::Delivery::UploadedBlob);

    const CompileResult result = probe.compile(tp, makeProfile());
    BOOST_TEST(result.ok());
    BOOST_TEST(result.job->delivery == ControllerCapabilities::Delivery::UploadedBlob);
    BOOST_TEST(!result.job->blob.isEmpty());

    const DecodedProbeBlob decoded = decodeProbeBlob(result.job->blob);
    BOOST_TEST(decoded.magicValid);
    BOOST_TEST(decoded.tailValid);
    BOOST_TEST(decoded.bounds.left == tp.bounds.left);
    BOOST_TEST(decoded.bounds.top == tp.bounds.top);
    BOOST_TEST(decoded.bounds.right == tp.bounds.right);
    BOOST_TEST(decoded.bounds.bottom == tp.bounds.bottom);
    BOOST_TEST(decoded.lines.size() == tp.segments.size());
}

BOOST_AUTO_TEST_CASE(empty_toolpath_is_refused_not_emitted_as_garbage)
{
    const cam::Toolpath tp; // empty
    BlobDeliveryProbe probe;
    const CompileResult result = probe.compile(tp, makeProfile());
    BOOST_TEST(!result.ok());
}

// The abstraction claim (§E.3/§F step 17): the exact same Toolpath value
// compiles through two unrelated IJobCompiler implementations -- one
// Streamed, one UploadedBlob -- with no change to cam_lib, ops_lib, or
// the Toolpath type itself. This test touching only GrblCompiler.hpp and
// BlobDeliveryProbe.hpp, both consuming the identical `tp`, IS the proof:
// if the abstraction leaked, one of the two would need a special case.
BOOST_AUTO_TEST_CASE(abstraction_is_backend_agnostic)
{
    const cam::Toolpath tp = rectangleToolpath();
    const MachineProfile profile = makeProfile();

    GrblCompiler grbl;
    const CompileResult streamed = grbl.compile(tp, profile);
    BOOST_TEST(streamed.ok());
    BOOST_TEST(streamed.job->delivery == ControllerCapabilities::Delivery::Streamed);

    BlobDeliveryProbe probe;
    const CompileResult blobbed = probe.compile(tp, profile);
    BOOST_TEST(blobbed.ok());
    BOOST_TEST(blobbed.job->delivery == ControllerCapabilities::Delivery::UploadedBlob);
}
