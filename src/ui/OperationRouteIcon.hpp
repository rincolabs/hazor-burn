#pragma once

#include <QWidget>

// Shared header glyph for operation-related surfaces (Operation Flow and Quick
// Operations). Draws the stacked-layers flow emblem directly with the theme's
// secondary ink so it follows theme changes without a raster asset.
class OperationRouteIcon final : public QWidget {
public:
    explicit OperationRouteIcon(QWidget* parent = nullptr);

protected:
    void paintEvent(QPaintEvent* event) override;
};
