#include "ui/rmlui/RmlUiView.hpp"

#include "ui/rmlui/RmlUiMarkup.hpp"
#include "ui/rmlui/RmlUiRuntime.hpp"
#include "ui/rmlui/RmlUiScreen.hpp"
#include "ui/rmlui/RmlUiTheme.hpp"

#include "RmlUi_Renderer_GL3.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <QDebug>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFunctions>
#include <QPainter>
#include <QTimer>
#include <QWheelEvent>

#include <cmath>

namespace {

// One frame at 60 Hz: the floor for both input coalescing (a burst of mouse
// moves is one frame) and for whatever RmlUi asks for next.
constexpr int kFrameIntervalMs = 16;

} // namespace

RmlUiView::RmlUiView(QWidget* parent)
    : QWidget(parent)
    , m_background(rmlui::theme().bgPanel)
    , m_preferredSize(280, 200)
{
    setMouseTracking(true);
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setAttribute(Qt::WA_InputMethodEnabled, true);
    setFocusPolicy(Qt::StrongFocus);

    m_frameTimer = new QTimer(this);
    m_frameTimer->setSingleShot(true);
    connect(m_frameTimer, &QTimer::timeout, this, &RmlUiView::renderFrame);
}

RmlUiView::~RmlUiView()
{
    shutdown();
}

void RmlUiView::setScreen(RmlUiScreen* screen)
{
    m_screen = screen;
    if (m_screen)
        m_screen->m_view = this;
}

void RmlUiView::setBackgroundColor(const QColor& color)
{
    m_background = color;
    update();
}

void RmlUiView::setPreferredSize(const QSize& size)
{
    m_preferredSize = size;
    updateGeometry();
}

QSize RmlUiView::sizeHint() const
{
    return m_preferredSize;
}

QSize RmlUiView::minimumSizeHint() const
{
    return QSize(160, 120);
}

void RmlUiView::dirtyVariable(const QString& name)
{
    if (m_model)
        m_model.DirtyVariable(name.toUtf8().constData());
    requestRender();
}

void RmlUiView::dirtyAllVariables()
{
    if (m_model)
        m_model.DirtyAllVariables();
    requestRender();
}

void RmlUiView::requestRender()
{
    if (!m_ready)
        return;
    // Not "start it if it is stopped": the pending frame may be one RmlUi asked
    // for half a second from now (a caret blink), and input that arrives in
    // that window must not wait for it -- that reads as the whole screen
    // lagging behind the mouse.
    if (m_frameTimer->isActive() && m_frameTimer->remainingTime() <= kFrameIntervalMs)
        return;
    m_frameTimer->start(kFrameIntervalMs);
}

void RmlUiView::focusElement(const QString& id)
{
    m_pendingFocusId = id;
    requestRender();
}

bool RmlUiView::event(QEvent* event)
{
    // Qt offers application shortcuts to the focus widget first; the editing
    // chords have to be claimed here or they never reach RmlUi's text widget.
    if (event->type() == QEvent::ShortcutOverride && hasTextFieldFocus()) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        const int key = keyEvent->key();
        if (keyEvent->modifiers().testFlag(Qt::ControlModifier)
            && (key == Qt::Key_A || key == Qt::Key_C || key == Qt::Key_X || key == Qt::Key_V)) {
            event->accept();
            return true;
        }
    }
    return QWidget::event(event);
}

bool RmlUiView::hasTextFieldFocus() const
{
    Rml::Element* focused = m_context ? m_context->GetFocusElement() : nullptr;
    if (!focused)
        return false;
    const Rml::String tag = focused->GetTagName();
    if (tag == "textarea")
        return true;
    if (tag != "input")
        return false;
    const Rml::String type = focused->GetAttribute<Rml::String>("type", "text");
    return type == "text" || type == "password";
}

