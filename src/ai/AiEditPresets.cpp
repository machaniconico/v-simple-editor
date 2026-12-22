#include "AiEditPresets.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>

namespace ai_edit {
const QList<EditStylePreset>& builtInEditStylePresets()
{
    static const QList<EditStylePreset> styles{
        {"youtube_explainer", "YouTube解説", "話の要点をテンポよく伝える",
         "文節を残して長い無音を詰める", "顔と資料を明るく", "章の境目だけ短くフェード",
         "説明中はBGMを下げる", "語尾や図の表示時間を削らない", {"trim_clip", "set_audio_ducking"}},
        {"vlog_natural", "自然なVlog", "日常の空気と会話を残す",
         "動作の区切りでつなぐ", "肌色を保ち少し暖かく", "場面転換だけ柔らかく",
         "環境音を残して音量差を抑える", "過度な美肌補正や細切れを避ける", {"set_color_correction", "set_transition"}},
        {"sns_short", "SNSショート", "冒頭から見どころを見せる",
         "冒頭の待ち時間を詰める", "小画面でも主役が際立つ明暗差", "拍に合わせた直切り",
         "冒頭の声を明瞭に", "字幕の見切れや音割れを避ける", {"trim_clip", "set_color_correction"}},
        {"cinematic", "シネマ風", "光と余韻で物語を描く",
         "視線の先に間を残す", "黒を締めてハイライトを守る", "時間経過にディゾルブ",
         "余韻が途切れない音量変化", "黒つぶれや一律の色かぶりを避ける", {"set_transition", "set_color_correction"}},
        {"gaming_highlight", "ゲーム実況", "決定的な瞬間と反応を強調",
         "山場の直前から反応まで残す", "暗部の敵とUIを見やすく", "見せ場で直切り",
         "実況と効果音を優先", "激しい点滅やUIの欠落を避ける", {"analyze_clip_cuts", "trim_clip"}},
        {"business_clean", "ビジネス", "資料とナレーションを明瞭に",
         "説明と資料の切替を同期", "白を中立にして統一", "章間だけ短いフェード",
         "声量をそろえBGMは薄く", "派手な演出と資料の色変化を避ける", {"set_audio_ducking", "set_transition"}},
        {"retro_film", "レトロ映画", "淡い色と粒子で懐かしく",
         "少し長めのカット", "黒を浮かせ彩度を落とし薄い粒子を加える", "穏やかな暗転",
         "急な音量差を丸める", "文字を覆うノイズやちらつきを避ける", {"list_effects", "set_color_correction"}},
        {"free_creative", "自由におまかせ", "素材の魅力に合わせて仕上げる",
         "主題に合うリズムを選ぶ", "代表カットを基準に統一", "意味のある場面転換だけ演出",
         "主役の音を選んで際立たせる", "無関係な装飾や内容の改変を避ける", {"get_timeline", "get_audio_mix"}}
    };
    return styles;
}

std::optional<EditStylePreset> findEditStylePreset(const QString& id, QString *loadError)
{
    for (const auto &style : editStylePresets(loadError))
        if (style.id == id) return style;
    return std::nullopt;
}

const QList<QuickRefinement>& quickRefinements()
{
    static const QList<QuickRefinement> items{
        {"控えめに", "直前に加えた演出だけを少し弱める"},
        {"メリハリUP", "見せ場と静かな場面の明暗差を少し強める"},
        {"テンポ速く", "発話を残し長い間だけを少し詰める"},
        {"明るく", "白飛びを避けて主役を少し明るくする"}
    };
    return items;
}

namespace {
QString overridePath;
using Styles = QList<EditStylePreset>;

QJsonObject styleJson(const EditStylePreset &p)
{
    return {{"id", p.id}, {"name", p.name}, {"tagline", p.tagline},
            {"cuttingGuide", p.cuttingGuide}, {"colorGuide", p.colorGuide},
            {"transitionGuide", p.transitionGuide}, {"audioGuide", p.audioGuide},
            {"avoidGuide", p.avoidGuide}, {"recommendedTools", QJsonArray::fromStringList(p.recommendedTools)}};
}

QJsonArray serialize(const Styles &styles)
{
    QJsonArray result;
    for (const auto &p : styles) result.append(styleJson(p));
    return result;
}

QByteArray encode(const Styles &styles)
{
    return QJsonDocument(QJsonObject{{"version", 1}, {"styles", serialize(styles)}}).toJson();
}

bool fail(QString *error, const QString &message)
{
    if (error) *error = message;
    return false;
}

bool normalize(EditStylePreset &style, QString *error)
{
    static const QRegularExpression pattern(QStringLiteral("^[a-zA-Z][a-zA-Z0-9_]{0,47}$"));
    style.id = style.id.trimmed();
    if (!pattern.match(style.id).hasMatch())
        return fail(error, "ID は英字で始まる半角英数字と _ の48文字以内で指定してください。");
    style.id = style.id.toLower();
    for (const auto &builtin : builtInEditStylePresets())
        if (builtin.id == style.id) return fail(error, "標準スタイルの ID は使用できません: " + style.id);
    style.name = style.name.trimmed();
    if (style.name.isEmpty()) return fail(error, "スタイル名を入力してください: " + style.id);
    style.isCustom = true;
    return true;
}

bool validate(Styles &styles, QString *error)
{
    if (styles.size() > 64) return fail(error, "カスタムスタイルは64件までです。");
    QSet<QString> ids;
    for (auto &style : styles) {
        if (!normalize(style, error)) return false;
        if (ids.contains(style.id)) return fail(error, "ID が重複しています: " + style.id);
        ids.insert(style.id);
    }
    return true;
}

bool decode(const QByteArray &bytes, Styles &styles, QString *error)
{
    QJsonParseError parse;
    const auto doc = QJsonDocument::fromJson(bytes, &parse);
    if (parse.error != QJsonParseError::NoError)
        return fail(error, "JSON を確認してください: " + parse.errorString());
    const auto root = doc.object();
    if (root.size() != 2 || root.value("version") != 1 || !root.value("styles").isArray())
        return fail(error, "version が 1 で styles が配列の JSON を指定してください。");
    const auto rows = root.value("styles").toArray();
    static const auto fields = styleJson({}).keys();
    for (const auto &row : rows) {
        const auto obj = row.toObject();
        if (!obj.value("id").isString() || !obj.value("name").isString())
            return fail(error, QStringLiteral("%1件目の id と name は文字列で指定してください。").arg(styles.size() + 1));
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            if (!fields.contains(it.key()) || (it.key() == "recommendedTools"
                    ? !it.value().isArray() : !it.value().isString()))
                return fail(error, "項目名または型を確認してください: " + it.key());
        }
        QStringList tools;
        for (const auto &tool : obj.value("recommendedTools").toArray()) {
            if (!tool.isString()) return fail(error, "recommendedTools は文字列の配列で指定してください。");
            tools.append(tool.toString());
        }
        styles.append(EditStylePreset{obj["id"].toString(), obj["name"].toString(), obj["tagline"].toString(),
            obj["cuttingGuide"].toString(), obj["colorGuide"].toString(), obj["transitionGuide"].toString(),
            obj["audioGuide"].toString(), obj["avoidGuide"].toString(), tools});
    }
    return validate(styles, error);
}

template<class Modify>
bool transact(Modify modify, QString *error)
{
    const QString path = customEditStylesFilePath();
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return fail(error, "保存先を作成できません: " + path);
    QLockFile lock(path + ".lock");
    if (!lock.tryLock(150)) return fail(error, "保存先をロックできません。再試行してください: " + path);
    QString problem;
    auto styles = loadCustomEditStyles(&problem);
    if (!problem.isEmpty()) return fail(error, problem);
    if (!modify(styles) || !validate(styles, error)) return false;
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    const auto bytes = encode(styles);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return fail(error, "保存できません: " + path + " " + file.errorString());
    if (error) error->clear();
    return true;
}
} // namespace

