#pragma once

#include "shape/PathOps.hpp"

#include <QDialog>

class AppCheckBox;
class AppComboBox;
class QLabel;
class QTimer;
class ScrubbableValueInput;

// Offset Shapes: the distance, direction and corner style for
// ImageController::offsetSelectedPaths.
//
// A REAL WINDOW, shown modeless with Qt::Tool by the host -- the same shape
// NewDocumentDialog uses, and for a sharper reason here. MainWindow is
// frameless with a title bar of its own, so a plain modal dialog comes up as
// an undecorated panel pinned over the canvas: it cannot be dragged aside, and
// it covers the very shape whose new outline the user is judging. Modeless
// also keeps panning and zooming available while it is open.
//
// Every control feeds `paramsChanged`, coalesced so that scrubbing the
// distance does not queue one offset computation per pixel of travel.
class OffsetShapesDialog : public QDialog {
    Q_OBJECT

public:
    explicit OffsetShapesDialog(QWidget* parent = nullptr);

    pathops::OffsetParams params() const;
    bool deleteOriginals() const;

signals:
    // The parameters changed and the preview should be recomputed.
    void paramsChanged();
    // Apply was clicked; the host runs the offset and calls accept() only when
    // geometry was actually produced so a failed inward offset leaves the
    // dialog open for adjustment.
    void applyRequested();

private:
    void onAnyChanged();
    void refreshMiterVisibility();
    void loadSettings();
    void saveSettings() const;

    ScrubbableValueInput* m_distance = nullptr;
    AppComboBox* m_side = nullptr;
    AppComboBox* m_join = nullptr;
    ScrubbableValueInput* m_miterLimit = nullptr;
    AppCheckBox* m_outlineOpen = nullptr;
    AppCheckBox* m_deleteOriginals = nullptr;
    QTimer* m_coalesce = nullptr;
};
