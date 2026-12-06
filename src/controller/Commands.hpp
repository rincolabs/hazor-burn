#pragma once

#include "CommandHistory.hpp"
#include "core/Document.hpp"
#include "color/ColorProfile.hpp"
#include "core/GuideTypes.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ObjectOperationIndex.hpp"
#include "core/ShapeTypes.hpp"
#include "operations/Operation.hpp"
#include "text/TextTypes.hpp"
#include "text/TextRenderer.hpp"
#include "smartobject/SmartObjectData.hpp"
#include <QImage>
#include <QPoint>
#include <QTransform>
#include <QSize>
#include <algorithm>
#include <memory>
#include <optional>
#include <set>
#include <utility>

struct LayerMaskSnapshot {
    QImage image;
    QImage rawImage;
    QPoint origin = QPoint(0, 0);
    bool visible = true;
    float density = 1.0f;
    float feather = 0.0f;

    static LayerMaskSnapshot capture(const Layer* layer) {
        LayerMaskSnapshot snapshot;
        if (!layer)
            return snapshot;
        snapshot.image = layer->maskImage.copy();
        snapshot.rawImage = layer->maskRawImage.copy();
        snapshot.origin = layer->maskOrigin;
        snapshot.visible = layer->maskVisible;
        snapshot.density = layer->maskDensity;
        snapshot.feather = layer->maskFeather;
        return snapshot;
    }

    static void restore(Layer* layer, const LayerMaskSnapshot& snapshot) {
        if (!layer)
            return;
        layer->maskImage = snapshot.image.copy();
        layer->maskRawImage = snapshot.rawImage.copy();
        layer->maskOrigin = snapshot.origin;
        layer->maskVisible = snapshot.visible;
        layer->maskDensity = snapshot.density;
        layer->maskFeather = snapshot.feather;
        layer->maskTextureOutdated = true;
        layer->maskThumbDirty = true;
        if (layer->owner) {
            layer->owner->thumbnailDirty = true;
            layer->owner->invalidateEffects();
        }
    }

    static void clear(Layer* layer) {
        if (!layer)
            return;
        layer->maskImage = QImage();
        layer->maskRawImage = QImage();
        layer->maskOrigin = QPoint(0, 0);
        layer->maskVisible = false;
        layer->maskDensity = 1.0f;
        layer->maskFeather = 0.0f;
        layer->maskTextureOutdated = true;
        layer->maskThumbDirty = true;
        if (layer->owner) {
            layer->owner->thumbnailDirty = true;
            layer->owner->invalidateEffects();
        }
    }
};

class MaskEditCommand : public Command {
public:
    MaskEditCommand(Document* doc, int flatIndex,
                    QImage before, QImage after, QString commandName,
                    QPoint beforeOrigin = QPoint(0,0), QPoint afterOrigin = QPoint(0,0))
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_before(std::move(before))
        , m_after(std::move(after))
        , m_name(std::move(commandName))
        , m_beforeOrigin(beforeOrigin)
        , m_afterOrigin(afterOrigin)
    {}

    void execute() override { apply(m_after, m_afterOrigin); }
    void undo() override    { apply(m_before, m_beforeOrigin); }
    QString name() const override { return m_name; }

private:
    void apply(const QImage& img, const QPoint& origin) {
        auto* layer = m_doc ? m_doc->layerAtFlat(m_flatIndex) : nullptr;
        if (layer && !layer->maskImage.isNull()) {
            layer->maskImage = img;
            layer->maskOrigin = origin;
            layer->maskTextureOutdated = true;
            layer->maskThumbDirty = true;
            // Masked shapes draw from cpuImage instead of the sprite cache, so
            // undo/redo that adds/removes the mask must re-upload the texture.
            if (layer->isShapeLayer())
                layer->textureOutdated = true;
            if (layer->owner) {
                layer->owner->thumbnailDirty = true;
                layer->owner->invalidateEffects();
            }
            if (m_doc) ++m_doc->compositionGeneration;
        }
    }

    Document* m_doc;
    int m_flatIndex;
    QImage m_before;
    QImage m_after;
    QString m_name;
    QPoint m_beforeOrigin;
    QPoint m_afterOrigin;
};

class AssignProfileCommand : public Command {
public:
    AssignProfileCommand(Document* doc, ColorProfile afterProfile)
        : m_doc(doc)
        , m_beforeProfile(doc ? doc->colorProfile() : ColorProfile::invalid())
        , m_beforeSource(doc ? doc->profileSource() : ColorProfileSource::Missing)
        , m_afterProfile(std::move(afterProfile))
        , m_afterSource(m_afterProfile.isValid()
              ? ColorProfileSource::AssignedByUser
              : ColorProfileSource::Missing)
    {
        m_afterProfile.setSource(m_afterSource);
    }

    void execute() override { apply(m_afterProfile, m_afterSource); }
    void undo() override { apply(m_beforeProfile, m_beforeSource); }
    QString name() const override { return QStringLiteral("Assign Profile"); }

private:
    void apply(ColorProfile profile, ColorProfileSource source)
    {
        if (!m_doc)
            return;
        profile.setSource(source);
        m_doc->setColorProfile(profile);
        m_doc->setProfileSource(source);
        m_doc->markColorStateDirty();
    }

    Document* m_doc = nullptr;
    ColorProfile m_beforeProfile;
    ColorProfileSource m_beforeSource = ColorProfileSource::Missing;
    ColorProfile m_afterProfile;
    ColorProfileSource m_afterSource = ColorProfileSource::Missing;
};

class ConvertDocumentProfileCommand : public Command {
public:
    ConvertDocumentProfileCommand(Document* doc,
                                  std::vector<std::unique_ptr<LayerTreeNode>> beforeRoots,
                                  int beforeActiveFlatIndex,
                                  std::set<int> beforeSelectedFlatIndices,
                                  ColorProfile beforeProfile,
                                  ColorProfileSource beforeSource,
                                  std::vector<std::unique_ptr<LayerTreeNode>> afterRoots,
                                  int afterActiveFlatIndex,
                                  std::set<int> afterSelectedFlatIndices,
                                  ColorProfile afterProfile,
                                  ColorProfileSource afterSource)
        : m_doc(doc)
        , m_beforeRoots(std::move(beforeRoots))
        , m_beforeActiveFlatIndex(beforeActiveFlatIndex)
        , m_beforeSelectedFlatIndices(std::move(beforeSelectedFlatIndices))
        , m_beforeProfile(std::move(beforeProfile))
        , m_beforeSource(beforeSource)
        , m_afterRoots(std::move(afterRoots))
        , m_afterActiveFlatIndex(afterActiveFlatIndex)
        , m_afterSelectedFlatIndices(std::move(afterSelectedFlatIndices))
        , m_afterProfile(std::move(afterProfile))
        , m_afterSource(afterSource)
    {}

    void execute() override {
        apply(m_afterRoots, m_afterActiveFlatIndex, m_afterSelectedFlatIndices,
              m_afterProfile, m_afterSource);
    }

    void undo() override {
        apply(m_beforeRoots, m_beforeActiveFlatIndex, m_beforeSelectedFlatIndices,
              m_beforeProfile, m_beforeSource);
    }

    QString name() const override { return QStringLiteral("Convert to Profile"); }

private:
    static std::vector<std::unique_ptr<LayerTreeNode>> cloneRoots(
        const std::vector<std::unique_ptr<LayerTreeNode>>& roots)
    {
        std::vector<std::unique_ptr<LayerTreeNode>> clones;
        clones.reserve(roots.size());
        for (const auto& root : roots) {
            if (root)
                clones.push_back(root->clone());
        }
        return clones;
    }

    static void markRootsTextureOutdated(std::vector<std::unique_ptr<LayerTreeNode>>& roots)
    {
        std::vector<LayerTreeNode*> flat;
        LayerTreeNode::flatten(roots, flat);
        for (auto* node : flat) {
            if (!node)
                continue;
            node->thumbnailDirty = true;
            node->sourceDirty = true;
            node->invalidateEffects();
            if (node->layer) {
                node->layer->textureOutdated = true;
                node->layer->pendingGpuUpload = true;
                node->layer->shapeCache.dirty = true;
                if (node->layer->rasterStorage.isEnabled())
                    node->layer->rasterStorage.markAllGpuDirty();
            }
        }
    }

    static std::set<int> clampSelected(const std::set<int>& selected, int flatCount)
    {
        std::set<int> out;
        for (int idx : selected) {
            if (idx >= 0 && idx < flatCount)
                out.insert(idx);
        }
        return out;
    }

    void apply(const std::vector<std::unique_ptr<LayerTreeNode>>& roots,
               int activeFlatIndex,
               const std::set<int>& selectedFlatIndices,
               ColorProfile profile,
               ColorProfileSource source)
    {
        if (!m_doc)
            return;

        profile.setSource(source);
        m_doc->roots = cloneRoots(roots);
        markRootsTextureOutdated(m_doc->roots);
        m_doc->setColorProfile(profile);
        m_doc->setProfileSource(source);
        m_doc->markColorStateDirty();

        const int count = m_doc->flatCount();
        if (count <= 0) {
            m_doc->activeFlatIndex = -1;
            m_doc->selectedFlatIndices.clear();
        } else {
            m_doc->activeFlatIndex = std::clamp(activeFlatIndex, 0, count - 1);
            m_doc->selectedFlatIndices = clampSelected(selectedFlatIndices, count);
            if (m_doc->selectedFlatIndices.empty())
                m_doc->selectedFlatIndices.insert(m_doc->activeFlatIndex);
            else if (m_doc->selectedFlatIndices.count(m_doc->activeFlatIndex) == 0)
                m_doc->activeFlatIndex = *m_doc->selectedFlatIndices.rbegin();
        }
        ++m_doc->compositionGeneration;
    }

    Document* m_doc = nullptr;
    std::vector<std::unique_ptr<LayerTreeNode>> m_beforeRoots;
    int m_beforeActiveFlatIndex = -1;
    std::set<int> m_beforeSelectedFlatIndices;
    ColorProfile m_beforeProfile;
    ColorProfileSource m_beforeSource = ColorProfileSource::Missing;
    std::vector<std::unique_ptr<LayerTreeNode>> m_afterRoots;
    int m_afterActiveFlatIndex = -1;
    std::set<int> m_afterSelectedFlatIndices;
    ColorProfile m_afterProfile;
    ColorProfileSource m_afterSource = ColorProfileSource::Missing;
};