ScopedCustomEditStylesPathOverride::ScopedCustomEditStylesPathOverride(const QString &path)
    : previous(overridePath)
{
    overridePath = path;
}

ScopedCustomEditStylesPathOverride::~ScopedCustomEditStylesPathOverride()
{
    overridePath = previous;
}

QString customEditStylesFilePath()
{
    if (!overridePath.isEmpty()) return overridePath;
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/custom_edit_styles.json";
}

QList<EditStylePreset> loadCustomEditStyles(QString *error)
{
    if (error) error->clear();
    QFile file(customEditStylesFilePath());
    const QFileInfo info(file);
    if (!info.exists() && !info.isSymLink()) return {};
    Styles styles;
    QString problem;
    if (!info.isFile()) {
        problem = "保存先が通常のファイルではありません。";
    } else if (file.open(QIODevice::ReadOnly)) {
        const auto bytes = file.readAll();
        if (file.error() == QFileDevice::NoError && decode(bytes, styles, &problem)) return styles;
    }
    if (error) *error = "読み込めません: " + file.fileName() + " "
        + (problem.isEmpty() ? file.errorString() : problem);
    return {};
}

bool saveCustomEditStyles(const Styles &styles, QString *error)
{
    return transact([&](Styles &current) { current = styles; return true; }, error);
}

