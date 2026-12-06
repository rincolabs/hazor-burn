#include "GrblCommandInterpreter.hpp"

#include <QStringList>
#include <array>
#include <charconv>
#include <cmath>
#include <optional>
#include <system_error>

using machine::safety::AxisTarget;
using machine::safety::BeamState;
using machine::safety::CommandIntent;
using machine::safety::MotionIntent;
using machine::safety::TrackedPosition;

namespace {

constexpr double kMmPerInch = 25.4;
constexpr double kMsPerSecond = 1000.0;
constexpr double kTwoPi = 6.283185307179586;

// THE LINE, AND ITS WORDS, ON THE STACK. Sized past the longest line any
// dialect in GrblDialect.hpp accepts (grblHAL's 257 characters) rather than
// grown, because a line that does not fit is already a line the controller
// itself would refuse -- and the refusal only needs its LENGTH, which
// compactInto() reports whether or not the text fitted.
constexpr qsizetype kCompactCapacity = 320;
// A word is a letter AND at least one digit, so a compacted line of N
// characters cannot carry more than N/2 + 1 of them. Bounding the array by
// the buffer rather than by a guess means the overflow branch below is
// unreachable for every dialect that exists, instead of being a cap a long
// but legal line could run into.
constexpr int kMaxWords = static_cast<int>(kCompactCapacity / 2) + 1;

// Locale-free by construction, which is the point: std::isdigit/std::toupper
// consult the C locale, and this runs on a line the controller reads as
// plain ASCII.
constexpr bool isAsciiDigit(char c) { return c >= '0' && c <= '9'; }
constexpr char asciiUpper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 0x20) : c; }

// Trivial on purpose: `std::array<Word, kMaxWords>` is then left
// uninitialised by a default declaration instead of running 161 member
// initialisers on every line interpreted.
struct Word {
    char letter;
    double value;
};

// tokenize()'s output: the words plus how many there are, so nothing has to
// own a container.
struct WordList {
    std::array<Word, kMaxWords> words;
    int count = 0;

    const Word* begin() const { return words.data(); }
    const Word* end() const { return words.data() + count; }
};

// What grbl's protocol loop keeps of a line: spaces and control characters
// thrown away, comments dropped, letters upper-cased. The length limit is
// measured on THIS, which is why it is built before anything is parsed.
// `;` comments run to the end of the line; `(...)` comments end at `)`.
//
// Returns the FULL compacted length even when it exceeds `cap`, writing
// only what fits: the length is exactly what the "line too long" refusal
// reports, and a line that overflows this buffer is one by construction.
qsizetype compactInto(QByteArrayView line, char* dst, qsizetype cap)
{
    qsizetype out = 0;
    bool inParen = false;
    for (char c : line) {
        if (c == '\n' || c == '\r') break;
        if (inParen) {
            if (c == ')') inParen = false;
            continue;
        }
        if (c == '(') { inParen = true; continue; }
        if (c == ';') break;
        if (c == ' ' || c == '\t' || static_cast<unsigned char>(c) < 0x20) continue;
        if (out < cap) dst[out] = asciiUpper(c);
        ++out;
    }
    return out;
}