bool RmlUiView::ensureInitialised()
{
    if (m_initialiseAttempted)
        return m_ready;
    m_initialiseAttempted = true;

    if (!m_screen) {
        qWarning() << "RmlUiView: shown without a screen";
        emit unavailable();
        return false;
    }

    if (!RmlUiRuntime::acquire()) {
        emit unavailable();
        return false;
    }
    m_runtimeAcquired = true;

    RmlUiRuntime::ScopedContext current;
    if (!current) {
        qWarning() << "RmlUiView: could not make RmlUi's OpenGL context current";
        emit unavailable();
        return false;
    }

    static int viewSerial = 0;
    m_contextName = "hazor-rmlui-view-" + std::to_string(++viewSerial);

    const QSize pixels = surfacePixelSize();
    m_context = Rml::CreateContext(m_contextName, Rml::Vector2i(pixels.width(), pixels.height()),
                                   RmlUiRuntime::renderInterface());
    if (!m_context) {
        qWarning() << "RmlUiView: Rml::CreateContext() failed";
        emit unavailable();
        return false;
    }

    // The data model has to exist before the markup is parsed: RmlUi resolves
    // every data-* attribute as it instances the elements, and silently drops
    // the ones whose model is not there yet.
    m_modelName = m_screen->modelName().toStdString();
    if (!m_modelName.empty()) {
        Rml::DataModelConstructor constructor = m_context->CreateDataModel(m_modelName);
        if (!constructor) {
            qWarning() << "RmlUiView: could not create the data model"
                       << QString::fromStdString(m_modelName);
            Rml::RemoveContext(m_contextName);
            m_context = nullptr;
            emit unavailable();
            return false;
        }
        m_screen->bindModel(constructor);
        m_model = constructor.GetModelHandle();
    }

    const QString path = m_screen->documentPath();
    QString markupError;
    const QString markup = rmlui::loadDocumentMarkup(path, &markupError);
    // Rml::URL::SetURL() treats the first ':' in a string as the start of a
    // "protocol://" token; Qt's ":/..." resource paths trip that check and
    // log "Malformed protocol identifier" for every document. RmlUi's own
    // StreamFile::Open() dodges this by swapping ':' for '|' before building
    // the URL (see StreamFile.cpp upstream), then back again once it has the
    // real path -- LoadDocumentFromMemory() takes the source url as-is, so
    // the same swap has to happen here.
    QString sourceUrl = path;
    sourceUrl.replace(QLatin1Char(':'), QLatin1Char('|'));
    m_document = markup.isEmpty()
        ? nullptr
        : m_context->LoadDocumentFromMemory(markup.toStdString(), sourceUrl.toStdString());
    if (!m_document) {
        qWarning() << "RmlUiView: failed to load" << path
                   << (markupError.isEmpty() ? QString() : QStringLiteral("--") + markupError);
        Rml::RemoveContext(m_contextName);
        m_context = nullptr;
        emit unavailable();
        return false;
    }

    m_screen->m_document = m_document;
    m_screen->documentLoaded(m_document);
    m_document->Show();

    m_ready = true;
    return true;
}

void RmlUiView::shutdown()
{
    {
        RmlUiRuntime::ScopedContext current;
        if (current) {
            if (m_context) {
                // Takes the document with it. The render manager and the glyph
                // atlases belong to the runtime's shared interface and outlive
                // this view, so nothing else is released here.
                Rml::RemoveContext(m_contextName);
            }
            m_fbo.reset();
        }
    }
    m_context = nullptr;
    m_document = nullptr;
    m_model = Rml::DataModelHandle();
    if (m_screen) {
        m_screen->m_document = nullptr;
        m_screen->m_view = nullptr;
        // Idempotent: RmlUiScreen's destructor calls back in here (see
        // RmlUiScreen.cpp) so the context/document are gone before the screen
        // they reach into is -- a host that parents the screen and the view as
        // siblings (RmlUiDialog, BurnWorkspaceDialog) gives Qt no guarantee
        // which one it destroys first. Dropping the pointer here means this
        // view's own destructor, running shutdown() again afterwards, finds
        // nothing left to reach into either way.
        m_screen = nullptr;
    }
    // Without a current context glDelete* would be a crash, not a cleanup:
    // leak instead, which only matters if the context was already lost.
    if (m_fbo)
        (void)m_fbo.release();

    RmlUiRuntime::clearCursorHandler(this);
    if (m_runtimeAcquired) {
        RmlUiRuntime::release();
        m_runtimeAcquired = false;
    }
    m_ready = false;
}