bool upsertCustomEditStyle(const EditStylePreset &style, QString *error)
{
    auto item = style;
    if (!normalize(item, error)) return false;
    return transact([&](Styles &styles) {
        for (auto &existing : styles) {
            if (existing.id == item.id) {
                existing = item;
                return true;
            }
        }
        styles.append(item);
        return true;
    }, error);
}

bool removeCustomEditStyle(const QString &id, QString *error)
{
    EditStylePreset key{id, id};
    if (!normalize(key, error)) return false;
    return transact([&](Styles &styles) {
        return styles.removeIf([&](const auto &p) { return p.id == key.id; }) > 0
            || fail(error, "スタイルが見つかりません: " + key.id);
    }, error);
}

bool importCustomEditStylesJson(const QByteArray &bytes, int *importedCount, QString *error)
{
    if (importedCount) *importedCount = 0;
    if (error) error->clear();
    Styles incoming;
    if (!decode(bytes, incoming, error)) return false;
    if (incoming.isEmpty()) return true;
    if (!transact([&](Styles &styles) { styles += incoming; return true; }, error)) return false;
    if (importedCount) *importedCount = int(incoming.size());
    return true;
}

QByteArray exportCustomEditStylesJson(QString *error)
{
    QString problem;
    const auto styles = loadCustomEditStyles(&problem);
    if (error) *error = problem;
    return problem.isEmpty() ? encode(styles) : QByteArray{};
}

QList<EditStylePreset> editStylePresets(QString *loadError)
{
    return builtInEditStylePresets() + loadCustomEditStyles(loadError);
}

QJsonArray editStylePresetsToJson()
{
    return serialize(editStylePresets());
}

static QString withRequest(QString contract, const QString &context, const QString &request)
{
    if (!context.trimmed().isEmpty())
        contract += "\n\n" + context.trimmed();
    return contract + "\n\n" + request;
}

static QString batchDryRunGuidance()
{
    return QStringLiteral("dryRun のエラーと先行操作に依存しない警告を解消する。"
                          "unverified: で始まる先行操作依存の未検証項目だけなら、本実行に進んでよい。");
}

static QString assetInstructions(const AssetSearchDirective &assets, bool plan = false)
{
    QString text = "\n素材検索は依頼に必要な場合のみ。";
    text += assets.allowLocal
        ? "PC内は search_media_pool / list_vfx_footage / list_motion_templates / search_local_assets で探し、preview_local_asset で確認。"
        : "PC内素材検索は禁止。";
    if (!assets.allowExternal) return text + "外部検索・取得は禁止。";
    text += assets.allowPaid ? "無料・有料" : "無料限定";
    text += "の search_external_assets を使用。外部に個人情報やパスを送らず、出典と利用条件を確認。";
    if (plan) return text + "計画中はダウンロード禁止。";
    text += assets.allowAutoDownload ? "自動ダウンロード可。" : "候補を提示し、ユーザーの明示承認まで取得禁止。";
    return text + "採用時は downloadable=true の候補の candidateId を download_external_asset に指定し、配置には importToTimeline=true を指定。";
}

