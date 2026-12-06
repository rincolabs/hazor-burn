#include "GrblStatusParser.hpp"

#include "geometry/Units.hpp"

namespace {

MachineStatus::Major majorFromStateWord(const QString& word)
{
    if (word == QStringLiteral("Idle")) return MachineStatus::Major::Idle;
    if (word == QStringLiteral("Run")) return MachineStatus::Major::Busy;
    if (word == QStringLiteral("Jog")) return MachineStatus::Major::Busy;
    if (word == QStringLiteral("Home")) return MachineStatus::Major::Busy;
    if (word == QStringLiteral("Check")) return MachineStatus::Major::Busy;
    if (word == QStringLiteral("Sleep")) return MachineStatus::Major::Idle;
    if (word.startsWith(QStringLiteral("Hold"))) return MachineStatus::Major::Hold;
    if (word.startsWith(QStringLiteral("Door"))) return MachineStatus::Major::Hold;
    if (word.startsWith(QStringLiteral("Alarm"))) return MachineStatus::Major::Alarm;
    return MachineStatus::Major::Busy; // unrecognized -- err on the side of "not idle"
}

// grbl 0.9 and earlier reported "<Idle,MPos:0.000,0.000,0.000,WPos:0.000,
// 0.000,0.000>" -- one flat comma list, with the coordinate separators
// indistinguishable from the field separators. Re-group it into the same
// shape 1.1's '|' split produces by starting a new field only on a token
// that carries its own "Key:" prefix; everything else belongs to the field
// before it. (LaserGRBL switches on exactly this fork in
// StatusReportVersion(); without it the whole report lands in the state
// word and every 0.9 board reads as "not idle".)
QStringList splitLegacyStatusFields(const QString& body)
{
    QStringList fields;
    for (const QString& token : body.split(QLatin1Char(','))) {
        const bool startsNewField = fields.isEmpty() || token.contains(QLatin1Char(':'));
        if (startsNewField) fields.append(token);
        else fields.last().append(QLatin1Char(',')).append(token);
    }
    return fields;
}

// "<Idle|MPos:0.000,0.000,0.000|FS:0,0>" -- strip the angle brackets, split
// on '|'. The first field is always the state word, optionally with a
// ":N" suffix (Hold:0, Door:1, Alarm:1) carried verbatim as `minor`.
bool parseStatusReport(const QString& line, GrblParsedLine& out)
{
    const QString body = line.mid(1, line.length() - 2);
    const QStringList fields = body.contains(QLatin1Char('|'))
        ? body.split(QLatin1Char('|'))
        : splitLegacyStatusFields(body);
    if (fields.isEmpty() || fields.first().isEmpty()) return false;

    const QString stateWord = fields.first();
    out.status.major = majorFromStateWord(stateWord);
    out.status.minor = stateWord;

    // One parse per key, each into its own field. A report carries MPos OR
    // WPos (grbl 1.1, decided by $10) or both (0.9), plus WCO every so
    // often; whoever consumes this decides which frame it wants, which it
    // cannot do if they arrive glued together.
    const auto readAxes = [](const QString& field, const QString& key, geometry::PointUm& out,
                             std::optional<units::Micron>& outZ) {
        const QStringList coords = field.mid(key.length()).split(QLatin1Char(','));
        if (coords.size() < 2) return false;
        out = geometry::PointUm{units::mmToUm(coords[0].toDouble()),
                                units::mmToUm(coords[1].toDouble())};
        // A two-axis build sends two numbers; absent is NOT zero, which is
        // why this stays an optional all the way to the readout.
        if (coords.size() >= 3) outZ = units::mmToUm(coords[2].toDouble());
        return true;
    };
    for (int i = 1; i < fields.size(); ++i) {
        const QString& field = fields[i];
        const QString mpos = QStringLiteral("MPos:");
        const QString wpos = QStringLiteral("WPos:");
        const QString wco = QStringLiteral("WCO:");
        if (field.startsWith(mpos))
            out.hasMachinePosition = readAxes(field, mpos, out.machinePosition, out.machineZ);
        else if (field.startsWith(wpos))
            out.hasWorkPosition = readAxes(field, wpos, out.workPosition, out.workZ);
        else if (field.startsWith(wco))
            out.hasWorkOffset = readAxes(field, wco, out.workOffset, out.workOffsetZ);
        else if (field.startsWith(QStringLiteral("Bf:"))) {
            const QStringList pair = field.mid(3).split(QLatin1Char(','));
            bool ok = false;
            const int free = pair.isEmpty() ? 0 : pair[0].toInt(&ok);
            if (ok) {
                out.plannerBlocksFree = free;
                out.hasBufferState = true;
            }
            if (pair.size() >= 2) {
                bool rxOk = false;
                const int rxFree = pair[1].toInt(&rxOk);
                if (rxOk && rxFree >= 0) out.rxBufferBytesFree = rxFree;
            }
        } else if (field.startsWith(QStringLiteral("FS:"))) {
            const QStringList pair = field.mid(3).split(QLatin1Char(','));
            if (pair.size() >= 2) out.status.laserPower = pair[1].toDouble();
        } else if (field.startsWith(QStringLiteral("F:"))) {
            // grbl 0.9/1.1 without a spindle in the report: feed only, so
            // the beam state is unknown rather than off.
            const QStringList pair = field.mid(2).split(QLatin1Char(','));
            if (pair.size() >= 2) out.status.laserPower = pair[1].toDouble();
        }
    }
    out.kind = GrblLineKind::Status;
    return true;
}

} // namespace

