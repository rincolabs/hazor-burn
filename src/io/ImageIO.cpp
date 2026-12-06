#include "ImageIO.hpp"
#include "renderer/DocumentCompositor.hpp"
#include "renderer/RenderContext.hpp"
#include "core/Document.hpp"

QImage compositeImage(Document* doc)
{
    RenderContext ctx;
    ctx.document   = doc;
    ctx.targetType = RenderTargetType::Export;
    if (doc) ctx.outputSize = doc->size;
    return DocumentCompositor::composite(doc, ctx);
}
