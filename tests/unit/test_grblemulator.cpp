#define BOOST_TEST_MODULE grbl_emulator_roundtrip
#include <boost/test/included/unit_test.hpp>

#include "controller/backends/grbl/GrblCompiler.hpp"

#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryFile>

// Pins §G.5's `grbl_emulator_roundtrip` (Phase 1 step 16, §E.1): compiles
// a Toolpath to G-code via GrblCompiler, feeds it through MeerK40t's OWN
// G-code parser (tests/cam/grbl_emulator_oracle.py -- an independent
// implementation Hazor did not write, reading the same bytes) and checks
// the resulting motion matches the source Toolpath, in work-space
// micrometres. This is strictly ADDITIONAL confidence on top of
// test_grblcompiler.cpp's exact golden-gcode assertions, not a
// replacement for them.
//
// Skips cleanly (passes with a message, asserts nothing) if python3 or
// the vendored meerk40t checkout is missing -- both are optional, non-
// shipped tooling (tmp/ is gitignored; CAM-ARCHITECTURE.md §E.1 frames
// the whole oracle as the cheapest available confidence booster, not a
// build requirement).

namespace {

MachineProfile identityProfile()
{
    MachineProfile profile;
    profile.hardware.bed.widthUm = 100000;
    profile.hardware.bed.heightUm = 100000;
    profile.hardware.origin = machine::OriginCorner::TopLeft;
    return profile;
}

cam::Toolpath rectangleToolpath()
{
    cam::Toolpath tp;
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Constant;
    tp.settings.push_back(params);
    const cam::SettingsIndex idx{0};

    const std::array<geometry::PointUm, 5> corners = {
        geometry::PointUm{5000, 5000}, geometry::PointUm{25000, 5000},
        geometry::PointUm{25000, 15000}, geometry::PointUm{5000, 15000},
        geometry::PointUm{5000, 5000},
    };
    for (std::size_t i = 0; i + 1 < corners.size(); ++i) {
        cam::SegmentRecord rec;
        rec.geom = cam::LineSeg{corners[i], corners[i + 1]};
        rec.settings = idx;
        tp.segments.push_back(rec);
    }
    return tp;
}

QString oracleScriptPath()
{
    return QFileInfo(QString::fromUtf8(__FILE__)).absolutePath() +
        QStringLiteral("/../cam/grbl_emulator_oracle.py");
}

} // namespace

BOOST_AUTO_TEST_CASE(grbl_gcode_round_trips_through_meerk40ts_own_parser)
{
    const QString python = QStandardPaths::findExecutable(QStringLiteral("python3"));
    const QString script = oracleScriptPath();
    if (python.isEmpty() || !QFileInfo::exists(script)) {
        BOOST_TEST_MESSAGE("Skipping: python3 or the oracle script is not available");
        return;
    }
    const QString meerk40tInit = QFileInfo(script).absolutePath() +
        QStringLiteral("/../../tmp/meerk40t/meerk40t-main/meerk40t/grbl/gcodejob.py");
    if (!QFileInfo::exists(meerk40tInit)) {
        BOOST_TEST_MESSAGE("Skipping: vendored meerk40t checkout not found under tmp/");
        return;
    }

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(rectangleToolpath(), identityProfile());
    BOOST_TEST(result.ok());
    if (!result.ok()) return;

    QByteArray gcode;
    while (result.job->stream->hasNext()) gcode += result.job->stream->next();

    QTemporaryFile gcodeFile;
    BOOST_TEST(gcodeFile.open());
    gcodeFile.write(gcode);
    gcodeFile.flush();

    QProcess proc;
    proc.start(python, {script, gcodeFile.fileName()});
    BOOST_TEST(proc.waitForFinished(10000));
    const QString err = QString::fromUtf8(proc.readAllStandardError());
    if (!err.isEmpty()) BOOST_TEST_MESSAGE(err.toStdString());
    BOOST_TEST(proc.exitCode() == 0);

    const QStringList lines = QString::fromUtf8(proc.readAllStandardOutput())
        .split(QLatin1Char('\n'), Qt::SkipEmptyParts);

    // Expect exactly one RAPID (to the rectangle's first corner) followed
    // by one CUT carrying all 5 points (4 line segments, closed).
    BOOST_TEST(lines.size() == 2);
    if (lines.size() != 2) return;

    const QStringList rapidFields = lines[0].split(QLatin1Char(' '), Qt::SkipEmptyParts);
    BOOST_TEST(rapidFields.size() == 3);
    BOOST_TEST(rapidFields[0] == QStringLiteral("RAPID"));
    BOOST_TEST(rapidFields[1].toLongLong() == 5000);
    BOOST_TEST(rapidFields[2].toLongLong() == 5000);

    const QStringList cutFields = lines[1].split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const std::vector<qint64> expected = {5000, 5000, 25000, 5000, 25000, 15000, 5000, 15000, 5000, 5000};
    BOOST_TEST(static_cast<std::size_t>(cutFields.size()) == expected.size() + 1); // +1 for the "CUT" tag
    if (static_cast<std::size_t>(cutFields.size()) != expected.size() + 1) return;

    BOOST_TEST(cutFields[0] == QStringLiteral("CUT"));
    for (std::size_t i = 0; i < expected.size(); ++i)
        BOOST_TEST(cutFields[static_cast<int>(i) + 1].toLongLong() == expected[i]);
}
