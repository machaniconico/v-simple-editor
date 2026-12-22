#include "McpEditPrompts.h"
#include "../ai/AiEditPresets.h"

namespace mcp {
namespace {
using namespace ai_edit;

const QString preciseName = QStringLiteral("precise_edit");
const QString preciseDescription = QStringLiteral("指定した内容に沿って正確に編集します。");
const QString prefix = QStringLiteral("edit_style_");

QString describe(const EditStylePreset &style)
{
    return style.tagline.isEmpty() ? style.name : style.name + " — " + style.tagline;
}

QJsonArray arguments(bool precise)
{
    QJsonArray result;
    const auto add = [&](const QString &name, const QString &description, bool required = false) {
        result.append(QJsonObject{{"name", name}, {"description", description}, {"required", required}});
    };
    add("request", "編集の指示", precise);
    if (precise) {
        add("planFirst", "実行前に計画を確認するか (true / false, default false)");
    } else {
        add("intensity", "強さ (subtle / balanced / bold, default balanced)");
        add("scope", "範囲 (whole_timeline / selected_clips, default whole_timeline)");
        add("visualCheck", "仕上がりの視覚確認 (true / false, default true)");
    }
    add("context", "タイムラインや選択範囲の補足情報");
    return result;
}

QJsonArray listPrompts()
{
    QJsonArray result{QJsonObject{{"name", preciseName}, {"description", preciseDescription},
                                  {"arguments", arguments(true)}}};
    const auto creative = arguments(false);
    for (const auto &style : editStylePresets())
        result.append(QJsonObject{{"name", prefix + style.id}, {"description", describe(style)},
                                  {"arguments", creative}});
    return result;
}

QJsonObject getPrompt(const QString &name, const QJsonObject &args, QString &error)
{
    const auto invalid = [&](const QString &message) {
        error = message;
        return QJsonObject{};
    };
    const bool precise = name == preciseName;
    QStringList allowed;
    for (const auto &arg : arguments(precise)) allowed.append(arg.toObject().value("name").toString());
    for (auto it = args.begin(); it != args.end(); ++it)
        if (!allowed.contains(it.key())) return invalid("Unknown argument: " + it.key());

    const auto request = args["request"].toString();
    const auto context = args["context"].toString();
    const QString flag = precise ? "planFirst" : "visualCheck";
    const auto enabled = args[flag].toString(precise ? "false" : "true");
    if (enabled != "true" && enabled != "false") return invalid(flag + " must be true or false");
    QString description, text;
    if (precise) {
        if (request.trimmed().isEmpty()) return invalid("request is required");
        description = preciseDescription;
        text = composePrecisePrompt(request, context, {enabled == "true", true});
    } else {
        if (!name.startsWith(prefix)) return invalid("Unknown prompt: " + name);
        const auto style = findEditStylePreset(name.mid(prefix.size()));
        if (!style) return invalid("Unknown prompt: " + name);
        CreativeOptions options{style->id};
        const auto intensity = args["intensity"].toString("balanced");
        if (intensity == "bold") options.intensity = EditIntensity::Bold;
        else if (intensity == "subtle") options.intensity = EditIntensity::Subtle;
        else if (intensity != "balanced") return invalid("Invalid intensity");
        const auto scope = args["scope"].toString("whole_timeline");
        if (scope == "selected_clips") options.scope = EditScope::SelectedClips;
        else if (scope != "whole_timeline") return invalid("Invalid scope");
        options.selfVisualCheck = enabled == "true";
        description = describe(*style);
        text = composeCreativePrompt(request, context, options, *style);
    }
    const QJsonObject content{{"type", "text"}, {"text", text}};
    return {{"description", description}, {"messages", QJsonArray{
        QJsonObject{{"role", "user"}, {"content", content}}}}};
}
} // namespace

PromptProvider makeEditPromptProvider()
{
    return {listPrompts, getPrompt};
}
} // namespace mcp
