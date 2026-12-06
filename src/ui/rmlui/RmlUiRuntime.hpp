#pragma once

#include <functional>

class QOffscreenSurface;
class QOpenGLContext;
class QString;
class QSurface;
class RenderInterface_GL3;

// Rml::Initialise()/Shutdown(), the file and system interfaces, the loaded
// font faces, Hazor's custom element instancers and the ONE OpenGL context
// every RmlUi view in the process renders on: all of it is global state, owned
// here exactly once, and never by a widget whose OpenGL context Qt may destroy
// and recreate.
//
// One shared context and one RenderInterface_GL3 for every view rather than
// one each, because RmlUi's teardown is process-wide: Rml::ReleaseRenderManagers()
// releases every manager no context is using any more -- and with it the font
// textures -- so a second render interface would eventually have its GPU
// objects deleted while a different view's context happened to be current.
// Sharing also means the glyph atlases and the texture cache are built once for
// the whole application instead of per panel.
//
// The context is private to RmlUi and shares nothing with Qt's own GL widgets:
// see RmlUiView for why that separation is the point.
namespace RmlUiRuntime {

// Reference-counted; returns true while the library AND its renderer are
// initialised and usable. Safe to call with any (or no) OpenGL context
// current -- whatever was current is restored before returning.
bool acquire();
void release();

// Valid only between a successful acquire() and the matching release().
QOpenGLContext* glContext();
QOffscreenSurface* glSurface();
RenderInterface_GL3* renderInterface();

// Makes the shared RmlUi context current for a scope and restores whatever was
// current before, so no other widget ever finds its own context swapped out.
class ScopedContext {
public:
    ScopedContext();
    ~ScopedContext();

    ScopedContext(const ScopedContext&) = delete;
    ScopedContext& operator=(const ScopedContext&) = delete;

    explicit operator bool() const { return m_current; }

private:
    QOpenGLContext* m_previous;
    QSurface* m_previousSurface;
    bool m_current;
};

// RCSS cursor requests arrive through the global system interface, which has no
// idea which view asked: the view the mouse is currently inside installs itself
// as the sink and takes itself back out on the way out, so the handler always
// belongs to whoever is being interacted with.
using CursorHandler = std::function<void(const QString&)>;
void setCursorHandler(const void* owner, CursorHandler handler);
void clearCursorHandler(const void* owner);

} // namespace RmlUiRuntime
