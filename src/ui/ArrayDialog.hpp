#pragma once

#include "transform/ObjectArray.hpp"

#include <QDialog>

class AppCheckBox;
class AppComboBox;
class QFormLayout;
class QLabel;
class QTimer;
class ScrubbableValueInput;

// Array: how many parts, and where they go — a grid across the sheet or a ring
// about a centre — for ImageController::arraySelectedObjects.
//
// A REAL WINDOW, shown modeless with Qt::Tool by the host -- the same shape
// OffsetShapesDialog uses, and for the same reason. MainWindow is frameless
// with a title bar of its own, so a plain modal dialog comes up as an
// undecorated panel pinned over the canvas: it cannot be dragged aside, and it
// covers the very sheet whose layout the user is judging. Modeless also keeps
// panning and zooming available while it is open.
//
// The quantity is shared by both types because every array is first of all a
// quantity; everything else swaps with the type selector, since a grid's "free
// material between parts" and a ring's radius and sweep have nothing to say to
// each other and showing both at once would only invite the question of which
// one is in effect.
class ArrayDialog final : public QDialog {
    Q_OBJECT

public:
    explicit ArrayDialog(QWidget* parent = nullptr);

    objarray::Params params() const;

    // The host computes the plan (only the controller knows the selection and
    // the sheet) and hands back what it says, so the readout can state the
    // array the user is about to get rather than the one they asked for.
    void setPlan(const objarray::Plan& plan);

signals:
    // The parameters changed and the plan should be recomputed.
    void paramsChanged();
    // Apply was clicked; the host runs the array and calls accept() only when
    // copies were actually created so a blocked apply (no room, count of 1,
    // cleared selection) leaves the dialog open for adjustment.
    void applyRequested();

protected:
    void showEvent(QShowEvent* event) override;

private:
    void onAnyChanged();
    void refreshKindVisibility();
    objarray::Kind kind() const;
    void loadSettings();
    void saveSettings() const;

    QFormLayout* m_form = nullptr;
    AppComboBox* m_kind = nullptr;
    ScrubbableValueInput* m_count = nullptr;
    ScrubbableValueInput* m_gap = nullptr;
    ScrubbableValueInput* m_radius = nullptr;
    ScrubbableValueInput* m_sweep = nullptr;
    AppCheckBox* m_rotateParts = nullptr;
    QLabel* m_readout = nullptr;
    QLabel* m_hint = nullptr;
    QTimer* m_coalesce = nullptr;
    bool m_sized = false;
};
