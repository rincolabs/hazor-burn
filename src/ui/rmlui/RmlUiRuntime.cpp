#include "ui/rmlui/RmlUiRuntime.hpp"

#include "ui/rmlui/RmlUiElements.hpp"
#include "ui/rmlui/RmlUiTheme.hpp"

#include "RmlUi_Renderer_GL3.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/SystemInterface.h>

#include <QBuffer>
#include <QByteArray>
#include <QClipboard>
#include <QDebug>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QString>
#include <QSurfaceFormat>

#include <cstdio>
#include <cstring>

namespace {

// RmlUi needs file access for the documents, their stylesheets and the fonts,
// all of which ship as Qt resources rather than loose files, which the default
// libc-backed FileInterface cannot see.
class HazorRmlFileInterface final : public Rml::FileInterface {
public:
    Rml::FileHandle Open(const Rml::String& path) override
    {
        const QString qpath = QString::fromUtf8(path.c_str());
        auto* file = new QFile(qpath);
        if (!file->open(QIODevice::ReadOnly)) {
            delete file;
            return 0;
        }
        // Expand `${token}` theme placeholders into plain `#rrggbb` hex values
        // before RmlUi parses RCSS (RCSS does not support CSS variables).
        if (qpath.endsWith(QLatin1String(".rcss"), Qt::CaseInsensitive)) {
            const QByteArray resolved = rmlui::applyThemeTokens(file->readAll());
            delete file;
            auto* buffer = new QBuffer();
            buffer->setData(resolved);
            buffer->open(QIODevice::ReadOnly);
            return reinterpret_cast<Rml::FileHandle>(static_cast<QIODevice*>(buffer));
        }
        return reinterpret_cast<Rml::FileHandle>(static_cast<QIODevice*>(file));
    }

    void Close(Rml::FileHandle file) override { delete reinterpret_cast<QIODevice*>(file); }

    size_t Read(void* buffer, size_t size, Rml::FileHandle file) override
    {
        auto* f = reinterpret_cast<QIODevice*>(file);
        const qint64 read = f->read(static_cast<char*>(buffer), static_cast<qint64>(size));
        return read > 0 ? static_cast<size_t>(read) : 0;
    }

    bool Seek(Rml::FileHandle file, long offset, int origin) override
    {
        auto* f = reinterpret_cast<QIODevice*>(file);
        qint64 pos = 0;
        switch (origin) {
        case SEEK_SET: pos = offset; break;
        case SEEK_CUR: pos = f->pos() + offset; break;
        case SEEK_END: pos = f->size() + offset; break;
        default: return false;
        }
        return f->seek(pos);
    }

    size_t Tell(Rml::FileHandle file) override
    {
        return static_cast<size_t>(reinterpret_cast<QIODevice*>(file)->pos());
    }
};

const void* g_cursorOwner = nullptr;
RmlUiRuntime::CursorHandler g_cursorHandler;

// JoinPath resolves a stylesheet <link> relative to the document's path, and
// the base implementation mangles ":/..." resource paths; the rest routes
// RmlUi's host requests to Qt.
class HazorRmlSystemInterface final : public Rml::SystemInterface {
public:
    void JoinPath(Rml::String& translated_path, const Rml::String& document_path, const Rml::String& path) override
    {
        if (path.empty() || path[0] == '/' || path.rfind(":/", 0) == 0) {
            translated_path = path;
            return;
        }
        const size_t slash = document_path.rfind('/');
        translated_path = (slash == Rml::String::npos) ? path : document_path.substr(0, slash + 1) + path;
    }

    void SetMouseCursor(const Rml::String& cursor_name) override
    {
        if (g_cursorHandler)
            g_cursorHandler(QString::fromUtf8(cursor_name.c_str()));
    }

    // RmlUi's own diagnostics are the only thing that explains a binding that
    // did not take or a stylesheet property it does not know, and the default
    // implementation writes them where a GUI application never looks.
    bool LogMessage(Rml::Log::Type type, const Rml::String& message) override
    {
        const QString text = QStringLiteral("RmlUi: ") + QString::fromUtf8(message.c_str());
        switch (type) {
        case Rml::Log::LT_ERROR:
        case Rml::Log::LT_ASSERT:
            qCritical().noquote() << text;
            break;
        case Rml::Log::LT_WARNING:
            qWarning().noquote() << text;
            break;
        default:
            qDebug().noquote() << text;
            break;
        }
        return true;
    }

