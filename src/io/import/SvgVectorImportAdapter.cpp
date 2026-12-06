#include "SvgVectorImportAdapter.hpp"

#include "shape/SvgShapeConverter.hpp"

#include <QFile>
#include <QFileInfo>

QString SvgVectorImportAdapter::adapterName() const
{
    return QObject::tr("SVG drawings");
}

QStringList SvgVectorImportAdapter::supportedExtensions() const
{
    return { QStringLiteral("svg") };
}

bool SvgVectorImportAdapter::canImport(const QString& filePath) const
{
    return QFileInfo(filePath).suffix().compare(QLatin1String("svg"),
                                                Qt::CaseInsensitive) == 0;
}

ImportedVectorDocument SvgVectorImportAdapter::importFile(const QString& filePath)
{
    SvgShapeConverter converter;
    return converter.convertDocument(filePath);
}