class FilterCommand : public Command {
public:
    FilterCommand(Document* doc, int flatIndex,
                  QImage before, QTransform beforeTransform,
                  QImage after, QTransform afterTransform,
                  QString commandName)
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_before(std::move(before))
        , m_beforeTransform(beforeTransform)
        , m_after(std::move(after))
        , m_afterTransform(afterTransform)
        , m_name(std::move(commandName))
    {}

    void execute() override {
        apply(m_after, m_afterTransform, /*undoing=*/false);
    }

    void undo() override {
        apply(m_before, m_beforeTransform, /*undoing=*/true);
    }

    QString name() const override { return m_name; }

    // Set when the filter grew the layer buffer to make room for an effect that
    // reaches past the layer bounds (ImageController::growLayerForFilter): the
    // mask moved with the pixels, and restoring the image and transform alone
    // would leave it offset by the growth. Masks are only touched when this is
    // called — every other filter leaves them alone.
    void setMaskSnapshots(QImage before, QPoint beforeOrigin,
                          QImage after, QPoint afterOrigin) {
        m_beforeMask = std::move(before);
        m_beforeMaskOrigin = beforeOrigin;
        m_afterMask = std::move(after);
        m_afterMaskOrigin = afterOrigin;
        m_hasMaskSnapshots = true;
    }

private:
    void apply(const QImage& img, const QTransform& t, bool undoing) {
        auto* node = m_doc ? m_doc->nodeAt(m_flatIndex) : nullptr;
        if (node && node->type == LayerTreeNode::Type::Layer && node->layer) {
            auto* l = node->layer.get();
            node->layer->cpuImage = img;
            node->transform = t;
            if (m_hasMaskSnapshots && !l->maskImage.isNull()) {
                l->maskImage = undoing ? m_beforeMask : m_afterMask;
                l->maskOrigin = undoing ? m_beforeMaskOrigin : m_afterMaskOrigin;
                l->maskTextureOutdated = true;
                l->maskThumbDirty = true;
            }
            // The before/after snapshots are full flat images (every creator
            // flushes tiles into cpuImage first), so the pixel state is fully
            // defined by `img` in both representations. If the layer currently
            // uses rasterStorage (dab layer), rebuild the tiles from the applied
            // image instead of flattening: keeping the representation preserves
            // the content-bounds transform outline across undo/redo.
            if (l->rasterStorage.isEnabled()) {
                l->rasterStorage.replaceWithImage(
                    img, QPoint(0, 0),
                    l->rasterStorage.tileSize() > 0 ? l->rasterStorage.tileSize()
                                                    : 256);
            } else {
                l->rasterStorage.clear();
            }
            if (l->tiledSystem) {
                l->enableTiling(l->tileManager.tileSize());
                l->tileManager.markAllDirty();
                l->pendingGpuUpload = true;
            }
            l->textureOutdated = true;
            node->invalidateEffects();
            if (m_doc) ++m_doc->compositionGeneration;
        }
    }

    Document* m_doc;
    int m_flatIndex;
    QImage m_before;
    QTransform m_beforeTransform;
    QImage m_after;
    QTransform m_afterTransform;
    QString m_name;
    QImage m_beforeMask;
    QPoint m_beforeMaskOrigin;
    QImage m_afterMask;
    QPoint m_afterMaskOrigin;
    bool m_hasMaskSnapshots = false;
};

class RasterTileCommand : public Command {
public:
    RasterTileCommand(Document* doc, int flatIndex,
                      std::vector<core::RasterTileChange> changes,
                      QString commandName)
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_changes(std::move(changes))
        , m_name(std::move(commandName))
    {}

    void execute() override { apply(true); }
    void undo() override { apply(false); }
    QString name() const override { return m_name; }

private:
    void apply(bool useAfter) {
        auto* node = m_doc ? m_doc->nodeAt(m_flatIndex) : nullptr;
        if (!node || node->type != LayerTreeNode::Type::Layer || !node->layer)
            return;

        auto* layer = node->layer.get();
        // The change list is a delta against the storage state at stroke time.
        // A later command may have flattened the layer (flush tiles → cpuImage,
        // rasterStorage.clear()) — e.g. a filter; its undo restores the flat
        // representation. Applying the delta to that now-empty storage would
        // re-enable tile rendering with ONLY the stroke's tiles, wiping the rest
        // of the layer. Re-seed the storage from the current (flushed) cpuImage
        // first so the delta lands on the full content again.
        if (!layer->rasterStorage.isEnabled() || !layer->rasterStorage.hasTiles()) {
            if (!layer->cpuImage.isNull()) {
                const int tileSize = layer->rasterStorage.tileSize() > 0
                    ? layer->rasterStorage.tileSize() : 256;
                layer->rasterStorage.replaceWithImage(layer->cpuImage,
                                                      QPoint(0, 0), tileSize);
            }
        }
        layer->rasterStorage.applyChanges(m_changes, useAfter);
        layer->pendingGpuUpload = true;
        layer->textureOutdated = true;
        layer->dirtyRegion.clear();
        if (layer->owner) {
            layer->owner->invalidateEffects();
            layer->owner->thumbnailDirty = true;
        }
        if (m_doc)
            ++m_doc->compositionGeneration;
    }

    Document* m_doc;
    int m_flatIndex;
    std::vector<core::RasterTileChange> m_changes;
    QString m_name;
};

class SelectionCommand : public Command {
public:
    SelectionCommand(Document* doc,
                     QImage beforeMask, QImage afterMask,
                     bool beforeActive, bool afterActive,
                     QString commandName)
        : m_doc(doc)
        , m_before(std::move(beforeMask))
        , m_after(std::move(afterMask))
        , m_beforeActive(beforeActive)
        , m_afterActive(afterActive)
        , m_name(std::move(commandName))
    {}

    void execute() override {
        m_doc->selection.setImage(m_after);
        m_doc->selection.setActive(m_afterActive);
    }

    void undo() override {
        m_doc->selection.setImage(m_before);
        m_doc->selection.setActive(m_beforeActive);
    }

    QString name() const override { return m_name; }

private:
    Document* m_doc;
    QImage m_before;
    QImage m_after;
    bool m_beforeActive = false;
    bool m_afterActive = false;
    QString m_name;
};

class DocumentSizeCommand : public Command {
public:
    DocumentSizeCommand(Document* doc, QSize before, QSize after, QString name)
        : m_doc(doc), m_before(before), m_after(after), m_name(std::move(name))
    {}

    void execute() override { m_doc->size = m_after; }
    void undo()        override { m_doc->size = m_before; }
    QString name() const override { return m_name; }

private:
    Document* m_doc;
    QSize m_before;
    QSize m_after;
    QString m_name;
};

class DocumentBackgroundColorCommand : public Command {
public:
    DocumentBackgroundColorCommand(Document* doc, QColor before, QColor after,
                                   QString name)
        : m_doc(doc)
        , m_before(std::move(before))
        , m_after(std::move(after))
        , m_name(std::move(name))
    {}

    void execute() override { apply(m_after); }
    void undo() override { apply(m_before); }
    QString name() const override { return m_name; }

private:
    void apply(const QColor& color) {
        if (!m_doc)
            return;
        m_doc->backgroundColor = color;
        ++m_doc->compositionGeneration;
    }

    Document* m_doc;
    QColor m_before;
    QColor m_after;
    QString m_name;
};

class NodeTransformCommand : public Command {
public:
    NodeTransformCommand(Document* doc,
                         std::vector<int> flatIndices,
                         std::vector<QTransform> beforeTransforms,
                         std::vector<QTransform> afterTransforms,
                         QString name)
        : m_doc(doc)
        , m_flatIndices(std::move(flatIndices))
        , m_beforeTransforms(std::move(beforeTransforms))
        , m_afterTransforms(std::move(afterTransforms))
        , m_name(std::move(name))
    {}

    void execute() override { apply(m_afterTransforms); }
    void undo() override { apply(m_beforeTransforms); }
    QString name() const override { return m_name; }

private:
    void apply(const std::vector<QTransform>& transforms) {
        if (!m_doc) return;
        const size_t count = std::min(m_flatIndices.size(), transforms.size());
        for (size_t i = 0; i < count; ++i) {
            auto* node = m_doc->nodeAt(m_flatIndices[i]);
            if (node)
                node->transform = transforms[i];
        }
        ++m_doc->compositionGeneration;
    }

    Document* m_doc;
    std::vector<int> m_flatIndices;
    std::vector<QTransform> m_beforeTransforms;
    std::vector<QTransform> m_afterTransforms;
    QString m_name;
};

class CompositeCommand : public Command {
public:
    explicit CompositeCommand(QString name) : m_name(std::move(name)) {}

    void add(std::unique_ptr<Command> cmd) {
        m_commands.push_back(std::move(cmd));
    }

    void execute() override {
        for (auto& c : m_commands) c->execute();
    }

    void undo() override {
        for (auto it = m_commands.rbegin(); it != m_commands.rend(); ++it)
            (*it)->undo();
    }

    QString name() const override { return m_name; }

private:
    std::vector<std::unique_ptr<Command>> m_commands;
    QString m_name;
};

class AddGuideCommand : public Command {
public:
    AddGuideCommand(Document* doc, int index, Guide guide, QString name)
        : m_doc(doc), m_index(index), m_guide(guide), m_name(std::move(name))
    {}

    void execute() override {
        if (!m_doc) return;
        m_doc->guideManager.insertGuide(m_index, m_guide);
    }

    void undo() override {
        if (!m_doc) return;
        m_doc->guideManager.removeGuide(m_index);
    }

    QString name() const override { return m_name; }

private:
    Document* m_doc;
    int m_index = 0;
    Guide m_guide;
    QString m_name;
};

class MoveGuideCommand : public Command {
public:
    MoveGuideCommand(Document* doc, int index, qreal before, qreal after, QString name)
        : m_doc(doc), m_index(index), m_before(before), m_after(after), m_name(std::move(name))
    {}

    void execute() override { apply(m_after); }
    void undo() override { apply(m_before); }
    QString name() const override { return m_name; }

private:
    void apply(qreal position) {
        if (!m_doc) return;
        m_doc->guideManager.moveGuide(m_index, position);
    }

    Document* m_doc;
    int m_index = -1;
    qreal m_before = 0.0;
    qreal m_after = 0.0;
    QString m_name;
};

class RemoveGuideCommand : public Command {
public:
    RemoveGuideCommand(Document* doc, int index, Guide guide, QString name)
        : m_doc(doc), m_index(index), m_guide(guide), m_name(std::move(name))
    {}

    void execute() override {
        if (!m_doc) return;
        m_doc->guideManager.removeGuide(m_index);
    }

    void undo() override {
        if (!m_doc) return;
        m_doc->guideManager.insertGuide(m_index, m_guide);
    }

