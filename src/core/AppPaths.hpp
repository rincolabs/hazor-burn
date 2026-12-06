#pragma once

#include <QString>

// Single source of truth for where the application stores its file-based user
// data (presets, agent configs, swatches). Resolves to the standard Qt
// per-application data location, i.e. "<data>/Rincolabs/Hazor Burn" once the
// organization/application names are set in main().
namespace AppPaths {

// Application data directory, created on first access.
QString dataDir();

// Absolute path to a file directly inside dataDir().
QString dataFile(const QString& fileName);

// Absolute path to a subdirectory inside dataDir(), created if missing.
QString subDir(const QString& name);

// Per-application cache directory (QStandardPaths::CacheLocation), created on
// first access. Distinct from dataDir(): cache is disposable and may be cleared
// by the app or the OS. Installed models live in dataDir(), never here.
QString cacheDir();

// Absolute path to a subdirectory inside cacheDir(), created if missing.
QString cacheSubDir(const QString& name);

// Root of the vendored third-party tree ("3rdparty"). Resolved relative to
// the executable, covering: next to
// the binary, a Unix <prefix>/bin layout, the AppImage AppDir root
// (usr/bin -> ../../3rdparty), a macOS bundle, and the source tree (dev).
// Returns the canonical path even when it does not yet exist; never created here.
QString thirdPartyDir();

} // namespace AppPaths
