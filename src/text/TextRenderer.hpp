#pragma once

#include "TextTypes.hpp"
#include <QImage>
#include <QSize>

class TextLayoutEngine;

class TextRenderer {
public:
    void render(TextLayerData& data, QImage& outImage);

    // The layer-image size render() produces for `data`. Public because the
    // glyph vectorizer has to map its outlines into THIS pixel grid, and a
    // second derivation of the size would put the CAM geometry somewhere the
    // text is not drawn.
    static QSize imageSizeFor(const TextLayerData& data, bool editing);
    // Same answer from an already-measured content size, so a caller holding a
    // laid-out engine does not pay for a second layout.
    static QSize imageSizeForContent(const TextLayerData& data, QSizeF contentSize);

    void setEditing(bool editing) { m_editing = editing; }
    void setCursorPos(int pos) { m_cursorPos = pos; }
    void setSelection(int start, int end) { m_selStart = start; m_selEnd = end; }
    void setCaretVisible(bool visible) { m_caretVisible = visible; }

private:
    bool m_editing = false;
    int m_cursorPos = 0;
    int m_selStart = -1;
    int m_selEnd = -1;
    bool m_caretVisible = false;
};
