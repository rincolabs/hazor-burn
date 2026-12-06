#include "ui/rmlui/RmlUiScreen.hpp"

#include "ui/rmlui/RmlUiView.hpp"

RmlUiScreen::RmlUiScreen(QObject* parent) : QObject(parent) {}

// A host that parents the screen and its RmlUiView as siblings (RmlUiDialog,
// BurnWorkspaceDialog) gives Qt no say in which one it destroys first --
// QObject tears down children in the order they were added, not in dependency
// order. If the view went second, its shutdown() would reach back into THIS
// object's m_document/m_view fields after they were already freed. Tearing
// the view down from here first means that reach-back always lands on an
// object that still exists, however the host happened to order construction.
RmlUiScreen::~RmlUiScreen()
{
    if (m_view)
        m_view->shutdown();
}

void RmlUiScreen::bindModel(Rml::DataModelConstructor&) {}

void RmlUiScreen::documentLoaded(Rml::ElementDocument*) {}

void RmlUiScreen::refreshModel()
{
    if (m_view)
        m_view->dirtyAllVariables();
}

void RmlUiScreen::dirtyVariable(const QString& name)
{
    if (m_view)
        m_view->dirtyVariable(name);
}

void RmlUiScreen::requestRender()
{
    if (m_view)
        m_view->requestRender();
}

void RmlUiScreen::focusElement(const QString& id)
{
    if (m_view)
        m_view->focusElement(id);
}