    QString name() const override { return m_name; }

private:
    Document* m_doc;
    int m_index = -1;
    Guide m_guide;
    QString m_name;
};

class ClearGuidesCommand : public Command {
public:
    ClearGuidesCommand(Document* doc, std::vector<Guide> before, QString name)
        : m_doc(doc), m_before(std::move(before)), m_name(std::move(name))
    {}

    void execute() override {
        if (!m_doc) return;
        m_doc->guideManager.clear();
    }

    void undo() override {
        if (!m_doc) return;
        m_doc->guideManager.setGuides(m_before);
    }

    QString name() const override { return m_name; }

private:
    Document* m_doc;
    std::vector<Guide> m_before;
    QString m_name;
};

// ── Structural Commands ─────────────────────────────────────

class AddLayerCommand : public Command {
public:
    AddLayerCommand(Document* doc, int flatIndex,
                    std::unique_ptr<LayerTreeNode> node, QString name)
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_node(std::move(node))
        , m_name(std::move(name))
    {}

    void execute() override {
        if (!m_node) return;
        m_flatIndex = m_doc->insertNodeAt(m_flatIndex, std::move(m_node));
        m_doc->activeFlatIndex = m_flatIndex;
        m_doc->selectedFlatIndices = {m_flatIndex};
        auto* n = m_doc ? m_doc->nodeAt(m_flatIndex) : nullptr;
        if (n && n->layer) { n->layer->textureOutdated = true; n->invalidateEffects(); }
        if (m_doc) ++m_doc->compositionGeneration;
    }

    void undo() override {
        auto removed = m_doc->takeNodeAt(m_flatIndex);
        if (removed) m_node = std::move(removed);
        if (m_doc->flatCount() == 0) {
            m_doc->activeFlatIndex = -1;
            m_doc->selectedFlatIndices.clear();
        } else {
            if (m_doc->activeFlatIndex >= m_doc->flatCount())
                m_doc->activeFlatIndex = m_doc->flatCount() - 1;
            m_doc->selectedFlatIndices = {m_doc->activeFlatIndex};
        }
        if (m_doc) ++m_doc->compositionGeneration;
    }

    QString name() const override { return m_name; }

private:
    Document* m_doc;
    int m_flatIndex = 0;
    std::unique_ptr<LayerTreeNode> m_node;
    QString m_name;
};

class RemoveLayerCommand : public Command {
public:
    RemoveLayerCommand(Document* doc, int flatIndex,
                       std::unique_ptr<LayerTreeNode> node, QString name)
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_node(std::move(node))
        , m_name(std::move(name))
    {}

    void execute() override {
        auto removed = m_doc->takeNodeAt(m_flatIndex);
        if (removed) m_node = std::move(removed);
        if (m_doc->flatCount() == 0)
            m_doc->activeFlatIndex = -1;
        else if (m_doc->activeFlatIndex >= m_doc->flatCount())
            m_doc->activeFlatIndex = m_doc->flatCount() - 1;
    }

    void undo() override {
        if (!m_node) return;
        m_flatIndex = m_doc->insertNodeAt(m_flatIndex, std::move(m_node));
        m_doc->activeFlatIndex = m_flatIndex;
    }

    QString name() const override { return m_name; }

private:
    Document* m_doc;
    int m_flatIndex = 0;
    std::unique_ptr<LayerTreeNode> m_node;
    QString m_name;
};

class DuplicateLayerCommand : public Command {
public:
    DuplicateLayerCommand(Document* doc, int flatIndex,
                          std::unique_ptr<LayerTreeNode> node, QString name)
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_node(std::move(node))
        , m_name(std::move(name))
    {}

    void execute() override {
        if (!m_node) return;
        m_flatIndex = m_doc->insertNodeAt(m_flatIndex, std::move(m_node));
        m_doc->activeFlatIndex = m_flatIndex;
        m_doc->selectedFlatIndices = {m_flatIndex};
        auto* n = m_doc ? m_doc->nodeAt(m_flatIndex) : nullptr;
        if (n && n->layer) { n->layer->textureOutdated = true; n->invalidateEffects(); }
    }

    void undo() override {
        auto removed = m_doc->takeNodeAt(m_flatIndex);
        if (removed) m_node = std::move(removed);
        if (m_doc->flatCount() == 0) {
            m_doc->activeFlatIndex = -1;
            m_doc->selectedFlatIndices.clear();
        } else {
            if (m_doc->activeFlatIndex >= m_doc->flatCount())
                m_doc->activeFlatIndex = m_doc->flatCount() - 1;
            m_doc->selectedFlatIndices = {m_doc->activeFlatIndex};
        }
    }

    QString name() const override { return m_name; }

private:
    Document* m_doc;
    int m_flatIndex = 0;
    std::unique_ptr<LayerTreeNode> m_node;
    QString m_name;
};

// ── Text Commands ────────────────────────────────────────────

class RenameNodeCommand : public Command {
public:
    RenameNodeCommand(Document* doc, int flatIndex,
                      QString beforeName, QString afterName,
                      bool beforeNameIsAuto, bool afterNameIsAuto,
                      QString commandName)
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_beforeName(std::move(beforeName))
        , m_afterName(std::move(afterName))
        , m_beforeNameIsAuto(beforeNameIsAuto)
        , m_afterNameIsAuto(afterNameIsAuto)
        , m_name(std::move(commandName))
    {}

    void execute() override { apply(m_afterName, m_afterNameIsAuto); }
    void undo() override { apply(m_beforeName, m_beforeNameIsAuto); }
    QString name() const override { return m_name; }

private:
    void apply(const QString& name, bool nameIsAuto) {
        auto* node = m_doc ? m_doc->nodeAt(m_flatIndex) : nullptr;
        if (!node)
            return;
        node->name = name;
        node->nameIsAuto = nameIsAuto;
        if (node->layer)
            node->layer->name = name;
    }

    Document* m_doc;
    int m_flatIndex;
    QString m_beforeName;
    QString m_afterName;
    bool m_beforeNameIsAuto;
    bool m_afterNameIsAuto;
    QString m_name;
};

class TextEditCommand : public Command {
public:
    TextEditCommand(Document* doc, int flatIndex,
                    TextLayerData before, TextLayerData after,
                    QTransform beforeTransform, QTransform afterTransform,
                    QString commandName)
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_before(std::move(before))
        , m_after(std::move(after))
        , m_beforeTransform(beforeTransform)
        , m_afterTransform(afterTransform)
        , m_name(std::move(commandName))
    {}

    void execute() override {
        apply(m_after, m_afterTransform);
    }

    void undo() override {
        apply(m_before, m_beforeTransform);
    }

    QString name() const override { return m_name; }

private:
    void apply(const TextLayerData& data, const QTransform& t) {
        auto* node = m_doc ? m_doc->nodeAt(m_flatIndex) : nullptr;
        if (!node || node->type != LayerTreeNode::Type::Layer || !node->layer)
            return;

        auto textData = std::make_shared<TextLayerData>(data);
        node->layer->textData = textData;
        node->transform = t;

        TextRenderer renderer;
        renderer.render(*textData, node->layer->cpuImage);
        node->layer->textureOutdated = true;
        node->invalidateEffects();
        node->thumbnailDirty = true;
        if (m_doc)
            ++m_doc->compositionGeneration;
    }

    Document* m_doc;
    int m_flatIndex;
    TextLayerData m_before;
    TextLayerData m_after;
    QTransform m_beforeTransform;
    QTransform m_afterTransform;
    QString m_name;
};

class RasterizeCommand : public Command {
public:
    RasterizeCommand(Document* doc, int flatIndex,
                     QImage beforeImage, QTransform beforeTransform,
                     std::shared_ptr<TextLayerData> beforeTextData,
                     std::shared_ptr<ShapeData> beforeShapeData,
                     std::shared_ptr<const SmartObjectData> beforeSmartObjectData,
                     QImage afterImage, QTransform afterTransform,
                     QString commandName)
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_beforeImage(std::move(beforeImage))
        , m_beforeTransform(beforeTransform)
        , m_beforeTextData(std::move(beforeTextData))
        , m_beforeShapeData(std::move(beforeShapeData))
        , m_beforeSmartObjectData(std::move(beforeSmartObjectData))
        , m_afterImage(std::move(afterImage))
        , m_afterTransform(afterTransform)
        , m_name(std::move(commandName))
    {}

    void execute() override {
        apply(m_afterImage, m_afterTransform, nullptr, nullptr, nullptr);
    }
    void undo() override {
        apply(m_beforeImage, m_beforeTransform, m_beforeTextData, m_beforeShapeData,
              m_beforeSmartObjectData);
    }
    QString name() const override { return m_name; }

private:
    void apply(const QImage& img, const QTransform& t,
               std::shared_ptr<TextLayerData> textData,
               std::shared_ptr<ShapeData> shapeData,
               std::shared_ptr<const SmartObjectData> smartObjectData) {
        auto* node = m_doc ? m_doc->nodeAt(m_flatIndex) : nullptr;
        if (!node || node->type != LayerTreeNode::Type::Layer || !node->layer)
            return;
        node->layer->cpuImage = img;
        node->transform = t;
        node->layer->textData = textData;
        node->layer->shapeData = shapeData;
        // Re-attaching the payload is all an undo needs: the referenced
        // document was never touched by the rasterize (it still lives in the
        // container), and the pixels restored above are the render it had.
        // Going stale against a document edited in the meantime is handled by
        // the ordinary obsolescence check, not here.
        node->layer->smartObjectData = std::move(smartObjectData);
        node->layer->textureOutdated = true;
        node->invalidateEffects();
    }

    Document* m_doc;
    int m_flatIndex;
    QImage m_beforeImage;
    QTransform m_beforeTransform;
    std::shared_ptr<TextLayerData> m_beforeTextData;
    std::shared_ptr<ShapeData> m_beforeShapeData;
    std::shared_ptr<const SmartObjectData> m_beforeSmartObjectData;
    QImage m_afterImage;
    QTransform m_afterTransform;
    QString m_name;
};

// Non-destructive Distort/Perspective edit: captures the layer's rendered
// pixels, transform, and DistortData before/after an editing session. The
// layer remains a re-editable distort layer (DistortData preserved).
class DistortCommand : public Command {
public:
    DistortCommand(Document* doc, int flatIndex,
                   QImage beforeImage, QTransform beforeTransform,
                   std::shared_ptr<DistortData> beforeData,
                   QImage afterImage, QTransform afterTransform,
                   std::shared_ptr<DistortData> afterData,
                   QString commandName)
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_beforeImage(std::move(beforeImage))
        , m_beforeTransform(beforeTransform)
        , m_beforeData(std::move(beforeData))
        , m_afterImage(std::move(afterImage))
        , m_afterTransform(afterTransform)
        , m_afterData(std::move(afterData))
        , m_name(std::move(commandName))
    {}

