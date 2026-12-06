#pragma once

#include "core/GridTypes.hpp"
#include "core/GuideTypes.hpp"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;

class RulerGuideSettingsPage : public QWidget {
public:
    explicit RulerGuideSettingsPage(QWidget* parent = nullptr);

    void loadSettings();
    void saveSettings();

private:
    QWidget* makeOpacityRow();
    void applyStyleSheet();
    void updateColorButton();

    QSlider*   m_iconOpacitySlider = nullptr;
    QLabel*    m_opacityLabel = nullptr;
    QCheckBox* m_showColorPaletteCb = nullptr;
    QCheckBox* m_showRulersCb = nullptr;
    QComboBox* m_unitCombo = nullptr;
    QSpinBox* m_majorTickSpin = nullptr;
    QSpinBox* m_minorDivSpin = nullptr;
    QSpinBox* m_rulerSizeSpin = nullptr;
    QCheckBox* m_mouseIndicatorCb = nullptr;

    QCheckBox* m_showGuidesCb = nullptr;
    QCheckBox* m_lockGuidesCb = nullptr;
    QCheckBox* m_guidesSnapCb = nullptr;
    QPushButton* m_guideColorBtn = nullptr;
    QSlider* m_guideOpacitySlider = nullptr;

    QCheckBox* m_snapEnabledCb = nullptr;
    QCheckBox* m_snapCanvasBoundsCb = nullptr;
    QCheckBox* m_snapCanvasCenterCb = nullptr;
    QCheckBox* m_snapGuidesCb = nullptr;
    QCheckBox* m_snapGridCb = nullptr;
    QCheckBox* m_snapObjectsCb = nullptr;
    QCheckBox* m_snapCentersCb = nullptr;
    QCheckBox* m_snapCornersCb = nullptr;
    QCheckBox* m_snapEdgesCb = nullptr;
    QCheckBox* m_snapNodesCb = nullptr;
    QCheckBox* m_snapPathsCb = nullptr;
    QCheckBox* m_snapIntersectionsCb = nullptr;
    QSpinBox* m_snapToleranceSpin = nullptr;
    QCheckBox* m_snapIndicatorsCb = nullptr;

    // The GEOMETRY of the one reference grid (core/GridTypes). Its visibility
    // and colour stay in the Properties panel, where they already live.
    QDoubleSpinBox* m_gridSpacingXSpin = nullptr;
    QDoubleSpinBox* m_gridSpacingYSpin = nullptr;
    QSpinBox* m_gridSubdivSpin = nullptr;
    QDoubleSpinBox* m_gridOriginXSpin = nullptr;
    QDoubleSpinBox* m_gridOriginYSpin = nullptr;

    QColor m_guideColor;
};
