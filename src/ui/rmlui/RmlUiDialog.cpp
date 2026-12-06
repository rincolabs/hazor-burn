#include "ui/rmlui/RmlUiDialog.hpp"

#include "ui/AppDialogChrome.hpp"
#include "ui/rmlui/RmlUiScreen.hpp"
#include "ui/rmlui/RmlUiView.hpp"

#include <QVBoxLayout>

RmlUiDialog::RmlUiDialog(RmlUiScreen* screen, QWidget* parent) : QDialog(parent), m_screen(screen)
{
    if (m_screen)
        m_screen->setParent(this);

    setWindowTitle(m_screen ? m_screen->windowTitle() : QString());

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    m_view = new RmlUiView(this);
    m_view->setScreen(m_screen);
    root->addWidget(m_view);

    const QSize preferred = m_screen ? m_screen->preferredSize() : QSize();
    if (preferred.isValid()) {
        const QSize bounded(qMin(preferred.width(), AppDialogChrome::kMaxModalWidth),
                            qMin(preferred.height(), AppDialogChrome::kMaxModalHeight));
        m_view->setPreferredSize(bounded);
        resize(bounded);
    }

    if (m_screen)
        connect(m_screen, &RmlUiScreen::closeRequested, this, &QDialog::reject);

    // Keys belong to the document (its text fields, its buttons), so the view
    // takes focus as the dialog opens rather than waiting for a click.
    m_view->setFocus();
}