// "VNM,35,255" -> flags "VNM", 35 planner blocks, a 255-byte RX buffer.
// Each field is accepted only if it is a number in a range a real board could
// report: a zero or negative planner count says nothing, and an RX buffer
// below 64 bytes is smaller than grbl's own smallest build and far more
// likely to be a field this parse has misread than a board to be believed.
// Anything rejected stays nullopt, and the caller keeps its conservative
// fallback -- which is the whole point of reading this at all.
GrblBuildOptions GrblStatusParser::parseBuildOptions(const QString& value)
{
    GrblBuildOptions out;
    const QStringList parts = value.split(QLatin1Char(','));
    if (parts.isEmpty()) return out;
    out.flags = parts[0].trimmed();
    if (parts.size() >= 2) {
        bool ok = false;
        const int blocks = parts[1].trimmed().toInt(&ok);
        if (ok && blocks > 0) out.plannerBlocks = blocks;
    }
    if (parts.size() >= 3) {
        bool ok = false;
        const int rxBytes = parts[2].trimmed().toInt(&ok);
        if (ok && rxBytes >= 64) out.rxBufferBytes = rxBytes;
    }
    return out;
}

GrblParsedLine GrblStatusParser::parseLine(const QString& rawLine)
{
    GrblParsedLine out;
    const QString line = rawLine.trimmed();
    if (line.isEmpty()) return out; // Unknown

    if (line.compare(QStringLiteral("ok"), Qt::CaseInsensitive) == 0) {
        out.kind = GrblLineKind::Ok;
        return out;
    }
    if (line.startsWith(QStringLiteral("error:"), Qt::CaseInsensitive)) {
        out.kind = GrblLineKind::Error;
        out.errorCode = line.mid(6).trimmed().toInt();
        return out;
    }
    if (line.startsWith(QStringLiteral("ALARM:"), Qt::CaseInsensitive)) {
        out.kind = GrblLineKind::Alarm;
        out.errorCode = line.mid(6).trimmed().toInt();
        return out;
    }
    // $I's response lines: "[VER:1.1h.20170801:]", "[OPT:VNM,35,255]".
    if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
        const QString body = line.mid(1, line.length() - 2);
        const int colon = body.indexOf(QLatin1Char(':'));
        if (colon > 0) {
            out.kind = GrblLineKind::BuildInfo;
            out.buildInfoKey = body.left(colon);
            out.buildInfoValue = body.mid(colon + 1);
            return out;
        }
    }
    if (line.startsWith(QLatin1Char('<')) && line.endsWith(QLatin1Char('>'))) {
        if (parseStatusReport(line, out)) return out;
    }
    if (line.startsWith(QLatin1Char('$')) && line.contains(QLatin1Char('='))) {
        const int eq = line.indexOf(QLatin1Char('='));
        bool numOk = false;
        const int num = line.mid(1, eq - 1).toInt(&numOk);
        if (numOk) {
            out.kind = GrblLineKind::Setting;
            out.settingNumber = num;
            out.settingText = line.mid(eq + 1).trimmed();
            out.settingValue = out.settingText.toDouble(&out.hasNumericSettingValue);
            return out;
        }
    }
    if (line.startsWith(QStringLiteral("Grbl"), Qt::CaseInsensitive)) {
        out.kind = GrblLineKind::Welcome;
        return out;
    }
    return out; // Unknown
}