    void execute() override { apply(m_afterImage, m_afterTransform, m_afterData); }
    void undo() override { apply(m_beforeImage, m_beforeTransform, m_beforeData); }
    QString name() const override { return m_name; }

private:
    void apply(const QImage& img, const QTransform& t,
               const std::shared_ptr<DistortData>& data) {
        auto* node = m_doc ? m_doc->nodeAt(m_flatIndex) : nullptr;
        if (!node || node->type != LayerTreeNode::Type::Layer || !node->layer)
            return;
        Layer* layer = node->layer.get();
        if (layer->rasterStorage.isEnabled())
            layer->rasterStorage.clear();
        layer->cpuImage = img;
        layer->tiledSystem = false;
        layer->tileManager.clear();
        layer->dirtyRegion.clear();
        layer->textureOutdated = true;
        layer->pendingGpuUpload = true;
        node->transform = t;
        // Deep-copy so later edits don't mutate the stored undo state.
        layer->distortData = data
            ? std::make_shared<DistortData>(*data) : nullptr;
        node->invalidateEffects();
        ++m_doc->compositionGeneration;
    }

    Document* m_doc;
    int m_flatIndex;
    QImage m_beforeImage;
    QTransform m_beforeTransform;
    std::shared_ptr<DistortData> m_beforeData;
    QImage m_afterImage;
    QTransform m_afterTransform;
    std::shared_ptr<DistortData> m_afterData;
    QString m_name;
};

// ── Structural Commands ───────────────────────────────────────

class MergeLayersCommand : public Command {
public:
    MergeLayersCommand(Document* doc, int srcFlat, int dstFlat, int postMergeDstFlat,
                       QImage srcBefore, QTransform srcBeforeXf,
                       QImage dstBefore, QTransform dstBeforeXf,
                       LayerMaskSnapshot dstMaskBefore,
                       std::shared_ptr<ShapeData> dstShapeData,
                       std::shared_ptr<TextLayerData> dstTextData,
                       QImage mergedImage,
                       std::unique_ptr<LayerTreeNode> srcNode,
                       QString commandName)
        : m_doc(doc)
        , m_srcFlat(srcFlat)
        , m_dstFlat(dstFlat)
        , m_postMergeDstFlat(postMergeDstFlat)
        , m_srcBefore(std::move(srcBefore))
        , m_srcBeforeXf(srcBeforeXf)
        , m_dstBefore(std::move(dstBefore))
        , m_dstBeforeXf(dstBeforeXf)
        , m_dstMaskBefore(std::move(dstMaskBefore))
        , m_dstShapeData(std::move(dstShapeData))
        , m_dstTextData(std::move(dstTextData))
        , m_mergedImage(std::move(mergedImage))
        , m_srcNode(std::move(srcNode))
        , m_name(std::move(commandName))
    {}

    void execute() override {
        // Redo: src is back in tree (after undo re-inserted it), dst is at original m_dstFlat.
        auto* dstNode = m_doc ? m_doc->nodeAt(m_dstFlat) : nullptr;
        if (!dstNode || !dstNode->layer) {
            return;
        }
        auto removed = m_doc->takeNodeAt(m_srcFlat);
        if (removed && !m_srcNode) m_srcNode = std::move(removed);
        dstNode->layer->rasterStorage.clear();
        dstNode->layer->cpuImage = m_mergedImage;
        dstNode->layer->shapeData.reset();
        dstNode->layer->textData.reset();
        dstNode->layer->shapeCache = Layer::ShapeRenderCache{};
        LayerMaskSnapshot::clear(dstNode->layer.get());
        dstNode->layer->textureOutdated = true;
        dstNode->thumbnailDirty = true;
        dstNode->sourceDirty    = true;
        dstNode->invalidateEffects();
        if (m_doc) m_doc->activeFlatIndex = m_postMergeDstFlat;
    }

    void undo() override {
        // Undo: src is NOT in tree, dst is at m_postMergeDstFlat.
        auto* dstNode = m_doc ? m_doc->nodeAt(m_postMergeDstFlat) : nullptr;
        if (!dstNode || !dstNode->layer) {
            return;
        }
        dstNode->layer->rasterStorage.clear();
        dstNode->layer->cpuImage = m_dstBefore;
        dstNode->layer->shapeData = m_dstShapeData;
        dstNode->layer->textData  = m_dstTextData;
        dstNode->layer->shapeCache = Layer::ShapeRenderCache{};
        LayerMaskSnapshot::restore(dstNode->layer.get(), m_dstMaskBefore);
        dstNode->transform = m_dstBeforeXf;
        dstNode->layer->textureOutdated = true;
        dstNode->thumbnailDirty = true;
        dstNode->sourceDirty    = true;
        dstNode->invalidateEffects();
        if (m_srcNode) {
            auto srcCopy = m_srcNode->clone();
            srcCopy->thumbnailDirty = true;
            srcCopy->sourceDirty    = true;
            m_doc->insertNodeAt(m_srcFlat, std::move(srcCopy));
        }
        if (m_doc) m_doc->activeFlatIndex = m_srcFlat;
    }

    QString name() const override { return m_name; }

private:
    Document* m_doc;
    int m_srcFlat;
    int m_dstFlat;
    int m_postMergeDstFlat;
    QImage m_srcBefore;
    QTransform m_srcBeforeXf;
    QImage m_dstBefore;
    QTransform m_dstBeforeXf;
    LayerMaskSnapshot m_dstMaskBefore;
    std::shared_ptr<ShapeData> m_dstShapeData;
    std::shared_ptr<TextLayerData> m_dstTextData;
    QImage m_mergedImage;
    std::unique_ptr<LayerTreeNode> m_srcNode;
    QString m_name;
};

class ReorderCommand : public Command {
public:
    ReorderCommand(Document* doc, int fromFlat, int toFlat, QString commandName)
        : m_doc(doc)
        , m_fromFlat(fromFlat)
        , m_toFlat(toFlat)
        , m_name(std::move(commandName))
    {}

    void execute() override {
        std::swap(m_fromFlat, m_toFlat);
        doReorder();
        m_doc->activeFlatIndex = m_toFlat;
    }

    void undo() override {
        std::swap(m_fromFlat, m_toFlat);
        doReorder();
        m_doc->activeFlatIndex = m_toFlat;
    }

    QString name() const override { return m_name; }

private:
    void doReorder() {
        if (!m_doc) return;
        auto owned = m_doc->takeNodeAt(m_fromFlat);
        if (!owned) return;
        m_doc->insertNodeAt(m_toFlat, std::move(owned));
    }

    Document* m_doc;
    int m_fromFlat;
    int m_toFlat;
    QString m_name;
};

// ── Merge / Flatten Commands ──────────────────────────────────

class MergeVisibleCommand : public Command {
public:
    struct LayerSnap {
        int flatIndex;
        QImage beforeImg;
        QTransform beforeXf;
        std::unique_ptr<LayerTreeNode> node;
    };

    MergeVisibleCommand(Document* doc, int resultFlatIndex, int originalActiveFlatIndex,
                        QImage activeBefore, QTransform activeBeforeXf,
                        LayerMaskSnapshot activeMaskBefore,
                        QImage mergedImage,
                        std::vector<LayerSnap> removed,
                        QString commandName)
        : m_doc(doc)
        , m_resultFlatIndex(resultFlatIndex)
        , m_originalActiveFlatIndex(originalActiveFlatIndex)
        , m_activeBefore(std::move(activeBefore))
        , m_activeBeforeXf(activeBeforeXf)
        , m_activeMaskBefore(std::move(activeMaskBefore))
        , m_mergedImage(std::move(mergedImage))
        , m_removed(std::move(removed))
        , m_name(std::move(commandName))
    {}

    void execute() override {
        // Redo: remove non-active visible layers (highest fi first, same order as initial merge).
        for (int i = 0; i < static_cast<int>(m_removed.size()); ++i) {
            auto& r = m_removed[i];
            r.node = m_doc->takeNodeAt(r.flatIndex);
        }
        // Set active layer to composite result.
        auto* node = m_doc->nodeAt(m_resultFlatIndex);
        if (node && node->layer) {
            node->layer->rasterStorage.clear();
            node->layer->cpuImage = m_mergedImage;
            node->transform = QTransform();
            LayerMaskSnapshot::clear(node->layer.get());
            node->layer->textureOutdated = true;
            node->thumbnailDirty = true;
            node->sourceDirty    = true;
            node->invalidateEffects();
        }
        if (m_doc) m_doc->activeFlatIndex = m_resultFlatIndex;
    }

    void undo() override {
        // Restore active layer's before state.
        auto* node = m_doc->nodeAt(m_resultFlatIndex);
        if (node && node->layer) {
            node->layer->rasterStorage.clear();
            node->layer->cpuImage = m_activeBefore;
            node->transform = m_activeBeforeXf;
            LayerMaskSnapshot::restore(node->layer.get(), m_activeMaskBefore);
            node->layer->textureOutdated = true;
            node->thumbnailDirty = true;
            node->sourceDirty    = true;
            node->invalidateEffects();
        }
        // Re-insert removed layers in REVERSE order (lowest fi first) so that
        // each insertion does not shift the subsequent insertion positions.
        for (int i = static_cast<int>(m_removed.size()) - 1; i >= 0; --i) {
            auto& r = m_removed[i];
            if (r.node) {
                auto copy = r.node->clone();
                if (copy) {
                    copy->thumbnailDirty = true;
                    copy->sourceDirty    = true;
                }
                m_doc->insertNodeAt(r.flatIndex, std::move(copy));
            }
        }
        if (m_doc) m_doc->activeFlatIndex = m_originalActiveFlatIndex;
    }

    QString name() const override { return m_name; }

private:
    Document* m_doc;
    int m_resultFlatIndex;
    int m_originalActiveFlatIndex;
    QImage m_activeBefore;
    QTransform m_activeBeforeXf;
    LayerMaskSnapshot m_activeMaskBefore;
    QImage m_mergedImage;
    std::vector<LayerSnap> m_removed;
    QString m_name;
};