QRect RmlUiView::elementRect(const QString& id) const
{
    if (!m_document)
        return {};
    Rml::Element* element = m_document->GetElementById(id.toUtf8().constData());
    if (!element)
        return {};

    // GetAbsoluteOffset()/GetBox() report in the context's own "px", which is
    // the PHYSICAL pixel space SetDimensions()/SetDensityIndependentPixelRatio()
    // were given in renderFrame() -- the same space toSurfacePos() converts
    // widget-local coordinates INTO for mouse input. Dividing back by the
    // ratio here is that conversion run the other way.
    const Rml::Vector2f offset = element->GetAbsoluteOffset(Rml::BoxArea::Border);
    const Rml::Vector2f size = element->GetBox().GetSize(Rml::BoxArea::Border);
    const qreal ratio = devicePixelRatioF();
    return QRect(qRound(offset.x / ratio), qRound(offset.y / ratio),
                 qRound(size.x / ratio), qRound(size.y / ratio));
}

QSize RmlUiView::surfacePixelSize() const
{
    const qreal ratio = devicePixelRatioF();
    return QSize(qMax(1, qRound(width() * ratio)), qMax(1, qRound(height() * ratio)));
}

QPoint RmlUiView::toSurfacePos(const QPointF& widgetPos) const
{
    const qreal ratio = devicePixelRatioF();
    return QPoint(qRound(widgetPos.x() * ratio), qRound(widgetPos.y() * ratio));
}

void RmlUiView::installCursorHandler()
{
    RmlUiRuntime::setCursorHandler(this, [this](const QString& name) {
        if (name == QLatin1String("text"))
            setCursor(Qt::IBeamCursor);
        else if (name == QLatin1String("pointer") || name == QLatin1String("hand"))
            setCursor(Qt::PointingHandCursor);
        else if (name == QLatin1String("move"))
            setCursor(Qt::SizeAllCursor);
        else if (name == QLatin1String("unavailable"))
            setCursor(Qt::ForbiddenCursor);
        else if (name == QLatin1String("cross"))
            setCursor(Qt::CrossCursor);
        else
            unsetCursor();
    });
}

void RmlUiView::scheduleNextFrame()
{
    // RmlUi knows what it still has to do: 0 while an animation is playing, a
    // caret blink away for a focused text field, infinity when the screen is
    // idle and only input can change it.
    const double delay = m_context ? m_context->GetNextUpdateDelay() : 0.0;
    if (!std::isfinite(delay))
        return;
    m_frameTimer->start(qMax(kFrameIntervalMs, int(delay * 1000.0)));
}

void RmlUiView::renderFrame()
{
    if (!ensureInitialised())
        return;

    RmlUiRuntime::ScopedContext current;
    if (!current)
        return;

    const QSize pixels = surfacePixelSize();
    if (!m_fbo || m_fbo->size() != pixels)
        m_fbo = std::make_unique<QOpenGLFramebufferObject>(pixels);
    if (!m_fbo->isValid()) {
        m_fbo.reset();
        return;
    }

    m_fbo->bind();
    QOpenGLFunctions* gl = RmlUiRuntime::glContext()->functions();
    gl->glClearColor(float(m_background.redF()), float(m_background.greenF()),
                     float(m_background.blueF()), 1.0f);
    gl->glClear(GL_COLOR_BUFFER_BIT);

    const qreal ratio = devicePixelRatioF();
    RenderInterface_GL3* renderInterface = RmlUiRuntime::renderInterface();
    renderInterface->SetDefaultFramebuffer(m_fbo->handle());
    renderInterface->SetViewport(pixels.width(), pixels.height());
    m_context->SetDimensions(Rml::Vector2i(pixels.width(), pixels.height()));
    m_context->SetDensityIndependentPixelRatio(float(ratio));

    m_context->Update();
    if (!m_pendingFocusId.isEmpty() && m_document) {
        // Apply focus AFTER Update() so data-if / data-attrif-disabled have
        // already taken effect, then Update() once more so :focus and caret
        // state render in this same frame.
        if (Rml::Element* el = m_document->GetElementById(m_pendingFocusId.toUtf8().constData())) {
            el->Focus();
            m_context->Update();
        }
        m_pendingFocusId.clear();
    }
    renderInterface->BeginFrame();
    renderInterface->Clear();
    m_context->Render();
    renderInterface->EndFrame();

    m_frame = m_fbo->toImage();
    m_frame.setDevicePixelRatio(ratio);
    m_fbo->release();

    update();
    scheduleNextFrame();
}