// Letter+number pairs, as grbl reads them ("G1X10.5Y-3" is three words).
// A letter with no number, or a number with no letter, is what grbl
// answers error:2/error:3 to; here it is a Malformed intent.
bool tokenize(QByteArrayView compact, WordList& out, QString& error)
{
    out.count = 0;
    const char* p = compact.data();
    const char* end = p + compact.size();
    while (p < end) {
        const char letter = *p;
        if (letter < 'A' || letter > 'Z') {
            error = QStringLiteral("unexpected character '%1'").arg(QLatin1Char(letter));
            return false;
        }
        ++p;
        const char* numberStart = p;
        if (p < end && (*p == '+' || *p == '-')) ++p;
        bool digits = false;
        while (p < end && isAsciiDigit(*p)) { ++p; digits = true; }
        if (p < end && *p == '.') {
            ++p;
            while (p < end && isAsciiDigit(*p)) { ++p; digits = true; }
        }
        if (!digits) {
            error = QStringLiteral("word '%1' has no value").arg(QLatin1Char(letter));
            return false;
        }
        // std::from_chars rather than QByteArray::toDouble(): locale-
        // independent like Qt's own, and -- the reason it is here -- it
        // reads the digits WHERE THEY LIE instead of copying them into a
        // heap QByteArray per word. The grammar it accepts deliberately has
        // no leading '+' (nor inf/nan/hex), while grbl's does, so the sign
        // is peeled off first and reapplied.
        //
        // The span is already known to be [+-]?digits[.digits] with at
        // least one digit in it -- this loop just scanned it -- so a
        // conversion failure here is a bug in that scan, not malformed
        // input. It is still reported rather than asserted.
        const char* magnitude = numberStart;
        const double sign = *magnitude == '-' ? -1.0 : 1.0;
        if (*magnitude == '+' || *magnitude == '-') ++magnitude;
        double value = 0.0;
        const auto [endPtr, ec] = std::from_chars(magnitude, p, value);
        if (ec != std::errc{} || endPtr != p) {
            error = QStringLiteral("word '%1%2' is not a number")
                .arg(QString(QLatin1Char(letter)),
                     QString::fromLatin1(numberStart, p - numberStart));
            return false;
        }
        if (out.count >= kMaxWords) {
            // Unreachable while every dialect's maxLineLength stays under
            // kCompactCapacity (interpret() refuses a longer line before
            // getting here); kept so raising one cannot silently drop words.
            error = QStringLiteral("the line has more than %1 words").arg(kMaxWords);
            return false;
        }
        out.words[out.count++] = Word{letter, sign * value};
    }
    return true;
}

// G38.2 -> 382, G92.1 -> 921, G0 -> 0: one integer per code, so the
// fractional codes can be switched on without floating-point equality.
int codeOf(double value)
{
    return static_cast<int>(std::lround(value * 10.0));
}

QString wordText(const Word& word)
{
    return QStringLiteral("%1%2").arg(QLatin1Char(word.letter)).arg(word.value, 0, 'g', 10);
}

// The axis-aligned box an arc sweeps: its two ends plus whichever of the
// four axis-extreme points of its circle lie inside the swept angle.
MotionIntent::Extent arcExtent(double sx, double sy, double ex, double ey, double cx, double cy, bool clockwise)
{
    MotionIntent::Extent extent;
    extent.minX = std::min(sx, ex);
    extent.maxX = std::max(sx, ex);
    extent.minY = std::min(sy, ey);
    extent.maxY = std::max(sy, ey);

    const double radius = std::hypot(sx - cx, sy - cy);
    const double startAngle = std::atan2(sy - cy, sx - cx);
    const double endAngle = std::atan2(ey - cy, ex - cx);
    // The swept angle, measured in the direction of travel. A start that
    // coincides with the end is a full circle in grbl, not a zero-length
    // move.
    double sweep = clockwise ? startAngle - endAngle : endAngle - startAngle;
    sweep = std::fmod(sweep + kTwoPi * 2.0, kTwoPi);
    if (sweep < 1e-9) sweep = kTwoPi;

    for (int k = 0; k < 4; ++k) {
        const double theta = k * (kTwoPi / 4.0);
        double offset = clockwise ? startAngle - theta : theta - startAngle;
        offset = std::fmod(offset + kTwoPi * 2.0, kTwoPi);
        if (offset > sweep) continue;
        const double px = cx + radius * std::cos(theta);
        const double py = cy + radius * std::sin(theta);
        extent.minX = std::min(extent.minX, px);
        extent.maxX = std::max(extent.maxX, px);
        extent.minY = std::min(extent.minY, py);
        extent.maxY = std::max(extent.maxY, py);
    }
    return extent;
}

} // namespace

GrblCommandInterpreter::GrblCommandInterpreter(GrblDialect dialect)
    : m_dialect(std::move(dialect))
{
    m_pending = m_modal;
}

void GrblCommandInterpreter::commit()
{
    m_modal = m_pending;
}

void GrblCommandInterpreter::reset()
{
    m_modal = ModalState{};
    m_pending = m_modal;
}

// The controller said what its output is doing while at rest. Only ever
// UP: a non-zero output with the mode believed off is a "beam on" line
// this interpreter never saw, and S follows the report. A report of 0
// says nothing about the parser -- after M5, or with M4 blanking a
// stationary beam, grbl's gc_state still holds the last S word and the
// next bare M3 fires at it. Lowering S here would hide exactly that.
void GrblCommandInterpreter::syncBeam(const BeamState& reported)
{
    if (reported.level <= 0.0) return;
    m_modal.s = reported.level;
    if (m_modal.spindle == ModalState::Spindle::Off)
        m_modal.spindle = ModalState::Spindle::Constant;
    m_pending = m_modal;
}