class FlattenImageCommand : public Command {
public:
    FlattenImageCommand(Document* doc,
                        std::vector<std::unique_ptr<LayerTreeNode>> beforeRoots,
                        int beforeActiveFlatIndex,
                        std::vector<std::unique_ptr<LayerTreeNode>> afterRoots,
                        int afterActiveFlatIndex,
                        QString commandName)
        : m_doc(doc)
        , m_beforeRoots(std::move(beforeRoots))
        , m_beforeActiveFlatIndex(beforeActiveFlatIndex)
        , m_afterRoots(std::move(afterRoots))
        , m_afterActiveFlatIndex(afterActiveFlatIndex)
        , m_name(std::move(commandName))
    {}

    void execute() override {
        apply(m_afterRoots, m_afterActiveFlatIndex);
    }
    void undo() override {
        apply(m_beforeRoots, m_beforeActiveFlatIndex);
    }
    QString name() const override { return m_name; }

private:
    static std::vector<std::unique_ptr<LayerTreeNode>> cloneRoots(
        const std::vector<std::unique_ptr<LayerTreeNode>>& roots)
    {
        std::vector<std::unique_ptr<LayerTreeNode>> clones;
        clones.reserve(roots.size());
        for (const auto& root : roots) {
            if (root)
                clones.push_back(root->clone());
        }
        return clones;
    }

    static void markRootsTextureOutdated(
        std::vector<std::unique_ptr<LayerTreeNode>>& roots)
    {
        std::vector<LayerTreeNode*> flat;
        LayerTreeNode::flatten(roots, flat);
        for (auto* node : flat) {
            if (node && node->layer) {
                node->layer->textureOutdated = true;
                node->invalidateEffects();
            }
        }
    }

    void apply(const std::vector<std::unique_ptr<LayerTreeNode>>& snapshotRoots,
               int activeFlatIndex)
    {
        if (!m_doc) return;
        m_doc->roots = cloneRoots(snapshotRoots);
        markRootsTextureOutdated(m_doc->roots);
        const int count = m_doc->flatCount();
        if (count <= 0) {
            m_doc->activeFlatIndex = -1;
        } else {
            m_doc->activeFlatIndex = std::clamp(activeFlatIndex, 0, count - 1);
        }
        ++m_doc->compositionGeneration;
    }

    Document* m_doc = nullptr;
    std::vector<std::unique_ptr<LayerTreeNode>> m_beforeRoots;
    int m_beforeActiveFlatIndex = -1;
    std::vector<std::unique_ptr<LayerTreeNode>> m_afterRoots;
    int m_afterActiveFlatIndex = -1;
    QString m_name;
};

// Undo/redo record for PURELY STRUCTURAL tree edits (reorder, group/ungroup,
// move-to-group, clip/unclip adjustment). These change the arrangement of nodes,
// never a pixel layer's pixels, so both the captured snapshots and the apply()
// installs use shallowClone() — a copy-on-write clone that shares pixel buffers
// (no memcpy) and only detaches if something later writes them. This is what
// keeps a reorder on a huge/merged document from freezing the UI.
class LayerTreeStateCommand : public Command {
public:
    LayerTreeStateCommand(Document* doc,
                          std::vector<std::unique_ptr<LayerTreeNode>> beforeRoots,
                          int beforeActiveFlatIndex,
                          std::set<int> beforeSelectedFlatIndices,
                          std::vector<std::unique_ptr<LayerTreeNode>> afterRoots,
                          int afterActiveFlatIndex,
                          std::set<int> afterSelectedFlatIndices,
                          QString commandName)
        : m_doc(doc)
        , m_beforeRoots(std::move(beforeRoots))
        , m_beforeActiveFlatIndex(beforeActiveFlatIndex)
        , m_beforeSelectedFlatIndices(std::move(beforeSelectedFlatIndices))
        , m_afterRoots(std::move(afterRoots))
        , m_afterActiveFlatIndex(afterActiveFlatIndex)
        , m_afterSelectedFlatIndices(std::move(afterSelectedFlatIndices))
        , m_name(std::move(commandName))
    {}

    void execute() override {
        apply(m_afterRoots, m_afterActiveFlatIndex, m_afterSelectedFlatIndices);
    }

    void undo() override {
        apply(m_beforeRoots, m_beforeActiveFlatIndex, m_beforeSelectedFlatIndices);
    }

    QString name() const override { return m_name; }

private:
    static std::vector<std::unique_ptr<LayerTreeNode>> cloneRoots(
        const std::vector<std::unique_ptr<LayerTreeNode>>& roots)
    {
        // COW clone — structural edits never touch pixels, so sharing the buffers
        // (and letting any later write detach them) is both cheap and correct.
        std::vector<std::unique_ptr<LayerTreeNode>> clones;
        clones.reserve(roots.size());
        for (const auto& root : roots) {
            if (root)
                clones.push_back(root->shallowClone());
        }
        return clones;
    }

    static void markRootsTextureOutdated(
        std::vector<std::unique_ptr<LayerTreeNode>>& roots)
    {
        std::vector<LayerTreeNode*> flat;
        LayerTreeNode::flatten(roots, flat);
        for (auto* node : flat) {
            if (node && node->layer) {
                node->layer->textureOutdated = true;
                node->invalidateEffects();
            }
        }
    }

    static std::set<int> clampSelected(const std::set<int>& selected, int flatCount)
    {
        std::set<int> out;
        for (int idx : selected) {
            if (idx >= 0 && idx < flatCount)
                out.insert(idx);
        }
        return out;
    }

    void apply(const std::vector<std::unique_ptr<LayerTreeNode>>& roots,
               int activeFlatIndex,
               const std::set<int>& selectedFlatIndices)
    {
        if (!m_doc) return;
        m_doc->roots = cloneRoots(roots);
        markRootsTextureOutdated(m_doc->roots);

        const int count = m_doc->flatCount();
        if (count <= 0) {
            m_doc->activeFlatIndex = -1;
            m_doc->selectedFlatIndices.clear();
        } else {
            m_doc->activeFlatIndex = std::clamp(activeFlatIndex, 0, count - 1);
            m_doc->selectedFlatIndices = clampSelected(selectedFlatIndices, count);
            if (m_doc->selectedFlatIndices.empty())
                m_doc->selectedFlatIndices.insert(m_doc->activeFlatIndex);
            else if (m_doc->selectedFlatIndices.count(m_doc->activeFlatIndex) == 0)
                m_doc->activeFlatIndex = *m_doc->selectedFlatIndices.rbegin();
        }
        ++m_doc->compositionGeneration;
    }

    Document* m_doc = nullptr;
    std::vector<std::unique_ptr<LayerTreeNode>> m_beforeRoots;
    int m_beforeActiveFlatIndex = -1;
    std::set<int> m_beforeSelectedFlatIndices;
    std::vector<std::unique_ptr<LayerTreeNode>> m_afterRoots;
    int m_afterActiveFlatIndex = -1;
    std::set<int> m_afterSelectedFlatIndices;
    QString m_name;
};

class MoveToGroupCommand : public Command {
public:
    MoveToGroupCommand(Document* doc, int nodeFlatIndex, int groupFlatIndex,
                       QString commandName)
        : m_doc(doc)
        , m_nodeFlat(nodeFlatIndex)
        , m_groupFlat(groupFlatIndex)
        , m_name(std::move(commandName))
    {}

    void execute() override {
        std::swap(m_nodeFlat, m_groupFlat);
        doMove();
    }

    void undo() override {
        std::swap(m_nodeFlat, m_groupFlat);
        doMove();
    }

    QString name() const override { return m_name; }

private:
    void doMove() {
        if (!m_doc) return;
        auto node = m_doc->takeNodeAt(m_nodeFlat);
        if (!node) return;
        auto* groupNode = m_doc->nodeAt(m_groupFlat);
        if (!groupNode || groupNode->type != LayerTreeNode::Type::Group) {
            m_doc->insertNodeAt(m_nodeFlat, std::move(node));
            return;
        }
        node->parent = groupNode;
        groupNode->children.push_back(std::move(node));
    }

    Document* m_doc;
    int m_nodeFlat;
    int m_groupFlat;
    QString m_name;
};

class NodePropertyCommand : public Command {
public:
    // beforeGroupBlend/afterGroupBlend are the Group compositing model
    // (Isolated vs Pass Through). They are optional because the combo that
    // sets a group's Pass Through is the *same* control as the blend mode (see
    // LayerTreeNode::GroupBlendMode), so those two properties change together
    // and in one history step — while every other user of this command
    // (opacity, visibility) must leave the model alone rather than reset it.
    NodePropertyCommand(Document* doc, int flatIndex,
                        float beforeOp, float afterOp,
                        bool beforeVis, bool afterVis,
                        BlendMode beforeBlend, BlendMode afterBlend,
                        QString commandName,
                        std::optional<LayerTreeNode::GroupBlendMode> beforeGroupBlend
                            = std::nullopt,
                        std::optional<LayerTreeNode::GroupBlendMode> afterGroupBlend
                            = std::nullopt)
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_beforeOp(beforeOp)
        , m_afterOp(afterOp)
        , m_beforeVis(beforeVis)
        , m_afterVis(afterVis)
        , m_beforeBlend(beforeBlend)
        , m_afterBlend(afterBlend)
        , m_beforeGroupBlend(beforeGroupBlend)
        , m_afterGroupBlend(afterGroupBlend)
        , m_name(std::move(commandName))
    {}

    void execute() override {
        apply(m_afterOp, m_afterVis, m_afterBlend, m_afterGroupBlend);
    }

    void undo() override {
        apply(m_beforeOp, m_beforeVis, m_beforeBlend, m_beforeGroupBlend);
    }

    QString name() const override { return m_name; }

private:
    void apply(float op, bool vis, BlendMode bm,
               std::optional<LayerTreeNode::GroupBlendMode> gbm) {
        auto* node = m_doc ? m_doc->nodeAt(m_flatIndex) : nullptr;
        if (node) {
            node->opacity = op;
            node->visible = vis;
            node->blendMode = bm;
            if (gbm)
                node->groupBlendMode = *gbm;
            // A nested adjustment (Single Layer Mode) bakes opacity/visibility
            // into its parent layer's effected image — invalidate on undo/redo.
            if (node->type == LayerTreeNode::Type::Adjustment)
                node->invalidateEffects();
            if (m_doc) ++m_doc->compositionGeneration;
        }
    }

    Document* m_doc;
    int m_flatIndex;
    float m_beforeOp;
    float m_afterOp;
    bool m_beforeVis;
    bool m_afterVis;
    BlendMode m_beforeBlend;
    BlendMode m_afterBlend;
    std::optional<LayerTreeNode::GroupBlendMode> m_beforeGroupBlend;
    std::optional<LayerTreeNode::GroupBlendMode> m_afterGroupBlend;
    QString m_name;
};

