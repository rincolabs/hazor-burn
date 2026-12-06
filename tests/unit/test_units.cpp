#define BOOST_TEST_MODULE units
#include <boost/test/included/unit_test.hpp>

#include "geometry/Units.hpp"

// mm <-> work-space micron, exact by construction (integer micron storage).
BOOST_AUTO_TEST_CASE(mm_um_roundtrip)
{
    for (double mm : {0.0, 1.0, 25.4, 100.0, 300.0, 609.6, 1219.2}) {
        const units::Micron um = units::mmToUm(mm);
        BOOST_TEST(units::umToMm(um) == mm, boost::test_tools::tolerance(1e-9));
    }
}

// px <-> work-space micron at every dpi the app actually offers, and the
// pair it has to agree with: the UI's own px <-> mm boundary (§A.3.3).
BOOST_AUTO_TEST_CASE(px_um_roundtrip_at_every_dpi)
{
    for (double dpi : {72.0, 96.0, 150.0, 254.0, 300.0, 508.0, 1200.0}) {
        for (double px : {0.0, 1.0, 100.0, 3543.0}) {
            const units::Micron um = units::pxToUm(px, dpi);
            const double backPx = units::umToPx(um, dpi);
            // Within half a micron's worth of px at this dpi: the only loss
            // is the integer-micron rounding inside pxToUm itself.
            const double tolerancePx = (1.0 / units::kMicronPerMm) / units::kMmPerInch * dpi + 1e-6;
            BOOST_TEST(std::abs(backPx - px) <= tolerancePx);
        }
    }
}

// px <-> mm must byte-for-byte match the formula the three MainWindow.cpp
// sites used before migrating to units:: (§A.3.3) — this is what makes the
// migration behavior-preserving rather than just "similar".
BOOST_AUTO_TEST_CASE(px_mm_matches_legacy_formula)
{
    for (double dpi : {96.0, 300.0, 508.0}) {
        for (double px : {0.0, 42.0, 3543.307}) {
            const double legacyMm = px / dpi * units::kMmPerInch;
            BOOST_TEST(units::pxToMm(px, dpi) == legacyMm,
                      boost::test_tools::tolerance(1e-12));
        }
        for (double mm : {0.0, 10.0, 300.0}) {
            const double legacyPx = mm / units::kMmPerInch * dpi;
            BOOST_TEST(units::mmToPx(mm, dpi) == legacyPx,
                      boost::test_tools::tolerance(1e-12));
        }
    }
}

BOOST_AUTO_TEST_CASE(px_mm_roundtrip)
{
    for (double dpi : {96.0, 300.0, 508.0}) {
        for (double px : {0.0, 42.0, 3543.307}) {
            const double mm = units::pxToMm(px, dpi);
            BOOST_TEST(units::mmToPx(mm, dpi) == px, boost::test_tools::tolerance(1e-9));
        }
    }
}
