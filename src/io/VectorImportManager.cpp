#include "VectorImportManager.hpp"

#include "io/import/DxfVectorImportAdapter.hpp"
#include "io/import/SvgVectorImportAdapter.hpp"
#ifdef HAZOR_WITH_PDFIUM
#include "io/import/PdfVectorImportAdapter.hpp"
#include "io/import/PdfiumLibrary.hpp"
#endif

#include <QDebug>
#include <QFileInfo>
#include <QObject>
#include <QSet>

void VectorImportManager::registerAdapter(std::unique_ptr<IVectorImportAdapter> adapter)
{
    if (adapter)
        m_adapters.push_back(std::move(adapter));
}

IVectorImportAdapter* VectorImportManager::adapterForFile(const QString& filePath) const
{
    for (const auto& adapter : m_adapters) {
        if (adapter->canImport(filePath))
            return adapter.get();
    }
    return nullptr;
}

QStringList VectorImportManager::supportedExtensions() const
{
    QSet<QString> exts;
    for (const auto& adapter : m_adapters)
        for (const QString& ext : adapter->supportedExtensions())
            exts.insert(ext.toLower());
    QStringList out(exts.begin(), exts.end());
    out.sort();
    return out;
}

QString VectorImportManager::openFileFilter() const
{
    QStringList allGlobs;
    for (const QString& ext : supportedExtensions())
        allGlobs << QStringLiteral("*.%1").arg(ext);

    QStringList filters;
    if (!allGlobs.isEmpty()) {
        filters << QStringLiteral("All supported vector files (%1)")
                       .arg(allGlobs.join(QLatin1Char(' ')));
    }
    for (const auto& adapter : m_adapters) {
        QStringList globs;
        for (const QString& ext : adapter->supportedExtensions())
            globs << QStringLiteral("*.%1").arg(ext.toLower());
        if (globs.isEmpty()) continue;
        filters << QStringLiteral("%1 (%2)")
                       .arg(adapter->adapterName(), globs.join(QLatin1Char(' ')));
    }
    filters << QStringLiteral("All files (*)");
    return filters.join(QStringLiteral(";;"));
}

ImportedVectorDocument VectorImportManager::importFile(const QString& filePath)
{
    if (IVectorImportAdapter* adapter = adapterForFile(filePath))
        return adapter->importFile(filePath);

    ImportedVectorDocument doc;
    doc.errorMessage = QObject::tr("\"%1\" is not a vector format this application can read.")
                           .arg(QFileInfo(filePath).fileName());
    return doc;
}

void registerDefaultVectorImportAdapters(VectorImportManager& manager)
{
    manager.registerAdapter(std::make_unique<SvgVectorImportAdapter>());
    manager.registerAdapter(std::make_unique<DxfVectorImportAdapter>());
#ifdef HAZOR_WITH_PDFIUM
    // PDFium is loaded at runtime, so its absence is a normal state rather
    // than an error: the adapter is left unregistered and .pdf/.ai simply do
    // not appear in the import filter. The reason is logged once, because
    // "the format is missing" is otherwise impossible to explain.
    if (pdfiumApi())
        manager.registerAdapter(std::make_unique<PdfVectorImportAdapter>());
    qInfo("%s", qUtf8Printable(pdfiumLoadDiagnostic()));
#endif
}

VectorImportManager& vectorImportManager()
{
    static VectorImportManager manager = [] {
        VectorImportManager result;
        registerDefaultVectorImportAdapters(result);
        return result;
    }();
    return manager;
}
