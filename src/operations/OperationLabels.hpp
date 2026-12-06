#pragma once

#include "Operation.hpp"

#include <QCoreApplication>
#include <QString>

// The ONE human-readable name for a process and for a mode.
//
// Four panels used to carry their own copy of the old type table (the
// Operation Flow card, the Operations panel, the Quick Operations rail and
// the preset manager), which is four places for "Offset Fill" to disagree
// with "Fill Offset". They are translated through one context ("Operation")
// rather than each widget's own, so a translator sees each term once.
namespace operations {

inline QString processLabel(OperationProcess process)
{
    switch (process) {
        case OperationProcess::Cut:     return QCoreApplication::translate("Operation", "Cut");
        case OperationProcess::Score:   return QCoreApplication::translate("Operation", "Score");
        case OperationProcess::Engrave: return QCoreApplication::translate("Operation", "Engrave");
    }
    return QString();
}

inline QString modeLabel(OperationMode mode)
{
    switch (mode) {
        case OperationMode::Line:        return QCoreApplication::translate("Operation", "Line");
        case OperationMode::Fill:        return QCoreApplication::translate("Operation", "Fill");
        case OperationMode::FillOffset:  return QCoreApplication::translate("Operation", "Fill Offset");
        case OperationMode::ImageRaster: return QCoreApplication::translate("Operation", "Image Raster");
        case OperationMode::Dots:        return QCoreApplication::translate("Operation", "Dots");
    }
    return QString();
}

// The full identity, for the places that name an operation in one string (a
// preset row, a flow step). Cut and Score have one mode each, so repeating
// it there would be noise -- "Cut", not "Cut / Line".
inline QString identityLabel(OperationProcess process, OperationMode mode)
{
    if (selectableOperationModes(process).size() <= 1 && mode == OperationMode::Line)
        return processLabel(process);
    return processLabel(process) + QStringLiteral(" / ") + modeLabel(mode);
}

} // namespace operations
