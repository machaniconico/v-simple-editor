#pragma once

#include "ExternalPluginChain.h"
#include "SurroundPanner.h"
#include "Timeline.h"

#include <QJsonObject>
#include <QString>
#include <QVector>

class QWidget;

namespace health {

enum class Severity : int {
    Info    = 0,
    Warning = 1,
    Error   = 2
};

struct HealthIssue {
    Severity severity = Severity::Info;
    QString code;
    QString location;
    QString message;

    QJsonObject toJson() const;
};

struct HealthReport {
    int videoClipCount = 0;
    int audioClipCount = 0;
    int errorCount = 0;
    int warningCount = 0;
    int infoCount = 0;
    QVector<HealthIssue> issues;

    bool isExportReady() const { return errorCount == 0; }
    QJsonObject toJson() const;
};

// Runs a comprehensive pre-export health audit across Timeline clips, LUT files,
// external OFX/VST3 plugin chains, 5.1ch surround settings, CinemaDNG RAW state,
// and optional live QWidget shortcut conflicts.
HealthReport auditProjectHealth(const Timeline *timeline,
                                const surround::SurroundProjectState &surroundState,
                                const extplugin::ExternalPluginProjectState &externalPlugins,
                                const QWidget *mainWindow = nullptr);

} // namespace health
