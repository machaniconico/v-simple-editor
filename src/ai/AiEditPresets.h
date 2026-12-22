#pragma once

#include <QJsonArray>
#include <QList>
#include <QStringList>

namespace ai_edit {
enum class EditMode { Precise, Creative };
enum class EditIntensity { Subtle, Balanced, Bold };
enum class EditScope { WholeTimeline, SelectedClips };

struct EditStylePreset {
    QString id, name, tagline, cuttingGuide, colorGuide, transitionGuide, audioGuide, avoidGuide;
    QStringList recommendedTools;
};
struct AssetSearchDirective {
    bool allowLocal = true;
    bool allowExternal = false;
    bool allowPaid = false;
    bool allowAutoDownload = false;
};
struct PreciseOptions {
    bool planFirst = false;
    bool requireVerificationReport = true;
};
struct CreativeOptions {
    QString styleId;
    EditIntensity intensity = EditIntensity::Balanced;
    EditScope scope = EditScope::WholeTimeline;
    bool selfVisualCheck = true;
};
struct QuickRefinement { QString label, prompt; };

const QList<EditStylePreset>& editStylePresets();
const EditStylePreset* findEditStylePreset(const QString& id);
const QList<QuickRefinement>& quickRefinements();
QJsonArray editStylePresetsToJson();
QString composePrecisePrompt(const QString& userPrompt, const QString& contextHeader, const PreciseOptions& options, const AssetSearchDirective& assets = {});
QString composeCreativePrompt(const QString& userPrompt, const QString& contextHeader, const CreativeOptions& options, const AssetSearchDirective& assets = {});
QString composeRefinementPrompt(const QString& refinementPrompt, const QString& contextHeader, bool selfVisualCheck);
QString executeApprovedPlanPrompt();
} // namespace ai_edit
