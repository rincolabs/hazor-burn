#pragma once

#include "geometry/RectUm.hpp"
#include "machine/controller/IJobCompiler.hpp"

#include <QByteArray>

// Phase 1 step 12 (CAM-ARCHITECTURE.md §F, §E.3): a minimal SECOND
// IJobCompiler implementor, built only to prove the three-interface
// split (§C.8) and the Delivery::UploadedBlob path are real before Ruida
// (phase 3) is built on top of them -- an interface with exactly one
// implementor (GrblCompiler) tends to fit that one implementor, and the
// risk is cheapest to find here. TEST TARGET ONLY: never linked into
// Hazor (see cam-tests/CMakeLists.txt and tests/CMakeLists.txt -- neither
// lists this file), no opcode table, no swizzle, no transport, no
// registry entry, no UI. If writing this required touching
// machine_lib's interfaces, THAT would be the finding (§F step 17); it
// did not.
//
// Emits a tiny fabricated binary format for the Toolpath's straight-line
// segments: a header (magic + whole-job bounds, device micrometres, big
// endian) that can only be written AFTER the entire Toolpath has been
// walked once to compute those bounds, one fixed-size record per line
// segment, and a tail marker. This reproduces the one load-bearing
// constraint Ruida's real format has (§B.13: "the compiler must know the
// whole job's -- and each layer's -- bounding box before it can emit the
// first byte") without porting any of Ruida's actual opcodes or swizzle.
class BlobDeliveryProbe : public IJobCompiler {
public:
    ControllerCapabilities capabilities() const override;
    CompileResult compile(const cam::Toolpath& toolpath, const MachineProfile& profile,
                          const std::atomic<bool>* cancel = nullptr) override;
};

// Decodes a blob produced by BlobDeliveryProbe::compile() -- the test
// oracle for `blob_delivery_probe`, standing in for what a real emulator
// does for GRBL/Ruida (§E.1) until this family has one of its own.
struct DecodedProbeBlob {
    bool magicValid = false;
    geometry::RectUm bounds;
    std::vector<std::pair<geometry::PointUm, geometry::PointUm>> lines;
    bool tailValid = false;
};
DecodedProbeBlob decodeProbeBlob(const QByteArray& blob);
