#pragma once

#include "ui/ColorTrack.hpp"

#include <QWidget>

class QDoubleSpinBox;
class QLabel;
class QSlider;

// Compact two-line adjustment control for the Prepare Image dialog, ported
// from Hazor Studio's RawDevelopSlider. The value editor shares the label line
// while the full-width track sits underneath, which is what fits a whole
// adjustment's parameters in one column without touching the application's
// general-purpose ParamRow component.
class ImageAdjustSlider final : public QWidget {
    Q_OBJECT
public:
    using Stop = ColorTrack::Stop;

    explicit ImageAdjustSlider(const QString& label, double min, double max,
                              double defaultValue, int decimals = 2,
                              bool logarithmic = false,
                              bool centerZeroLog = false, double logBase = 2.0,
                              QWidget* parent = nullptr);

    double value() const;
    void setValue(double value);
    void setStops(const QList<Stop>& stops);

signals:
    void valueChanged(double value);

private:
    class Track;

    double sliderToValue(int sliderPosition) const;
    int valueToSlider(double value) const;
    void resetToDefault();

    QLabel* m_label = nullptr;
    Track* m_track = nullptr;
    QDoubleSpinBox* m_spin = nullptr;

    double m_min = 0.0;
    double m_max = 1.0;
    double m_defaultValue = 0.0;
    bool m_logarithmic = false;
    bool m_centerZeroLog = false;
    double m_logBase = 2.0;

    static constexpr int kSliderRange = 10000;
};
