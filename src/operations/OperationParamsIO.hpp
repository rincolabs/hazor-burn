#pragma once

#include "Operation.hpp"
#include "OperationParams.hpp"

#include <QJsonObject>
#include <QString>

// The ONE operation-identity/OperationParams <-> JSON formula (architecture
// invariant 2's lesson applied here): ProjectFileService's .hburn "operations"
// key and the preset library's own JSON files persist the exact same types,
// and a second, hand-copied table of enum strings is exactly the kind of
// drift the codebase avoids elsewhere (BlendRules/BlendMath/BlendShaderLib).
// String-encoded enums, not raw int casts: this subsystem is still growing,
// and a reordered/extended enum must not silently relabel an old project or
// an old preset file.
namespace operations::io {

QString operationProcessToString(OperationProcess process);
OperationProcess operationProcessFromString(const QString& s);

QString operationModeToString(OperationMode mode);
OperationMode operationModeFromString(const QString& s);

// Public for the same reason the two above are: the preset editor's own
// <select> elements use these exact strings as their option values, so the
// form and the file cannot drift into two spellings of one enum.
QString kerfDirectionToString(KerfDirection d);
KerfDirection kerfDirectionFromString(const QString& s);

QString cutDirectionToString(CutDirection d);
CutDirection cutDirectionFromString(const QString& s);

// A process/mode pair as one value, which is all the legacy conversions
// below need to hand back.
struct OperationIdentity {
    OperationProcess process = OperationProcess::Cut;
    OperationMode mode = OperationMode::Line;
};

// Every file written before the process/mode split carries ONE "type"
// string. The mapping is exact in both directions -- the old flat enum had a
// name for each of the six identities a user can build -- which is why both
// keys are still written: a Hazor Burn that predates this change reads the
// legacy key and sees the same operation, instead of defaulting the lot to
// Cut.
OperationIdentity operationIdentityFromLegacyType(const QString& s);
QString legacyOperationTypeString(OperationProcess process, OperationMode mode);

// The two halves of the above, as the .hburn "operations" entries and the
// preset library's JSON records both use them: read prefers "process"/"mode"
// and falls back to "type"; write emits all three. The pair that comes back
// is always a valid one (isOperationIdentityValid) -- a hand-edited file
// claiming a Cut that fills gets the Line it can actually run.
OperationIdentity operationIdentityFromJson(const QJsonObject& o);
void writeOperationIdentity(QJsonObject& o, OperationProcess process, OperationMode mode);

QJsonObject operationParamsToJson(const OperationParams& p);
OperationParams operationParamsFromJson(const QJsonObject& o);

} // namespace operations::io