// Undoable change of a node's Fill Opacity (docs/RENDER-PIPELINE.md §4.7).
//
// Its own command rather than a tenth field on NodePropertyCommand: Fill is
// never set in the same gesture as opacity/visibility/blend, and it is the one
// composite property whose change can also invalidate the layer's styled-base
// bake — which this has to redo on undo/redo exactly as the live edit did.
class NodeFillOpacityCommand : public Command {
public:
    NodeFillOpacityCommand(Document* doc, int flatIndex,
                           float before, float after, QString commandName)
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_before(before)
        , m_after(after)
        , m_name(std::move(commandName))
    {}

    void execute() override { apply(m_after); }
    void undo() override { apply(m_before); }

    QString name() const override { return m_name; }

private:
    void apply(float fill) {
        auto* node = m_doc ? m_doc->nodeAt(m_flatIndex) : nullptr;
        if (!node) return;
        node->fillOpacity = fill;
        // Same rule as ImageController::applyNodeFill, which this has to redo
        // exactly: a layer style puts Fill inside the styled base
        // (LayerTreeNode::bakeFillOpacity), and an adjustment's Fill is spent
        // in its parent layer's clipped-adjustment bake when it is nested —
        // both are caches an undo has to invalidate, not just a stored value.
        if (node->fillLivesInStyleBake()
            || node->type == LayerTreeNode::Type::Adjustment)
            node->invalidateEffects();
        ++m_doc->compositionGeneration;
    }

    Document* m_doc;
    int m_flatIndex;
    float m_before;
    float m_after;
    QString m_name;
};

// Undoable change of an adjustment node's payload (type + params). Used by the
// Curves editor: every committed gesture — point add/move/remove, Input/Output
// edit, preset change, channel reset, etc. — stores the before/after
// AdjustmentData so it is one precise history step. The live edit applies the
// "after" state first; this command only records it for undo/redo.
class AdjustmentParamsCommand : public Command {
public:
    AdjustmentParamsCommand(Document* doc, int flatIndex,
                            AdjustmentData before, AdjustmentData after,
                            QString commandName)
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_before(std::move(before))
        , m_after(std::move(after))
        , m_name(std::move(commandName))
    {}

    void execute() override { apply(m_after); }
    void undo() override { apply(m_before); }
    QString name() const override { return m_name; }

private:
    void apply(const AdjustmentData& d) {
        auto* node = m_doc ? m_doc->nodeAt(m_flatIndex) : nullptr;
        if (node && node->adjustment) {
            *node->adjustment = d;
            // A nested adjustment (Single Layer Mode) is baked into its parent
            // layer's effected image — invalidate so undo/redo re-renders it.
            if (node->type == LayerTreeNode::Type::Adjustment)
                node->invalidateEffects();
            if (m_doc) ++m_doc->compositionGeneration;
        }
    }

    Document* m_doc;
    int m_flatIndex;
    AdjustmentData m_before;
    AdjustmentData m_after;
    QString m_name;
};

// Undoable change of editing locks across one or more layers. Stores the exact
// before/after lockFlags per node so a single toggle (possibly over a
// multi-selection) is one history step that restores prior state precisely.
// Undoable change of an image object's Raster Processing (D1): the mode, the
// algorithm and its parameters, plus the D4 pre-filters.
//
// Bumps camGeneration ONLY (invariant 4). The conversion from pixels to burn
// intensities is not part of the canvas composition -- nothing on screen
// changes when the dither kernel does -- while the adjustment layers, which
// DO change it, bump compositionGeneration through their own commands.
//
// Addressed by ObjectId rather than flat index: this is reached from a dialog
// that stays open across edits, and a flat index stops pointing at the same
// object the moment the layer panel reorders (invariant 11).
class SetRasterProcessCommand : public Command {
public:
    SetRasterProcessCommand(Document* doc, ObjectId objectId,
                            std::optional<RasterProcessData> before,
                            std::optional<RasterProcessData> after,
                            QString commandName)
        : m_doc(doc)
        , m_objectId(objectId)
        , m_before(std::move(before))
        , m_after(std::move(after))
        , m_name(std::move(commandName))
    {}

    void execute() override { apply(m_after); }
    void undo() override { apply(m_before); }
    QString name() const override { return m_name; }

private:
    void apply(const std::optional<RasterProcessData>& data) {
        auto* node = m_doc ? m_doc->nodeById(m_objectId) : nullptr;
        if (!node) return;
        if (data)
            node->rasterProcess = std::make_shared<RasterProcessData>(*data);
        else
            node->rasterProcess.reset();
        ++m_doc->camGeneration;
    }

    Document* m_doc;
    ObjectId m_objectId;
    std::optional<RasterProcessData> m_before;
    std::optional<RasterProcessData> m_after;
    QString m_name;
};

// One history step for an Apply in the Prepare Image dialog: the object's
// clipped (Single Layer Mode) adjustment stack AND its Raster Processing.
//
// Not a CompositeCommand over the existing per-field commands: the dialog
// commits a stack whose entries were added, removed and reordered in one
// gesture, and the user made ONE decision. Both generations are bumped --
// the adjustments really do change the canvas, which is what separates this
// from SetRasterProcessCommand above.
class ImagePreparationCommand : public Command {
public:
    ImagePreparationCommand(Document* doc, ObjectId objectId,
                            std::vector<std::unique_ptr<LayerTreeNode>> beforeStack,
                            std::optional<RasterProcessData> beforeRaster,
                            std::vector<std::unique_ptr<LayerTreeNode>> afterStack,
                            std::optional<RasterProcessData> afterRaster,
                            QString commandName)
        : m_doc(doc)
        , m_objectId(objectId)
        , m_beforeStack(std::move(beforeStack))
        , m_beforeRaster(std::move(beforeRaster))
        , m_afterStack(std::move(afterStack))
        , m_afterRaster(std::move(afterRaster))
        , m_name(std::move(commandName))
    {}

    void execute() override { apply(m_afterStack, m_afterRaster); }
    void undo() override { apply(m_beforeStack, m_beforeRaster); }
    QString name() const override { return m_name; }

private:
    void apply(const std::vector<std::unique_ptr<LayerTreeNode>>& stack,
               const std::optional<RasterProcessData>& raster) {
        auto* node = m_doc ? m_doc->nodeById(m_objectId) : nullptr;
        if (!node) return;

        // Only the ADJUSTMENT children are replaced; anything else nested
        // under the layer (nothing does today) is left where it is.
        auto kept = std::move(node->children);
        node->children.clear();
        for (auto& child : kept) {
            if (child && !child->isAdjustmentLayer())
                node->children.push_back(std::move(child));
        }
        for (const auto& entry : stack) {
            if (!entry) continue;
            auto copy = entry->clone(/*preserveName=*/true);
            copy->parent = node;
            if (copy->layer) copy->layer->owner = copy.get();
            node->children.push_back(std::move(copy));
        }

        if (raster)
            node->rasterProcess = std::make_shared<RasterProcessData>(*raster);
        else
            node->rasterProcess.reset();

        node->invalidateEffects();
        node->thumbnailDirty = true;
        if (node->layer) node->layer->textureOutdated = true;
        ++m_doc->compositionGeneration;
        ++m_doc->camGeneration;
    }

    Document* m_doc;
    ObjectId m_objectId;
    std::vector<std::unique_ptr<LayerTreeNode>> m_beforeStack;
    std::optional<RasterProcessData> m_beforeRaster;
    std::vector<std::unique_ptr<LayerTreeNode>> m_afterStack;
    std::optional<RasterProcessData> m_afterRaster;
    QString m_name;
};

class LockFlagsCommand : public Command {
public:
    struct Entry { int flatIndex; int before; int after; };

    LockFlagsCommand(Document* doc, std::vector<Entry> entries, QString commandName)
        : m_doc(doc), m_entries(std::move(entries)), m_name(std::move(commandName)) {}

    void execute() override { for (const auto& e : m_entries) apply(e.flatIndex, e.after); }
    void undo() override { for (const auto& e : m_entries) apply(e.flatIndex, e.before); }
    QString name() const override { return m_name; }

private:
    void apply(int flatIndex, int flags) {
        if (auto* node = m_doc ? m_doc->nodeAt(flatIndex) : nullptr)
            node->lockFlags = flags;
    }

    Document* m_doc;
    std::vector<Entry> m_entries;
    QString m_name;
};

// Clipping Mask (LayerTreeNode::clipped) across one or more nodes. Pure
// composite state — no pixel moves and no mask is created — so execute/undo is
// a flag flip plus the generation bump that makes the compositors re-read the
// base layer's alpha.
class ClippingMaskCommand : public Command {
public:
    struct Entry { int flatIndex; bool before; bool after; };

    ClippingMaskCommand(Document* doc, std::vector<Entry> entries, QString commandName)
        : m_doc(doc), m_entries(std::move(entries)), m_name(std::move(commandName)) {}

    void execute() override { for (const auto& e : m_entries) apply(e.flatIndex, e.after); }
    void undo() override { for (const auto& e : m_entries) apply(e.flatIndex, e.before); }
    QString name() const override { return m_name; }

private:
    void apply(int flatIndex, bool clipped) {
        if (auto* node = m_doc ? m_doc->nodeAt(flatIndex) : nullptr)
            node->clipped = clipped;
        if (m_doc) ++m_doc->compositionGeneration;
    }

    Document* m_doc;
    std::vector<Entry> m_entries;
    QString m_name;
};

class LayerEffectsCommand : public Command {
public:
    LayerEffectsCommand(Document* doc, int flatIndex,
                        std::vector<LayerEffect> beforeEffects,
                        std::vector<LayerEffect> afterEffects,
                        QString commandName)
        : m_doc(doc)
        , m_flatIndex(flatIndex)
        , m_beforeEffects(std::move(beforeEffects))
        , m_afterEffects(std::move(afterEffects))
        , m_name(std::move(commandName))
    {}

    void execute() override { apply(m_afterEffects); }
    void undo() override { apply(m_beforeEffects); }
    QString name() const override { return m_name; }

private:
    void apply(const std::vector<LayerEffect>& effects) {
        auto* node = m_doc ? m_doc->nodeAt(m_flatIndex) : nullptr;
        if (!node) return;
        node->effects = effects;
        node->invalidateEffects();
        if (node->layer) {
            node->layer->textureOutdated = true;
            node->thumbnailDirty = true;
        }
        if (m_doc) ++m_doc->compositionGeneration;
    }

    Document* m_doc = nullptr;
    int m_flatIndex = -1;
    std::vector<LayerEffect> m_beforeEffects;
    std::vector<LayerEffect> m_afterEffects;
    QString m_name;
};