std::unique_ptr<machine::safety::ICommandInterpreter> GrblCommandInterpreter::clone() const
{
    return std::make_unique<GrblCommandInterpreter>(*this);
}

CommandIntent GrblCommandInterpreter::interpretRealtime(const QByteArray& bytes)
{
    CommandIntent intent;
    intent.kind = CommandIntent::Kind::Realtime;
    if (bytes.isEmpty()) return intent;
    const unsigned char byte = static_cast<unsigned char>(bytes.at(0));
    switch (byte) {
        case 0x18: // soft reset: modal state, spindle and position all gone
            intent.resetsController = true;
            intent.beamAfter = BeamState{};
            intent.beamChanged = true;
            m_pending = ModalState{};
            m_modal = m_pending;
            break;
        case 0x85: // jog cancel: the head stops somewhere along the jog
            intent.invalidatesPosition = true;
            break;
        default: // '!', '~', '?', the override bytes: nothing the guard tracks
            break;
    }
    return intent;
}

CommandIntent GrblCommandInterpreter::interpret(const QByteArray& line, const TrackedPosition& position)
{
    m_pending = m_modal; // a line that is refused, or changes nothing, leaves the modal state alone

    // The one buffer every interpretation below reads from; it outlives all
    // of them, which is what lets them take QByteArrayViews.
    char compactBuffer[kCompactCapacity];
    const qsizetype compactLength = compactInto(line, compactBuffer, kCompactCapacity);

    CommandIntent intent;
    if (compactLength == 0) {
        intent.kind = CommandIntent::Kind::Empty;
        return intent;
    }
    if (compactLength > m_dialect.maxLineLength) {
        intent.kind = CommandIntent::Kind::Malformed;
        intent.error = QStringLiteral("the line is %1 characters; %2 takes at most %3")
            .arg(compactLength).arg(m_dialect.displayName).arg(m_dialect.maxLineLength);
        return intent;
    }
    if (compactLength > kCompactCapacity) {
        // Only reachable if a dialect's maxLineLength is ever raised past
        // the stack buffer: what is in it is a TRUNCATED line, and judging
        // truncated bytes as if they were the whole command is the one
        // thing this layer must never do.
        intent.kind = CommandIntent::Kind::Malformed;
        intent.error = QStringLiteral("the line is %1 characters; this interpreter reads at most %2")
            .arg(compactLength).arg(kCompactCapacity);
        return intent;
    }

    const QByteArrayView compact(compactBuffer, compactLength);
    if (compact == "%") {
        intent.kind = CommandIntent::Kind::Empty;
        return intent;
    }
    if (compact.startsWith('$')) return interpretSystemCommand(compact, position);
    return interpretGcode(compact, position);
}

// grbl's `$` commands (and grblHAL's). None of them changes the G-code
// parser's modal state -- a jog is explicitly documented not to.
CommandIntent GrblCommandInterpreter::interpretSystemCommand(QByteArrayView compact,
                                                             const TrackedPosition& position)
{
    CommandIntent intent;
    const QByteArrayView body = compact.sliced(1);

    if (body.startsWith("J=")) return interpretJog(body.sliced(2), position);

    if (body == "H" || body == "HX" || body == "HY" || body == "HZ") {
        // A homing cycle: where the head ends up is the switches' decision,
        // reported afterwards -- and it clears the alarm latch on its own.
        // Single-axis forms (`$HX`/`$HY`/`$HZ`) leave the other axes unhomed.
        intent.kind = CommandIntent::Kind::Home;
        intent.invalidatesPosition = true;
        intent.partialHome = (body != "H");
        return intent;
    }
    if (body == "X") {
        intent.kind = CommandIntent::Kind::ClearAlarm;
        return intent;
    }
    if (body.isEmpty() || body == "$" || body == "#" || body == "G" || body == "I" || body == "N"
        || body == "C" || body == "SLP" || body == "HELP" || body == "LIM" || body == "PINS"
        || body == "ES" || body == "EG" || body == "I+" || body == "SS" || body == "SPINDLES") {
        intent.kind = CommandIntent::Kind::Query;
        return intent;
    }
    if (body.startsWith("RST=")) {
        intent.kind = CommandIntent::Kind::ConfigurationWrite;
        return intent;
    }
    // `$n=v` writes a setting; `$Nn=...` writes a startup line, which is a
    // G-code block the controller runs on every boot -- a configuration
    // write too, judged as such rather than as the motion it may contain.
    const qsizetype eq = body.indexOf('=');
    if (eq > 0) {
        bool numeric = true;
        for (qsizetype i = (body.at(0) == 'N' ? 1 : 0); i < eq; ++i) {
            if (!isAsciiDigit(body.at(i))) { numeric = false; break; }
        }
        if (numeric) {
            intent.kind = CommandIntent::Kind::ConfigurationWrite;
            return intent;
        }
    }
    // Everything else: a query or a command this interpreter has no model
    // of. grblHAL answers many more `$` words than plain grbl; none of them
    // moves the gantry, which is why CommandGuard lets these through by
    // default.
    intent.kind = CommandIntent::Kind::Unrecognized;
    intent.unrecognizedWords = QString::fromLatin1(compact.data(), compact.size());
    return intent;
}

