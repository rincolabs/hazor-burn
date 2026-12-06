#pragma once

#include <QWidget>
#include <array>

class QDoubleSpinBox;
class QHBoxLayout;
class QPushButton;
class ScrubbableValueInput;

enum class TransformFieldsMode {
    PropertiesPanel,
    OptionsBar
};

class TransformFieldsWidget : public QWidget {
    Q_OBJECT

public:
    enum TransformField {
        FieldWidth = 0,
        FieldHeight,
        FieldX,
        FieldY,
        FieldRotation
    };

    explicit TransformFieldsWidget(TransformFieldsMode mode, QWidget* parent = nullptr);

    bool proportionsLocked() const;
    void setTransformValues(double widthMm, double heightMm, double posX,
                            double posY, double rotationDeg);
    void setFieldsEnabled(bool enabled);
    void setRotationActions(QWidget* first, QWidget* second);

signals:
    void fieldEdited(int field, double value);

private:
    QDoubleSpinBox* makeInput(double min, double max, int decimals,
                              const QString& suffix, QWidget* parent);
    void emitCommitted(int field, QDoubleSpinBox* input);

    // Per-spinbox dirty flag (FieldWidth..FieldY): QDoubleSpinBox emits
    // editingFinished on every focus-out even when the user never changed the
    // value. Tracking actual edits via valueChanged prevents tabbing across
    // untouched fields from committing stale or rounded values.
    std::array<bool, 4> m_dirty{{false, false, false, false}};

    TransformFieldsMode m_mode;
    QPushButton* m_linkButton = nullptr;
    QDoubleSpinBox* m_wInput = nullptr;
    QDoubleSpinBox* m_hInput = nullptr;
    QDoubleSpinBox* m_xInput = nullptr;
    QDoubleSpinBox* m_yInput = nullptr;
    ScrubbableValueInput* m_rotInput = nullptr;
    QHBoxLayout* m_rotationActions = nullptr;
};
