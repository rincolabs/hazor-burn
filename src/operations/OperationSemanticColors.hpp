#pragma once

#include "Operation.hpp"

#include <array>
#include <cstddef>
#include <limits>
#include <vector>

// Fixed semantic palettes for operation identity. These colours are shared by
// the data model and Theme tokens, and deliberately do not derive from a
// theme's neutral scale or status colours.
using OperationSemanticPalette = std::array<QColor, 3>;

// One family per identity the user can see, which is the process for Cut and
// Score and the process/mode pair for Engrave: the three processes stay
// visually identifiable, and Engrave's four modes are told apart by colour
// rather than by reading the card's Mode field.
//
// None is legacy Dots, which has no palette because it has no generator
// (Operation.hpp) -- there is nothing for a colour to identify.
enum class OperationColorFamily {
    Cut, Score, EngraveLine, EngraveFill, EngraveFillOffset, EngraveImage, None,
};

inline OperationColorFamily operationColorFamily(OperationProcess process, OperationMode mode)
{
    switch (process) {
        case OperationProcess::Cut:   return OperationColorFamily::Cut;
        case OperationProcess::Score: return OperationColorFamily::Score;
        case OperationProcess::Engrave:
            switch (mode) {
                case OperationMode::Line:        return OperationColorFamily::EngraveLine;
                case OperationMode::Fill:        return OperationColorFamily::EngraveFill;
                case OperationMode::FillOffset:  return OperationColorFamily::EngraveFillOffset;
                case OperationMode::ImageRaster: return OperationColorFamily::EngraveImage;
                case OperationMode::Dots:        return OperationColorFamily::None;
            }
            return OperationColorFamily::None;
    }
    return OperationColorFamily::Cut;
}

inline OperationColorFamily operationColorFamily(const Operation& operation)
{
    return operationColorFamily(operation.process, operation.mode);
}

inline bool hasOperationSemanticPalette(OperationColorFamily family)
{
    return family != OperationColorFamily::None;
}

inline const OperationSemanticPalette& operationSemanticPalette(OperationColorFamily family)
{
    static const OperationSemanticPalette cut{
        QColor(QStringLiteral("#EA6262")),
        QColor(QStringLiteral("#F08C8C")),
        QColor(QStringLiteral("#F5ADAD")),
    };
    static const OperationSemanticPalette score{
        QColor(QStringLiteral("#EAA24D")),
        QColor(QStringLiteral("#F1BA76")),
        QColor(QStringLiteral("#F6CEA0")),
    };
    // Engrave/Line is the one identity this model added, so it is the one
    // that needed a hue of its own. Magenta rather than the obvious green:
    // the semantic palettes must not be confusable with a status colour, and
    // Theme::colorSuccess is already a green of about this lightness.
    static const OperationSemanticPalette engraveLine{
        QColor(QStringLiteral("#D96FB2")),
        QColor(QStringLiteral("#E291C3")),
        QColor(QStringLiteral("#EBB3D5")),
    };
    static const OperationSemanticPalette engraveFill{
        QColor(QStringLiteral("#4B90E8")),
        QColor(QStringLiteral("#73ABF0")),
        QColor(QStringLiteral("#9FC6F5")),
    };
    static const OperationSemanticPalette engraveFillOffset{
        QColor(QStringLiteral("#31B59D")),
        QColor(QStringLiteral("#59CBB6")),
        QColor(QStringLiteral("#83DCCB")),
    };
    static const OperationSemanticPalette engraveImage{
        QColor(QStringLiteral("#9C78E4")),
        QColor(QStringLiteral("#B398EC")),
        QColor(QStringLiteral("#CBB5F2")),
    };

    switch (family) {
        case OperationColorFamily::Cut:               return cut;
        case OperationColorFamily::Score:             return score;
        case OperationColorFamily::EngraveLine:       return engraveLine;
        case OperationColorFamily::EngraveFill:       return engraveFill;
        case OperationColorFamily::EngraveFillOffset: return engraveFillOffset;
        case OperationColorFamily::EngraveImage:      return engraveImage;
        case OperationColorFamily::None:              return cut;
    }
    return cut;
}

inline const OperationSemanticPalette& operationSemanticPalette(OperationProcess process,
                                                                OperationMode mode)
{
    return operationSemanticPalette(operationColorFamily(process, mode));
}

inline bool isOperationSemanticColor(OperationProcess process, OperationMode mode,
                                     const QColor& color)
{
    const OperationColorFamily family = operationColorFamily(process, mode);
    if (!hasOperationSemanticPalette(family) || !color.isValid())
        return false;
    const OperationSemanticPalette& palette = operationSemanticPalette(family);
    return color == palette[0] || color == palette[1] || color == palette[2];
}

// Chooses the first unused shade. Once all three are occupied, the least-used
// shade is reused (base wins ties), preventing unbounded lightening while also
// making a shade available again as soon as its last operation is deleted.
inline QColor nextOperationSemanticColor(OperationProcess process, OperationMode mode,
                                         const std::vector<Operation>& operations)
{
    const OperationColorFamily family = operationColorFamily(process, mode);
    const OperationSemanticPalette& palette = operationSemanticPalette(family);
    std::array<std::size_t, 3> usage{};

    for (const Operation& operation : operations) {
        if (operationColorFamily(operation) != family)
            continue;
        for (std::size_t i = 0; i < palette.size(); ++i) {
            if (operation.color == palette[i]) {
                ++usage[i];
                break;
            }
        }
    }

    std::size_t selected = 0;
    std::size_t lowestUsage = std::numeric_limits<std::size_t>::max();
    for (std::size_t i = 0; i < usage.size(); ++i) {
        if (usage[i] < lowestUsage) {
            selected = i;
            lowestUsage = usage[i];
        }
    }
    return palette[selected];
}

inline void normalizeOperationSemanticColors(std::vector<Operation>& operations)
{
    std::vector<Operation> assigned;
    assigned.reserve(operations.size());
    for (Operation& operation : operations) {
        if (hasOperationSemanticPalette(operationColorFamily(operation))
            && !isOperationSemanticColor(operation.process, operation.mode, operation.color)) {
            operation.color =
                nextOperationSemanticColor(operation.process, operation.mode, assigned);
        }
        assigned.push_back(operation);
    }
}
