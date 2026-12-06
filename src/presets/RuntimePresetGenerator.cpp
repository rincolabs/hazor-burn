#include "RuntimePresetGenerator.hpp"

#include <QByteArray>
#include <QString>

#include <algorithm>
#include <cmath>

namespace runtime_presets {

namespace {

// ── provenance of every constant below, in three classes ────────────────
//   FITTED to the measured reference: the dose model (kDoseCoefficient and
//     its two exponents) and the cut speed clamps.
//   PORTED unchanged from scripts/generate-builtin-presets.py: the tier
//     boundaries (get_tier), the material work factors (mat_factor), the
//     per-tier cut power and pass depth, the engraving pair and the metal
//     marking table.
//   REASONED, with no data behind it at all: the absorption table in
//     equivalentDiodeWatts(). The script never needed it -- every machine
//     in the reference is a 450 nm diode, so there is not one measured CO2
//     or fiber row to check it against. It is the weakest thing in here.

// FNV-1a, 64-bit -- the same hash BuiltinPresetCatalog's ids come from
// (BuiltinPresetData.cpp), so the two id spaces are derived the same way
// and only the flag bit tells them apart.
std::uint64_t fnv1a64(const char* data, std::size_t size)
{
    std::uint64_t h = 0xCBF29CE484222325ULL;
    for (std::size_t i = 0; i < size; ++i) {
        h ^= static_cast<unsigned char>(data[i]);
        h *= 0x100000001B3ULL;
    }
    return h;
}

std::uint64_t fnv1a64(const QByteArray& bytes)
{
    return fnv1a64(bytes.constData(), std::size_t(bytes.size()));
}

// How much laser a machine brings, bucketed. The boundaries are the ones
// the generator script used, and they follow how diode machines are
// actually sold (a "20 W" module is ~20 W optical).
enum class PowerTier { UltraLow, Low, Mid, High, Ultra, Flagship };

// ── the cut dose model ──────────────────────────────────────────────────
// How much light a cut needs, per millimetre of path:
//
//     dose[J/mm] = kDoseCoefficient * W^kDosePowerExponent
//                                   * t_eq^kDoseThicknessExponent
//
// FITTED, not assumed: least squares on the 333 measured cuts in the
// vendored LaserGRBL reference (src/resources/presets/lasergrbl-materials.psh
// -- settings someone verified produce a cut on a named machine), with dose
// read off each row as watts x power x passes / speed. R^2 = 0.77.
//
// This replaces a per-tier reference dwell that the generator script
// carried, which embedded dose ~ W^-0.21 -- a stronger laser needing LESS
// total light per millimetre. The measured data never shows that: estimated
// inside narrow thickness bands the exponent runs +0.36, +0.17, -0.04,
// +0.59, +0.30, -0.11, and inside material families +0.11 to +0.44. Every
// one of those 14 slices sits above -0.21, so the defect was the SIGN of the
// relationship, not its calibration. The consequence was a deficit that grew
// with machine power: the old arithmetic delivered ~0.76x the measured dose
// below 8 W and ~0.32x at 16-28 W, under-dosing at all twelve optical
// powers the reference contains.
//
// What this model does NOT settle is where the cutting threshold lies. Every
// reference row is a known-GOOD setting, only one in 340 records a failure
// to cut, and 34 of them warn about flame or scorching -- so there is margin
// above an unknown number of them. This targets the middle of known-good
// practice, which is the most defensible target available, and no further.
inline constexpr double kDoseCoefficient = 0.734;
inline constexpr double kDosePowerExponent = 0.25;
// Essentially linear, which is what the arithmetic already assumed -- this
// half was right and is kept.
inline constexpr double kDoseThicknessExponent = 0.92;

// Guards against nonsense extrapolation, not shapers of the result: the dose
// model sets the speed and these only catch the ends. Both come from the
// measured reference, whose cuts run from exactly 1.00 mm/s (no row is
// slower) up to 300 mm/s. The inherited ceiling was 60 mm/s, which excluded
// 13 real rows -- all of them thin paper, neoprene or thin leather, exactly
// where a fast cut is genuine -- and so was itself a source of under-dosing.
inline constexpr double kMinCutSpeedMmPerSec = 1.0;
inline constexpr double kMaxCutSpeedMmPerSec = 300.0;

// How far past a tier's nominal pass depth a cut may go before it is given
// another pass. Without it, rounding up turns a 16% overshoot into a
// doubled pass count -- 3 mm MDF on a 10 W diode lands at 1.16 passes and
// comes back as 2, which is one of the cases a real machine does in one.
//
// FITTED, like the dose model: scanned against the measured pass counts in
// the reference, this lifts exact agreement from 51% to 61% and cuts
// over-prediction from 25% to 14%, while leaving under-prediction where it
// was (24% -> 25%). It is not a thumb on the scale for one material; the
// reference endorses it on its own.
//
// The slack is justified because maxDepthMm is a single number standing in
// for something that varies two- to threefold in practice (in the 8-16 W
// rows the implied depth per pass runs 3.0 mm at the median and 7.0 mm at
// the p90). Treating that figure as precise to 16% was the error.
inline constexpr double kPassDepthSlack = 0.25;

// What a laser of this class is run AT, for the parts the dose model above
// does not settle. The reference dwell this used to carry (`speed3mm` and
// `passes3mm`) is gone: it was the wrong-signed power scaling, and the dose
// model replaced it.
//
// `cutPower01` and `maxDepthMm` survive because dose says nothing about
// either -- the same energy can be delivered at any power by adjusting
// speed, and in any number of passes. They are NOT fitted to anything; they
// are the script's own values, kept because nothing in the reference
// contradicts them. The engraving pair is likewise unchanged and
// unvalidated: every measured engrave row in the reference is dropped by
// the import's thickness filter, so there is no data to check it against.
struct TierBaseline {
    double cutPower01;
    // How deep ONE pass is assumed to reach. Decides the pass count, which
    // divides the dose -- more passes means the same energy spread over more
    // of them, so a faster pass, not a hotter job.
    double maxDepthMm;
    double engraveSpeedMmPerSec;
    double engravePower01;
};

constexpr TierBaseline kTierBaselines[] = {
    /* UltraLow */ { 1.00,  1.0,  40.0, 0.50 },
    /* Low      */ { 1.00,  1.8,  55.0, 0.35 },
    /* Mid      */ { 1.00,  3.5,  75.0, 0.30 },
    /* High     */ { 0.90,  7.0, 100.0, 0.20 },
    /* Ultra    */ { 0.85, 11.0, 120.0, 0.16 },
    /* Flagship */ { 0.80, 16.0, 150.0, 0.12 },
};

// Metal is marked, not cut: `mark` is a legible surface mark, `dark` the
// slower pass that anneals it to a high-contrast black.
struct MetalMarking {
    double markSpeedMmPerSec;
    double markPower01;
    double darkSpeedMmPerSec;
    int darkPasses;
};

constexpr MetalMarking kMetalMarking[] = {
    /* UltraLow */ {  8.0, 1.00,  5.0, 2 },
    /* Low      */ { 10.0, 1.00,  6.0, 1 },
    /* Mid      */ { 15.0, 1.00, 10.0, 1 },
    /* High     */ { 25.0, 1.00, 15.0, 1 },
    /* Ultra    */ { 30.0, 0.95, 20.0, 1 },
    /* Flagship */ { 40.0, 0.90, 25.0, 1 },
};

const TierBaseline& baselineFor(PowerTier tier)
{
    return kTierBaselines[static_cast<int>(tier)];
}

bool nameContains(const QString& lowerName, const char* needle)
{
    return lowerName.contains(QLatin1String(needle));
}

// How much harder this material is to get through than the 3 mm plywood the
// tier table is written against. Ported verbatim from the script's
// mat_factor(), including the order of the tests -- the first match wins, so
// "KT board" has to be read as cardboard before "board" can be read as wood.
//
// The three Spanish keywords it carried are kept too, even though the
// catalogue's own names are all English now
// (src/resources/presets/PROVENANCE.md): a material the USER adds is named
// in the user's language, and a factor is a far better guess than 1.0.
double materialWorkFactor(const Material& material)
{
    const QString n = material.name.toLower();
    const QString& cat = material.category;

    if (cat == QLatin1String("Paper") || nameContains(n, "paper") || nameContains(n, "kraft"))
        return 0.15;
    if (cat == QLatin1String("Cardboard") || nameContains(n, "cardboard") || nameContains(n, "carton")
        || nameContains(n, "kt board") || nameContains(n, "board"))
        return 0.35;
    if (nameContains(n, "foam") || nameContains(n, "eva") || nameContains(n, "neoprene")
        || nameContains(n, "neopreno"))
        return 0.25;
    if (cat == QLatin1String("Leather") || nameContains(n, "leather") || nameContains(n, "cuero"))
        return 0.50;
    if (cat == QLatin1String("Fabric") || nameContains(n, "fabric") || nameContains(n, "denim")
        || nameContains(n, "cotton") || nameContains(n, "cloth") || nameContains(n, "telas"))
        return 0.18;
    if (nameContains(n, "cork"))
        return 0.40;
    if (nameContains(n, "paulownia") || nameContains(n, "balsa"))
        return 0.60;
    if (nameContains(n, "mdf"))
        return 1.35;
    if (nameContains(n, "hardwood") || nameContains(n, "birch") || nameContains(n, "eucalyptus"))
        return 1.30;
    if (cat == QLatin1String("Acrylic") || nameContains(n, "acrylic") || nameContains(n, "plexiglas")
        || nameContains(n, "abs") || nameContains(n, "pvc") || nameContains(n, "rubber"))
        return 1.25;
    return 1.0;
}

// The script's own rounding, kept so a material it already covered keeps the
// numbers it had: speeds to one decimal, powers to two.
double round1(double v) { return std::round(v * 10.0) / 10.0; }
double round2(double v) { return std::round(v * 100.0) / 100.0; }

// "3" and "0.5", never "3.0" or "0.500000" -- the same %g shape the built-in
// catalogue's own names use.
QString trimNumber(double v) { return QString::number(v, 'g', 6); }

QString thicknessLabel(double thicknessMm)
{
    return thicknessMm > 0.0 ? trimNumber(thicknessMm) + QStringLiteral(" mm") : QString();
}

QString joinName(const QString& materialName, double thicknessMm, const QString& suffix)
{
    const QString thickness = thicknessLabel(thicknessMm);
    return thickness.isEmpty() ? materialName + QLatin1Char(' ') + suffix
                               : materialName + QLatin1Char(' ') + thickness + QLatin1Char(' ') + suffix;
}

QString passesPhrase(int passes, double speedMmPerSec)
{
    return QStringLiteral("%1 %2 at %3 mm/s")
        .arg(passes)
        .arg(passes == 1 ? QStringLiteral("pass") : QStringLiteral("passes"))
        .arg(trimNumber(speedMmPerSec));
}

QString powerPhrase(double power01)
{
    return QStringLiteral("%1% power").arg(std::lround(power01 * 100.0));
}

// Everything the two presets need, before they are turned into
// OperationPresets. The description is deliberately NOT built here: the
// machine's own speed ceiling is applied after this point, and a sentence
// quoting a speed the parameters do not carry would be worse than none.
struct Derived {
    OperationProcess process;
    double speedMmPerSec;
    double power01;
    int passes;
    QString nameSuffix;
    // Which sentence shape describes this slot. A cut is explained by its
    // pass count, a mark by its speed, and the metal dark pass by both.
    enum class Phrasing { Cut, Engrave, DarkEngrave } phrasing;
    QString engraveVerb; // Phrasing::Engrave only
};

QString describe(const Derived& d)
{
    switch (d.phrasing) {
    case Derived::Phrasing::Cut:
        return QStringLiteral("%1, %2").arg(passesPhrase(d.passes, d.speedMmPerSec), powerPhrase(d.power01));
    case Derived::Phrasing::Engrave:
        return QStringLiteral("%1 at %2 mm/s, %3")
            .arg(d.engraveVerb, trimNumber(d.speedMmPerSec), powerPhrase(d.power01));
    case Derived::Phrasing::DarkEngrave:
        return QStringLiteral("High contrast thermal engraving, %1")
            .arg(passesPhrase(d.passes, d.speedMmPerSec));
    }
    return {};
}

std::array<Derived, 2> deriveMetal(PowerTier tier)
{
    const MetalMarking& m = kMetalMarking[static_cast<int>(tier)];
    std::array<Derived, 2> out;
    out[0] = { OperationProcess::Engrave, m.markSpeedMmPerSec, m.markPower01, 1,
               QStringLiteral("Surface Mark"), Derived::Phrasing::Engrave,
               QStringLiteral("Thermal surface marking") };
    // Always full power: the dark pass gets its contrast from dwell time --
    // the speed and the pass count -- not from more watts.
    out[1] = { OperationProcess::Engrave, m.darkSpeedMmPerSec, 1.0, m.darkPasses,
               QStringLiteral("Dark Engrave"), Derived::Phrasing::DarkEngrave, {} };
    return out;
}

// `equivalentWatts` is the diode-equivalent power (equivalentDiodeWatts),
// not the nameplate figure, and it is used BOTH to size the dose and to
// spend it. That is deliberate and self-consistent: a CO2 whose light this
// material absorbs three times better gets three times the equivalent
// watts, so the dose model asks for more -- and then the inversion below
// divides by the same inflated number, leaving a third of the physical
// light actually delivered. Which is the claim the absorption table makes.
std::array<Derived, 2> deriveFromFormula(PowerTier tier, double equivalentWatts,
                                         const Material& material)
{
    const TierBaseline& b = baselineFor(tier);

    // Equivalent thickness: the real thickness in units of "plywood that
    // would be this hard to get through". Floored at 0.2 mm because below
    // that the beam's own spot size, not the material, sets the limit.
    const double equivalentMm = std::max(0.2, material.thicknessMm * materialWorkFactor(material));

    // Thin paper, fabric and cardboard char and curl at full power long
    // before they are cut through, so they come down off the tier's own
    // cutting power. Power does not change the dose -- the speed below
    // absorbs it -- it changes how gently the dose is delivered.
    double cutPower = b.cutPower01;
    const QString& cat = material.category;
    const bool paperLike = cat == QLatin1String("Paper") || cat == QLatin1String("Fabric");
    if (material.thicknessMm <= 0.5 && paperLike)
        cutPower = round2(b.cutPower01 * 0.5);
    else if (material.thicknessMm <= 1.0 && (paperLike || cat == QLatin1String("Cardboard")))
        cutPower = round2(b.cutPower01 * 0.7);

    // Depth sets the pass count; energy does not. A thicker material needs
    // more bites, and each bite then gets a share of the same total dose --
    // so this changes how the cut is run, never how hot it is.
    const int passes = std::max(1,
        int(std::ceil(equivalentMm / b.maxDepthMm - kPassDepthSlack)));

    // Floored off zero on purpose. A machine with no stated power is meant
    // to be rejected by canCalculate() before it ever gets here, but a zero
    // reaching this line would make the dose zero and the division below
    // hand back a NaN speed -- which an Operation would carry into a .hburn
    // file and a job. With the floor, a caller that forgets the gate gets
    // the slowest suggestion the clamp allows instead of a poisoned one.
    const double dosePerMm = kDoseCoefficient
        * std::pow(std::max(0.01, equivalentWatts), kDosePowerExponent)
        * std::pow(equivalentMm, kDoseThicknessExponent);
    // The dose definition (watts x power x passes / speed) solved for the one
    // unknown left. Everything above is an input to this line.
    const double cutSpeed = std::clamp(
        round1(equivalentWatts * cutPower * double(passes) / dosePerMm),
        kMinCutSpeedMmPerSec, kMaxCutSpeedMmPerSec);

    // Engraving is a surface effect, so the thickness says nothing about it
    // -- only how the surface takes a mark does.
    double engraveSpeed = b.engraveSpeedMmPerSec;
    double engravePower = b.engravePower01;
    QString engraveVerb = QStringLiteral("Surface engraving");
    const QString n = material.name.toLower();
    if (cat == QLatin1String("Paper") || cat == QLatin1String("Cardboard") || nameContains(n, "paper")) {
        engraveSpeed = round1(b.engraveSpeedMmPerSec * 1.2);
        engravePower = round2(b.engravePower01 * 0.7);
    } else if (cat == QLatin1String("Fabric") || nameContains(n, "fabric") || nameContains(n, "denim")) {
        engraveSpeed = round1(b.engraveSpeedMmPerSec * 1.1);
        engravePower = round2(b.engravePower01 * 0.8);
    } else if (cat == QLatin1String("Leather") || nameContains(n, "leather")) {
        engravePower = round2(b.engravePower01 * 0.85);
    } else if (cat == QLatin1String("Acrylic") || nameContains(n, "acrylic")) {
        engraveSpeed = round1(b.engraveSpeedMmPerSec * 0.9);
        engravePower = round2(b.engravePower01 * 0.9);
        engraveVerb = QStringLiteral("Frosted surface engraving");
    }

    std::array<Derived, 2> out;
    out[0] = { OperationProcess::Cut, cutSpeed, cutPower, passes, QStringLiteral("Cut"),
               Derived::Phrasing::Cut, {} };
    out[1] = { OperationProcess::Engrave, engraveSpeed, engravePower, 1, QStringLiteral("Engrave"),
               Derived::Phrasing::Engrave, engraveVerb };
    return out;
}

bool isMetalMaterial(const Material& material)
{
    if (material.category == QLatin1String("Metal")) return true;
    const QString n = material.name.toLower();
    return nameContains(n, "steel") || nameContains(n, "metal") || nameContains(n, "aluminium")
        || nameContains(n, "aluminum");
}

double equivalentDiodeWatts(const MachineCalc& calc, bool metalMaterial)
{
    // ABSORPTION, not power. The tables are calibrated against 450 nm diode
    // watts, because that is the only kind of machine the LaserGRBL
    // reference they came from covers, and the same optical watt does very
    // different work at a different wavelength:
    //
    //   Diode  450 nm  -- the calibration basis, by definition 1.0.
    //   CO2   10.6 um  -- wood, acrylic and paper absorb it almost
    //                     completely, where a blue diode partly reflects and
    //                     scatters; bare metal reflects far IR, which is why
    //                     a CO2 marks COATED metal and not raw steel.
    //   Fiber 1.06 um  -- the one source that marks raw metal well, and the
    //                     weakest on organics (clear acrylic is close to
    //                     transparent to it).
    //
    // These are order-of-magnitude equivalences for picking a tier, not
    // measured coupling efficiencies -- which is exactly what a runtime
    // SUGGESTION is allowed to be, and why they only ever move the result
    // by one or two tiers.
    switch (calc.laserType) {
    case LaserSource::Type::Diode: return calc.opticalWatts;
    case LaserSource::Type::CO2:   return calc.opticalWatts * (metalMaterial ? 0.3 : 3.0);
    case LaserSource::Type::Fiber: return calc.opticalWatts * (metalMaterial ? 3.0 : 0.6);
    }
    return calc.opticalWatts;
}

// `watts` is an EQUIVALENT diode wattage (equivalentDiodeWatts above), not
// a nameplate figure.
PowerTier tierFor(double watts)
{
    if (watts < 4.0)  return PowerTier::UltraLow;
    if (watts < 8.0)  return PowerTier::Low;
    if (watts < 16.0) return PowerTier::Mid;
    if (watts < 28.0) return PowerTier::High;
    if (watts < 38.0) return PowerTier::Ultra;
    return PowerTier::Flagship;
}

OperationPresetId calculatedPresetId(MachineId machineId, MaterialId materialId, int slot)
{
    const QByteArray key = QByteArrayLiteral("calc-op:") + QByteArray::number(qulonglong(machineId))
        + '|' + QByteArray::number(qulonglong(materialId)) + '|' + QByteArray::number(slot);
    // Bit 63 cleared, bit 62 set: see isCalculatedPresetId().
    return kCalculatedIdBit | (fnv1a64(key) & (kCalculatedIdBit - 1));
}

} // namespace

std::uint64_t fingerprint(const MachineCalc& calc)
{
    // Field by field, in their decimal form, rather than over the struct's
    // own bytes: MachineCalc has padding between the enum and the double
    // after it, padding is indeterminate, and a cache validity test must
    // not depend on uninitialised memory. 17 significant digits is what
    // round-trips a double exactly.
    const QByteArray key = QByteArray::number(calc.opticalWatts, 'g', 17) + '|'
        + QByteArray::number(static_cast<int>(calc.laserType)) + '|'
        + QByteArray::number(calc.maxSpeedMmPerSec, 'g', 17);
    return fnv1a64(key);
}

std::array<OperationPreset, 2> presetsFor(const MachineCalc& calc, const Material& material,
                                          MachineId machineId)
{
    const bool metal = isMetalMaterial(material);
    const double watts = equivalentDiodeWatts(calc, metal);
    const PowerTier tier = tierFor(watts);
    std::array<Derived, 2> derived = metal ? deriveMetal(tier)
                                           : deriveFromFormula(tier, watts, material);

    std::array<OperationPreset, 2> out;
    for (int slot = 0; slot < 2; ++slot) {
        Derived& d = derived[slot];
        // Last, so nothing downstream of it can disagree with the machine:
        // a suggestion the gantry cannot reach is not a suggestion, and the
        // description below has to quote the speed that was actually kept.
        if (calc.maxSpeedMmPerSec > 0.0)
            d.speedMmPerSec = std::min(d.speedMmPerSec, calc.maxSpeedMmPerSec);

        OperationPreset& p = out[slot];
        p.id = calculatedPresetId(machineId, material.id, slot);
        // A calculated preset belongs to the MACHINE it was calculated for,
        // not to a catalogued model: two machines can point at the same
        // model and carry different lasers, and it is the laser that was
        // read. This is also why these never go through the modelId path
        // the built-in catalogue uses.
        p.machineId = machineId;
        p.process = d.process;
        // No mode, for the same reason the imported LaserGRBL rows have
        // none (PresetTypes.hpp): this says how fast and how hot, and
        // nothing about whether an engraving is a line, a hatch or a
        // dithered photo. The operation it creates opens on the process
        // default and the user switches it on the card.
        p.params.speedMmPerSec = d.speedMmPerSec;
        p.params.power01 = d.power01;
        p.params.passes = d.passes;
        p.materialId = material.id;
        // Never tr()'d: a preset name lands in Operation::name and is
        // written into .hburn project files, so it has to read the same in
        // every locale -- the same rule the compiled built-in table follows.
        p.name = joinName(material.name, material.thicknessMm, d.nameSuffix);
        p.description = describe(d);
        p.origin = PresetOrigin::Calculated;
    }
    return out;
}

std::vector<OperationPreset> presetsForAll(const MachineCalc& calc,
                                           const std::vector<Material>& materials,
                                           MachineId machineId)
{
    std::vector<OperationPreset> out;
    if (!canCalculate(calc)) return out;
    out.reserve(materials.size() * 2);
    for (const Material& material : materials) {
        const std::array<OperationPreset, 2> pair = presetsFor(calc, material, machineId);
        out.push_back(pair[0]);
        out.push_back(pair[1]);
    }
    return out;
}

} // namespace runtime_presets
