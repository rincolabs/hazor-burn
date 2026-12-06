#pragma once

#include <QStyledItemDelegate>

#include "core/ObjectOperationIndex.hpp"

class ImageController;
class LayerTreeNode;

class LayerItemDelegate : public QStyledItemDelegate {
    Q_OBJECT

public:
    explicit LayerItemDelegate(ImageController* controller, QObject* parent = nullptr);

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;
    QSize sizeHint(const QStyleOptionViewItem& option,
                   const QModelIndex& index) const override;
    bool editorEvent(QEvent* event, QAbstractItemModel* model,
                     const QStyleOptionViewItem& option,
                     const QModelIndex& index) override;

    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem& option,
                          const QModelIndex& index) const override;
    void setEditorData(QWidget* editor, const QModelIndex& index) const override;
    void setModelData(QWidget* editor, QAbstractItemModel* model,
                      const QModelIndex& index) const override;
    void updateEditorGeometry(QWidget* editor, const QStyleOptionViewItem& option,
                              const QModelIndex& index) const override;
    QRect labelRect(const QStyleOptionViewItem& option, const QModelIndex& index) const;
    bool isContentEditHit(const QStyleOptionViewItem& option, const QModelIndex& index,
                          const QPoint& pos) const;

    // Same mechanism again, for a Smart Object's thumbnail. Emits
    // smartObjectThumbDoubleClicked, which opens the referenced document in a
    // tab through LayerPanel::smartObjectEditRequested.
    int handleSmartObjectThumbDoubleClick(const QStyleOptionViewItem& option,
                                          const QModelIndex& index,
                                          const QPoint& pos);

signals:
    void visibilityToggled(int flatIndex);
    void visibilitySoloRequested(int flatIndex);   // Alt+Click eye → solo/isolate
    void lockToggled(int flatIndex, int lockFlag);
    void maskToggled(int flatIndex, Qt::KeyboardModifiers mods);
    void layerStylesRequested(int flatIndex);
    // Double-click on a Smart Object's thumbnail → edit its contents.
    void smartObjectThumbDoubleClicked(int flatIndex);

private:
    LayerTreeNode* nodeFromIndex(const QModelIndex& index) const;
    int childIndent(const QModelIndex& index) const;
    int visibilityEyePadding() const;
    int visibilitySeparatorGap() const;
    int contentStartAfterVisibilitySeparator(const QStyleOptionViewItem& option,
                                             const QModelIndex& index) const;
    QRect eyeRect(const QStyleOptionViewItem& option, const QModelIndex& index) const;
    QRect lockRect(const QStyleOptionViewItem& option, int extraIndent = 0) const;
    QRect layerStylesRect(const QStyleOptionViewItem& option, int extraIndent = 0) const;
    QRect thumbRect(const QStyleOptionViewItem& option, const QModelIndex& index) const;
    QRect maskThumbRect(const QStyleOptionViewItem& option, const QModelIndex& index) const;
    QRect groupIconRect(const QStyleOptionViewItem& option, const QModelIndex& index) const;
    QRect expandRect(const QStyleOptionViewItem& option, const QModelIndex& index) const;
    // Width reserved before a Layer node's thumbnail for the expand/collapse
    // arrow it draws when it hosts Single-Layer-Mode adjustment children
    // (groups handle their own arrow). 0 for everything else.
    int layerExpandArrowSpace(const QModelIndex& index) const;

    // The operation chips under a row's label. Kept out of labelRect() so the
    // name's hit area and the rename editor stay exactly where they were.
    void paintOperationIndicators(QPainter* painter,
                                  const QStyleOptionViewItem& option,
                                  const QModelIndex& index) const;

    ImageController* m_controller;
    // Shared with the canvas selection frame and the CAM re-style, and keyed on
    // Document::camGeneration -- a row repaint costs a few map lookups, not a
    // walk of every operation's object list.
    mutable objops::Index m_objectOperations;
};
