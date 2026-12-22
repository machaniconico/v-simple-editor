#pragma once

#include <QJsonArray>
#include <QList>
#include <optional>
#include <QStringList>

namespace ai_edit {
enum class EditMode { Precise, Creative };
enum class EditIntensity { Subtle, Balanced, Bold };
enum class EditScope { WholeTimeline, SelectedClips };

struct EditStylePreset {
    QString id, name, tagline, cuttingGuide, colorGuide, transitionGuide, audioGuide, avoidGuide;
    QStringList recommendedTools;
    bool isCustom = false;
    bool operator==(const EditStylePreset &other) const {
        return id == other.id && name == other.name && tagline == other.tagline
            && cuttingGuide == other.cuttingGuide && colorGuide == other.colorGuide
            && transitionGuide == other.transitionGuide && audioGuide == other.audioGuide
            && avoidGuide == other.avoidGuide && recommendedTools == other.recommendedTools
            && isCustom == other.isCustom;
    }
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

const QList<EditStylePreset>& builtInEditStylePresets();
QList<EditStylePreset> editStylePresets(QString *loadError = nullptr);
std::optional<EditStylePreset> findEditStylePreset(const QString& id, QString *loadError = nullptr);

class ScopedCustomEditStylesPathOverride {
public:
    explicit ScopedCustomEditStylesPathOverride(const QString &path);
    ~ScopedCustomEditStylesPathOverride();
    Q_DISABLE_COPY(ScopedCustomEditStylesPathOverride)
private:
    QString previous;
};

QString customEditStylesFilePath();
QList<EditStylePreset> loadCustomEditStyles(QString *error = nullptr);
bool saveCustomEditStyles(const QList<EditStylePreset> &styles, QString *error = nullptr);
bool upsertCustomEditStyle(const EditStylePreset &style, QString *error = nullptr);
bool removeCustomEditStyle(const QString &id, QString *error = nullptr);
bool importCustomEditStylesJson(const QByteArray &bytes, int *importedCount = nullptr, QString *error = nullptr);
QByteArray exportCustomEditStylesJson(QString *error = nullptr);

const QList<QuickRefinement>& quickRefinements();
QJsonArray editStylePresetsToJson();
QString composePrecisePrompt(const QString& userPrompt, const QString& contextHeader, const PreciseOptions& options, const AssetSearchDirective& assets = {});
QString composeCreativePrompt(const QString& userPrompt, const QString& contextHeader, const CreativeOptions& options, const AssetSearchDirective& assets = {});
QString composeCreativePrompt(const QString& userPrompt, const QString& contextHeader, const CreativeOptions& options,
                              const EditStylePreset& resolvedPreset, const AssetSearchDirective& assets = {});
QString composeRefinementPrompt(const QString& refinementPrompt, const QString& contextHeader, bool selfVisualCheck);
QString executeApprovedPlanPrompt();
} // namespace ai_edit