// `$J=` jogs accept G20/G21/G90/G91/G53, the axis words and F, nothing
// else, and apply the parser's current units and distance mode unless the
// jog names its own -- without changing either for later lines.
CommandIntent GrblCommandInterpreter::interpretJog(QByteArrayView body, const TrackedPosition& position)
{
    CommandIntent intent;
    WordList words;
    QString error;
    if (!tokenize(body, words, error)) {
        intent.kind = CommandIntent::Kind::Malformed;
        intent.error = QStringLiteral("jog: %1").arg(error);
        return intent;
    }

    bool inches = m_modal.inches;
    bool absolute = m_modal.absolute;
    bool machineCoords = false;
    std::optional<double> x, y, z, feed;
    QStringList rejected;
    for (const Word& word : words) {
        switch (word.letter) {
            case 'G':
                switch (codeOf(word.value)) {
                    case 200: inches = true; break;
                    case 210: inches = false; break;
                    case 900: absolute = true; break;
                    case 910: absolute = false; break;
                    case 530: machineCoords = true; break;
                    default: rejected << wordText(word); break;
                }
                break;
            case 'X': x = word.value; break;
            case 'Y': y = word.value; break;
            case 'Z': z = word.value; break;
            case 'F': feed = word.value; break;
            default: rejected << wordText(word); break;
        }
    }
    if (!rejected.isEmpty()) {
        intent.kind = CommandIntent::Kind::Malformed;
        intent.error = QStringLiteral("a jog accepts only G20/G21/G90/G91/G53, X/Y/Z and F -- not %1")
            .arg(rejected.join(QLatin1Char(' ')));
        return intent;
    }
    if (!feed || *feed <= 0.0) {
        intent.kind = CommandIntent::Kind::Malformed;
        intent.error = QStringLiteral("a jog needs a positive feed rate (F)");
        return intent;
    }
    if (!x && !y && !z) {
        intent.kind = CommandIntent::Kind::Malformed;
        intent.error = QStringLiteral("a jog needs at least one axis word");
        return intent;
    }

    const double scale = inches ? kMmPerInch : 1.0;
    MotionIntent motion;
    motion.kind = MotionIntent::Kind::Jog;
    const auto resolve = [&](std::optional<double> word, std::optional<double> current,
                             std::optional<double> offset) -> std::optional<double> {
        if (!word) return std::nullopt;
        const double mm = *word * scale;
        if (machineCoords) {
            if (!offset) { motion.targetUnresolved = true; return std::nullopt; }
            return mm - *offset;
        }
        if (absolute) return mm;
        if (!current) { motion.targetUnresolved = true; return std::nullopt; }
        return *current + mm;
    };
    motion.relative = !absolute && !machineCoords;
    motion.target.x = resolve(x, position.x, position.offsetX);
    motion.target.y = resolve(y, position.y, position.offsetY);
    motion.target.z = resolve(z, position.z, position.offsetZ);

    intent.kind = CommandIntent::Kind::Motion;
    intent.motion = motion;
    intent.feedMmPerMin = *feed * scale;
    // The beam state during a jog is whatever the modal state says: a jog
    // does not touch it, and in laser mode the controller blanks it.
    intent.beamAfter = BeamState{m_modal.spindle != ModalState::Spindle::Off, m_modal.s};
    return intent;
}

