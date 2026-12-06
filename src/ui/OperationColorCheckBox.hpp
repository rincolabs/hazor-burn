#pragma once

#include <QAbstractButton>
#include <QColor>

// Compact operation-assignment checkbox used by Quick Operations. The
// operation colour is semantic data, so it owns the border/fill while every
// neutral state (label, hover, focus and check contrast) follows the theme.
class OperationColorCheckBox final : public QAbstractButton {
public:
    explicit OperationColorCheckBox(QWidget* parent = nullptr);

    void setOperationColor(const QColor& color);
    void setOperationOutputEnabled(bool enabled);
    void setPartiallyChecked(bool partial);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QColor resolvedOperationColor() const;
    QColor checkMarkColor(const QColor& operationColor) const;
    QFont labelFont() const;
    QRect labelRect() const;

    QColor m_operationColor;
    bool m_operationOutputEnabled = true;
    bool m_partiallyChecked = false;
};
