#include "ToneAdjustmentWidget.hpp"

#include "controller/ImageController.hpp"
#include "core/AdjustmentTypes.hpp"
#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"
#include "ui/AdjustmentPanelBar.hpp"
#include "ui/image/AdjustmentParamSpec.hpp"
#include "ui/image/ImageAdjustSlider.hpp"

#include <QLabel>
#include <QLayoutItem>
#include <QVBoxLayout>

ToneAdjustmentWidget::ToneAdjustmentWidget(QWidget* parent)
    : QWidget(parent)
{
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(8);

    m_titleLabel = new QLabel(this);
    m_titleLabel->setStyleSheet(QStringLiteral("font-weight: bold;"));
    root->addWidget(m_titleLabel);

    auto* rows = new QWidget(this);
    m_rowsLayout = new QVBoxLayout(rows);
    m_rowsLayout->setContentsMargins(0, 0, 0, 0);
    m_rowsLayout->setSpacing(2);
    root->addWidget(rows);

    root->addStretch();

    m_bar = new AdjustmentPanelBar(this);
    root->addWidget(m_bar);

    connect(m_bar, &AdjustmentPanelBar::resetClicked, this, [this](bool) { onReset(); });
    connect(m_bar, &AdjustmentPanelBar::visibilityToggled, this, [this](bool visible) {
        if (!m_loading && m_ctrl && m_flatIndex >= 0)
            m_ctrl->setNodeVisibility(m_flatIndex, visible);
    });
    connect(m_bar, &AdjustmentPanelBar::deleteClicked, this, [this]() {
        if (!m_ctrl || m_flatIndex < 0) return;
        const int index = m_flatIndex;
        m_flatIndex = -1;   // detach before the node disappears
        m_ctrl->removeNode(index);
    });
}

bool ToneAdjustmentWidget::handles(const QString& adjustmentType)
{
    return !adjustspec::params(adjustmentType).empty();
}

void ToneAdjustmentWidget::setController(ImageController* ctrl)
{
    m_ctrl = ctrl;
    m_flatIndex = -1;
}

void ToneAdjustmentWidget::showNode(int flatIndex)
{
    m_flatIndex = flatIndex;
    reloadFromNode();
}

void ToneAdjustmentWidget::rebuildRows(const QString& adjustmentType)
{
    if (m_type == adjustmentType)
        return;
    m_type = adjustmentType;
    m_rows.clear();
    // deleteLater() for the same reason the dialog's stack uses it: a row's
    // own valueChanged can reach here through reloadFromNode().
    while (QLayoutItem* item = m_rowsLayout->takeAt(0)) {
        if (QWidget* widget = item->widget()) {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    for (const adjustspec::ParamSpec& spec : adjustspec::params(adjustmentType)) {
        auto* row = new ImageAdjustSlider(spec.label, spec.min, spec.max,
                                          spec.defaultValue, spec.decimals);
        row->setToolTip(spec.toolTip);
        m_rowsLayout->addWidget(row);
        m_rows.emplace_back(spec.key, row);
        const QString key = spec.key;
        connect(row, &ImageAdjustSlider::valueChanged, this, [this, key](double value) {
            if (m_loading) return;
            // The gesture's "before" is whatever the node held when the first
            // row of this gesture moved -- the slider has no press/release of
            // its own to bracket, so the first change opens it and the commit
            // below closes it immediately. One undo step per value, which is
            // what a spin-box edit means anyway.
            m_gestureBefore = m_params;
            m_params[key] = value;
            applyLive();
            commit(tr("Adjust %1").arg(adjustments::displayName(m_type)));
        });
    }
}

void ToneAdjustmentWidget::reloadFromNode()
{
    if (!m_ctrl || m_flatIndex < 0)
        return;
    auto* doc = m_ctrl->document();
    auto* node = doc ? doc->nodeAt(m_flatIndex) : nullptr;
    if (!node || !node->isAdjustmentLayer())
        return;
    if (!handles(node->adjustment->type))
        return;

    m_loading = true;
    rebuildRows(node->adjustment->type);
    m_titleLabel->setText(node->name.isEmpty()
        ? adjustments::displayName(m_type) : node->name);

    // Absent keys read as their spec default, so an adjustment created before
    // a parameter existed still shows a sane value.
    m_params = node->adjustment->params;
    for (const adjustspec::ParamSpec& spec : adjustspec::params(m_type)) {
        const double value = m_params.value(spec.key, spec.defaultValue).toDouble();
        m_params[spec.key] = value;
        for (const auto& [key, row] : m_rows) {
            if (key == spec.key) row->setValue(value);
        }
    }
    m_bar->setPreviewChecked(true);
    m_bar->setVisibilityChecked(node->visible);
    m_bar->setClipChecked(node->parent
                          && node->parent->type == LayerTreeNode::Type::Layer);
    m_loading = false;
}

void ToneAdjustmentWidget::applyLive()
{
    if (m_ctrl && m_flatIndex >= 0)
        m_ctrl->updateAdjustmentParamsLive(m_flatIndex, m_params);
}

void ToneAdjustmentWidget::commit(const QString& label)
{
    if (m_ctrl && m_flatIndex >= 0)
        m_ctrl->commitAdjustmentParams(m_flatIndex, m_gestureBefore, m_params, label);
}

void ToneAdjustmentWidget::onReset()
{
    if (m_flatIndex < 0)
        return;
    m_gestureBefore = m_params;
    m_params = adjustspec::defaultParams(m_type);
    m_loading = true;
    for (const auto& [key, row] : m_rows)
        row->setValue(m_params.value(key).toDouble());
    m_loading = false;
    applyLive();
    commit(tr("Reset %1").arg(adjustments::displayName(m_type)));
}