void RmlUiView::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(this);
    // Unconditional: WA_OpaquePaintEvent, and the frame can lag a resize or
    // fall half a device pixel short of the widget after rounding.
    painter.fillRect(rect(), m_background);
    if (!m_frame.isNull()) {
        painter.drawImage(QPoint(0, 0), m_frame);
        return;
    }
    if (m_initialiseAttempted && !m_ready) {
        painter.setPen(rmlui::theme().textDim);
        painter.drawText(rect().adjusted(16, 16, -16, -16), Qt::AlignTop | Qt::TextWordWrap,
                         tr("This screen is unavailable: RmlUi could not get its own "
                            "OpenGL 3.3 context."));
    }
}

void RmlUiView::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (isVisible())
        requestRender();
}

void RmlUiView::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    renderFrame();
}

void RmlUiView::mouseMoveEvent(QMouseEvent* event)
{
    if (m_context) {
        const QPoint p = toSurfacePos(event->position());
        m_context->ProcessMouseMove(p.x(), p.y(), rmlModifierState(event->modifiers()));
        requestRender();
    }
    QWidget::mouseMoveEvent(event);
}

void RmlUiView::mousePressEvent(QMouseEvent* event)
{
    const int button = rmlMouseButton(event->button());
    if (m_context && button >= 0) {
        m_context->ProcessMouseButtonDown(button, rmlModifierState(event->modifiers()));
        requestRender();
    }
    QWidget::mousePressEvent(event);
}

void RmlUiView::mouseReleaseEvent(QMouseEvent* event)
{
    const int button = rmlMouseButton(event->button());
    if (m_context && button >= 0) {
        m_context->ProcessMouseButtonUp(button, rmlModifierState(event->modifiers()));
        requestRender();
    }
    QWidget::mouseReleaseEvent(event);
}

void RmlUiView::wheelEvent(QWheelEvent* event)
{
    if (m_context) {
        m_context->ProcessMouseWheel(-event->angleDelta().y() / 120.0f, rmlModifierState(event->modifiers()));
        requestRender();
    }
    QWidget::wheelEvent(event);
}

void RmlUiView::enterEvent(QEnterEvent* event)
{
    // RCSS cursor requests reach Qt through one process-global sink, so the
    // view the mouse is inside is the one that owns it.
    installCursorHandler();
    QWidget::enterEvent(event);
}

void RmlUiView::leaveEvent(QEvent* event)
{
    RmlUiRuntime::clearCursorHandler(this);
    if (m_context) {
        m_context->ProcessMouseLeave();
        requestRender();
    }
    QWidget::leaveEvent(event);
}

void RmlUiView::keyPressEvent(QKeyEvent* event)
{
    if (!m_context) {
        QWidget::keyPressEvent(event);
        return;
    }

    const int modifiers = rmlModifierState(event->modifiers());
    const int identifier = rmlKeyIdentifier(event->key());
    if (identifier != Rml::Input::KI_UNKNOWN)
        m_context->ProcessKeyDown(static_cast<Rml::Input::KeyIdentifier>(identifier), modifiers);

    // Control chords arrive as control characters (Ctrl+V is "\x16"), which
    // isPrint() rejects, while AltGr'd printable characters pass through.
    const QString text = event->text();
    if (!text.isEmpty() && text.at(0).isPrint())
        m_context->ProcessTextInput(Rml::String(text.toUtf8().constData()));

    requestRender();

    // Escape is the host's: a dialog closes on it, and nothing inside a
    // document has a use for it that a screen cannot express as a button.
    if (event->key() == Qt::Key_Escape) {
        QWidget::keyPressEvent(event);
        return;
    }
    event->accept();
}

