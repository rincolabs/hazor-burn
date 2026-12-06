#pragma once

#include "operations/Operation.hpp"
#include "transform/TestGrid.hpp"

#include <QDialog>

#include <optional>

class AppCheckBox;
class AppComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QTimer;
class ScrubbableValueInput;

// Test Generator: the matrix of cells for a material test, each cell a
// different (X, Y) parameter pair (feat-test-generator.md).
//
// A REAL WINDOW, modeless Qt::Tool, same shape as ArrayDialog and
// OffsetShapesDialog and for the same reason -- MainWindow is frameless, so a
// modal QDialog would come up as an undecorated panel pinned over the canvas
// the operator is laying the test out against.
//
// Unlike those two, this dialog is seeded with machine- and material-aware
// starting values (the constructor's baseSeed/labelSeed/maxSpeedMmPerSec)
// because it creates art from nothing rather than acting on a selection --
// there is no existing operation to read defaults from.
class TestGridDialog final : public QDialog {
    Q_OBJECT

public:
    TestGridDialog(const OperationParams& baseSeed, const OperationParams& labelSeed,
                   std::optional<double> maxSpeedMmPerSec, QWidget* parent = nullptr);

    testgrid::Params params() const;
    OperationProcess cellProcess() const;
    OperationMode cellMode() const;
    // Every field in the "base" section, whichever of the four are visible
    // right now -- the other two are on an axis and get overwritten per cell
    // by testgrid::applyAxisValue() regardless of what is stored here.
    OperationParams baseParams() const;
    OperationMode labelMode() const;
    OperationParams labelParams() const;

    // The host computes the plan (only the controller knows the sheet) and
    // hands back what it says, so the readout states the test the user is
    // about to get rather than the one typed.
    void setPlan(const testgrid::Plan& plan);

signals:
    void paramsChanged();
    // Apply was clicked; the host runs the generator and calls accept() only
    // when cells were actually created, so a blocked apply (no sheet, a plan
    // that is Empty/TooMany, a zero-speed cell) leaves the dialog open.
    void applyRequested();

protected:
    void showEvent(QShowEvent* event) override;

private:
    void rebuildCellModeOptions();
    void syncAxisConstraints();
    void refreshAxisFields(bool isX);
    void refreshBaseParamsVisibility();
    void refreshLabelFieldsVisibility();
    QString speedCeilingHint() const;
    void applyTheme();
    void onAnyChanged();
    testgrid::Axis xAxisParam() const;
    testgrid::Axis yAxisParam() const;
    void loadSettings(const OperationParams& baseSeed, const OperationParams& labelSeed,
                      std::optional<double> maxSpeedMmPerSec);
    void saveSettings() const;

    AppComboBox* m_cellProcess = nullptr;
    AppComboBox* m_cellMode = nullptr;

    AppComboBox* m_xParam = nullptr;
    ScrubbableValueInput* m_xFrom = nullptr;
    ScrubbableValueInput* m_xTo = nullptr;
    ScrubbableValueInput* m_xSteps = nullptr;
    AppComboBox* m_xScale = nullptr;

    AppComboBox* m_yParam = nullptr;
    ScrubbableValueInput* m_yFrom = nullptr;
    ScrubbableValueInput* m_yTo = nullptr;
    ScrubbableValueInput* m_ySteps = nullptr;
    AppComboBox* m_yScale = nullptr;

    QFormLayout* m_baseForm = nullptr;
    ScrubbableValueInput* m_baseSpeed = nullptr;
    ScrubbableValueInput* m_basePower = nullptr;
    ScrubbableValueInput* m_basePasses = nullptr;
    ScrubbableValueInput* m_baseInterval = nullptr;

    ScrubbableValueInput* m_cellWidth = nullptr;
    ScrubbableValueInput* m_cellHeight = nullptr;
    ScrubbableValueInput* m_gap = nullptr;
    ScrubbableValueInput* m_originX = nullptr;
    ScrubbableValueInput* m_originY = nullptr;

    AppCheckBox* m_labelsEnabled = nullptr;
    ScrubbableValueInput* m_labelHeight = nullptr;
    AppCheckBox* m_axisTitles = nullptr;
    QLineEdit* m_title = nullptr;
    QFormLayout* m_labelsForm = nullptr;
    AppComboBox* m_labelMode = nullptr;
    ScrubbableValueInput* m_labelSpeed = nullptr;
    ScrubbableValueInput* m_labelPower = nullptr;

    QScrollArea* m_scrollArea = nullptr;
    QLabel* m_readout = nullptr;
    QLabel* m_hint = nullptr;
    QPushButton* m_applyButton = nullptr;
    QTimer* m_coalesce = nullptr;
    testgrid::Axis m_xAxis = testgrid::Axis::Speed;
    testgrid::Axis m_yAxis = testgrid::Axis::Power;
    std::optional<double> m_maxSpeedMmPerSec;
    bool m_sized = false;
};