struct ResizeDocumentState {
    QSize size;
    double resolutionDpi = 300.0;
    // Snapshotted alongside the pixel grid, not recomputed on restore: undoing
    // a resolution change has to give back the physical extent the document
    // actually had, and size/dpi×25.4 only approximates it (Document.hpp).
    QSizeF physicalSizeMm;
    QString colorMode = QStringLiteral("RGB Color");
    int bitDepth = 8;
    std::vector<std::unique_ptr<LayerTreeNode>> roots;
    int activeFlatIndex = -1;
    std::set<int> selectedFlatIndices;
    QImage selectionMask;
    bool selectionActive = false;
    std::vector<Guide> guides;
};

class ResizeDocumentCommand : public Command {
public:
    ResizeDocumentCommand(Document* doc,
                          ResizeDocumentState beforeState,
                          ResizeDocumentState afterState,
                          QString commandName)
        : m_doc(doc)
        , m_before(std::move(beforeState))
        , m_after(std::move(afterState))
        , m_name(std::move(commandName))
    {}

    void execute() override { apply(m_after); }
    void undo() override { apply(m_before); }
    QString name() const override { return m_name; }

private:
    static std::vector<std::unique_ptr<LayerTreeNode>> cloneRoots(
        const std::vector<std::unique_ptr<LayerTreeNode>>& roots)
    {
        std::vector<std::unique_ptr<LayerTreeNode>> clones;
        clones.reserve(roots.size());
        for (const auto& root : roots) {
            if (root)
                clones.push_back(root->clone());
        }
        return clones;
    }

    static void markRootsTextureOutdated(
        std::vector<std::unique_ptr<LayerTreeNode>>& roots)
    {
        std::vector<LayerTreeNode*> flat;
        LayerTreeNode::flatten(roots, flat);
        for (auto* node : flat) {
            if (!node || !node->layer)
                continue;
            node->layer->textureOutdated = true;
            node->layer->pendingGpuUpload = true;
            node->layer->shapeCache.dirty = true;
            node->invalidateEffects();
            node->thumbnailDirty = true;
        }
    }

    static std::set<int> clampSelected(const std::set<int>& selected, int flatCount)
    {
        std::set<int> out;
        for (int idx : selected) {
            if (idx >= 0 && idx < flatCount)
                out.insert(idx);
        }
        return out;
    }

    void apply(const ResizeDocumentState& state)
    {
        if (!m_doc)
            return;

        m_doc->size = state.size;
        m_doc->resolutionDpi = state.resolutionDpi;
        m_doc->physicalSizeMm = state.physicalSizeMm;
        m_doc->colorMode = state.colorMode;
        m_doc->bitDepth = state.bitDepth;
        m_doc->roots = cloneRoots(state.roots);
        markRootsTextureOutdated(m_doc->roots);

        const int count = m_doc->flatCount();
        if (count <= 0 || (state.activeFlatIndex < 0 && state.selectedFlatIndices.empty())) {
            m_doc->activeFlatIndex = -1;
            m_doc->selectedFlatIndices.clear();
        } else {
            m_doc->activeFlatIndex = std::clamp(state.activeFlatIndex, 0, count - 1);
            m_doc->selectedFlatIndices = clampSelected(state.selectedFlatIndices, count);
            if (m_doc->selectedFlatIndices.empty())
                m_doc->selectedFlatIndices.insert(m_doc->activeFlatIndex);
            else if (m_doc->selectedFlatIndices.count(m_doc->activeFlatIndex) == 0)
                m_doc->activeFlatIndex = *m_doc->selectedFlatIndices.rbegin();
        }

        m_doc->selection.resize(state.size.width(), state.size.height());
        m_doc->selection.setImage(state.selectionMask.copy());
        m_doc->selection.setActive(state.selectionActive);
        m_doc->guideManager.setGuides(state.guides);
        ++m_doc->compositionGeneration;
    }

    Document* m_doc = nullptr;
    ResizeDocumentState m_before;
    ResizeDocumentState m_after;
    QString m_name;
};

// ── Laser operation commands (CAM-ARCHITECTURE.md §C.5) ──────────────────
// Operation edits touch no pixel, so they go through
// Document::bumpCamViewGeneration() rather than bumping compositionGeneration
// (§A.5.1) — which adds composition ONLY while the canvas is in CAM display
// mode, where the operation state is literally what the shapes are drawn
// from. A power/speed edit (SetOperationParamsCommand) is invisible in both
// modes and keeps bumping camGeneration alone. Like the layer commands above,
// the first "do" runs directly in ImageController; execute() here is only
// ever invoked by CommandHistory::redo() (see RemoveLayerCommand's comment
// for the full convention).

class CreateOperationCommand : public Command {
public:
    CreateOperationCommand(Document* doc, Operation operation, QString name)
        : m_doc(doc), m_operation(std::move(operation)), m_name(std::move(name))
    {}

    void execute() override {
        m_doc->operations.push_back(m_operation);
        m_doc->bumpCamViewGeneration();
    }

    void undo() override {
        auto& ops = m_doc->operations;
        auto it = std::find_if(ops.begin(), ops.end(),
                               [this](const Operation& o) { return o.id == m_operation.id; });
        if (it != ops.end()) {
            m_operation = *it; // keep any edits made to it before this undo
            ops.erase(it);
        }
        m_doc->bumpCamViewGeneration();
    }

    QString name() const override { return m_name; }

private:
    Document* m_doc;
    Operation m_operation;
    QString m_name;
};

class DeleteOperationCommand : public Command {
public:
    DeleteOperationCommand(Document* doc, int index, Operation operation, QString name)
        : m_doc(doc), m_index(index), m_operation(std::move(operation)), m_name(std::move(name))
    {}

    void execute() override {
        auto& ops = m_doc->operations;
        if (m_index >= 0 && m_index < static_cast<int>(ops.size()))
            ops.erase(ops.begin() + m_index);
        m_doc->bumpCamViewGeneration();
    }

    void undo() override {
        auto& ops = m_doc->operations;
        const int idx = std::clamp(m_index, 0, static_cast<int>(ops.size()));
        ops.insert(ops.begin() + idx, m_operation);
        m_doc->bumpCamViewGeneration();
    }

    QString name() const override { return m_name; }

private:
    Document* m_doc;
    int m_index = 0;
    Operation m_operation;
    QString m_name;
};

// Adds a batch of object references to one operation, skipping any already
// present. Undo removes exactly the ones THIS command added — not every id
// in the request — so a redundant assign-undo cannot evict an object that
// was already in the operation beforehand.
class AssignObjectsCommand : public Command {
public:
    AssignObjectsCommand(Document* doc, OperationId operationId,
                         std::vector<ObjectRef> objects, QString name)
        : m_doc(doc)
        , m_operationId(operationId)
        , m_requested(std::move(objects))
        , m_name(std::move(name))
    {}

    void execute() override {
        m_added.clear();
        if (Operation* op = findOperation()) {
            for (const auto& ref : m_requested) {
                const LayerTreeNode* node = m_doc->nodeById(ref.id);
                if (!node || !objops::isCompatibleWithOperation(*node, *op))
                    continue;
                const bool already = std::any_of(op->objects.begin(), op->objects.end(),
                    [&](const ObjectRef& r) { return r.id == ref.id; });
                if (!already) {
                    op->objects.push_back(ref);
                    m_added.push_back(ref);
                }
            }
            if (!m_added.empty())
                m_doc->bumpCamViewGeneration();
        }
    }

    void undo() override {
        if (Operation* op = findOperation()) {
            auto& objs = op->objects;
            for (const auto& ref : m_added) {
                objs.erase(std::remove_if(objs.begin(), objs.end(),
                    [&](const ObjectRef& r) { return r.id == ref.id; }), objs.end());
            }
            if (!m_added.empty())
                m_doc->bumpCamViewGeneration();
        }
    }

    QString name() const override { return m_name; }

private:
    Operation* findOperation() const {
        for (auto& op : m_doc->operations)
            if (op.id == m_operationId) return &op;
        return nullptr;
    }

    Document* m_doc;
    OperationId m_operationId;
    std::vector<ObjectRef> m_requested;
    std::vector<ObjectRef> m_added;
    QString m_name;
};

// Removes only the requested object references from one operation. The saved
// positions make undo restore the operation's object order exactly; membership
// in every other operation remains untouched.
class UnassignObjectsCommand : public Command {
public:
    UnassignObjectsCommand(Document* doc, OperationId operationId,
                           std::vector<ObjectRef> objects, QString name)
        : m_doc(doc)
        , m_operationId(operationId)
        , m_requested(std::move(objects))
        , m_name(std::move(name))
    {}

    void execute() override {
        m_removed.clear();
        if (Operation* op = findOperation()) {
            for (int i = 0; i < static_cast<int>(op->objects.size()); ++i) {
                const ObjectRef& candidate = op->objects[i];
                const bool requested = std::any_of(
                    m_requested.begin(), m_requested.end(),
                    [&](const ObjectRef& ref) { return ref.id == candidate.id; });
                if (requested)
                    m_removed.push_back({candidate, i});
            }
            if (!m_removed.empty()) {
                auto& objects = op->objects;
                objects.erase(std::remove_if(objects.begin(), objects.end(),
                    [&](const ObjectRef& candidate) {
                        return std::any_of(m_requested.begin(), m_requested.end(),
                            [&](const ObjectRef& ref) { return ref.id == candidate.id; });
                    }), objects.end());
                m_doc->bumpCamViewGeneration();
            }
        }
    }

    void undo() override {
        if (m_removed.empty()) return;
        if (Operation* op = findOperation()) {
            for (const RemovedObject& removed : m_removed) {
                const int index = std::clamp(removed.index, 0,
                                             static_cast<int>(op->objects.size()));
                op->objects.insert(op->objects.begin() + index, removed.ref);
            }
            m_doc->bumpCamViewGeneration();
        }
    }

    QString name() const override { return m_name; }

private:
    struct RemovedObject {
        ObjectRef ref;
        int index;
    };

    Operation* findOperation() const {
        for (auto& op : m_doc->operations)
            if (op.id == m_operationId) return &op;
        return nullptr;
    }

    Document* m_doc;
    OperationId m_operationId;
    std::vector<ObjectRef> m_requested;
    std::vector<RemovedObject> m_removed;
    QString m_name;
};

