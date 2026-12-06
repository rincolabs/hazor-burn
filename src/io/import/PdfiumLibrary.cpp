#include "PdfiumLibrary.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QStringList>

namespace {

QString g_diagnostic;

// The file name as each package ships it. Deliberately not a bare "pdfium"
// handed to QLibrary's own suffix guessing: the Windows DLL has no "lib"
// prefix and the Linux one does, and spelling both out keeps the search
// predictable instead of platform-dependent.
QString runtimeFileName()
{
#if defined(Q_OS_WIN)
    return QStringLiteral("pdfium.dll");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("libpdfium.dylib");
#else
    return QStringLiteral("libpdfium.so");
#endif
}

// Only locations tied to the executable, never $PATH or the current directory:
// which PDF reader a cut file is parsed by should not depend on what else is
// installed on the machine.
//
// The build stages the library next to the binary (POST_BUILD in
// CMakeLists.txt) and both packages ship it there too, so the first candidate
// is the one that normally answers. The second is the AppImage layout, where
// the executable lands in usr/bin and its libraries in usr/lib.
//
// This depends on QCoreApplication existing: before it does,
// applicationDirPath() is the process's working directory and the search would
// miss. Every caller reaches this through vectorImportManager(), which is
// first touched by MainWindow -- well after QApplication is constructed in
// main(). Resolving it from a static initializer instead would make PDF
// support vanish silently, since an unresolved library is a supported state.
QStringList candidatePaths()
{
    const QString fileName = runtimeFileName();
    const QDir binary(QCoreApplication::applicationDirPath());
    return {
        binary.absoluteFilePath(fileName),
        QDir::cleanPath(binary.absoluteFilePath(QStringLiteral("../lib/") + fileName)),
    };
}

const PdfiumApi* resolveApi()
{
    static PdfiumApi api;
    QStringList attempts;

    for (const QString& path : candidatePaths()) {
        if (!QFileInfo::exists(path)) {
            attempts << QStringLiteral("%1 (not present)").arg(path);
            continue;
        }
        QLibrary library(path);
        if (!library.load()) {
            attempts << QStringLiteral("%1 (%2)").arg(path, library.errorString());
            continue;
        }

        QStringList missing;
#define HAZOR_PDFIUM_RESOLVE(name)                                             \
    api.name = reinterpret_cast<pdfium_fn::Fn_##name>(library.resolve(#name));      \
    if (!api.name) missing << QStringLiteral(#name);
        HAZOR_PDFIUM_FUNCTIONS(HAZOR_PDFIUM_RESOLVE)
#undef HAZOR_PDFIUM_RESOLVE

        if (!missing.isEmpty()) {
            // A library that loads but lacks entry points is a version
            // mismatch, not an absent dependency, so it is reported as its own
            // failure rather than being silently skipped. Unloading keeps the
            // process from holding 8 MB it cannot use.
            attempts << QStringLiteral("%1 (missing %2 of %3 entry points: %4)")
                            .arg(path)
                            .arg(missing.size())
                            .arg(sizeof(PdfiumApi) / sizeof(void*))
                            .arg(missing.mid(0, 4).join(QStringLiteral(", ")));
            library.unload();
            continue;
        }

        // Once per process, and never torn down: PDFium's own teardown would
        // have to outlive every imported document, and a process that imported
        // one PDF may well import another.
        api.FPDF_InitLibrary();
        g_diagnostic = QStringLiteral("PDFium loaded from %1").arg(path);
        return &api;
    }

    g_diagnostic = QStringLiteral("PDFium not loaded, so PDF/AI import is unavailable. Tried: %1")
                       .arg(attempts.join(QStringLiteral("; ")));
    return nullptr;
}

} // namespace

const PdfiumApi* pdfiumApi()
{
    // Magic statics are thread-safe, which is what makes this callable from
    // the import worker and from adapter registration without a mutex.
    static const PdfiumApi* api = resolveApi();
    return api;
}

QString pdfiumLoadDiagnostic()
{
    return g_diagnostic;
}
