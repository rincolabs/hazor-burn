#include "ui/rmlui/RmlUiMarkup.hpp"

#include "ui/rmlui/RmlUiTheme.hpp"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

namespace {

// <include src="..."/> -- attribute quoting is fixed rather than permissive,
// because these files are ours and a typo should fail loudly at load time.
const QRegularExpression& includePattern()
{
    static const QRegularExpression pattern(QStringLiteral("<include\\s+src=\"([^\"]+)\"\\s*/>"));
    return pattern;
}

bool expand(const QString& path, QStringList& openFiles, QString& out, QString* error)
{
    if (openFiles.contains(path)) {
        if (error)
            *error = QStringLiteral("include cycle at %1 (via %2)").arg(path, openFiles.join(QStringLiteral(" -> ")));
        return false;
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("cannot read %1").arg(path);
        return false;
    }
    const QString markup = QString::fromUtf8(file.readAll());

    const QString directory = QFileInfo(path).path();
    openFiles.append(path);

    qsizetype cursor = 0;
    auto matches = includePattern().globalMatch(markup);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        out += markup.mid(cursor, match.capturedStart() - cursor);
        if (!expand(directory + QLatin1Char('/') + match.captured(1), openFiles, out, error))
            return false;
        cursor = match.capturedEnd();
    }
    out += markup.mid(cursor);

    openFiles.removeLast();
    return true;
}

} // namespace

QString rmlui::loadDocumentMarkup(const QString& path, QString* error)
{
    if (error)
        error->clear();
    QStringList openFiles;
    QString markup;
    if (!expand(path, openFiles, markup, error))
        return {};
    return rmlui::applyThemeTokens(markup);
}