// Moves ONE operation to the position it should occupy in the resulting
// list: `toIndex` is where the moved card lands, left to right, which is
// also what the drag-and-drop in the Operation Flow and the move
// earlier/later actions both ask for.
//
// Under erase-then-insert, moving to→from is the exact inverse of moving
// from→to, which is what makes undo exact for ANY distance. It used to
// swap the two indices and move in the swapped direction, which moves the
// OTHER card instead — indistinguishable for the one-step buttons that
// were the only caller then (swapping two neighbours reads the same from
// either side), and wrong for every longer drag.
class ReorderOperationsCommand : public Command {
public:
    ReorderOperationsCommand(Document* doc, int fromIndex, int toIndex, QString commandName)
        : m_doc(doc)
        , m_fromIndex(fromIndex)
        , m_toIndex(toIndex)
        , m_name(std::move(commandName))
    {}

    void execute() override { doMove(m_fromIndex, m_toIndex); }

    void undo() override { doMove(m_toIndex, m_fromIndex); }

    QString name() const override { return m_name; }

private:
    void doMove(int from, int to) {
        auto& ops = m_doc->operations;
        if (from < 0 || from >= static_cast<int>(ops.size())) return;
        Operation moved = std::move(ops[from]);
        ops.erase(ops.begin() + from);
        const int idx = std::clamp(to, 0, static_cast<int>(ops.size()));
        ops.insert(ops.begin() + idx, std::move(moved));
        m_doc->bumpCamViewGeneration();
    }

    Document* m_doc;
    int m_fromIndex;
    int m_toIndex;
    QString m_name;
};

class SetOperationParamsCommand : public Command {
public:
    SetOperationParamsCommand(Document* doc, OperationId operationId,
                              OperationParams before, OperationParams after, QString name)
        : m_doc(doc)
        , m_operationId(operationId)
        , m_before(std::move(before))
        , m_after(std::move(after))
        , m_name(std::move(name))
    {}

    void execute() override { apply(m_after); }
    void undo() override { apply(m_before); }

    QString name() const override { return m_name; }

private:
    void apply(const OperationParams& params) {
        for (auto& op : m_doc->operations) {
            if (op.id == m_operationId) {
                // The raster DPI is the one execution parameter the CAM VIEW
                // draws: an image object is rendered as its preparation baked
                // on THIS grid (renderer/CamRasterBake.hpp), so changing it
                // changes pixels while the mode is on — which is precisely
                // what bumpCamViewGeneration() is for. Power, speed and
                // passes are invisible in both modes and keep bumping
                // camGeneration alone, so invariant 4's reason for existing
                // (no cache invalidation on a slider drag) is untouched.
                const bool rasterGridMoved = op.params.dpi != params.dpi;
                op.params = params;
                if (rasterGridMoved)
                    m_doc->bumpCamViewGeneration();
                else
                    ++m_doc->camGeneration;
                return;
            }
        }
    }

    Document* m_doc;
    OperationId m_operationId;
    OperationParams m_before;
    OperationParams m_after;
    QString m_name;
};

// Operation::mode — the execution strategy, switched on the card's Mode
// field. Carries the identity COLOUR with it: within the Engrave family the
// colour is what tells the four modes apart (feat-operation-process-mode.md),
// so a mode change that left the old shade behind would make the strip lie
// about what each card does. Both are recorded before/after rather than
// recomputed on undo — re-picking a shade from the palette is a function of
// the whole operation list, which may have changed in between.
class SetOperationModeCommand : public Command {
public:
    SetOperationModeCommand(Document* doc, OperationId operationId,
                            OperationMode before, QColor beforeColor,
                            OperationMode after, QColor afterColor, QString name)
        : m_doc(doc)
        , m_operationId(operationId)
        , m_before(before)
        , m_beforeColor(std::move(beforeColor))
        , m_after(after)
        , m_afterColor(std::move(afterColor))
        , m_name(std::move(name))
    {}

    void execute() override { apply(m_after, m_afterColor); }
    void undo() override { apply(m_before, m_beforeColor); }

    QString name() const override { return m_name; }

private:
    void apply(OperationMode mode, const QColor& color) {
        for (auto& op : m_doc->operations) {
            if (op.id == m_operationId) {
                op.mode = mode;
                op.color = color;
                // The canvas repaints from this one: the CAM view draws an
                // object's fill from its operations' modes, so a Fill that
                // became a raster has to stop being stippled.
                m_doc->bumpCamViewGeneration();
                return;
            }
        }
    }

    Document* m_doc;
    OperationId m_operationId;
    OperationMode m_before;
    QColor m_beforeColor;
    OperationMode m_after;
    QColor m_afterColor;
    QString m_name;
};

// The "output" toggle (Operation::enabled, MeerK40t terms) — a separate
// command from SetOperationParamsCommand because it is not an
// OperationParams field, just like ReorderOperationsCommand is separate from
// AssignObjectsCommand: each Operation field that can change independently
// gets its own undo step rather than a shared "set everything" command.
class SetOperationEnabledCommand : public Command {
public:
    SetOperationEnabledCommand(Document* doc, OperationId operationId, bool enabled, QString name)
        : m_doc(doc)
        , m_operationId(operationId)
        , m_enabled(enabled)
        , m_name(std::move(name))
    {}

    void execute() override { apply(m_enabled); }
    void undo() override { apply(!m_enabled); }

    QString name() const override { return m_name; }

private:
    void apply(bool enabled) {
        for (auto& op : m_doc->operations) {
            if (op.id == m_operationId) {
                op.enabled = enabled;
                m_doc->bumpCamViewGeneration();
                return;
            }
        }
    }

    Document* m_doc;
    OperationId m_operationId;
    bool m_enabled;
    QString m_name;
};

// Whole-list snapshot of Document::operations.
//
// The finer-grained operation commands above each describe one edit (add,
// remove, reorder, reassign). This one exists for the case where the operation
// list changes as a CONSEQUENCE of a geometry edit — a boolean replaces its
// operands with one result, and every operation that was cutting an operand
// has to end up cutting the result instead. That is not one of the named edits
// and can touch any number of operations at once, so the honest record is the
// list before and the list after.
//
// Cheap to copy: an Operation is ids, an enum, a name, a colour, params and a
// vector of ObjectIds — no pixels, no geometry; the geometry half of the
// change bumps composition on its own.
class OperationsStateCommand : public Command {
public:
    OperationsStateCommand(Document* doc,
                           std::vector<Operation> before,
                           std::vector<Operation> after,
                           QString name)
        : m_doc(doc)
        , m_before(std::move(before))
        , m_after(std::move(after))
        , m_name(std::move(name))
    {}

    void execute() override {
        if (!m_doc) return;
        m_doc->operations = m_after;
        m_doc->bumpCamViewGeneration();
    }

    void undo() override {
        if (!m_doc) return;
        m_doc->operations = m_before;
        m_doc->bumpCamViewGeneration();
    }

    QString name() const override { return m_name; }

private:
    Document* m_doc;
    std::vector<Operation> m_before;
    std::vector<Operation> m_after;
    QString m_name;
};

class SetProjectMaterialCommand : public Command {
public:
    SetProjectMaterialCommand(Document* doc,
                              std::uint64_t beforeMaterialId,
                              std::vector<Operation> beforeOperations,
                              std::uint64_t afterMaterialId,
                              std::vector<Operation> afterOperations,
                              QString name)
        : m_doc(doc)
        , m_beforeMaterialId(beforeMaterialId)
        , m_beforeOperations(std::move(beforeOperations))
        , m_afterMaterialId(afterMaterialId)
        , m_afterOperations(std::move(afterOperations))
        , m_name(std::move(name))
    {}

    void execute() override {
        if (!m_doc) return;
        m_doc->materialId = m_afterMaterialId;
        m_doc->operations = m_afterOperations;
        ++m_doc->camGeneration;
    }

    void undo() override {
        if (!m_doc) return;
        m_doc->materialId = m_beforeMaterialId;
        m_doc->operations = m_beforeOperations;
        ++m_doc->camGeneration;
    }

    QString name() const override { return m_name; }

private:
    Document* m_doc;
    std::uint64_t m_beforeMaterialId;
    std::vector<Operation> m_beforeOperations;
    std::uint64_t m_afterMaterialId;
    std::vector<Operation> m_afterOperations;
    QString m_name;
};

// Used from the node-removal path (ImageController::removeNode/
// removeSelectedNodes) alongside the layer-removal command, so deleting an
// object leaves no operation holding a dangling reference AND undo restores
// the membership together with the node (§C.5). Captures each (operation,
// position-within-that-operation) pair before stripping, so undo reinserts
// at the same spot rather than just appending.
//
// Takes the WHOLE SUBTREE's ids, not just the node's own: deleting a group
// detaches its descendants with it, and an operation referencing one of those
// children would otherwise keep a reference to an object no longer in the
// tree — the .hburn saves the dead id and the job reports it in
// JobSnapshot::unresolvedObjects with nothing in the document to explain why.
// The document invariant this upholds: no Operation::objects entry may name an
// ObjectId absent from the tree.
class StripObjectFromOperationsCommand : public Command {
public:
    StripObjectFromOperationsCommand(Document* doc, std::vector<ObjectId> objectIds,
                                     QString name)
        : m_doc(doc), m_objectIds(std::move(objectIds)), m_name(std::move(name))
    {}

    void execute() override {
        m_memberships.clear();
        const std::set<ObjectId> targets(m_objectIds.begin(), m_objectIds.end());
        for (const auto& op : m_doc->operations) {
            for (int i = 0; i < static_cast<int>(op.objects.size()); ++i) {
                if (targets.count(op.objects[i].id) != 0)
                    m_memberships.push_back({op.id, i, op.objects[i].id});
            }
        }
        if (m_memberships.empty()) return;
        for (ObjectId id : targets)
            m_doc->removeObjectFromOperations(id);
    }

    void undo() override {
        if (m_memberships.empty()) return;
        for (auto& op : m_doc->operations) {
            // Memberships were captured in ascending index order within each
            // operation, and reinserting in that same order rebuilds the
            // original vector exactly — each insert lands before the entries
            // that followed it, which have yet to be put back.
            for (const auto& membership : m_memberships) {
                if (op.id != membership.operationId) continue;
                const int idx = std::clamp(membership.index, 0,
                                           static_cast<int>(op.objects.size()));
                op.objects.insert(op.objects.begin() + idx,
                                  ObjectRef{membership.objectId});
            }
        }
        m_doc->bumpCamViewGeneration();
    }

    QString name() const override { return m_name; }

private:
    struct Membership { OperationId operationId; int index; ObjectId objectId; };

    Document* m_doc;
    std::vector<ObjectId> m_objectIds;
    std::vector<Membership> m_memberships;
    QString m_name;
};