    void SetClipboardText(const Rml::String& text) override
    {
        if (QClipboard* clipboard = QGuiApplication::clipboard())
            clipboard->setText(QString::fromUtf8(text.c_str()));
    }

    void GetClipboardText(Rml::String& text) override
    {
        if (QClipboard* clipboard = QGuiApplication::clipboard())
            text = clipboard->text().toUtf8().constData();
    }
};

// The vendored renderer's own LoadTexture only decodes TGA (see its comment
// on the TGAHeader loop): every stylesheet image this app shipped before
// the Preset Manager was a baked-in RCSS asset, so nothing needed more.
// Material images are arbitrary user files (PNG/JPEG/...), loaded by
// <img src="..."> from an absolute filesystem path -- decode those with
// QImage and fall back to the base class (so TGA, and anything else RmlUi
// ever adds support for, keeps working) when QImage does not recognise it.
//
class HazorRenderInterface final : public RenderInterface_GL3 {
public:
    Rml::TextureHandle LoadTexture(Rml::Vector2i& textureDimensions, const Rml::String& source) override
    {
        QImage image(QString::fromUtf8(source.c_str()));
        if (image.isNull())
            return RenderInterface_GL3::LoadTexture(textureDimensions, source);

        // RGBA, premultiplied alpha, top-down rows -- exactly what the TGA
        // path above hand-builds (see its "swap to RGB... premultiplied
        // alpha" comment), so this and that path feed GenerateTexture() the
        // same contract.
        image = image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
        textureDimensions = Rml::Vector2i(image.width(), image.height());

        const size_t tightStride = size_t(image.width()) * 4;
        QByteArray packed;
        const Rml::byte* pixels;
        if (size_t(image.bytesPerLine()) == tightStride) {
            pixels = reinterpret_cast<const Rml::byte*>(image.constBits());
        } else {
            packed.resize(int(tightStride) * image.height());
            for (int y = 0; y < image.height(); ++y)
                memcpy(packed.data() + size_t(y) * tightStride, image.constScanLine(y), tightStride);
            pixels = reinterpret_cast<const Rml::byte*>(packed.constData());
        }
        return GenerateTexture(Rml::Span<const Rml::byte>(pixels, tightStride * size_t(image.height())),
                                textureDimensions);
    }
};

int g_refCount = 0;
bool g_initialised = false;
HazorRmlFileInterface* g_fileInterface = nullptr;
HazorRmlSystemInterface* g_systemInterface = nullptr;

QOffscreenSurface* g_surface = nullptr;
QOpenGLContext* g_glContext = nullptr;
RenderInterface_GL3* g_renderInterface = nullptr;

QSurfaceFormat rendererFormat()
{
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGL);
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setVersion(3, 3);
    format.setDepthBufferSize(0);
    format.setStencilBufferSize(0);
    format.setSamples(0);
    return format;
}

bool initialiseLibrary()
{
    g_fileInterface = new HazorRmlFileInterface();
    g_systemInterface = new HazorRmlSystemInterface();
    Rml::SetFileInterface(g_fileInterface);
    Rml::SetSystemInterface(g_systemInterface);

    // No global render interface: every context is created against the one
    // below explicitly, so nothing reaches Hazor's GPU resources through
    // RmlUi's globals.
    if (!Rml::Initialise()) {
        qWarning() << "RmlUiRuntime: Rml::Initialise() failed";
        return false;
    }

    registerRmlUiElements();

    // Regular, semibold and bold: RCSS asks for `font-weight: bold` (700) all
    // over the design system, and RmlUi picks the closest loaded weight rather
    // than synthesising one.
    Rml::LoadFontFace(":/fonts/Inter-Regular.ttf");
    Rml::LoadFontFace(":/fonts/Inter-SemiBold.ttf");
    Rml::LoadFontFace(":/fonts/Inter-Bold.ttf");
    return true;
}

