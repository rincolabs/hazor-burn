#pragma once

#include <QDialog>

class RmlUiScreen;
class RmlUiView;

// A modal window whose whole content is one RmlUi document. The native frame is
// kept (the window manager's title bar, buttons and resizing all behave as
// usual) and the document draws everything inside it -- including the header
// and footer bars the design system specifies -- so no dragging, resizing or
// close-button logic has to be reimplemented in markup.
//
// Generic on purpose: every RmlUi screen that wants to be a window uses this,
// and the only thing it needs from the screen is its document, title and
// preferred size.
class RmlUiDialog : public QDialog {
    Q_OBJECT

public:
    // Takes ownership of the screen.
    explicit RmlUiDialog(RmlUiScreen* screen, QWidget* parent = nullptr);

    RmlUiView* view() const { return m_view; }
    RmlUiScreen* screen() const { return m_screen; }

private:
    RmlUiScreen* m_screen = nullptr;
    RmlUiView* m_view = nullptr;
};
