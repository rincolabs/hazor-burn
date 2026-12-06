#define BOOST_TEST_MODULE grbl_settings
#include <boost/test/included/unit_test.hpp>

#include "controller/backends/grbl/GrblSettings.hpp"

// GrblSettings' named accessors (feat-discovery-machine.md §1/§5) and the
// toControllerSnapshot() builder that feeds MachineProfile's
// ControllerSettingsSnapshot (§3) -- every value present here must come out
// Detected, every absent one must stay Unknown, and nothing here ever
// assumes a work-area size (§3's bedWidthProvenance/bedHeightProvenance
// stay Unknown -- that is the wizard UI's job, not the parser's).

BOOST_AUTO_TEST_CASE(named_accessors_read_the_raw_table)
{
    GrblSettings settings;
    settings.set(30, 1000.0);
    settings.set(31, 0.0);
    settings.set(32, 1.0);
    settings.set(23, 3.0);
    settings.set(110, 6000.0);
    settings.set(111, 6000.0);
    settings.set(120, 500.0);
    settings.set(121, 500.0);
    settings.set(130, 300.0);
    settings.set(131, 200.0);

    BOOST_TEST(*settings.maxSpindleSpeed() == 1000.0);
    BOOST_TEST(*settings.minSpindleSpeed() == 0.0);
    BOOST_TEST(*settings.laserModeEnabled() == true);
    BOOST_TEST(*settings.homingDirectionMask() == 3.0);
    BOOST_TEST(*settings.maxXFeedRate() == 6000.0);
    BOOST_TEST(*settings.maxYFeedRate() == 6000.0);
    BOOST_TEST(*settings.xAcceleration() == 500.0);
    BOOST_TEST(*settings.yAcceleration() == 500.0);
    BOOST_TEST(*settings.maxXTravel() == 300.0);
    BOOST_TEST(*settings.maxYTravel() == 200.0);
}

BOOST_AUTO_TEST_CASE(accessors_for_unread_settings_are_unknown)
{
    const GrblSettings settings; // nothing read yet
    BOOST_TEST(!settings.maxSpindleSpeed().has_value());
    BOOST_TEST(!settings.maxXTravel().has_value());
}

BOOST_AUTO_TEST_CASE(snapshot_marks_every_present_value_detected)
{
    GrblSettings settings;
    settings.set(30, 1000.0);
    settings.set(32, 0.0); // laser mode OFF, still a detected fact
    settings.set(130, 300.0);
    // $31 and $131 deliberately left unread.

    const ControllerSettingsSnapshot snapshot = settings.toControllerSnapshot();

    BOOST_TEST(snapshot.maxSpindleSpeed.isUsableForGcode());
    BOOST_TEST(snapshot.maxSpindleSpeed.isHardwareConfirmed());
    BOOST_TEST(*snapshot.maxSpindleSpeed.value == 1000.0);

    BOOST_TEST(snapshot.laserMode.isHardwareConfirmed());
    BOOST_TEST(*snapshot.laserMode.value == false);

    BOOST_TEST(snapshot.maxTravelXMm.isHardwareConfirmed());
    BOOST_TEST(*snapshot.maxTravelXMm.value == 300.0);

    BOOST_TEST(!snapshot.minSpindleSpeed.value.has_value());
    BOOST_TEST(snapshot.minSpindleSpeed.provenance == SettingProvenance::Unknown);
    BOOST_TEST(!snapshot.maxTravelYMm.value.has_value());

    // The snapshot never guesses a work-area size from $130/$131 on its own.
    BOOST_TEST(snapshot.bedWidthProvenance == SettingProvenance::Unknown);
    BOOST_TEST(snapshot.bedHeightProvenance == SettingProvenance::Unknown);
}

BOOST_AUTO_TEST_CASE(suggested_and_manual_values_are_not_hardware_confirmed)
{
    TrackedValue<double> suggested;
    suggested.value = 300.0;
    suggested.provenance = SettingProvenance::Suggested;
    BOOST_TEST(!suggested.isUsableForGcode());
    BOOST_TEST(!suggested.isHardwareConfirmed());

    TrackedValue<double> manual;
    manual.value = 1000.0;
    manual.provenance = SettingProvenance::Manual;
    BOOST_TEST(manual.isUsableForGcode());
    BOOST_TEST(!manual.isHardwareConfirmed());
}