CommandIntent GrblCommandInterpreter::interpretGcode(QByteArrayView compact, const TrackedPosition& position)
{
    CommandIntent intent;
    WordList words;
    QString error;
    if (!tokenize(compact, words, error)) {
        intent.kind = CommandIntent::Kind::Malformed;
        intent.error = error;
        return intent;
    }

    ModalState& next = m_pending;
    std::optional<double> x, y, z, i, j, k, r, p, l, f, s;
    bool dwell = false;
    bool machineCoords = false;     // G53, this line only
    bool frameChange = false;       // G10 / G92 / G92.1
    bool storedPosition = false;    // G28 / G30
    bool programEnd = false;        // M2 / M30
    bool programControl = false;    // M0 / M1 / M2 / M30
    bool spindleWord = false;
    bool knownWord = false;
    bool unitsSwitchedToInches = false;
    QStringList unrecognized;

    for (const Word& word : words) {
        switch (word.letter) {
            case 'G': {
                knownWord = true;
                switch (codeOf(word.value)) {
                    case 0: next.motion = ModalState::Motion::Rapid; break;
                    case 10: next.motion = ModalState::Motion::Linear; break;
                    case 20: next.motion = ModalState::Motion::ArcCw; break;
                    case 30: next.motion = ModalState::Motion::ArcCcw; break;
                    case 40: dwell = true; break;
                    case 100: frameChange = true; break;      // G10 L2/L20: moves a work offset
                    case 170: next.plane = ModalState::Plane::XY; break;
                    case 180: next.plane = ModalState::Plane::ZX; break;
                    case 190: next.plane = ModalState::Plane::YZ; break;
                    case 200:
                        if (!next.inches) unitsSwitchedToInches = true;
                        next.inches = true;
                        break;
                    case 210: next.inches = false; break;
                    case 280: case 300: storedPosition = true; break;
                    case 281: case 301: break;                // stores the position; moves nothing
                    case 382: case 383: case 384: case 385:
                        next.motion = ModalState::Motion::Probe;
                        break;
                    case 400: case 431: case 490: case 610: case 611: case 640: break; // no safety meaning
                    case 530: machineCoords = true; break;
                    case 540: case 550: case 560: case 570: case 580: case 590:
                        next.coordinateSystem = codeOf(word.value) / 10;
                        break;
                    case 800: next.motion = ModalState::Motion::None; break;
                    case 900: next.absolute = true; break;
                    case 910: next.absolute = false; break;
                    case 920: case 921: frameChange = true; break; // G92 sets an offset, G92.1 clears it
                    case 930: next.inverseTime = true; break;
                    case 940: next.inverseTime = false; break;
                    default: unrecognized << wordText(word); break;
                }
                break;
            }
            case 'M': {
                knownWord = true;
                switch (codeOf(word.value)) {
                    case 0: case 10: programControl = true; break;
                    case 20: case 300: programControl = true; programEnd = true; break;
                    case 30: next.spindle = ModalState::Spindle::Constant; spindleWord = true; break;
                    case 40: next.spindle = ModalState::Spindle::Dynamic; spindleWord = true; break;
                    case 50: next.spindle = ModalState::Spindle::Off; spindleWord = true; break;
                    case 70: case 80: case 90: break;         // coolant / air assist
                    case 560: break;                           // grblHAL parking override
                    case 620: case 630: case 640: case 650: case 660: case 670: case 680: break; // digital I/O
                    default: unrecognized << wordText(word); break;
                }
                break;
            }
            case 'X': x = word.value; break;
            case 'Y': y = word.value; break;
            case 'Z': z = word.value; break;
            case 'I': i = word.value; break;
            case 'J': j = word.value; break;
            case 'K': k = word.value; break;
            case 'R': r = word.value; break;
            case 'P': p = word.value; break;
            case 'L': l = word.value; break;
            case 'F': f = word.value; knownWord = true; break;
            case 'S': s = word.value; knownWord = true; break;
            case 'N': case 'T': knownWord = true; break;     // line numbers, tool select: inert
            default: unrecognized << wordText(word); break;
        }
    }
    (void)l;

    if (programEnd) {
        // grbl's program end restores G1 G17 G90 G94 G54 M5 M9 (gc_execute_line).
        next.motion = ModalState::Motion::Linear;
        next.plane = ModalState::Plane::XY;
        next.absolute = true;
        next.inverseTime = false;
        next.coordinateSystem = 54;
        if (next.spindle != ModalState::Spindle::Off) spindleWord = true;
        next.spindle = ModalState::Spindle::Off;
    }

    const double scale = next.inches ? kMmPerInch : 1.0;

    if (s) {
        if (*s < 0.0) {
            intent.kind = CommandIntent::Kind::Malformed;
            intent.error = QStringLiteral("a negative power (S%1)").arg(*s);
            m_pending = m_modal;
            return intent;
        }
        next.s = *s;
    }
    if (f) {
        if (*f < 0.0) {
            intent.kind = CommandIntent::Kind::Malformed;
            intent.error = QStringLiteral("a negative feed rate (F%1)").arg(*f);
            m_pending = m_modal;
            return intent;
        }
        if (next.inverseTime) {
            intent.feedUnverifiable = true;
        } else {
            intent.feedMmPerMin = *f * scale;
            next.feedMmPerMin = *f * scale;
        }
    }

    intent.beamAfter = BeamState{next.spindle != ModalState::Spindle::Off, next.s};
    intent.beamChanged = spindleWord || s.has_value();
    intent.changesUnits = unitsSwitchedToInches;
    // Only built when there is something to name. An empty QStringList is
    // free, but join() on one still hands back a QString this leaves null
    // instead -- and the whole point of this path is that a clean line
    // allocates nothing.
    if (!unrecognized.isEmpty()) intent.unrecognizedWords = unrecognized.join(QLatin1Char(' '));

    const bool hasAxisWord = x || y || z;
    // An arc with offsets and NO axis words is a FULL CIRCLE: the head
    // sweeps the whole circle and comes back to where it started, so the
    // line looks inert and is not -- a radius that leaves the bed has to be
    // judged like any other. grblHAL really runs it (pinned against the
    // firmware in test_safety_oracle.cpp); plain grbl 1.1 answers error:35
    // instead, and reading it as motion in both cases is the conservative
    // side of that difference.
    const bool arcMode = next.motion == ModalState::Motion::ArcCw
        || next.motion == ModalState::Motion::ArcCcw;
    const bool fullCircle = arcMode && !hasAxisWord && (i || j || k || r);

    if (dwell) {
        if (hasAxisWord) {
            intent.kind = CommandIntent::Kind::Malformed;
            intent.error = QStringLiteral("a dwell (G4) and axis words on one line");
            m_pending = m_modal;
            return intent;
        }
        if (!p || *p < 0.0) {
            intent.kind = CommandIntent::Kind::Malformed;
            intent.error = QStringLiteral("a dwell (G4) needs a non-negative P time");
            m_pending = m_modal;
            return intent;
        }
        intent.kind = CommandIntent::Kind::Dwell;
        intent.dwellMs = *p * kMsPerSecond; // grbl's G4 P is seconds
        return intent;
    }

    if (frameChange) {
        // The axis words belong to the offset, not to a move; where the
        // head is in the NEW frame is the controller's to report.
        intent.kind = CommandIntent::Kind::WorkFrameChange;
        intent.invalidatesPosition = true;
        return intent;
    }

    if (storedPosition) {
        // G28/G30: optionally through an intermediate point (the axis
        // words), then to a position the controller keeps.
        MotionIntent motion;
        motion.kind = MotionIntent::Kind::Rapid;
        motion.continuesToStoredPosition = true;
        if (hasAxisWord) {
            motion.relative = !next.absolute;
            const auto resolve = [&](std::optional<double> word, std::optional<double> current) -> std::optional<double> {
                if (!word) return std::nullopt;
                const double mm = *word * scale;
                if (next.absolute) return mm;
                if (!current) { motion.targetUnresolved = true; return std::nullopt; }
                return *current + mm;
            };
            motion.target.x = resolve(x, position.x);
            motion.target.y = resolve(y, position.y);
            motion.target.z = resolve(z, position.z);
        }
        intent.kind = CommandIntent::Kind::Motion;
        intent.motion = motion;
        intent.invalidatesPosition = true;
        return intent;
    }

    if (hasAxisWord || fullCircle) {
        if (next.motion == ModalState::Motion::None) {
            intent.kind = CommandIntent::Kind::Malformed;
            intent.error = QStringLiteral("axis words with motion cancelled (G80)");
            m_pending = m_modal;
            return intent;
        }
        const bool arc = arcMode;
        if (machineCoords && arc) {
            intent.kind = CommandIntent::Kind::Malformed;
            intent.error = QStringLiteral("G53 applies to G0/G1 only");
            m_pending = m_modal;
            return intent;
        }

        MotionIntent motion;
        switch (next.motion) {
            case ModalState::Motion::Rapid: motion.kind = MotionIntent::Kind::Rapid; break;
            case ModalState::Motion::Linear: motion.kind = MotionIntent::Kind::Linear; break;
            case ModalState::Motion::ArcCw:
            case ModalState::Motion::ArcCcw: motion.kind = MotionIntent::Kind::Arc; break;
            case ModalState::Motion::Probe: motion.kind = MotionIntent::Kind::Probe; break;
            case ModalState::Motion::None: break;
        }
        motion.relative = !next.absolute && !machineCoords;
        const auto resolve = [&](std::optional<double> word, std::optional<double> current,
                                 std::optional<double> offset) -> std::optional<double> {
            if (!word) return std::nullopt;
            const double mm = *word * scale;
            if (machineCoords) {
                if (!offset) { motion.targetUnresolved = true; return std::nullopt; }
                return mm - *offset;
            }
            if (next.absolute) return mm;
            if (!current) { motion.targetUnresolved = true; return std::nullopt; }
            return *current + mm;
        };
        motion.target.x = resolve(x, position.x, position.offsetX);
        motion.target.y = resolve(y, position.y, position.offsetY);
        motion.target.z = resolve(z, position.z, position.offsetZ);

        if (arc && !motion.targetUnresolved) {
            // The extent needs the whole picture: both ends in XY and the
            // centre. Without the start there is no circle; in another
            // plane the XY extent is not what bounds the move.
            if (!position.x || !position.y || next.plane != ModalState::Plane::XY) {
                motion.targetUnresolved = true;
            } else {
                const double sx = *position.x, sy = *position.y;
                const double ex = motion.target.x.value_or(sx);
                const double ey = motion.target.y.value_or(sy);
                const bool clockwise = next.motion == ModalState::Motion::ArcCw;
                std::optional<double> cx, cy;
                if (i || j) {
                    // IJ are always incremental from the start, whatever G90/G91 says.
                    cx = sx + i.value_or(0.0) * scale;
                    cy = sy + j.value_or(0.0) * scale;
                } else if (r) {
                    // grbl's own R-form centre (gcode.c): the chord's midpoint
                    // offset along its perpendicular, the side picked by the
                    // direction of travel and the sign of R.
                    double radius = *r * scale;
                    const double dx = ex - sx, dy = ey - sy;
                    const double d = std::hypot(dx, dy);
                    double h = 4.0 * radius * radius - d * d;
                    if (d < 1e-9 || h < 0.0) {
                        intent.kind = CommandIntent::Kind::Malformed;
                        intent.error = QStringLiteral("the arc's radius does not reach its end point");
                        m_pending = m_modal;
                        return intent;
                    }
                    h = -std::sqrt(h) / d;
                    if (!clockwise) h = -h;
                    if (radius < 0.0) { h = -h; radius = -radius; }
                    cx = sx + 0.5 * (dx - dy * h);
                    cy = sy + 0.5 * (dy + dx * h);
                } else {
                    intent.kind = CommandIntent::Kind::Malformed;
                    intent.error = QStringLiteral("an arc needs I/J or R");
                    m_pending = m_modal;
                    return intent;
                }
                motion.extent = arcExtent(sx, sy, ex, ey, *cx, *cy, clockwise);
            }
        }

        intent.kind = CommandIntent::Kind::Motion;
        intent.motion = motion;
        return intent;
    }

    if (intent.beamChanged) {
        intent.kind = CommandIntent::Kind::BeamControl;
        return intent;
    }
    if (programControl) {
        intent.kind = CommandIntent::Kind::ProgramControl;
        return intent;
    }
    if (knownWord || machineCoords) {
        intent.kind = CommandIntent::Kind::ModalOnly;
        return intent;
    }
    intent.kind = CommandIntent::Kind::Unrecognized;
    return intent;
}
