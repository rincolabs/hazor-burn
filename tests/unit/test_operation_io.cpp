#define BOOST_TEST_MODULE operation_io
#include <boost/test/included/unit_test.hpp>

#include "operations/OperationParamsIO.hpp"

#include <QJsonObject>

// operations::io is the ONE OperationParams <-> JSON formula: the .hburn
// "operations" key and the preset library's own files persist the same types
// through it. A field that lands in the struct but not in this table is a
// setting the user can change and the file silently forgets, which is why the
// round-trip is pinned field by field rather than by spot-checking a few.

namespace {

// Every field set to something that is NOT its default, so a forgotten line
// in either direction shows up as a value falling back.
OperationParams fullyPopulated()
{
    OperationParams p;
    p.speedMmPerSec = 123.5;
    p.power01 = 0.75;
    p.minPower01 = 0.25;
    p.passes = 7;
    p.powerMode = PowerMode::Dynamic;
    p.airAssist = true;
    p.kerfMm = 0.2;
    p.kerfDirection = KerfDirection::Inward;
    p.cutDirection = CutDirection::CounterClockwise;
    p.perforationEnabled = true;
    p.perforationCutMm = 4.5;
    p.perforationSkipMm = 1.5;
    p.overcutMm = 0.8;
    p.startPauseMs = 300.0;
    p.endPauseMs = 150.0;
    p.dpi = 500.0;
    p.dither = DitherMethod::Stucki;
    p.scan = ScanMethod::VerticalUnidirectional;
    p.overscanMm = 2.5;
    p.scanAngleDeg = 37.5;
    p.crossHatch = true;
    return p;
}

} // namespace

BOOST_AUTO_TEST_CASE(every_field_round_trips)
{
    const OperationParams in = fullyPopulated();
    const OperationParams out =
        operations::io::operationParamsFromJson(operations::io::operationParamsToJson(in));

    BOOST_TEST(out.speedMmPerSec == in.speedMmPerSec);
    BOOST_TEST(out.power01 == in.power01);
    BOOST_TEST(out.minPower01 == in.minPower01);
    BOOST_TEST(out.passes == in.passes);
    BOOST_TEST(static_cast<int>(out.powerMode) == static_cast<int>(in.powerMode));
    BOOST_TEST(out.airAssist == in.airAssist);
    BOOST_TEST(out.kerfMm == in.kerfMm);
    BOOST_TEST(static_cast<int>(out.kerfDirection) == static_cast<int>(in.kerfDirection));
    BOOST_TEST(static_cast<int>(out.cutDirection) == static_cast<int>(in.cutDirection));
    BOOST_TEST(out.perforationEnabled == in.perforationEnabled);
    BOOST_TEST(out.perforationCutMm == in.perforationCutMm);
    BOOST_TEST(out.perforationSkipMm == in.perforationSkipMm);
    BOOST_TEST(out.overcutMm == in.overcutMm);
    BOOST_TEST(out.startPauseMs == in.startPauseMs);
    BOOST_TEST(out.endPauseMs == in.endPauseMs);
    BOOST_TEST(out.dpi == in.dpi);
    BOOST_TEST(static_cast<int>(out.dither) == static_cast<int>(in.dither));
    BOOST_TEST(static_cast<int>(out.scan) == static_cast<int>(in.scan));
    BOOST_TEST(out.overscanMm == in.overscanMm);
    BOOST_TEST(out.scanAngleDeg == in.scanAngleDeg);
    BOOST_TEST(out.crossHatch == in.crossHatch);
}

// Enums are written as STRINGS, not as raw int casts: this subsystem is still
// growing, and a reordered or extended enum must not silently relabel an old
// file. Checked on the two new ones, which is where a future insertion is
// most likely.
BOOST_AUTO_TEST_CASE(directions_persist_as_names)
{
    OperationParams p;
    p.kerfDirection = KerfDirection::Outward;
    p.cutDirection = CutDirection::Clockwise;

    const QJsonObject json = operations::io::operationParamsToJson(p);
    BOOST_TEST(json.value("kerfDirection").toString().toStdString() == "outward");
    BOOST_TEST(json.value("cutDirection").toString().toStdString() == "cw");
}

// Both halves of an unreadable pairing are rejected on the way in, not
// trusted: a hand-edited or third-party file does not go through the form
// that caps them.
BOOST_AUTO_TEST_CASE(out_of_range_values_are_clamped_on_read)
{
    QJsonObject json;
    json["passes"] = 70000;        // would wrap to 0 in the IR's uint16
    json["minPower01"] = 4.0;      // not a 0..1 fraction
    json["perforationCutMm"] = -3.0;
    json["overcutMm"] = -1.0;
    json["startPauseMs"] = -5.0;

    const OperationParams p = operations::io::operationParamsFromJson(json);
    BOOST_TEST(p.passes == kMaxPasses);
    BOOST_TEST(p.minPower01 == 1.0);
    BOOST_TEST(p.perforationCutMm == 0.0);
    BOOST_TEST(p.overcutMm == 0.0);
    BOOST_TEST(p.startPauseMs == 0.0);
}

// A Fill written before the hatch had an angle of its own stated its axis
// through `scan`, the field it shared with the raster traversal. Reading that
// one case keeps such a file hatching the way it did instead of silently
// turning 90 degrees.
BOOST_AUTO_TEST_CASE(a_vertical_scan_without_an_angle_reads_as_ninety_degrees)
{
    QJsonObject vertical;
    vertical["scan"] = "vertical_bidi";
    BOOST_TEST(operations::io::operationParamsFromJson(vertical).scanAngleDeg == 90.0);

    QJsonObject horizontal;
    horizontal["scan"] = "horizontal_bidi";
    BOOST_TEST(operations::io::operationParamsFromJson(horizontal).scanAngleDeg == 0.0);

    // An explicit angle always wins -- everything this build writes carries
    // the key, so the fallback above fires once at most.
    QJsonObject both;
    both["scan"] = "vertical_bidi";
    both["scanAngleDeg"] = 10.0;
    BOOST_TEST(operations::io::operationParamsFromJson(both).scanAngleDeg == 10.0);
}

// The card and the preset editor used to write these two into the untyped
// `extended` bag while nothing read them back. They are typed fields now, so
// the stale keys are dropped rather than round-tripped forever as a second,
// dead copy of a live value.
BOOST_AUTO_TEST_CASE(the_legacy_extended_keys_are_dropped)
{
    QJsonObject extended;
    extended["minPower01"] = 0.4;
    extended["airAssist"] = true;
    extended["somethingABackendOwns"] = 12;

    QJsonObject json;
    json["extended"] = extended;

    const OperationParams p = operations::io::operationParamsFromJson(json);
    BOOST_TEST(!p.extended.contains("minPower01"));
    BOOST_TEST(!p.extended.contains("airAssist"));
    // Anything else in the bag is still round-tripped verbatim: that is what
    // the bag is for.
    BOOST_TEST(p.extended.value("somethingABackendOwns").toInt() == 12);

    // And the dropped keys do NOT become the typed fields: the two were never
    // read by any stage, so there is no value there worth carrying over.
    BOOST_TEST(p.minPower01 == 0.0);
    BOOST_TEST(p.airAssist == false);
}
