#pragma once

#include <QString>
#include <QWidget>

class AppCheckBox;
class QToolButton;

// One node of the Prepare Image dialog's right column: a collapsible section
// whose header carries the controls that act on the node itself.
//
// Extracted from Hazor Studio's inline DevelopSection, which only had the
// collapse arrow and a reset. Here a node is a stack entry, so it also needs
// enable / move / remove -- the Raster Processing node at the bottom of the
// stack is the one that has none of them (it is neither optional nor
// movable), which is what `Fixed` selects.
class ImageNodeSection final : public QWidget {
    Q_OBJECT
public:
    enum Kind { Adjustment, Fixed };

    ImageNodeSection(const QString& title, QWidget* contents, Kind kind,
                     bool initiallyOpen, QWidget* parent = nullptr);

    void setTitle(const QString& title);
    void setNodeEnabled(bool enabled);     // silent
    void setOrderAvailability(bool canMoveUp, bool canMoveDown);
    void setOpen(bool open);

signals:
    void enabledChanged(bool enabled);
    void moveUpRequested();
    void moveDownRequested();
    void removeRequested();
    void resetRequested();

private:
    QWidget* m_contents = nullptr;
    QToolButton* m_toggle = nullptr;
    AppCheckBox* m_enable = nullptr;
    QToolButton* m_up = nullptr;
    QToolButton* m_down = nullptr;
    QToolButton* m_remove = nullptr;
};
