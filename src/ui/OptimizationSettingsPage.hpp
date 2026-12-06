#pragma once

#include <QWidget>

class QDoubleSpinBox;
class QLabel;
class AppCheckBox;

// Settings page for the cut planner's optimization passes: today the one
// pass that is a user DECISION rather than a pure win.
//
// Inner-first ordering and travel minimization have no page here on purpose
// -- neither changes which lines burn, only their order, so there is nothing
// to choose. Shared-edge removal does change it, which is why it is opt-in
// and why its thresholds are visible.
class OptimizationSettingsPage : public QWidget
{
    Q_OBJECT
public:
    explicit OptimizationSettingsPage(QWidget* parent = nullptr);

    void loadSettings();
    void saveSettings();

private:
    void applyTheme();
    void updateEnabledState();

    AppCheckBox* m_removeOverlapsCheck = nullptr;
    QDoubleSpinBox* m_toleranceSpin = nullptr;
    QDoubleSpinBox* m_minOverlapSpin = nullptr;
    QDoubleSpinBox* m_minFragmentSpin = nullptr;
    QLabel* m_scopeNote = nullptr;
};
