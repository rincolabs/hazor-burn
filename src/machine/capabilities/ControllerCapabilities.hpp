#pragma once

#include <QString>
#include <ostream>
#include <vector>

// WHAT THE PROTOCOL AND FIRMWARE CAN DO (CAM-ARCHITECTURE.md §C.2). Owned
// by the backend; refined by firmware detection at connect time (§D.2's
// GRBL handshake). Never user-editable, never serialized with the project
// — it is a fact about the controller, re-derived every time one connects,
// not a preference.
//
// This struct is what replaces MeerK40t's "capability = hasattr" model
// (§B.11): every field here is answerable before the UI offers a control,
// instead of after the user clicks and gets an AttributeError.
struct ControllerCapabilities {
    enum class Delivery { Streamed, UploadedBlob, CommandList };
    Delivery delivery = Delivery::Streamed;

    // Geometry the compiler accepts without pre-flattening.
    bool nativeArcs = false;    // GRBL G2/G3 yes; galvo no
    bool nativeCubics = false;  // nobody, today
    bool nativeRaster = false;  // a dedicated raster/scanline mode

    // Power / modulation
    bool adjustablePower = true;
    bool dynamicPowerMode = false;  // GRBL M4 / grblHAL speed-compensated
    bool constantPowerMode = true;  // GRBL M3
    bool pwmFrequencyControl = false; // galvo / some diode drivers
    bool perSegmentPower = true;    // power may change mid-job

    // Motion
    bool homing = false;
    bool physicalHoming = false;    // endstop seek, distinct from "home"
    bool softLimits = false;
    bool zAxis = false;
    bool rotary = false;
    bool separateTravelSpeed = false; // galvo jump vs mark

    // Auxiliary output
    bool airAssist = false;         // the controller has a command for it at all

    // Execution control — NOT assumed equivalent across families (§C.9)
    bool pauseResume = false;
    bool pauseIsLossless = false;    // resume continues exactly; GRBL ! does
    bool stopPreservesPosition = false; // GRBL 0x18 does NOT
    bool realtimeOverrides = false;  // feed/power override while running
    bool progressFromDevice = false; // device reports progress, vs. we infer

    // Feedback
    bool positionReporting = false;
    bool statusPolling = false;
    bool alarmReporting = false;

    // Preview
    bool redDotPreview = false; // galvo light mode, GRBL red dot
    bool framing = false;

    std::vector<QString> unsupportedReasons; // for the UI (§C.9)
};

// Needed for BOOST_TEST's failure-message formatting (mirrors PointUm.hpp).
inline std::ostream& operator<<(std::ostream& os, ControllerCapabilities::Delivery delivery)
{
    switch (delivery) {
        case ControllerCapabilities::Delivery::Streamed: return os << "Streamed";
        case ControllerCapabilities::Delivery::UploadedBlob: return os << "UploadedBlob";
        case ControllerCapabilities::Delivery::CommandList: return os << "CommandList";
    }
    return os << "Delivery(?)";
}
