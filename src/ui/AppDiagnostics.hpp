#pragma once

#include <QString>

// Centralized snapshot of the application environment.
// Collected synchronously and cheaply — no process launches.
// Reusable by bug reports, support screens, or log headers.
struct AppDiagnostics {
    // Application
    QString appName;
    QString appVersion;
    QString buildDate;

    // System
    QString osName;
    QString cpuArchitecture;

    // Libraries
    QString qtVersion;
    QString opencvVersion;

    // Paths (safe to display, no credentials)
    QString cachePath;
    QString configPath;

    // Collect a fresh snapshot. Fast, no async work, no process launches.
    static AppDiagnostics collect();

    // Plain-text report suitable for clipboard / bug reports.
    QString toText() const;
};
