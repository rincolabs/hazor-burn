#include "BlobDeliveryProbe.hpp"

#include <QDataStream>
#include <QIODevice>
#include <variant>

namespace {

constexpr quint32 kProbeMagic = 0x50524F42; // "PROB"
constexpr quint32 kProbeTail = 0x454E4421;  // "END!"

} // namespace

ControllerCapabilities BlobDeliveryProbe::capabilities() const
{
    ControllerCapabilities caps;
    caps.delivery = ControllerCapabilities::Delivery::UploadedBlob;
    // Deliberately the bare minimum -- this backend exists to exercise
    // the delivery model, not to be a usable second controller family.
    caps.nativeArcs = false;
    caps.adjustablePower = false;
    caps.constantPowerMode = false;
    return caps;
}

CompileResult BlobDeliveryProbe::compile(const cam::Toolpath& toolpath, const MachineProfile&,
                                         const std::atomic<bool>*)
{
    CompileResult result;

    // The WHOLE pass over every segment happens before a single byte is
    // written -- that ordering, not the format itself, is what this class
    // exists to prove (§B.13).
    std::vector<std::pair<geometry::PointUm, geometry::PointUm>> lines;
    for (const auto& record : toolpath.segments) {
        if (const auto* line = std::get_if<cam::LineSeg>(&record.geom))
            lines.emplace_back(line->a, line->b);
    }
    if (lines.empty() || toolpath.bounds.isEmpty()) {
        result.errorMessage = QStringLiteral(
            "BlobDeliveryProbe: nothing to emit (empty toolpath or no line segments)");
        return result;
    }

    QByteArray blob;
    QDataStream out(&blob, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::BigEndian);

    // Header depends on bounds computed from the full pass above --
    // cannot be written any earlier than this point.
    out << kProbeMagic
        << static_cast<qint64>(toolpath.bounds.left) << static_cast<qint64>(toolpath.bounds.top)
        << static_cast<qint64>(toolpath.bounds.right) << static_cast<qint64>(toolpath.bounds.bottom)
        << static_cast<quint32>(lines.size());

    for (const auto& [a, b] : lines) {
        out << static_cast<qint64>(a.x) << static_cast<qint64>(a.y)
            << static_cast<qint64>(b.x) << static_cast<qint64>(b.y);
    }

    out << kProbeTail;

    auto job = std::make_shared<CompiledJob>();
    job->delivery = ControllerCapabilities::Delivery::UploadedBlob;
    job->blob = blob;
    job->estimate = toolpath.estimate;
    result.job = std::move(job);
    return result;
}

DecodedProbeBlob decodeProbeBlob(const QByteArray& blob)
{
    DecodedProbeBlob decoded;
    QDataStream in(blob);
    in.setByteOrder(QDataStream::BigEndian);

    quint32 magic = 0;
    in >> magic;
    decoded.magicValid = (magic == kProbeMagic);
    if (!decoded.magicValid) return decoded;

    qint64 left = 0, top = 0, right = 0, bottom = 0;
    quint32 count = 0;
    in >> left >> top >> right >> bottom >> count;
    decoded.bounds = geometry::RectUm{left, top, right, bottom};

    for (quint32 i = 0; i < count; ++i) {
        qint64 ax = 0, ay = 0, bx = 0, by = 0;
        in >> ax >> ay >> bx >> by;
        decoded.lines.emplace_back(geometry::PointUm{ax, ay}, geometry::PointUm{bx, by});
    }

    quint32 tail = 0;
    in >> tail;
    decoded.tailValid = (tail == kProbeTail);
    return decoded;
}
