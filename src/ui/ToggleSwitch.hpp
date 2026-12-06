#pragma once

#include <QAbstractButton>

// Compact binary switch used where a full checkbox would add too much visual
// weight. The dimensions match the Operation Flow reference, while all colours
// come from the active application theme.
class ToggleSwitch : public QAbstractButton {
    Q_OBJECT

public:
    explicit ToggleSwitch(QWidget* parent = nullptr);

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
};
