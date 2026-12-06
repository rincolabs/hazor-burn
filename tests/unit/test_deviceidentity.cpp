#define BOOST_TEST_MODULE device_identity
#include <boost/test/included/unit_test.hpp>

#include "machine/profile/DeviceIdentity.hpp"

// DeviceIdentity::matches() (feat-discovery-machine.md §9) -- pins the rule
// that VID+PID alone is never a match, since many GRBL boards share the
// same USB-serial bridge chip.

BOOST_AUTO_TEST_CASE(vendor_and_product_id_alone_never_match)
{
    DeviceIdentity id;
    id.vendorId = 0x1A86;
    id.productId = 0x7523;
    // No serial number, no by-id path recorded for this profile.

    BOOST_TEST(!id.matches(0x1A86, 0x7523, QString(), QString()));
    BOOST_TEST(!id.matches(0x1A86, 0x7523, QStringLiteral("ANYTHING"), QString()));
}

BOOST_AUTO_TEST_CASE(matching_serial_number_with_same_vid_pid_matches)
{
    DeviceIdentity id;
    id.vendorId = 0x1A86;
    id.productId = 0x7523;
    id.serialNumber = QStringLiteral("AB12");

    BOOST_TEST(id.matches(0x1A86, 0x7523, QStringLiteral("AB12"), QString()));
    BOOST_TEST(!id.matches(0x1A86, 0x7523, QStringLiteral("DIFFERENT"), QString()));
    BOOST_TEST(!id.matches(0x1A86, 0x9999, QStringLiteral("AB12"), QString())); // PID differs too
}

BOOST_AUTO_TEST_CASE(matching_by_id_path_matches_regardless_of_vid_pid)
{
    DeviceIdentity id;
    id.portPathHint = QStringLiteral("/dev/serial/by-id/usb-Arduino_Uno-if00");

    BOOST_TEST(id.matches(0, 0, QString(), QStringLiteral("/dev/serial/by-id/usb-Arduino_Uno-if00")));
    BOOST_TEST(!id.matches(0, 0, QString(), QStringLiteral("/dev/serial/by-id/usb-Other-if00")));
}

BOOST_AUTO_TEST_CASE(empty_identity_never_matches_anything)
{
    const DeviceIdentity id; // never confirmed yet
    BOOST_TEST(!id.matches(0x1A86, 0x7523, QStringLiteral("AB12"), QStringLiteral("/dev/serial/by-id/x")));
}