void RmlUiView::keyReleaseEvent(QKeyEvent* event)
{
    const int identifier = m_context ? rmlKeyIdentifier(event->key()) : Rml::Input::KI_UNKNOWN;
    if (identifier != Rml::Input::KI_UNKNOWN) {
        m_context->ProcessKeyUp(static_cast<Rml::Input::KeyIdentifier>(identifier),
                                rmlModifierState(event->modifiers()));
        requestRender();
    }
    QWidget::keyReleaseEvent(event);
}

void RmlUiView::inputMethodEvent(QInputMethodEvent* event)
{
    // Only the committed string: dead keys and IME candidates are composed by
    // Qt, and RmlUi has no inline pre-edit display here.
    if (m_context && !event->commitString().isEmpty()) {
        m_context->ProcessTextInput(Rml::String(event->commitString().toUtf8().constData()));
        requestRender();
    }
    QWidget::inputMethodEvent(event);
}

void RmlUiView::focusOutEvent(QFocusEvent* event)
{
    if (m_context) {
        if (Rml::Element* focused = m_context->GetFocusElement())
            focused->Blur();
        requestRender();
    }
    QWidget::focusOutEvent(event);
}

int RmlUiView::rmlModifierState(Qt::KeyboardModifiers mods)
{
    int state = 0;
    if (mods & Qt::ShiftModifier) state |= Rml::Input::KM_SHIFT;
    if (mods & Qt::ControlModifier) state |= Rml::Input::KM_CTRL;
    if (mods & Qt::AltModifier) state |= Rml::Input::KM_ALT;
    return state;
}

int RmlUiView::rmlMouseButton(Qt::MouseButton button)
{
    switch (button) {
    case Qt::LeftButton: return 0;
    case Qt::RightButton: return 1;
    case Qt::MiddleButton: return 2;
    default: return -1;
    }
}

int RmlUiView::rmlKeyIdentifier(int key)
{
    if (key >= Qt::Key_A && key <= Qt::Key_Z)
        return Rml::Input::KI_A + (key - Qt::Key_A);
    if (key >= Qt::Key_0 && key <= Qt::Key_9)
        return Rml::Input::KI_0 + (key - Qt::Key_0);
    if (key >= Qt::Key_F1 && key <= Qt::Key_F12)
        return Rml::Input::KI_F1 + (key - Qt::Key_F1);

    // Printable keys beyond these reach RmlUi as text; what is mapped here is
    // what the text widgets act on as keys.
    switch (key) {
    case Qt::Key_Space: return Rml::Input::KI_SPACE;
    case Qt::Key_Backspace: return Rml::Input::KI_BACK;
    case Qt::Key_Tab: return Rml::Input::KI_TAB;
    case Qt::Key_Backtab: return Rml::Input::KI_TAB;
    case Qt::Key_Return: return Rml::Input::KI_RETURN;
    case Qt::Key_Enter: return Rml::Input::KI_NUMPADENTER;
    case Qt::Key_Escape: return Rml::Input::KI_ESCAPE;
    case Qt::Key_Delete: return Rml::Input::KI_DELETE;
    case Qt::Key_Insert: return Rml::Input::KI_INSERT;
    case Qt::Key_Home: return Rml::Input::KI_HOME;
    case Qt::Key_End: return Rml::Input::KI_END;
    case Qt::Key_PageUp: return Rml::Input::KI_PRIOR;
    case Qt::Key_PageDown: return Rml::Input::KI_NEXT;
    case Qt::Key_Left: return Rml::Input::KI_LEFT;
    case Qt::Key_Right: return Rml::Input::KI_RIGHT;
    case Qt::Key_Up: return Rml::Input::KI_UP;
    case Qt::Key_Down: return Rml::Input::KI_DOWN;
    case Qt::Key_Minus: return Rml::Input::KI_OEM_MINUS;
    case Qt::Key_Equal: return Rml::Input::KI_OEM_PLUS;
    case Qt::Key_Comma: return Rml::Input::KI_OEM_COMMA;
    case Qt::Key_Period: return Rml::Input::KI_OEM_PERIOD;
    default: return Rml::Input::KI_UNKNOWN;
    }
}