bool initialiseRenderer()
{
    const QSurfaceFormat format = rendererFormat();

    g_surface = new QOffscreenSurface();
    g_surface->setFormat(format);
    g_surface->create();
    if (!g_surface->isValid()) {
        qWarning() << "RmlUiRuntime: no offscreen surface available";
        return false;
    }

    // No share context: the GL object names and driver state this renderer
    // works with belong to RmlUi alone and cannot collide with -- or be taken
    // down by -- the editor's own GL widgets.
    g_glContext = new QOpenGLContext();
    g_glContext->setFormat(format);
    if (!g_glContext->create()) {
        qWarning() << "RmlUiRuntime: could not create a private OpenGL 3.3 core context";
        return false;
    }

    RmlUiRuntime::ScopedContext current;
    if (!current) {
        qWarning() << "RmlUiRuntime: could not make the private OpenGL context current";
        return false;
    }

    // The GL3 backend's GLAD loader keeps its entry points in globals, so it is
    // loaded once; never unloaded, as that dlcloses a libGL Qt is still using.
    static bool glFunctionsLoaded = false;
    if (!glFunctionsLoaded) {
        Rml::String glMessage;
        if (!RmlGL3::Initialize(&glMessage)) {
            qWarning() << "RmlUiRuntime: failed to load OpenGL functions:" << glMessage.c_str();
            return false;
        }
        glFunctionsLoaded = true;
    }

    g_renderInterface = new HazorRenderInterface();
    if (!*g_renderInterface) {
        qWarning() << "RmlUiRuntime: RenderInterface_GL3 failed to initialise (shader compile error)";
        return false;
    }
    return true;
}

void shutdown()
{
    {
        RmlUiRuntime::ScopedContext current;
        if (current && g_renderInterface) {
            // Contexts are gone by now (every view removed its own on the way
            // out), so this releases the managers, their textures and the font
            // atlases while the context that owns them is current.
            Rml::ReleaseTextures(g_renderInterface);
            Rml::ReleaseCompiledGeometry(g_renderInterface);
            Rml::ReleaseRenderManagers();
        }

        if (g_initialised) {
            Rml::Shutdown();
            g_initialised = false;
        }

        // Destroyed after Rml::Shutdown(), which still calls back into it.
        // Without a current context its glDelete*s would be a crash rather
        // than a cleanup, so in that case it is leaked on purpose -- which
        // only ever happens if the context was already lost.
        if (current)
            delete g_renderInterface;
        g_renderInterface = nullptr;
    }

    delete g_fileInterface;
    g_fileInterface = nullptr;
    delete g_systemInterface;
    g_systemInterface = nullptr;

    delete g_glContext;
    g_glContext = nullptr;
    delete g_surface;
    g_surface = nullptr;
}

} // namespace

RmlUiRuntime::ScopedContext::ScopedContext()
    : m_previous(QOpenGLContext::currentContext())
    , m_previousSurface(m_previous ? m_previous->surface() : nullptr)
    , m_current(g_glContext && g_surface && g_glContext->makeCurrent(g_surface))
{
}

RmlUiRuntime::ScopedContext::~ScopedContext()
{
    if (!m_current)
        return;
    if (m_previous && m_previousSurface)
        m_previous->makeCurrent(m_previousSurface);
    else
        g_glContext->doneCurrent();
}

bool RmlUiRuntime::acquire()
{
    if (g_refCount++ > 0)
        return g_initialised;

    g_initialised = initialiseLibrary();
    if (g_initialised && !initialiseRenderer()) {
        // All or nothing: a library without a renderer can load a document but
        // never show it, and every caller's next step is to create a context
        // against the render interface.
        shutdown();
        g_initialised = false;
    }
    return g_initialised;
}

void RmlUiRuntime::release()
{
    if (g_refCount <= 0 || --g_refCount > 0)
        return;
    shutdown();
}

QOpenGLContext* RmlUiRuntime::glContext()
{
    return g_glContext;
}

QOffscreenSurface* RmlUiRuntime::glSurface()
{
    return g_surface;
}

RenderInterface_GL3* RmlUiRuntime::renderInterface()
{
    return g_renderInterface;
}

void RmlUiRuntime::setCursorHandler(const void* owner, CursorHandler handler)
{
    g_cursorOwner = owner;
    g_cursorHandler = std::move(handler);
}

void RmlUiRuntime::clearCursorHandler(const void* owner)
{
    // Only the current owner may clear it: a view that has already handed the
    // cursor over to the one the mouse moved into must not take it away again.
    if (g_cursorOwner != owner)
        return;
    g_cursorOwner = nullptr;
    g_cursorHandler = nullptr;
}
