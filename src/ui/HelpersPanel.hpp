#pragma once

#include <QWidget>

class HelperButton;
class QGridLayout;

// The right-side dock's Helpers panel: the production shortcuts that turn a
// drawn part into a sheet ready to burn.
//
// Unlike Operation Flow, which is a per-document view bound to one Document's
// operation list, this panel is a SINGLETON. A helper button carries no
// document state — it acts on whatever is selected in the active tab at the
// moment it is pressed — so there is nothing per-document to keep, and one
// instance is what MainWindow hosts for every tab.
//
// Each helper is one button. They are gated on what they need rather than
// always clickable: Array needs something selected that occupies space,
// Offset Shapes needs at least one vector path. MainWindow pushes both in
// through setSelectionState(). A button that is lit but answers with an
// error message is a worse answer than one that is visibly not available yet.
class HelpersPanel final : public QWidget {
    Q_OBJECT

public:
    explicit HelpersPanel(QWidget* parent = nullptr);

    QSize sizeHint() const override;

    // canArray: ImageController::canArraySelection(). canOffset:
    // ImageController::canOffsetSelection(). canTestGrid: whether a document
    // is open at all -- the Test Generator creates art from nothing, so
    // unlike the other two it needs no selection to act on.
    void setSelectionState(bool canArray, bool canOffset, bool canTestGrid);

signals:
    void arrayRequested();
    void offsetShapesRequested();
    void testGridRequested();

private:
    void applyTheme();

    QGridLayout* m_grid = nullptr;
    int m_rows = 1;
    HelperButton* m_arrayButton = nullptr;
    HelperButton* m_offsetButton = nullptr;
    HelperButton* m_testGridButton = nullptr;
};
