#pragma once

#include "geometry/PointUm.hpp"
#include "machine/controller/IDeviceSession.hpp"

#include <QString>
#include <optional>

// Parses GRBL's line-oriented protocol (CAM-ARCHITECTURE.md §D.2/§B.12).
// Pure text-in, struct-out -- no I/O, so this is unit-testable without a
// transport (mirrors IJobCompiler's purity, §C.8). GrblSession owns
// splitting the raw byte stream into lines; this only interprets one
// already-delimited line.
enum class GrblLineKind { Ok, Error, Alarm, Status, Setting, Welcome, BuildInfo, Unknown };

struct GrblParsedLine {
    GrblLineKind kind = GrblLineKind::Unknown;
    int errorCode = 0;                 // Error / Alarm
    MachineStatus status;              // Status
    // MPos, WPos and WCO are three DIFFERENT things and used to share one
    // field: both position keys were assigned into `machinePosition` with no
    // break, so a grbl 0.9 report (which carries both) silently let the last
    // one win, and WCO -- the offset that relates them, present in the same
    // line -- was dropped. Any non-zero G54/G92 offset then put the position
    // readout and the G-code's own frame of reference that far apart with
    // nothing in the app aware of it. Kept separate here; GrblSession is
    // where they are combined into one reported position.
    geometry::PointUm machinePosition; // Status (MPos) -- absolute machine coordinates
    geometry::PointUm workPosition;    // Status (WPos) -- machine coordinates minus WCO
    geometry::PointUm workOffset;      // Status (WCO) -- MPos - WPos, reported periodically
    bool hasMachinePosition = false;
    bool hasWorkPosition = false;
    bool hasWorkOffset = false;
    // The third coordinate of those same three reports, when the board sends
    // one. Held apart from the PointUm fields rather than widening them: the
    // work-space point type is the CAM plane's and stays two-dimensional, so
    // Z exists here only as something to display.
    std::optional<units::Micron> machineZ;
    std::optional<units::Micron> workZ;
    std::optional<units::Micron> workOffsetZ;
    // Status (Bf:) -- planner blocks still free, i.e. grbl's own account of
    // how much of what it has ALREADY answered it has not executed yet. The
    // only number in the protocol that separates "sent" from "cut"; see
    // GrblSession::emitJobProgress(). $10 bit 1, on by default in grbl 1.1
    // and grblHAL alike, but a board can have it cleared -- hence the flag.
    int plannerBlocksFree = 0;
    bool hasBufferState = false;
    // `Bf:`'s SECOND number: bytes still free in the controller's serial RX
    // buffer. The flow-control window is an estimate of exactly this figure,
    // kept by counting characters sent and acknowledged -- so a board that
    // reports it is telling us what we are guessing at. Optional because a
    // board can report `Bf:` with one field only, and absent is not zero.
    std::optional<int> rxBufferBytesFree;
    int settingNumber = 0;             // Setting
    double settingValue = 0.0;         // Setting -- valid only when hasNumericSettingValue is true
    bool hasNumericSettingValue = false;
    QString settingText;                // Setting -- the reply's original text, numeric or not
    QString buildInfoKey;               // BuildInfo: "VER" or "OPT"
    QString buildInfoValue;             // BuildInfo: everything after the ':'
};

// WHAT `$I`'s `[OPT:...]` LINE SAYS ABOUT THE BOARD'S BUFFERS, which is the
// only place in the protocol a controller states them. "[OPT:VNM,35,255]" is
// a compile-option flag string, then the planner's block count, then the
// serial RX buffer's size in bytes -- and ignoring the last of those is how
// the application came to assume one size for every board in a family. A
// grblHAL port with a 128-byte buffer streamed against a 255-byte window
// overflows it, and an overflowed GRBL RX buffer DROPS characters: "G1 X100
// Y50" arrives as a different, syntactically valid move.
struct GrblBuildOptions {
    QString flags;
    std::optional<int> plannerBlocks;
    std::optional<int> rxBufferBytes;
};

class GrblStatusParser {
public:
    static GrblParsedLine parseLine(const QString& rawLine);
    // Pure, and separate from parseLine() because the line it reads is
    // already parsed by the time anyone wants these numbers: GrblSession
    // calls it on parsed.buildInfoValue in the BuildInfo branch.
    static GrblBuildOptions parseBuildOptions(const QString& value);
};
