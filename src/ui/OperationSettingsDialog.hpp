#pragma once

#include "operations/Operation.hpp"
#include "ui/rmlui/RmlUiScreen.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Types.h>

#include <functional>

class QWidget;

namespace Rml {
class Event;
}

namespace opui {

using Rml::String;

struct OptionRow {
    String value;
    String label;
    bool selected = false;
};

struct SettingsDraft {
    String speedMmPerSec, powerPct, minPowerPct, passes;
    String powerMode; // "default" | "constant" | "dynamic"
    String kerfMm;
    String kerfDirection; // "auto" | "outward" | "inward"
    String cutDirection;  // "auto" | "cw" | "ccw"
    bool airAssist = false;
    bool perforation = false;
    String perforationCutMm, perforationSkipMm, overcutMm;
    String startPauseMs, endPauseMs;
    String intervalMm, scan, overscanMm, scanAngleDeg;
    bool crossHatch = false;
    std::function<void()> onEdited;

    String getSpeedMmPerSec() { return speedMmPerSec; }
    void setSpeedMmPerSec(const String& v) { if (v == speedMmPerSec) return; speedMmPerSec = v; if (onEdited) onEdited(); }
    String getPowerPct() { return powerPct; }
    void setPowerPct(const String& v) { if (v == powerPct) return; powerPct = v; if (onEdited) onEdited(); }
    String getMinPowerPct() { return minPowerPct; }
    void setMinPowerPct(const String& v) { if (v == minPowerPct) return; minPowerPct = v; if (onEdited) onEdited(); }
    String getPasses() { return passes; }
    void setPasses(const String& v) { if (v == passes) return; passes = v; if (onEdited) onEdited(); }
    String getKerfMm() { return kerfMm; }
    void setKerfMm(const String& v) { if (v == kerfMm) return; kerfMm = v; if (onEdited) onEdited(); }
    String getKerfDirection() { return kerfDirection; }
    void setKerfDirection(const String& v) { if (v == kerfDirection) return; kerfDirection = v; if (onEdited) onEdited(); }
    String getCutDirection() { return cutDirection; }
    void setCutDirection(const String& v) { if (v == cutDirection) return; cutDirection = v; if (onEdited) onEdited(); }
    bool getAirAssist() { return airAssist; }
    void setAirAssist(bool v) { if (v == airAssist) return; airAssist = v; if (onEdited) onEdited(); }
    bool getPerforation() { return perforation; }
    void setPerforation(bool v) { if (v == perforation) return; perforation = v; if (onEdited) onEdited(); }
    String getPerforationCutMm() { return perforationCutMm; }
    void setPerforationCutMm(const String& v) { if (v == perforationCutMm) return; perforationCutMm = v; if (onEdited) onEdited(); }
    String getPerforationSkipMm() { return perforationSkipMm; }
    void setPerforationSkipMm(const String& v) { if (v == perforationSkipMm) return; perforationSkipMm = v; if (onEdited) onEdited(); }
    String getOvercutMm() { return overcutMm; }
    void setOvercutMm(const String& v) { if (v == overcutMm) return; overcutMm = v; if (onEdited) onEdited(); }
    String getStartPauseMs() { return startPauseMs; }
    void setStartPauseMs(const String& v) { if (v == startPauseMs) return; startPauseMs = v; if (onEdited) onEdited(); }
    String getEndPauseMs() { return endPauseMs; }
    void setEndPauseMs(const String& v) { if (v == endPauseMs) return; endPauseMs = v; if (onEdited) onEdited(); }
    String getIntervalMm() { return intervalMm; }
    void setIntervalMm(const String& v) { if (v == intervalMm) return; intervalMm = v; if (onEdited) onEdited(); }
    String getScan() { return scan; }
    void setScan(const String& v) { if (v == scan) return; scan = v; if (onEdited) onEdited(); }
    String getOverscanMm() { return overscanMm; }
    void setOverscanMm(const String& v) { if (v == overscanMm) return; overscanMm = v; if (onEdited) onEdited(); }
    String getScanAngleDeg() { return scanAngleDeg; }
    void setScanAngleDeg(const String& v) { if (v == scanAngleDeg) return; scanAngleDeg = v; if (onEdited) onEdited(); }
    bool getCrossHatch() { return crossHatch; }
    void setCrossHatch(bool v) { if (v == crossHatch) return; crossHatch = v; if (onEdited) onEdited(); }
};

class OperationSettingsScreen final : public RmlUiScreen {
    Q_OBJECT

public:
    explicit OperationSettingsScreen(const Operation& operation, QObject* parent = nullptr);

    QString documentPath() const override;
    QString modelName() const override;
    QString windowTitle() const override;
    QSize preferredSize() const override;
    void bindModel(Rml::DataModelConstructor& constructor) override;
    void documentLoaded(Rml::ElementDocument* document) override;

signals:
    void applied(OperationMode mode, OperationParams params);

private:
    void rebuild();
    void refresh();
    void evPickMode(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evPickPowerMode(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evApply(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evCancel(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);

    Operation m_operation;
    OperationMode m_mode = OperationMode::Line;
    SettingsDraft m_draft;

    String m_title;
    String m_subtitle;
    bool m_showMode = false;
    Rml::Vector<OptionRow> m_modeOptions;
    Rml::Vector<OptionRow> m_powerModeOptions;
    bool m_showLine = false;
    bool m_showFill = false;
    bool m_showHatch = false;
    bool m_showRaster = false;
    Rml::Vector<String> m_errors;
    bool m_applyDisabled = false;
};

} // namespace opui

struct OperationSettingsResult {
    bool accepted = false;
    OperationMode mode = OperationMode::Line;
    OperationParams params;
};

namespace OperationSettingsDialog {

OperationSettingsResult edit(QWidget* parent, const Operation& operation);

} // namespace OperationSettingsDialog
