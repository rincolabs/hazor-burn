#include "AppDiagnostics.hpp"

#include "core/AppPaths.hpp"

#include <QCoreApplication>
#include <QStandardPaths>
#include <QSysInfo>

#include <opencv2/core/version.hpp>

AppDiagnostics AppDiagnostics::collect()
{
    AppDiagnostics d;

    // ── Application ──────────────────────────────────────────────
    d.appName    = QCoreApplication::applicationName();
    d.appVersion = QCoreApplication::applicationVersion();
    d.buildDate  = QStringLiteral(__DATE__ " " __TIME__);

    // ── System ───────────────────────────────────────────────────
    d.osName          = QSysInfo::prettyProductName();
    d.cpuArchitecture = QSysInfo::currentCpuArchitecture();

    // ── Libraries ────────────────────────────────────────────────
    d.qtVersion     = QString::fromUtf8(qVersion());
    d.opencvVersion = QStringLiteral(CV_VERSION);

    // ── Paths ─────────────────────────────────────────────────────
    d.cachePath  = AppPaths::cacheDir();
    d.configPath = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);

    return d;
}

QString AppDiagnostics::toText() const
{
    QStringList lines;

    lines << QStringLiteral("App: %1").arg(appName)
          << QStringLiteral("Version: %1").arg(appVersion)
          << QStringLiteral("Build date: %1").arg(buildDate)
          << QString()
          << QStringLiteral("OS: %1").arg(osName)
          << QStringLiteral("Architecture: %1").arg(cpuArchitecture)
          << QString()
          << QStringLiteral("Qt: %1").arg(qtVersion)
          << QStringLiteral("OpenCV: %1").arg(opencvVersion)
          << QString()
          << QStringLiteral("Cache Path: %1").arg(cachePath)
          << QStringLiteral("Config Path: %1").arg(configPath);

    return lines.join(QStringLiteral("\n"));
}