QString composePrecisePrompt(const QString &userPrompt, const QString &contextHeader, const PreciseOptions &options, const AssetSearchDirective &assets)
{
    QString contract = QStringLiteral(
        "[Mode: PRECISE]\n指示された対象・操作・数値・単位を厳守。依頼外の変更は禁止。"
        "ロック中のトラックは解除も変更もしない。曖昧な場合は編集せず確認質問をする。");
    if (options.planFirst) {
        contract += QStringLiteral("\n[Plan First] 読み取り専用ツールのみ使用。編集禁止。"
                                  "対象・操作・変更前後の数値・影響を計画表で提示し、承認を待つ。"
                                  "実行可能な計画の末尾にだけ [PLAN_READY] と記す。");
    } else {
        contract += QStringLiteral("\n実行は batch_edit を優先し、事前に dryRun=true で検証する。");
        if (options.requireVerificationReport)
            contract += QStringLiteral("実行後に読み戻し、対象別に変更前後の実数値と未達項目を報告する。");
    }
    return withRequest(contract + assetInstructions(assets, options.planFirst), contextHeader, userPrompt);
}

QString executeApprovedPlanPrompt()
{
    return QStringLiteral("直前の計画を承認します。この計画を実行してください。"
                          "対象や前提が変わっていたら実行せず再確認してください。")
        + batchDryRunGuidance();
}

QString composeRefinementPrompt(const QString &refinementPrompt, const QString &contextHeader, bool selfVisualCheck)
{
    QString contract = QStringLiteral("直前の変更箇所を中心に、指定された微調整だけを行う。"
                                      "対象を特定できない場合は確認する。ロック中のトラックは編集も解除もしない。");
    if (selfVisualCheck)
        contract += QStringLiteral("必要に応じて compare_frames で仕上がりを確認する。");
    contract += QStringLiteral("変更点を簡潔に報告する。");
    return withRequest(contract, contextHeader, refinementPrompt);
}

QString composeCreativePrompt(const QString &userPrompt, const QString &contextHeader, const CreativeOptions &options, const AssetSearchDirective &assets)
{
    const auto preset = findEditStylePreset(options.styleId);
    return composeCreativePrompt(userPrompt, contextHeader, options,
        preset ? *preset : builtInEditStylePresets().last(), assets); // free_creative
}

QString composeCreativePrompt(const QString &userPrompt, const QString &contextHeader, const CreativeOptions &options,
                              const EditStylePreset &preset, const AssetSearchDirective &assets)
{
    const QString strength = options.intensity == EditIntensity::Subtle ? "控えめ（必要最小限）"
        : options.intensity == EditIntensity::Bold ? "しっかり（特徴を強調）" : "標準（自然に整える）";
    const QString scope = options.scope == EditScope::SelectedClips
        ? "選択クリップのみ。未選択・特定不能なら編集せず選択を依頼。選択外に波及する操作は禁止。"
        : "タイムライン全体";
    QString contract = QStringLiteral(
        "[Mode: CREATIVE / Style: %1]\nStep 1 観察。get_timeline と get_audio_mix で素材と選択を確認。"
        "ロック中のトラックは解除も編集もしない。\nStep 2 設計。%2 / 強さ=%3 / 範囲=%4\n"
        "カット=%5\n色=%6\n転換=%7\n音=%8\nAvoid=%9\n")
        .arg(preset.id, preset.name, strength, scope, preset.cuttingGuide, preset.colorGuide,
             preset.transitionGuide, preset.audioGuide, preset.avoidGuide);
    contract += "推奨ツール=" + preset.recommendedTools.join(", ");
    contract += QStringLiteral("\nStep 3 原子的実行。batch_edit を dryRun=true で検証する。")
        + batchDryRunGuidance()
        + QStringLiteral("同じ操作を dryRun=false でまとめて実行。\nStep 4 ");
    if (options.selfVisualCheck)
        contract += QStringLiteral("compare_frames または get_storyboard で仕上げを視覚チェックし、"
                                   "必要なら同じ範囲で微調整して再確認。確認不能なら明記。");
    contract += QStringLiteral("変更点と効果を初心者向けの短い日本語で説明する。");
    return withRequest(contract + assetInstructions(assets), contextHeader, userPrompt.trimmed().isEmpty()
        ? QStringLiteral("追加指示なし。選んだスタイルの方針で自律実行してください。") : userPrompt);
}
} // namespace ai_edit
