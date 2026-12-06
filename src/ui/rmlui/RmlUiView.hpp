#pragma once

#include <QColor>
#include <QImage>
#include <QSize>
#include <QWidget>

#include <memory>
#include <string>

#include <RmlUi/Core/DataModelHandle.h>

class QOpenGLFramebufferObject;
class QTimer;
class RmlUiScreen;

namespace Rml {
class Context;
class ElementDocument;
}

// Hosts one RmlUiScreen's document: creates the screen's data model, loads and
// shows the markup, bridges Qt's mouse/keyboard/IME events into RmlUi and
// paints the result. Every RmlUi surface in the application goes through this
// widget -- embedded views and modal dialogs (RmlUiDialog) alike --
// so the GL and input plumbing below exists exactly once.
//
// Deliberately *not* a QOpenGLWidget. Qt destroys and recreates a
// QOpenGLWidget's context whenever the widget is reparented -- which docking,
// floating and tabbing all do -- and every QOpenGLWidget in the window shares
// one context group with CanvasView, so a third-party renderer running raw GL
// there can take the editor's viewport down with it. Instead RmlUi renders on
// the private, unshared context RmlUiRuntime owns, into this widget's own FBO,
// and the result is blitted as an image: nothing it does is reachable from the
// rest of the application's rendering.
//
// Frames are drawn on demand. After each one, RmlUi is asked how long it may
// sleep (Context::GetNextUpdateDelay), which is what keeps a CSS animation or a
// blinking text caret running without a timer spinning behind an idle screen.
class RmlUiView final : public QWidget {
    Q_OBJECT

public:
    explicit RmlUiView(QWidget* parent = nullptr);
    ~RmlUiView() override;

    // Must be set before the widget is first shown; not owned.
    void setScreen(RmlUiScreen* screen);

    // Painted before the first frame is ready and behind a document whose body
    // is transparent. Defaults to the design system's panel background.
    void setBackgroundColor(const QColor& color);
    void setPreferredSize(const QSize& size);

    bool isReady() const { return m_ready; }
    Rml::Context* rmlContext() const { return m_context; }
    Rml::ElementDocument* document() const { return m_document; }

    // The border box of the element with this id, in THIS WIDGET's own
    // logical (DPR-independent) coordinates -- what a host that parks a
    // native child widget over a placeholder the document lays out (the Burn
    // workspace's live canvas, say) needs to position it. Empty before the
    // first frame has laid the document out, or if no such element exists.
    QRect elementRect(const QString& id) const;

    // Model -> view: mark what changed and ask for a frame. RmlUiScreen wraps
    // these for its subclasses.
    void dirtyVariable(const QString& name);
    void dirtyAllVariables();
    void requestRender();
    void focusElement(const QString& id);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
    bool event(QEvent* event) override;

signals:
    // No OpenGL 3.3 context, or the document failed to load: the view can only
    // show its "unavailable" message from here on.
    void unavailable();

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;

    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void inputMethodEvent(QInputMethodEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;

private:
    friend class RmlUiScreen;

    bool ensureInitialised();
    void shutdown();
    void renderFrame();
    void scheduleNextFrame();
    QSize surfacePixelSize() const;
    bool hasTextFieldFocus() const;
    QPoint toSurfacePos(const QPointF& widgetPos) const;
    void installCursorHandler();

    static int rmlModifierState(Qt::KeyboardModifiers mods);
    static int rmlMouseButton(Qt::MouseButton button);
    static int rmlKeyIdentifier(int key);

    RmlUiScreen* m_screen = nullptr;
    std::unique_ptr<QOpenGLFramebufferObject> m_fbo;
    Rml::Context* m_context = nullptr;
    Rml::ElementDocument* m_document = nullptr;
    Rml::DataModelHandle m_model;
    std::string m_contextName;
    std::string m_modelName;
    QString m_pendingFocusId;
    QImage m_frame;
    QColor m_background;
    QSize m_preferredSize;
    QTimer* m_frameTimer = nullptr;
    bool m_initialiseAttempted = false;
    bool m_ready = false;
    bool m_runtimeAcquired = false;
};
