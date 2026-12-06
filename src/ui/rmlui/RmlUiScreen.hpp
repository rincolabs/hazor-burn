#pragma once

#include <QObject>
#include <QSize>
#include <QString>

namespace Rml {
class DataModelConstructor;
class ElementDocument;
}

class RmlUiView;

// One RmlUi document plus the data model behind it, independent of how it is
// hosted: an RmlUiView creates the model, loads the document and drives the
// frames, so a screen is the single place a feature's markup path, model name
// and bindings live. The same screen class works in a modal dialog
// (RmlUiDialog) or inside a dock panel without knowing which it is in.
//
// Screens are QObjects so they can connect to the application's own signals --
// a discovery scan, a device session, a store -- and push what arrives into the
// model, which is the whole reason the view model lives in C++ rather than in
// the markup.
class RmlUiScreen : public QObject {
    Q_OBJECT

public:
    explicit RmlUiScreen(QObject* parent = nullptr);
    ~RmlUiScreen() override;

    // ":/rmlui/machine/wizard.rml"; <include src="..."/> is expanded first.
    virtual QString documentPath() const = 0;

    // For a host that has window chrome of its own to fill in: the document
    // draws its own header, but a native title bar still needs a title, and
    // the markup is laid out for a specific size.
    virtual QString windowTitle() const { return {}; }
    virtual QSize preferredSize() const { return {}; }

    // The name the document's data-model="..." attribute binds to. Empty for a
    // document that has no data model at all.
    virtual QString modelName() const { return {}; }

    // Register types, bind variables and bind event callbacks. Runs once,
    // BEFORE the document is loaded, because RmlUi resolves every data-*
    // attribute while parsing the markup: a variable bound afterwards is a
    // variable the document never sees.
    //
    // The document's data-model="..." must sit on an element INSIDE <body>,
    // never on <body> itself -- see the comment in machine/wizard.rml for what
    // breaks (quietly) otherwise.
    virtual void bindModel(Rml::DataModelConstructor& constructor);

    // The document is loaded and about to be shown.
    virtual void documentLoaded(Rml::ElementDocument* document);

signals:
    // The document asked to be dismissed through its own Cancel/Close control.
    // What that means belongs to the host: RmlUiDialog closes the dialog.
    void closeRequested();

protected:
    // Recomputes nothing by itself: marks every bound variable dirty and asks
    // for a frame. The screens mirror the design-system prototypes they are
    // ported from -- state changes, all derived values are rebuilt, the whole
    // model is re-read -- so there is no per-variable bookkeeping to get wrong,
    // and it only ever runs in response to user input or a device event.
    void refreshModel();
    void dirtyVariable(const QString& name);
    void requestRender();
    void focusElement(const QString& id);

    Rml::ElementDocument* document() const { return m_document; }

private:
    friend class RmlUiView;
    RmlUiView* m_view = nullptr;
    Rml::ElementDocument* m_document = nullptr;
};
