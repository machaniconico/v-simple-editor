#include "McpEditorTools.h"
#include "../ai/AssetSearchService.h"
#include "../libavcore/FrameGrab.h"
#include "../VfxFootageLibrary.h"
#include <QImageReader>
#include <QMessageBox>
#include "../AIHighlight.h"
#include "../AudioMixer.h"
#include "../ExportDialog.h"
#include "../EffectParamSchema.h"
#include "../EffectKeyframeEdits.h"
#include "../LensEdgeFill.h"
#include "../RotoApply.h"
#include "../SmartEditAssistant.h"
#include <QPainter>
#include "../ExternalPluginChain.h"
#include "../ShortcutManager.h"
#include "../SurroundMeterLimiter.h"
#include "../color/BayerDngDecoder.h"
#include "../color/CameraRawDevelop.h"
#include "../gpu/GpuShaderPipeline.h"
#include "../EdlImport.h"
#include "../ExtrudedMesh.h"
#include "../FcpxmlImport.h"
#include "../XmemlImport.h"
#include "../NativeNleImport.h"
#include "../ExportUserPresets.h"
#include "McpToolRegistry.h"
#include "../BrushAnimation.h"
#include "../CaptionEditorDialog.h"
#include "../BeatDetect.h"
#include "../DynamicZoom.h"
#include "../DialogueLeveler.h"
#include "../MainWindow.h"
#include "../MusicRemix.h"
#include "../ProjectDiff.h"
#include "../ProjectFile.h"
#include "../PuppetEngine.h"
#include "../Expression.h"
#include "../RenderQueue.h"
#include "../RenderInPlace.h"
#include "../TimelineFrameRenderer.h"
#include "../Text3DLayer.h"
#include "../Timeline.h"
#include "../TrimOps.h"
#include "../TrackMatteKey.h"
#include "../UndoManager.h"
#include "../VideoPlayer.h"
#include "../WaveformGenerator.h"
#include "../TimecodeBurnIn.h"
#include "../libavcore/Probe.h"
#include <QAction>
#include <QBuffer>
#include <QColor>
#include <QFileInfo>
#include <QFont>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QPair>
#include <QTimer>
#include <QUuid>
#include <QSet>
#include <QStringList>
#include <QtGlobal>
#include <algorithm>
#include <cmath>
#include <limits>
// Exporter.cpp: GUI の exportVideo と同じラウドネス正規化ゲインを export_video にも適用する。
double exporter_loudnessGainDb();
#include "../ProjectHealthAuditor.h"
#include "../plugins/OutOfProcessPluginScanner.h"
#include "../gpu/GpuSmartRenderCache.h"
#include "../color/ProRawFormatBridge.h"
#include "../templates/MotionTemplateLibrary.h"
#include "../ai/AiEditPresets.h"
#include "../ai/TranscriptTextEditor.h"
#include "../ai/LocalAiRuntimeBridge.h"
#include "../BlenderVfxRoundtrip.h"
#include "../animation/CelAnimationEngine.h"
namespace mcp {
namespace {
QJsonObject objectSchema(const QJsonObject& properties = {}) {
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("properties"), properties},
        {QStringLiteral("additionalProperties"), false}
    };
}
QJsonObject mergedProperties(const QJsonObject& base, const QJsonObject& extra)
{
    QJsonObject merged = base;
    for (auto it = extra.constBegin(); it != extra.constEnd(); ++it)
        merged.insert(it.key(), it.value());
    return merged;
}
QJsonObject schemaWithRequired(const QJsonObject& properties,
                               const QStringList& required)
{
    QJsonObject schema = objectSchema(properties);
    QJsonArray requiredArray;
    for (const QString& name : required)
        requiredArray.append(name);
    if (!requiredArray.isEmpty())
        schema.insert(QStringLiteral("required"), requiredArray);
    return schema;
}

// additionalProperties は付けない (応答キーが条件で増減するツールがある)。
QJsonObject outputSchemaOf(const QJsonObject& properties,
                           const QStringList& required)
{
    QJsonObject schema{
        {QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("properties"), properties}
    };
    QJsonArray requiredArray;
    for (const QString& name : required)
        requiredArray.append(name);
    if (!requiredArray.isEmpty())
        schema.insert(QStringLiteral("required"), requiredArray);
    return schema;
}

QJsonObject timecodeBurnInSchema()
{
    return outputSchemaOf(QJsonObject{
        {QStringLiteral("enabled"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("position"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("string")},
            {QStringLiteral("enum"), QJsonArray{
                QStringLiteral("topLeft"), QStringLiteral("topCenter"),
                QStringLiteral("topRight"), QStringLiteral("bottomLeft"),
                QStringLiteral("bottomCenter"), QStringLiteral("bottomRight")
            }}
        }},
        {QStringLiteral("fontSizePct"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("integer")},
            {QStringLiteral("minimum"), 1},
            {QStringLiteral("maximum"), 20}
        }},
        {QStringLiteral("showFrames"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("dropFrame"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("prefix"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("showClipName"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("opacity"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("minimum"), 0.0},
            {QStringLiteral("maximum"), 1.0}
        }}
    }, {QStringLiteral("enabled"), QStringLiteral("position"),
        QStringLiteral("fontSizePct"), QStringLiteral("showFrames"),
        QStringLiteral("dropFrame"), QStringLiteral("prefix"),
        QStringLiteral("showClipName"), QStringLiteral("opacity")});
}

QJsonObject timecodeBurnInInputSchema()
{
    QJsonObject schema = timecodeBurnInSchema();
    schema.remove(QStringLiteral("required"));
    schema.insert(QStringLiteral("additionalProperties"), false);
    return schema;
}

QJsonObject timecodeBurnInForMcp(const TimecodeBurnInSettings &settings)
{
    QJsonObject object = settings.toJson();
    // The MCP contract intentionally exposes the eight fields declared by
    // set_project_option; showDate remains available in project/UI JSON.
    object.remove(QStringLiteral("showDate"));
    return object;
}

const QStringList& transitionTypeNames()
{
    static const QStringList names{
        QStringLiteral("None"),
        QStringLiteral("FadeIn"),
        QStringLiteral("FadeOut"),
        QStringLiteral("CrossDissolve"),
        QStringLiteral("WipeLeft"),
        QStringLiteral("WipeRight"),
        QStringLiteral("WipeUp"),
        QStringLiteral("WipeDown"),
        QStringLiteral("SlideLeft"),
        QStringLiteral("SlideRight"),
        QStringLiteral("SlideUp"),
        QStringLiteral("SlideDown"),
        QStringLiteral("DipToBlack"),
        QStringLiteral("DipToWhite"),
        QStringLiteral("IrisRound"),
        QStringLiteral("IrisBox"),
        QStringLiteral("ClockWipe"),
        QStringLiteral("BarnDoorHorizontal"),
        QStringLiteral("BarnDoorVertical"),
        QStringLiteral("PushLeft"),
        QStringLiteral("PushRight"),
        QStringLiteral("PushUp"),
        QStringLiteral("PushDown"),
        QStringLiteral("CrossZoom"),
        QStringLiteral("FilmDissolve"),
        QStringLiteral("SpinCW"),
        QStringLiteral("SpinCCW"),
        QStringLiteral("DitherDissolve"),
        QStringLiteral("IrisRoundClose"),
        QStringLiteral("IrisBoxClose"),
        QStringLiteral("BarnDoorHClose"),
        QStringLiteral("BarnDoorVClose"),
        QStringLiteral("ClockWipeCCW"),
        QStringLiteral("WhipPanLeft"),
        QStringLiteral("WhipPanRight"),
        QStringLiteral("Glitch"),
        QStringLiteral("LightLeak"),
        QStringLiteral("FlipHorizontal"),
        QStringLiteral("FlipVertical"),
        QStringLiteral("LensFlare"),
        QStringLiteral("FilmBurn"),
        QStringLiteral("Pixelate"),
        QStringLiteral("BlurDissolve"),
        QStringLiteral("CameraShake"),
        QStringLiteral("ColorChannelShift"),
        QStringLiteral("MorphCut")
    };
    return names;
}

QJsonArray transitionTypeEnum()
{
    QJsonArray result;
    for (const QString& name : transitionTypeNames())
        result.append(name);
    return result;
}

bool transitionTypeFromName(const QString& name, TransitionType* out)
{
    const int index = transitionTypeNames().indexOf(name);
    if (index < 0)
        return false;
    if (out)
        *out = static_cast<TransitionType>(index);
    return true;
}

const QStringList& clipLabelIds()
{
    static const QStringList ids{
        QStringLiteral("none"), QStringLiteral("red"),
        QStringLiteral("orange"), QStringLiteral("yellow"),
        QStringLiteral("green"), QStringLiteral("cyan"),
        QStringLiteral("blue"), QStringLiteral("purple"),
        QStringLiteral("pink")
    };
    return ids;
}

QJsonArray clipLabelEnum()
{
    QJsonArray result;
    for (const QString& id : clipLabelIds())
        result.append(id);
    return result;
}

bool parseClipLabel(const QString& id, ClipLabel* out)
{
    if (!clipLabelIds().contains(id))
        return false;
    if (out)
        *out = clipLabelFromString(id);
    return true;
}

QJsonObject transitionToJson(const Transition& transition)
{
    return QJsonObject{
        {QStringLiteral("type"), transitionTypeNames().at(static_cast<int>(transition.type))},
        {QStringLiteral("durationSec"),
         transition.type == TransitionType::None ? 0.0 : transition.duration},
        {QStringLiteral("alignment"), transitionAlignmentNames().at(static_cast<int>(transition.alignment))},
        {QStringLiteral("easing"), transitionEasingNames().at(static_cast<int>(transition.easing))},
        {QStringLiteral("softness"), transition.softness},
        {QStringLiteral("borderWidth"), transition.borderWidth},
        {QStringLiteral("borderColor"), transition.borderColor.name()}
    };
}

QJsonObject transitionIdentifierSchema(const QStringList& names)
{
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("string")},
        {QStringLiteral("enum"), QJsonArray::fromStringList(names)}
    };
}

QJsonObject transitionOutputItemSchema()
{
    return outputSchemaOf(QJsonObject{
        {QStringLiteral("type"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("durationSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("alignment"), transitionIdentifierSchema(transitionAlignmentNames())},
        {QStringLiteral("easing"), transitionIdentifierSchema(transitionEasingNames())},
        {QStringLiteral("softness"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("borderWidth"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("borderColor"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
    }, {QStringLiteral("type"), QStringLiteral("durationSec")});
}

ToolDescriptor withOutputSchema(ToolDescriptor tool,
                                const QJsonObject& outputSchema)
{
    tool.outputSchema = outputSchema;
    return tool;
}

// ColorGradingPanel basic sliders (including their scale factors) and
// ColorWheelWidget RGB controls. hueSatWarp is deliberately not exposed.
struct McpColorField {
    const char *name;
    double ColorCorrection::*member;
    double minimum;
    double maximum;
};

const McpColorField kMcpColorFields[] = {
    {"brightness", &ColorCorrection::brightness, -100, 100},
    {"contrast", &ColorCorrection::contrast, -100, 100},
    {"saturation", &ColorCorrection::saturation, -100, 100},
    {"hue", &ColorCorrection::hue, -180, 180},
    {"temperature", &ColorCorrection::temperature, -100, 100},
    {"tint", &ColorCorrection::tint, -100, 100},
    {"gamma", &ColorCorrection::gamma, 0.1, 3},
    {"highlights", &ColorCorrection::highlights, -100, 100},
    {"shadows", &ColorCorrection::shadows, -100, 100},
    {"exposure", &ColorCorrection::exposure, -3, 3},
    // ColorGradingPanel::syncColorCorrectionFromWheels adds RGB and luma
    // lift/gain (-1..1 each). sliderToGamma supplies 0.1..4.0 for both
    // gamma factors, stored by syncColorCorrectionFromWheels as log2(RGB * luma).
    {"offsetR", &ColorCorrection::offsetR, -2, 2},
    {"offsetG", &ColorCorrection::offsetG, -2, 2},
    {"offsetB", &ColorCorrection::offsetB, -2, 2},
    {"liftR", &ColorCorrection::liftR, -2, 2},
    {"liftG", &ColorCorrection::liftG, -2, 2},
    {"liftB", &ColorCorrection::liftB, -2, 2},
    {"gammaR", &ColorCorrection::gammaR, std::log2(0.01), std::log2(16.0)},
    {"gammaG", &ColorCorrection::gammaG, std::log2(0.01), std::log2(16.0)},
    {"gammaB", &ColorCorrection::gammaB, std::log2(0.01), std::log2(16.0)},
    {"gainR", &ColorCorrection::gainR, -2, 2},
    {"gainG", &ColorCorrection::gainG, -2, 2},
    {"gainB", &ColorCorrection::gainB, -2, 2},
    {"logShadowR", &ColorCorrection::logShadowR, -1, 1},
    {"logShadowG", &ColorCorrection::logShadowG, -1, 1},
    {"logShadowB", &ColorCorrection::logShadowB, -1, 1},
    {"logMidR", &ColorCorrection::logMidR, -1, 1},
    {"logMidG", &ColorCorrection::logMidG, -1, 1},
    {"logMidB", &ColorCorrection::logMidB, -1, 1},
    {"logHighR", &ColorCorrection::logHighR, -1, 1},
    {"logHighG", &ColorCorrection::logHighG, -1, 1},
    {"logHighB", &ColorCorrection::logHighB, -1, 1},
};

QJsonObject colorCorrectionToJson(const ColorCorrection &cc)
{
    QJsonObject result;
    for (const auto &field : kMcpColorFields) {
        // Preserve the existing readback shape for grades without offset.
        const bool offset = field.member == &ColorCorrection::offsetR
            || field.member == &ColorCorrection::offsetG
            || field.member == &ColorCorrection::offsetB;
        if (!offset || cc.*(field.member) != 0.0)
            result.insert(QString::fromLatin1(field.name), cc.*(field.member));
    }
    return result;
}

QJsonObject colorCorrectionSchema(bool input = false)
{
    QJsonObject properties;
    for (const auto &field : kMcpColorFields) {
        QJsonObject property{{QStringLiteral("type"), QStringLiteral("number")}};
        if (input) {
            property.insert(QStringLiteral("minimum"), field.minimum);
            property.insert(QStringLiteral("maximum"), field.maximum);
        }
        properties.insert(QString::fromLatin1(field.name), property);
    }
    if (input)
        properties.insert(QStringLiteral("hueSatWarp"), QJsonObject{
            {QStringLiteral("description"), QStringLiteral("対象外。指定された場合は無視し、warning を返します。")}});
    return objectSchema(properties);
}

QJsonObject lutOutputSchema()
{
    return outputSchemaOf(QJsonObject{
        {QStringLiteral("filePath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("intensity"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}}
    }, {QStringLiteral("filePath"), QStringLiteral("intensity")});
}

QJsonObject lutToJson(const ClipInfo &clip)
{
    return QJsonObject{{QStringLiteral("filePath"), clip.lutFilePath},
                       {QStringLiteral("intensity"), clip.lutIntensity}};
}

QJsonObject clipOutputItemSchema()
{
    const QJsonObject properties{
        {QStringLiteral("colorCorrection"), colorCorrectionSchema()},
        {QStringLiteral("lut"), lutOutputSchema()},
        {QStringLiteral("index"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("displayName"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("filePath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("startSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("durationSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("inPointSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("outPointSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("speed"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("reversed"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("autoOrient"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        // US-1711: optional (required に入れない)。
        {QStringLiteral("autoOrientToCamera"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        // US-1815: optional (required に入れない)。非 0 の時だけ返す。
        {QStringLiteral("worldX"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("worldY"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("volume"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("opacity"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("enabled"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("label"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("string")},
            {QStringLiteral("enum"), clipLabelEnum()}
        }},
        {QStringLiteral("linkGroup"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("selected"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("leadIn"), transitionOutputItemSchema()},
        {QStringLiteral("trailOut"), transitionOutputItemSchema()},
        {QStringLiteral("overlap"), objectSchema(QJsonObject{
            {QStringLiteral("leadInSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
            {QStringLiteral("trailOutSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}}
        })},
        {QStringLiteral("textOverlayCount"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("integer")},
            {QStringLiteral("minimum"), 0}
        }}
    };
    return outputSchemaOf(properties, {
        QStringLiteral("index"), QStringLiteral("displayName"),
        QStringLiteral("filePath"), QStringLiteral("startSec"),
        QStringLiteral("durationSec"), QStringLiteral("inPointSec"),
        QStringLiteral("outPointSec"), QStringLiteral("speed"),
        QStringLiteral("reversed"), QStringLiteral("autoOrient"),
        QStringLiteral("volume"),
        QStringLiteral("opacity"), QStringLiteral("label"),
        QStringLiteral("linkGroup"), QStringLiteral("selected"),
        QStringLiteral("leadIn"), QStringLiteral("trailOut"),
        QStringLiteral("textOverlayCount")
    });
}

QJsonObject trackPropertiesSchema()
{
    QJsonObject properties;
    for (const QString &key : {QStringLiteral("name"), QStringLiteral("color")})
        properties.insert(key, QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    for (const QString &key : {QStringLiteral("locked"), QStringLiteral("muted"),
                              QStringLiteral("solo"), QStringLiteral("hidden")})
        properties.insert(key, QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}});
    properties.insert(QStringLiteral("index"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    return properties;
}

QJsonObject trackPropertiesToJson(const TimelineTrack *track, int index)
{
    return QJsonObject{
        {QStringLiteral("index"), index},
        {QStringLiteral("name"), track ? track->customName : QString{}},
        {QStringLiteral("color"), track && track->color.isValid() ? track->color.name() : QString{}},
        {QStringLiteral("locked"), track && track->isLocked()},
        {QStringLiteral("muted"), track && track->isMuted()},
        {QStringLiteral("solo"), track && track->isSolo()},
        {QStringLiteral("hidden"), track && track->isHidden()}
    };
}

QJsonObject trackOutputItemSchema()
{
    QJsonObject properties = trackPropertiesSchema();
    properties.insert(QStringLiteral("clips"), QJsonObject{
        {QStringLiteral("type"), QStringLiteral("array")},
        {QStringLiteral("items"), clipOutputItemSchema()}
    });
    return outputSchemaOf(properties,
        {QStringLiteral("index"), QStringLiteral("locked"), QStringLiteral("clips")});
}

QJsonObject captionOutputItemSchema()
{
    return outputSchemaOf(QJsonObject{
        {QStringLiteral("index"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("startSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("endSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("text"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
    }, {QStringLiteral("index"), QStringLiteral("startSec"),
        QStringLiteral("endSec"), QStringLiteral("text")});
}

QJsonObject commandOutputItemSchema()
{
    return outputSchemaOf(QJsonObject{
        {QStringLiteral("id"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("label"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("menuPath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("risk"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("enabled"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
    }, {QStringLiteral("id"), QStringLiteral("label"),
        QStringLiteral("menuPath"), QStringLiteral("risk"),
        QStringLiteral("enabled")});
}

QJsonObject importedClipOutputItemSchema()
{
    return outputSchemaOf(QJsonObject{
        {QStringLiteral("kind"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("clipIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("startSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("durationSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}}
    }, {QStringLiteral("kind"), QStringLiteral("trackIndex"),
        QStringLiteral("clipIndex"), QStringLiteral("startSec"),
        QStringLiteral("durationSec")});
}

QJsonObject clipSelectorProperties()
{
    return QJsonObject{
        {QStringLiteral("kind"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("string")},
            {QStringLiteral("enum"), QJsonArray{
                QStringLiteral("video"), QStringLiteral("audio")
            }},
            {QStringLiteral("default"), QStringLiteral("video")},
            {QStringLiteral("description"),
             QStringLiteral("video または audio。省略時は video")}
        }},
        {QStringLiteral("trackIndex"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("integer")},
            {QStringLiteral("minimum"), 0},
            {QStringLiteral("default"), 0},
            {QStringLiteral("description"),
             QStringLiteral("0-based のトラック番号。省略時は 0")}
        }},
        {QStringLiteral("clipIndex"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("integer")},
            {QStringLiteral("minimum"), 0},
            {QStringLiteral("description"),
             QStringLiteral("トラック内の 0-based のクリップ番号。get_timeline の index に対応する。必須")}
        }}
    };
}

QJsonObject trackSelectorProperties()
{
    return QJsonObject{
        {QStringLiteral("kind"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("string")},
            {QStringLiteral("enum"), QJsonArray{
                QStringLiteral("video"), QStringLiteral("audio")
            }},
            {QStringLiteral("description"),
             QStringLiteral("video または audio")}
        }},
        {QStringLiteral("trackIndex"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("integer")},
            {QStringLiteral("minimum"), 0},
            {QStringLiteral("description"),
             QStringLiteral("0-based のトラック番号")}
        }}
    };
}

bool setError(QString* err, const QString& message)
{
    if (err)
        *err = message;
    return false;
}

bool rejectUnknownArguments(const QJsonObject& args, const QStringList& allowed,
                            QString* err)
{
    for (auto it = args.constBegin(); it != args.constEnd(); ++it) {
        if (!allowed.contains(it.key()))
            return setError(err, QStringLiteral("unknown argument: %1").arg(it.key()));
    }
    return true;
}

bool requiredFiniteNumber(const QJsonObject& args, const QString& name,
                          double* out, QString* err)
{
    const QJsonValue value = args.value(name);
    if (!value.isDouble())
        return setError(err, QStringLiteral("%1 must be a finite number").arg(name));
    const double number = value.toDouble();
    if (!std::isfinite(number))
        return setError(err, QStringLiteral("%1 must be a finite number").arg(name));
    if (out)
        *out = number;
    return true;
}

bool finiteNumberForMcp(const QJsonObject& args, const QString& name,
                        double* out, QString* err)
{
    const QJsonValue value = args.value(name);
    if (!value.isDouble() || !std::isfinite(value.toDouble()))
        return setError(err, QStringLiteral("%1 は有限な数で指定してください").arg(name));
    if (out)
        *out = value.toDouble();
    return true;
}

bool nonNegativeInteger(const QJsonObject& args, const QString& name,
                        int defaultValue, int* out, QString* err)
{
    if (!args.contains(name)) {
        if (out)
            *out = defaultValue;
        return true;
    }

    const QJsonValue value = args.value(name);
    if (!value.isDouble())
        return setError(err, QStringLiteral("%1 must be a non-negative integer").arg(name));
    const double number = value.toDouble();
    if (!std::isfinite(number) || number < 0.0
        || std::floor(number) != number
        || number > static_cast<double>(std::numeric_limits<int>::max())) {
        return setError(err, QStringLiteral("%1 must be a non-negative integer").arg(name));
    }
    if (out)
        *out = static_cast<int>(number);
    return true;
}

bool positiveInteger(const QJsonObject& args, const QString& name,
                     int defaultValue, int* out, QString* err)
{
    if (!args.contains(name)) {
        if (out)
            *out = defaultValue;
        return true;
    }

    const QJsonValue value = args.value(name);
    if (!value.isDouble())
        return setError(err, QStringLiteral("%1 は正の整数で指定してください").arg(name));
    const double number = value.toDouble();
    if (!std::isfinite(number) || number <= 0.0
        || std::floor(number) != number
        || number > static_cast<double>(std::numeric_limits<int>::max())) {
        return setError(err, QStringLiteral("%1 は正の整数で指定してください").arg(name));
    }
    if (out)
        *out = static_cast<int>(number);
    return true;
}

bool positiveFiniteNumber(const QJsonObject& args, const QString& name,
                          double defaultValue, double* out, QString* err)
{
    if (!args.contains(name)) {
        if (out)
            *out = defaultValue;
        return true;
    }
    double number = 0.0;
    if (!finiteNumberForMcp(args, name, &number, err))
        return false;
    if (number <= 0.0)
        return setError(err, QStringLiteral("%1 は 0 より大きい数で指定してください").arg(name));
    if (out)
        *out = number;
    return true;
}

bool encodePng(const QImage& image, QByteArray* encoded)
{
    if (!encoded || image.isNull())
        return false;
    encoded->clear();
    QBuffer buffer(encoded);
    if (!buffer.open(QIODevice::WriteOnly))
        return false;
    return image.save(&buffer, "PNG");
}

constexpr int kDefaultFrameMaxWidth = 640;
constexpr qsizetype kMaxFrameResponseBytes = 1024 * 1024;
// JSON のキー・MCP envelope 分を予約し、base64 本体をこの上限内に収める。
constexpr qsizetype kFrameResponseOverhead = 4096;

struct ClipTarget {
    TimelineTrack* track = nullptr;
    // 解決済みの宛先。Timeline の *ByIndex API にそのまま渡すためのもので、
    // 呼び出し側が args を読み直さないようにする (既定値の解釈が二箇所に散らない)。
    bool audio = false;
    int trackIndex = 0;
    int clipIndex = -1;
    double startSec = 0.0;
    double endSec = 0.0;
};

bool readClipTarget(const QJsonObject& args, MainWindow* window,
                    Timeline* currentTimeline, ClipTarget* out, QString* err)
{
    QString kind = QStringLiteral("video");
    if (args.contains(QStringLiteral("kind"))) {
        const QJsonValue value = args.value(QStringLiteral("kind"));
        if (!value.isString())
            return setError(err, QStringLiteral("kind must be video or audio"));
        kind = value.toString();
    }
    if (kind != QStringLiteral("video") && kind != QStringLiteral("audio"))
        return setError(err, QStringLiteral("kind must be video or audio"));

    int trackIndex = 0;
    if (!nonNegativeInteger(args, QStringLiteral("trackIndex"), 0,
                            &trackIndex, err)) {
        return false;
    }
    if (out) {
        out->audio = kind == QStringLiteral("audio");
        out->trackIndex = trackIndex;
    }

    int clipIndex = -1;
    if (!args.contains(QStringLiteral("clipIndex")))
        return setError(err, QStringLiteral("clipIndex is required"));
    if (!nonNegativeInteger(args, QStringLiteral("clipIndex"), -1,
                            &clipIndex, err)) {
        return false;
    }

    if (!window || !currentTimeline)
        return setError(err, QStringLiteral("editor not available"));

    TimelineTrack* track = currentTimeline->trackAt(
        kind == QStringLiteral("audio"), trackIndex);
    if (!track) {
        const int trackCount = kind == QStringLiteral("audio")
            ? currentTimeline->audioTracks().size()
            : currentTimeline->videoTracks().size();
        return setError(err, QStringLiteral("track index is out of range (%1 トラックは %2 本: 0..%3)")
                                 .arg(kind).arg(trackCount).arg(trackCount - 1));
    }
    if (clipIndex >= track->clipCount()) {
        return setError(err, QStringLiteral("clip index is out of range (%1 トラック %2 のクリップは %3 個: 0..%4)")
                                 .arg(kind).arg(trackIndex).arg(track->clipCount())
                                 .arg(track->clipCount() - 1));
    }

    double cursor = 0.0;
    const QVector<ClipInfo>& clips = track->clips();
    for (int index = 0; index < clips.size(); ++index) {
        const ClipInfo& clip = clips.at(index);
        const double start = cursor + clip.leadInSec;
        const double end = start + clip.effectiveDuration();
        if (index == clipIndex) {
            if (!std::isfinite(start) || !std::isfinite(end) || end <= start)
                return setError(err, QStringLiteral("clip has no valid duration"));
            if (out) {
                // audio / trackIndex は上で解決済みなので、位置指定の集成初期化で
                // 丸ごと上書きしない (フィールドを足したときに黙って壊れる)。
                out->track = track;
                out->clipIndex = clipIndex;
                out->startSec = start;
                out->endSec = end;
            }
            return true;
        }
        cursor = end;
    }

    return setError(err, QStringLiteral("clip index is out of range"));
}

// US-1711: wiggle / 式 / 3D レイヤー系は映像クリップだけが持つ。音声クリップ指定は
// 黙って無視せずエラーにし、編集系はロック中トラックも先に断る。
bool readVideoClipTarget(const QJsonObject& args, MainWindow* window,
                         Timeline* currentTimeline, bool forWrite,
                         ClipTarget* out, QString* err)
{
    ClipTarget target;
    if (!readClipTarget(args, window, currentTimeline, &target, err))
        return false;
    if (target.audio)
        return setError(err, QStringLiteral("音声クリップには指定できません (kind は video のみ)"));
    if (forWrite && target.track && target.track->isLocked())
        return setError(err, QStringLiteral("ロック中のトラックのクリップは編集できません"));
    if (out)
        *out = target;
    return true;
}

QJsonObject allRequired(const QJsonObject &properties)
{
    return outputSchemaOf(properties, properties.keys());
}

const QJsonObject numberField{{"type", "number"}};
const QJsonObject integerField{{"type", "integer"}};
const QJsonObject stringField{{"type", "string"}};
const QJsonObject boolField{{"type", "boolean"}};

QJsonObject arrayField(const QJsonObject &items)
{
    return {{"type", "array"}, {"items", items}};
}

// Validate the subset used by the batch tool descriptors without calling handlers.
bool validateBatchValue(const QJsonValue &value, const QJsonObject &schema,
                        const QString &path, QString *err)
{
    const auto type = schema.value("type").toString();
    const double number = value.toDouble();
    if ((type == "integer" && (!value.isDouble() || std::trunc(number) != number))
        || (type == "number" && !value.isDouble())
        || (type == "string" && !value.isString())
        || (type == "boolean" && !value.isBool())
        || (type == "object" && !value.isObject())
        || (type == "array" && !value.isArray()))
        return setError(err, path + " must be " + type);
    if (schema.contains("enum") && !schema.value("enum").toArray().contains(value))
        return setError(err, path + " has an unsupported value");
    if (value.isDouble() && (!std::isfinite(number)
        || (schema.contains("minimum") && number < schema.value("minimum").toDouble())
        || (schema.contains("maximum") && number > schema.value("maximum").toDouble())))
        return setError(err, path + " out of range");
    if (value.isObject()) {
        const auto obj = value.toObject();
        const auto props = schema.value("properties").toObject();
        if (schema.value("additionalProperties") == false
            && !rejectUnknownArguments(obj, props.keys(), err)) return false;
        for (const auto key : schema.value("required").toArray())
            if (!obj.contains(key.toString()))
                return setError(err, path + "." + key.toString() + " is required");
        for (auto it = obj.begin(); it != obj.end(); ++it)
            if (props.contains(it.key()) && !validateBatchValue(it.value(), props.value(it.key()).toObject(),
                                                               path + "." + it.key(), err)) return false;
    } else if (value.isArray()) {
        const auto items = value.toArray();
        if (items.size() < schema.value("minItems").toInt()
            || (schema.contains("maxItems") && items.size() > schema.value("maxItems").toInt()))
            return setError(err, path + " invalid array length");
        const auto itemSchema = schema.value("items").toObject();
        for (int i = 0; !itemSchema.isEmpty() && i < items.size(); ++i)
            if (!validateBatchValue(items.at(i), itemSchema, path + QStringLiteral("[%1]").arg(i), err))
                return false;
    }
    return true;
}

struct EffectSpec {
    const char *name;
    VideoEffect defaults;
    const char *description;

    // Query type support with ordinary factory parameters. An individual
    // render can still fall back to CPU for extreme parameters or small images.
    bool gpu() const
    {
        gpupipe::GpuEffectOp op{defaults.type, defaults.param1, defaults.param2, defaults.param3};
        op.keyColor = defaults.keyColor;
        return gpupipe::canGpuApplyEffect(QSize(1920, 1080), op);
    }
};

VideoEffect schemaEffect(VideoEffectType type)
{
    VideoEffect effect;
    effect.type = type;
    for (const auto &field : effectctrl::paramSchemaFor(type))
        effectctrl::setParamValue(effect, field.name, field.defaultVal);
    return effect;
}

const QVector<EffectSpec> &effectCatalog()
{
    static const QVector<EffectSpec> catalog{
        {"BoxBlur", VideoEffect::createBlur(), "p1=radius"},
        {"Sharpen", VideoEffect::createSharpen(), "p1=amount(0-10)"},
        {"Mosaic", VideoEffect::createMosaic(), "p1=blockSize(2-100)"},
        {"ChromaKey", VideoEffect::createChromaKey(), "p1=tolerance, p2=softness"},
        {"Vignette", VideoEffect::createVignette(), "p1=intensity(0-1), p2=radius(0-1)"},
        {"Sepia", VideoEffect::createSepia(), "p1=intensity(0-1)"},
        {"Grayscale", VideoEffect::createGrayscale(), "No parameters"},
        {"Invert", VideoEffect::createInvert(), "No parameters"},
        {"Noise", VideoEffect::createNoise(), "p1=amount(0-100)"},
        {"DisplacementMap", VideoEffect::createDisplacementMap(), "p1=hAmount(-200..200), p2=vAmount(-200..200), p3=mapMode(0=fractal,1=luminance)"},
        {"FractalNoiseGen", VideoEffect::createFractalNoise(), "p1=scale/frequency, p2=octaves(1..8), p3=evolution(time offset)"},
        {"GaussianBlur", VideoEffect::createGaussianBlur(), "p1=radius/sigma"},
        {"DirectionalBlur", VideoEffect::createDirectionalBlur(), "p1=angleDegrees, p2=lengthPx"},
        {"RadialBlur", VideoEffect::createRadialBlur(), "p1=amount, p2=mode(0=spin,1=zoom)"},
        {"Glow", VideoEffect::createGlow(), "p1=threshold, p2=radius, p3=intensity"},
        {"FindEdges", VideoEffect::createFindEdges(), "p1=intensity"},
        {"Emboss", VideoEffect::createEmboss(), "p1=angleDegrees, p2=amount"},
        {"Posterize", VideoEffect::createPosterize(), "p1=levels"},
        {"Threshold", VideoEffect::createThreshold(), "p1=level"},
        {"Solarize", VideoEffect::createSolarize(), "p1=threshold"},
        {"Levels", VideoEffect::createLevels(), "p1=inputBlack(0..255), p2=inputWhite(0..255), p3=gamma(0.1..5.0)"},
        {"Tint", VideoEffect::createTint(), "p1=amount(0..1), keyColor=highlight tint"},
        {"BlackWhite", VideoEffect::createBlackWhite(), "p1=redWeight, p2=greenWeight, p3=blueWeight"},
        {"Exposure", VideoEffect::createExposure(), "p1=stops(-5..5)"},
        {"HueSaturation", VideoEffect::createHueSaturation(), "p1=hueDegrees(-180..180), p2=saturation(-100..100), p3=lightness(-100..100)"},
        {"RGBSplit", VideoEffect::createRGBSplit(), "p1=offsetX(-50..50), p2=offsetY(-50..50)"},
        {"WaveWarp", VideoEffect::createWaveWarp(), "p1=amplitude(0..100), p2=wavelength(1..500), p3=phase(0..360)"},
        {"Ripple", VideoEffect::createRipple(), "p1=amplitude(0..100), p2=wavelength(1..500), p3=phase(0..360)"},
        {"GlitchVHS", VideoEffect::createGlitchVHS(), "p1=intensity(0..1), p2=blockHeight(4..64), p3=seed(0..1000)"},
        {"GradientRamp", VideoEffect::createGradientRamp(), "p1=type(0=linear,1=radial), p2=angleDegrees, p3=opacity(0..1), keyColor=start color"},
        {"Fill", VideoEffect::createFill(), "p1=opacity(0..1), keyColor=fill color"},
        {"Bloom", VideoEffect::createBloom(), "p1=threshold, p2=radius, p3=intensity"},
        {"Scanlines", VideoEffect::createScanlines(), "p1=lineSpacing(2..20), p2=darkness(0..1), p3=opacity(0..1)"},
        {"Halftone", VideoEffect::createHalftone(), "p1=dotSize(2..30), p2=angleDegrees"},
        {"Curves", VideoEffect::createCurves(), "p1=shadows(-100..100), p2=highlights(-100..100), p3=midContrast(-100..100)"},
        {"ChannelMixer", VideoEffect::createChannelMixer(), "p1=redFromRed%(0..200), p2=greenFromGreen%(0..200), p3=blueFromBlue%(0..200)"},
        {"Vibrance", VideoEffect::createVibrance(), "p1=vibrance(-100..100)"},
        {"PhotoFilter", VideoEffect::createPhotoFilter(), "p1=density(0..100), keyColor=filter color"},
        {"Tritone", VideoEffect::createTritone(), "p1=blend(0..1), keyColor=shadow color"},
        {"BrightnessContrast", VideoEffect::createBrightnessContrast(), "p1=brightness(-100..100), p2=contrast(-100..100)"},
        {"Bulge", VideoEffect::createBulge(), "p1=amount(-100..100), p2=radius(0..1)"},
        {"Twirl", VideoEffect::createTwirl(), "p1=angleDegrees, p2=radius(0..1)"},
        {"Mirror", VideoEffect::createMirror(), "p1=mode(0=left->right,1=right->left,2=top->bottom,3=bottom->top). No neutral mode; mode<0 is no-op."},
        {"PolarCoordinates", VideoEffect::createPolarCoordinates(), "p1=type(0=rect->polar,1=polar->rect), p2=amount(0..1)"},
        {"MotionTile", VideoEffect::createMotionTile(), "p1=tilesX(1..10), p2=tilesY(1..10), p3=mirrorEdges(0/1). 1x1 is no-op."},
        {"CornerPinSimple", VideoEffect::createCornerPinSimple(), "p1=horizontalTilt(-100..100), p2=verticalTilt(-100..100)"},
        {"FilmGrain", VideoEffect::createFilmGrain(), "p1=amount(0..1), p2=size(1..4), p3=colorAmount(0..1), keyColor.red=seedPerFrame(0/1)"},
        {"Echo", VideoEffect::createEcho(), "p1=delaySec(0.02..2), p2=count(1..8), p3=decay(0..1), keyColor.red=blend(0=Add,1=Screen,2=Lighten,3=Normal)"},
        {"LensDistortion", VideoEffect::createLensDistortion(), "p1=k1, p2=k2, p3=scale, centerX/Y=-0.5..0.5, transparentEdge overrides media alpha"},
        {"RollingShutterRepair", VideoEffect::createRollingShutterRepair(), "p1=rate, p2=direction, p3=strength"},
        {"Flip", schemaEffect(VideoEffectType::Flip), "p1=mode(0=horizontal,1=vertical,2=both), p2/p3 unused."},
        {"LumaKey", VideoEffect::createLumaKey(), "p1=lower, p2=upper, p3=softness"},
        {"ColorKey", VideoEffect::createColorKey(), "p1=tolerance, p2=softness, keyColor=color"},
        {"LogToRec709", VideoEffect::createLogToRec709(), "p1=input log, p2=exposure stops, p3=output"},
        {"WarpWave", schemaEffect(VideoEffectType::WarpWave), "p1=amplitude px(0..100), p2=cycles over height(0.1..20), p3=phase cycles(0..1)"},
        {"WarpRipple", schemaEffect(VideoEffectType::WarpRipple), "p1=amplitude px(0..100), p2=cycles over short side(0.1..20), p3=radius/short side(0..1)"},
        {"WarpSpherize", schemaEffect(VideoEffectType::WarpSpherize), "p1=amount(-1..1), p2=radius/short side(0..1)"},
        {"WarpFisheye", schemaEffect(VideoEffectType::WarpFisheye), "p1=amount(0..1), fixed radius=short side/2"},
        {"WarpPinch", schemaEffect(VideoEffectType::WarpPinch), "p1=amount(0..1), p2=radius/short side(0..1)"},
        {"BroadcastSafe", VideoEffect::createBroadcastSafe(), "p1=standard, p2=max chroma"},
        {"LeaveColor", VideoEffect::createLeaveColor(), "p1=tolerance, p2=desaturation, keyColor=color"},
    };
    return catalog;
}

const EffectSpec *findEffect(QString name)
{
    name = name.toLower().remove('_').remove('-').remove(' ');
    if (name == "blur") name = "boxblur";
    if (name == "fractalnoise") name = "fractalnoisegen";
    for (const auto &spec : effectCatalog())
        if (name.compare(QLatin1String(spec.name), Qt::CaseInsensitive) == 0)
            return &spec;
    return nullptr;
}

QJsonObject effectFields()
{
    return {{"enabled", boolField}, {"param1", numberField}, {"param2", numberField},
            {"param3", numberField}, {"keyColor", QJsonObject{{"type", "string"},
                {"pattern", "^#([a-fA-F0-9]{6}|[a-fA-F0-9]{8})$"}}},
            {"centerX", numberField}, {"centerY", numberField}, {"transparentEdge", boolField}};
}

QJsonObject effectSchema()
{
    return allRequired(mergedProperties(effectFields(),
        {{"index", integerField}, {"type", stringField}, {"gpuAccelerated", boolField}}));
}

QJsonObject effectJson(const VideoEffect &e, int index, const QString &path)
{
    QString name = "None";
    bool gpu = false;
    for (const auto &spec : effectCatalog()) {
        if (spec.defaults.type == e.type) {
            name = QString::fromLatin1(spec.name);
            gpu = spec.gpu();
            break;
        }
    }
    const bool lens = e.type == VideoEffectType::LensDistortion;
    return {{"index", index}, {"type", name}, {"enabled", e.enabled},
            {"param1", e.param1}, {"param2", e.param2}, {"param3", e.param3},
            {"keyColor", e.keyColor.name(lens || e.keyColor.alpha() == 255 ? QColor::HexRgb : QColor::HexArgb)},
            {"centerX", lens ? effectctrl::paramValue(e, "centerX") : 0.0},
            {"centerY", lens ? effectctrl::paramValue(e, "centerY") : 0.0},
            {"transparentEdge", lens && videoeffect::transparentLensEdge(e, roto::probeMediaHasAlpha(path))},
            {"gpuAccelerated", gpu}};
}

QJsonArray effectsJson(const ClipInfo &clip)
{
    QJsonArray items;
    for (int i = 0; i < clip.effects.size(); ++i)
        items.append(effectJson(clip.effects.at(i), i, clip.filePath));
    return items;
}

bool patchEffect(VideoEffect &e, const QJsonObject &args, QString *err)
{
    for (const QString &key : {QStringLiteral("enabled"), QStringLiteral("transparentEdge")})
        if (args.contains(key) && !args.value(key).isBool())
            return setError(err, key + " must be boolean");
    e.enabled = args.value("enabled").toBool(e.enabled);
    if ((args.contains("param1") && !finiteNumberForMcp(args, "param1", &e.param1, err))
        || (args.contains("param2") && !finiteNumberForMcp(args, "param2", &e.param2, err))
        || (args.contains("param3") && !finiteNumberForMcp(args, "param3", &e.param3, err)))
        return false;
    const bool lens = e.type == VideoEffectType::LensDistortion;
    if (args.contains("keyColor")) {
        const QString hex = args.value("keyColor").toString();
        const QColor color(hex);
        if (!hex.startsWith('#') || (hex.size() != 7 && hex.size() != 9) || !color.isValid())
            return setError(err, "keyColor must be #RRGGBB or #AARRGGBB");
        const int alpha = e.keyColor.alpha();
        e.keyColor = color;
        if (lens) e.keyColor.setAlpha(alpha);
    }
    if (!lens && (args.contains("centerX") || args.contains("centerY") || args.contains("transparentEdge")))
        return setError(err, "centerX, centerY and transparentEdge apply only to LensDistortion");
    for (const QString &key : {QStringLiteral("centerX"), QStringLiteral("centerY")}) {
        if (!args.contains(key)) continue;
        double value;
        if (!finiteNumberForMcp(args, key, &value, err)) return false;
        if (value < -0.5 || value > 0.5)
            return setError(err, key + " must be in [-0.5, 0.5]");
        effectctrl::setParamValue(e, key, value);
    }
    if (args.contains("transparentEdge"))
        videoeffect::setTransparentLensEdge(e, args.value("transparentEdge").toBool());
    return true;
}

enum class EffectEdit { Add, Update, Remove };

QJsonObject editEffects(EffectEdit edit, const QJsonObject &args, ClipInfo &clip, QString *err)
{
    auto &effects = clip.effects;
    int index = -1;
    if (edit == EffectEdit::Add) {
        const auto *spec = findEffect(args.value("type").toString());
        if (!spec)
            return setError(err, "Unknown effect type. See list_effects."), QJsonObject{};
        if (!nonNegativeInteger(args, "insertIndex", int(effects.size()), &index, err)) return {};
        if (index > effects.size())
            return setError(err, "insertIndex out of range"), QJsonObject{};
        effectctrl::shiftEffectKeyframeTracks(clip.keyframes, index, 1);
        effects.insert(index, spec->defaults);
    } else {
        if (args.contains("all") && !args.value("all").isBool())
            return setError(err, "all must be boolean"), QJsonObject{};
        const bool all = args.value("all").toBool();
        if (all == args.contains("effectIndex"))
            return setError(err, "Specify effectIndex or all=true exclusively"), QJsonObject{};
        if (!nonNegativeInteger(args, "effectIndex", -1, &index, err)) return {};
        if (index >= effects.size())
            return setError(err, "effectIndex out of range"), QJsonObject{};
        if (edit == EffectEdit::Remove) {
            const int removed = all ? int(effects.size()) : 1;
            if (all) {
                for (int i = removed - 1; i >= 0; --i)
                    effectctrl::removeEffectKeyframeTracks(clip.keyframes, i);
                effects.clear();
            } else {
                effectctrl::removeEffectKeyframeTracks(clip.keyframes, index);
                effects.removeAt(index);
            }
            return {{"ok", true}, {"removedCount", removed}, {"remainingCount", int(effects.size())}};
        }
    }
    if (!patchEffect(effects[index], args, err)) return {};
    QJsonObject result{{"ok", true}, {"effectIndex", index},
                       {"effect", effectJson(effects.at(index), index, clip.filePath)}};
    if (edit == EffectEdit::Add) result.insert("effects", effectsJson(clip));
    return result;
}

QJsonObject pngResponse(QImage image, QJsonArray *content, QString *err, QJsonObject metadata)
{
    if (image.format() != QImage::Format_RGBA8888)
        image = image.convertToFormat(QImage::Format_RGBA8888);

    // 指定幅が大きくても、base64 と JSON envelope を含む応答全体が
    // 1MB を超えないよう PNG の再圧縮ではなく画像自体を段階的に縮小する。
    QByteArray png;
    QByteArray base64;
    bool fitsResponseLimit = false;
    for (int attempt = 0; attempt < 16; ++attempt) {
        if (!encodePng(image, &png))
            return setError(err, QStringLiteral("フレームを PNG にエンコードできませんでした")),
                   QJsonObject();
        base64 = png.toBase64();
        if (base64.size() + kFrameResponseOverhead
                <= kMaxFrameResponseBytes
            || image.width() <= 1) {
            fitsResponseLimit = base64.size() + kFrameResponseOverhead
                <= kMaxFrameResponseBytes;
            break;
        }

        const int nextWidth = qMax(1, qMin(image.width() - 1,
                                           qRound(image.width() * 0.8)));
        const int nextHeight = qMax(1, qRound(
            static_cast<double>(image.height()) * nextWidth
            / static_cast<double>(image.width())));
        image = image.scaled(QSize(nextWidth, nextHeight),
                             Qt::KeepAspectRatio,
                             Qt::SmoothTransformation);
    }
    // ループ上限で縮小した場合にも、content と payload が同じ PNG を
    // 参照するよう最後の画像を必ず再エンコードして判定する。
    if (!fitsResponseLimit) {
        if (!encodePng(image, &png))
            return setError(err, QStringLiteral("フレームを PNG にエンコードできませんでした")),
                   QJsonObject();
        base64 = png.toBase64();
        fitsResponseLimit = base64.size() + kFrameResponseOverhead
            <= kMaxFrameResponseBytes;
    }
    if (!fitsResponseLimit)
        return setError(err, QStringLiteral("PNG 応答を 1MB 以内に縮小できませんでした")),
               QJsonObject();

    content->append(QJsonObject{
        {QStringLiteral("type"), QStringLiteral("image")},
        {QStringLiteral("data"), QString::fromLatin1(base64)},
        {QStringLiteral("mimeType"), QStringLiteral("image/png")}
    });
    metadata.insert("ok", true);
    metadata.insert("width", image.width());
    metadata.insert("height", image.height());
    metadata.insert("byteSize", qint64(png.size()));
    metadata.insert("base64Bytes", qint64(base64.size()));
    return metadata;
}

struct AnalysisSource {
    QString path;
    double in = 0, out = 0, timelineStart = 0, speed = 1;
    bool clip = false, reversed = false;

    QJsonObject interval(double start, double end) const
    {
        QJsonObject item{{"startSec", start}, {"endSec", end}, {"durationSec", end - start}};
        if (clip) {
            item.insert("timelineStartSec", timelineStart + (reversed ? out - end : start - in) / speed);
            item.insert("timelineEndSec", timelineStart + (reversed ? out - start : end - in) / speed);
        }
        return item;
    }
};

bool analysisSource(const QJsonObject &args, MainWindow *window, Timeline *timeline,
                    AnalysisSource &source, QString *err)
{
    if (args.contains("filePath")) {
        if (args.contains("kind") || args.contains("trackIndex") || args.contains("clipIndex"))
            return setError(err, "Specify filePath or a clip, not both");
        source.path = args.value("filePath").toString().trimmed();
    } else {
        ClipTarget target;
        if (!readClipTarget(args, window, timeline, &target, err)) return false;
        const auto clip = target.track->clips().at(target.clipIndex);
        source.clip = true;
        source.path = clip.filePath;
        source.in = clip.inPoint;
        source.out = clip.outPoint > 0 ? clip.outPoint : clip.duration;
        source.timelineStart = target.startSec;
        source.speed = clip.speed;
        source.reversed = clip.reversed;
        if (!(source.speed > 0 && source.out > source.in && source.in >= 0))
            return setError(err, "Invalid source range or speed");
    }
    const QFileInfo file(source.path);
    if (!file.isFile() || !file.isReadable())
        return setError(err, "Missing or unreadable media file: " + source.path);
    if (!source.clip) {
        const auto duration = libavcore::probeDurationMicroseconds(source.path.toStdString());
        if (!duration || *duration <= 0) return setError(err, "Cannot determine media duration");
        source.out = *duration / 1e6;
    }
    return true;
}

QJsonObject analyzeCuts(const AnalysisSource &source, const QJsonObject &args)
{
    smartedit::AnalysisConfig cfg;
    cfg.silenceThreshold = args.value("silenceThreshold").toDouble();
    cfg.sceneChangeThreshold = args.value("sceneChangeThreshold").toDouble();
    cfg.minSilenceMs = args.value("minSilenceMs").toInt();
    cfg.mergeAdjacentMs = args.value("mergeAdjacentMs").toInt();
    cfg.minClipDurationMs = args.value("minClipDurationMs").toInt();
    smartedit::Assistant assistant;
    QJsonArray items;
    int silences = 0, scenes = 0;
    using Cut = smartedit::CutSuggestion;
    for (const auto &cut : assistant.analyze(source.path, cfg)) {
        const double start = std::max(source.in, cut.startMs / 1000.0);
        const double end = std::min(source.out, cut.endMs / 1000.0);
        // A scene transition is a point, unlike a silence interval.
        if (end < start || (end == start && cut.endMs != cut.startMs)) continue;
        auto item = source.interval(start, end);
        if (cut.reason != Cut::SceneChange) ++silences;
        if (cut.reason != Cut::Silence) ++scenes;
        item.insert("reason", cut.reason == Cut::Silence ? "Silence"
                              : cut.reason == Cut::SceneChange ? "SceneChange" : "Combined");
        item.insert("confidence", cut.confidence);
        items.append(item);
    }
    return {{"ok", true}, {"filePath", source.path}, {"count", int(items.size())},
            {"silenceCount", silences}, {"sceneChangeCount", scenes}, {"suggestions", items}};
}

QJsonObject detectHighlights(const AnalysisSource &source, const QJsonObject &args, QString *err)
{
    HighlightConfig cfg;
    cfg.minHighlightDuration = args.value("minDurationSec").toDouble();
    cfg.maxHighlightDuration = args.value("maxDurationSec").toDouble();
    cfg.targetCount = args.value("targetCount").toInt();
    cfg.motionSampleFps = args.value("motionSampleFps").toInt();
    cfg.audioWeight = args.value("audioWeight").toDouble();
    cfg.motionWeight = args.value("motionWeight").toDouble();
    cfg.sceneWeight = args.value("sceneWeight").toDouble();
    if (cfg.minHighlightDuration <= 0 || cfg.maxHighlightDuration < cfg.minHighlightDuration)
        return setError(err, "Require 0 < minDurationSec <= maxDurationSec"), QJsonObject{};
    const double sum = cfg.audioWeight + cfg.motionWeight + cfg.sceneWeight;
    if (!std::isfinite(sum) || sum <= 0)
        return setError(err, "Weights must have a positive finite sum"), QJsonObject{};
    cfg.audioWeight /= sum;
    cfg.motionWeight /= sum;
    cfg.sceneWeight /= sum;

    // Restrict scoring to the trim before ranking so off-clip peaks cannot
    // consume the requested targetCount. The score grid starts at zero.
    auto localScores = [&](QVector<ScoredSegment> scores) {
        scores.erase(std::remove_if(scores.begin(), scores.end(), [&](const ScoredSegment &s) {
            return s.time < source.in || s.time >= source.out;
        }), scores.end());
        for (auto &s : scores) s.time -= source.in;
        return scores;
    };
    const auto audio = localScores(AIHighlight::analyzeAudioEnergy(source.path, cfg));
    const auto motion = localScores(AIHighlight::analyzeMotionActivity(source.path, cfg));
    const auto scenes = localScores(AIHighlight::analyzeSceneChanges(source.path, cfg));
    QVector<Highlight> candidates;
    for (auto h : AIHighlight::combineScores(audio, motion, scenes, cfg)) {
        h.startTime += source.in;
        h.endTime = std::min(source.out, h.endTime + source.in);
        if (h.startTime >= source.out) continue;
        h.startTime = std::max(source.in, std::min(h.startTime, h.endTime - cfg.minHighlightDuration));
        candidates.append(h);
    }
    QJsonArray items;
    for (const auto &h : AIHighlight::selectTopHighlights(candidates, cfg)) {
        auto item = source.interval(h.startTime, h.endTime);
        item.insert("score", h.score);
        switch (h.type) {
        case HighlightType::LoudMoment: item.insert("type", "LoudMoment"); break;
        case HighlightType::SceneChange: item.insert("type", "SceneChange"); break;
        case HighlightType::MotionPeak: item.insert("type", "MotionPeak"); break;
        case HighlightType::SpeechSegment: item.insert("type", "SpeechSegment"); break;
        case HighlightType::Combined: item.insert("type", "Combined"); break;
        }
        item.insert("description", h.description);
        items.append(item);
    }
    return {{"ok", true}, {"filePath", source.path}, {"count", int(items.size())}, {"highlights", items}};
}

QJsonObject numericOption(double fallback, double minimum, bool integer = false,
                          double maximum = std::numeric_limits<double>::max())
{
    QJsonObject field{{"type", integer ? "integer" : "number"}, {"default", fallback}, {"minimum", minimum}};
    if (maximum < std::numeric_limits<double>::max()) field.insert("maximum", maximum);
    return field;
}

// wiggle の入力。未指定のキーは wiggle::WiggleParams の既定値になる (全置換)。
// 未知キーは拒否し、octaves は wiggle 側の有効範囲 [1, 6] に丸める。
bool parseWiggleArgument(const QJsonValue& raw, wiggle::WiggleParams* out, QString* err)
{
    if (!raw.isObject())
        return setError(err, QStringLiteral("wiggle must be an object"));
    const QJsonObject object = raw.toObject();
    static const QStringList kNumberKeys{
        QStringLiteral("positionFrequency"), QStringLiteral("rotationFrequency"),
        QStringLiteral("rotationAmplitudeDeg"), QStringLiteral("scaleFrequency"),
        QStringLiteral("scaleAmplitude")};
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        const QString& key = it.key();
        if (kNumberKeys.contains(key)) {
            if (!it.value().isDouble() || !std::isfinite(it.value().toDouble()))
                return setError(err, QStringLiteral("wiggle.%1 must be a finite number").arg(key));
        } else if (key == QStringLiteral("positionAmplitude")) {
            if (!it.value().isObject())
                return setError(err, QStringLiteral("wiggle.positionAmplitude must be an object {x, y}"));
            const QJsonObject amplitude = it.value().toObject();
            for (auto axis = amplitude.constBegin(); axis != amplitude.constEnd(); ++axis) {
                if ((axis.key() != QStringLiteral("x") && axis.key() != QStringLiteral("y"))
                    || !axis.value().isDouble() || !std::isfinite(axis.value().toDouble())) {
                    return setError(err, QStringLiteral("wiggle.positionAmplitude must contain only finite numbers x / y"));
                }
            }
        } else if (key == QStringLiteral("seed") || key == QStringLiteral("octaves")) {
            const double number = it.value().toDouble(std::numeric_limits<double>::quiet_NaN());
            if (!it.value().isDouble() || !std::isfinite(number) || number != std::floor(number)
                || number < 0.0 || number > 2147483647.0) {
                return setError(err, QStringLiteral("wiggle.%1 must be a non-negative integer").arg(key));
            }
        } else if (key == QStringLiteral("enabled")) {
            if (!it.value().isBool())
                return setError(err, QStringLiteral("wiggle.enabled must be a boolean"));
        } else {
            return setError(err, QStringLiteral("unknown wiggle key: %1").arg(key));
        }
    }
    wiggle::WiggleParams params = wiggle::fromJson(object);
    params.octaves = qBound(1, params.octaves, 6);
    if (out)
        *out = params;
    return true;
}

// US-1911: set_clip_text3d の入力。許容するのは Text3DLayer::toJson の全キー (既定値で省略される
// キーと timeOffsetSec を含む) だけで、ネスト (camera 等) は検査しない。{} は解除。
// 保存するのは Text3DLayer の fromJson -> toJson を通した正規化後の値。
bool parseText3DArgument(const QJsonValue& raw, QJsonObject* normalized, QString* err)
{
    if (!raw.isObject())
        return setError(err, QStringLiteral("text3d must be an object ({} clears it)"));
    const QJsonObject object = raw.toObject();
    constexpr int kMaxText3DBytes = 64 * 1024;
    if (QJsonDocument(object).toJson(QJsonDocument::Compact).size() > kMaxText3DBytes)
        return setError(err, QStringLiteral("text3d must be at most 64 KiB"));
    static const QStringList kKeys{
        QStringLiteral("text"), QStringLiteral("fontFamily"), QStringLiteral("fontPointSize"),
        QStringLiteral("perCharRotation"), QStringLiteral("perCharPosition"),
        QStringLiteral("perCharScale"), QStringLiteral("cameraDistance"),
        QStringLiteral("rotationAnimAxis"), QStringLiteral("extrudeEnabled"),
        QStringLiteral("extrudeDepth"), QStringLiteral("extrudeBevelDepth"),
        QStringLiteral("extrudeBevelWidth"), QStringLiteral("extrudeBevelSegments"),
        QStringLiteral("frontColor"), QStringLiteral("sideColor"), QStringLiteral("ambient"),
        QStringLiteral("lightDir"), QStringLiteral("extrudeBaseYaw"),
        QStringLiteral("extrudeBasePitch"), QStringLiteral("camera"),
        QStringLiteral("timeOffsetSec")};
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        if (!kKeys.contains(it.key()))
            return setError(err, QStringLiteral("unknown text3d key: %1").arg(it.key()));
    }
    // 押し出しメッシュの分割数は描画時に無上限でループするため、GUI (Text3DExtrusionDialog) と同じ 0..8 の整数だけ受理する。
    if (object.contains(QStringLiteral("extrudeBevelSegments"))) {
        const QJsonValue v = object.value(QStringLiteral("extrudeBevelSegments"));
        const double d = v.toDouble();
        if (!v.isDouble() || !std::isfinite(d) || d != std::floor(d) || d < 0.0 || d > mesh3d::kMaxBevelSegments)
            return setError(err, QStringLiteral("text3d.extrudeBevelSegments must be an integer in 0..8"));
    }
    if (object.isEmpty()) {
        *normalized = QJsonObject();
        return true;
    }
    Text3DLayer layer;
    layer.fromJson(object);
    // 押し出しメッシュの中間プロファイルは (2*bevelDepth - depth) / (depth / (2*segs+1)) 回ループする (mesh3d::extrudeMidSteps、builder も同じ上限で面取りを落とす)。
    // 既定値を含む実効値で検査し、extrudeEnabled に関わらず拒否する (後から有効化されうる)。丸めずに拒否する。
    {
        const double depth = layer.extrudeDepth();
        const double bevelDepth = layer.extrudeBevelDepth();
        const double bevelWidth = layer.extrudeBevelWidth();
        const int segs = layer.extrudeBevelSegments();
        const QString tooComplex = QStringLiteral("text3d extrusion is too complex: reduce extrudeBevelDepth or raise extrudeDepth");
        if (!std::isfinite(depth) || !std::isfinite(bevelDepth) || !std::isfinite(bevelWidth)
            || depth < 0.0 || depth > mesh3d::kMaxExtrudeDepth || bevelDepth < 0.0 || bevelDepth > mesh3d::kMaxBevelSize
            || bevelWidth < 0.0 || bevelWidth > mesh3d::kMaxBevelSize)
            return setError(err, QStringLiteral("text3d.extrudeDepth must be in 0..5 and extrudeBevelDepth / extrudeBevelWidth in 0..1"));
        const double steps = mesh3d::extrudeMidSteps(mesh3d::ExtrudeParams{depth, bevelDepth, bevelWidth, segs, true});
        if (steps > 0.0) {
            const double textLen = qMax(1, object.value(QStringLiteral("text")).toString().size());
            if (!(steps <= mesh3d::kMaxExtrudeMidSteps) || !(steps * textLen <= 1000000.0))
                return setError(err, tooComplex);
        }
    }
    *normalized = layer.toJson();
    return true;
}

// US-1911: set_clip_brush の brush 引数。null / {} は解除 (*clear = true)。オブジェクトは型付きで検査し、
// fontSize / progress は get の出力を set に戻せるよう受理して捨てる (描画は keyframe が決める)。
bool parseBrushArgument(const QJsonValue& raw, QJsonObject* normalized, bool* clear, QString* err)
{
    *clear = false;
    if (raw.isNull()) {
        *clear = true;
        return true;
    }
    if (!raw.isObject())
        return setError(err, QStringLiteral("brush must be an object (null or {} clears it)"));
    QJsonObject object = raw.toObject();
    if (object.isEmpty()) {
        *clear = true;
        return true;
    }
    const auto isFinite = [](const QJsonValue& value) {
        return value.isDouble() && std::isfinite(value.toDouble());
    };
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        const QString& key = it.key();
        const QJsonValue& value = it.value();
        if (key == QStringLiteral("text")) {
            if (!value.isString() || value.toString().isEmpty() || value.toString().size() > 256)
                return setError(err, QStringLiteral("brush.text must be a non-empty string of at most 256 UTF-16 units"));
        } else if (key == QStringLiteral("fontFamily")) {
            if (!value.isString() || value.toString().size() > 128)
                return setError(err, QStringLiteral("brush.fontFamily must be a string of at most 128 UTF-16 units"));
        } else if (key == QStringLiteral("fontPointSizeF")) {
            if (!isFinite(value) || value.toDouble() <= 0.0 || value.toDouble() > 512.0)
                return setError(err, QStringLiteral("brush.fontPointSizeF must be a number in (0, 512]"));
        } else if (key == QStringLiteral("fontWeight")) {
            const double weight = value.toDouble();
            if (!isFinite(value) || weight != std::floor(weight) || weight < 1.0 || weight > 1000.0)
                return setError(err, QStringLiteral("brush.fontWeight must be an integer in 1..1000"));
        } else if (key == QStringLiteral("fontItalic") || key == QStringLiteral("fontUnderline")) {
            if (!value.isBool())
                return setError(err, QStringLiteral("brush.%1 must be a boolean").arg(key));
        } else if (key == QStringLiteral("basePositionX") || key == QStringLiteral("basePositionY")) {
            if (!isFinite(value))
                return setError(err, QStringLiteral("brush.%1 must be a finite number").arg(key));
        } else if (key == QStringLiteral("brushWidth")) {
            if (!isFinite(value) || value.toDouble() <= 0.0 || value.toDouble() > 512.0)
                return setError(err, QStringLiteral("brush.brushWidth must be a number in (0, 512]"));
        } else if (key == QStringLiteral("mode")) {
            if (!value.isString() || (value.toString() != QStringLiteral("PerCharacter")
                                      && value.toString() != QStringLiteral("PerStroke")))
                return setError(err, QStringLiteral("brush.mode must be PerCharacter or PerStroke"));
        } else if (key == QStringLiteral("fontSize") || key == QStringLiteral("progress")) {
            if (!isFinite(value))
                return setError(err, QStringLiteral("brush.%1 must be a finite number").arg(key));
        } else {
            return setError(err, QStringLiteral("unknown brush key: %1").arg(key));
        }
    }
    if (!object.contains(QStringLiteral("text")))
        return setError(err, QStringLiteral("brush.text is required"));
    object.remove(QStringLiteral("fontSize"));
    object.remove(QStringLiteral("progress"));
    BrushAnimation animation;
    animation.fromJson(object);
    *normalized = animation.toJson();
    return true;
}

// US-1911: get/set_clip_text3d / get/set_clip_brush の schema。registerWriteTools の
// スタックフレームを太らせないよう、入れ子の QJsonObject は free 関数で組む。
QJsonObject sidecarGetOutputSchema(const QString& key)
{
    return outputSchemaOf(QJsonObject{
        {key, QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}}},
        {QStringLiteral("present"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
    }, {key, QStringLiteral("present")});
}

QJsonObject sidecarSetOutputSchema(const QString& key)
{
    return outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("changed"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {key, QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}}},
        {QStringLiteral("present"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
    }, {QStringLiteral("ok"), QStringLiteral("changed"), key, QStringLiteral("present")});
}

QJsonObject sidecarSetInputSchema(const QJsonObject& clipProps, bool brush)
{
    if (!brush) {
        return schemaWithRequired(mergedProperties(clipProps, QJsonObject{
            {QStringLiteral("text3d"), QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}}}
        }), {QStringLiteral("clipIndex"), QStringLiteral("text3d")});
    }
    return schemaWithRequired(mergedProperties(clipProps, QJsonObject{
        {QStringLiteral("brush"), QJsonObject{
            {QStringLiteral("type"), QJsonArray{QStringLiteral("object"), QStringLiteral("null")}}}},
        {QStringLiteral("revealDurationSec"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("minimum"), 0.001}}}
    }), {QStringLiteral("clipIndex"), QStringLiteral("brush")});
}

// Wave 32: get_clip_puppet / set_clip_puppet input schema & validator.
QJsonObject puppetSetInputSchema(const QJsonObject& clipProps)
{
    return schemaWithRequired(mergedProperties(clipProps, QJsonObject{
        {QStringLiteral("puppet"), QJsonObject{
            {QStringLiteral("type"), QJsonArray{QStringLiteral("object"), QStringLiteral("null")}}}}
    }), {QStringLiteral("clipIndex"), QStringLiteral("puppet")});
}

bool parsePuppetArgument(const QJsonValue& raw,
                         puppet::PuppetRig* outRig,
                         bool* clear,
                         QString* err)
{
    *clear = false;
    *outRig = puppet::PuppetRig{};
    if (raw.isNull()) {
        *clear = true;
        return true;
    }
    if (!raw.isObject()) {
        return setError(err, QStringLiteral("puppet must be an object or null")), false;
    }
    const QJsonObject obj = raw.toObject();
    if (obj.isEmpty()) {
        *clear = true;
        return true;
    }
    if (!obj.contains(QStringLiteral("pins")) || !obj.value(QStringLiteral("pins")).isArray()) {
        return setError(err, QStringLiteral("puppet.pins must be an array")), false;
    }
    const QJsonArray pinsArr = obj.value(QStringLiteral("pins")).toArray();
    if (pinsArr.isEmpty()) {
        *clear = true;
        return true;
    }
    if (pinsArr.size() > 64) {
        return setError(err, QStringLiteral("puppet.pins must have at most 64 pins")), false;
    }
    static const QSet<QString> kValidTypes = {
        QStringLiteral("position"), QStringLiteral("bend"), QStringLiteral("advanced"),
        QStringLiteral("starch"), QStringLiteral("overlap")
    };
    for (int i = 0; i < pinsArr.size(); ++i) {
        if (!pinsArr[i].isObject())
            return setError(err, QStringLiteral("puppet.pins[%1] must be an object").arg(i)), false;
        const QJsonObject po = pinsArr[i].toObject();
        if (po.contains(QStringLiteral("type"))) {
            const QString t = po.value(QStringLiteral("type")).toString();
            if (!kValidTypes.contains(t))
                return setError(err, QStringLiteral("invalid puppet pin type: %1").arg(t)), false;
        }
        if (po.contains(QStringLiteral("dynamics")) && po.value(QStringLiteral("dynamics")).isObject()) {
            const QJsonObject dyn = po.value(QStringLiteral("dynamics")).toObject();
            for (const QString& ek : {QStringLiteral("exprX"), QStringLiteral("exprY"),
                                      QStringLiteral("exprRot"), QStringLiteral("exprScale")}) {
                const QString code = dyn.value(ek).toString().trimmed();
                if (!code.isEmpty()) {
                    const QString vErr = Expression::validate(code);
                    if (!vErr.isEmpty()) {
                        return setError(err, QStringLiteral("invalid %1 expression: %2").arg(ek, vErr)),
                               false;
                    }
                }
            }
        }
    }
    *outRig = puppet::PuppetRig::fromJson(obj);
    return true;
}

QJsonObject wiggleInputSchema()
{
    const auto number = [] {
        return QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}};
    };
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("properties"), QJsonObject{
            {QStringLiteral("positionFrequency"), number()},
            {QStringLiteral("positionAmplitude"), objectSchema(QJsonObject{
                {QStringLiteral("x"), number()}, {QStringLiteral("y"), number()}})},
            {QStringLiteral("rotationFrequency"), number()},
            {QStringLiteral("rotationAmplitudeDeg"), number()},
            {QStringLiteral("scaleFrequency"), number()},
            {QStringLiteral("scaleAmplitude"), number()},
            {QStringLiteral("seed"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                                                  {QStringLiteral("minimum"), 0}}},
            {QStringLiteral("octaves"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                                                     {QStringLiteral("minimum"), 0},
                                                     {QStringLiteral("description"),
                                                      QStringLiteral("any non-negative integer; the stored value is clamped to 1..6")}}},
            {QStringLiteral("enabled"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
        }},
        {QStringLiteral("additionalProperties"), false}
    };
}

QJsonObject wiggleOutputSchema()
{
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}};
}

QJsonObject expressionsOutputSchema()
{
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("additionalProperties"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
    };
}

bool detectMusicRemixBeats(const ClipInfo &clip, QVector<double> *beatTimes,
                           double *bpm, QString *err)
{
    if (beatTimes)
        beatTimes->clear();
    if (bpm)
        *bpm = 0.0;

    QVector<float> samples;
    int sampleRate = 0;
    if (!WaveformGenerator::decodeAudio(clip.filePath, samples, sampleRate)
        || samples.isEmpty() || sampleRate <= 0) {
        return setError(err, QStringLiteral("音声のデコードに失敗しました。"));
    }
    const double sourceOut = clip.outPoint > 0.0 ? clip.outPoint : clip.duration;
    const double totalSourceSec = static_cast<double>(samples.size()) / sampleRate;
    const double activeStart = qMax(0.0, clip.inPoint);
    const double activeEnd = qMin(sourceOut, totalSourceSec);
    if (activeEnd <= activeStart)
        return setError(err, QStringLiteral("クリップの有効な音声範囲がありません。"));

    const int sampleCount = static_cast<int>(samples.size());
    const int startSample = qBound(
        0, static_cast<int>(std::floor(activeStart * sampleRate)), sampleCount);
    const int endSample = qBound(
        startSample, static_cast<int>(std::ceil(activeEnd * sampleRate)), sampleCount);
    const beatdetect::Result detected = beatdetect::detectBeats(
        samples.mid(startSample, endSample - startSample),
        sampleRate, beatdetect::Config{});
    if (detected.beatTimesSec.size() < 2)
        return setError(err, QStringLiteral("ビートが 2 個未満のため適用できません。"));

    const double speed = clip.speed > 0.0 ? clip.speed : 1.0;
    const double clipDuration = clip.effectiveDuration();
    if (!std::isfinite(clipDuration) || clipDuration <= 0.0)
        return setError(err, QStringLiteral("対象クリップの尺が不正です"));
    QVector<double> localBeats;
    localBeats.reserve(detected.beatTimesSec.size());
    for (double beat : detected.beatTimesSec) {
        const double sourceLocal = activeStart + beat - clip.inPoint;
        if (sourceLocal >= -1.0e-6
            && sourceLocal <= clipDuration * speed + 1.0e-6) {
            localBeats.append(qBound(0.0, sourceLocal / speed, clipDuration));
        }
    }
    if (localBeats.size() < 2)
        return setError(err, QStringLiteral("ビート境界を作成できませんでした。"));
    if (beatTimes)
        *beatTimes = localBeats;
    if (bpm)
        *bpm = detected.bpm;
    return true;
}

bool analyzeDialogueClip(const ClipInfo &clip, const leveler::Config &config,
                         leveler::Analysis *analysis, QString *err)
{
    if (analysis)
        *analysis = {};
    QVector<float> samples;
    int sampleRate = 0;
    if (!WaveformGenerator::decodeAudio(clip.filePath, samples, sampleRate)
        || samples.isEmpty() || sampleRate <= 0) {
        return setError(err, QStringLiteral("音声のデコードに失敗しました。"));
    }

    const double sourceOut = clip.outPoint > 0.0 ? clip.outPoint : clip.duration;
    const double sourceDuration = static_cast<double>(samples.size()) / sampleRate;
    const double activeStart = qBound(0.0, clip.inPoint, sourceDuration);
    const double activeEnd = qBound(activeStart, sourceOut, sourceDuration);
    const int sampleCount = static_cast<int>(samples.size());
    const int firstSample = qBound(
        0, static_cast<int>(std::floor(activeStart * sampleRate)), sampleCount);
    const int lastSample = qBound(
        firstSample, static_cast<int>(std::ceil(activeEnd * sampleRate)),
        sampleCount);
    if (lastSample <= firstSample)
        return setError(err, QStringLiteral("クリップの有効な音声範囲がありません。"));

    QVector<float> activeSamples =
        samples.mid(firstSample, lastSample - firstSample);
    if (clip.reversed)
        std::reverse(activeSamples.begin(), activeSamples.end());
    leveler::Analysis computed = leveler::analyze(
        activeSamples, sampleRate, config);
    if (computed.envelope.isEmpty())
        return setError(err, QStringLiteral("音量エンベロープを生成できませんでした。"));

    const double speed = clip.speed > 0.0 ? clip.speed : 1.0;
    const double clipDuration = clip.effectiveDuration();
    for (AudioGainPoint &point : computed.envelope)
        point.time = qBound(0.0, point.time / speed, clipDuration);
    if (analysis)
        *analysis = computed;
    return true;
}

QJsonObject dynamicZoomRectSchema()
{
    QJsonObject schema = schemaWithRequired(QJsonObject{
        {QStringLiteral("cx"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("minimum"), 0.0},
            {QStringLiteral("maximum"), 1.0}
        }},
        {QStringLiteral("cy"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("minimum"), 0.0},
            {QStringLiteral("maximum"), 1.0}
        }},
        {QStringLiteral("w"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("exclusiveMinimum"), 0.0},
            {QStringLiteral("maximum"), 1.0}
        }},
        {QStringLiteral("h"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("description"),
             QStringLiteral("互換入力。値は無視され、可視領域はキャンバスのアスペクト比に固定される")}
        }}
    }, {QStringLiteral("cx"), QStringLiteral("cy"),
        QStringLiteral("w")});
    schema.insert(
        QStringLiteral("description"),
        QStringLiteral("正規化された枠。h は省略可能で、指定しても無視されキャンバス比に固定される"));
    return schema;
}

bool readDynamicZoomRect(const QJsonObject& args, const QString& name,
                         dynzoom::Rect *out, QString* err)
{
    const QJsonValue value = args.value(name);
    if (!value.isObject())
        return setError(err, QStringLiteral("%1 must be an object").arg(name));
    const QJsonObject object = value.toObject();
    if (!rejectUnknownArguments(
            object,
            {QStringLiteral("cx"), QStringLiteral("cy"),
             QStringLiteral("w"), QStringLiteral("h")}, err)) {
        return false;
    }

    dynzoom::Rect rect;
    if (!requiredFiniteNumber(object, QStringLiteral("cx"), &rect.cx, err)
        || !requiredFiniteNumber(object, QStringLiteral("cy"), &rect.cy, err)
        || !requiredFiniteNumber(object, QStringLiteral("w"), &rect.w, err)) {
        return false;
    }
    if (rect.cx < 0.0 || rect.cx > 1.0
        || rect.cy < 0.0 || rect.cy > 1.0) {
        return setError(err, QStringLiteral("%1 cx/cy must be in range [0, 1]")
                                 .arg(name));
    }
    if (rect.w <= 0.0 || rect.w > 1.0) {
        return setError(err, QStringLiteral("%1 w must be in range (0, 1]")
                                 .arg(name));
    }
    if (out)
        *out = rect;
    return true;
}

bool dynamicZoomPresetFrames(const QString& preset, dynzoom::Rect *start,
                             dynzoom::Rect *end)
{
    dynzoom::Rect first = dynzoom::presetRect(dynzoom::Preset::Full);
    dynzoom::Rect last = first;
    if (preset == QStringLiteral("zoomIn")) {
        last = dynzoom::presetRect(dynzoom::Preset::ZoomIn);
    } else if (preset == QStringLiteral("zoomOut")) {
        first = dynzoom::presetRect(dynzoom::Preset::ZoomOut);
    } else if (preset == QStringLiteral("panLeft")) {
        first = dynzoom::presetRect(dynzoom::Preset::PanRight);
        last = dynzoom::presetRect(dynzoom::Preset::PanLeft);
    } else if (preset == QStringLiteral("panRight")) {
        first = dynzoom::presetRect(dynzoom::Preset::PanLeft);
        last = dynzoom::presetRect(dynzoom::Preset::PanRight);
    } else if (preset == QStringLiteral("panUp")) {
        first = dynzoom::presetRect(dynzoom::Preset::PanDown);
        last = dynzoom::presetRect(dynzoom::Preset::PanUp);
    } else if (preset == QStringLiteral("panDown")) {
        first = dynzoom::presetRect(dynzoom::Preset::PanUp);
        last = dynzoom::presetRect(dynzoom::Preset::PanDown);
    } else {
        return false;
    }
    if (start)
        *start = first;
    if (end)
        *end = last;
    return true;
}

bool requiredString(const QJsonObject& args, const QString& name,
                    QString* out, QString* err)
{
    const QJsonValue value = args.value(name);
    if (!value.isString())
        return setError(err, QStringLiteral("%1 is required").arg(name));
    if (out)
        *out = value.toString();
    return true;
}

struct TrackTarget {
    TimelineTrack* track = nullptr;
    TrackKind kind = TrackKind::Video;
    QString kindName;
    int trackIndex = -1;
};

bool readTrackTarget(const QJsonObject& args, MainWindow* window,
                     Timeline* currentTimeline, TrackTarget* out, QString* err)
{
    QString kind;
    if (!requiredString(args, QStringLiteral("kind"), &kind, err))
        return false;
    if (kind != QStringLiteral("video") && kind != QStringLiteral("audio"))
        return setError(err, QStringLiteral("kind must be video or audio"));
    if (!args.contains(QStringLiteral("trackIndex")))
        return setError(err, QStringLiteral("trackIndex is required"));
    int trackIndex = -1;
    if (!nonNegativeInteger(args, QStringLiteral("trackIndex"), -1,
                            &trackIndex, err)) {
        return false;
    }
    if (!window || !currentTimeline)
        return setError(err, QStringLiteral("editor not available"));

    const TrackKind trackKind = kind == QStringLiteral("audio")
        ? TrackKind::Audio : TrackKind::Video;
    TimelineTrack* track = currentTimeline->trackAt(trackKind == TrackKind::Audio,
                                                    trackIndex);
    if (!track) {
        const int trackCount = trackKind == TrackKind::Audio
            ? currentTimeline->audioTrackCount()
            : currentTimeline->videoTrackCount();
        return setError(err, QStringLiteral("track index is out of range (%1 トラックは %2 本: 0..%3)")
                                 .arg(kind).arg(trackCount).arg(trackCount - 1));
    }
    if (out) {
        out->track = track;
        out->kind = trackKind;
        out->kindName = kind;
        out->trackIndex = trackIndex;
    }
    return true;
}

QString actionRiskToString(FavoritableActionRisk risk)
{
    switch (risk) {
    case FavoritableActionRisk::Safe:
        return QStringLiteral("safe");
    case FavoritableActionRisk::Blocking:
        return QStringLiteral("blocking");
    case FavoritableActionRisk::Quit:
        return QStringLiteral("quit");
    }
    return QStringLiteral("safe");
}

struct ClipOverlap {
    double leadInSec = 0.0;
    double trailOutSec = 0.0;
};

QJsonObject clipToJson(const ClipInfo& clip, int clipIndex, double startSec,
                       bool selected, const ClipOverlap& overlap)
{
    const double outPoint = clip.outPoint > 0.0 ? clip.outPoint : clip.duration;
    const double durationSec = clip.speed > 0.0 ? clip.effectiveDuration() : 0.0;
    QJsonArray effects;
    for (const auto &effect : clip.effects) {
        effects.append(QJsonObject{{QStringLiteral("type"), static_cast<int>(effect.type)},
            {QStringLiteral("enabled"), effect.enabled}, {QStringLiteral("param1"), effect.param1},
            {QStringLiteral("param2"), effect.param2}, {QStringLiteral("param3"), effect.param3},
            {QStringLiteral("keyColor"), effect.keyColor.name()},
            {QStringLiteral("startSec"), effect.startSec}, {QStringLiteral("endSec"), effect.endSec}});
    }
    QJsonObject result{
        {QStringLiteral("colorCorrection"), colorCorrectionToJson(clip.colorCorrection)},
        {QStringLiteral("lut"), lutToJson(clip)},
        {QStringLiteral("effects"), effects},
        {QStringLiteral("index"), clipIndex},
        {QStringLiteral("displayName"), clip.displayName},
        {QStringLiteral("filePath"), clip.filePath},
        {QStringLiteral("startSec"), startSec},
        {QStringLiteral("durationSec"), durationSec},
        {QStringLiteral("inPointSec"), clip.inPoint},
        {QStringLiteral("outPointSec"), outPoint},
        {QStringLiteral("speed"), clip.speed},
        {QStringLiteral("reversed"), clip.reversed},
        {QStringLiteral("autoOrient"), clip.autoOrientEnabled},
        {QStringLiteral("autoOrientToCamera"), clip.autoOrientToCamera},
        {QStringLiteral("volume"), clip.volume},
        {QStringLiteral("opacity"), clip.opacity},
        {QStringLiteral("enabled"), clip.visible},
        {QStringLiteral("label"), clipLabelToString(clip.label)},
        {QStringLiteral("linkGroup"), clip.linkGroup},
        {QStringLiteral("selected"), selected},
        {QStringLiteral("leadIn"), transitionToJson(clip.leadIn)},
        {QStringLiteral("trailOut"), transitionToJson(clip.trailOut)},
        {QStringLiteral("overlap"), QJsonObject{
            {QStringLiteral("leadInSec"), overlap.leadInSec},
            {QStringLiteral("trailOutSec"), overlap.trailOutSec}
        }},
        {QStringLiteral("textOverlayCount"), clip.textManager.count()}
    };
    // US-1815: the 3D world x/y appear only when non-zero.
    if (clip.layer3D.worldX != 0.0)
        result.insert(QStringLiteral("worldX"), clip.layer3D.worldX);
    if (clip.layer3D.worldY != 0.0)
        result.insert(QStringLiteral("worldY"), clip.layer3D.worldY);
    // US-1201: only a connected clip carries the two connection keys.
    if (!clip.anchorUid.isEmpty()) {
        result.insert(QStringLiteral("anchorUid"), clip.anchorUid);
        result.insert(QStringLiteral("anchorOffsetSec"), clip.anchorOffsetSec);
    }
    return result;
}

QJsonArray tracksToJson(const Timeline* timeline, TrackKind kind)
{
    const auto& tracks = kind == TrackKind::Video
        ? timeline->videoTracks() : timeline->audioTracks();
    // Use resolved playback bounds, including handle shortages and alignment.
    // Audio can emit several entries per clip (time remapping / sequences).
    QVector<QVector<OverlapInterval>> intervals;
    if (kind == TrackKind::Video) {
        intervals = timeline->videoOverlapIntervals();
    } else {
        intervals.resize(tracks.size());
        for (const PlaybackEntry& entry : timeline->computeAudioPlaybackSequence()) {
            if (entry.sourceTrack < 0 || entry.sourceTrack >= intervals.size())
                continue;
            OverlapInterval interval;
            interval.clipIdx = entry.sourceClipIndex;
            interval.timelineStart = entry.timelineStart;
            interval.timelineEnd = entry.timelineEnd;
            intervals[entry.sourceTrack].append(interval);
        }
    }
    QJsonArray result;
    for (int trackIndex = 0; trackIndex < tracks.size(); ++trackIndex) {
        QJsonArray clips;
        double cursorSec = 0.0;
        const TimelineTrack *trackObject = tracks.at(trackIndex);
        const QVector<ClipInfo> emptyTrack;
        const QVector<ClipInfo>& track = trackObject ? trackObject->clips() : emptyTrack;
        QVector<ClipOverlap> overlaps(track.size());
        if (trackIndex < intervals.size()) {
            QVector<QVector<OverlapInterval>> clipBounds(track.size());
            for (const auto& interval : intervals.at(trackIndex)) {
                if (interval.clipIdx >= 0 && interval.clipIdx < clipBounds.size())
                    clipBounds[interval.clipIdx].append(interval);
            }
            for (int clipIndex = 0; clipIndex + 1 < track.size(); ++clipIndex) {
                QVector<QPair<double, double>> intersections;
                for (const auto& a : clipBounds.at(clipIndex)) {
                    for (const auto& b : clipBounds.at(clipIndex + 1)) {
                        const double start = qMax(a.timelineStart, b.timelineStart);
                        const double end = qMin(a.timelineEnd, b.timelineEnd);
                        if (end > start) intersections.append(qMakePair(start, end));
                    }
                }
                std::sort(intersections.begin(), intersections.end());
                double duration = 0.0;
                double coveredEnd = -std::numeric_limits<double>::infinity();
                for (const auto& span : intersections) {
                    duration += qMax(0.0, span.second - qMax(span.first, coveredEnd));
                    coveredEnd = qMax(coveredEnd, span.second);
                }
                overlaps[clipIndex].trailOutSec = duration;
                overlaps[clipIndex + 1].leadInSec = duration;
            }
        }
        for (int clipIndex = 0; clipIndex < track.size(); ++clipIndex) {
            const ClipInfo& clip = track.at(clipIndex);
            // TimelineSequence::duration() and Timeline's placement logic both
            // treat leadInSec as a gap before the clip, then add effectiveDuration().
            // Therefore cursor + leadInSec is the absolute timeline start.
            cursorSec += clip.leadInSec;
            clips.append(clipToJson(clip, clipIndex, cursorSec,
                                    trackObject && trackObject->isClipSelected(clipIndex),
                                    overlaps.at(clipIndex)));
            cursorSec += clip.speed > 0.0 ? clip.effectiveDuration() : 0.0;
        }
        QJsonObject item = trackPropertiesToJson(trackObject, trackIndex);
        item.insert(QStringLiteral("clips"), clips);
        result.append(item);
    }
    return result;
}

} // namespace

McpEditorTools::McpEditorTools(MainWindow* window, McpToolRegistry* registry)
    : m_window(window)
    , m_registry(registry)
{
}

McpEditorTools::~McpEditorTools()
{
    // ハンドラのラムダは this を捕捉しているため、MainWindow が子の
    // RenderQueue を破棄する前に接続を外してダングリング参照を残さない。
    QObject::disconnect(m_exportProgressConnection);
    QObject::disconnect(m_exportCompletedConnection);
    m_observedRenderQueue = nullptr;
}

Timeline* McpEditorTools::timeline() const
{
    return m_window ? m_window->m_timeline : nullptr;
}

bool McpEditorTools::beginExclusiveWrite(const QString& toolName, QString* err)
{
    if (!m_activeWriteTool.isEmpty()) {
        return setError(err,
                        QStringLiteral("別の操作を実行中です (%1)。完了を待ってから再試行してください。")
                            .arg(m_activeWriteTool));
    }
    m_activeWriteTool = toolName;
    return true;
}

void McpEditorTools::endExclusiveWrite()
{
    m_activeWriteTool.clear();
}

namespace {

// export_video はライブの Timeline をレンダースレッドへ渡すので、レンダリング中に
// クリップ構成を変える変更系ツールは拒否する。選択・再生ヘッド・保存・字幕エディタ
// 側の一覧編集はタイムラインのクリップ配列を触らないので通す。
bool toolMutatesTimeline(const QString& toolName)
{
    static const QSet<QString> kNonMutating{
        QStringLiteral("export_video"), QStringLiteral("select_clip"),
        QStringLiteral("clear_selection"), QStringLiteral("set_playhead"),
        QStringLiteral("match_frame"),
        QStringLiteral("save_project"), QStringLiteral("set_track_locked"),
        QStringLiteral("set_project_option"),
        QStringLiteral("add_caption"),
        QStringLiteral("remove_caption"), QStringLiteral("clear_captions"),
        // Write files only (bpy script / Blender frames / cel PNG sequence).
        QStringLiteral("export_blender_camera_script"), QStringLiteral("render_cel_animation")
    };
    return !kNonMutating.contains(toolName);
}

} // namespace

ToolHandler McpEditorTools::guardedWrite(const QString& toolName, ToolHandler inner)
{
    return [this, toolName, inner](const QJsonObject& args, QString* err) -> QJsonObject {
        // Consume the outer guard's one dispatch before invoking any handler.
        // Reentrant writes from nested events still see batch_edit as busy.
        if (m_activeWriteTool == "batch_edit" && m_pendingBatchTool == toolName) {
            m_pendingBatchTool.clear();
            return inner(args, err);
        }
        if (!beginExclusiveWrite(toolName, err))
            return {};
        struct Reset {
            McpEditorTools* tools;
            ~Reset() { tools->endExclusiveWrite(); }
        } reset{this};
        RenderQueue* queue = m_window ? m_window->m_renderQueue : nullptr;
        if (queue && toolMutatesTimeline(toolName)) {
            for (const RenderJob& job : queue->jobs()) {
                if (job.status != RenderJobStatus::Rendering)
                    continue;
                return setError(err,
                                QStringLiteral("書き出し中 (jobId %1) はタイムラインを変更できません。get_export_status で done / failed になるのを待ってから再試行してください。")
                                    .arg(job.uuid)),
                       QJsonObject();
            }
        }
        return inner(args, err);
    };
}

void McpEditorTools::syncSelectionAfterEdit()
{
    Timeline* currentTimeline = timeline();
    if (!m_window || !currentTimeline)
        return;

    bool audioSelection = false;
    int selectedTrack = -1;
    int selectedClip = -1;
    bool invalidSelection = false;

    for (int trackIndex = 0;
         trackIndex < currentTimeline->videoTracks().size(); ++trackIndex) {
        TimelineTrack* track = currentTimeline->videoTracks().at(trackIndex);
        if (!track)
            continue;
        const int clipIndex = track->selectedClip();
        if (clipIndex < 0)
            continue;
        if (clipIndex >= track->clipCount()) {
            invalidSelection = true;
        } else if (selectedTrack < 0) {
            selectedTrack = trackIndex;
            selectedClip = clipIndex;
        }
    }

    for (int trackIndex = 0;
         trackIndex < currentTimeline->audioTracks().size(); ++trackIndex) {
        TimelineTrack* track = currentTimeline->audioTracks().at(trackIndex);
        if (!track)
            continue;
        const int clipIndex = track->selectedClip();
        if (clipIndex < 0)
            continue;
        if (clipIndex >= track->clipCount()) {
            invalidSelection = true;
        } else if (selectedTrack < 0) {
            audioSelection = true;
            selectedTrack = trackIndex;
            selectedClip = clipIndex;
        }
    }

    if (invalidSelection || selectedTrack < 0) {
        currentTimeline->clearSelection();
        m_window->m_selectedVideoTrackIndex = -1;
        m_window->m_selectedVideoClipIndexTracked = -1;
        if (m_window->m_player)
            m_window->m_player->setEditTargetByClip(-1, -1);
    } else {
        QString ignored;
        currentTimeline->selectClipByIndex(audioSelection, selectedTrack,
                                           selectedClip, &ignored);
        // select_clip と同じく、同値選択でシグナルが省略されても追跡値を揃える。
        m_window->m_selectedVideoTrackIndex = audioSelection ? -1 : selectedTrack;
        m_window->m_selectedVideoClipIndexTracked = selectedClip;
        if (m_window->m_player)
            m_window->m_player->setEditTargetByClip(
                audioSelection ? -1 : selectedTrack, selectedClip);
    }
    m_window->updateEditActions();
}

RenderQueue* McpEditorTools::ensureRenderQueue(QString* err)
{
    if (!m_window)
        return setError(err, QStringLiteral("editor not available")), nullptr;

    RenderQueue* queue = m_window->ensureRenderQueue();
    observeRenderQueue(queue);
    return queue;
}

void McpEditorTools::observeRenderQueue(RenderQueue* queue)
{
    if (!queue || !m_window || m_observedRenderQueue == queue)
        return;

    QObject::disconnect(m_exportProgressConnection);
    QObject::disconnect(m_exportCompletedConnection);
    m_observedRenderQueue = queue;

    // RenderQueue の進捗シグナルはワーカースレッドから届くことがあるため、
    // MainWindow を context にして GUI スレッドで MCP 用スナップショットを更新する。
    m_exportProgressConnection = QObject::connect(
        queue, &RenderQueue::jobProgressUuid, m_window,
        [this](const QString& jobId, int percent) {
            ExportJobObservation& observation = m_exportJobObservations[jobId];
            // 完了通知より遅れて届く進捗通知で、最終スナップショットを
            // 99% などへ巻き戻さない。
            if (observation.status == QStringLiteral("done")
                || observation.status == QStringLiteral("failed"))
                return;
            observation.status = QStringLiteral("running");
            observation.progress = qBound(0, percent, 100);
        });
    m_exportCompletedConnection = QObject::connect(
        queue, &RenderQueue::jobCompletedUuid, m_window,
        [this](const QString& jobId, bool success, const QString& error) {
            ExportJobObservation& observation = m_exportJobObservations[jobId];
            observation.status = success ? QStringLiteral("done")
                                         : QStringLiteral("failed");
            observation.progress = success ? 100 : qBound(0, observation.progress, 100);
            observation.error = error;
        });
}

QJsonObject McpEditorTools::exportStatus(const QString& jobId, QString* err)
{
    if (!m_window)
        return setError(err, QStringLiteral("editor not available")), QJsonObject();

    RenderQueue* queue = m_window->m_renderQueue;
    if (queue) {
        // status の照会でもシグナル監視を有効にする。MCP 以外から投入された
        // RenderQueue ジョブも、照会開始後は同じ進捗スナップショットで返す。
        observeRenderQueue(queue);

        for (const RenderJob& job : queue->jobs()) {
            if (job.uuid != jobId)
                continue;

            QString status;
            switch (job.status) {
            case RenderJobStatus::Pending:
                status = QStringLiteral("queued");
                break;
            case RenderJobStatus::Rendering:
                status = QStringLiteral("running");
                break;
            case RenderJobStatus::Completed:
                status = QStringLiteral("done");
                break;
            case RenderJobStatus::Failed:
            case RenderJobStatus::Cancelled:
                status = QStringLiteral("failed");
                break;
            }

            int progress = job.status == RenderJobStatus::Completed
                ? 100 : qBound(0, job.progressPercent, 100);
            const auto observation = m_exportJobObservations.constFind(jobId);
            if (observation != m_exportJobObservations.constEnd()) {
                if (status == QStringLiteral("running")
                    || status == QStringLiteral("queued")) {
                    progress = observation->progress;
                } else if (status == QStringLiteral("done")) {
                    progress = 100;
                }
            }

            QJsonObject result{
                {QStringLiteral("ok"), true},
                {QStringLiteral("jobId"), jobId},
                {QStringLiteral("status"), status},
                {QStringLiteral("progress"), progress}
            };
            if (!job.outputPath.isEmpty())
                result.insert(QStringLiteral("outputPath"), job.outputPath);
            if (status == QStringLiteral("failed")) {
                const QString jobError = !job.error.isEmpty()
                    ? job.error : job.errorMessage;
                if (!jobError.isEmpty())
                    result.insert(QStringLiteral("error"), jobError);
                else if (observation != m_exportJobObservations.constEnd()
                         && !observation->error.isEmpty())
                    result.insert(QStringLiteral("error"), observation->error);
                else
                    result.insert(QStringLiteral("error"),
                                  QStringLiteral("書き出しに失敗しました"));
            }
            return result;
        }
    }

    // RenderQueue の clearCompleted() などで完了ジョブ本体が片付けられても、
    // MCP が観測した最終スナップショットは McpEditorTools の存続中保持する。
    // したがって jobId の寿命は通常 MainWindow / プロセス終了までである。
    const auto observation = m_exportJobObservations.constFind(jobId);
    if (observation != m_exportJobObservations.constEnd()) {
        QJsonObject result{
            {QStringLiteral("ok"), true},
            {QStringLiteral("jobId"), jobId},
            {QStringLiteral("status"), observation->status},
            {QStringLiteral("progress"), qBound(0, observation->progress, 100)}
        };
        if (observation->status == QStringLiteral("failed")
            && !observation->error.isEmpty()) {
            result.insert(QStringLiteral("error"), observation->error);
        } else if (observation->status == QStringLiteral("failed")) {
            result.insert(QStringLiteral("error"),
                          QStringLiteral("書き出しに失敗しました"));
        }
        return result;
    }

    return setError(err, QStringLiteral("不明な jobId: %1").arg(jobId)), QJsonObject();
}

namespace {
const QStringList interpolationNames{
    "Linear", "EaseIn", "EaseOut", "EaseInOut", "Hold", "Bezier", "ElasticOut", "BounceOut", "BackOut"
};
const QJsonObject secondsField{{"type", "number"}, {"minimum", 0}};
const QJsonObject markerFields{
    {"timeSec", secondsField}, {"durationSec", secondsField}, {"label", stringField},
    {"color", QJsonObject{{"type", "string"}, {"pattern", "^#[0-9a-fA-F]{6}$"}}}, {"comment", stringField}
};

const QJsonObject markerInputs = mergedProperties(markerFields, {{"name", stringField}});

QJsonObject markerJson(const Marker &m)
{
    return {{"id", m.id}, {"timeSec", m.timelineUs / 1e6}, {"durationSec", m.durationUs / 1e6},
            {"label", m.label}, {"color", m.color.name()}, {"comment", m.note}};
}

bool markerTime(const QJsonObject &args, const QString &key, qint64 *us, QString *err)
{
    double seconds;
    if (!finiteNumberForMcp(args, key, &seconds, err)) return false;
    if (seconds < 0 || seconds * 1e6 >= double(std::numeric_limits<qint64>::max()))
        return setError(err, key + " out of range");
    *us = std::llround(seconds * 1e6);
    return true;
}

int pointAt(const KeyframeTrack &track, double time)
{
    for (int i = 0; i < track.count(); ++i)
        if (std::abs(track.keyframes().at(i).time - time) <= 1e-6) return i;
    return -1;
}

QJsonObject editKeyframe(KeyframeManager &manager, const QJsonObject &args, bool remove, QString *err)
{
    const QString property = args.value("property").toString();
    if (property.trimmed().isEmpty())
        return setError(err, "property must be a non-empty string"), QJsonObject{};
    double time = 0;
    if (!remove || args.contains("timeSec")) {
        if (!finiteNumberForMcp(args, "timeSec", &time, err)) return {};
        if (time < 0) return setError(err, "timeSec must be >= 0"), QJsonObject{};
    }
    auto *track = manager.track(property);
    if (remove) {
        if (args.contains("all") + args.contains("timeSec") + args.contains("keyframeIndex") != 1
            || (args.contains("all") && !args.value("all").toBool()))
            return setError(err, "Specify exactly one of keyframeIndex, timeSec or all=true"), QJsonObject{};
        if (!track || !track->hasKeyframes())
            return setError(err, "keyframe track not found"), QJsonObject{};
        int removed = track->count();
        if (!args.contains("all")) {
            int index;
            if (!nonNegativeInteger(args, "keyframeIndex", -1, &index, err)) return {};
            if (index < 0) index = pointAt(*track, time);
            if (index < 0 || index >= track->count())
                return setError(err, "keyframe not found"), QJsonObject{};
            track->removeKeyframe(index);
            removed = 1;
        }
        const int remaining = args.contains("all") ? 0 : track->count();
        if (!remaining) manager.removeTrack(property);
        return {{"ok", true}, {"property", property}, {"removedCount", removed}, {"remainingCount", remaining}};
    }

    double value;
    if (!finiteNumberForMcp(args, "value", &value, err)) return {};
    const auto name = args.contains("interpolation") ? args.value("interpolation").toString() : QStringLiteral("Linear");
    int mode = 0;
    while (mode < interpolationNames.size() && interpolationNames.at(mode).compare(name, Qt::CaseInsensitive))
        ++mode;
    if (mode == interpolationNames.size())
        return setError(err, "invalid interpolation"), QJsonObject{};
    if (!track) {
        manager.addTrack(KeyframeTrack(property));
        track = manager.track(property);
    }
    const int index = pointAt(*track, time);
    auto point = index < 0 ? KeyframePoint{} : track->keyframes().at(index);
    point.time = time;
    point.value = value;
    point.interpolation = static_cast<KeyframePoint::Interpolation>(mode);
    if (index < 0) track->insertKeyframePoint(point);
    else track->setKeyframePoint(index, point);
    return {{"ok", true}, {"property", property}, {"timeSec", time}, {"value", value},
            {"interpolation", interpolationNames.at(mode)}, {"keyframeCount", track->count()}};
}
} // namespace

void McpEditorTools::registerAnimationReads()
{
    const auto props = mergedProperties(clipSelectorProperties(), {{"property", stringField}});
    const auto point = allRequired({{"index", integerField}, {"timeSec", numberField},
                                    {"value", numberField}, {"interpolation", stringField}});
    const auto track = allRequired({{"property", stringField}, {"count", integerField}, {"keyframes", arrayField(point)}});
    m_registry->registerTool(withOutputSchema({
        "get_clip_keyframes", "List numeric keyframes in clip-local seconds, optionally filtered by property.",
        schemaWithRequired(props, {"clipIndex"}),
        [this, allowed = props.keys()](const QJsonObject &args, QString *err) -> QJsonObject {
            ClipTarget target;
            if (!rejectUnknownArguments(args, allowed, err)
                || !readClipTarget(args, m_window, timeline(), &target, err)) return {};
            const auto filter = args.value("property").toString();
            if (args.contains("property") && filter.trimmed().isEmpty())
                return setError(err, "property must be a non-empty string"), QJsonObject{};
            QJsonArray tracks;
            const auto &km = target.track->clips().at(target.clipIndex).keyframes;
            for (const auto &t : km.tracks()) {
                if (!filter.isEmpty() && filter != t.propertyName()) continue;
                QJsonArray points;
                for (const auto &p : t.keyframes())
                    points.append(QJsonObject{{"index", points.size()}, {"timeSec", p.time}, {"value", p.value},
                                              {"interpolation", interpolationNames.value(p.interpolation, "Linear")}});
                tracks.append(QJsonObject{{"property", t.propertyName()}, {"count", points.size()}, {"keyframes", points}});
            }
            return {{"ok", true}, {"trackCount", tracks.size()}, {"tracks", tracks}};
        }
    }, allRequired({{"ok", boolField}, {"trackCount", integerField}, {"tracks", arrayField(track)}})));

    m_registry->registerTool(withOutputSchema({
        "get_markers", "List timeline markers by start time (inclusive range in seconds).",
        objectSchema({{"startSec", secondsField}, {"endSec", secondsField}}),
        [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!timeline()) return setError(err, "editor not available"), QJsonObject{};
            qint64 start = 0, end = std::numeric_limits<qint64>::max();
            if (!rejectUnknownArguments(args, {"startSec", "endSec"}, err)
                || (args.contains("startSec") && !markerTime(args, "startSec", &start, err))
                || (args.contains("endSec") && !markerTime(args, "endSec", &end, err))) return {};
            if (start > end) return setError(err, "startSec exceeds endSec"), QJsonObject{};
            QJsonArray markers;
            for (const auto &m : timeline()->markersInRange(start, end)) markers.append(markerJson(m));
            return {{"ok", true}, {"count", markers.size()}, {"markers", markers}};
        }
    }, allRequired({{"ok", boolField}, {"count", integerField},
        {"markers", arrayField(allRequired(mergedProperties(markerFields, {{"id", integerField}})))}})));
}

void McpEditorTools::registerAnimationWrites()
{
    const auto clipProperties = clipSelectorProperties();
    for (bool remove : {false, true}) {
        const QString name = remove ? "remove_keyframe" : "set_keyframe";
        auto props = mergedProperties(clipProperties, {{"property", stringField}, {"timeSec", secondsField}});
        QStringList required{"clipIndex", "property"};
        QJsonObject output{{"ok", boolField}, {"property", stringField}};
        if (remove) {
            props.insert("keyframeIndex", QJsonObject{{"type", "integer"}, {"minimum", 0}});
            props.insert("all", boolField);
            output.insert("removedCount", integerField);
            output.insert("remainingCount", integerField);
        } else {
            props.insert("value", numberField);
            props.insert("interpolation", QJsonObject{{"type", "string"}, {"default", "Linear"},
                {"description", interpolationNames.join(", ") + " (case-insensitive)"}});
            required << "timeSec" << "value";
            output = mergedProperties(output, {{"timeSec", numberField}, {"value", numberField},
                                               {"interpolation", stringField}, {"keyframeCount", integerField}});
        }
        m_registry->registerTool(withOutputSchema({
            name, remove ? "Remove by zero-based keyframeIndex, clip-local timeSec or all=true."
                         : "Set a numeric keyframe at clip-local timeSec, replacing within 1 microsecond.",
            schemaWithRequired(props, required),
            guardedWrite(name, [this, remove, allowed = props.keys()](const QJsonObject &args, QString *err) -> QJsonObject {
                ClipTarget target;
                if (!rejectUnknownArguments(args, allowed, err)
                    || !readClipTarget(args, m_window, timeline(), &target, err)) return {};
                if (target.track->isLocked()) return setError(err, "track locked"), QJsonObject{};
                auto km = target.track->clips().at(target.clipIndex).keyframes;
                const auto result = editKeyframe(km, args, remove, err);
                if (result.isEmpty()) return {};
                if (!timeline()->setClipKeyframes(target.audio ? TrackKind::Audio : TrackKind::Video,
                                                  target.trackIndex, target.clipIndex, km))
                    return setError(err, "keyframe edit failed"), QJsonObject{};
                syncSelectionAfterEdit();
                return result;
            })
        }, allRequired(output)));
    }

    // Native marker CRUD has no history of its own. Share the outer transaction, if any.
    const auto markerEdit = [this](const QString &label, const std::function<bool()> &edit) {
        return activeWriteTool() == "batch_edit" ? edit() : timeline()->runAtomicEdit(label, edit);
    };
    m_registry->registerTool(withOutputSchema({
        "add_marker", "Add a point or duration marker in timeline seconds. label takes precedence over name.",
        schemaWithRequired(markerInputs, {"timeSec"}),
        guardedWrite("add_marker", [this, markerEdit](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!timeline()) return setError(err, "editor not available"), QJsonObject{};
            qint64 time, duration = 0;
            if (!rejectUnknownArguments(args, markerInputs.keys(), err)
                || !markerTime(args, "timeSec", &time, err)
                || (args.contains("durationSec") && !markerTime(args, "durationSec", &duration, err))) return {};
            for (const QString key : {"label", "name", "comment", "color"})
                if (args.contains(key) && !args.value(key).isString())
                    return setError(err, key + " must be a string"), QJsonObject{};
            const QString color = args.value("color").toString("#ff5050");
            if (color.size() != 7 || !color.startsWith('#') || !QColor(color).isValid())
                return setError(err, "color must be #RRGGBB"), QJsonObject{};
            Marker m;
            if (!markerEdit("Add marker", [&] {
                const auto label = args.value("label").toString(args.value("name").toString());
                const int id = timeline()->addMarker(time, label, QColor(color));
                m = timeline()->markerById(id);
                m.durationUs = duration;
                m.note = args.value("comment").toString();
                return timeline()->updateMarker(id, m);
            })) return setError(err, "marker edit failed"), QJsonObject{};
            return {{"ok", true}, {"marker", markerJson(m)}};
        })
    }, allRequired({{"ok", boolField}, {"marker", allRequired(mergedProperties(markerFields, {{"id", integerField}}))}})));

    m_registry->registerTool(withOutputSchema({
        "remove_marker", "Remove a timeline marker by id.", schemaWithRequired({{"id", integerField}}, {"id"}),
        guardedWrite("remove_marker", [this, markerEdit](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!timeline()) return setError(err, "editor not available"), QJsonObject{};
            int id;
            if (!rejectUnknownArguments(args, {"id"}, err) || !positiveInteger(args, "id", -1, &id, err)) return {};
            if (id < 1 || timeline()->markerById(id).id != id
                || !markerEdit("Remove marker", [&] { return timeline()->removeMarker(id); }))
                return setError(err, "marker id not found"), QJsonObject{};
            return {{"ok", true}, {"id", id}, {"remainingCount", timeline()->markers().size()}};
        })
    }, allRequired({{"ok", boolField}, {"id", integerField}, {"remainingCount", integerField}})));

    const QJsonObject object{{"type", "object"}};
    auto operations = arrayField(schemaWithRequired({{"tool", stringField}, {"arguments", object}}, {"tool", "arguments"}));
    operations.insert("minItems", 1);
    operations.insert("maxItems", 64);
    // Only synchronous tools whose effects are covered by TimelineState or marker deltas.
    // In particular, never dispatch run_command, file IO, project or history navigation.
    static const QStringList batchTools{
        "set_keyframe", "remove_keyframe", "add_marker", "remove_marker",
        "add_clip_effect", "update_clip_effect", "remove_clip_effect", "set_color_correction",
        "apply_lut", "set_clip_property", "set_clip_wiggle", "set_clip_expression",
        "set_clip_text3d", "set_clip_brush", "set_clip_camera_raw", "dynamic_zoom",
        "set_clip_enabled", "set_clip_label", "set_transition", "trim_clip", "split_clip",
        "delete_clip", "move_clip", "connect_clip", "disconnect_clip", "replace_clip",
        "ripple_delete_range", "blade_all_tracks", "ripple_insert_clip", "add_text_overlay",
        "add_track", "remove_track", "move_track", "set_track_property", "set_track_locked",
        "select_clip", "clear_selection", "set_playhead", "get_timeline", "get_clip_keyframes",
        "get_clip_effects", "get_markers", "list_effects", "set_audio_ducking", "get_audio_mix",
        "list_transitions", "list_export_presets", "get_color_pipeline_status"
    };
    m_registry->registerTool(withOutputSchema({
        "batch_edit", "Execute 1–64 operations as one undo step. dryRun checks the current timeline without simulating earlier edits. Warnings prefixed with 'unverified:' depend on earlier operations. Allowed tools: " + batchTools.join(", "),
        schemaWithRequired({{"operations", operations}, {"label", stringField},
                            {"dryRun", QJsonObject{{"type", "boolean"}, {"default", false}}}}, {"operations"}),
        guardedWrite("batch_edit", [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!timeline()) return setError(err, "editor not available"), QJsonObject{};
            if (!rejectUnknownArguments(args, {"operations", "label", "dryRun"}, err)) return {};
            if (args.contains("dryRun") && !args.value("dryRun").isBool())
                return setError(err, "dryRun must be boolean"), QJsonObject{};
            const auto ops = args.value("operations").toArray();
            if (ops.isEmpty() || ops.size() > 64)
                return setError(err, "operations must be an array of 1 to 64 items"), QJsonObject{};
            if (args.contains("label") && !args.value("label").isString())
                return setError(err, "label must be a string"), QJsonObject{};
            const auto failure = [err](int index, const QString &tool, const QString &reason) {
                return setError(err, QStringLiteral("operations[%1] (%2): %3").arg(index).arg(tool, reason));
            };
            for (int i = 0; i < ops.size(); ++i) {
                const auto op = ops.at(i).toObject();
                const auto tool = op.value("tool").toString();
                if (!m_registry->contains(tool) || !batchTools.contains(tool)) {
                    failure(i, tool, "unknown or disallowed tool");
                    return {};
                }
                if (op.size() != 2 || !op.value("arguments").isObject()) {
                    failure(i, tool, "expected tool and arguments object");
                    return {};
                }
            }
            if (args.value("dryRun").toBool()) {
                QHash<QString, QJsonObject> schemas;
                for (const auto entry : m_registry->listToolsJson()) {
                    const auto descriptor = entry.toObject();
                    schemas.insert(descriptor.value("name").toString(), descriptor.value("inputSchema").toObject());
                }
                QJsonArray warnings;
                QStringList errors;
                struct TrackDependencies {
                    bool structure = false;
                    bool autoTrackCreated = false;
                    QSet<int> locks;
                };
                TrackDependencies videoDependencies, audioDependencies;
                bool priorClipMutation = false;
                bool markerAdded = false;
                for (int i = 0; i < ops.size(); ++i) {
                    const auto op = ops.at(i).toObject();
                    const auto tool = op.value("tool").toString();
                    const auto values = op.value("arguments").toObject();
                    const auto prefix = QStringLiteral("operations[%1] (%2): ").arg(i).arg(tool);
                    QString reason;
                    if (!validateBatchValue(values, schemas.value(tool), "arguments", &reason)) {
                        errors << prefix + reason;
                        continue;
                    }
                    const auto warn = [&](const QString &message, bool dependsOnEarlier) {
                        if (dependsOnEarlier)
                            warnings.append(QStringLiteral("unverified: ") + message
                                            + QStringLiteral(" (depends on earlier operation)"));
                        else
                            warnings.append(message);
                    };
                    const auto checkTrack = [&](bool audio, int index, int clip, const QString &key) {
                        const auto &prior = audio ? audioDependencies : videoDependencies;
                        auto *track = timeline()->trackAt(audio, index);
                        const auto location = prefix + key + "=" + QString::number(index);
                        if (!track) {
                            warn(location + " track not found", prior.structure || prior.autoTrackCreated);
                            return;
                        }
                        if (track->isLocked() && tool != "set_track_locked")
                            warn(location + " track locked", prior.structure || prior.locks.contains(index));
                        if (clip != -1 && (clip < 0 || clip >= track->clipCount()))
                            warn(location + " clip not found: " + QString::number(clip),
                                 prior.structure || priorClipMutation);
                    };
                    const bool audio = values.value("kind") == "audio";
                    int track = 0, clip = -1;
                    if (values.contains("clipIndex") || values.contains("trackIndex")) {
                        if (!nonNegativeInteger(values, "trackIndex", 0, &track, &reason)
                            || !nonNegativeInteger(values, "clipIndex", -1, &clip, &reason))
                            errors << prefix + reason;
                        else
                            checkTrack(audio, track, clip, "trackIndex");
                    }
                    for (const QString key : {"newTrackIndex", "triggerTrack", "duckTrack"}) {
                        if (!values.contains(key)) continue;
                        int index = -1;
                        if (nonNegativeInteger(values, key, -1, &index, &reason))
                            checkTrack(key == "newTrackIndex" ? audio : true, index, -1, key);
                        else
                            errors << prefix + reason;
                    }
                    if (values.contains("anchorClipIndex")) {
                        int anchorTrack = 0, anchorClip = -1;
                        if (nonNegativeInteger(values, "anchorTrackIndex", 0, &anchorTrack, &reason)
                            && nonNegativeInteger(values, "anchorClipIndex", -1, &anchorClip, &reason))
                            checkTrack(false, anchorTrack, anchorClip, "anchorTrackIndex");
                        else
                            errors << prefix + reason;
                    }
                    if (tool == "remove_marker" && timeline()->markerById(values.value("id").toInt()).id < 0)
                        warn(prefix + "marker not found", markerAdded);
                    if (tool == "add_marker")
                        markerAdded = true;

                    // Linked moves can append partner tracks without shifting existing locks.
                    if (tool == "move_clip" || values.contains("newTrackIndex"))
                        (audio ? videoDependencies : audioDependencies).autoTrackCreated = true;

                    auto &dependencies = audio ? audioDependencies : videoDependencies;
                    if (tool == "add_track" || tool == "remove_track" || tool == "move_track")
                        dependencies.structure = true;
                    if (tool == "set_track_locked")
                        dependencies.locks.insert(track);
                    // Clip edits can also change indices of linked clips on other tracks.
                    if (tool == "split_clip" || tool == "delete_clip" || tool == "move_clip"
                        || tool == "ripple_delete_range" || tool == "blade_all_tracks"
                        || tool == "ripple_insert_clip" || tool == "add_text_overlay")
                        priorClipMutation = true;
                }
                if (!errors.isEmpty()) return setError(err, errors.join("\n")), QJsonObject{};
                return {{"ok", true}, {"executedCount", 0}, {"results", QJsonArray{}},
                        {"dryRun", true}, {"validatedCount", ops.size()}, {"warnings", warnings}};
            }
            QJsonArray results;
            const bool committed = timeline()->runAtomicEdit(args.value("label").toString("Batch edit"), [&] {
                for (int i = 0; i < ops.size(); ++i) {
                    const auto op = ops.at(i).toObject();
                    const auto tool = op.value("tool").toString();
                    bool found = false;
                    QString reason;
                    m_pendingBatchTool = tool;
                    const auto result = m_registry->callTool(tool, op.value("arguments").toObject(), &found, &reason);
                    m_pendingBatchTool.clear();
                    if (!found || !reason.isEmpty() || result.isEmpty() || result.value("ok") == false)
                        return failure(i, tool, reason.isEmpty() ? result.value("reason").toString("edit failed") : reason);
                    results.append(QJsonObject{{"index", i}, {"tool", tool}, {"result", result}});
                }
                return true;
            });
            syncSelectionAfterEdit();
            if (!committed) return {};
            return {{"ok", true}, {"executedCount", results.size()}, {"results", results}};
        })
    }, outputSchemaOf({{"ok", boolField}, {"executedCount", integerField},
        {"dryRun", boolField}, {"validatedCount", integerField}, {"warnings", arrayField(stringField)},
        {"results", arrayField(allRequired({{"index", integerField}, {"tool", stringField}, {"result", object}}))}},
        {"ok", "executedCount", "results"})));
}

namespace {
struct DuckingField {
    const char *name;
    double DuckingParams::*member;
    double minimum, maximum;
};

// Match the project ducking dialog, including the extended hold and knee controls.
constexpr DuckingField duckingFields[] = {
    {"thresholdDb", &DuckingParams::thresholdDb, -60, 0},
    {"reductionDb", &DuckingParams::targetReductionDb, -40, 0},
    {"attackMs", &DuckingParams::attackMs, 0, 5000},
    {"releaseMs", &DuckingParams::releaseMs, 1, 10000},
    {"holdMs", &DuckingParams::holdMs, 0, 1000},
    {"kneeDb", &DuckingParams::kneeDb, 0, 24}
};

QJsonObject duckingProperties(bool input)
{
    QJsonObject props{{"enabled", boolField}};
    for (const auto &field : duckingFields) {
        auto schema = numberField;
        if (input) {
            schema.insert("minimum", field.minimum);
            schema.insert("maximum", field.maximum);
        }
        props.insert(QString::fromLatin1(field.name), schema);
    }
    return props;
}
}

void McpEditorTools::registerAssetReads()
{
    using namespace asset_search;
    using Library = vfxfootage::VfxFootageLibrary;
    const QJsonObject object{{"type", "object"}};
    const QJsonObject limit{{"type", "integer"}, {"minimum", 1}, {"maximum", 100}};
    const auto listSchema = allRequired({{"ok", boolField}, {"count", integerField},
                                       {"results", arrayField(object)}});
    const auto result = [](const QJsonArray &items) -> QJsonObject {
        return {{"ok", true}, {"count", items.size()}, {"results", items}};
    };
    const auto roots = [this] {
        auto paths = AssetSearchSettings::load().allowedLocalDirs;
        paths << Library::defaultDirectory();
        if (m_window) {
            if (!m_window->m_projectFilePath.isEmpty()) {
                const auto base = QFileInfo(QFileInfo(m_window->m_projectFilePath).absolutePath()).canonicalFilePath();
                const auto home = QDir(QDir::homePath()).canonicalPath();
                const QDir projectDir(base);
                QDir parent(projectDir);
                const QFileInfo downloads(projectDir.filePath("_downloaded_assets"));
                if (!base.isEmpty() && !projectDir.isRoot() && parent.cdUp() && !parent.isRoot()
                    && base.compare(home, Qt::CaseInsensitive) != 0
                    && parent.absolutePath().compare(home, Qt::CaseInsensitive) != 0
                    && downloads.isDir() && !downloads.isSymLink() && !downloads.isJunction()
                    && downloads.canonicalFilePath() == downloads.absoluteFilePath()) {
                    paths << downloads.absoluteFilePath();
                }
            }
            for (const auto &asset : m_window->m_mediaPool.assets())
                if (QFileInfo(asset.filePath).isFile()) paths << asset.filePath;
        }
        return paths;
    };
    // validateBatchValue includes rejectUnknownArguments on closed object schemas.
    const auto read = [this](const QString &name, const QString &description, const QJsonObject &input,
                             const QJsonObject &output, ToolHandler handler, bool local = true) {
        m_registry->registerTool(withOutputSchema({name, description, input,
            [=](const QJsonObject &args, QString *err) -> QJsonObject {
                if (!validateBatchValue(args, input, name, err)) return {};
                if (local && !AssetSearchSettings::load().enableLocalSearch)
                    return setError(err, "Local asset search disabled"), QJsonObject{};
                return handler(args, err);
            }
        }, output));
    };
    read("get_asset_search_settings", "素材検索の許可範囲と API キー設定の有無を確認する。",
        objectSchema(), allRequired({{"ok", boolField}, {"enableLocalSearch", boolField},
            {"enableExternalSearch", boolField}, {"allowPaidProviders", boolField},
            {"allowAutoDownload", boolField}, {"allowedLocalDirs", arrayField(stringField)}, {"providers", object}}),
        [](const QJsonObject &, QString *) {
            auto info = AssetSearchSettings::load().toSafeJson();
            info["ok"] = true;
            return info;
        }, false);

    read("search_media_pool", "登録素材を名前・タグ・評価・使用状況で検索する。",
        objectSchema({{"query", stringField}, {"type", stringField}, {"limit", limit},
            {"minStars", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 5}}},
            {"favoritesOnly", boolField}, {"unusedOnly", boolField}}), listSchema,
        [this, result](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!m_window || !timeline()) return setError(err, "Editor unavailable"), QJsonObject{};
            QSet<QString> used;
            if (args["unusedOnly"].toBool()) {
                const auto collect = [&](const auto &tracks) {
                    for (auto *track : tracks)
                        if (track) for (const auto &clip : track->clips()) used.insert(clip.filePath);
                };
                collect(timeline()->videoTracks());
                collect(timeline()->audioTracks());
            }
            QJsonArray items;
            for (const auto &a : m_window->m_mediaPool.search(args["query"].toString())) {
                const bool favorite = a.flag == mediapool::AssetFlag::Favorite;
                const auto type = mediapool::mediaTypeToString(a.type);
                if (used.contains(a.filePath) || (args["favoritesOnly"].toBool() && !favorite)
                    || a.stars < args["minStars"].toInt()
                    || (!args["type"].toString().isEmpty() && args["type"] != "all" && args["type"] != type)) continue;
                items.append(QJsonObject{{"id", a.id}, {"filePath", a.filePath}, {"name", a.displayName},
                    {"type", type}, {"stars", a.stars}, {"favorite", favorite}, {"tags", QJsonArray::fromStringList(a.tags)},
                    {"durationSec", a.durationMs / 1000.0}, {"width", a.width}, {"height", a.height}});
                if (items.size() >= args["limit"].toInt(30)) break;
            }
            return result(items);
        });

    const auto catalog = objectSchema({{"query", stringField}, {"category", stringField}});
    read("list_vfx_footage", "VFX 素材をカテゴリ・名前・タグで検索する。", catalog, listSchema,
        [result](const QJsonObject &args, QString *) {
            QJsonArray items;
            const auto root = Library::defaultDirectory();
            for (const auto &fi : QDir(root).entryInfoList(QDir::Files | QDir::NoSymLinks)) {
                if (!Library::isSupportedVideoFile(fi.fileName())
                    || !isPathWithinAllowedRoots(fi.absoluteFilePath(), {root})) continue;
                const auto category = Library::inferCategory(fi.fileName());
                const auto tags = Library::inferTags(fi.fileName(), category);
                if ((!args["category"].toString().isEmpty() && args["category"] != category)
                    || !(fi.fileName() + " " + tags.join(" ")).contains(args["query"].toString(), Qt::CaseInsensitive)) continue;
                items.append(QJsonObject{{"name", fi.completeBaseName()}, {"filePath", fi.canonicalFilePath()},
                    {"category", category}, {"tags", QJsonArray::fromStringList(tags)}});
            }
            return result(items);
        });
    read("list_motion_templates", "組み込みモーションテンプレートを検索する。", catalog,
        allRequired({{"ok", boolField}, {"count", integerField}, {"results", arrayField(object)},
                     {"templates", arrayField(object)}}),
        [result](const QJsonObject &args, QString *) {
            QJsonArray items;
            for (const auto &p : mogrtpack::builtinPresets()) {
                if ((!args["category"].toString().isEmpty() && args["category"] != p.category)
                    || !(p.id + " " + p.displayName).contains(args["query"].toString(), Qt::CaseInsensitive)) continue;
                items.append(QJsonObject{{"id", p.id}, {"name", p.displayName}, {"category", p.category},
                    {"displayName", p.displayName}, {"defaultDurationSec", p.defaultDurationSec}, {"filePath", "motion:" + p.id}});
            }
            auto out = result(items);
            out["templates"] = items;
            return out;
        }, false);

    const QJsonObject mediaType{{"type", "string"}, {"enum", QJsonArray{"any", "video", "audio", "image"}}};
    const QJsonObject search{{"query", stringField}, {"mediaType", mediaType}, {"maxResults", limit}};
    read("search_local_assets", "登録ファイルと許可フォルダを横断検索。mediaType は any/video/audio/image。",
        objectSchema(search), allRequired({{"ok", boolField}, {"results", arrayField(object)},
            {"count", integerField}, {"truncated", boolField}}),
        [roots, result](const QJsonObject &args, QString *) {
            bool truncated = false;
            QJsonArray items;
            for (const auto &h : searchLocalDirectories(roots(), args["query"].toString(),
                    args["mediaType"].toString(), args["maxResults"].toInt(30), &truncated)) {
                items.append(QJsonObject{{"filePath", h.filePath}, {"fileName", h.fileName},
                    {"folderName", h.folderName}, {"mediaType", h.mediaType}, {"modifiedIso", h.modifiedIso},
                    {"fileSizeBytes", h.fileSizeBytes}, {"width", h.width}, {"height", h.height}});
            }
            auto out = result(items);
            out["truncated"] = truncated;
            return out;
        });

    const auto preview = schemaWithRequired({{"filePath", stringField}, {"maxWidth",
        QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 1280}}}}, {"filePath"});
    m_registry->registerTool(withOutputSchema({
        "preview_local_asset", "許可済み画像・動画・音声波形・motion:ID の縮小 PNG を返す。",
        preview, {}, [roots, preview](const QJsonObject &args, QString *err, QJsonArray *content) -> QJsonObject {
            if (!validateBatchValue(args, preview, "preview_local_asset", err)) return {};
            if (!content || !AssetSearchSettings::load().enableLocalSearch)
                return setError(err, "Local preview disabled or unavailable"), QJsonObject{};
            auto path = args["filePath"].toString();
            const int width = args["maxWidth"].toInt(480);
            double duration = 0;
            QImage image;
            if (path.startsWith("motion:")) {
                const auto preset = mogrtpack::findPreset(path.mid(7));
                if (preset.id.isEmpty()) return setError(err, "Unknown template"), QJsonObject{};
                mogrtpack::MotionTemplateParams params;
                params.templateId = preset.id;
                params.title = preset.defaultTitle;
                params.subtitle = preset.defaultSubtitle;
                params.accentColor = preset.accentColor;
                duration = preset.defaultDurationSec;
                image = mogrtpack::renderTemplateFrame(params, QSize(960, 540), 0.5);
            } else {
                path = allowedCanonicalPath(path, roots());
                if (path.isEmpty()) return setError(err, "Path outside allowed roots"), QJsonObject{};
                const auto kind = localMediaType(path);
                if (!QFileInfo(path).isFile() || kind.isEmpty())
                    return setError(err, "Invalid asset"), QJsonObject{};
                if (Library::isSupportedVideoFile(path)) {
                    image = Library::representativeFrame(path, &duration);
                } else if (kind == "video") {
                    image = libavcore::grabFrameAt(path, 0.0, QSize(width, 1280));
                } else if (kind == "audio") {
                    const auto wave = WaveformGenerator::generate(path, 20);
                    if (wave.isEmpty()) return setError(err, "No audio waveform"), QJsonObject{};
                    duration = wave.duration;
                    image = QImage(width, 120, QImage::Format_RGB32);
                    image.fill(QColor(24, 29, 36));
                    QPainter painter(&image);
                    painter.setPen(QColor(105, 212, 205));
                    for (int x = 0; x < width; ++x) {
                        const auto n = wave.peaks.size();
                        const auto begin = x * n / width;
                        const auto end = qMax(begin + 1, (x + 1) * n / width);
                        float peak = 0;
                        for (auto i = begin; i < end; ++i) peak = qMax(peak, wave.peaks.at(i));
                        const int y = qRound(peak * 56);
                        painter.drawLine(x, 60 - y, x, 60 + y);
                    }
                } else {
                    QImageReader reader(path);
                    if (reader.size().width() > width) reader.setScaledSize(reader.size().scaled(width, 1280, Qt::KeepAspectRatio));
                    image = reader.read();
                }
            }
            if (image.isNull()) return setError(err, "No preview available"), QJsonObject{};
            if (image.width() > width || image.height() > 1280)
                image = image.scaled(width, 1280, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            return pngResponse(image, content, err, {{"filePath", path}, {"durationSec", duration}});
        }
    }, allRequired({{"ok", boolField}, {"width", integerField}, {"height", integerField},
        {"byteSize", integerField}, {"base64Bytes", integerField}, {"filePath", stringField}, {"durationSec", numberField}})));

    const auto candidate = allRequired({{"candidateId", stringField}, {"downloadable", boolField},
        {"id", stringField}, {"provider", stringField}, {"tier", stringField}, {"mediaType", mediaType},
        {"title", stringField}, {"author", stringField}, {"license", stringField},
        {"sourceUrl", stringField}, {"previewUrl", stringField}, {"attributionRequired", boolField},
        {"durationSec", numberField}, {"width", integerField}, {"height", integerField}});
    read("search_external_assets", "外部ストック候補を検索。tier=free/paid/all。downloadable=true の候補は candidateId で取得できる。",
        schemaWithRequired(mergedProperties(search, {{"tier", stringField}, {"provider", stringField}}), {"query"}),
        allRequired({{"ok", boolField}, {"results", arrayField(candidate)}, {"count", integerField},
                     {"skippedProviders", arrayField(stringField)}, {"warnings", arrayField(stringField)}}),
        [this, result](const QJsonObject &args, QString *err) -> QJsonObject {
            QStringList skipped, warnings;
            const auto hits = searchExternalProviders(AssetSearchSettings::load(), args["query"].toString(),
                args["mediaType"].toString(), args["tier"].toString(), args["provider"].toString(),
                args["maxResults"].toInt(20), &skipped, &warnings, err, m_assetSearchEndpointsForTest);
            if (err && !err->isEmpty()) return {};
            QJsonArray items;
            constexpr int maxCachedCandidates = 256;
            for (const auto &h : hits) {
                if (m_assetCandidateOrder.size() == maxCachedCandidates)
                    m_assetCandidates.remove(m_assetCandidateOrder.dequeue());
                const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                m_assetCandidates.insert(id, h);
                m_assetCandidateOrder.enqueue(id);
                items.append(QJsonObject{{"candidateId", id}, {"downloadable", !h.downloadUrl.isEmpty()},
                    {"id", h.id}, {"provider", h.provider}, {"tier", h.tier},
                    {"mediaType", h.mediaType}, {"title", h.title}, {"author", h.author}, {"license", h.license},
                    {"sourceUrl", h.sourceUrl}, {"previewUrl", h.previewUrl},
                    {"attributionRequired", h.attributionRequired}, {"durationSec", h.durationSec},
                    {"width", h.width}, {"height", h.height}});
            }
            auto out = result(items);
            out["skippedProviders"] = QJsonArray::fromStringList(skipped);
            out["warnings"] = QJsonArray::fromStringList(warnings);
            return out;
        }, false);
}

void McpEditorTools::registerAssetWrite()
{
    using namespace asset_search;
    const auto input = schemaWithRequired({{"candidateId", stringField}, {"approvedByUser", boolField},
        {"importToTimeline", boolField}}, {"candidateId"});
    m_registry->registerTool(withOutputSchema({
        "download_external_asset",
        "検索で発行された candidateId を指定。自動取得無効時は候補提示後に approvedByUser=true で確認画面を開く。保存済みプロジェクトが必要。",
        input, guardedWrite("download_external_asset",
        [this, input](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!validateBatchValue(args, input, "download_external_asset", err)) return {};
            if (!m_window || !timeline()) return setError(err, "Editor unavailable"), QJsonObject{};
            const auto it = m_assetCandidates.constFind(args["candidateId"].toString());
            if (it == m_assetCandidates.cend()) return setError(err, "Unknown asset candidateId"), QJsonObject{};
            const auto h = it.value(); // A nested event loop can run searches and evict entries.
            if (h.downloadUrl.isEmpty()) return setError(err, "Asset candidate is not downloadable"), QJsonObject{};
            const auto project = m_window->m_projectFilePath;
            const auto base = project.isEmpty() ? QString() : QFileInfo(project).absolutePath();
            const auto settings = AssetSearchSettings::load();
            const bool place = args["importToTimeline"].toBool();
            auto r = downloadExternalAsset(settings, h, base, false, m_allowLoopbackForTest);
            if (r.needsApproval && args["approvedByUser"].toBool()) {
                QMessageBox approval(QMessageBox::Question, "外部素材の取得",
                    place ? "ダウンロードしてタイムラインに配置しますか？" : "ダウンロードしますか？",
                    QMessageBox::Yes | QMessageBox::No, m_window);
                approval.setTextFormat(Qt::PlainText);
                approval.setInformativeText(QStringList{QUrl(h.downloadUrl).host(), h.provider,
                    h.title.simplified().left(160), h.author.simplified().left(160),
                    h.license.simplified().left(160)}.join("\n"));
                approval.setDefaultButton(QMessageBox::No);
                if (approval.exec() != QMessageBox::Yes)
                    return {{"ok", false}, {"needsApproval", false}, {"reason", "User declined the download"}};
                if (project != m_window->m_projectFilePath)
                    return setError(err, "Project changed"), QJsonObject{};
                r = downloadExternalAsset(AssetSearchSettings::load(), h, base, true, m_allowLoopbackForTest);
            }
            if (r.needsApproval) return {{"ok", false}, {"needsApproval", true}};
            if (!r.ok) return setError(err, r.error), QJsonObject{};
            QJsonObject response{{"ok", true}, {"needsApproval", false}, {"savedPath", r.savedPath},
                {"creditsJsonPath", r.creditsJsonPath}, {"creditsTextPath", r.creditsTextPath}, {"imported", false}};
            if (place) {
                QString failure;
                Timeline::MediaImportResult added;
                if (project != m_window->m_projectFilePath || !timeline()
                    || !timeline()->importMedia(r.savedPath, 0, -1, &added, &failure, Timeline::ImportMediaKind::Auto)) {
                    response["ok"] = false;
                    response["importError"] = failure.isEmpty() ? QString("Project changed") : failure;
                    return response;
                }
                m_window->hideWelcomeScreen();
                m_window->updateStatusInfo();
                m_window->updateEditActions();
                response["imported"] = true;
            }
            return response;
        })
    }, outputSchemaOf({{"ok", boolField}, {"needsApproval", boolField}, {"savedPath", stringField},
        {"creditsJsonPath", stringField}, {"creditsTextPath", stringField}, {"imported", boolField},
        {"importError", stringField}, {"reason", stringField}}, {"ok", "needsApproval"})));
}

void McpEditorTools::registerCatalogAndPipelineReads()
{
    const auto style = allRequired({{"id", stringField}, {"name", stringField}, {"tagline", stringField},
        {"cuttingGuide", stringField}, {"colorGuide", stringField}, {"transitionGuide", stringField},
        {"audioGuide", stringField}, {"avoidGuide", stringField}, {"recommendedTools", arrayField(stringField)}});
    m_registry->registerTool(withOutputSchema({
        "list_edit_styles", "おまかせ編集の標準・カスタムスタイル、編集方針、推奨ツールを返す。", objectSchema(),
        [](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {}, err)) return {};
            const auto styles = ai_edit::editStylePresetsToJson();
            return {{"ok", true}, {"styles", styles}, {"count", styles.size()}};
        }
    }, allRequired({{"ok", boolField}, {"styles", arrayField(style)}, {"count", integerField}})));

    const auto transition = allRequired({{"name", stringField}, {"gpuAccelerated", boolField},
        {"supportsFeatherBorder", boolField}, {"defaultDurationSec", numberField}});
    m_registry->registerTool(withOutputSchema({
        "list_transitions", "set_transition の映像用識別子、GPU 対応、境界調整と既定秒数を返す。", objectSchema(),
        [](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {}, err)) return {};
            QJsonArray items;
            int gpuCount = 0;
            const auto &names = transitionTypeNames();
            for (int i = 1; i < names.size(); ++i) {
                const auto type = static_cast<TransitionType>(i);
                const bool gpu = gpupipe::supportsGpuTransition(type);
                if (gpu) ++gpuCount;
                items.append(QJsonObject{{"name", names.at(i)}, {"gpuAccelerated", gpu},
                    {"supportsFeatherBorder", supportsEdgeParams(type)}, {"defaultDurationSec", Transition{}.duration}});
            }
            return {{"ok", true}, {"count", items.size()}, {"gpuCount", gpuCount}, {"transitions", items}};
        }
    }, allRequired({{"ok", boolField}, {"count", integerField}, {"gpuCount", integerField},
                    {"transitions", arrayField(transition)}})));

    const auto preset = allRequired({{"name", stringField}, {"videoCodec", stringField},
        {"audioCodec", stringField}, {"container", stringField}, {"videoBitrateKbps", integerField},
        {"audioBitrateKbps", integerField}, {"maxFileSizeMB", integerField}, {"hdr10", boolField},
        {"proresProfile", integerField}});
    m_registry->registerTool(withOutputSchema({
        "list_export_presets", "書き出しダイアログの組み込みプリセットを返す。解像度と fps は別設定。", objectSchema(),
        [](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {}, err)) return {};
            QJsonArray items;
            for (const auto &p : ExportDialog::presets())
                items.append(QJsonObject{{"name", p.name}, {"videoCodec", p.videoCodec},
                    {"audioCodec", p.audioCodec}, {"container", p.container}, {"videoBitrateKbps", p.videoBitrate},
                    {"audioBitrateKbps", p.audioBitrate}, {"maxFileSizeMB", p.maxFileSizeMB},
                    {"hdr10", p.hdr10}, {"proresProfile", p.proresProfile}});
            return {{"ok", true}, {"count", items.size()}, {"presets", items}};
        }
    }, allRequired({{"ok", boolField}, {"count", integerField}, {"presets", arrayField(preset)}})));

    auto track = trackPropertiesSchema();
    track.remove("index");
    track.insert("trackIndex", integerField);
    track.insert("volume", numberField);
    track.insert("pan", numberField);
    m_registry->registerTool(withOutputSchema({
        "get_audio_mix", "音声トラックの状態、線形ゲイン、パンとプロジェクトのダッキング設定を返す。", objectSchema(),
        [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {}, err)) return {};
            const auto *tl = timeline();
            if (!tl) return setError(err, "editor not available"), QJsonObject{};
            const auto *mixer = tl->audioMixer();
            QJsonArray tracks;
            for (int i = 0; i < tl->audioTrackCount(); ++i) {
                auto item = trackPropertiesToJson(tl->audioTracks().at(i), i);
                item.insert("trackIndex", item.take("index"));
                item.insert("volume", mixer ? mixer->trackGain(i) : 1.0);
                item.insert("pan", mixer ? mixer->trackPan(i) : 0.0);
                tracks.append(item);
            }
            return {{"ok", true}, {"count", tracks.size()}, {"tracks", tracks}, {"ducking", m_window->duckingSettings()}};
        }
    }, allRequired({{"ok", boolField}, {"count", integerField}, {"tracks", arrayField(allRequired(track))},
                    {"ducking", allRequired(duckingProperties(false))}})));

    const auto acesSchema = allRequired({{"enabled", boolField}, {"input", stringField},
        {"working", stringField}, {"output", stringField}});
    const auto hdrSchema = allRequired({{"mode", stringField}, {"masterDisplayLuminanceMin", numberField},
        {"masterDisplayLuminanceMax", numberField}, {"maxCll", integerField}, {"maxFall", integerField},
        {"previewToneMap", stringField}});
    m_registry->registerTool(withOutputSchema({
        "get_color_pipeline_status", "ACES、HDR 出力設定と GPU シェーダー・合成プレビューの有効状態を返す。", objectSchema(),
        [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {}, err)) return {};
            if (!m_window || !m_window->m_player) return setError(err, "player not available"), QJsonObject{};
            auto *player = m_window->m_player;
            const auto &h = m_window->m_hdrSettings;
            const QJsonObject hdr{{"mode", h.mode}, {"masterDisplayLuminanceMin", h.masterDisplayLuminanceMin},
                {"masterDisplayLuminanceMax", h.masterDisplayLuminanceMax}, {"maxCll", h.maxCll},
                {"maxFall", h.maxFall}, {"previewToneMap", h.previewToneMap}};
            return {{"ok", true}, {"aces", aces::pipelineToJson(m_window->m_acesPipeline)}, {"hdr", hdr},
                {"gpuShaderPipelineEnabled", gpupipe::gpuShaderPipeEnabled() && !gpupipe::isGpuCircuitBroken()},
                {"gpuCompositeEnabled", player->gpuCompositeEnabled()},
                {"hdr16LiveCompositeEnabled", player->hdr16LiveCompositeEnabled()}};
        }
    }, allRequired({{"ok", boolField}, {"aces", acesSchema}, {"hdr", hdrSchema},
        {"gpuShaderPipelineEnabled", boolField}, {"gpuCompositeEnabled", boolField},
        {"hdr16LiveCompositeEnabled", boolField}})));
}

void McpEditorTools::registerDuckingWrite()
{
    auto props = duckingProperties(true);
    const QJsonObject index{{"type", "integer"}, {"minimum", 0}};
    props.insert("triggerTrack", index);
    props.insert("duckTrack", index);
    m_registry->registerTool(withOutputSchema({
        "set_audio_ducking", "プロジェクト設定を部分更新。enabled=true と音声トラック番号（0始まり）triggerTrack、duckTrack を指定すると、声に合わせて BGM の音量に一度適用。無効化しても適用済みの音量は残る。取り消しは undo。",
        objectSchema(props),
        guardedWrite("set_audio_ducking", [this, allowed = props.keys()](const QJsonObject &args, QString *err) -> QJsonObject {
            auto *tl = timeline();
            if (!tl) return setError(err, "editor not available"), QJsonObject{};
            if (!rejectUnknownArguments(args, allowed, err)) return {};
            if (args.isEmpty()) return setError(err, "Specify at least one setting"), QJsonObject{};
            if (args.contains("enabled") && !args.value("enabled").isBool())
                return setError(err, "enabled must be boolean"), QJsonObject{};
            const bool enabled = args.value("enabled").toBool(m_window->m_duckingEnabled);
            auto params = m_window->m_duckingParams;
            for (const auto &field : duckingFields) {
                const auto key = QString::fromLatin1(field.name);
                if (!args.contains(key)) continue;
                double &value = params.*field.member;
                if (!requiredFiniteNumber(args, key, &value, err)) return {};
                if (value < field.minimum || value > field.maximum)
                    return setError(err, QString("%1 must be in [%2, %3]").arg(key).arg(field.minimum).arg(field.maximum)), QJsonObject{};
            }
            const bool apply = args.contains("triggerTrack") || args.contains("duckTrack");
            if (apply) {
                int voice, bgm;
                if (!nonNegativeInteger(args, "triggerTrack", -1, &voice, err)
                    || !nonNegativeInteger(args, "duckTrack", -1, &bgm, err)) return {};
                if (!enabled || voice < 0 || bgm < 0 || voice == bgm
                    || voice >= tl->audioTrackCount() || bgm >= tl->audioTrackCount())
                    return setError(err, "Enable ducking and specify two distinct existing audio tracks"), QJsonObject{};
                if (tl->audioTracks().at(bgm)->isLocked())
                    return setError(err, "duckTrack is locked"), QJsonObject{};
                QString message;
                if (!m_window->applyAudioDucking(voice, {bgm}, params, &message))
                    return setError(err, message), QJsonObject{};
            } else {
                const auto before = m_window->duckingSettings();
                m_window->m_duckingParams = params;
                m_window->m_duckingEnabled = enabled;
                if (before != m_window->duckingSettings())
                    tl->saveUndoState(QStringLiteral("自動ダッキング設定"));
            }
            return {{"ok", true}, {"ducking", m_window->duckingSettings()}, {"applied", apply}};
        })
    }, allRequired({{"ok", boolField}, {"ducking", allRequired(duckingProperties(false))}, {"applied", boolField}})));
}

void McpEditorTools::registerReadTools()
{
    if (!m_registry)
        return;
    registerAnimationReads();
    registerCatalogAndPipelineReads();
    registerAssetReads();

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("get_sequences"),
        QStringLiteral("メインを含むシーケンス一覧とアクティブIDを返す。"),
        objectSchema(QJsonObject{}),
        [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {}, err)) return {};
            const Timeline *current = timeline();
            if (!current) return setError(err, QStringLiteral("エディターを利用できません")), QJsonObject{};
            QJsonArray sequences;
            for (const auto &sequence : current->sequenceList()) {
                int clipCount = 0;
                for (const auto &track : sequence.videoTracks) clipCount += int(track.size());
                for (const auto &track : sequence.audioTracks) clipCount += int(track.size());
                sequences.append(QJsonObject{{"id", sequence.id}, {"name", sequence.name},
                    {"videoTrackCount", int(sequence.videoTracks.size())},
                    {"audioTrackCount", int(sequence.audioTracks.size())}, {"clipCount", clipCount}});
            }
            return {{"ok", true}, {"activeId", current->activeSequenceId().isEmpty()
                ? QStringLiteral("main") : current->activeSequenceId()}, {"sequences", sequences}};
        }
    }, outputSchemaOf(QJsonObject{
        {"ok", QJsonObject{{"type", "boolean"}}},
        {"activeId", QJsonObject{{"type", "string"}}},
        {"sequences", QJsonObject{{"type", "array"}, {"items", outputSchemaOf(QJsonObject{
            {"id", QJsonObject{{"type", "string"}}}, {"name", QJsonObject{{"type", "string"}}},
            {"videoTrackCount", QJsonObject{{"type", "integer"}}},
            {"audioTrackCount", QJsonObject{{"type", "integer"}}},
            {"clipCount", QJsonObject{{"type", "integer"}}}},
            {"id", "name", "videoTrackCount", "audioTrackCount", "clipCount"})}}}
    }, {"ok", "activeId", "sequences"})));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("compare_project"),
        QStringLiteral("保存版と現在のタイムラインの映像・音声クリップとトラック設定を比較する。読み取り専用。変更前は保存版、変更後は現在。Removed の場所は保存版、それ以外は現在のクリップ番号。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("filePath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
        }, {QStringLiteral("filePath")}),
        [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("filePath")}, err)) return {};
            QString filePath;
            if (!requiredString(args, QStringLiteral("filePath"), &filePath, err)) return {};
            const Timeline *currentTimeline = timeline();
            if (!currentTimeline)
                return setError(err, QStringLiteral("エディターを利用できません")), QJsonObject();
            ProjectData saved;
            if (!ProjectFile::load(filePath, saved))
                return setError(err, QStringLiteral("プロジェクトを読み込めませんでした: %1").arg(filePath)), QJsonObject();
            ProjectData current;
            current.videoTracks = currentTimeline->allVideoTracks();
            current.audioTracks = currentTimeline->allAudioTracks();
            current.trackFlags = currentTimeline->trackFlagsToJson();
            QJsonArray changes;
            int added = 0, removed = 0, moved = 0, trimmed = 0, changed = 0;
            for (const auto &change : projdiff::diff(saved, current)) {
                changes.append(QJsonObject{{"type", projdiff::typeName(change.type)},
                    {"path", change.path}, {"before", change.before}, {"after", change.after}});
                switch (change.type) {
                case projdiff::Change::Added: ++added; break;
                case projdiff::Change::Removed: ++removed; break;
                case projdiff::Change::Moved: ++moved; break;
                case projdiff::Change::Trimmed: ++trimmed; break;
                default: ++changed; break;
                }
            }
            return {{"ok", true}, {"changes", changes},
                    {"summary", QJsonObject{{"added", added}, {"removed", removed},
                        {"moved", moved}, {"trimmed", trimmed}, {"changed", changed}}}};
        }
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("changes"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("array")},
            {QStringLiteral("items"), outputSchemaOf(QJsonObject{
                {QStringLiteral("type"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("path"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("before"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("after"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
            }, {QStringLiteral("type"), QStringLiteral("path"), QStringLiteral("before"), QStringLiteral("after")})}
        }},
        {QStringLiteral("summary"), outputSchemaOf(QJsonObject{
            {QStringLiteral("added"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
            {QStringLiteral("removed"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
            {QStringLiteral("moved"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
            {QStringLiteral("trimmed"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
            {QStringLiteral("changed"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
        }, {QStringLiteral("added"), QStringLiteral("removed"), QStringLiteral("moved"),
            QStringLiteral("trimmed"), QStringLiteral("changed")})}
    }, {QStringLiteral("ok"), QStringLiteral("changes"), QStringLiteral("summary")})));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("get_project_info"),
        QStringLiteral("プロジェクトの設定、尺、再生ヘッド位置、トラック数を秒単位で返す。編集前の現状確認に使う。"),
        objectSchema(),
        [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {}, err))
                return {};
            if (!m_window) {
                if (err)
                    *err = QStringLiteral("editor not available");
                return {};
            }

            const Timeline* currentTimeline = timeline();
            const QVector<QVector<ClipInfo>> videoTracks = currentTimeline
                ? QVector<QVector<ClipInfo>>(currentTimeline->allVideoTracks())
                : QVector<QVector<ClipInfo>>();
            const QVector<QVector<ClipInfo>> audioTracks = currentTimeline
                ? QVector<QVector<ClipInfo>>(currentTimeline->allAudioTracks())
                : QVector<QVector<ClipInfo>>();
            // MainWindow owns the project configuration; when its Timeline is
            // absent there is no loaded editor project, so expose empty/zero values.
            const bool projectAvailable = currentTimeline != nullptr;
            return QJsonObject{
                {QStringLiteral("projectName"), projectAvailable
                    ? m_window->m_projectConfig.name : QString()},
                {QStringLiteral("width"), projectAvailable
                    ? m_window->m_projectConfig.width : 0},
                {QStringLiteral("height"), projectAvailable
                    ? m_window->m_projectConfig.height : 0},
                {QStringLiteral("fps"), projectAvailable
                    ? static_cast<double>(m_window->m_projectConfig.fps) : 0.0},
                {QStringLiteral("durationSec"), currentTimeline
                    ? currentTimeline->totalDuration() : 0.0},
                {QStringLiteral("playheadSec"), currentTimeline
                    ? currentTimeline->playheadPosition() : 0.0},
                {QStringLiteral("videoTrackCount"), videoTracks.size()},
                {QStringLiteral("audioTrackCount"), audioTracks.size()},
                {QStringLiteral("hasUnsavedChanges"), m_window->isWindowModified()},
                {QStringLiteral("timecodeBurnIn"),
                 timecodeBurnInForMcp(m_window->m_tcBurnIn)}
            };
        }
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("projectName"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("width"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("height"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("fps"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("durationSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("playheadSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("videoTrackCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("audioTrackCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("hasUnsavedChanges"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("timecodeBurnIn"), timecodeBurnInSchema()}
    }, {QStringLiteral("projectName"), QStringLiteral("width"),
        QStringLiteral("height"), QStringLiteral("fps"),
        QStringLiteral("durationSec"), QStringLiteral("playheadSec"),
        QStringLiteral("videoTrackCount"), QStringLiteral("audioTrackCount"),
        QStringLiteral("hasUnsavedChanges"),
        QStringLiteral("timecodeBurnIn")})));

    const QJsonObject catalogItem = allRequired({
        {"name", stringField}, {"gpuAccelerated", boolField}, {"defaultParam1", numberField},
        {"defaultParam2", numberField}, {"defaultParam3", numberField}, {"paramDescription", stringField}});
    m_registry->registerTool(withOutputSchema({
        "list_effects", "映像エフェクトの名前、既定値、パラメータ、GPU 対応を返す。",
        objectSchema({{"gpuOnly", QJsonObject{{"type", "boolean"}, {"default", false}}}}),
        [](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {"gpuOnly"}, err)) return {};
            if (args.contains("gpuOnly") && !args.value("gpuOnly").isBool())
                return setError(err, "gpuOnly must be boolean"), QJsonObject{};
            QJsonArray items;
            int gpuCount = 0;
            for (const auto &spec : effectCatalog()) {
                const bool gpu = spec.gpu();
                if (gpu) ++gpuCount;
                if (!gpu && args.value("gpuOnly").toBool()) continue;
                const auto &e = spec.defaults;
                items.append(QJsonObject{{"name", QString::fromLatin1(spec.name)}, {"gpuAccelerated", gpu},
                    {"defaultParam1", e.param1}, {"defaultParam2", e.param2}, {"defaultParam3", e.param3},
                    {"paramDescription", QString::fromLatin1(spec.description)}});
            }
            return {{"ok", true}, {"count", int(items.size())}, {"gpuCount", gpuCount}, {"effects", items}};
        }
    }, allRequired({{"ok", boolField}, {"count", integerField}, {"gpuCount", integerField},
                    {"effects", arrayField(catalogItem)}})));

    m_registry->registerTool(withOutputSchema({
        "get_clip_effects", "映像クリップのエフェクトを適用順で返す。",
        schemaWithRequired(clipSelectorProperties(), {"clipIndex"}),
        [this](const QJsonObject &args, QString *err) -> QJsonObject {
            ClipTarget target;
            if (!rejectUnknownArguments(args, clipSelectorProperties().keys(), err)
                || !readVideoClipTarget(args, m_window, timeline(), false, &target, err)) return {};
            const auto items = effectsJson(target.track->clips().at(target.clipIndex));
            return {{"ok", true}, {"count", int(items.size())}, {"effects", items}};
        }
    }, allRequired({{"ok", boolField}, {"count", integerField}, {"effects", arrayField(effectSchema())}})));

    const auto registerAnalysis = [this](bool cuts, const QString &name, const QString &description,
                                         const QJsonObject &options) {
        auto props = mergedProperties(clipSelectorProperties(), options);
        props.insert("filePath", stringField);
        auto input = objectSchema(props);
        input.insert("oneOf", QJsonArray{QJsonObject{{"required", QJsonArray{"clipIndex"}}},
                                         QJsonObject{{"required", QJsonArray{"filePath"}}}});
        QJsonObject item{{"startSec", numberField}, {"endSec", numberField}, {"durationSec", numberField}};
        QJsonObject output{{"ok", boolField}, {"filePath", stringField}, {"count", integerField}};
        if (cuts) {
            item.insert("reason", stringField);
            item.insert("confidence", numberField);
            output.insert("silenceCount", integerField);
            output.insert("sceneChangeCount", integerField);
        } else {
            item.insert("score", numberField);
            item.insert("type", stringField);
            item.insert("description", stringField);
        }
        const auto required = item.keys();
        item.insert("timelineStartSec", numberField);
        item.insert("timelineEndSec", numberField);
        output.insert(cuts ? "suggestions" : "highlights", arrayField(outputSchemaOf(item, required)));
        m_registry->registerTool(withOutputSchema({
            name, description, input,
            [this, cuts, options, allowed = props.keys()](const QJsonObject &args, QString *err) -> QJsonObject {
                if (!rejectUnknownArguments(args, allowed, err)) return {};
                QJsonObject values;
                for (auto it = options.begin(); it != options.end(); ++it) {
                    const auto field = it.value().toObject();
                    double value = field.value("default").toDouble();
                    if (args.contains(it.key()) && !finiteNumberForMcp(args, it.key(), &value, err)) return {};
                    if (value < field.value("minimum").toDouble()
                        || (field.contains("maximum") && value > field.value("maximum").toDouble())
                        || (field.value("type") == "integer" && (value > std::numeric_limits<int>::max()
                                                                || std::floor(value) != value)))
                        return setError(err, "Invalid value for " + it.key()), QJsonObject{};
                    values.insert(it.key(), value);
                }
                AnalysisSource source;
                if (!analysisSource(args, m_window, timeline(), source, err)) return {};
                return cuts ? analyzeCuts(source, values) : detectHighlights(source, values, err);
            }
        }, allRequired(output)));
    };
    registerAnalysis(true, "analyze_clip_cuts",
        "filePath またはクリップの無音・シーン転換を解析。素材秒とクリップ指定時のタイムライン秒を返す。",
        {{"silenceThreshold", numericOption(0.02, 0, false, 1)}, {"minSilenceMs", numericOption(500, 50, true)},
         {"sceneChangeThreshold", numericOption(0.3, 0.01, false, 1)}, {"mergeAdjacentMs", numericOption(200, 0, true)},
         {"minClipDurationMs", numericOption(1000, 100, true)}});
    registerAnalysis(false, "detect_highlights",
        "filePath またはクリップの音量・動き・シーン転換から見どころを検出。素材秒とクリップ指定時のタイムライン秒を返す。",
        {{"minDurationSec", numericOption(3, 0)}, {"maxDurationSec", numericOption(30, 0)},
         {"targetCount", numericOption(10, 1, true, 50)}, {"motionSampleFps", numericOption(1, 1, true, 10)},
         {"audioWeight", numericOption(0.4, 0)}, {"motionWeight", numericOption(0.3, 0)},
         {"sceneWeight", numericOption(0.3, 0)}});

    const QJsonObject storyboardProps{
        {"startSec", numericOption(0, 0)}, {"endSec", numberField},
        {"count", numericOption(6, 2, true, 16)}, {"columns", numericOption(3, 1, true, 8)},
        {"maxWidth", numericOption(960, 64, true)}};
    m_registry->registerTool(withOutputSchema({
        "get_storyboard", "タイムラインの指定範囲を等分し、各区間中央の合成フレームを時刻付き PNG 一覧で返す。",
        objectSchema(storyboardProps), {},
        [this, allowed = storyboardProps.keys()](const QJsonObject &args, QString *err,
                                                 QJsonArray *content) -> QJsonObject {
            if (!rejectUnknownArguments(args, allowed, err)) return {};
            if (!m_window || !timeline() || !content)
                return setError(err, "Timeline or image output unavailable"), QJsonObject{};
            const double duration = timeline()->totalDuration();
            double start = 0, end = duration;
            int count, columns, maxWidth;
            if ((args.contains("startSec") && !finiteNumberForMcp(args, "startSec", &start, err))
                || (args.contains("endSec") && !finiteNumberForMcp(args, "endSec", &end, err))
                || !positiveInteger(args, "count", 6, &count, err)
                || !positiveInteger(args, "columns", 3, &columns, err)
                || !positiveInteger(args, "maxWidth", 960, &maxWidth, err)) return {};
            if (!(start >= 0 && start < end && end <= duration))
                return setError(err, "Require 0 <= startSec < endSec <= timeline duration"), QJsonObject{};
            if (count < 2 || count > 16 || columns > 8 || maxWidth < 64)
                return setError(err, "Require count 2..16, columns 1..8 and maxWidth >= 64"), QJsonObject{};

            const int rows = (count + columns - 1) / columns;
            const auto &project = m_window->m_projectConfig;
            const double aspect = double(qMax(1, project.height)) / qMax(1, project.width);
            // Bound working memory independently of caller width, including portrait grids.
            const int tileWidth = std::max(1, std::min({maxWidth / columns, 4096 / columns,
                int(std::sqrt(16000000.0 / (rows * columns * aspect)))}));
            const int tileHeight = qMax(1, qRound(tileWidth * aspect));
            QImage sheet(columns * tileWidth, rows * tileHeight, QImage::Format_RGBA8888);
            if (sheet.isNull()) return setError(err, "Cannot allocate storyboard"), QJsonObject{};
            sheet.fill(QColor(22, 24, 29));
            QPainter painter(&sheet);
            QFont font("Consolas");
            font.setPixelSize(qBound(1, qMin(tileWidth / 6, tileHeight / 4), 20));
            painter.setFont(font);
            painter.setPen(Qt::white);
            QJsonArray times;
            const qint64 lastUsec = qMax<qint64>(0, qint64(std::ceil(duration * 1e6)) - 1);
            for (int i = 0; i < count; ++i) {
                const double time = std::min(std::nextafter(end, start), start + (end - start) * ((i + 0.5) / count));
                times.append(time);
                const QImage frame = tlrender::renderFrameAt(timeline(), qMin(lastUsec, qRound64(time * 1e6)),
                                                             QSize(tileWidth, tileHeight));
                if (frame.isNull()) return setError(err, "Cannot render storyboard frame"), QJsonObject{};
                const QRect tile((i % columns) * tileWidth, (i / columns) * tileHeight, tileWidth, tileHeight);
                painter.setClipRect(tile);
                painter.drawImage(tile, frame);
                const qint64 cs = qRound64(time * 100);
                const auto label = QStringLiteral("%1:%2.%3").arg(cs / 6000, 2, 10, QChar('0'))
                    .arg(cs / 100 % 60, 2, 10, QChar('0')).arg(cs % 100, 2, 10, QChar('0'));
                const int pad = font.pixelSize() / 4;
                const QRect badge(tile.topLeft() + QPoint(pad, pad),
                    painter.fontMetrics().size(Qt::TextSingleLine, label) + QSize(2 * pad, pad));
                painter.fillRect(badge, QColor(0, 0, 0, 180));
                painter.drawText(badge, Qt::AlignCenter, label);
            }
            painter.end();
            return pngResponse(sheet, content, err, {{"count", count}, {"columns", columns},
                                                      {"rows", rows}, {"timestamps", times}});
        }
    }, allRequired({{"ok", boolField}, {"width", integerField}, {"height", integerField},
                    {"byteSize", integerField}, {"base64Bytes", integerField}, {"count", integerField},
                    {"columns", integerField}, {"rows", integerField}, {"timestamps", arrayField(numberField)}})));

    const QJsonObject compareProps{
        {"leftSec", secondsField}, {"rightSec", secondsField},
        {"leftLabel", QJsonObject{{"type", "string"}, {"default", "Before"}}},
        {"rightLabel", QJsonObject{{"type", "string"}, {"default", "After"}}},
        {"maxWidth", numericOption(960, 64, true, 4096)}};
    m_registry->registerTool(withOutputSchema({
        "compare_frames", "タイムラインの2時点を左右に並べた PNG と、平均 RGB 差・変化した画素の割合を返す。",
        schemaWithRequired(compareProps, {"leftSec", "rightSec"}), {},
        [this, allowed = compareProps.keys()](const QJsonObject &args, QString *err,
                                              QJsonArray *content) -> QJsonObject {
            if (!rejectUnknownArguments(args, allowed, err)) return {};
            if (!m_window || !timeline() || !content)
                return setError(err, "Timeline or image output unavailable"), QJsonObject{};
            double leftSec, rightSec;
            int maxWidth;
            if (!finiteNumberForMcp(args, "leftSec", &leftSec, err)
                || !finiteNumberForMcp(args, "rightSec", &rightSec, err)
                || !positiveInteger(args, "maxWidth", 960, &maxWidth, err)) return {};
            const double duration = timeline()->totalDuration();
            if (!(leftSec >= 0 && leftSec <= duration && rightSec >= 0 && rightSec <= duration)
                || duration >= double(std::numeric_limits<qint64>::max()) / 1e6)
                return setError(err, "Require leftSec and rightSec within timeline duration"), QJsonObject{};
            if (maxWidth < 64 || maxWidth > 4096)
                return setError(err, "Require maxWidth 64..4096"), QJsonObject{};
            if ((args.contains("leftLabel") && !args.value("leftLabel").isString())
                || (args.contains("rightLabel") && !args.value("rightLabel").isString()))
                return setError(err, "Labels must be strings"), QJsonObject{};
            const auto leftLabel = args.value("leftLabel").toString("Before").trimmed().left(32);
            const auto rightLabel = args.value("rightLabel").toString("After").trimmed().left(32);

            const auto &project = m_window->m_projectConfig;
            const double aspect = double(qMax(1, project.height)) / qMax(1, project.width);
            const int tileWidth = std::max(1, std::min(maxWidth / 2, 2048));
            const int width = 2 * tileWidth + 2;
            if (tileWidth * aspect > 16000000 / width)
                return setError(err, "Frame comparison exceeds pixel budget, reduce maxWidth"), QJsonObject{};
            const int tileHeight = qMax(1, qRound(tileWidth * aspect));
            const QSize size(tileWidth, tileHeight);
            const qint64 lastUsec = qMax<qint64>(0, qint64(std::ceil(duration * 1e6)) - 1);
            const auto render = [&](double sec) {
                return tlrender::renderFrameAt(timeline(), qMin(lastUsec, qRound64(sec * 1e6)), size)
                    .convertToFormat(QImage::Format_RGBA8888);
            };
            const QImage left = render(leftSec);
            const QImage right = render(rightSec);
            if (left.size() != size || right.size() != size)
                return setError(err, "Cannot render comparison frames"), QJsonObject{};

            // Compare the unannotated RGB samples, excluding alpha and the divider.
            qint64 sum = 0;
            int changed = 0;
            for (int y = 0; y < tileHeight; ++y) {
                const auto *a = left.constScanLine(y);
                const auto *b = right.constScanLine(y);
                for (int x = 0; x < tileWidth; ++x, a += 4, b += 4) {
                    const int r = std::abs(a[0] - b[0]);
                    const int g = std::abs(a[1] - b[1]);
                    const int blue = std::abs(a[2] - b[2]);
                    sum += r + g + blue;
                    if (std::max({r, g, blue}) >= 2) ++changed;
                }
            }
            const double pixels = tileWidth * tileHeight;
            const double mean = sum / (3.0 * pixels);
            QImage canvas(width, tileHeight, QImage::Format_RGBA8888);
            if (canvas.isNull()) return setError(err, "Cannot allocate comparison"), QJsonObject{};
            canvas.fill(QColor(22, 24, 29));
            QPainter painter(&canvas);
            QFont font = painter.font();
            font.setPixelSize(qBound(1, qMin(tileWidth / 10, tileHeight / 4), 18));
            painter.setFont(font);
            painter.setPen(Qt::white);
            const auto draw = [&](int x, const QImage &frame, double sec, const QString &label) {
                painter.setClipRect(QRect(QPoint(x, 0), size));
                painter.drawImage(x, 0, frame);
                const int pad = font.pixelSize() / 3;
                const auto metrics = painter.fontMetrics();
                const auto text = metrics.elidedText(QStringLiteral("%1s  %2").arg(sec, 0, 'f', 2).arg(label),
                                                     Qt::ElideRight, tileWidth - 4 * pad);
                const QRect badge(x + pad, pad, metrics.horizontalAdvance(text) + 2 * pad, metrics.height() + pad);
                painter.fillRect(badge, QColor(0, 0, 0, 180));
                painter.drawText(badge, Qt::AlignCenter | Qt::TextSingleLine, text);
            };
            draw(0, left, leftSec, leftLabel);
            draw(tileWidth + 2, right, rightSec, rightLabel);
            painter.end();
            return pngResponse(canvas, content, err, {{"leftSec", leftSec}, {"rightSec", rightSec},
                {"leftLabel", leftLabel}, {"rightLabel", rightLabel}, {"meanAbsDiff", mean},
                {"changedPixelRatio", changed / pixels}, {"identical", mean == 0.0}});
        }
    }, allRequired({{"ok", boolField}, {"width", integerField}, {"height", integerField},
                    {"byteSize", integerField}, {"base64Bytes", integerField},
                    {"leftSec", numberField}, {"rightSec", numberField}, {"leftLabel", stringField},
                    {"rightLabel", stringField}, {"meanAbsDiff", numberField},
                    {"changedPixelRatio", numberField}, {"identical", boolField}})));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("get_frame"),
        QStringLiteral("指定したタイムライン時刻の合成フレームを PNG 画像として返す。maxWidth 省略時は 640px 以下に縮小し、LLM のコンテキストを圧迫しないよう応答を 1MB 以内に抑える。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("timeSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")}
            }},
            {QStringLiteral("maxWidth"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 1}
            }}
        }, {QStringLiteral("timeSec")}),
        {},
        [this](const QJsonObject& args, QString* err,
               QJsonArray* content) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("timeSec"),
                                         QStringLiteral("maxWidth")}, err))
                return {};
            if (!m_window || !timeline())
                return setError(err, QStringLiteral("エディタまたはタイムラインを利用できません")),
                       QJsonObject();
            if (!content)
                return setError(err, QStringLiteral("画像コンテンツの出力先を利用できません")),
                       QJsonObject();

            double timeSec = 0.0;
            if (!args.contains(QStringLiteral("timeSec"))) {
                if (err)
                    *err = QStringLiteral("timeSec は必須です");
                return {};
            }
            if (!finiteNumberForMcp(args, QStringLiteral("timeSec"),
                                    &timeSec, err))
                return {};

            const double durationSec = qMax(0.0, timeline()->totalDuration());
            // Timeline の終端は次のフレームが存在しない半開区間なので、
            // 有効範囲を [0, duration) として終端も明示的に拒否する。
            if (durationSec <= 0.0 || timeSec < 0.0 || timeSec >= durationSec) {
                return setError(err,
                                QStringLiteral("timeSec がタイムライン範囲外です: %1 (範囲 0-%2 未満)")
                                    .arg(timeSec, 0, 'f', 6)
                                    .arg(durationSec, 0, 'f', 6)),
                       QJsonObject();
            }

            int maxWidth = kDefaultFrameMaxWidth;
            if (!positiveInteger(args, QStringLiteral("maxWidth"),
                                 kDefaultFrameMaxWidth, &maxWidth, err))
                return {};

            const int canvasWidth = qMax(1, m_window->m_projectConfig.width);
            const int canvasHeight = qMax(1, m_window->m_projectConfig.height);
            const int renderWidth = qMax(1, qMin(canvasWidth, maxWidth));
            const int renderHeight = qMax(1, qRound(
                static_cast<double>(canvasHeight) * renderWidth
                / static_cast<double>(canvasWidth)));
            const qint64 usec = qRound64(timeSec * 1'000'000.0);
            QImage image = tlrender::renderFrameAt(
                timeline(), usec, QSize(renderWidth, renderHeight));
            if (image.isNull())
                return setError(err, QStringLiteral("指定時刻のフレームをレンダリングできませんでした")),
                       QJsonObject();
            return pngResponse(image, content, err, {{"timeSec", timeSec}});
        }
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("timeSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("width"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("height"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("byteSize"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("base64Bytes"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("ok"), QStringLiteral("timeSec"),
        QStringLiteral("width"), QStringLiteral("height"),
        QStringLiteral("byteSize"), QStringLiteral("base64Bytes")})));

    const QJsonObject exportStatusProperties{
        {QStringLiteral("jobId"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("string")}
        }}
    };
    m_registry->registerTool(withOutputSchema({
        QStringLiteral("get_export_status"),
        QStringLiteral("非同期 export_video ジョブの状態と進捗を返す。status は queued / running / done / failed。失敗時は error を含める。"),
        schemaWithRequired(exportStatusProperties, {QStringLiteral("jobId")}),
        [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("jobId")}, err))
                return {};
            QString jobId;
            if (!requiredString(args, QStringLiteral("jobId"), &jobId, err)) {
                if (err)
                    *err = QStringLiteral("jobId は必須です");
                return {};
            }
            if (jobId.trimmed().isEmpty())
                return setError(err, QStringLiteral("jobId は必須です")), QJsonObject();
            return exportStatus(jobId, err);
        }
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("jobId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("status"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("progress"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("outputPath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("error"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
    }, {QStringLiteral("ok"), QStringLiteral("jobId"),
        QStringLiteral("status"), QStringLiteral("progress")})));

    const QJsonObject timelineProperties{
        {QStringLiteral("kind"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("string")},
            {QStringLiteral("enum"), QJsonArray{
                QStringLiteral("video"), QStringLiteral("audio"), QStringLiteral("all")
            }},
            {QStringLiteral("default"), QStringLiteral("all")},
            {QStringLiteral("description"),
             QStringLiteral("video、audio、all のいずれか。省略時は all")}
        }}
    };
    m_registry->registerTool(withOutputSchema({
        QStringLiteral("get_timeline"),
        QStringLiteral("タイムライン上の全クリップをトラック別に秒単位で返す。kind: video / audio / all (省略時は all)。編集前の現状確認に使う。"),
        objectSchema(timelineProperties),
        [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("kind")}, err))
                return {};
            QString kind = QStringLiteral("all");
            if (args.contains(QStringLiteral("kind"))) {
                const QJsonValue value = args.value(QStringLiteral("kind"));
                if (!value.isString()
                    || (value.toString() != QStringLiteral("video")
                        && value.toString() != QStringLiteral("audio")
                        && value.toString() != QStringLiteral("all"))) {
                    return setError(err, QStringLiteral("kind must be video, audio or all")),
                           QJsonObject();
                }
                kind = value.toString();
            }
            if (!m_window) {
                if (err)
                    *err = QStringLiteral("editor not available");
                return {};
            }

            QJsonObject result;
            if (kind == QStringLiteral("video") || kind == QStringLiteral("all"))
                result.insert(QStringLiteral("video"), QJsonArray());
            if (kind == QStringLiteral("audio") || kind == QStringLiteral("all"))
                result.insert(QStringLiteral("audio"), QJsonArray());
            const Timeline* currentTimeline = timeline();
            if (!currentTimeline)
                return result;

            if (result.contains(QStringLiteral("video")))
                result.insert(QStringLiteral("video"),
                              tracksToJson(currentTimeline, TrackKind::Video));
            if (result.contains(QStringLiteral("audio")))
                result.insert(QStringLiteral("audio"),
                              tracksToJson(currentTimeline, TrackKind::Audio));
            return result;
        }
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("video"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("array")},
            {QStringLiteral("items"), trackOutputItemSchema()}
        }},
        {QStringLiteral("audio"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("array")},
            {QStringLiteral("items"), trackOutputItemSchema()}
        }}
    }, {})));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("get_captions"),
        QStringLiteral("captions は字幕エディタの内容、timelineCaptions はタイムラインに適用済みの1語字幕 (undo で戻るのは後者だけ) を秒単位で返す。"),
        objectSchema(),
        [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {}, err))
                return {};
            if (!m_window) {
                if (err)
                    *err = QStringLiteral("editor not available");
                return {};
            }

            QJsonArray captions;
            if (m_window->m_captionEditorDialog) {
                const QList<caption::Clip> clips =
                    m_window->m_captionEditorDialog->track().clips();
                for (int index = 0; index < clips.size(); ++index) {
                    const caption::Clip& clip = clips.at(index);
                    captions.append(QJsonObject{
                        {QStringLiteral("index"), index},
                        {QStringLiteral("startSec"),
                         static_cast<double>(clip.startMs) / 1000.0},
                        {QStringLiteral("endSec"),
                         static_cast<double>(clip.endMs) / 1000.0},
                        {QStringLiteral("text"), clip.text}
                    });
                }
            }

            QJsonArray timelineCaptions;
            const Timeline* currentTimeline = timeline();
            if (currentTimeline) {
                const QVector<EnhancedTextOverlay>& overlays =
                    currentTimeline->generatedCaptionOverlays();
                for (int index = 0; index < overlays.size(); ++index) {
                    const EnhancedTextOverlay& overlay = overlays.at(index);
                    timelineCaptions.append(QJsonObject{
                        {QStringLiteral("index"), index},
                        {QStringLiteral("startSec"), overlay.startTime},
                        {QStringLiteral("endSec"), overlay.endTime},
                        {QStringLiteral("text"), overlay.text}
                    });
                }
            }
            return QJsonObject{
                {QStringLiteral("captions"), captions},
                {QStringLiteral("timelineCaptions"), timelineCaptions},
                {QStringLiteral("timelineCaptionCount"), timelineCaptions.size()}
            };
        }
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("captions"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("array")},
            {QStringLiteral("items"), captionOutputItemSchema()}
        }},
        {QStringLiteral("timelineCaptions"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("array")},
            {QStringLiteral("items"), captionOutputItemSchema()}
        }},
        {QStringLiteral("timelineCaptionCount"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("integer")}
        }}
    }, {QStringLiteral("captions"), QStringLiteral("timelineCaptions"),
        QStringLiteral("timelineCaptionCount")})));

    const QJsonObject commandProperties{
        {QStringLiteral("query"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("string")},
            {QStringLiteral("description"),
             QStringLiteral("id / 表示名 / メニュー階層に対する大文字小文字を区別しない部分一致フィルタ。省略時は全件")}
        }}
    };
    m_registry->registerTool(withOutputSchema({
        QStringLiteral("list_commands"),
        QStringLiteral("エディタで利用できるお気に入り登録可能なコマンドを列挙する。query を指定すると id / 表示名 / メニュー階層を大文字小文字を区別せず部分一致で絞り込む。query 省略時は全件 (約 230 件、JSON で約 60KB) を返すので、通常は query で絞り込むこと。id、表示名、メニュー階層、危険度 (safe / blocking / quit)、有効状態を返す。blocking のコマンドは run_command で既定では実行を拒否される。"),
        objectSchema(commandProperties),
        [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("query")}, err))
                return {};
            if (!m_window) {
                if (err)
                    *err = QStringLiteral("editor not available");
                return {};
            }

            const QString query = args.value(QStringLiteral("query")).toString();
            QJsonArray commands;
            for (const auto& command : m_window->m_favoritableActions) {
                const bool matches = query.isEmpty()
                    || command.id.contains(query, Qt::CaseInsensitive)
                    || command.label.contains(query, Qt::CaseInsensitive)
                    || command.menuPath.contains(query, Qt::CaseInsensitive);
                if (!matches)
                    continue;
                commands.append(QJsonObject{
                    {QStringLiteral("id"), command.id},
                    {QStringLiteral("label"), command.label},
                    {QStringLiteral("menuPath"), command.menuPath},
                    {QStringLiteral("risk"), actionRiskToString(command.risk)},
                    {QStringLiteral("enabled"),
                     command.action ? command.action->isEnabled() : false}
                });
            }
            return QJsonObject{
                {QStringLiteral("commands"), commands},
                {QStringLiteral("total"), m_window->m_favoritableActions.size()}
            };
        }
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("commands"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("array")},
            {QStringLiteral("items"), commandOutputItemSchema()}
        }},
        {QStringLiteral("total"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("integer")},
            {QStringLiteral("description"),
             QStringLiteral("フィルタ前の全コマンド数 (commands の件数ではない)")}
        }}
    }, {QStringLiteral("commands"), QStringLiteral("total")})));
}

void McpEditorTools::registerWriteTools()
{
    if (!m_registry)
        return;
    registerAnimationWrites();
    registerDuckingWrite();
    registerAssetWrite();

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("import_edl"),
        QStringLiteral("CMX3600 EDL をプロジェクトの FPS で新規シーケンスへ読み込む。未解決素材はオフライン。取り消しは1回。"),
        schemaWithRequired(QJsonObject{{"filePath", QJsonObject{{"type", "string"}}}}, {"filePath"}),
        guardedWrite(QStringLiteral("import_edl"),
            [this](const QJsonObject &args, QString *err) -> QJsonObject {
                if (!rejectUnknownArguments(args, {QStringLiteral("filePath")}, err)) return {};
                QString path;
                if (!requiredString(args, QStringLiteral("filePath"), &path, err)) return {};
                auto *current = timeline();
                if (!current) return setError(err, QStringLiteral("エディターを利用できません")), QJsonObject{};
                const auto result = edl::readEdl(path, current->projectFrameRate());
                if (!result.error.isEmpty()) return setError(err, result.error), QJsonObject{};
                if (!current->createSequence(result.document.title, result.videoTracks, result.audioTracks))
                    return setError(err, QStringLiteral("シーケンスを作成できません")), QJsonObject{};
                return {{"ok", true}, {"activeId", current->activeSequenceId()},
                    {"resolvedFiles", result.resolvedFiles}, {"unresolvedFiles", result.unresolvedFiles},
                    {"warnings", QJsonArray::fromStringList(result.warnings)}};
            })
    }, outputSchemaOf(QJsonObject{{"ok", QJsonObject{{"type", "boolean"}}},
        {"activeId", QJsonObject{{"type", "string"}}},
        {"resolvedFiles", QJsonObject{{"type", "integer"}}},
        {"unresolvedFiles", QJsonObject{{"type", "integer"}}},
        {"warnings", QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}}}},
        {"ok", "activeId", "resolvedFiles", "unresolvedFiles", "warnings"})));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("import_fcpxml"),
        QStringLiteral("FCPXML の素材クリップと接続クリップを、lane ごとに 1 トラックで新規シーケンスへ読み込む (トラック数の上限なし)。transition・複合クリップ・マルチカムも取り込む。未解決素材はオフライン。取り消しは1回。"),
        schemaWithRequired(QJsonObject{{"filePath", QJsonObject{{"type", "string"}}}}, {"filePath"}),
        guardedWrite(QStringLiteral("import_fcpxml"),
            [this](const QJsonObject &args, QString *err) -> QJsonObject {
                if (!rejectUnknownArguments(args, {QStringLiteral("filePath")}, err)) return {};
                QString path;
                if (!requiredString(args, QStringLiteral("filePath"), &path, err)) return {};
                auto *current = timeline();
                if (!current) return setError(err, QStringLiteral("エディターを利用できません")), QJsonObject{};
                auto result = nativenle::readFcpxmlOrBundle(path);
                if (!result.error.isEmpty()) return setError(err, result.error), QJsonObject{};
                QStringList warnings;
                if (!fcpx::xml::applyImport(*current, result, &warnings))
                    return setError(err, QStringLiteral("シーケンスを作成できません")), QJsonObject{};
                QJsonArray sequences;
                for (const auto &sequence : result.sequences) sequences.append(sequence.id);
                return {{"ok", true}, {"activeId", current->activeSequenceId()},
                    {"resolvedFiles", result.resolvedFiles}, {"unresolvedFiles", result.unresolvedFiles},
                    {"sequences", sequences}, {"warnings", QJsonArray::fromStringList(warnings)}};
            })
    }, outputSchemaOf(QJsonObject{{"ok", QJsonObject{{"type", "boolean"}}},
        {"activeId", QJsonObject{{"type", "string"}}},
        {"resolvedFiles", QJsonObject{{"type", "integer"}}},
        {"unresolvedFiles", QJsonObject{{"type", "integer"}}},
        {"sequences", QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}}},
        {"warnings", QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}}}},
        {"ok", "activeId", "resolvedFiles", "unresolvedFiles", "sequences", "warnings"})));

    auto registerXmemlStyleTool = [&](const QString &toolName, const QString &desc,
                                      std::function<xmeml::ImportResult(const QString &)> loader) {
        m_registry->registerTool(withOutputSchema({
            toolName,
            desc,
            schemaWithRequired(QJsonObject{{"filePath", QJsonObject{{"type", "string"}}}}, {"filePath"}),
            guardedWrite(toolName,
                [this, loader = std::move(loader)](const QJsonObject &args, QString *err) -> QJsonObject {
                    if (!rejectUnknownArguments(args, {QStringLiteral("filePath")}, err)) return {};
                    QString path;
                    if (!requiredString(args, QStringLiteral("filePath"), &path, err)) return {};
                    auto *current = timeline();
                    if (!current) return setError(err, QStringLiteral("エディターを利用できません")), QJsonObject{};
                    auto result = loader(path);
                    if (!result.error.isEmpty()) return setError(err, result.error), QJsonObject{};
                    QStringList warnings;
                    if (!xmeml::applyImport(*current, result, &warnings))
                        return setError(err, QStringLiteral("シーケンスを作成できません")), QJsonObject{};
                    QJsonArray sequences;
                    for (const auto &sequence : result.sequences) sequences.append(sequence.id);
                    return {{"ok", true}, {"activeId", current->activeSequenceId()},
                        {"resolvedFiles", result.resolvedFiles}, {"unresolvedFiles", result.unresolvedFiles},
                        {"markers", static_cast<int>(result.markers.size())},
                        {"sequences", sequences}, {"warnings", QJsonArray::fromStringList(warnings)}};
                })
        }, outputSchemaOf(QJsonObject{{"ok", QJsonObject{{"type", "boolean"}}},
            {"activeId", QJsonObject{{"type", "string"}}},
            {"resolvedFiles", QJsonObject{{"type", "integer"}}},
            {"unresolvedFiles", QJsonObject{{"type", "integer"}}},
            {"markers", QJsonObject{{"type", "integer"}}},
            {"sequences", QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}}},
            {"warnings", QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}}}},
            {"ok", "activeId", "resolvedFiles", "unresolvedFiles", "markers", "sequences", "warnings"})));
    };

    registerXmemlStyleTool(
        QStringLiteral("import_xmeml"),
        QStringLiteral("Premiere Pro / DaVinci Resolve の FCP7 XML (xmeml) を新規シーケンスへ読み込む。V/A トラック・リンク・速度・音量・不透明度・トランジション・マーカー・入れ子シーケンス対応。"),
        [](const QString &p) { return xmeml::readXmeml(p); });

    registerXmemlStyleTool(
        QStringLiteral("import_prproj"),
        QStringLiteral("Adobe Premiere Pro プロジェクト (.prproj) からタイムライン構成を抽出して新規シーケンスへ読み込む。"),
        [](const QString &p) { return nativenle::readPrproj(p); });

    registerXmemlStyleTool(
        QStringLiteral("import_drp"),
        QStringLiteral("DaVinci Resolve プロジェクト (.drp) からタイムライン構成を抽出して新規シーケンスへ読み込む。"),
        [](const QString &p) { return nativenle::readDrp(p); });

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_active_sequence"),
        QStringLiteral("指定IDのシーケンスへ切り替える。Undoは追加しない。"),
        schemaWithRequired(QJsonObject{{"id", QJsonObject{{"type", "string"}}}}, {"id"}),
        guardedWrite(QStringLiteral("set_active_sequence"),
            [this](const QJsonObject &args, QString *err) -> QJsonObject {
                if (!rejectUnknownArguments(args, {QStringLiteral("id")}, err)) return {};
                QString id;
                if (!requiredString(args, QStringLiteral("id"), &id, err)) return {};
                Timeline *current = timeline();
                if (!current) return setError(err, QStringLiteral("エディターを利用できません")), QJsonObject{};
                if (!current->setActiveSequence(id))
                    return setError(err, QStringLiteral("シーケンスが見つかりません: %1").arg(id)), QJsonObject{};
                return {{"ok", true}, {"activeId", id}};
            })
    }, outputSchemaOf(QJsonObject{{"ok", QJsonObject{{"type", "boolean"}}},
        {"activeId", QJsonObject{{"type", "string"}}}}, {"ok", "activeId"})));

    const QJsonObject clipProperties = clipSelectorProperties();

    for (bool grouped : {true, false}) {
        const QString name = grouped ? QStringLiteral("group_clips") : QStringLiteral("ungroup_clips");
        m_registry->registerTool(withOutputSchema({
            name,
            grouped ? QStringLiteral("別々のトラックのクリップをグループ化する。取り消し可能。")
                    : QStringLiteral("指定クリップのグループを解除する。取り消し可能。"),
            schemaWithRequired(QJsonObject{{"clips", QJsonObject{
                {"type", "array"}, {"minItems", grouped ? 2 : 1},
                {"items", schemaWithRequired(clipProperties, {"kind", "trackIndex", "clipIndex"})}
            }}}, {"clips"}),
            guardedWrite(name, [this, grouped](const QJsonObject &args, QString *err) -> QJsonObject {
                if (!rejectUnknownArguments(args, {QStringLiteral("clips")}, err)) return {};
                if (!args.value("clips").isArray())
                    return setError(err, QStringLiteral("clips must be an array")), QJsonObject{};
                const auto values = args.value("clips").toArray();
                if (values.size() < (grouped ? 2 : 1))
                    return setError(err, QStringLiteral("クリップの指定数が不足しています。")), QJsonObject{};
                Timeline *current = timeline();
                QVector<Timeline::GroupClipTarget> targets;
                for (const auto &value : values) {
                    if (!value.isObject())
                        return setError(err, QStringLiteral("clips entries must be objects")), QJsonObject{};
                    const auto selector = value.toObject();
                    if (!rejectUnknownArguments(selector, {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                            QStringLiteral("clipIndex")}, err)) return {};
                    if (!selector.contains("kind") || !selector.contains("trackIndex"))
                        return setError(err, QStringLiteral("kind and trackIndex are required")), QJsonObject{};
                    ClipTarget target;
                    if (!readClipTarget(selector, m_window, current, &target, err)) return {};
                    targets.append({target.audio, target.trackIndex, target.clipIndex});
                }
                const auto serial = current->undoManager()->saveSerial();
                if (!current->setClipGrouping(targets, grouped, err)) return {};
                const auto &first = targets.first();
                const int group = current->trackAt(first.audio, first.trackIndex)->clips()[first.clipIndex].linkGroup;
                syncSelectionAfterEdit();
                return {{"ok", true}, {"linkGroup", group},
                        {"undoRecorded", current->undoManager()->saveSerial() > serial}};
            })
        }, schemaWithRequired(QJsonObject{
            {"ok", QJsonObject{{"type", "boolean"}}},
            {"linkGroup", QJsonObject{{"type", "integer"}}},
            {"undoRecorded", QJsonObject{{"type", "boolean"}}}
        }, {"ok", "linkGroup", "undoRecorded"})));
    }

    QJsonObject exportVideoOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("preset"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("jobId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("status"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("string")},
            {QStringLiteral("enum"), QJsonArray{QStringLiteral("queued")}}
        }},
        {QStringLiteral("progress"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("outputPath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("width"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("height"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("fps"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("videoCodec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("videoBitrate"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("audioCodec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("audioBitrate"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("warnings"), QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
            {QStringLiteral("items"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}}}
    }, {QStringLiteral("ok")});

    // Keep the queued-video contract explicit while admitting a disjoint synchronous result.
    exportVideoOutputSchema.insert(QStringLiteral("oneOf"), QJsonArray{
        QJsonObject{{QStringLiteral("required"), QJsonArray{
            QStringLiteral("jobId"), QStringLiteral("status"), QStringLiteral("progress"),
            QStringLiteral("outputPath"), QStringLiteral("width"), QStringLiteral("height"),
            QStringLiteral("fps"), QStringLiteral("videoCodec"), QStringLiteral("videoBitrate")}}},
        QJsonObject{{QStringLiteral("required"), QJsonArray{QStringLiteral("outputPath")}},
            {QStringLiteral("not"), QJsonObject{{QStringLiteral("required"), QJsonArray{QStringLiteral("jobId")}}}}}
    });

    const QJsonObject importMediaOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("clips"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("array")},
            {QStringLiteral("items"), importedClipOutputItemSchema()}
        }},
        {QStringLiteral("kind"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("clipIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("startSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("durationSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}}
    }, {QStringLiteral("ok"), QStringLiteral("clips")});

    const QJsonObject saveProjectOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("path"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
    }, {QStringLiteral("ok"), QStringLiteral("path")});

    const QJsonObject openProjectOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("path"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
    }, {QStringLiteral("ok"), QStringLiteral("path")});

    const QJsonObject setTrackLockedOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("kind"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("locked"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
    }, {QStringLiteral("ok"), QStringLiteral("kind"),
        QStringLiteral("trackIndex"), QStringLiteral("locked")});

    const QJsonObject selectClipOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("kind"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("clipIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("ok"), QStringLiteral("kind"),
        QStringLiteral("trackIndex"), QStringLiteral("clipIndex")});

    const QJsonObject clearSelectionOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
    }, {QStringLiteral("ok")});

    const QJsonObject runCommandOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("id"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("label"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("risk"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("undoRecorded"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("undoDescription"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
    }, {QStringLiteral("ok"), QStringLiteral("id"),
        QStringLiteral("label"), QStringLiteral("risk"),
        QStringLiteral("undoRecorded")});

    const QJsonObject splitClipOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("newClipCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("leftIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("rightIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("ok"), QStringLiteral("newClipCount"),
        QStringLiteral("leftIndex"), QStringLiteral("rightIndex")});

    const QJsonObject deleteClipOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("remainingClipCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("ok"), QStringLiteral("remainingClipCount")});

    const QJsonObject moveClipOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("startSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("actualStartSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("reason"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("clipIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("ok"), QStringLiteral("startSec"),
        QStringLiteral("actualStartSec"), QStringLiteral("trackIndex")});

    const QJsonObject matchFrameOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("filePath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("sourceSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("clipIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("filePath"), QStringLiteral("sourceSec"),
        QStringLiteral("clipIndex")});

    const QJsonObject replaceClipOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("warning"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
    }, {QStringLiteral("ok")});

    const QJsonObject relinkMediaOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("relinked"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("ok"), QStringLiteral("relinked")});

    const QJsonObject setClipPropertyOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("property"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("value"), QJsonObject{{QStringLiteral("oneOf"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}
        }}}},
        {QStringLiteral("linkedApplied"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("is3DLayer"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
    }, {QStringLiteral("ok"), QStringLiteral("property"),
        QStringLiteral("value")});

    const QJsonObject musicRemixOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("kind"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("clipIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("targetSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("resultDuration"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("segmentCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("ok"), QStringLiteral("kind"),
        QStringLiteral("trackIndex"), QStringLiteral("clipIndex"),
        QStringLiteral("targetSec"), QStringLiteral("resultDuration"),
        QStringLiteral("segmentCount")});

    const QJsonObject dialogueLevelOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("kind"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("clipIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("targetLufs"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("pointCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("measuredLufsMin"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("measuredLufsMax"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}}
    }, {QStringLiteral("ok"), QStringLiteral("kind"),
        QStringLiteral("trackIndex"), QStringLiteral("clipIndex"),
        QStringLiteral("targetLufs"), QStringLiteral("pointCount"),
        QStringLiteral("measuredLufsMin"), QStringLiteral("measuredLufsMax")});

    const QJsonObject dynamicZoomOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("kind"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("clipIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("warning"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("keyframeCount"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("integer")},
            {QStringLiteral("minimum"), 0}
        }},
        {QStringLiteral("keyframeCounts"), outputSchemaOf(QJsonObject{
            {QStringLiteral("positionX"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
            {QStringLiteral("positionY"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
            {QStringLiteral("scaleX"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
            {QStringLiteral("scaleY"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
        }, {QStringLiteral("positionX"), QStringLiteral("positionY"),
            QStringLiteral("scaleX"), QStringLiteral("scaleY")})}
    }, {QStringLiteral("ok"), QStringLiteral("kind"),
        QStringLiteral("trackIndex"), QStringLiteral("clipIndex"),
        QStringLiteral("keyframeCount"), QStringLiteral("keyframeCounts")});

    const QJsonObject setClipLabelOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("kind"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("clipIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("label"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("string")},
            {QStringLiteral("enum"), clipLabelEnum()}
        }}
    }, {QStringLiteral("ok"), QStringLiteral("kind"),
        QStringLiteral("trackIndex"), QStringLiteral("clipIndex"),
        QStringLiteral("label")});

    const QJsonObject trimClipOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("kind"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("clipIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("edge"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("ripple"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("startSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("endSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}}
    }, {QStringLiteral("ok"), QStringLiteral("kind"),
        QStringLiteral("trackIndex"), QStringLiteral("clipIndex"),
        QStringLiteral("edge"), QStringLiteral("ripple"),
        QStringLiteral("startSec"), QStringLiteral("endSec")});

    const QJsonObject setTransitionOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("warning"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("kind"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("clipIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("type"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("durationSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("leadIn"), transitionOutputItemSchema()},
        {QStringLiteral("trailOut"), transitionOutputItemSchema()}
    }, {QStringLiteral("ok"), QStringLiteral("kind"),
        QStringLiteral("trackIndex"), QStringLiteral("clipIndex"),
        QStringLiteral("type"), QStringLiteral("durationSec"),
        QStringLiteral("leadIn"), QStringLiteral("trailOut")});

    const QJsonObject addTextOverlayOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("index"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("text"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("startSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("endSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("x"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("y"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("fontSize"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("color"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("clipIndices"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("array")},
            {QStringLiteral("items"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
        }}
    }, {QStringLiteral("ok"), QStringLiteral("index"),
        QStringLiteral("text"), QStringLiteral("startSec"),
        QStringLiteral("endSec"), QStringLiteral("x"),
        QStringLiteral("y"), QStringLiteral("fontSize"),
        QStringLiteral("color")});

    const QJsonObject addCaptionOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("index"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("captionCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("ok"), QStringLiteral("index"),
        QStringLiteral("captionCount")});

    const QJsonObject applyCaptionsOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("appliedCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("captionCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("timelineCaptionCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("ok"), QStringLiteral("appliedCount"),
        QStringLiteral("captionCount"), QStringLiteral("timelineCaptionCount")});

    const QJsonObject setPlayheadOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("playheadSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("playing"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("previewSeekRequested"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
    }, {QStringLiteral("ok"), QStringLiteral("playheadSec"),
        QStringLiteral("playing"), QStringLiteral("previewSeekRequested")});

    const QJsonObject undoOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("reason"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
    }, {QStringLiteral("ok")});

    const QJsonObject redoOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("reason"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
    }, {QStringLiteral("ok")});

    const QJsonObject setProjectOptionOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("option"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("value"), timecodeBurnInSchema()}
    }, {QStringLiteral("ok"), QStringLiteral("option"),
        QStringLiteral("value")});

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_project_option"),
        QStringLiteral("プロジェクト全体の設定を変更する。現在は option=timecodeBurnIn を受け付け、プレビューと以後の書き出しへ即時反映する。成功した呼び出しは 1 回の undo 点 (「タイムコード焼き込み (MCP)」) になり、undo で直前の設定へ戻る。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("option"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), QJsonArray{
                    QStringLiteral("timecodeBurnIn")
                }}
            }},
            {QStringLiteral("value"), timecodeBurnInInputSchema()}
        }, {QStringLiteral("option"), QStringLiteral("value")}),
        guardedWrite(QStringLiteral("set_project_option"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(
                    args,
                    {QStringLiteral("option"), QStringLiteral("value")},
                    err)) {
                return {};
            }

            QString option;
            if (!requiredString(args, QStringLiteral("option"), &option, err))
                return {};
            if (option != QStringLiteral("timecodeBurnIn")) {
                return setError(err,
                                QStringLiteral("unknown project option: %1")
                                    .arg(option)),
                       QJsonObject();
            }
            if (!m_window)
                return setError(err, QStringLiteral("editor not available")),
                       QJsonObject();

            const QJsonValue rawValue = args.value(QStringLiteral("value"));
            if (!rawValue.isObject()) {
                return setError(err,
                                QStringLiteral("value must be an object for timecodeBurnIn")),
                       QJsonObject();
            }
            const QJsonObject value = rawValue.toObject();
            const QStringList allowedFields{
                QStringLiteral("enabled"), QStringLiteral("position"),
                QStringLiteral("fontSizePct"), QStringLiteral("showFrames"),
                QStringLiteral("dropFrame"), QStringLiteral("prefix"),
                QStringLiteral("showClipName"), QStringLiteral("opacity")
            };
            if (!rejectUnknownArguments(value, allowedFields, err))
                return {};

            const QStringList booleanFields{
                QStringLiteral("enabled"), QStringLiteral("showFrames"),
                QStringLiteral("dropFrame"), QStringLiteral("showClipName")
            };
            for (const QString &name : booleanFields) {
                if (value.contains(name) && !value.value(name).isBool()) {
                    return setError(
                               err,
                               QStringLiteral("%1 must be a boolean").arg(name)),
                           QJsonObject();
                }
            }
            if (value.contains(QStringLiteral("prefix"))
                && !value.value(QStringLiteral("prefix")).isString()) {
                return setError(err, QStringLiteral("prefix must be a string")),
                       QJsonObject();
            }
            if (value.contains(QStringLiteral("position"))) {
                const QJsonValue rawPosition = value.value(
                    QStringLiteral("position"));
                TimecodeBurnInSettings::Position parsedPosition;
                if (!rawPosition.isString()
                    || !TimecodeBurnInSettings::positionFromName(
                        rawPosition.toString(), &parsedPosition)) {
                    return setError(err,
                                    QStringLiteral("position is invalid")),
                           QJsonObject();
                }
            }
            if (value.contains(QStringLiteral("fontSizePct"))) {
                const QJsonValue rawFontSize = value.value(
                    QStringLiteral("fontSizePct"));
                const double fontSize = rawFontSize.toDouble(-1.0);
                if (!rawFontSize.isDouble() || !std::isfinite(fontSize)
                    || std::floor(fontSize) != fontSize
                    || fontSize < 1.0 || fontSize > 20.0) {
                    return setError(
                               err,
                               QStringLiteral("fontSizePct must be an integer from 1 to 20")),
                           QJsonObject();
                }
            }
            if (value.contains(QStringLiteral("opacity"))) {
                const QJsonValue rawOpacity = value.value(
                    QStringLiteral("opacity"));
                const double opacity = rawOpacity.toDouble(-1.0);
                if (!rawOpacity.isDouble() || !std::isfinite(opacity)
                    || opacity < 0.0 || opacity > 1.0) {
                    return setError(err,
                                    QStringLiteral("opacity must be from 0 to 1")),
                           QJsonObject();
                }
            }

            QJsonObject merged = m_window->m_tcBurnIn.toJson();
            for (auto it = value.constBegin(); it != value.constEnd(); ++it)
                merged.insert(it.key(), it.value());
            const TimecodeBurnInSettings updated =
                TimecodeBurnInSettings::fromJson(merged);
            m_window->commitTimecodeBurnInSettings(
                updated, QStringLiteral("タイムコード焼き込み (MCP)"));
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("option"), option},
                {QStringLiteral("value"), timecodeBurnInForMcp(updated)}
            };
        })
    }, setProjectOptionOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("export_video"),
        QStringLiteral("audioOnly=true は m4a / wav / mp3 の音声のみを同期で書き出し、ok と outputPath を返す (jobId なし)。映像設定は無視して warnings を返す。通常は現在のタイムラインを動画ファイルへ非同期で書き出す。tools/call はジョブ投入後すぐに jobId を返し、完了は get_export_status で確認する。width / height / fps の省略時は現在のプロジェクト設定を使い、videoBitrate / audioBitrate は kbps (既定 10000 / 192)、videoCodec / audioCodec は ffmpeg のエンコーダ名 (既定 libx264 / aac)。音声はトリム・分割・並べ替え・音量・ミュートを反映したタイムラインのミックスを ffmpeg で作ってから多重化する (ffmpeg が PATH に無いと単純な 1 クリップ構成以外は failed になる)。autoLoudness / targetLufs を省略すると、preset 指定時はそのプリセットの自動ラウドネス設定に従う (audioOnly=true では行わない)。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("metadata"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("object")},
                {QStringLiteral("additionalProperties"), false},
                {QStringLiteral("properties"), QJsonObject{
                    {QStringLiteral("title"), QJsonObject{{"type", "string"}}},
                    {QStringLiteral("author"), QJsonObject{{"type", "string"}}},
                    {QStringLiteral("copyright"), QJsonObject{{"type", "string"}}},
                    {QStringLiteral("comment"), QJsonObject{{"type", "string"}}}
                }}
            }},
            {QStringLiteral("preset"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
            {QStringLiteral("outputPath"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")}
            }},
            {QStringLiteral("keepAlpha"), QJsonObject{
                {QStringLiteral("description"), QStringLiteral("ProRes 4444 / 4444 XQ または VP9 でアルファチャンネルを保持")},
                {QStringLiteral("type"), QStringLiteral("boolean")},
                {QStringLiteral("default"), false}
            }},
            {QStringLiteral("proresProfile"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 0}, {QStringLiteral("maximum"), 5},
                {QStringLiteral("default"), 1},
                {QStringLiteral("description"), QStringLiteral("ProRes プロファイル。省略時は既存の既定値 1")}
            }},
            {QStringLiteral("audioOnly"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("boolean")},
                {QStringLiteral("default"), false}
            }},
            {QStringLiteral("width"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 2}
            }},
            {QStringLiteral("height"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 2}
            }},
            {QStringLiteral("fps"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("exclusiveMinimum"), 0}
            }},
            {QStringLiteral("videoCodec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")}
            }},
            {QStringLiteral("rateControl"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), QJsonArray{QStringLiteral("bitrate"), QStringLiteral("crf")}}
            }},
            {QStringLiteral("crf"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), -1},
                {QStringLiteral("maximum"), 63},
                {QStringLiteral("description"), QStringLiteral("品質。-1 は既定、H.264/H.265 は 0..51、AV1 は 0..63")}
            }},
            {QStringLiteral("videoBitrate"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 1},
                {QStringLiteral("description"), QStringLiteral("kbps")}
            }},
            {QStringLiteral("audioCodec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("description"), QStringLiteral("ffmpeg の音声エンコーダ名。既定 aac")}
            }},
            {QStringLiteral("audioBitrate"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 1},
                {QStringLiteral("description"), QStringLiteral("kbps。既定 192")}
            }},
            {QStringLiteral("autoLoudness"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("boolean")},
                {QStringLiteral("description"), QStringLiteral("音声を自動ラウドネス正規化する。省略時は preset の設定に従い、preset が無ければ OFF。audioOnly=true では自動ラウドネスを行わず、true の指定はエラー")}
            }},
            {QStringLiteral("targetLufs"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("minimum"), -70},
                {QStringLiteral("maximum"), -1},
                {QStringLiteral("description"), QStringLiteral("自動ラウドネスの目標 LUFS。省略時は preset の値、無ければ -14")}
            }}
        }, {QStringLiteral("outputPath")}),
        guardedWrite(QStringLiteral("export_video"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("outputPath"),
                                         QStringLiteral("metadata"),
                                         QStringLiteral("preset"),
                                         QStringLiteral("keepAlpha"),
                                         QStringLiteral("proresProfile"),
                                         QStringLiteral("audioOnly"),
                                         QStringLiteral("width"),
                                         QStringLiteral("height"),
                                         QStringLiteral("fps"),
                                         QStringLiteral("videoCodec"),
                                         QStringLiteral("videoBitrate"),
                                         QStringLiteral("rateControl"),
                                         QStringLiteral("crf"),
                                         QStringLiteral("audioCodec"),
                                         QStringLiteral("audioBitrate"),
                                         QStringLiteral("autoLoudness"),
                                         QStringLiteral("targetLufs")}, err))
                return {};

            if (args.contains("metadata") && !args.value("metadata").isObject())
                return setError(err, QStringLiteral("metadata はオブジェクトで指定してください")), QJsonObject{};
            const QJsonObject metadata = args.value("metadata").toObject();
            if (!rejectUnknownArguments(metadata, {QStringLiteral("title"), QStringLiteral("author"),
                    QStringLiteral("copyright"), QStringLiteral("comment")}, err)) return {};
            for (auto it = metadata.constBegin(); it != metadata.constEnd(); ++it)
                if (!it.value().isString())
                    return setError(err, QStringLiteral("metadata の値は文字列で指定してください")), QJsonObject{};

            QString outputPath;
            if (!requiredString(args, QStringLiteral("outputPath"),
                                &outputPath, err)) {
                if (err)
                    *err = QStringLiteral("outputPath は必須です");
                return {};
            }
            outputPath = outputPath.trimmed();
            if (outputPath.isEmpty())
                return setError(err, QStringLiteral("outputPath は必須です")),
                       QJsonObject();

            const QFileInfo outputInfo(outputPath);
            if (!outputInfo.absoluteDir().exists()) {
                return setError(err,
                                QStringLiteral("出力先の親ディレクトリが存在しません: %1")
                                    .arg(outputInfo.absoluteDir().absolutePath())),
                       QJsonObject();
            }
            if (!m_window || !timeline())
                return setError(err, QStringLiteral("エディタまたはタイムラインを利用できません")),
                       QJsonObject();
            if (timeline()->totalDuration() <= 0.0)
                return setError(err, QStringLiteral("タイムラインが空です。import_media で素材を追加してください")),
                       QJsonObject();

            ExportConfig baseConfig;
            baseConfig.width = qMax(2, m_window->m_projectConfig.width);
            baseConfig.height = qMax(2, m_window->m_projectConfig.height);
            baseConfig.fps = qMax(1, m_window->m_projectConfig.fps);
            QString presetName;
            if (args.contains(QStringLiteral("preset"))) {
                if (!requiredString(args, QStringLiteral("preset"), &presetName, err)) return {};
                if (!ExportUserPresets::resolve(presetName, &baseConfig, err)) return {};
            }
            if (args.contains(QStringLiteral("keepAlpha")) && !args.value(QStringLiteral("keepAlpha")).isBool())
                return setError(err, QStringLiteral("keepAlpha は真偽値で指定してください")), QJsonObject();
            const bool keepAlpha = args.value(QStringLiteral("keepAlpha")).toBool(baseConfig.keepAlpha);
            int proresProfile = baseConfig.proresProfile >= 0 ? baseConfig.proresProfile : 1;
            if (args.contains(QStringLiteral("proresProfile"))) {
                const auto value = args.value(QStringLiteral("proresProfile"));
                const double number = value.toDouble(-1);
                if (!value.isDouble() || !std::isfinite(number) || std::floor(number) != number
                    || number < 0 || number > 5)
                    return setError(err, QStringLiteral("proresProfile は 0..5 の整数で指定してください")), QJsonObject();
                proresProfile = static_cast<int>(number);
            }
            if (keepAlpha && args.value(QStringLiteral("audioOnly")).toBool(baseConfig.audioOnly))
                return setError(err, QStringLiteral("音声のみの書き出しではアルファを保持できません")), QJsonObject();
            if (args.contains(QStringLiteral("audioOnly")) && !args.value(QStringLiteral("audioOnly")).isBool())
                return setError(err, QStringLiteral("audioOnly は真偽値で指定してください")), QJsonObject();
            const bool hasExplicitAutoLoudness = args.contains(QStringLiteral("autoLoudness"));
            if (hasExplicitAutoLoudness && !args.value(QStringLiteral("autoLoudness")).isBool())
                return setError(err, QStringLiteral("autoLoudness は真偽値で指定してください")), QJsonObject();
            const bool explicitAutoLoudness = args.value(QStringLiteral("autoLoudness")).toBool(false);
            const bool hasExplicitTargetLufs = args.contains(QStringLiteral("targetLufs"));
            double explicitTargetLufs = 0.0;
            if (hasExplicitTargetLufs) {
                const QJsonValue value = args.value(QStringLiteral("targetLufs"));
                explicitTargetLufs = value.toDouble(0.0);
                if (!value.isDouble() || !std::isfinite(explicitTargetLufs)
                    || explicitTargetLufs < -70.0 || explicitTargetLufs > -1.0)
                    return setError(err, QStringLiteral("targetLufs は -70 から -1 の数値で指定してください")), QJsonObject();
            }
            const bool audioOnlyRequested = args.value(QStringLiteral("audioOnly")).toBool(baseConfig.audioOnly);
            if (audioOnlyRequested && hasExplicitAutoLoudness && explicitAutoLoudness)
                return setError(err, QStringLiteral("音声のみの書き出しでは autoLoudness=true を指定できません")), QJsonObject();
            if (audioOnlyRequested) {
                ExportConfig config = baseConfig;
                config.audioOnly = true;
                // MCP の audioOnly は自動ラウドネスを行わない (Wave 10 利用者判断 7 の例外。基点は preset の ON を尊重して測定していた)。
                // 明示 true は上で拒否済み。GUI の exportAudioOnly は変えない。
                config.autoLoudness = false;
                if (hasExplicitTargetLufs) config.targetLufs = explicitTargetLufs;
                config.outputPath = outputPath;
                config.container = outputInfo.suffix().toLower();
                config.audioCodec = ExportConfig::audioCodecForContainer(config.container);
                if (config.audioCodec.isEmpty())
                    return setError(err, QStringLiteral("音声の書き出し先には .m4a / .wav / .mp3 を指定してください")), QJsonObject();
                if (!positiveInteger(args, QStringLiteral("audioBitrate"), config.audioBitrate, &config.audioBitrate, err))
                    return {};
                if (args.contains(QStringLiteral("audioCodec"))
                    && (!args.value(QStringLiteral("audioCodec")).isString()
                        || args.value(QStringLiteral("audioCodec")).toString() != config.audioCodec))
                    return setError(err, QStringLiteral("音声コーデックはコンテナに対応する %1 を指定してください").arg(config.audioCodec)), QJsonObject();
                QJsonArray warnings;
                for (const QString &key : {QStringLiteral("width"), QStringLiteral("height"), QStringLiteral("fps"),
                        QStringLiteral("videoCodec"), QStringLiteral("videoBitrate"), QStringLiteral("rateControl"), QStringLiteral("crf")}) {
                    if (args.contains(key))
                        warnings.append(QStringLiteral("音声のみの書き出しでは %1 は無視されます").arg(key));
                }
                if (!m_window->exportAudioOnly(config, err)) return {};
                QJsonObject result{{QStringLiteral("ok"), true}, {QStringLiteral("outputPath"), outputPath}};
                if (!presetName.isEmpty()) result.insert(QStringLiteral("preset"), presetName);
                if (!warnings.isEmpty()) result.insert(QStringLiteral("warnings"), warnings);
                return result;
            }

            const int defaultWidth = baseConfig.width;
            const int defaultHeight = baseConfig.height;
            const double defaultFps = baseConfig.fps;
            int width = defaultWidth;
            int height = defaultHeight;
            if (!positiveInteger(args, QStringLiteral("width"), defaultWidth,
                                 &width, err)
                || !positiveInteger(args, QStringLiteral("height"), defaultHeight,
                                    &height, err))
                return {};
            if (width < 2 || height < 2)
                return setError(err, QStringLiteral("width と height は 2 以上で指定してください")),
                       QJsonObject();

            double fps = defaultFps;
            if (!positiveFiniteNumber(args, QStringLiteral("fps"), defaultFps,
                                      &fps, err))
                return {};

            // ProjectConfig が保持する書き出し設定は現状サイズと fps までなので、
            // codec / bitrate は ExportConfig と同じ既定値を使う。
            QString videoCodec = baseConfig.videoCodec;
            if (args.contains(QStringLiteral("videoCodec"))) {
                const QJsonValue value = args.value(QStringLiteral("videoCodec"));
                if (!value.isString() || value.toString().trimmed().isEmpty())
                    return setError(err, QStringLiteral("videoCodec は空でない文字列で指定してください")),
                           QJsonObject();
                videoCodec = value.toString().trimmed();
            }

            const QString alphaError = RenderQueue::alphaExportError(QJsonObject{
                {QStringLiteral("keepAlpha"), keepAlpha},
                {QStringLiteral("videoCodec"), videoCodec},
                {QStringLiteral("proresProfile"), proresProfile}});
            if (!alphaError.isEmpty()) return setError(err, alphaError), QJsonObject();

            QString rateControl = baseConfig.rateControl == ExportConfig::RateControl::Crf
                ? QStringLiteral("crf") : QStringLiteral("bitrate");
            if (args.contains(QStringLiteral("rateControl"))) {
                const QJsonValue value = args.value(QStringLiteral("rateControl"));
                if (!value.isString() || (value.toString() != QStringLiteral("bitrate")
                    && value.toString() != QStringLiteral("crf")))
                    return setError(err, QStringLiteral("rateControl は bitrate または crf で指定してください")), QJsonObject();
                rateControl = value.toString();
            }
            int crf = baseConfig.crf;
            if (args.contains(QStringLiteral("crf"))) {
                const QJsonValue value = args.value(QStringLiteral("crf"));
                const double number = value.toDouble(-2);
                const int maximum = videoCodec.contains(QStringLiteral("av1")) ? 63 : 51;
                if (!value.isDouble() || !std::isfinite(number) || std::floor(number) != number
                    || number < -1 || number > maximum)
                    return setError(err, QStringLiteral("crf は -1 または 0..%1 の整数で指定してください").arg(maximum)), QJsonObject();
                crf = static_cast<int>(number);
            }

            int videoBitrate = baseConfig.videoBitrate; // kbps。ExportConfig の既定値と合わせる。
            if (!positiveInteger(args, QStringLiteral("videoBitrate"),
                                 videoBitrate, &videoBitrate, err))
                return {};

            QString audioCodec = baseConfig.audioCodec;
            if (args.contains(QStringLiteral("audioCodec"))) {
                const QJsonValue value = args.value(QStringLiteral("audioCodec"));
                if (!value.isString() || value.toString().trimmed().isEmpty())
                    return setError(err, QStringLiteral("audioCodec は空でない文字列で指定してください")),
                           QJsonObject();
                audioCodec = value.toString().trimmed();
            }
            int audioBitrate = baseConfig.audioBitrate; // kbps。ExportConfig の既定値と合わせる。
            if (!positiveInteger(args, QStringLiteral("audioBitrate"),
                                 audioBitrate, &audioBitrate, err))
                return {};

            RenderQueue* queue = ensureRenderQueue(err);
            if (!queue)
                return {};

            RenderJob job;
            job.uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
            job.name = QFileInfo(outputPath).fileName();
            if (job.name.isEmpty())
                job.name = outputPath;
            // projectFilePath は RenderQueue の音声 mux 元を兼ねる。MCP のプロジェクト
            // パスは常にプロジェクト JSON で音声ソースにならないので渡さない (空なら
            // RenderQueue は V1 先頭クリップの元音声へフォールバックする)。タイムラインの
            // 音声ミックスが必要なら、下の遅延ステップでそのパスを入れる。
            job.projectFilePath.clear();
            job.outputPath = outputPath;
            job.width = width;
            job.height = height;
            job.codec = videoCodec;
            job.bitrateBps = static_cast<qint64>(videoBitrate) * 1000;
            job.startUs = 0;
            job.endUs = 0;
            job.timeline = timeline();
            const double loudnessGainDb = exporter_loudnessGainDb();
            job.loudnessGainDb = loudnessGainDb;
            job.exportConfig = QJsonObject{
                {QStringLiteral("width"), width},
                {QStringLiteral("height"), height},
                {QStringLiteral("fps"), fps},
                {QStringLiteral("videoCodec"), videoCodec},
                {QStringLiteral("videoBitrate"), videoBitrate},
                {QStringLiteral("audioCodec"), audioCodec},
                {QStringLiteral("audioBitrate"), audioBitrate},
                {QStringLiteral("loudnessGainDb"), loudnessGainDb}
            };
            if (!presetName.isEmpty()) {
                // Preserve all preset options, then apply the validated explicit overrides.
                QJsonObject merged = ExportUserPresets::toJson(baseConfig);
                for (auto it = job.exportConfig.constBegin(); it != job.exportConfig.constEnd(); ++it)
                    merged.insert(it.key(), it.value());
                merged.insert(QStringLiteral("audioOnly"), false);
                merged.insert(QStringLiteral("rateControl"), rateControl);
                merged.insert(QStringLiteral("crf"), crf);
                merged.insert(QStringLiteral("hdrMode"), baseConfig.hdrSettings.mode);
                merged.insert(QStringLiteral("hdrMasterMinLum"), baseConfig.hdrSettings.masterDisplayLuminanceMin);
                merged.insert(QStringLiteral("hdrMasterMaxLum"), baseConfig.hdrSettings.masterDisplayLuminanceMax);
                merged.insert(QStringLiteral("hdrMaxCll"), baseConfig.hdrSettings.maxCll);
                merged.insert(QStringLiteral("hdrMaxFall"), baseConfig.hdrSettings.maxFall);
                job.exportConfig = merged;
            }
            // autoLoudness: 明示 > preset (merged に入った値) > false。targetLufs: 明示 > preset > 既定。
            const bool resolvedAutoLoudness = hasExplicitAutoLoudness
                ? explicitAutoLoudness
                : job.exportConfig.value(QStringLiteral("autoLoudness")).toBool(false);
            if (resolvedAutoLoudness)
                job.exportConfig.insert(QStringLiteral("autoLoudness"), true);
            else if (hasExplicitAutoLoudness)
                job.exportConfig.insert(QStringLiteral("autoLoudness"), false);
            else
                job.exportConfig.remove(QStringLiteral("autoLoudness"));
            if (hasExplicitTargetLufs)
                job.exportConfig.insert(QStringLiteral("targetLufs"), explicitTargetLufs);
            else if (resolvedAutoLoudness && !job.exportConfig.contains(QStringLiteral("targetLufs")))
                job.exportConfig.insert(QStringLiteral("targetLufs"), baseConfig.targetLufs);
            for (auto it = metadata.constBegin(); it != metadata.constEnd(); ++it) {
                if (it.value().toString().isEmpty()) job.exportConfig.remove(it.key());
                else job.exportConfig.insert(it.key(), it.value());
            }
            if (keepAlpha || args.contains(QStringLiteral("keepAlpha")))
                job.exportConfig.insert(QStringLiteral("keepAlpha"), keepAlpha);
            if (args.contains(QStringLiteral("proresProfile")) || keepAlpha)
                job.exportConfig.insert(QStringLiteral("proresProfile"), proresProfile);
            if (rateControl != QStringLiteral("bitrate"))
                job.exportConfig.insert(QStringLiteral("rateControl"), rateControl);
            if (crf != -1)
                job.exportConfig.insert(QStringLiteral("crf"), crf);
            job.exportConfig.insert(
                QStringLiteral("timecodeBurnIn"),
                m_window->m_tcBurnIn.toJson());

            // ライブ Timeline を渡す経路は GUI の表示内容をそのまま使うため、
            // RenderQueue のワーカー開始前に MainWindow 側の補助データを同期する。
            // マットは Timeline の trackMatteEntries() が SSOT なので同期しない。
            m_window->syncProjectLightingToTimeline();
            queue->setAcesPipeline(m_window->m_acesPipeline);
            queue->setLoudnessGainDb(loudnessGainDb);
            m_exportJobObservations.insert(job.uuid,
                                           ExportJobObservation{
                                               QStringLiteral("queued"), 0, QString()});

            // 音声ミックス (ffmpeg 同期実行) と start() は tools/call の中では走らせない。
            // jobId を先に返し、GUI イベントループでミックスを作ってからジョブを投入する。
            // それまで get_export_status は観測テーブルの queued を返す。
            const QPointer<RenderQueue> queueGuard(queue);
            const QPointer<MainWindow> windowGuard(m_window);
            const QString jobId = job.uuid;
            QTimer::singleShot(0, m_window, [this, queueGuard, windowGuard, job, jobId, audioBitrate]() mutable {
                if (!queueGuard || !windowGuard || windowGuard->m_mcpTools != this)
                    return;
                if (job.exportConfig.value(QStringLiteral("autoLoudness")).toBool(false)) {
                    // Same exclusion as the GUI: auto loudness builds its own AAC intermediate (or the
                    // silent track for an empty audio sequence), so the ordinary mix is not made. Any
                    // mix failure sets loudnessAutoError and addJob rejects the job (status failed).
                    // The mix and measurement run on a worker (prepareJobAsync) so the GUI thread keeps
                    // answering get_export_status, which reports "queued" until addJob. Edits made while
                    // preparing are not rejected: audio is the plan snapshot, video is the live Timeline.
                    loudnessauto::prepareJobAsync(std::move(job),
                        [this, queueGuard, windowGuard](RenderJob prepared, const QString &) {
                            if (!queueGuard || !windowGuard || windowGuard->m_mcpTools != this) {
                                // The owner went away while the worker ran: delete the audio
                                // intermediates it registered (ownedTempFiles is process-wide).
                                if (queueGuard) {
                                    queueGuard->removeTempFiles(&prepared);
                                } else {
                                    RenderQueue orphan;
                                    orphan.removeTempFiles(&prepared);
                                }
                                return;
                            }
                            queueGuard->addJob(prepared);
                            queueGuard->start();
                        },
                        [] { return false; });
                    return;
                } else {
                    QString audioMixError;
                    const QString audioMixPath = windowGuard->prepareExportAudioMix(&audioMixError, audioBitrate);
                    if (!audioMixError.isEmpty()) {
                        ExportJobObservation& observation = m_exportJobObservations[jobId];
                        observation.status = QStringLiteral("failed");
                        observation.error = audioMixError;
                        return;
                    }
                    if (!audioMixPath.isEmpty()) {
                        // The mix is a per-job intermediate: let RenderQueue delete it at job end.
                        RenderQueue::addTempFile(job.exportConfig, audioMixPath);
                        RenderQueue::setIntermediateProjectFile(job, audioMixPath);
                    }
                }
                queueGuard->addJob(job);
                queueGuard->start();
            });

            QJsonObject result{
                {QStringLiteral("ok"), true},
                {QStringLiteral("jobId"), job.uuid},
                {QStringLiteral("status"), QStringLiteral("queued")},
                {QStringLiteral("progress"), 0},
                {QStringLiteral("outputPath"), outputPath},
                {QStringLiteral("width"), width},
                {QStringLiteral("height"), height},
                {QStringLiteral("fps"), fps},
                {QStringLiteral("videoCodec"), videoCodec},
                {QStringLiteral("videoBitrate"), videoBitrate},
                {QStringLiteral("audioCodec"), audioCodec},
                {QStringLiteral("audioBitrate"), audioBitrate}
            };
            if (!presetName.isEmpty()) result.insert(QStringLiteral("preset"), presetName);
            return result;
        })
    }, exportVideoOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("import_media"),
        QStringLiteral("ダイアログを開かずに素材を指定トラックへ取り込む。trackIndex は映像・音声で同じ番号のトラックペアを指し、存在しなければ両方を作成する (0-based、既定 0)。startSec 省略時は指定した映像トラックの末尾に追記し、音声も同じ開始時刻に置く。startSec 指定時は既存クリップと重なる位置には配置せずエラーで拒否する (丸めない)。kind 既定 auto はファイルのストリーム構成で決め、映像の無いファイル (BGM / ナレーション) は音声トラックだけへ置く。video / audio で片側だけ取り込める。映像と音声の組は既存のGUI経路と同じlinkGroupでリンクし、Undo 1 回で取り消せる。動画/音声として開けないファイルはエラー。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("filePath"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")}
            }},
            {QStringLiteral("kind"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), QJsonArray{
                    QStringLiteral("auto"), QStringLiteral("video"), QStringLiteral("audio")
                }},
                {QStringLiteral("default"), QStringLiteral("auto")},
                {QStringLiteral("description"),
                 QStringLiteral("auto: 映像があれば V/A の組、無ければ音声だけ。video: 映像だけ。audio: 音声だけ (BGM やナレーションの追加)。省略時は auto")}
            }},
            {QStringLiteral("trackIndex"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 0},
                {QStringLiteral("default"), 0},
                {QStringLiteral("description"),
                 QStringLiteral("映像・音声で同じ番号の 0-based トラック番号。存在しなければ両方を作成する。省略時は 0")}
            }},
            {QStringLiteral("startSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("description"),
                 QStringLiteral("タイムライン絶対時刻 (秒)。省略時は指定映像トラックの末尾に追記し、音声も同じ開始時刻に置く。既存クリップと重なる場合はエラーで拒否する (丸めない)")}
            }}
        }, {QStringLiteral("filePath")}),
        guardedWrite(QStringLiteral("import_media"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("filePath"),
                                         QStringLiteral("trackIndex"),
                                         QStringLiteral("startSec"),
                                         QStringLiteral("kind")}, err))
                return {};
            QString filePath;
            if (!requiredString(args, QStringLiteral("filePath"), &filePath, err))
                return {};
            if (filePath.isEmpty())
                return setError(err, QStringLiteral("ファイルが見つかりません: %1").arg(filePath)),
                       QJsonObject();
            Timeline::ImportMediaKind importKind = Timeline::ImportMediaKind::Auto;
            if (args.contains(QStringLiteral("kind"))) {
                const QJsonValue kindValue = args.value(QStringLiteral("kind"));
                const QString kind = kindValue.isString() ? kindValue.toString() : QString();
                if (kind == QStringLiteral("auto"))
                    importKind = Timeline::ImportMediaKind::Auto;
                else if (kind == QStringLiteral("video"))
                    importKind = Timeline::ImportMediaKind::VideoOnly;
                else if (kind == QStringLiteral("audio"))
                    importKind = Timeline::ImportMediaKind::AudioOnly;
                else
                    return setError(err, QStringLiteral("kind must be auto, video or audio")),
                           QJsonObject();
            }
            int trackIndex = 0;
            if (!nonNegativeInteger(args, QStringLiteral("trackIndex"), 0,
                                    &trackIndex, err))
                return {};
            double startSec = -1.0;
            if (args.contains(QStringLiteral("startSec"))) {
                if (!requiredFiniteNumber(args, QStringLiteral("startSec"),
                                          &startSec, err))
                    return {};
                if (startSec < 0.0)
                    return setError(err, QStringLiteral("startSec must be non-negative")),
                           QJsonObject();
            }
            if (!m_window || !timeline())
                return setError(err, QStringLiteral("editor not available")), QJsonObject();

            Timeline::MediaImportResult importResult;
            if (!timeline()->importMedia(filePath, trackIndex, startSec,
                                         &importResult, err, importKind))
                return {};

            QJsonArray addedClips;
            const auto appendClip = [&addedClips](const QString &kind,
                                                   int track,
                                                   int index,
                                                   double start,
                                                   double duration) {
                if (track < 0 || index < 0)
                    return;
                addedClips.append(QJsonObject{
                    {QStringLiteral("kind"), kind},
                    {QStringLiteral("trackIndex"), track},
                    {QStringLiteral("clipIndex"), index},
                    {QStringLiteral("startSec"), start},
                    {QStringLiteral("durationSec"), duration}
                });
            };
            appendClip(QStringLiteral("video"), importResult.videoTrackIndex,
                       importResult.videoClipIndex, importResult.videoStartSec,
                       importResult.durationSec);
            appendClip(QStringLiteral("audio"), importResult.audioTrackIndex,
                       importResult.audioClipIndex, importResult.audioStartSec,
                       importResult.durationSec);

            m_window->hideWelcomeScreen();
            m_window->updateStatusInfo();
            m_window->updateEditActions();
            QJsonObject response{
                {QStringLiteral("ok"), true},
                {QStringLiteral("clips"), addedClips}
            };
            if (!addedClips.isEmpty()) {
                const QJsonObject first = addedClips.first().toObject();
                response.insert(QStringLiteral("kind"), first.value(QStringLiteral("kind")));
                response.insert(QStringLiteral("trackIndex"),
                                first.value(QStringLiteral("trackIndex")));
                response.insert(QStringLiteral("clipIndex"),
                                first.value(QStringLiteral("clipIndex")));
                response.insert(QStringLiteral("startSec"),
                                first.value(QStringLiteral("startSec")));
                response.insert(QStringLiteral("durationSec"),
                                first.value(QStringLiteral("durationSec")));
            }
            return response;
        })
    }, importMediaOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("save_project"),
        QStringLiteral("プロジェクトを指定パスへ保存する。path 省略時は既存の保存先へ上書きし、未保存プロジェクトではエラーを返す。ダイアログは開かない。"),
        objectSchema(QJsonObject{
            {QStringLiteral("path"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")}
            }}
        }),
        guardedWrite(QStringLiteral("save_project"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("path")}, err))
                return {};
            if (!m_window)
                return setError(err, QStringLiteral("editor not available")), QJsonObject();
            QString path = m_window->m_projectFilePath;
            if (args.contains(QStringLiteral("path"))) {
                if (!requiredString(args, QStringLiteral("path"), &path, err))
                    return {};
            }
            if (path.trimmed().isEmpty())
                return setError(err, QStringLiteral("保存先のパスを指定してください")),
                       QJsonObject();

            QString saveError;
            if (!m_window->saveProjectToPath(path, &saveError))
                return setError(err, saveError), QJsonObject();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("path"), m_window->m_projectFilePath}
            };
        })
    }, saveProjectOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("open_project"),
        QStringLiteral("指定パスのプロジェクトを読み込む。ダイアログや未保存変更の確認は行わない。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("path"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")}
            }}
        }, {QStringLiteral("path")}),
        guardedWrite(QStringLiteral("open_project"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("path")}, err))
                return {};
            QString path;
            if (!requiredString(args, QStringLiteral("path"), &path, err))
                return {};
            if (!m_window)
                return setError(err, QStringLiteral("editor not available")), QJsonObject();

            QString openError;
            if (!m_window->openProjectFromPath(
                    path, &openError, /*promptForMissingMedia=*/false))
                return setError(err, openError), QJsonObject();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("path"), m_window->m_projectFilePath}
            };
        })
    }, openProjectOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("add_track"),
        QStringLiteral("映像または音声トラックを末尾に追加する。1回のUndoで戻せる。"),
        schemaWithRequired(QJsonObject{{QStringLiteral("kind"),
            trackSelectorProperties().value(QStringLiteral("kind"))}}, {QStringLiteral("kind")}),
        guardedWrite(QStringLiteral("add_track"),
            [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("kind")}, err)) return {};
            QString kind;
            if (!requiredString(args, QStringLiteral("kind"), &kind, err)) return {};
            if (kind != QStringLiteral("video") && kind != QStringLiteral("audio"))
                return setError(err, QStringLiteral("kind must be video or audio")), QJsonObject{};
            auto *currentTimeline = timeline();
            if (!m_window || !currentTimeline)
                return setError(err, QStringLiteral("editor not available")), QJsonObject{};
            const bool audio = kind == QStringLiteral("audio");
            if (audio) currentTimeline->addAudioTrack();
            else currentTimeline->addVideoTrack();
            const int count = audio ? currentTimeline->audioTrackCount() : currentTimeline->videoTrackCount();
            syncSelectionAfterEdit();
            return QJsonObject{{QStringLiteral("ok"), true},
                {QStringLiteral("trackIndex"), count - 1}, {QStringLiteral("trackCount"), count}};
        })
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
        {QStringLiteral("trackCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("ok"), QStringLiteral("trackIndex"), QStringLiteral("trackCount")})));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("remove_track"),
        QStringLiteral("指定トラックと全クリップを削除する。最後の1本とロック中は拒否。1回のUndoで戻せる。"),
        schemaWithRequired(trackSelectorProperties(), {QStringLiteral("kind"), QStringLiteral("trackIndex")}),
        guardedWrite(QStringLiteral("remove_track"),
            [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("kind"), QStringLiteral("trackIndex")}, err)) return {};
            TrackTarget target;
            auto *currentTimeline = timeline();
            if (!readTrackTarget(args, m_window, currentTimeline, &target, err)) return {};
            const bool audio = target.kind == TrackKind::Audio;
            if (!currentTimeline->removeTrack(audio, target.trackIndex, err)) return {};
            syncSelectionAfterEdit();
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("trackCount"),
                audio ? currentTimeline->audioTrackCount() : currentTimeline->videoTrackCount()}};
        })
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("trackCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("ok"), QStringLiteral("trackCount")})));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("move_track"),
        QStringLiteral("指定トラックを同じ種類の指定位置へ移動する。1回のUndoで戻せる。"),
        schemaWithRequired(mergedProperties(trackSelectorProperties(), QJsonObject{
            {QStringLiteral("newTrackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 0}}}}),
            {QStringLiteral("kind"), QStringLiteral("trackIndex"), QStringLiteral("newTrackIndex")}),
        guardedWrite(QStringLiteral("move_track"),
            [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                    QStringLiteral("newTrackIndex")}, err)) return {};
            TrackTarget target;
            auto *currentTimeline = timeline();
            if (!readTrackTarget(args, m_window, currentTimeline, &target, err)) return {};
            int destination = -1;
            if (!args.contains(QStringLiteral("newTrackIndex")))
                return setError(err, QStringLiteral("newTrackIndex is required")), QJsonObject{};
            if (!nonNegativeInteger(args, QStringLiteral("newTrackIndex"), -1, &destination, err)) return {};
            if (!currentTimeline->moveTrack(target.kind == TrackKind::Audio, target.trackIndex, destination, err)) return {};
            syncSelectionAfterEdit();
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("trackIndex"), destination}};
        })
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("ok"), QStringLiteral("trackIndex")})));

    QJsonObject trackPropertyInputs = trackPropertiesSchema();
    trackPropertyInputs.remove(QStringLiteral("index"));
    trackPropertyInputs.remove(QStringLiteral("locked"));
    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_track_property"),
        QStringLiteral("トラックの名前・色・再生フラグを設定。名前・色・再生フラグはまとめて 1 回の Undo。空の名前・色で既定に戻す。"),
        schemaWithRequired(mergedProperties(trackSelectorProperties(), trackPropertyInputs),
                           {QStringLiteral("kind"), QStringLiteral("trackIndex")}),
        guardedWrite(QStringLiteral("set_track_property"),
            [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                    QStringLiteral("name"), QStringLiteral("color"), QStringLiteral("muted"),
                    QStringLiteral("solo"), QStringLiteral("hidden")}, err)) return {};
            TrackTarget target;
            Timeline *currentTimeline = timeline();
            if (!readTrackTarget(args, m_window, currentTimeline, &target, err)) return {};
            for (const QString &key : {QStringLiteral("name"), QStringLiteral("color")}) {
                if (args.contains(key) && !args.value(key).isString())
                    return setError(err, key + QStringLiteral(" must be a string")), QJsonObject{};
            }
            for (const QString &key : {QStringLiteral("muted"), QStringLiteral("solo"), QStringLiteral("hidden")}) {
                if (args.contains(key) && !args.value(key).isBool())
                    return setError(err, key + QStringLiteral(" must be a boolean")), QJsonObject{};
            }
            QString name = args.contains(QStringLiteral("name"))
                ? args.value(QStringLiteral("name")).toString() : target.track->customName;
            QColor color = target.track->color;
            if (args.contains(QStringLiteral("color"))) {
                const QString text = args.value(QStringLiteral("color")).toString();
                bool valid = text.isEmpty() || (text.size() == 7 && text.startsWith(QLatin1Char('#')));
                for (int i = 1; valid && i < text.size(); ++i)
                    valid = QStringLiteral("0123456789abcdefABCDEF").contains(text.at(i));
                if (!valid) return setError(err, QStringLiteral("color must be #RRGGBB or empty")), QJsonObject{};
                color = text.isEmpty() ? QColor{} : QColor(text);
            }
            // US-2106: flags first, so the appearance undo point holds the new flags.
            const bool appearanceChanged = name != target.track->customName || color != target.track->color;
            const bool flagsChanged =
                (args.contains(QStringLiteral("muted")) && args.value(QStringLiteral("muted")).toBool() != target.track->isMuted())
                || (args.contains(QStringLiteral("solo")) && args.value(QStringLiteral("solo")).toBool() != target.track->isSolo())
                || (args.contains(QStringLiteral("hidden")) && args.value(QStringLiteral("hidden")).toBool() != target.track->isHidden());
            if (flagsChanged) {
                // The whole set: a track missing from the arrays is reset to defaults.
                QJsonObject flags = currentTimeline->trackFlagsToJson();
                const QString kind = target.kindName;
                QJsonArray items = flags.value(kind).toArray();
                QJsonObject item = items.at(target.trackIndex).toObject();
                for (const QString &key : {QStringLiteral("muted"), QStringLiteral("solo"), QStringLiteral("hidden")})
                    if (args.contains(key)) item.insert(key, args.value(key));
                items[target.trackIndex] = item;
                flags.insert(kind, items);
                currentTimeline->applyTrackFlagsFromJson(flags);
            }
            if (!currentTimeline->setTrackAppearance(target.kind == TrackKind::Audio,
                    target.trackIndex, name, color, err)) return {};
            if (flagsChanged && !appearanceChanged)
                currentTimeline->saveUndoState(QStringLiteral("トラック設定 (MCP)"));
            const QJsonObject after = trackPropertiesToJson(target.track, target.trackIndex);
            syncSelectionAfterEdit();
            return QJsonObject{{QStringLiteral("ok"), true},
                {QStringLiteral("track"), after},
                {QStringLiteral("undoRecorded"), appearanceChanged || flagsChanged}};
        })
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("track"), outputSchemaOf(trackPropertiesSchema(),
            {QStringLiteral("index"), QStringLiteral("name"), QStringLiteral("color"),
             QStringLiteral("locked"), QStringLiteral("muted"), QStringLiteral("solo"), QStringLiteral("hidden")})},
        {QStringLiteral("undoRecorded"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
    }, {QStringLiteral("ok"), QStringLiteral("track"), QStringLiteral("undoRecorded")})));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_track_locked"),
        QStringLiteral("指定トラックの編集ロックを設定する。ロック中は split_clip / delete_clip / move_clip などのクリップ編集を拒否する。ロック変更は 1 回の Undo。"),
        schemaWithRequired(mergedProperties(trackSelectorProperties(), QJsonObject{
            {QStringLiteral("locked"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("boolean")},
                {QStringLiteral("description"),
                 QStringLiteral("true でロック、false で解除")}
            }}
        }), {QStringLiteral("kind"), QStringLiteral("trackIndex"),
             QStringLiteral("locked")}),
        guardedWrite(QStringLiteral("set_track_locked"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"),
                                         QStringLiteral("trackIndex"),
                                         QStringLiteral("locked")}, err)) {
                return {};
            }
            const QJsonValue lockedValue = args.value(QStringLiteral("locked"));
            if (!lockedValue.isBool())
                return setError(err, QStringLiteral("locked must be a boolean")),
                       QJsonObject();

            TrackTarget target;
            Timeline* currentTimeline = timeline();
            if (!readTrackTarget(args, m_window, currentTimeline, &target, err))
                return {};
            const bool locked = lockedValue.toBool();
            if (!currentTimeline->setTrackLocked(target.kind, target.trackIndex,
                                                 locked)) {
                return setError(err, QStringLiteral("track index is out of range")),
                       QJsonObject();
            }
            syncSelectionAfterEdit();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("kind"), target.kindName},
                {QStringLiteral("trackIndex"), target.trackIndex},
                {QStringLiteral("locked"), locked}
            };
        })
    }, setTrackLockedOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("select_clip"),
        QStringLiteral("指定クリップを選択する。kind / trackIndex 省略時は video トラック 0 (他のクリップ系ツールと同じ既定)。clipIndex は get_timeline の index。Timeline と MainWindow の両方の選択状態を GUI クリックと同じ規則で更新する。"),
        schemaWithRequired(clipProperties, {QStringLiteral("clipIndex")}),
        guardedWrite(QStringLiteral("select_clip"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"),
                                         QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex")}, err))
                return {};
            QString kind = QStringLiteral("video");
            if (args.contains(QStringLiteral("kind"))) {
                if (!args.value(QStringLiteral("kind")).isString())
                    return setError(err, QStringLiteral("kind must be video or audio")),
                           QJsonObject();
                kind = args.value(QStringLiteral("kind")).toString();
            }
            if (kind != QStringLiteral("video") && kind != QStringLiteral("audio"))
                return setError(err, QStringLiteral("kind must be video or audio")),
                       QJsonObject();
            if (!args.contains(QStringLiteral("clipIndex")))
                return setError(err, QStringLiteral("clipIndex is required")),
                       QJsonObject();
            int trackIndex = 0;
            int clipIndex = 0;
            if (!nonNegativeInteger(args, QStringLiteral("trackIndex"), 0,
                                    &trackIndex, err)
                || !nonNegativeInteger(args, QStringLiteral("clipIndex"), 0,
                                       &clipIndex, err))
                return {};
            if (!m_window || !timeline())
                return setError(err, QStringLiteral("editor not available")), QJsonObject();
            const bool audio = kind == QStringLiteral("audio");
            if (!timeline()->selectClipByIndex(audio, trackIndex, clipIndex, err))
                return {};

            // Timeline の通知が同値選択で省略されても MainWindow の追跡値を
            // 必ず同期させ、selectedVideoClipRef() が同じ対象を返すようにする。
            m_window->m_selectedVideoTrackIndex = audio ? -1 : trackIndex;
            m_window->m_selectedVideoClipIndexTracked = clipIndex;
            m_window->updateEditActions();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("kind"), kind},
                {QStringLiteral("trackIndex"), trackIndex},
                {QStringLiteral("clipIndex"), clipIndex}
            };
        })
    }, selectClipOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("clear_selection"),
        QStringLiteral("タイムライン上の選択をすべて解除する。"),
        objectSchema(),
        guardedWrite(QStringLiteral("clear_selection"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {}, err))
                return {};
            if (!m_window || !timeline())
                return setError(err, QStringLiteral("editor not available")), QJsonObject();
            timeline()->clearSelection();
            m_window->m_selectedVideoTrackIndex = -1;
            m_window->m_selectedVideoClipIndexTracked = -1;
            m_window->updateEditActions();
            return QJsonObject{{QStringLiteral("ok"), true}};
        })
    }, clearSelectionOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("run_command"),
        QStringLiteral("お気に入り登録可能なコマンドを id で実行する。危険度を返し、blocking のコマンドは allowBlocking:true のときだけ実行する。quit のコマンドは MCP から常に実行できない。タイムラインを変更する操作は、コマンド自身が undo を記録する場合だけ Ctrl+Z / undo ツールで戻せる。応答の undoRecorded で判定すること (ダイアログを開くコマンドは応答時点では false になり得る)。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("id"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")}
            }},
            {QStringLiteral("allowBlocking"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("boolean")},
                {QStringLiteral("default"), false}
            }}
        }, {QStringLiteral("id")}),
        guardedWrite(QStringLiteral("run_command"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("id"),
                                         QStringLiteral("allowBlocking")}, err))
                return {};
            QString id;
            if (!requiredString(args, QStringLiteral("id"), &id, err))
                return {};
            bool allowBlocking = false;
            if (args.contains(QStringLiteral("allowBlocking"))) {
                const QJsonValue allowBlockingValue =
                    args.value(QStringLiteral("allowBlocking"));
                if (!allowBlockingValue.isBool()) {
                    setError(err, QStringLiteral("allowBlocking は boolean で指定してください"));
                    return {};
                }
                allowBlocking = allowBlockingValue.toBool();
            }
            if (!m_window)
                return setError(err, QStringLiteral("editor not available")), QJsonObject();

            for (const auto& command : m_window->m_favoritableActions) {
                if (command.id != id)
                    continue;

                const QString risk = actionRiskToString(command.risk);
                // 危険度の拒否は enabled 判定より先に行う。終了は常に拒否し、
                // Blocking はユーザーが明示的に許可した場合だけ QAction を trigger する。
                if (command.risk == FavoritableActionRisk::Quit) {
                    setError(err, QStringLiteral("このコマンドはエディタを終了させるため MCP からは実行できません。"));
                    return {};
                }
                if (command.risk == FavoritableActionRisk::Blocking && !allowBlocking) {
                    setError(err, QStringLiteral("このコマンドはモーダルダイアログを開くため既定では実行しません。ユーザが画面で操作する必要があります。どうしても実行する場合は allowBlocking:true を指定してください。"));
                    return {};
                }
                if (!command.action || !command.action->isEnabled()) {
                    if (err)
                        *err = QStringLiteral("command is disabled: %1").arg(id);
                    return {};
                }
                UndoManager* undoManager = timeline()
                    ? timeline()->undoManager() : nullptr;
                // saveSerial は MAX_UNDO で先頭が落ちても増えるので、長い編集
                // セッションでも「この操作で undo が積まれたか」を正しく判定できる。
                const quint64 undoSerialBefore = undoManager
                    ? undoManager->saveSerial() : 0;
                // The QAction owns its own undo policy. Saving here would
                // double-stack actions that already save an undo state.
                command.action->trigger();
                const quint64 undoSerialAfter = undoManager
                    ? undoManager->saveSerial() : 0;
                syncSelectionAfterEdit();
                QJsonObject response{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("id"), id},
                    {QStringLiteral("label"), command.label},
                    {QStringLiteral("risk"), risk}
                };
                const bool undoRecorded = undoManager
                    && undoSerialAfter > undoSerialBefore;
                response.insert(QStringLiteral("undoRecorded"), undoRecorded);
                if (undoRecorded)
                    response.insert(QStringLiteral("undoDescription"),
                                    undoManager->undoDescription());
                return response;
            }
            setError(err, QStringLiteral("command not found: %1").arg(id));
            return {};
        })
    }, runCommandOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("split_clip"),
        QStringLiteral("指定クリップを指定時刻で 2 つに分割する。timeSec はタイムライン絶対時刻 (秒、クリップ内オフセットではない)。クリップの開始・終了から 0.05 秒以内は拒否される。分割後は左側が元の clipIndex、右側が clipIndex+1 になり、後続クリップの index が 1 ずれる。linkGroup が同じクリップ (例: 対になる音声) も同時に同じ時刻で分割される。範囲カットは split_clip(開始) → split_clip(終了, clipIndex+1) → delete_clip(中央, ripple:true) の順で呼び出し、各操作後に get_timeline で index を再確認する。kind/trackIndex 省略時は video トラック 0。clipIndex は get_timeline の index。タイムラインを変更する破壊的操作で、Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("timeSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("description"),
                 QStringLiteral("分割位置。タイムライン絶対時刻 (秒)、クリップ相対ではない。クリップの開始・終了から 0.05 秒以内の位置は 'split point is outside the clip' で拒否される。")}
            }}
        }), {QStringLiteral("clipIndex"), QStringLiteral("timeSec")}),
        guardedWrite(QStringLiteral("split_clip"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("timeSec")},
                                        err))
                return {};
            double timeSec = 0.0;
            if (!requiredFiniteNumber(args, QStringLiteral("timeSec"), &timeSec, err))
                return {};
            if (timeSec < 0.0)
                return setError(err, QStringLiteral("timeSec must be non-negative")), QJsonObject();

            ClipTarget target;
            if (!readClipTarget(args, m_window, timeline(), &target, err))
                return {};
            // 分割点の範囲判定は Timeline::splitClipByIndex が
            // splitAtPlayhead と同じ 0.05 秒マージンで行う。ここで別の閾値を
            // 持つと境界付近で判定とメッセージが食い違うので持たない。

            Timeline* currentTimeline = timeline();
            if (!currentTimeline->splitClipByIndex(
                    target.audio, target.trackIndex, target.clipIndex, timeSec, err))
                return {};
            syncSelectionAfterEdit();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("newClipCount"), target.track->clipCount()},
                {QStringLiteral("leftIndex"), target.clipIndex},
                {QStringLiteral("rightIndex"), target.clipIndex + 1}
            };
        })
    }, splitClipOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("delete_clip"),
        QStringLiteral("指定クリップを削除し、必要なら後続クリップを詰める。linkGroup が同じクリップ (例: 対になる音声) も同時に削除される。削除後は後続クリップの index が 1 ずれる。ripple:true で後続クリップを前に詰める (既定 false)。詰まるのは削除したクリップと同じ linkGroup を持つトラックだけで、他のトラック (V2 の B ロールや A2 の BGM) はずれない。kind/trackIndex 省略時は video トラック 0。clipIndex は get_timeline の index。タイムラインを変更する破壊的操作で、Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("ripple"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("boolean")},
                {QStringLiteral("default"), false},
                {QStringLiteral("description"),
                 QStringLiteral("true で削除後の後続クリップを詰める (既定 false)")}
            }}
        }), {QStringLiteral("clipIndex")}),
        guardedWrite(QStringLiteral("delete_clip"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("ripple")},
                                        err))
                return {};
            ClipTarget target;
            if (!readClipTarget(args, m_window, timeline(), &target, err))
                return {};
            bool ripple = false;
            if (args.contains(QStringLiteral("ripple"))) {
                if (!args.value(QStringLiteral("ripple")).isBool()) {
                    setError(err, QStringLiteral("ripple must be a boolean"));
                    return {};
                }
                ripple = args.value(QStringLiteral("ripple")).toBool();
            }

            Timeline* currentTimeline = timeline();
            if (!currentTimeline->deleteClipByIndex(
                    target.audio, target.trackIndex, target.clipIndex, ripple, err))
                return {};
            syncSelectionAfterEdit();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("remainingClipCount"), target.track->clipCount()}
            };
        })
    }, deleteClipOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("move_clip"),
        QStringLiteral("指定クリップを指定開始時刻へ移動する。newStartSec はタイムライン絶対時刻 (秒)。必要なら別トラックへ移し、連続配置でも並べ替える。置けない要求はok:falseで理由と実際に置ける時刻を返す。kind/trackIndex 省略時は video トラック 0。clipIndex は get_timeline の index。タイムラインを変更する破壊的操作で、Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("newStartSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("description"),
                 QStringLiteral("移動先のタイムライン絶対時刻 (秒)。クリップ内相対時刻ではない。")}
            }},
            {QStringLiteral("newTrackIndex"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 0},
                {QStringLiteral("description"),
                 QStringLiteral("移動先の 0-based トラック番号。省略時は現在のトラック")}
            }}
        }), {QStringLiteral("clipIndex"), QStringLiteral("newStartSec")}),
        guardedWrite(QStringLiteral("move_clip"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("newStartSec"),
                                         QStringLiteral("newTrackIndex")},
                                        err))
                return {};
            double newStartSec = 0.0;
            if (!requiredFiniteNumber(args, QStringLiteral("newStartSec"),
                                      &newStartSec, err)) {
                return {};
            }
            if (newStartSec < 0.0)
                return setError(err, QStringLiteral("newStartSec must be non-negative")), QJsonObject();

            ClipTarget target;
            if (!readClipTarget(args, m_window, timeline(), &target, err))
                return {};
            int newTrackIndex = target.trackIndex;
            if (!nonNegativeInteger(args, QStringLiteral("newTrackIndex"),
                                    target.trackIndex, &newTrackIndex, err))
                return {};
            Timeline* currentTimeline = timeline();
            Timeline::MoveClipResult moveResult;
            if (!currentTimeline->moveClipByIndex(
                    target.audio, target.trackIndex, target.clipIndex, newStartSec,
                    newTrackIndex, &moveResult, err)) {
                // 既定プロジェクトは V1/A1 の 1 段しかない。LLM がトラックを増やす
                // 手段 (run_command のトラック追加コマンド) をエラー文で案内する。
                if (err && err->contains(QStringLiteral("newTrackIndex"))) {
                    const QString needle = target.audio
                        ? QStringLiteral("オーディオトラックを追加")
                        : QStringLiteral("ビデオトラックを追加");
                    for (const auto& command : m_window->m_favoritableActions) {
                        if (!command.label.contains(needle))
                            continue;
                        *err += QStringLiteral("。トラックを追加するには run_command で id \"%1\" (%2) を実行してください")
                                    .arg(command.id, command.label);
                        break;
                    }
                }
                return {};
            }
            if (!moveResult.reason.isEmpty()) {
                return QJsonObject{
                    {QStringLiteral("ok"), false},
                    // 既存の move_clip 応答キーを失わないよう、失敗時も
                    // startSec は actualStartSec と同じ値で返す。
                    {QStringLiteral("startSec"), moveResult.actualStartSec},
                    {QStringLiteral("actualStartSec"), moveResult.actualStartSec},
                    {QStringLiteral("reason"), moveResult.reason},
                    {QStringLiteral("trackIndex"), newTrackIndex}
                };
            }
            syncSelectionAfterEdit();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                // startSec は既存ツールの応答キーとして維持する。
                {QStringLiteral("startSec"), moveResult.actualStartSec},
                {QStringLiteral("actualStartSec"), moveResult.actualStartSec},
                {QStringLiteral("trackIndex"), moveResult.trackIndex},
                {QStringLiteral("clipIndex"), moveResult.clipIndex}
            };
        })
    }, moveClipOutputSchema));

    // US-1201: primary-storyline connections (one undo point each).
    const QJsonObject connectionWarningsSchema{
        {QStringLiteral("type"), QStringLiteral("array")},
        {QStringLiteral("items"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
    };
    const QJsonObject connectClipOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("anchorUid"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("anchorOffsetSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
        {QStringLiteral("warnings"), connectionWarningsSchema}
    }, {QStringLiteral("ok"), QStringLiteral("anchorUid"),
        QStringLiteral("anchorOffsetSec"), QStringLiteral("warnings")});
    m_registry->registerTool(withOutputSchema({
        QStringLiteral("connect_clip"),
        QStringLiteral("指定クリップを V1 (video トラック 0) のクリップに接続する。接続したクリップは接続先の移動・トリム・速度変更に追従する。linkGroup が同じクリップ (対になる音声など) も同じ接続先に接続される。接続先 (anchorTrackIndex / anchorClipIndex) は V1 のクリップに限られ、V1 のクリップ自身は接続できない。kind/trackIndex 省略時は video トラック 0。clipIndex / anchorClipIndex は get_timeline の index。応答の warnings は接続の解除などの警告。Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("anchorTrackIndex"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 0},
                {QStringLiteral("default"), 0},
                {QStringLiteral("description"),
                 QStringLiteral("接続先の video トラック番号。V1 (0) 以外は拒否される。省略時は 0")}
            }},
            {QStringLiteral("anchorClipIndex"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 0},
                {QStringLiteral("description"),
                 QStringLiteral("接続先クリップの 0-based 番号 (get_timeline の index)。必須")}
            }}
        }), {QStringLiteral("clipIndex"), QStringLiteral("anchorClipIndex")}),
        guardedWrite(QStringLiteral("connect_clip"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("anchorTrackIndex"),
                                         QStringLiteral("anchorClipIndex")},
                                        err))
                return {};
            ClipTarget target;
            if (!readClipTarget(args, m_window, timeline(), &target, err))
                return {};
            if (!args.contains(QStringLiteral("anchorClipIndex")))
                return setError(err, QStringLiteral("anchorClipIndex is required")), QJsonObject();
            int anchorTrackIndex = 0;
            int anchorClipIndex = -1;
            if (!nonNegativeInteger(args, QStringLiteral("anchorTrackIndex"), 0, &anchorTrackIndex, err)
                || !nonNegativeInteger(args, QStringLiteral("anchorClipIndex"), -1, &anchorClipIndex, err))
                return {};
            if (anchorTrackIndex != 0)
                return setError(err, QStringLiteral("anchor clip must be on V1 (anchorTrackIndex 0)")), QJsonObject();
            Timeline* currentTimeline = timeline();
            const TimelineTrack* anchorTrack = currentTimeline->trackAt(false, anchorTrackIndex);
            if (!anchorTrack || anchorClipIndex >= anchorTrack->clipCount())
                return setError(err, QStringLiteral("anchor clip is out of range")), QJsonObject();
            const QString anchorUid = anchorTrack->clips().at(anchorClipIndex).uid;
            const QString clipUid = target.track->clips().at(target.clipIndex).uid;
            currentTimeline->takeConnectionWarnings();
            if (!currentTimeline->connectClip(target.audio ? TrackKind::Audio : TrackKind::Video,
                                              target.trackIndex, target.clipIndex, anchorUid, err))
                return {};
            // Report the offset of the same clip by uid (its index may change).
            double anchorOffsetSec = 0.0;
            for (const ClipInfo& clip : target.track->clips())
                if (clip.uid == clipUid) anchorOffsetSec = clip.anchorOffsetSec;
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("anchorUid"), anchorUid},
                {QStringLiteral("anchorOffsetSec"), anchorOffsetSec},
                {QStringLiteral("warnings"),
                 QJsonArray::fromStringList(currentTimeline->takeConnectionWarnings())}
            };
        })
    }, connectClipOutputSchema));

    const QJsonObject disconnectClipOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("warnings"), connectionWarningsSchema}
    }, {QStringLiteral("ok"), QStringLiteral("warnings")});
    m_registry->registerTool(withOutputSchema({
        QStringLiteral("disconnect_clip"),
        QStringLiteral("指定クリップ (と linkGroup が同じクリップ) の V1 への接続を解除する。位置は変わらない。接続されていないクリップはエラー。kind/trackIndex 省略時は video トラック 0。clipIndex は get_timeline の index。Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(clipProperties, {QStringLiteral("clipIndex")}),
        guardedWrite(QStringLiteral("disconnect_clip"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex")},
                                        err))
                return {};
            ClipTarget target;
            if (!readClipTarget(args, m_window, timeline(), &target, err))
                return {};
            Timeline* currentTimeline = timeline();
            currentTimeline->takeConnectionWarnings();
            if (!currentTimeline->disconnectClip(target.audio ? TrackKind::Audio : TrackKind::Video,
                                                 target.trackIndex, target.clipIndex, err))
                return {};
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("warnings"),
                 QJsonArray::fromStringList(currentTimeline->takeConnectionWarnings())}
            };
        })
    }, disconnectClipOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("match_frame"),
        QStringLiteral("再生ヘッド位置 (または timeSec) の動画クリップを、speed・逆再生・リマップを反映したソース時刻でソースモニターに開く。選択中の動画トラックを優先し、該当しなければ V1 を使う。"),
        objectSchema(QJsonObject{
            {QStringLiteral("timeSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("minimum"), 0},
                {QStringLiteral("description"),
                 QStringLiteral("タイムライン絶対時刻 (秒)。省略時は現在の再生ヘッド位置")}
            }}
        }),
        guardedWrite(QStringLiteral("match_frame"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("timeSec")}, err))
                return {};
            if (!m_window || !timeline())
                return setError(err, QStringLiteral("editor not available")), QJsonObject();

            double timeSec = timeline()->playheadPosition();
            if (args.contains(QStringLiteral("timeSec"))) {
                if (!requiredFiniteNumber(args, QStringLiteral("timeSec"),
                                          &timeSec, err)) {
                    return {};
                }
                if (timeSec < 0.0) {
                    return setError(err, QStringLiteral("timeSec must be non-negative")),
                           QJsonObject();
                }
            }

            Timeline::MatchFrameResult match;
            if (!timeline()->matchFrame(timeSec, &match, err))
                return {};

            m_window->openInSourceMonitor(match.filePath, match.sourceSec);
            return QJsonObject{
                {QStringLiteral("filePath"), match.filePath},
                {QStringLiteral("sourceSec"), match.sourceSec},
                {QStringLiteral("clipIndex"), match.clipIndex}
            };
        })
    }, matchFrameOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("replace_clip"),
        QStringLiteral("指定クリップの素材を filePath のメディアへ置き換える。位置・inPoint・長さを可能な限り維持し、同じ linkGroup の音声も新素材に音声があれば置き換える。新素材が短い場合は warning を返す。変更は Ctrl+Z / undo 1 回で戻せる。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("filePath"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("description"), QStringLiteral("置き換え先のメディアファイル")}
            }}
        }), {QStringLiteral("clipIndex"), QStringLiteral("filePath")}),
        guardedWrite(QStringLiteral("replace_clip"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(
                    args,
                    {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                     QStringLiteral("clipIndex"), QStringLiteral("filePath")},
                    err)) {
                return {};
            }

            QString filePath;
            if (!requiredString(args, QStringLiteral("filePath"), &filePath, err))
                return {};
            if (filePath.isEmpty()) {
                return setError(err, QStringLiteral("ファイルが見つかりません: %1")
                                         .arg(filePath)),
                       QJsonObject();
            }

            ClipTarget target;
            Timeline *currentTimeline = timeline();
            if (!readClipTarget(args, m_window, currentTimeline, &target, err))
                return {};

            QString message;
            if (!currentTimeline->replaceClipMedia(
                    target.audio ? TrackKind::Audio : TrackKind::Video,
                    target.trackIndex, target.clipIndex, filePath,
                    QFileInfo(filePath).fileName(), 0.0, &message)) {
                return setError(err, message.isEmpty()
                                         ? QStringLiteral("クリップを置き換えられません")
                                         : message),
                       QJsonObject();
            }

            syncSelectionAfterEdit();
            QJsonObject response{{QStringLiteral("ok"), true}};
            if (!message.isEmpty())
                response.insert(QStringLiteral("warning"), message);
            return response;
        })
    }, replaceClipOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("relink_media"),
        QStringLiteral("見つからないメディアまたは LUT のパスを一括で再リンクする。mapping の全 to が実在するファイルの場合だけ変更し、active / nested sequence を 1 回の undo で更新する。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("mapping"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("array")},
                {QStringLiteral("minItems"), 1},
                {QStringLiteral("items"), schemaWithRequired(QJsonObject{
                    {QStringLiteral("from"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("string")}
                    }},
                    {QStringLiteral("to"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("string")}
                    }}
                }, {QStringLiteral("from"), QStringLiteral("to")})}
            }}
        }, {QStringLiteral("mapping")}),
        guardedWrite(QStringLiteral("relink_media"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("mapping")}, err))
                return {};
            const QJsonValue mappingValue = args.value(QStringLiteral("mapping"));
            if (!mappingValue.isArray() || mappingValue.toArray().isEmpty()) {
                return setError(err, QStringLiteral("mapping must be a non-empty array")),
                       QJsonObject();
            }

            QHash<QString, QString> mapping;
            const QJsonArray entries = mappingValue.toArray();
            for (int index = 0; index < entries.size(); ++index) {
                if (!entries.at(index).isObject()) {
                    return setError(err, QStringLiteral("mapping[%1] must be an object")
                                             .arg(index)),
                           QJsonObject();
                }
                const QJsonObject entry = entries.at(index).toObject();
                if (!rejectUnknownArguments(
                        entry, {QStringLiteral("from"), QStringLiteral("to")}, err)) {
                    return {};
                }
                QString from;
                QString to;
                if (!requiredString(entry, QStringLiteral("from"), &from, err)
                    || !requiredString(entry, QStringLiteral("to"), &to, err)) {
                    return {};
                }
                if (from.isEmpty() || to.isEmpty()) {
                    return setError(err, QStringLiteral("mapping[%1] from/to must not be empty")
                                             .arg(index)),
                           QJsonObject();
                }
                mapping.insert(from, to);
            }

            Timeline *currentTimeline = timeline();
            if (!m_window || !currentTimeline)
                return setError(err, QStringLiteral("editor not available")), QJsonObject();
            QString relinkError;
            if (!m_window->relinkMediaPaths(mapping, &relinkError))
                return setError(err, relinkError), QJsonObject();

            syncSelectionAfterEdit();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("relinked"), mapping.size()}
            };
        })
    }, relinkMediaOutputSchema));

    const auto registerEffectEdit = [this, &clipProperties](EffectEdit edit, const QString &name,
                                                             const QString &description) {
        QJsonObject props = clipProperties;
        QStringList required{"clipIndex"};
        QJsonObject output{{"ok", boolField}};
        const QJsonObject indexField{{"type", "integer"}, {"minimum", 0}};
        if (edit == EffectEdit::Remove) {
            props.insert("effectIndex", indexField);
            props.insert("all", boolField);
            output.insert("removedCount", integerField);
            output.insert("remainingCount", integerField);
        } else {
            props = mergedProperties(props, effectFields());
            output.insert("effectIndex", integerField);
            output.insert("effect", effectSchema());
            if (edit == EffectEdit::Add) {
                props.insert("type", stringField);
                props.insert("insertIndex", indexField);
                required.append("type");
                output.insert("effects", arrayField(effectSchema()));
            } else {
                props.insert("effectIndex", indexField);
                required.append("effectIndex");
            }
        }
        m_registry->registerTool(withOutputSchema({
            name, description, schemaWithRequired(props, required),
            guardedWrite(name, [this, edit, allowed = props.keys()](const QJsonObject &args, QString *err) -> QJsonObject {
                ClipTarget target;
                if (!rejectUnknownArguments(args, allowed, err)
                    || !readVideoClipTarget(args, m_window, timeline(), true, &target, err)) return {};
                ClipInfo clip = target.track->clips().at(target.clipIndex);
                const auto result = editEffects(edit, args, clip, err);
                if (result.isEmpty()) return {};
                timeline()->setClipEffectsAndKeyframes(target.trackIndex, target.clipIndex, clip.effects, clip.keyframes);
                syncSelectionAfterEdit();
                return result;
            })
        }, allRequired(output)));
    };
    registerEffectEdit(EffectEdit::Add, "add_clip_effect",
        "映像エフェクトを末尾または insertIndex に追加。type は list_effects 参照。中心と透明端は LensDistortion 専用。");
    registerEffectEdit(EffectEdit::Update, "update_clip_effect",
        "effectIndex (0 始まり) の指定項目のみ変更。中心と透明端は LensDistortion 専用。");
    registerEffectEdit(EffectEdit::Remove, "remove_clip_effect",
        "effectIndex (0 始まり) のエフェクトを削除、または all=true で全削除。");

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_color_correction"),
        QStringLiteral("映像クリップの色補正を部分更新する。reset=true は既定値へ戻してから values を適用する。hueSatWarp は無視して警告を返す。Ctrl+Z / undo で戻せる。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("values"), colorCorrectionSchema(true)},
            {QStringLiteral("reset"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
        }), {QStringLiteral("clipIndex"), QStringLiteral("values")}),
        guardedWrite(QStringLiteral("set_color_correction"),
                     [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                    QStringLiteral("clipIndex"), QStringLiteral("values"), QStringLiteral("reset")}, err))
                return {};
            if (!args.value(QStringLiteral("values")).isObject())
                return setError(err, QStringLiteral("values にはオブジェクトを指定してください")), QJsonObject{};
            if (args.contains(QStringLiteral("reset")) && !args.value(QStringLiteral("reset")).isBool())
                return setError(err, QStringLiteral("reset には真偽値を指定してください")), QJsonObject{};
            ClipTarget target;
            if (!readClipTarget(args, m_window, timeline(), &target, err)) return {};
            if (target.audio)
                return setError(err, QStringLiteral("色補正は映像クリップにのみ設定できます")), QJsonObject{};
            ColorCorrection cc = args.value(QStringLiteral("reset")).toBool(false)
                ? ColorCorrection{} : target.track->clips().at(target.clipIndex).colorCorrection;
            const QJsonObject values = args.value(QStringLiteral("values")).toObject();
            bool warpIgnored = false;
            for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
                if (it.key() == QStringLiteral("hueSatWarp")) {
                    warpIgnored = true;
                    continue;
                }
                const McpColorField *matched = nullptr;
                for (const auto &field : kMcpColorFields) {
                    if (it.key() == QString::fromLatin1(field.name)) {
                        matched = &field;
                        break;
                    }
                }
                if (!matched)
                    return setError(err, QStringLiteral("未知の色補正フィールド: %1").arg(it.key())), QJsonObject{};
                const double value = it.value().toDouble();
                if (!it.value().isDouble() || !std::isfinite(value)
                    || value < matched->minimum || value > matched->maximum)
                    return setError(err, QStringLiteral("%1 は %2 以上 %3 以下の数値で指定してください")
                        .arg(it.key()).arg(matched->minimum).arg(matched->maximum)), QJsonObject{};
                cc.*(matched->member) = value;
            }
            timeline()->setClipColorCorrection(target.trackIndex, target.clipIndex, cc);
            syncSelectionAfterEdit();
            QJsonObject result{{QStringLiteral("ok"), true},
                               {QStringLiteral("colorCorrection"), colorCorrectionToJson(cc)}};
            if (warpIgnored)
                result.insert(QStringLiteral("warning"), QStringLiteral("hueSatWarp は対象外のため無視しました"));
            return result;
        })
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("colorCorrection"), colorCorrectionSchema()},
        {QStringLiteral("warning"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
    }, {QStringLiteral("ok"), QStringLiteral("colorCorrection")})));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("apply_lut"),
        QStringLiteral("映像クリップに LUT ファイルを適用する。filePath が空文字なら解除。intensity は 0..1、既定 1。Ctrl+Z / undo で戻せる。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("filePath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
            {QStringLiteral("intensity"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("minimum"), 0}, {QStringLiteral("maximum"), 1},
                {QStringLiteral("default"), 1}}}
        }), {QStringLiteral("clipIndex"), QStringLiteral("filePath")}),
        guardedWrite(QStringLiteral("apply_lut"),
                     [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                    QStringLiteral("clipIndex"), QStringLiteral("filePath"), QStringLiteral("intensity")}, err))
                return {};
            if (!args.value(QStringLiteral("filePath")).isString())
                return setError(err, QStringLiteral("filePath には文字列を指定してください")), QJsonObject{};
            const QString path = args.value(QStringLiteral("filePath")).toString();
            double intensity = 1.0;
            if (args.contains(QStringLiteral("intensity"))) {
                const auto raw = args.value(QStringLiteral("intensity"));
                intensity = raw.toDouble();
                if (!raw.isDouble() || !std::isfinite(intensity) || intensity < 0.0 || intensity > 1.0)
                    return setError(err, QStringLiteral("intensity は 0 以上 1 以下の数値で指定してください")), QJsonObject{};
            }
            ClipTarget target;
            if (!readClipTarget(args, m_window, timeline(), &target, err)) return {};
            if (target.audio)
                return setError(err, QStringLiteral("LUT は映像クリップにのみ設定できます")), QJsonObject{};
            if (!path.isEmpty() && !QFileInfo(path).isFile())
                return setError(err, QStringLiteral("LUT ファイルが見つかりません: %1").arg(path)), QJsonObject{};
            if (!timeline()->setClipLut(target.trackIndex, target.clipIndex, path, intensity, err)) return {};
            syncSelectionAfterEdit();
            return QJsonObject{{QStringLiteral("ok"), true},
                {QStringLiteral("lut"), lutToJson(target.track->clips().at(target.clipIndex))}};
        })
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("lut"), lutOutputSchema()}
    }, {QStringLiteral("ok"), QStringLiteral("lut")})));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_clip_property"),
        QStringLiteral("指定クリップのプロパティを設定する。property と有効範囲: volume 0..4、opacity 0..1、speed 0.25..4、pan -1..1、videoScale 0.1..10、reversed true/false、autoOrient true/false、autoOrientToCamera true/false (3D レイヤーをプロジェクトのカメラへ向ける。is3DLayer と trueProjection カメラがあるときだけ効く)、is3DLayer true/false。autoOrient はパスの進行方向へ回す別機能。is3DLayer=false にすると positionZ / rotationX/Y/Z は 0 に消える (Ctrl+Z / undo で戻る)。worldX / worldY ±10000 (3D レイヤーのみ、プロジェクトカメラ (trueProjection) でのみ効く。is3DLayer=false のクリップは拒否)。autoOrientToCamera / is3DLayer / worldX / worldY は映像クリップのみ。speed と reversed は同じ linkGroup の映像・音声にも同時に適用する (応答の linkedApplied)。現在値は get_timeline で確認でき、Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("property"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                // enum を出しておくと LLM が存在しないプロパティ名を投げてこない。
                {QStringLiteral("enum"), QJsonArray{
                    QStringLiteral("volume"), QStringLiteral("opacity"),
                    QStringLiteral("speed"), QStringLiteral("pan"),
                    QStringLiteral("videoScale"), QStringLiteral("reversed"),
                    QStringLiteral("autoOrient"), QStringLiteral("autoOrientToCamera"),
                    QStringLiteral("is3DLayer"),
                    QStringLiteral("worldX"), QStringLiteral("worldY")
                }},
                {QStringLiteral("description"),
                 QStringLiteral("設定対象。volume / opacity / speed / pan / videoScale / reversed / autoOrient / autoOrientToCamera / is3DLayer / worldX / worldY")}
            }},
            {QStringLiteral("value"), QJsonObject{
                {QStringLiteral("oneOf"), QJsonArray{
                    QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}},
                    QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}
                }},
                {QStringLiteral("description"),
                 QStringLiteral("property に応じた値。reversed / autoOrient / autoOrientToCamera / is3DLayer は boolean、それ以外は number。")}
            }}
        }), {QStringLiteral("clipIndex"), QStringLiteral("property"), QStringLiteral("value")}),
        guardedWrite(QStringLiteral("set_clip_property"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("property"),
                                         QStringLiteral("value")},
                                        err))
                return {};
            QString property;
            if (!requiredString(args, QStringLiteral("property"), &property, err))
                return {};
            const bool isReversedProperty = property == QStringLiteral("reversed");
            const bool isAutoOrientProperty = property == QStringLiteral("autoOrient");
            const bool isAutoOrientToCameraProperty = property == QStringLiteral("autoOrientToCamera");
            const bool isIs3DLayerProperty = property == QStringLiteral("is3DLayer");
            const bool isWorldXProperty = property == QStringLiteral("worldX");
            const bool isWorldYProperty = property == QStringLiteral("worldY");
            const bool isBooleanProperty = isReversedProperty || isAutoOrientProperty
                || isAutoOrientToCameraProperty || isIs3DLayerProperty;
            double value = 0.0;
            bool booleanValue = false;
            if (isBooleanProperty) {
                const QJsonValue rawValue = args.value(QStringLiteral("value"));
                if (!rawValue.isBool()) {
                    return setError(
                               err,
                               QStringLiteral("value must be a boolean for %1").arg(property)),
                           QJsonObject();
                }
                booleanValue = rawValue.toBool();
            } else if (!requiredFiniteNumber(args, QStringLiteral("value"), &value, err)) {
                return {};
            }
            if ((isWorldXProperty || isWorldYProperty) && std::fabs(value) > 10000.0)
                return setError(err, QStringLiteral("%1 must be between -10000 and 10000").arg(property)),
                       QJsonObject();

            ClipTarget target;
            if (!readClipTarget(args, m_window, timeline(), &target, err))
                return {};

            Timeline* currentTimeline = timeline();
            // speed と reversed はリンクした映像・音声を同じ再生方向/尺に
            // 保つ。他のプロパティは指定クリップだけに適用する。
            const bool applyToLinked = property == QStringLiteral("speed")
                || isReversedProperty;
            if (isReversedProperty) {
                if (!currentTimeline->setClipReversed(
                        target.audio ? TrackKind::Audio : TrackKind::Video,
                        target.trackIndex, target.clipIndex,
                        booleanValue, /*applyToLinked=*/true)) {
                    return setError(err, QStringLiteral("clip reverse update failed")),
                           QJsonObject();
                }
            } else if (isAutoOrientProperty) {
                if (!currentTimeline->setClipAutoOrientEnabled(
                        target.audio ? TrackKind::Audio : TrackKind::Video,
                        target.trackIndex, target.clipIndex, booleanValue)) {
                    return setError(err, QStringLiteral("clip auto-orient update failed")),
                           QJsonObject();
                }
            } else if (isAutoOrientToCameraProperty || isIs3DLayerProperty
                       || isWorldXProperty || isWorldYProperty) {
                // US-1711 / US-1815: 映像クリップ専用。音声 / ロック中トラックは理由付きで断る。
                if (target.audio)
                    return setError(err, QStringLiteral("%1 は音声クリップには指定できません (kind は video のみ)")
                                             .arg(property)),
                           QJsonObject();
                if (target.track->isLocked())
                    return setError(err, QStringLiteral("ロック中のトラックのクリップは編集できません")),
                           QJsonObject();
                if (isAutoOrientToCameraProperty) {
                    if (!currentTimeline->setClipAutoOrientToCamera(
                            target.trackIndex, target.clipIndex, booleanValue)) {
                        return setError(err, QStringLiteral("clip camera auto-orient update failed")),
                               QJsonObject();
                    }
                } else {
                    // setClipMotion は undo 点を作らないので、値が変わるときだけ
                    // ここで 1 回積む (GUI の motion 編集と同じ 1 操作 = 1 undo)。
                    const ClipInfo current = target.track->clips().at(target.clipIndex);
                    const bool isWorldProperty = isWorldXProperty || isWorldYProperty;
                    if (isWorldProperty && !current.is3DLayer)
                        return setError(err, QStringLiteral("%1 は 3D レイヤーのクリップにだけ指定できます (is3DLayer を true にしてください)")
                                                 .arg(property)),
                               QJsonObject();
                    const bool worldChanged = isWorldXProperty ? current.layer3D.worldX != value
                                                               : current.layer3D.worldY != value;
                    if (isWorldProperty ? worldChanged : current.is3DLayer != booleanValue) {
                        effectctrl::MotionState motion;
                        motion.scale = current.videoScale;
                        motion.dx = current.videoDx;
                        motion.dy = current.videoDy;
                        motion.rotation2DDeg = current.rotation2DDegrees;
                        motion.opacity = current.opacity;
                        motion.is3DLayer = isWorldProperty ? current.is3DLayer : booleanValue;
                        motion.posZ = current.layer3D.positionZ;
                        motion.worldX = isWorldXProperty ? value : current.layer3D.worldX;
                        motion.worldY = isWorldYProperty ? value : current.layer3D.worldY;
                        motion.rotX = current.layer3D.rotationX;
                        motion.rotY = current.layer3D.rotationY;
                        motion.rotZ = current.layer3D.rotationZ;
                        currentTimeline->setClipMotion(target.trackIndex, target.clipIndex, motion);
                        currentTimeline->saveUndoState(isWorldProperty
                            ? QStringLiteral("3D ワールド位置を変更") : QStringLiteral("3D レイヤーを変更"));
                    }
                }
            } else if (!currentTimeline->setClipPropertyByIndex(
                           target.audio, target.trackIndex, target.clipIndex,
                           property, value, err, applyToLinked)) {
                return {};
            }
            syncSelectionAfterEdit();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("property"), property},
                {QStringLiteral("value"), isBooleanProperty
                    ? QJsonValue(booleanValue) : QJsonValue(value)},
                {QStringLiteral("linkedApplied"), applyToLinked},
                {QStringLiteral("is3DLayer"),
                 target.track->clips().at(target.clipIndex).is3DLayer}
            };
        })
    }, setClipPropertyOutputSchema));

    // US-1711: wiggle / 式 / 3D レイヤーの動的設定。set は undo 1 段、get は読み取り専用。
    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_clip_wiggle"),
        QStringLiteral("映像クリップの wiggle (手ブレ風の揺れ) を設定する。wiggle は全置換で、省略したキーは既定値 (enabled=false) に戻る。キー: positionFrequency / positionAmplitude {x,y} (px) / rotationFrequency / rotationAmplitudeDeg / scaleFrequency / scaleAmplitude / seed / octaves (1..6 に丸める) / enabled。未知のキーは拒否する。音声クリップとロック中トラックは拒否する。Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("wiggle"), wiggleInputSchema()}
        }), {QStringLiteral("clipIndex"), QStringLiteral("wiggle")}),
        guardedWrite(QStringLiteral("set_clip_wiggle"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("wiggle")},
                                        err))
                return {};
            wiggle::WiggleParams params;
            if (!parseWiggleArgument(args.value(QStringLiteral("wiggle")), &params, err))
                return {};
            ClipTarget target;
            if (!readVideoClipTarget(args, m_window, timeline(), /*forWrite=*/true, &target, err))
                return {};
            if (!timeline()->setClipWiggle(target.trackIndex, target.clipIndex, params))
                return setError(err, QStringLiteral("clip wiggle update failed")), QJsonObject();
            syncSelectionAfterEdit();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("wiggle"), wiggle::toJson(
                    target.track->clips().at(target.clipIndex).wiggle)}
            };
        })
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("wiggle"), wiggleOutputSchema()}
    }, {QStringLiteral("ok"), QStringLiteral("wiggle")})));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_clip_expression"),
        QStringLiteral("映像クリップのプロパティへ式 (expression) を設定する。propPath は式を付けられる正規パス (例: transform.position.x)。未知の propPath はエラー。code が空文字・空白だけなら、そのプロパティの式を解除する。音声クリップとロック中トラックは拒否する。Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("propPath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
            {QStringLiteral("code"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
        }), {QStringLiteral("clipIndex"), QStringLiteral("propPath"), QStringLiteral("code")}),
        guardedWrite(QStringLiteral("set_clip_expression"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("propPath"),
                                         QStringLiteral("code")},
                                        err))
                return {};
            QString propPath;
            QString code;
            if (!requiredString(args, QStringLiteral("propPath"), &propPath, err)
                || !requiredString(args, QStringLiteral("code"), &code, err)) {
                return {};
            }
            const QString pathError = exprbind::validatePath(propPath);
            if (!pathError.isEmpty())
                return setError(err, pathError), QJsonObject();
            ClipTarget target;
            if (!readVideoClipTarget(args, m_window, timeline(), /*forWrite=*/true, &target, err))
                return {};
            exprbind::ClipExpressionBindings bindings =
                target.track->clips().at(target.clipIndex).expressions;
            bindings.setExpression(propPath, code);
            if (!timeline()->setClipExpressions(target.trackIndex, target.clipIndex, bindings))
                return setError(err, QStringLiteral("clip expression update failed")), QJsonObject();
            syncSelectionAfterEdit();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("propPath"), propPath},
                {QStringLiteral("cleared"), code.trimmed().isEmpty()},
                {QStringLiteral("expressions"), target.track->clips()
                    .at(target.clipIndex).expressions.toJson()}
            };
        })
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("propPath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
        {QStringLiteral("cleared"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("expressions"), expressionsOutputSchema()}
    }, {QStringLiteral("ok"), QStringLiteral("propPath"), QStringLiteral("cleared"),
        QStringLiteral("expressions")})));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("get_clip_dynamics"),
        QStringLiteral("映像クリップの動的設定を読む (読み取り専用)。is3DLayer / autoOrientToCamera / wiggle / expressions (propPath -> code) を返す。音声クリップは拒否する。"),
        schemaWithRequired(clipProperties, {QStringLiteral("clipIndex")}),
        [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex")},
                                        err))
                return {};
            ClipTarget target;
            if (!readVideoClipTarget(args, m_window, timeline(), /*forWrite=*/false, &target, err))
                return {};
            const ClipInfo& clip = target.track->clips().at(target.clipIndex);
            return QJsonObject{
                {QStringLiteral("is3DLayer"), clip.is3DLayer},
                {QStringLiteral("autoOrientToCamera"), clip.autoOrientToCamera},
                {QStringLiteral("wiggle"), wiggle::toJson(clip.wiggle)},
                {QStringLiteral("expressions"), clip.expressions.toJson()}
            };
        }
    }, outputSchemaOf(QJsonObject{
        {QStringLiteral("is3DLayer"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("autoOrientToCamera"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("wiggle"), wiggleOutputSchema()},
        {QStringLiteral("expressions"), expressionsOutputSchema()}
    }, {QStringLiteral("is3DLayer"), QStringLiteral("autoOrientToCamera"),
        QStringLiteral("wiggle"), QStringLiteral("expressions")})));

    // US-1911: 3D テキスト / ブラシの MCP。set は既存の undo 付き setter を通し、正規化後が保存値と
    // 等値なら setter を呼ばず changed:false (undo 点を増やさない)。
    m_registry->registerTool(withOutputSchema({
        QStringLiteral("get_clip_text3d"),
        QStringLiteral("映像クリップの 3D テキスト設定 (text3d) を読む (読み取り専用)。未設定なら text3d は {} で present=false。音声クリップは拒否する。"),
        schemaWithRequired(clipProperties, {QStringLiteral("clipIndex")}),
        [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex")},
                                        err))
                return {};
            ClipTarget target;
            if (!readVideoClipTarget(args, m_window, timeline(), /*forWrite=*/false, &target, err))
                return {};
            const QJsonObject& config = target.track->clips().at(target.clipIndex).text3DConfig;
            return QJsonObject{
                {QStringLiteral("text3d"), config},
                {QStringLiteral("present"), !config.isEmpty()}
            };
        }
    }, sidecarGetOutputSchema(QStringLiteral("text3d"))));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_clip_text3d"),
        QStringLiteral("映像クリップの 3D テキスト設定を全置換する。text3d は Text3DLayer の JSON (text / fontFamily / fontPointSize / perCharRotation / perCharPosition / perCharScale / cameraDistance / rotationAnimAxis / extrudeEnabled / extrudeDepth / extrudeBevelDepth / extrudeBevelWidth / extrudeBevelSegments / frontColor / sideColor / ambient / lightDir / extrudeBaseYaw / extrudeBasePitch / camera / timeOffsetSec)。{} で解除。サイズは 64 KiB 以下、未知のトップレベルキーは拒否 (camera 等のネストは検査しない)。extrudeBevelSegments は整数 0..8、extrudeDepth は 0..5、extrudeBevelDepth / extrudeBevelWidth は 0..1 で、有効なベベルがあるとき (extrudeBevelSegments > 0 かつ extrudeBevelDepth > 0 かつ 2*extrudeBevelDepth - extrudeDepth が正) は (その差 × (2*extrudeBevelSegments+1) / extrudeDepth) が 40000 以下かつ文字数との積が 1000000 以下。その場合の extrudeDepth 0 は拒否 (それ以外の extrudeDepth 0 は受理)。頂点予算 (200 万) を超える文字列は面取り無しで描く。保存は正規化後の値で、保存値と等しければ changed=false で何もしない。音声クリップとロック中トラックは拒否する。Ctrl+Z / undo ツールで戻せる。"),
        sidecarSetInputSchema(clipProperties, /*brush=*/false),
        guardedWrite(QStringLiteral("set_clip_text3d"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("text3d")},
                                        err))
                return {};
            if (!args.contains(QStringLiteral("text3d")))
                return setError(err, QStringLiteral("text3d is required")), QJsonObject();
            QJsonObject normalized;
            if (!parseText3DArgument(args.value(QStringLiteral("text3d")), &normalized, err))
                return {};
            ClipTarget target;
            if (!readVideoClipTarget(args, m_window, timeline(), /*forWrite=*/true, &target, err))
                return {};
            const bool changed =
                target.track->clips().at(target.clipIndex).text3DConfig != normalized;
            if (changed) {
                if (!timeline()->setClipText3DConfig(target.trackIndex, target.clipIndex, normalized))
                    return setError(err, QStringLiteral("clip text3d update failed")), QJsonObject();
                syncSelectionAfterEdit();
            }
            const QJsonObject& stored = target.track->clips().at(target.clipIndex).text3DConfig;
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("changed"), changed},
                {QStringLiteral("text3d"), stored},
                {QStringLiteral("present"), !stored.isEmpty()}
            };
        })
    }, sidecarSetOutputSchema(QStringLiteral("text3d"))));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("get_clip_brush"),
        QStringLiteral("映像クリップのブラシアニメ設定 (brush) を読む (読み取り専用)。未設定なら brush は {} で present=false。音声クリップは拒否する。"),
        schemaWithRequired(clipProperties, {QStringLiteral("clipIndex")}),
        [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex")},
                                        err))
                return {};
            ClipTarget target;
            if (!readVideoClipTarget(args, m_window, timeline(), /*forWrite=*/false, &target, err))
                return {};
            const QJsonObject& brush = target.track->clips().at(target.clipIndex).brushData;
            return QJsonObject{
                {QStringLiteral("brush"), brush},
                {QStringLiteral("present"), !brush.isEmpty()}
            };
        }
    }, sidecarGetOutputSchema(QStringLiteral("brush"))));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_clip_brush"),
        QStringLiteral("映像クリップのブラシアニメを全置換し、描画に使う brush_progress keyframe も置く。brush は null か {} で解除 (brush_progress も削除)、オブジェクトなら text (必須・空不可・256 UTF-16 単位以下) / fontFamily (128 以下) / fontPointSizeF (0 < v <= 512) / fontWeight (整数 1..1000) / fontItalic / fontUnderline / basePositionX / basePositionY / brushWidth (0 < w <= 512) / mode (PerCharacter | PerStroke)。fontSize と progress は受理して捨てる (get の出力をそのまま渡せる)。revealDurationSec (省略可、>= 0.001) を渡した時だけ brush_progress を {0:0, D:1} に置き換え、省略時は track が無いか keyframe 0 個の時だけ {0:1} (全表示) を置き、既にあれば触らない。revealDurationSec と解除の組は拒否。変更が無ければ changed=false で何もしない。音声クリップとロック中トラックは拒否する。Ctrl+Z / undo ツールで 1 回で戻せる。"),
        sidecarSetInputSchema(clipProperties, /*brush=*/true),
        guardedWrite(QStringLiteral("set_clip_brush"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("brush"),
                                         QStringLiteral("revealDurationSec")},
                                        err))
                return {};
            if (!args.contains(QStringLiteral("brush")))
                return setError(err, QStringLiteral("brush is required (null clears it)")), QJsonObject();
            QJsonObject normalized;
            bool clear = false;
            if (!parseBrushArgument(args.value(QStringLiteral("brush")), &normalized, &clear, err))
                return {};
            const bool hasReveal = args.contains(QStringLiteral("revealDurationSec"));
            double revealSec = 0.0;
            if (hasReveal) {
                const QJsonValue value = args.value(QStringLiteral("revealDurationSec"));
                revealSec = value.toDouble();
                if (!value.isDouble() || !std::isfinite(revealSec) || revealSec < 0.001)
                    return setError(err, QStringLiteral("revealDurationSec must be a finite number of at least 0.001")),
                           QJsonObject();
                if (clear)
                    return setError(err, QStringLiteral("revealDurationSec cannot be combined with brush null / {}")),
                           QJsonObject();
            }
            ClipTarget target;
            if (!readVideoClipTarget(args, m_window, timeline(), /*forWrite=*/true, &target, err))
                return {};

            const QString progressName = QStringLiteral("brush_progress");
            const ClipInfo& clip = target.track->clips().at(target.clipIndex);
            KeyframeManager km = clip.keyframes;
            const auto setProgressKeys = [&](bool reveal) {
                ensureBrushProgressTrack(km);
                KeyframeTrack* progress = km.track(progressName);
                while (progress->count() > 0)
                    progress->removeKeyframe(0);
                progress->addKeyframe(0.0, reveal ? 0.0 : 1.0);
                if (reveal)
                    progress->addKeyframe(revealSec, 1.0);
            };
            if (clear) {
                km.removeTrack(progressName);
            } else if (hasReveal) {
                setProgressKeys(true);
            } else if (!km.hasTrack(progressName) || km.track(progressName)->count() == 0) {
                setProgressKeys(false);
            }
            const QJsonObject newBrush = clear ? QJsonObject() : normalized;
            const bool brushChanged = clip.brushData != newBrush;
            const bool keysChanged = km.toJson() != clip.keyframes.toJson();
            const bool changed = brushChanged || keysChanged;
            if (changed) {
                // GUI (MainWindow::addBrushAnimation) と同じ順: keyframe を clip に置いてから
                // setClipBrushData が両方を 1 undo で記録する。brush が等値なら keyframe だけ。
                bool ok = false;
                if (!brushChanged) {
                    ok = timeline()->setClipKeyframes(TrackKind::Video, target.trackIndex,
                                                      target.clipIndex, km);
                } else {
                    QVector<ClipInfo> updated = target.track->clips();
                    updated[target.clipIndex].keyframes = km;
                    target.track->setClips(updated);
                    ok = timeline()->setClipBrushData(target.trackIndex, target.clipIndex, newBrush);
                }
                if (!ok)
                    return setError(err, QStringLiteral("clip brush update failed")), QJsonObject();
                syncSelectionAfterEdit();
                // 同値選択ではシグナルが省略されうるので直接結び直す。無条件に呼ぶと非選択クリップの
                // ブラシが GL に結ばれ、選択クリップのブラシが外れる。
                if (m_window->selectedVideoTrackIndex() == target.trackIndex
                    && m_window->selectedVideoClipIndexTracked() == target.clipIndex)
                    m_window->syncBrushAnimationPreviewForClip(target.trackIndex, target.clipIndex);
            }
            const QJsonObject& stored = target.track->clips().at(target.clipIndex).brushData;
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("changed"), changed},
                {QStringLiteral("brush"), stored},
                {QStringLiteral("present"), !stored.isEmpty()}
            };
        })
    }, sidecarSetOutputSchema(QStringLiteral("brush"))));

    // Wave 32: get_clip_puppet / set_clip_puppet (ARAP mesh puppet rig + keyframes + wiggle/expressions)
    m_registry->registerTool(withOutputSchema({
        QStringLiteral("get_clip_puppet"),
        QStringLiteral("映像クリップの ARAP パペット設定 (puppet: mesh / pins / keyframes / dynamics) を読む (読み取り専用)。未設定なら puppet は {} で present=false。音声クリップは拒否する。"),
        schemaWithRequired(clipProperties, {QStringLiteral("clipIndex")}),
        [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex")},
                                        err))
                return {};
            ClipTarget target;
            if (!readVideoClipTarget(args, m_window, timeline(), /*forWrite=*/false, &target, err))
                return {};
            const ClipInfo& clip = target.track->clips().at(target.clipIndex);
            puppet::PuppetRig rig;
            if (!clip.uid.isEmpty() && puppet::hasRig(clip.uid))
                rig = puppet::rigForClip(clip.uid);
            else if (!clip.puppetPins.isEmpty())
                rig = puppet::rigFromLegacyPins(clip.puppetPins);
            const QJsonObject payload = rig.isEmpty() ? QJsonObject() : rig.toJson();
            return QJsonObject{
                {QStringLiteral("puppet"), payload},
                {QStringLiteral("present"), !payload.isEmpty()}
            };
        }
    }, sidecarGetOutputSchema(QStringLiteral("puppet"))));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_clip_puppet"),
        QStringLiteral("映像クリップの ARAP パペット設定 (mesh / pins / keyframes / dynamics) を全置換する。puppet に null か {} を渡すと解除。pins の type は position / bend / advanced / starch / overlap。dynamics に wiggleEnabled / wiggleFreqHz / wiggleAmpUv / wiggleRotAmpDeg や exprX / exprY / exprRot / exprScale を指定可能。変更が無ければ changed=false。Ctrl+Z / undo ツールで 1 回で戻せる。"),
        puppetSetInputSchema(clipProperties),
        guardedWrite(QStringLiteral("set_clip_puppet"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("puppet")},
                                        err))
                return {};
            if (!args.contains(QStringLiteral("puppet")))
                return setError(err, QStringLiteral("puppet is required (null clears it)")), QJsonObject();
            puppet::PuppetRig parsedRig;
            bool clear = false;
            if (!parsePuppetArgument(args.value(QStringLiteral("puppet")), &parsedRig, &clear, err))
                return {};
            ClipTarget target;
            if (!readVideoClipTarget(args, m_window, timeline(), /*forWrite=*/true, &target, err))
                return {};

            bool changed = false;
            if (clear) {
                const ClipInfo& clip = target.track->clips().at(target.clipIndex);
                const bool hadAny = !clip.puppetPins.isEmpty()
                    || (!clip.uid.isEmpty() && puppet::hasRig(clip.uid));
                if (hadAny) {
                    timeline()->setClipPuppetPins(target.trackIndex, target.clipIndex, {});
                    changed = true;
                }
            } else {
                changed = puppet::commitRigToTimeline(
                    timeline(), target.trackIndex, target.clipIndex, parsedRig,
                    QStringLiteral("Set clip puppet (MCP)"));
            }
            if (changed) {
                syncSelectionAfterEdit();
            }
            const ClipInfo& updatedClip = target.track->clips().at(target.clipIndex);
            const QJsonObject stored = (!updatedClip.uid.isEmpty() && puppet::hasRig(updatedClip.uid))
                ? puppet::rigForClip(updatedClip.uid).toJson()
                : QJsonObject();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("changed"), changed},
                {QStringLiteral("puppet"), stored},
                {QStringLiteral("present"), !stored.isEmpty()}
            };
        })
    }, sidecarSetOutputSchema(QStringLiteral("puppet"))));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("music_remix"),
        QStringLiteral("音声クリップをビート境界のセグメントで再構成し、目標尺へ自動調整する。kind は audio のみ。beatTimes が 2 個未満の素材は変更せずエラーにする。変更は Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("kind"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), QJsonArray{QStringLiteral("audio")}}
            }},
            {QStringLiteral("trackIndex"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 0}
            }},
            {QStringLiteral("clipIndex"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 0}
            }},
            {QStringLiteral("targetSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("exclusiveMinimum"), 0.0},
                {QStringLiteral("maximum"), remix::kMaxTargetSec}
            }}
        }, {QStringLiteral("kind"), QStringLiteral("trackIndex"),
            QStringLiteral("clipIndex"), QStringLiteral("targetSec")}),
        guardedWrite(QStringLiteral("music_remix"),
                     [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("targetSec")},
                                        err)) {
                return {};
            }
            if (args.value(QStringLiteral("kind")).toString()
                    != QStringLiteral("audio")) {
                return setError(err, QStringLiteral("music_remix は audio のみ対応しています")),
                       QJsonObject();
            }
            double targetSec = 0.0;
            if (!requiredFiniteNumber(args, QStringLiteral("targetSec"),
                                      &targetSec, err)) {
                return {};
            }
            if (targetSec <= 0.0)
                return setError(err, QStringLiteral("targetSec は 0 より大きい有限値で指定してください")),
                       QJsonObject();
            if (targetSec > remix::kMaxTargetSec)
                return setError(err, QStringLiteral("targetSec は 86400 秒以下で指定してください")),
                       QJsonObject();

            ClipTarget target;
            if (!readClipTarget(args, m_window, timeline(), &target, err))
                return {};
            if (!target.audio)
                return setError(err, QStringLiteral("music_remix は audio のみ対応しています")),
                       QJsonObject();

            QVector<double> beatTimes;
            QString detectionError;
            if (!detectMusicRemixBeats(target.track->clips().at(target.clipIndex),
                                       &beatTimes, nullptr, &detectionError)) {
                return setError(err, detectionError), QJsonObject();
            }
            const ClipInfo &clip = target.track->clips().at(target.clipIndex);
            const remix::Plan plan = remix::planRemix(
                beatTimes, clip.effectiveDuration(), targetSec, remix::Config{});
            if (!plan.valid)
                return setError(err, plan.error), QJsonObject();
            QString applyError;
            if (!timeline()->applyMusicRemix(target.trackIndex, target.clipIndex,
                                             plan, false, &applyError)) {
                return setError(err, applyError), QJsonObject();
            }
            syncSelectionAfterEdit();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("kind"), QStringLiteral("audio")},
                {QStringLiteral("trackIndex"), target.trackIndex},
                {QStringLiteral("clipIndex"), target.clipIndex},
                {QStringLiteral("targetSec"), targetSec},
                {QStringLiteral("resultDuration"), plan.resultDuration},
                {QStringLiteral("segmentCount"), plan.segments.size()}
            };
        })
    }, musicRemixOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("dialogue_level"),
        QStringLiteral("音声クリップの短時間ラウドネスを解析し、会話音量を平準化する音量エンベロープを生成する。kind は audio のみ。変更は Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("kind"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), QJsonArray{QStringLiteral("audio")}}
            }},
            {QStringLiteral("trackIndex"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 0}
            }},
            {QStringLiteral("clipIndex"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 0}
            }},
            {QStringLiteral("targetLufs"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("default"), -18.0}
            }}
        }, {QStringLiteral("kind"), QStringLiteral("trackIndex"),
            QStringLiteral("clipIndex")}),
        guardedWrite(QStringLiteral("dialogue_level"),
                     [this](const QJsonObject &args, QString *err) -> QJsonObject {
            if (!rejectUnknownArguments(
                    args, {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                           QStringLiteral("clipIndex"), QStringLiteral("targetLufs")},
                    err)) {
                return {};
            }
            if (args.value(QStringLiteral("kind")).toString()
                    != QStringLiteral("audio")) {
                return setError(
                           err, QStringLiteral("dialogue_level は audio のみ対応しています")),
                       QJsonObject();
            }

            leveler::Config config;
            if (args.contains(QStringLiteral("targetLufs"))) {
                if (!requiredFiniteNumber(args, QStringLiteral("targetLufs"),
                                          &config.targetShortTermLufs, err)) {
                    return {};
                }
            }

            ClipTarget target;
            if (!readClipTarget(args, m_window, timeline(), &target, err))
                return {};
            if (!target.audio) {
                return setError(
                           err, QStringLiteral("dialogue_level は audio のみ対応しています")),
                       QJsonObject();
            }

            leveler::Analysis analysis;
            if (!analyzeDialogueClip(target.track->clips().at(target.clipIndex),
                                     config, &analysis, err)) {
                return {};
            }
            QString applyError;
            if (!timeline()->applyDialogueLevel(
                    target.trackIndex, target.clipIndex,
                    analysis.envelope, &applyError)) {
                return setError(err, applyError), QJsonObject();
            }
            syncSelectionAfterEdit();
            const double measuredMin = analysis.hasMeasuredLufs
                ? analysis.minMeasuredLufs : -70.0;
            const double measuredMax = analysis.hasMeasuredLufs
                ? analysis.maxMeasuredLufs : -70.0;
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("kind"), QStringLiteral("audio")},
                {QStringLiteral("trackIndex"), target.trackIndex},
                {QStringLiteral("clipIndex"), target.clipIndex},
                {QStringLiteral("targetLufs"), config.targetShortTermLufs},
                {QStringLiteral("pointCount"), analysis.envelope.size()},
                {QStringLiteral("measuredLufsMin"), measuredMin},
                {QStringLiteral("measuredLufsMax"), measuredMax}
            };
        })
    }, dialogueLevelOutputSchema));

    QJsonObject dynamicZoomInputSchema = schemaWithRequired(
        mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("preset"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), QJsonArray{
                    QStringLiteral("zoomIn"), QStringLiteral("zoomOut"),
                    QStringLiteral("panLeft"), QStringLiteral("panRight"),
                    QStringLiteral("panUp"), QStringLiteral("panDown")
                }},
                {QStringLiteral("description"),
                 QStringLiteral("プリセット。start/end と同時には指定できない")}
            }},
            {QStringLiteral("start"), dynamicZoomRectSchema()},
            {QStringLiteral("end"), dynamicZoomRectSchema()},
            {QStringLiteral("easing"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), QJsonArray{
                    QStringLiteral("linear"), QStringLiteral("easeInOut")
                }},
                {QStringLiteral("default"), QStringLiteral("easeInOut")}
            }}
        }), {QStringLiteral("clipIndex")});
    dynamicZoomInputSchema.insert(
        QStringLiteral("description"),
        QStringLiteral("preset か start/end のどちらか一方を指定する。両方の指定はエラー。start/end の h は省略可能で、指定しても無視されキャンバス比に固定される"));
    m_registry->registerTool(withOutputSchema({
        QStringLiteral("dynamic_zoom"),
        QStringLiteral("指定動画クリップへダイナミックズームを適用し、位置とスケールに開始・終了キーフレームを生成する。preset か start/end のどちらか一方を指定し、両方の指定はエラー。start/end の h は省略可能で、指定しても無視されキャンバス比に固定される。1 回の undo で元に戻せる。"),
        dynamicZoomInputSchema,
        guardedWrite(QStringLiteral("dynamic_zoom"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(
                    args,
                    {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                     QStringLiteral("clipIndex"), QStringLiteral("preset"),
                     QStringLiteral("start"), QStringLiteral("end"),
                     QStringLiteral("easing")}, err)) {
                return {};
            }

            const bool hasPreset = args.contains(QStringLiteral("preset"));
            const bool hasStart = args.contains(QStringLiteral("start"));
            const bool hasEnd = args.contains(QStringLiteral("end"));
            if (hasPreset && (hasStart || hasEnd)) {
                return setError(err, QStringLiteral("preset and start/end cannot be combined")),
                       QJsonObject();
            }
            if (!hasPreset && !(hasStart && hasEnd)) {
                return setError(err, QStringLiteral("preset or both start and end are required")),
                       QJsonObject();
            }
            if (!hasPreset && hasStart != hasEnd) {
                return setError(err, QStringLiteral("start and end must be specified together")),
                       QJsonObject();
            }
            const bool ignoredHeight = !hasPreset
                && (args.value(QStringLiteral("start")).toObject().contains(
                        QStringLiteral("h"))
                    || args.value(QStringLiteral("end")).toObject().contains(
                        QStringLiteral("h")));

            dynzoom::Rect start;
            dynzoom::Rect end;
            if (hasPreset) {
                QString preset;
                if (!requiredString(args, QStringLiteral("preset"), &preset, err))
                    return {};
                if (!dynamicZoomPresetFrames(preset, &start, &end)) {
                    return setError(err, QStringLiteral("preset is not a valid dynamic zoom preset")),
                           QJsonObject();
                }
            } else if (!readDynamicZoomRect(args, QStringLiteral("start"), &start, err)
                       || !readDynamicZoomRect(args, QStringLiteral("end"), &end, err)) {
                return {};
            }

            dynzoom::Easing easing = dynzoom::Easing::EaseInOut;
            if (args.contains(QStringLiteral("easing"))) {
                QString easingName;
                if (!requiredString(args, QStringLiteral("easing"), &easingName, err))
                    return {};
                if (easingName == QStringLiteral("linear"))
                    easing = dynzoom::Easing::Linear;
                else if (easingName != QStringLiteral("easeInOut"))
                    return setError(err, QStringLiteral("easing must be linear or easeInOut")),
                           QJsonObject();
            }

            ClipTarget target;
            Timeline *currentTimeline = timeline();
            if (!readClipTarget(args, m_window, currentTimeline, &target, err))
                return {};
            if (target.audio)
                return setError(err, QStringLiteral("dynamic_zoom supports video clips only")),
                       QJsonObject();
            if (target.track->isLocked())
                return setError(err, QStringLiteral("track is locked")), QJsonObject();
            if (!currentTimeline->applyDynamicZoom(
                    TrackKind::Video, target.trackIndex, target.clipIndex,
                    start, end, easing)) {
                return setError(err, QStringLiteral("dynamic zoom update failed")),
                       QJsonObject();
            }

            syncSelectionAfterEdit();
            const KeyframeManager& keyframes =
                target.track->clips().at(target.clipIndex).keyframes;
            const auto trackCount = [&keyframes](const QString& property) {
                const KeyframeTrack *track = keyframes.track(property);
                return track ? track->count() : 0;
            };
            const QJsonObject counts{
                {QStringLiteral("positionX"), trackCount(QStringLiteral("positionX"))},
                {QStringLiteral("positionY"), trackCount(QStringLiteral("positionY"))},
                {QStringLiteral("scaleX"), trackCount(QStringLiteral("scaleX"))},
                {QStringLiteral("scaleY"), trackCount(QStringLiteral("scaleY"))}
            };
            QJsonObject response{
                {QStringLiteral("ok"), true},
                {QStringLiteral("kind"), QStringLiteral("video")},
                {QStringLiteral("trackIndex"), target.trackIndex},
                {QStringLiteral("clipIndex"), target.clipIndex},
                {QStringLiteral("keyframeCount"),
                 counts.value(QStringLiteral("positionX")).toInt()
                     + counts.value(QStringLiteral("positionY")).toInt()
                     + counts.value(QStringLiteral("scaleX")).toInt()
                     + counts.value(QStringLiteral("scaleY")).toInt()},
                {QStringLiteral("keyframeCounts"), counts}
            };
            if (ignoredHeight) {
                response.insert(
                    QStringLiteral("warning"),
                    QStringLiteral("h はキャンバス比に固定されるため指定値を無視しました"));
            }
            return response;
        })
    }, dynamicZoomOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_clip_enabled"),
        QStringLiteral("映像・音声クリップの有効状態を切り替える。Null Object は対象外。取り消し可能。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("enabled"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
        }), {QStringLiteral("clipIndex"), QStringLiteral("enabled")}),
        guardedWrite(QStringLiteral("set_clip_enabled"),
            [this](const QJsonObject &args, QString *err) -> QJsonObject {
                if (!rejectUnknownArguments(args, {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                        QStringLiteral("clipIndex"), QStringLiteral("enabled")}, err)) return {};
                if (!args.value(QStringLiteral("enabled")).isBool())
                    return setError(err, QStringLiteral("enabled must be a boolean")), QJsonObject();
                ClipTarget target;
                Timeline *currentTimeline = timeline();
                if (!readClipTarget(args, m_window, currentTimeline, &target, err)) return {};
                const bool enabled = args.value(QStringLiteral("enabled")).toBool();
                UndoManager *undoManager = currentTimeline->undoManager();
                const quint64 undoSerialBefore = undoManager
                    ? undoManager->saveSerial() : 0;
                if (!currentTimeline->setClipEnabled(target.audio ? TrackKind::Audio : TrackKind::Video,
                        target.trackIndex, target.clipIndex, enabled))
                    return setError(err, QStringLiteral("clip is locked or is a Null Object")), QJsonObject();
                const quint64 undoSerialAfter = undoManager
                    ? undoManager->saveSerial() : 0;
                const bool undoRecorded = undoManager
                    && undoSerialAfter > undoSerialBefore;
                syncSelectionAfterEdit();
                return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("enabled"), enabled},
                                   {QStringLiteral("undoRecorded"), undoRecorded}};
            })
    }, schemaWithRequired(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("enabled"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("undoRecorded"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
    }, {QStringLiteral("ok"), QStringLiteral("enabled"), QStringLiteral("undoRecorded")})));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_clip_label"),
        QStringLiteral("指定クリップのラベルカラーを設定する。label は none / red / orange / yellow / green / cyan / blue / purple / pink。kind/trackIndex 省略時は video トラック 0。clipIndex は get_timeline の index。変更後の値は get_timeline の label で確認でき、Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("label"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), clipLabelEnum()},
                {QStringLiteral("description"),
                 QStringLiteral("ラベルカラー。none で解除")}
            }}
        }), {QStringLiteral("clipIndex"), QStringLiteral("label")}),
        guardedWrite(QStringLiteral("set_clip_label"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("label")},
                                        err)) {
                return {};
            }
            QString labelId;
            if (!requiredString(args, QStringLiteral("label"), &labelId, err))
                return {};
            ClipLabel label = ClipLabel::None;
            if (!parseClipLabel(labelId, &label)) {
                return setError(err,
                                QStringLiteral("label must be one of: %1")
                                    .arg(clipLabelIds().join(QStringLiteral(", ")))),
                       QJsonObject();
            }

            ClipTarget target;
            Timeline* currentTimeline = timeline();
            if (!readClipTarget(args, m_window, currentTimeline, &target, err))
                return {};
            if (target.track->isLocked())
                return setError(err, QStringLiteral("track is locked")), QJsonObject();

            const TrackKind kind = target.audio ? TrackKind::Audio : TrackKind::Video;
            if (!currentTimeline->setClipLabel(kind, target.trackIndex,
                                               target.clipIndex, label)) {
                return setError(err, QStringLiteral("clip label could not be set")),
                       QJsonObject();
            }
            syncSelectionAfterEdit();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("kind"), target.audio
                    ? QStringLiteral("audio") : QStringLiteral("video")},
                {QStringLiteral("trackIndex"), target.trackIndex},
                {QStringLiteral("clipIndex"), target.clipIndex},
                {QStringLiteral("label"), clipLabelToString(label)}
            };
        })
    }, setClipLabelOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("trim_clip"),
        QStringLiteral("指定した映像クリップを、タイムライン絶対時刻 (秒) の timeSec でトリムする。edge=in はクリップの開始位置を保ったまま timeSec 時点の内容を新しい先頭にし、以降が (timeSec−開始) だけ左へ詰まる (RippleIn)。edge=out は末尾を timeSec にし後続が詰まる (RippleOut)。kind は video のみ対応し、同じ linkGroup の音声クリップ (A1 など) も同じ量だけトリムして映像と同期を保つ。ripple は既定 true。現在のトリムエンジンに非リップル種別がないため ripple:false は拒否する。タイムラインを変更する破壊的操作で、Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("edge"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), QJsonArray{
                    QStringLiteral("in"), QStringLiteral("out")
                }},
                {QStringLiteral("description"),
                 QStringLiteral("トリムする端。in は先頭、out は末尾")}
            }},
            {QStringLiteral("timeSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("minimum"), 0},
                {QStringLiteral("description"),
                 QStringLiteral("目標位置。タイムライン絶対時刻 (秒)、クリップ内相対時刻ではない")}
            }},
            {QStringLiteral("ripple"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("boolean")},
                {QStringLiteral("default"), true},
                {QStringLiteral("description"),
                 QStringLiteral("後続クリップを詰めるリップル。既定 true。false は現在未対応")}
            }}
        }), {QStringLiteral("clipIndex"), QStringLiteral("edge"),
            QStringLiteral("timeSec")}),
        guardedWrite(QStringLiteral("trim_clip"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("edge"),
                                         QStringLiteral("timeSec"), QStringLiteral("ripple")},
                                        err))
                return {};
            QString edge;
            if (!requiredString(args, QStringLiteral("edge"), &edge, err))
                return {};
            if (edge != QStringLiteral("in") && edge != QStringLiteral("out"))
                return setError(err, QStringLiteral("edge must be in or out")), QJsonObject();

            double timeSec = 0.0;
            if (!requiredFiniteNumber(args, QStringLiteral("timeSec"), &timeSec, err))
                return {};
            if (timeSec < 0.0)
                return setError(err, QStringLiteral("timeSec must be non-negative")), QJsonObject();

            bool ripple = true;
            if (args.contains(QStringLiteral("ripple"))) {
                if (!args.value(QStringLiteral("ripple")).isBool())
                    return setError(err, QStringLiteral("ripple must be a boolean")), QJsonObject();
                ripple = args.value(QStringLiteral("ripple")).toBool();
            }
            if (!ripple)
                return setError(err, QStringLiteral("ripple:false is not supported by the trim engine")),
                       QJsonObject();

            ClipTarget target;
            if (!readClipTarget(args, m_window, timeline(), &target, err))
                return {};
            if (target.audio)
                return setError(err, QStringLiteral("trim_clip supports video clips only")), QJsonObject();
            if (target.track->isLocked())
                return setError(err, QStringLiteral("track is locked")), QJsonObject();

            const trimops::TrimType trimType = edge == QStringLiteral("in")
                ? trimops::TrimType::RippleIn : trimops::TrimType::RippleOut;
            const double deltaSec = timeSec
                - (edge == QStringLiteral("in") ? target.startSec : target.endSec);
            Timeline* currentTimeline = timeline();
            if (!currentTimeline->applyTrimLinked(target.track, target.clipIndex,
                                                  trimType, deltaSec, err))
                return {};
            // Timeline::applyTrimLinked (TimelineTrack::applyTrim) emits modified()
            // but deliberately does not push an undo state; keep this MCP
            // operation (video + linked audio) as one undo step.
            currentTimeline->saveUndoState(QStringLiteral("トリム"));
            syncSelectionAfterEdit();

            const ClipInfo& trimmed = target.track->clips().at(target.clipIndex);
            const double newStartSec = target.startSec;
            const double newEndSec = newStartSec + trimmed.effectiveDuration();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("kind"), QStringLiteral("video")},
                {QStringLiteral("trackIndex"), target.trackIndex},
                {QStringLiteral("clipIndex"), target.clipIndex},
                {QStringLiteral("edge"), edge},
                {QStringLiteral("ripple"), ripple},
                {QStringLiteral("startSec"), newStartSec},
                {QStringLiteral("endSec"), newEndSec}
            };
        })
    }, trimClipOutputSchema));

    for (bool decompose : {false, true}) {
        const QString name = decompose ? QStringLiteral("decompose_render_in_place")
                                       : QStringLiteral("render_in_place");
        QJsonObject properties = clipProperties;
        properties.remove(QStringLiteral("kind"));
        if (!decompose) {
            properties.insert(QStringLiteral("kind"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), QJsonArray{QStringLiteral("video")}}});
            properties.insert(QStringLiteral("codec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), QJsonArray{QStringLiteral("h264"), QStringLiteral("prores")}}});
            properties.insert(QStringLiteral("handlesSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("minimum"), 0.0}, {QStringLiteral("maximum"), 5.0}});
        }
        QJsonObject outputProperties{
            {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}};
        QStringList requiredOutput{QStringLiteral("ok")};
        if (!decompose) {
            outputProperties.insert(QStringLiteral("outputPath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
            for (const QString &key : {QStringLiteral("replaced"), QStringLiteral("linkedAudioReplaced")})
                outputProperties.insert(key, QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}});
            requiredOutput << QStringLiteral("outputPath") << QStringLiteral("replaced") << QStringLiteral("linkedAudioReplaced");
        }
        m_registry->registerTool(withOutputSchema({name,
            decompose ? QStringLiteral("焼き込み前の映像とリンク音声を1回の操作で復元する。取り消し可能。")
                      : QStringLiteral("映像の効果とリンク音声を焼き込み、差し替える。完了まで待機する。取り消し可能。"),
            schemaWithRequired(properties, decompose
                ? QStringList{QStringLiteral("trackIndex"), QStringLiteral("clipIndex")}
                : QStringList{QStringLiteral("kind"), QStringLiteral("trackIndex"), QStringLiteral("clipIndex")}),
            guardedWrite(name, [this, decompose](const QJsonObject &args, QString *err) -> QJsonObject {
                const QStringList allowed = decompose
                    ? QStringList{QStringLiteral("trackIndex"), QStringLiteral("clipIndex")}
                    : QStringList{QStringLiteral("kind"), QStringLiteral("trackIndex"), QStringLiteral("clipIndex"),
                                  QStringLiteral("codec"), QStringLiteral("handlesSec")};
                if (!rejectUnknownArguments(args, allowed, err)) return {};
                if (!args.contains(QStringLiteral("trackIndex")))
                    return setError(err, QStringLiteral("trackIndex が必要です")), QJsonObject();
                if (!decompose && args.value(QStringLiteral("kind")).toString() != QStringLiteral("video"))
                    return setError(err, QStringLiteral("kind は video を指定してください")), QJsonObject();
                ClipTarget target;
                if (!readClipTarget(args, m_window, timeline(), &target, err)) return {};
                if (decompose) {
                    if (!renderinplace::decomposeRenderInPlace(*timeline(), target.trackIndex, target.clipIndex))
                        return setError(err, QStringLiteral("元のクリップに戻せません")), QJsonObject();
                    syncSelectionAfterEdit();
                    return QJsonObject{{QStringLiteral("ok"), true}};
                }
                renderinplace::Options options;
                options.projectFilePath = m_window->m_projectFilePath;
                options.fps = qMax(1, m_window->m_projectConfig.fps);
                if (args.contains(QStringLiteral("codec"))
                    && !requiredString(args, QStringLiteral("codec"), &options.codec, err)) return {};
                if (args.contains(QStringLiteral("handlesSec"))
                    && !finiteNumberForMcp(args, QStringLiteral("handlesSec"), &options.handlesSec, err)) return {};
                QString path;
                if (!renderinplace::renderClipInPlace(*timeline(), target.trackIndex, target.clipIndex, options, &path, err))
                    return {};
                bool linkedAudio = false;
                for (const auto *track : timeline()->audioTracks())
                    for (const auto &clip : track->clips())
                        linkedAudio |= clip.filePath == path && bool(clip.renderInPlaceOriginal);
                syncSelectionAfterEdit();
                return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("outputPath"), path},
                    {QStringLiteral("replaced"), true}, {QStringLiteral("linkedAudioReplaced"), linkedAudio}};
            })
        }, outputSchemaOf(outputProperties, requiredOutput)));
    }

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_transition"),
        QStringLiteral("video は V1、audio は指定音声トラックのクリップにトランジションを設定する。video の type は TransitionType の識別子で None は解除する。audio では CrossDissolve (コンスタントパワーの隣接クロスフェード)、FadeIn、FadeOut のみ許可し、None を含む他の type はエラー。audio の変更は映像側へミラーしない。durationSec は秒、既定 0.5、範囲 0.1..5.0。alignment は Center / Start / End (既定 Center)、easing は Linear / EaseIn / EaseOut / EaseInOut (既定 Linear)。タイムラインを変更する破壊的操作で、Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(mergedProperties(clipProperties, QJsonObject{
            {QStringLiteral("type"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("enum"), transitionTypeEnum()},
                {QStringLiteral("description"),
                 QStringLiteral("TransitionType の識別子。video は None で解除。kind=audio では CrossDissolve / FadeIn / FadeOut のみ許可")}
            }},
            {QStringLiteral("alignment"), transitionIdentifierSchema(transitionAlignmentNames())},
            {QStringLiteral("easing"), transitionIdentifierSchema(transitionEasingNames())},
            {QStringLiteral("softness"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("minimum"), 0.0}, {QStringLiteral("maximum"), 1.0}}},
            {QStringLiteral("borderWidth"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("minimum"), 0.0}, {QStringLiteral("maximum"), 50.0}}},
            {QStringLiteral("borderColor"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("pattern"), QStringLiteral("^#[0-9a-fA-F]{6}$")}}},
            {QStringLiteral("durationSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("minimum"), 0.1},
                {QStringLiteral("maximum"), 5.0},
                {QStringLiteral("default"), 0.5},
                {QStringLiteral("description"),
                 QStringLiteral("トランジション長 (秒)。0.1..5.0、既定 0.5。None では無視")}
            }}
        }), {QStringLiteral("clipIndex"), QStringLiteral("type")}),
        guardedWrite(QStringLiteral("set_transition"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                         QStringLiteral("clipIndex"), QStringLiteral("type"),
                                         QStringLiteral("durationSec"), QStringLiteral("alignment"),
                                         QStringLiteral("easing"), QStringLiteral("softness"),
                                         QStringLiteral("borderWidth"), QStringLiteral("borderColor")},
                                        err))
                return {};
            QString typeName;
            if (!requiredString(args, QStringLiteral("type"), &typeName, err))
                return {};
            TransitionType type = TransitionType::None;
            if (!transitionTypeFromName(typeName, &type))
                return setError(err, QStringLiteral("type is not a valid TransitionType identifier")),
                       QJsonObject();

            int alignmentIndex = 0;
            int easingIndex = 0;
            const auto parseIdentifier = [&](const QString& key, const QStringList& names,
                                              int* index) {
                if (!args.contains(key)) return true;
                QString name;
                if (!requiredString(args, key, &name, err)) return false;
                *index = names.indexOf(name);
                return *index >= 0 || setError(err, key + QStringLiteral(" の識別子が不正です"));
            };
            if (!parseIdentifier(QStringLiteral("alignment"), transitionAlignmentNames(), &alignmentIndex)
                || !parseIdentifier(QStringLiteral("easing"), transitionEasingNames(), &easingIndex))
                return {};
            const auto alignment = static_cast<TransitionAlignment>(alignmentIndex);
            const auto easing = static_cast<TransitionEasing>(easingIndex);
            double softness = 0.0, borderWidth = 0.0;
            if (args.contains(QStringLiteral("softness"))
                && !finiteNumberForMcp(args, QStringLiteral("softness"), &softness, err)) return {};
            if (args.contains(QStringLiteral("borderWidth"))
                && !finiteNumberForMcp(args, QStringLiteral("borderWidth"), &borderWidth, err)) return {};
            if (softness < 0.0 || softness > 1.0 || borderWidth < 0.0 || borderWidth > 50.0)
                return setError(err, QStringLiteral("ソフトネスは0..1、境界線の幅は0..50で指定してください")), QJsonObject();
            QColor borderColor = Qt::white;
            if (args.contains(QStringLiteral("borderColor"))) {
                QString color;
                if (!requiredString(args, QStringLiteral("borderColor"), &color, err)) return {};
                bool valid = color.size() == 7 && color.startsWith(QLatin1Char('#'));
                for (int i = 1; i < color.size(); ++i) {
                    const ushort c = color.at(i).unicode();
                    valid = valid && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'));
                }
                if (!valid) return setError(err, QStringLiteral("境界線の色は #RRGGBB で指定してください")), QJsonObject();
                borderColor = QColor(color);
            }
            const bool ignoredEdges = !supportsEdgeParams(type)
                && (args.contains(QStringLiteral("softness")) || args.contains(QStringLiteral("borderWidth"))
                    || args.contains(QStringLiteral("borderColor")));
            const QString edgeWarning = args.contains(QStringLiteral("softness"))
                ? QStringLiteral("この type ではソフトネスは無視されます")
                : QStringLiteral("この type では境界線は無視されます");

            double durationSec = 0.5;
            if (!positiveFiniteNumber(args, QStringLiteral("durationSec"), 0.5,
                                      &durationSec, err))
                return {};
            if (durationSec < 0.1 || durationSec > 5.0)
                return setError(err, QStringLiteral("durationSec must be in range [0.1, 5.0] seconds")),
                       QJsonObject();

            ClipTarget target;
            if (!readClipTarget(args, m_window, timeline(), &target, err))
                return {};

            if (target.audio) {
                if (target.track->isLocked())
                    return setError(err, QStringLiteral("track is locked")), QJsonObject();
                if (type != TransitionType::CrossDissolve
                    && type != TransitionType::FadeIn
                    && type != TransitionType::FadeOut) {
                    return setError(err, QStringLiteral(
                        "audio set_transition supports CrossDissolve, FadeIn, or FadeOut only")),
                           QJsonObject();
                }
                Timeline* currentTimeline = timeline();
                QString audioError;
                const auto before = snapshotTrackClips(currentTimeline);
                auto clips = target.track->clips();
                const bool applied = type == TransitionType::CrossDissolve
                    ? audioxfade::applyCrossfade(clips, target.clipIndex, durationSec, &audioError)
                    : audioxfade::applyFade(clips, target.clipIndex,
                        type == TransitionType::FadeIn
                            ? AudioFadeEdge::In : AudioFadeEdge::Out,
                        durationSec, &audioError);
                if (!applied)
                    return setError(err, audioError), QJsonObject();

                auto setShape = [&](Transition& transition) {
                    transition.alignment = alignment;
                    transition.easing = easing;
                };
                if (type == TransitionType::FadeIn)
                    setShape(clips[target.clipIndex].leadIn);
                else
                    setShape(clips[target.clipIndex].trailOut);
                if (type == TransitionType::CrossDissolve)
                    setShape(clips[target.clipIndex + 1].leadIn);
                target.track->setClips(clips);
                auto mattes = currentTimeline->trackMatteEntries();
                auto parents = currentTimeline->clipParentEntries();
                // The public parent carrier also contains the sequence store,
                // which is not a clip key and must survive the clip-only remap.
                const QString sequenceStoreKey = timeline_nesting::sequenceStoreParentKey();
                const QString sequenceStore = parents.take(sequenceStoreKey);
                remapTimelineCarrierAfterMutation(currentTimeline, mattes, before);
                remapClipParentEntriesAfterMutation(currentTimeline, parents, before);
                if (!sequenceStore.isEmpty())
                    parents.insert(sequenceStoreKey, sequenceStore);
                currentTimeline->setTrackMatteEntries(mattes);
                currentTimeline->setClipParentEntries(parents);
                currentTimeline->saveUndoState(type == TransitionType::CrossDissolve
                    ? QStringLiteral("音声クロスフェード")
                    : type == TransitionType::FadeIn ? QStringLiteral("音声フェードイン")
                                                     : QStringLiteral("音声フェードアウト"));
                emit target.track->modified();

                const ClipInfo& updated = target.track->clips().at(target.clipIndex);
                QJsonObject response{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("kind"), QStringLiteral("audio")},
                    {QStringLiteral("trackIndex"), target.trackIndex},
                    {QStringLiteral("clipIndex"), target.clipIndex},
                    {QStringLiteral("type"), typeName},
                    {QStringLiteral("durationSec"), durationSec},
                    {QStringLiteral("leadIn"), transitionToJson(updated.leadIn)},
                    {QStringLiteral("trailOut"), transitionToJson(updated.trailOut)}
                };
                if (ignoredEdges) response.insert(QStringLiteral("warning"), edgeWarning);
                return response;
            }

            if (target.trackIndex != 0)
                return setError(err, QStringLiteral("set_transition supports video track 0 only")),
                       QJsonObject();
            if (type == TransitionType::None) {
                const ClipInfo& targetClip = target.track->clips().at(target.clipIndex);
                if (targetClip.leadIn.type == TransitionType::None
                    && targetClip.trailOut.type == TransitionType::None) {
                    return setError(err, QStringLiteral("clip has no transition to clear")),
                           QJsonObject();
                }
            }

            Timeline* currentTimeline = timeline();
            bool previousAudio = false;
            int previousTrack = -1;
            int previousClip = -1;
            for (int trackIndex = 0;
                 trackIndex < currentTimeline->videoTracks().size(); ++trackIndex) {
                TimelineTrack* track = currentTimeline->videoTracks().at(trackIndex);
                if (track && track->selectedClip() >= 0) {
                    previousTrack = trackIndex;
                    previousClip = track->selectedClip();
                    break;
                }
            }
            if (previousTrack < 0) {
                for (int trackIndex = 0;
                     trackIndex < currentTimeline->audioTracks().size(); ++trackIndex) {
                    TimelineTrack* track = currentTimeline->audioTracks().at(trackIndex);
                    if (track && track->selectedClip() >= 0) {
                        previousAudio = true;
                        previousTrack = trackIndex;
                        previousClip = track->selectedClip();
                        break;
                    }
                }
            }

            auto restoreSelection = [&]() {
                QString ignored;
                if (previousTrack >= 0)
                    currentTimeline->selectClipByIndex(previousAudio, previousTrack,
                                                       previousClip, &ignored);
                else
                    currentTimeline->clearSelection();
                syncSelectionAfterEdit();
            };
            QString selectionError;
            if (!currentTimeline->selectClipByIndex(false, 0, target.clipIndex,
                                                    &selectionError)) {
                restoreSelection();
                return setError(err, selectionError), QJsonObject();
            }

            Transition transition;
            transition.type = type;
            transition.duration = durationSec;
            transition.alignment = alignment;
            transition.easing = easing;
            if (supportsEdgeParams(type)) {
                transition.softness = softness;
                transition.borderWidth = borderWidth;
                transition.borderColor = borderColor;
            }
            if (type == TransitionType::None)
                currentTimeline->clearTransitionsOnSelected();
            else
                currentTimeline->applyTransitionToSelected(transition);
            restoreSelection();

            const ClipInfo& updated = target.track->clips().at(target.clipIndex);
            QJsonObject response{
                {QStringLiteral("ok"), true},
                {QStringLiteral("kind"), QStringLiteral("video")},
                {QStringLiteral("trackIndex"), 0},
                {QStringLiteral("clipIndex"), target.clipIndex},
                {QStringLiteral("type"), transitionTypeNames().at(static_cast<int>(type))},
                {QStringLiteral("durationSec"),
                 type == TransitionType::None ? 0.0 : durationSec},
                {QStringLiteral("leadIn"), transitionToJson(updated.leadIn)},
                {QStringLiteral("trailOut"), transitionToJson(updated.trailOut)}
            };
            if (ignoredEdges) response.insert(QStringLiteral("warning"), edgeWarning);
            return response;
        })
    }, setTransitionOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("add_text_overlay"),
        QStringLiteral("V1 に通常のテキスト／テロップを追加する。startSec と endSec はタイムライン絶対時刻 (秒) で、endSec は startSec より後にする。区間と重なる V1 の全クリップに付くので、クリップ境界をまたいでも表示される (重なるクリップが無ければエラー。応答の clipIndices が付いたクリップ)。x / y は正規化座標 0..1、fontSize はポイント単位で 6..256 (既定 32)、color は QColor/CSS 形式 (既定 #ffffff)。この操作は Ctrl+Z / undo ツールで戻せる。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("text"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("description"), QStringLiteral("表示するテキスト。空文字列は不可")}
            }},
            {QStringLiteral("startSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("minimum"), 0},
                {QStringLiteral("description"), QStringLiteral("表示開始位置 (秒、タイムライン絶対時刻)")}
            }},
            {QStringLiteral("endSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("minimum"), 0},
                {QStringLiteral("description"), QStringLiteral("表示終了位置 (秒、タイムライン絶対時刻)")}
            }},
            {QStringLiteral("x"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("minimum"), 0.0},
                {QStringLiteral("maximum"), 1.0},
                {QStringLiteral("default"), 0.5},
                {QStringLiteral("description"), QStringLiteral("中心 X の正規化座標 0..1、既定 0.5")}
            }},
            {QStringLiteral("y"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("minimum"), 0.0},
                {QStringLiteral("maximum"), 1.0},
                {QStringLiteral("default"), 0.85},
                {QStringLiteral("description"), QStringLiteral("中心 Y の正規化座標 0..1、既定 0.85")}
            }},
            {QStringLiteral("fontSize"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 6},
                {QStringLiteral("maximum"), 256},
                {QStringLiteral("default"), 32},
                {QStringLiteral("description"), QStringLiteral("フォントサイズ (pt)、6..256、既定 32")}
            }},
            {QStringLiteral("color"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")},
                {QStringLiteral("default"), QStringLiteral("#ffffff")},
                {QStringLiteral("description"), QStringLiteral("文字色。QColor/CSS 形式、既定 #ffffff")}
            }}
        }, {QStringLiteral("text"), QStringLiteral("startSec"), QStringLiteral("endSec")}),
        guardedWrite(QStringLiteral("add_text_overlay"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("text"), QStringLiteral("startSec"),
                                         QStringLiteral("endSec"), QStringLiteral("x"),
                                         QStringLiteral("y"), QStringLiteral("fontSize"),
                                         QStringLiteral("color")},
                                        err))
                return {};
            QString text;
            if (!requiredString(args, QStringLiteral("text"), &text, err))
                return {};
            if (text.trimmed().isEmpty())
                return setError(err, QStringLiteral("text must not be empty")), QJsonObject();

            double startSec = 0.0;
            double endSec = 0.0;
            if (!requiredFiniteNumber(args, QStringLiteral("startSec"), &startSec, err)
                || !requiredFiniteNumber(args, QStringLiteral("endSec"), &endSec, err))
                return {};
            if (startSec < 0.0 || endSec < 0.0)
                return setError(err, QStringLiteral("text times must be non-negative")), QJsonObject();
            if (endSec <= startSec)
                return setError(err, QStringLiteral("endSec must be greater than startSec")),
                       QJsonObject();

            double x = 0.5;
            double y = 0.85;
            if (args.contains(QStringLiteral("x"))) {
                if (!finiteNumberForMcp(args, QStringLiteral("x"), &x, err))
                    return {};
                if (x < 0.0 || x > 1.0)
                    return setError(err, QStringLiteral("x must be in range [0, 1]")),
                           QJsonObject();
            }
            if (args.contains(QStringLiteral("y"))) {
                if (!finiteNumberForMcp(args, QStringLiteral("y"), &y, err))
                    return {};
                if (y < 0.0 || y > 1.0)
                    return setError(err, QStringLiteral("y must be in range [0, 1]")),
                           QJsonObject();
            }

            int fontSize = 32;
            if (!positiveInteger(args, QStringLiteral("fontSize"), 32,
                                 &fontSize, err))
                return {};
            if (fontSize < 6 || fontSize > 256)
                return setError(err, QStringLiteral("fontSize must be in range [6, 256]")),
                       QJsonObject();

            QString colorText = QStringLiteral("#ffffff");
            if (args.contains(QStringLiteral("color"))
                && !requiredString(args, QStringLiteral("color"), &colorText, err))
                return {};
            const QColor color(colorText);
            if (!color.isValid())
                return setError(err, QStringLiteral("color must be a valid QColor/CSS color")),
                       QJsonObject();

            Timeline* currentTimeline = timeline();
            if (!m_window || !currentTimeline)
                return setError(err, QStringLiteral("editor not available")), QJsonObject();

            EnhancedTextOverlay overlay;
            overlay.text = text;
            QFont font = overlay.font;
            font.setPointSize(fontSize);
            overlay.font = font;
            overlay.color = color;
            overlay.backgroundColor = QColor(0, 0, 0, 0);
            overlay.x = x;
            overlay.y = y;
            overlay.startTime = startSec;
            overlay.endTime = endSec;
            // レンダラはその時刻にアクティブな V1 クリップのオーバーレイだけを焼き込む
            // ので、区間と重なる全クリップへ付ける (clip 0 固定だと 2 個目以降の
            // クリップの時間帯に出したテキストが表示されない)。
            const QVector<int> touchedClips =
                currentTimeline->addTextOverlayToVideoClipsInRange(overlay, startSec, endSec);
            if (touchedClips.isEmpty()) {
                return setError(err, QStringLiteral("V1 に startSec..endSec (%1..%2 秒) と重なるクリップがありません。get_timeline でクリップの時間帯を確認してください")
                                         .arg(startSec).arg(endSec)),
                       QJsonObject();
            }
            if (m_window->m_player)
                m_window->m_player->setTextOverlays(currentTimeline->timelineTextOverlays());

            QJsonArray clipIndices;
            for (int clipIndex : touchedClips)
                clipIndices.append(clipIndex);
            const int index = currentTimeline->videoTracks().first()->clips()
                                  .at(touchedClips.first()).textManager.count() - 1;
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("index"), index},
                {QStringLiteral("clipIndices"), clipIndices},
                {QStringLiteral("text"), overlay.text},
                {QStringLiteral("startSec"), overlay.startTime},
                {QStringLiteral("endSec"), overlay.endTime},
                {QStringLiteral("x"), overlay.x},
                {QStringLiteral("y"), overlay.y},
                {QStringLiteral("fontSize"), overlay.font.pointSize()},
                {QStringLiteral("color"), overlay.color.name(QColor::HexArgb)}
            };
        })
    }, addTextOverlayOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("add_caption"),
        QStringLiteral("字幕エディタが未オープンなら内部で生成する (画面には出さない)。字幕エディタの字幕一覧に 1 件追加し、"
                       "タイムラインへの反映は apply_captions を呼ぶ。この操作自体は undo 対象外。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("text"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("string")}
            }},
            {QStringLiteral("startSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")}
            }},
            {QStringLiteral("endSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")}
            }}
        }, {QStringLiteral("text"), QStringLiteral("startSec"), QStringLiteral("endSec")}),
        guardedWrite(QStringLiteral("add_caption"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args,
                                        {QStringLiteral("text"), QStringLiteral("startSec"),
                                         QStringLiteral("endSec")}, err))
                return {};
            QString text;
            if (!requiredString(args, QStringLiteral("text"), &text, err))
                return {};
            double startSec = 0.0;
            double endSec = 0.0;
            if (!requiredFiniteNumber(args, QStringLiteral("startSec"), &startSec, err)
                || !requiredFiniteNumber(args, QStringLiteral("endSec"), &endSec, err)) {
                return {};
            }
            if (startSec < 0.0 || endSec < 0.0)
                return setError(err, QStringLiteral("caption times must be non-negative")), QJsonObject();
            if (endSec <= startSec) {
                setError(err, QStringLiteral("endSec must be greater than startSec"));
                return {};
            }
            constexpr double kMaxCaptionSec =
                static_cast<double>(std::numeric_limits<qint64>::max()) / 1000.0;
            if (startSec > kMaxCaptionSec || endSec > kMaxCaptionSec)
                return setError(err, QStringLiteral("caption time is too large")), QJsonObject();
            CaptionEditorDialog* dialog = m_window
                ? m_window->ensureCaptionEditorDialog() : nullptr;
            if (!dialog)
                return setError(err, QStringLiteral("editor not available")), QJsonObject();

            caption::Track track = dialog->track();
            const QList<caption::Clip> oldClips = track.clips();
            const qint64 startMs = qRound64(startSec * 1000.0);
            const qint64 endMs = qRound64(endSec * 1000.0);
            if (endMs <= startMs) {
                setError(err, QStringLiteral("endSec must be greater than startSec"));
                return {};
            }
            int insertIndex = 0;
            for (const caption::Clip& clip : oldClips) {
                if (clip.startMs <= startMs)
                    ++insertIndex;
            }

            // 字幕は CaptionEditorDialog が持つ caption::Track 側の状態で、
            // Timeline::currentState() のスナップショットには入らない。ここで
            // saveUndoState を呼ぶと「押しても何も戻らない Ctrl+Z」を 1 段積むだけ
            // になるので呼ばない。取り消しは字幕エディタ側の責務。
            caption::Clip captionClip;
            captionClip.startMs = startMs;
            captionClip.endMs = endMs;
            captionClip.text = text;
            track.addClip(captionClip);
            track.sortByStart();
            dialog->setTrack(track);
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("index"), insertIndex},
                {QStringLiteral("captionCount"), track.clipCount()}
            };
        })
    }, addCaptionOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("apply_captions"),
        QStringLiteral("字幕エディタに保持されている字幕を V1 の1語字幕オーバーレイとしてタイムラインへ適用する (字幕エディタの「1語字幕をタイムラインに適用」と同じ経路)。既存の生成済み1語字幕は置き換える。Ctrl+Z / undo ツールで戻せる (戻るのはタイムライン側だけで、字幕エディタの一覧は戻らない)。"),
        objectSchema(),
        guardedWrite(QStringLiteral("apply_captions"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {}, err))
                return {};
            if (!m_window || !timeline())
                return setError(err, QStringLiteral("エディタまたはタイムラインを利用できません")),
                       QJsonObject();

            CaptionEditorDialog* dialog = m_window->ensureCaptionEditorDialog();
            if (!dialog)
                return setError(err, QStringLiteral("エディタまたはタイムラインを利用できません")),
                       QJsonObject();
            const caption::Track track = dialog->track();
            if (track.clipCount() <= 0)
                return setError(err,
                                QStringLiteral("適用できる字幕がありません。add_caption で追加してください。")),
                       QJsonObject();

            for (const caption::Clip& clip : track.clips()) {
                if (clip.text.trimmed().isEmpty())
                    return setError(err,
                                    QStringLiteral("空の字幕はタイムラインへ適用できません。")),
                           QJsonObject();
                if (clip.endMs <= clip.startMs)
                    return setError(err,
                                    QStringLiteral("字幕の終了時刻は開始時刻より後にしてください。")),
                           QJsonObject();
            }

            QString error;
            int appliedCount = 0;
            if (!m_window->applyCaptionEditorTrackToTimeline(&error, &appliedCount))
                return setError(err, error), QJsonObject();

            m_window->updateEditActions();
            Timeline* currentTimeline = timeline();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("appliedCount"), appliedCount},
                {QStringLiteral("captionCount"), dialog->track().clipCount()},
                {QStringLiteral("timelineCaptionCount"), currentTimeline
                    ? currentTimeline->generatedCaptionOverlays().size() : 0}
            };
        })
    }, applyCaptionsOutputSchema));

    const QJsonObject captionListOutputSchema = outputSchemaOf(QJsonObject{
        {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
        {QStringLiteral("captionCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
    }, {QStringLiteral("ok"), QStringLiteral("captionCount")});

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("remove_caption"),
        QStringLiteral("字幕エディタの一覧から index (get_captions の captions[].index) の字幕を 1 件削除する。タイムラインへ反映するには apply_captions を呼ぶ。この操作自体は undo 対象外。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("index"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("integer")},
                {QStringLiteral("minimum"), 0}
            }}
        }, {QStringLiteral("index")}),
        guardedWrite(QStringLiteral("remove_caption"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("index")}, err))
                return {};
            if (!args.contains(QStringLiteral("index")))
                return setError(err, QStringLiteral("index is required")), QJsonObject();
            int index = -1;
            if (!nonNegativeInteger(args, QStringLiteral("index"), -1, &index, err))
                return {};
            CaptionEditorDialog* dialog = m_window
                ? m_window->ensureCaptionEditorDialog() : nullptr;
            if (!dialog)
                return setError(err, QStringLiteral("editor not available")), QJsonObject();
            caption::Track track = dialog->track();
            if (index < 0 || index >= track.clipCount()) {
                return setError(err, QStringLiteral("index is out of range (字幕は %1 件: 0..%2)")
                                         .arg(track.clipCount()).arg(track.clipCount() - 1)),
                       QJsonObject();
            }
            track.removeClipAt(index);
            dialog->setTrack(track);
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("captionCount"), track.clipCount()}
            };
        })
    }, captionListOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("clear_captions"),
        QStringLiteral("字幕エディタの一覧を空にする。タイムライン上の生成済み字幕はそのままなので、消したい場合は続けて apply_captions を呼べないことに注意 (空の一覧は適用できない)。undo ツールでタイムライン側を戻す。この操作自体は undo 対象外。"),
        objectSchema(),
        guardedWrite(QStringLiteral("clear_captions"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {}, err))
                return {};
            CaptionEditorDialog* dialog = m_window
                ? m_window->ensureCaptionEditorDialog() : nullptr;
            if (!dialog)
                return setError(err, QStringLiteral("editor not available")), QJsonObject();
            caption::Track track = dialog->track();
            track.clear();
            dialog->setTrack(track);
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("captionCount"), track.clipCount()}
            };
        })
    }, captionListOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("set_playhead"),
        QStringLiteral("再生ヘッドを指定時刻へ移動する。timeSec が範囲外の場合はエラーにせず [0, タイムライン総尺] に丸め、実際に設定した位置を playheadSec で返す。VideoPlayer もシークし、停止中はプレビューが指定時刻のフレームに更新される (描画はイベントループ後)。応答の playing は呼び出し前に再生中だったか、previewSeekRequested は VideoPlayer にシークを要求したかを示す。編集状態を変える操作ではなく、タイムライン編集の Undo / redo には影響しない。"),
        schemaWithRequired(QJsonObject{
            {QStringLiteral("timeSec"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("description"),
                 QStringLiteral("タイムライン絶対時刻 (秒)。範囲外は [0, タイムライン総尺] に丸める。")}
            }}
        }, {QStringLiteral("timeSec")}),
        guardedWrite(QStringLiteral("set_playhead"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {QStringLiteral("timeSec")}, err))
                return {};
            double timeSec = 0.0;
            if (!requiredFiniteNumber(args, QStringLiteral("timeSec"), &timeSec, err))
                return {};
            if (!m_window || !timeline())
                return setError(err, QStringLiteral("editor not available")), QJsonObject();
            if (timeSec < 0.0)
                timeSec = 0.0;
            const double duration = qMax(0.0, timeline()->totalDuration());
            timeSec = qMin(timeSec, duration);
            timeline()->setPlayheadPosition(timeSec);
            VideoPlayer* player = m_window->m_player;
            const bool playing = player && player->isPlaying();
            if (player)
                player->seek(qRound(timeSec * 1000.0));
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("playheadSec"), timeSec},
                {QStringLiteral("playing"), playing},
                {QStringLiteral("previewSeekRequested"), player != nullptr}
            };
        })
    }, setPlayheadOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("undo"),
        QStringLiteral("直前のタイムライン変更を取り消す破壊的操作。Ctrl+Z / undo ツールで記録済みの変更を戻せる。"),
        objectSchema(),
        guardedWrite(QStringLiteral("undo"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {}, err))
                return {};
            if (!m_window || !timeline())
                return setError(err, QStringLiteral("editor not available")), QJsonObject();
            if (!timeline()->canUndo())
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("reason"), QStringLiteral("nothing to undo")}};
            timeline()->undo();
            syncSelectionAfterEdit();
            return QJsonObject{{QStringLiteral("ok"), true}};
        })
    }, undoOutputSchema));

    m_registry->registerTool(withOutputSchema({
        QStringLiteral("redo"),
        QStringLiteral("直前に取り消したタイムライン変更を再適用する破壊的操作。Ctrl+Y / redo ツールで変更を戻し直せる。"),
        objectSchema(),
        guardedWrite(QStringLiteral("redo"),
                     [this](const QJsonObject& args, QString* err) -> QJsonObject {
            if (!rejectUnknownArguments(args, {}, err))
                return {};
            if (!m_window || !timeline())
                return setError(err, QStringLiteral("editor not available")), QJsonObject();
            if (!timeline()->canRedo())
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("reason"), QStringLiteral("nothing to redo")}};
            timeline()->redo();
            syncSelectionAfterEdit();
            return QJsonObject{{QStringLiteral("ok"), true}};
        })
    }, redoOutputSchema));

    // Keep Wave 36 ripple tools in a separate non-inlined stack frame so
    // registerWriteTools() does not exceed Windows's 1 MB default stack limit.
    auto registerRippleTools =
#if defined(_MSC_VER)
        static_cast<void (*)(MainWindow *, McpToolRegistry *,
                             const std::function<Timeline *()> &,
                             const std::function<ToolHandler(const QString &, ToolHandler)> &,
                             const std::function<void()> &)>(
#endif
        [](MainWindow *win, McpToolRegistry *reg,
           const std::function<Timeline *()> &getTl,
           const std::function<ToolHandler(const QString &, ToolHandler)> &wrap,
           const std::function<void()> &syncSel) {
            const QJsonObject rippleRangeOutputSchema = outputSchemaOf(QJsonObject{
                {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
                {QStringLiteral("startSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("endSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("removedSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}}
            }, {QStringLiteral("ok"), QStringLiteral("startSec"), QStringLiteral("endSec"), QStringLiteral("removedSec")});

            reg->registerTool(withOutputSchema({
                QStringLiteral("ripple_delete_range"),
                QStringLiteral("指定した時間範囲 [startSec, endSec] を全アンロックトラックから一括でリップル削除し、ギャップを詰める破壊的操作。1 回の Undo で戻せる。"),
                schemaWithRequired(QJsonObject{
                    {QStringLiteral("startSec"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("number")},
                        {QStringLiteral("minimum"), 0.0}
                    }},
                    {QStringLiteral("endSec"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("number")},
                        {QStringLiteral("exclusiveMinimum"), 0.0}
                    }}
                }, {QStringLiteral("startSec"), QStringLiteral("endSec")}),
                wrap(QStringLiteral("ripple_delete_range"),
                     [win, getTl, syncSel](const QJsonObject& args, QString* err) -> QJsonObject {
                    if (!rejectUnknownArguments(args, {QStringLiteral("startSec"), QStringLiteral("endSec")}, err))
                        return {};
                    double startSec = 0.0, endSec = 0.0;
                    if (!requiredFiniteNumber(args, QStringLiteral("startSec"), &startSec, err)
                        || !requiredFiniteNumber(args, QStringLiteral("endSec"), &endSec, err))
                        return {};
                    if (startSec < 0.0 || endSec <= startSec + 1e-4)
                        return setError(err, QStringLiteral("require 0 <= startSec < endSec")), QJsonObject();
                    Timeline *tl = getTl();
                    if (!win || !tl)
                        return setError(err, QStringLiteral("editor not available")), QJsonObject();
                    bool ok = false;
                    for (TimelineTrack *track : tl->videoTracks()) {
                        if (track && !track->isLocked())
                            ok = track->rippleDeleteTimeRange(startSec, endSec, false) || ok;
                    }
                    for (TimelineTrack *track : tl->audioTracks()) {
                        if (track && !track->isLocked())
                            ok = track->rippleDeleteTimeRange(startSec, endSec, false) || ok;
                    }
                    if (ok) {
                        tl->saveUndoState(QStringLiteral("範囲をリップル削除"));
                        tl->refreshPlaybackSequence();
                    }
                    syncSel();
                    return QJsonObject{
                        {QStringLiteral("ok"), ok},
                        {QStringLiteral("startSec"), startSec},
                        {QStringLiteral("endSec"), endSec},
                        {QStringLiteral("removedSec"), ok ? (endSec - startSec) : 0.0}
                    };
                })
            }, rippleRangeOutputSchema));

            const QJsonObject bladeAllOutputSchema = outputSchemaOf(QJsonObject{
                {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
                {QStringLiteral("timeSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("rippleTrim"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
            }, {QStringLiteral("ok"), QStringLiteral("timeSec"), QStringLiteral("rippleTrim")});

            reg->registerTool(withOutputSchema({
                QStringLiteral("blade_all_tracks"),
                QStringLiteral("全アンロックトラックを指定時刻（省略時は現在の再生ヘッド）で一括ブレード分割、または前後リップルカットする破壊的操作。rippleTrim='none'(既定)で全トラック分割、'before'で再生ヘッドより前をリップルカット、'after'で再生ヘッドより後をリップルカット。1 回の Undo で戻せる。"),
                objectSchema(QJsonObject{
                    {QStringLiteral("timeSec"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("number")},
                        {QStringLiteral("minimum"), 0.0}
                    }},
                    {QStringLiteral("rippleTrim"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("enum"), QJsonArray{QStringLiteral("none"), QStringLiteral("before"), QStringLiteral("after")}},
                        {QStringLiteral("default"), QStringLiteral("none")}
                    }}
                }),
                wrap(QStringLiteral("blade_all_tracks"),
                     [win, getTl, syncSel](const QJsonObject& args, QString* err) -> QJsonObject {
                    if (!rejectUnknownArguments(args, {QStringLiteral("timeSec"), QStringLiteral("rippleTrim")}, err))
                        return {};
                    Timeline *tl = getTl();
                    if (!win || !tl)
                        return setError(err, QStringLiteral("editor not available")), QJsonObject();
                    double timeSec = tl->playheadPosition();
                    if (args.contains(QStringLiteral("timeSec"))) {
                        if (!requiredFiniteNumber(args, QStringLiteral("timeSec"), &timeSec, err))
                            return {};
                        if (timeSec < 0.0)
                            return setError(err, QStringLiteral("timeSec must be >= 0")), QJsonObject();
                        tl->setPlayheadPosition(timeSec);
                    }
                    QString mode = QStringLiteral("none");
                    if (args.contains(QStringLiteral("rippleTrim"))) {
                        if (!args.value(QStringLiteral("rippleTrim")).isString())
                            return setError(err, QStringLiteral("rippleTrim must be a string")), QJsonObject();
                        mode = args.value(QStringLiteral("rippleTrim")).toString();
                        if (mode != QStringLiteral("none") && mode != QStringLiteral("before") && mode != QStringLiteral("after"))
                            return setError(err, QStringLiteral("rippleTrim must be none, before, or after")), QJsonObject();
                    }
                    bool ok = false;
                    if (mode == QStringLiteral("before")) {
                        ok = tl->rippleTrimBeforePlayhead();
                    } else if (mode == QStringLiteral("after")) {
                        ok = tl->rippleTrimAfterPlayhead();
                    } else {
                        const auto serialBefore = tl->undoManager()->saveSerial();
                        tl->bladeAllTracksAtPlayhead();
                        ok = (tl->undoManager()->saveSerial() > serialBefore);
                    }
                    syncSel();
                    return QJsonObject{
                        {QStringLiteral("ok"), ok},
                        {QStringLiteral("timeSec"), tl->playheadPosition()},
                        {QStringLiteral("rippleTrim"), mode}
                    };
                })
            }, bladeAllOutputSchema));

            const QJsonObject rippleInsertOutputSchema = outputSchemaOf(QJsonObject{
                {QStringLiteral("ok"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
                {QStringLiteral("kind"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                {QStringLiteral("insertedAtSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("durationSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("clipCount"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
            }, {QStringLiteral("ok"), QStringLiteral("kind"), QStringLiteral("trackIndex"),
                QStringLiteral("insertedAtSec"), QStringLiteral("durationSec"), QStringLiteral("clipCount")});

            reg->registerTool(withOutputSchema({
                QStringLiteral("ripple_insert_clip"),
                QStringLiteral("指定トラックの timeSec 位置へクリップをリップル挿入する破壊的操作。timeSec に跨がる既存クリップがあれば自動分割し、後続クリップを挿入尺だけ後ろへ押し出す。1 回の Undo で戻せる。"),
                schemaWithRequired(QJsonObject{
                    {QStringLiteral("filePath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                    {QStringLiteral("timeSec"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("number")},
                        {QStringLiteral("minimum"), 0.0}
                    }},
                    {QStringLiteral("kind"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("enum"), QJsonArray{QStringLiteral("video"), QStringLiteral("audio")}},
                        {QStringLiteral("default"), QStringLiteral("video")}
                    }},
                    {QStringLiteral("trackIndex"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("integer")},
                        {QStringLiteral("minimum"), 0},
                        {QStringLiteral("default"), 0}
                    }},
                    {QStringLiteral("durationSec"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("number")},
                        {QStringLiteral("exclusiveMinimum"), 0.0}
                    }},
                    {QStringLiteral("inPoint"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("number")},
                        {QStringLiteral("minimum"), 0.0}
                    }},
                    {QStringLiteral("outPoint"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("number")},
                        {QStringLiteral("exclusiveMinimum"), 0.0}
                    }},
                    {QStringLiteral("displayName"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
                }, {QStringLiteral("filePath"), QStringLiteral("timeSec")}),
                wrap(QStringLiteral("ripple_insert_clip"),
                     [win, getTl, syncSel](const QJsonObject& args, QString* err) -> QJsonObject {
                    if (!rejectUnknownArguments(args, {QStringLiteral("filePath"), QStringLiteral("timeSec"),
                                                       QStringLiteral("kind"), QStringLiteral("trackIndex"),
                                                       QStringLiteral("durationSec"), QStringLiteral("inPoint"),
                                                       QStringLiteral("outPoint"), QStringLiteral("displayName")}, err))
                        return {};
                    QString filePath;
                    double timeSec = 0.0;
                    if (!requiredString(args, QStringLiteral("filePath"), &filePath, err)
                        || !requiredFiniteNumber(args, QStringLiteral("timeSec"), &timeSec, err))
                        return {};
                    if (filePath.trimmed().isEmpty())
                        return setError(err, QStringLiteral("filePath must not be empty")), QJsonObject();
                    if (timeSec < 0.0)
                        return setError(err, QStringLiteral("timeSec must be >= 0")), QJsonObject();
                    QString kind = QStringLiteral("video");
                    if (args.contains(QStringLiteral("kind"))) {
                        if (!args.value(QStringLiteral("kind")).isString())
                            return setError(err, QStringLiteral("kind must be video or audio")), QJsonObject();
                        kind = args.value(QStringLiteral("kind")).toString();
                        if (kind != QStringLiteral("video") && kind != QStringLiteral("audio"))
                            return setError(err, QStringLiteral("kind must be video or audio")), QJsonObject();
                    }
                    int trackIndex = 0;
                    if (!nonNegativeInteger(args, QStringLiteral("trackIndex"), 0, &trackIndex, err))
                        return {};
                    Timeline *tl = getTl();
                    if (!win || !tl)
                        return setError(err, QStringLiteral("editor not available")), QJsonObject();

                    double durationSec = 0.0;
                    if (args.contains(QStringLiteral("durationSec"))) {
                        if (!requiredFiniteNumber(args, QStringLiteral("durationSec"), &durationSec, err))
                            return {};
                    } else {
                        const auto us = libavcore::probeDurationMicroseconds(filePath.toStdString());
                        if (us.has_value() && *us > 0)
                            durationSec = static_cast<double>(*us) / 1000000.0;
                    }
                    if (durationSec <= 1e-4)
                        return setError(err, QStringLiteral("unable to determine clip duration; specify durationSec or a valid media file")), QJsonObject();

                    double inPoint = 0.0;
                    double outPoint = durationSec;
                    if (args.contains(QStringLiteral("inPoint"))) {
                        if (!requiredFiniteNumber(args, QStringLiteral("inPoint"), &inPoint, err))
                            return {};
                    }
                    if (args.contains(QStringLiteral("outPoint"))) {
                        if (!requiredFiniteNumber(args, QStringLiteral("outPoint"), &outPoint, err))
                            return {};
                    }
                    if (inPoint < 0.0 || outPoint <= inPoint + 1e-4)
                        return setError(err, QStringLiteral("require 0 <= inPoint < outPoint")), QJsonObject();

                    ClipInfo clip;
                    clip.filePath = filePath;
                    clip.displayName = args.value(QStringLiteral("displayName")).toString();
                    if (clip.displayName.isEmpty())
                        clip.displayName = QFileInfo(filePath).fileName();
                    clip.duration = qMax(durationSec, outPoint);
                    clip.inPoint = inPoint;
                    clip.outPoint = outPoint;

                    const bool isAudio = (kind == QStringLiteral("audio"));
                    if (!tl->rippleInsertClipAtTime(isAudio, trackIndex, clip, timeSec, err))
                        return {};
                    syncSel();
                    const auto &tracks = isAudio ? tl->audioTracks() : tl->videoTracks();
                    const int clipCount = (trackIndex >= 0 && trackIndex < tracks.size() && tracks[trackIndex])
                        ? tracks[trackIndex]->clipCount() : 0;
                    return QJsonObject{
                        {QStringLiteral("ok"), true},
                        {QStringLiteral("kind"), kind},
                        {QStringLiteral("trackIndex"), trackIndex},
                        {QStringLiteral("insertedAtSec"), timeSec},
                        {QStringLiteral("durationSec"), clip.effectiveDuration()},
                        {QStringLiteral("clipCount"), clipCount}
                    };
                })
            }, rippleInsertOutputSchema));
        }
#if defined(_MSC_VER)
        )
#endif
        ;
    void (*volatile invokeRippleTools)(MainWindow *, McpToolRegistry *,
                                       const std::function<Timeline *()> &,
                                       const std::function<ToolHandler(const QString &, ToolHandler)> &,
                                       const std::function<void()> &) = registerRippleTools;
    invokeRippleTools(
        m_window, m_registry,
        [this]() { return timeline(); },
        [this](const QString &n, ToolHandler h) { return guardedWrite(n, std::move(h)); },
        [this]() { syncSelectionAfterEdit(); });

    // Wave 63: Pro NLE MCP tools (6 tools: Camera RAW, 5.1ch Surround, External OFX/VST3 Chains)
    auto registerWave63ProTools = [](MainWindow *win, McpToolRegistry *reg,
                                     const std::function<Timeline *()> &getTl,
                                     const std::function<ToolHandler(const QString &, ToolHandler)> &wrap) {
        // 1. get_clip_camera_raw
        reg->registerTool({
            QStringLiteral("get_clip_camera_raw"),
            QStringLiteral("指定ビデオクリップの Camera RAW 非破壊現像パラメータを取得する。"),
            schemaWithRequired(QJsonObject{
                {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 0}, {QStringLiteral("default"), 0}}},
                {QStringLiteral("clipIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 0}, {QStringLiteral("default"), 0}}}
            }, {}),
            [getTl](const QJsonObject &args, QString *err) -> QJsonObject {
                int trackIdx = 0, clipIdx = 0;
                if (!nonNegativeInteger(args, QStringLiteral("trackIndex"), 0, &trackIdx, err)
                    || !nonNegativeInteger(args, QStringLiteral("clipIndex"), 0, &clipIdx, err))
                    return {};
                Timeline *tl = getTl();
                if (!tl || trackIdx >= tl->videoTracks().size()
                    || !tl->videoTracks()[trackIdx]
                    || clipIdx >= tl->videoTracks()[trackIdx]->clipCount())
                    return setError(err, QStringLiteral("video clip out of range")), QJsonObject();
                const auto &p = tl->videoTracks()[trackIdx]->clips().at(clipIdx).cameraRaw;
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("trackIndex"), trackIdx},
                    {QStringLiteral("clipIndex"), clipIdx},
                    {QStringLiteral("cameraRaw"), p.toJson()}
                };
            }
        });

        // 2. set_clip_camera_raw
        reg->registerTool({
            QStringLiteral("set_clip_camera_raw"),
            QStringLiteral("指定ビデオクリップの Camera RAW 現像パラメータを更新する（1 ステップ Undo 保証）。"),
            schemaWithRequired(QJsonObject{
                {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 0}, {QStringLiteral("default"), 0}}},
                {QStringLiteral("clipIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 0}, {QStringLiteral("default"), 0}}},
                {QStringLiteral("enabled"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
                {QStringLiteral("exposureEv"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("iso"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                {QStringLiteral("colorTempK"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("tint"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("highlightRecovery"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("shadowLift"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("contrast"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("saturation"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}}
            }, {}),
            wrap(QStringLiteral("set_clip_camera_raw"),
                 [getTl](const QJsonObject &args, QString *err) -> QJsonObject {
                int trackIdx = 0, clipIdx = 0;
                if (!nonNegativeInteger(args, QStringLiteral("trackIndex"), 0, &trackIdx, err)
                    || !nonNegativeInteger(args, QStringLiteral("clipIndex"), 0, &clipIdx, err))
                    return {};
                Timeline *tl = getTl();
                if (!tl || trackIdx >= tl->videoTracks().size()
                    || !tl->videoTracks()[trackIdx]
                    || clipIdx >= tl->videoTracks()[trackIdx]->clipCount())
                    return setError(err, QStringLiteral("video clip out of range")), QJsonObject();
                cameraraw::CameraRawParams p = tl->videoTracks()[trackIdx]->clips().at(clipIdx).cameraRaw;
                if (args.contains(QStringLiteral("enabled"))) p.enabled = args.value(QStringLiteral("enabled")).toBool();
                if (args.contains(QStringLiteral("exposureEv"))) p.exposureEv = args.value(QStringLiteral("exposureEv")).toDouble();
                if (args.contains(QStringLiteral("iso"))) p.iso = args.value(QStringLiteral("iso")).toInt();
                if (args.contains(QStringLiteral("colorTempK"))) p.colorTempK = args.value(QStringLiteral("colorTempK")).toDouble();
                if (args.contains(QStringLiteral("tint"))) p.tint = args.value(QStringLiteral("tint")).toDouble();
                if (args.contains(QStringLiteral("highlightRecovery"))) p.highlightRecovery = args.value(QStringLiteral("highlightRecovery")).toDouble();
                if (args.contains(QStringLiteral("shadowLift"))) p.shadowLift = args.value(QStringLiteral("shadowLift")).toDouble();
                if (args.contains(QStringLiteral("contrast"))) p.contrast = args.value(QStringLiteral("contrast")).toDouble();
                if (args.contains(QStringLiteral("saturation"))) p.saturation = args.value(QStringLiteral("saturation")).toDouble();
                if (!cameraraw::applyCameraRawToClip(tl, trackIdx, clipIdx, p))
                    return setError(err, QStringLiteral("failed to apply Camera RAW params")), QJsonObject();
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("trackIndex"), trackIdx},
                    {QStringLiteral("clipIndex"), clipIdx},
                    {QStringLiteral("cameraRaw"), p.toJson()}
                };
            })
        });

        // 3. get_surround_state
        reg->registerTool({
            QStringLiteral("get_surround_state"),
            QStringLiteral("プロジェクトの 5.1ch サラウンドパン状態（トラック別パン・BS.775 LFE・5.1ch 書き出し設定）を取得する。"),
            schemaWithRequired(QJsonObject{}, {}),
            [win](const QJsonObject &, QString *err) -> QJsonObject {
                if (!win)
                    return setError(err, QStringLiteral("editor not available")), QJsonObject();
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("surround"), win->surroundProjectState().toJson()}
                };
            }
        });

        // 4. set_track_surround_pan
        reg->registerTool({
            QStringLiteral("set_track_surround_pan"),
            QStringLiteral("指定オーディオトラックの 5.1ch サラウンドパンを設定し AudioMixer へ即時同期する。"),
            schemaWithRequired(QJsonObject{
                {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 0}, {QStringLiteral("default"), 0}}},
                {QStringLiteral("panX"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("panY"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("centerWeight"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("lfeSend"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("divergence"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}}},
                {QStringLiteral("includeLfeInDownmix"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
                {QStringLiteral("exportSurround51"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}}
            }, {}),
            wrap(QStringLiteral("set_track_surround_pan"),
                 [win](const QJsonObject &args, QString *err) -> QJsonObject {
                if (!win)
                    return setError(err, QStringLiteral("editor not available")), QJsonObject();
                int trackIdx = 0;
                if (!nonNegativeInteger(args, QStringLiteral("trackIndex"), 0, &trackIdx, err))
                    return {};
                auto st = win->surroundProjectState();
                auto p = st.paramsForTrack(trackIdx);
                if (args.contains(QStringLiteral("panX"))) p.panX = args.value(QStringLiteral("panX")).toDouble();
                if (args.contains(QStringLiteral("panY"))) p.panY = args.value(QStringLiteral("panY")).toDouble();
                if (args.contains(QStringLiteral("centerWeight"))) p.centerWeight = args.value(QStringLiteral("centerWeight")).toDouble();
                if (args.contains(QStringLiteral("lfeSend"))) p.lfeSend = args.value(QStringLiteral("lfeSend")).toDouble();
                if (args.contains(QStringLiteral("divergence"))) p.divergence = args.value(QStringLiteral("divergence")).toDouble();
                st.setTrackParams(trackIdx, p);
                if (args.contains(QStringLiteral("includeLfeInDownmix")))
                    st.includeLfeInDownmix = args.value(QStringLiteral("includeLfeInDownmix")).toBool();
                if (args.contains(QStringLiteral("exportSurround51")))
                    st.exportSurround51 = args.value(QStringLiteral("exportSurround51")).toBool();
                win->setSurroundProjectState(st);
                // The surround state is saved with the project but is outside undo:
                // flag the edit so closing the editor asks to save it (GUI parity).
                win->markProjectDirty();
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("trackIndex"), trackIdx},
                    {QStringLiteral("surround"), st.toJson()}
                };
            })
        });

        // 5. get_external_plugin_chains
        reg->registerTool({
            QStringLiteral("get_external_plugin_chains"),
            QStringLiteral("現在の外部 OpenFX クリップチェーンおよび VST3 トラックチェーン構成を取得する。"),
            schemaWithRequired(QJsonObject{}, {}),
            [](const QJsonObject &, QString *) -> QJsonObject {
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("externalPlugins"), extplugin::ExternalPluginChainManager::instance().state().toJson()}
                };
            }
        });

        // 6. set_external_plugin_chain
        reg->registerTool({
            QStringLiteral("set_external_plugin_chain"),
            QStringLiteral("外部 OpenFX クリップチェーンまたは VST3 トラックチェーンにスロットを追加・クリアする。"),
            schemaWithRequired(QJsonObject{
                {QStringLiteral("action"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("enum"), QJsonArray{QStringLiteral("add_ofx"), QStringLiteral("clear_ofx"), QStringLiteral("add_vst3"), QStringLiteral("clear_vst3"), QStringLiteral("clear_all")}}}},
                {QStringLiteral("clipKey"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 0}, {QStringLiteral("default"), 0}}},
                {QStringLiteral("pluginId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("pluginName"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
            }, {QStringLiteral("action")}),
            wrap(QStringLiteral("set_external_plugin_chain"),
                 [win](const QJsonObject &args, QString *err) -> QJsonObject {
                const QString act = args.value(QStringLiteral("action")).toString();
                auto &mgr = extplugin::ExternalPluginChainManager::instance();
                int trackIdx = 0;
                if (!nonNegativeInteger(args, QStringLiteral("trackIndex"), 0, &trackIdx, err))
                    return {};
                if (act == QLatin1String("add_ofx")) {
                    const QString key = args.value(QStringLiteral("clipKey")).toString();
                    const QString name = args.value(QStringLiteral("pluginName")).toString();
                    if (key.isEmpty() || name.isEmpty())
                        return setError(err, QStringLiteral("clipKey and pluginName are required")), QJsonObject();
                    mgr.addOfxSlot(key, {name, {}, true});
                } else if (act == QLatin1String("clear_ofx")) {
                    mgr.clearOfxSlots(args.value(QStringLiteral("clipKey")).toString());
                } else if (act == QLatin1String("add_vst3")) {
                    const QString id = args.value(QStringLiteral("pluginId")).toString();
                    const QString name = args.value(QStringLiteral("pluginName")).toString();
                    if (id.isEmpty())
                        return setError(err, QStringLiteral("pluginId is required")), QJsonObject();
                    mgr.addVst3Slot(trackIdx, {id, name, {}, true});
                } else if (act == QLatin1String("clear_vst3")) {
                    mgr.clearVst3Slots(trackIdx);
                } else if (act == QLatin1String("clear_all")) {
                    mgr.setState(extplugin::ExternalPluginProjectState{});
                } else {
                    return setError(err, QStringLiteral("unknown action")), QJsonObject();
                }
                // Saved with the project, outside undo: mark unsaved (GUI parity).
                if (win)
                    win->markProjectDirty();
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("externalPlugins"), mgr.state().toJson()}
                };
            })
        });
    };
    registerWave63ProTools(
        m_window, m_registry,
        [this]() { return timeline(); },
        [this](const QString &n, ToolHandler h) { return guardedWrite(n, std::move(h)); });

    // Wave 70: Diagnostics & Pro Automation MCP tools (4 tools -> 76 total)
    auto registerWave70Tools = [](MainWindow *win, McpToolRegistry *reg, const std::function<Timeline*()> &getTl,
                                  const std::function<ToolHandler(const QString &, ToolHandler)> &wrap) {
        // 1. get_gpu_pipeline_info
        reg->registerTool({
            QStringLiteral("get_gpu_pipeline_info"),
            QStringLiteral("Direct3D 11 HLSL GPU シェーダーパイプラインのアダプタ情報・環境フラグ・キャッシュ済み 3D LUT パスを取得する。"),
            schemaWithRequired(QJsonObject{}, {}),
            [](const QJsonObject &, QString *) -> QJsonObject {
                gpupipe::GpuShaderPipeline probe;
                QString err;
                const bool ready = probe.initialize(/*allowWarpFallback=*/true, &err);
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("initialized"), ready},
                    {QStringLiteral("adapterName"), ready ? probe.adapterName() : QString()},
                    {QStringLiteral("isWarp"), ready ? probe.isWarp() : false},
                    {QStringLiteral("envEnabled"), gpupipe::gpuShaderPipeEnabledFromEnv()},
                    {QStringLiteral("cachedLutPath"), gpupipe::cachedGpuLutPath()},
                    {QStringLiteral("error"), err}
                };
            }
        });

        // 2. get_dng_cache_status
        reg->registerTool({
            QStringLiteral("get_dng_cache_status"),
            QStringLiteral("16-bit Bayer DNG LRU デコードキャッシュのエントリ数を取得する。clear=true でキャッシュを解放する。"),
            schemaWithRequired(QJsonObject{
                {QStringLiteral("clear"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}, {QStringLiteral("default"), false}}}
            }, {}),
            [](const QJsonObject &args, QString *) -> QJsonObject {
                const int before = bayerdng::dngCacheEntryCount();
                const bool doClear = args.value(QStringLiteral("clear")).toBool(false);
                if (doClear)
                    bayerdng::clearDngCache();
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("entriesBefore"), before},
                    {QStringLiteral("entries"), bayerdng::dngCacheEntryCount()},
                    {QStringLiteral("cleared"), doClear}
                };
            }
        });

        // 3. audit_shortcuts
        reg->registerTool({
            QStringLiteral("audit_shortcuts"),
            QStringLiteral("MainWindow の有効アクションおよび全 4 種 NLE プリセットのショートカット衝突を監査する。"),
            schemaWithRequired(QJsonObject{}, {}),
            [win](const QJsonObject &, QString *) -> QJsonObject {
                auto conflictsToJson = [](const QList<shortcut::Conflict> &list) {
                    QJsonArray arr;
                    for (const auto &c : list) {
                        QJsonArray ids;
                        for (const QString &id : c.actionIds)
                            ids.append(id);
                        arr.append(QJsonObject{
                            {QStringLiteral("sequence"), c.sequence.toString(QKeySequence::PortableText)},
                            {QStringLiteral("actions"), ids}
                        });
                    }
                    return arr;
                };
                const auto liveConflicts = shortcut::ShortcutManager::auditWidgetActions(win);
                QJsonObject presetAudit;
                int presetConflictTotal = 0;
                for (const auto p : shortcut::ShortcutManager::availablePresets()) {
                    const auto pc = shortcut::ShortcutManager::auditPreset(p);
                    presetConflictTotal += pc.size();
                    presetAudit[shortcut::ShortcutManager::presetDisplayName(p)] = conflictsToJson(pc);
                }
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("liveConflictCount"), liveConflicts.size()},
                    {QStringLiteral("liveConflicts"), conflictsToJson(liveConflicts)},
                    {QStringLiteral("presetConflictTotal"), presetConflictTotal},
                    {QStringLiteral("presets"), presetAudit}
                };
            }
        });

        // 4. measure_surround_preview
        reg->registerTool({
            QStringLiteral("measure_surround_preview"),
            QStringLiteral("指定トラックまたは指定 5.1ch パン座標に対する 6ch ピーク・RMS dBFS プレビュー計測を行う。"),
            schemaWithRequired(QJsonObject{
                {QStringLiteral("trackIndex"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 0}, {QStringLiteral("default"), 0}}},
                {QStringLiteral("amplitude"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}, {QStringLiteral("minimum"), 0.0}, {QStringLiteral("maximum"), 2.0}, {QStringLiteral("default"), 0.5}}}
            }, {}),
            [win](const QJsonObject &args, QString *err) -> QJsonObject {
                if (!win)
                    return setError(err, QStringLiteral("MainWindow unavailable")), QJsonObject();
                const int trackIdx = args.value(QStringLiteral("trackIndex")).toInt(0);
                const float amp = static_cast<float>(std::clamp(args.value(QStringLiteral("amplitude")).toDouble(0.5), 0.0, 2.0));
                const surround::SurroundPanParams p = win->surroundProjectState().paramsForTrack(trackIdx);
                constexpr int kFrames = 480;
                std::vector<float> stereo(kFrames * 2, amp);
                const auto m = surround::previewTrack51Meter(stereo.data(), kFrames, p);
                QJsonArray peaks, rms;
                for (int ch = 0; ch < surround::kChannelCount; ++ch) {
                    peaks.append(m.peakLinear[ch]);
                    rms.append(m.rmsDb[ch]);
                }
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("trackIndex"), trackIdx},
                    {QStringLiteral("peakLinear"), peaks},
                    {QStringLiteral("rmsDb"), rms},
                    {QStringLiteral("maxPeakDb"), m.maxPeakDb},
                    {QStringLiteral("clipping"), m.clipping}
                };
            }
        });
        // 5. Wave 74: audit_project_health (77 tools total)
        reg->registerTool({
            QStringLiteral("audit_project_health"),
            QStringLiteral("書き出し前ヘルス監査を実行し、オフライン素材・不正クリップ長・LUT 欠落・未読込 OFX/VST3・5.1ch LFE 過負荷・DNG RAW 未設定・ショートカット衝突をレポートする。"),
            schemaWithRequired(QJsonObject{}, {}),
            [win, getTl](const QJsonObject &, QString *err) -> QJsonObject {
                if (!win)
                    return setError(err, QStringLiteral("MainWindow unavailable")), QJsonObject();
                const auto rep = health::auditProjectHealth(
                    getTl(),
                    win->surroundProjectState(),
                    extplugin::ExternalPluginChainManager::instance().state(),
                    win);
                QJsonObject out = rep.toJson();
                out[QStringLiteral("ok")] = true;
                return out;
            }
        });
        // 6. Wave 90: scan_plugins_sandboxed (78)
        reg->registerTool({
            QStringLiteral("scan_plugins_sandboxed"),
            QStringLiteral("別プロセス・サンドボックスでシステム VST3 プラグインを安全スキャンし、タイムアウト/クラッシュ隔離結果を返す。"),
            schemaWithRequired(QJsonObject{
                {QStringLiteral("timeoutMs"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 200}, {QStringLiteral("maximum"), 30000}, {QStringLiteral("default"), 3000}}}
            }, {}),
            [](const QJsonObject &args, QString *err) -> QJsonObject {
                // Per-plugin timeout; the scan blocks the editor thread, so it is bounded.
                int timeoutMs = 3000;
                if (!positiveInteger(args, QStringLiteral("timeoutMs"), 3000, &timeoutMs, err))
                    return {};
                if (timeoutMs < 200 || timeoutMs > 30000)
                    return setError(err, QStringLiteral("timeoutMs must be between 200 and 30000")), QJsonObject();
                vst3com::OutOfProcessPluginScanner scanner;
                const auto recs = scanner.scanSystemVst3(timeoutMs, true, false);
                QJsonArray arr;
                int quarantined = 0;
                for (const auto &r : recs) {
                    if (r.isQuarantined()) ++quarantined;
                    arr.append(QJsonObject{
                        {QStringLiteral("path"), r.path},
                        {QStringLiteral("name"), r.pluginName},
                        {QStringLiteral("status"), vst3com::pluginScanStatusToString(r.status)},
                        {QStringLiteral("elapsedMs"), r.elapsedMs}
                    });
                }
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("count"), recs.size()},
                    {QStringLiteral("quarantinedCount"), quarantined},
                    {QStringLiteral("plugins"), arr}
                };
            }
        });
        // 7. Wave 90: get_gpu_cache_stats (79)
        reg->registerTool({
            QStringLiteral("get_gpu_cache_stats"),
            QStringLiteral("GPU スマートレンダーキャッシュの統計（エントリ数・使用メモリ・ヒット率・GPU トグル状態）を返す。"),
            schemaWithRequired(QJsonObject{}, {}),
            [](const QJsonObject &, QString *) -> QJsonObject {
                const auto st = gpupipe::GpuSmartRenderCache::instance().stats();
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("gpuPipelineEnabled"), gpupipe::gpuShaderPipeEnabled()},
                    {QStringLiteral("entryCount"), st.entryCount},
                    {QStringLiteral("usedBytes"), st.usedBytes},
                    {QStringLiteral("maxBytes"), st.maxBytes},
                    {QStringLiteral("hits"), static_cast<qint64>(st.hits)},
                    {QStringLiteral("misses"), static_cast<qint64>(st.misses)},
                    {QStringLiteral("evictions"), static_cast<qint64>(st.evictions)},
                    {QStringLiteral("hitRate"), st.hitRate()}
                };
            }
        });
        // 8. Wave 90: inspect_pro_raw (80)
        reg->registerTool({
            QStringLiteral("inspect_pro_raw"),
            QStringLiteral("BRAW / RED R3D / Apple ProRes RAW / ARRI RAW / CinemaDNG コンテナと推奨カラーサイエンスを解析する。"),
            schemaWithRequired(QJsonObject{
                {QStringLiteral("path"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
            }, {QStringLiteral("path")}),
            [](const QJsonObject &args, QString *err) -> QJsonObject {
                QString path;
                if (!requiredString(args, QStringLiteral("path"), &path, err))
                    return {};
                if (path.trimmed().isEmpty())
                    return setError(err, QStringLiteral("path must not be empty")), QJsonObject();
                const auto info = proraw::inspectProRawFile(path);
                // Missing / unreadable file is a tool error; a readable non-RAW file is
                // a normal result with isProRaw=false.
                if (!info.error.isEmpty())
                    return setError(err, info.error), QJsonObject();
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("isProRaw"), info.isProRaw()},
                    {QStringLiteral("format"), info.formatName},
                    {QStringLiteral("fourcc"), info.fourcc},
                    {QStringLiteral("bitsPerSample"), info.bitsPerSample},
                    {QStringLiteral("recommendedScience"), proraw::colorSciencePresetName(info.recommendedScience)},
                    {QStringLiteral("decodeRoute"), info.decodeRoute},
                    {QStringLiteral("vendorSdkAvailable"), info.vendorSdkAvailable},
                    {QStringLiteral("error"), info.error}
                };
            }
        });
        // 10. Wave 90: generate_transcript_cuts (82 tools total)
        reg->registerTool({
            QStringLiteral("generate_transcript_cuts"),
            QStringLiteral("文字起こし単語リストからフィラー自動削除・無音カット区間を算出して返す。"),
            schemaWithRequired(QJsonObject{
                {QStringLiteral("words"), QJsonObject{{QStringLiteral("type"), QStringLiteral("array")}}},
                {QStringLiteral("removeFillers"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}, {QStringLiteral("default"), true}}},
                {QStringLiteral("minPauseSec"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}, {QStringLiteral("minimum"), 0.0}, {QStringLiteral("default"), 0.0}}}
            }, {QStringLiteral("words")}),
            [](const QJsonObject &args, QString *) -> QJsonObject {
                auto doc = transcript::TranscriptDocument::fromJson(QJsonObject{{QStringLiteral("words"), args.value(QStringLiteral("words")).toArray()}});
                const int fillers = args.value(QStringLiteral("removeFillers")).toBool(true) ? doc.markFillerWordsDeleted() : 0;
                const auto cuts = doc.computeCutIntervals(args.value(QStringLiteral("minPauseSec")).toDouble(0.0));
                QJsonArray cutArr;
                for (const auto &c : cuts) {
                    cutArr.append(QJsonObject{
                        {QStringLiteral("startSec"), c.startSec},
                        {QStringLiteral("endSec"), c.endSec},
                        {QStringLiteral("reason"), c.reason}
                    });
                }
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("fillersRemoved"), fillers},
                    {QStringLiteral("cutCount"), cuts.size()},
                    {QStringLiteral("cuts"), cutArr},
                    {QStringLiteral("editedText"), doc.editedTranscriptText()}
                };
            }
        });
        // 11. Wave 93: get_local_ai_status (83 tools total)
        reg->registerTool({
            QStringLiteral("get_local_ai_status"),
            QStringLiteral("ローカル Whisper.cpp CLI / GGML モデルおよび ONNX Runtime / 音声分離バックエンドの稼働状況を返す。"),
            schemaWithRequired(QJsonObject{}, {}),
            [](const QJsonObject &, QString *) -> QJsonObject {
                QJsonObject out = localai::probeLocalAiEnvironment().toJson();
                out[QStringLiteral("ok")] = true;
                return out;
            }
        });
        // 12. Wave 94: get_blender_status (84)
        reg->registerTool({
            QStringLiteral("get_blender_status"),
            QStringLiteral("インストール済みの Blender 実行ファイル検出状況を返す。"),
            schemaWithRequired(QJsonObject{}, {}),
            [](const QJsonObject &, QString *) -> QJsonObject {
                const QString exe = blender::vfx::discoverBlenderExecutable();
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("available"), !exe.isEmpty()},
                    {QStringLiteral("blenderExePath"), exe}
                };
            }
        });
        // 13. Wave 94: export_blender_camera_script (85 tools total)
        reg->registerTool({
            QStringLiteral("export_blender_camera_script"),
            QStringLiteral("プロジェクトの 3D カメラ（キーフレームアニメーションを含む）を Blender bpy スクリプトとして生成し、render=true のときはバックグラウンドレンダリングまで実行する（最大 90 秒、outputDir 必須）。fps はプロジェクト設定を使う。"),
            schemaWithRequired(QJsonObject{
                {QStringLiteral("outputDir"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("width"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 16}, {QStringLiteral("maximum"), 8192}, {QStringLiteral("default"), 1920}}},
                {QStringLiteral("height"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 16}, {QStringLiteral("maximum"), 8192}, {QStringLiteral("default"), 1080}}},
                {QStringLiteral("startFrame"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 1}, {QStringLiteral("maximum"), 1000000}, {QStringLiteral("default"), 1}}},
                {QStringLiteral("endFrame"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 1}, {QStringLiteral("maximum"), 1000000}, {QStringLiteral("default"), 1}}},
                {QStringLiteral("imageFormat"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("enum"), QJsonArray{QStringLiteral("PNG"), QStringLiteral("OPEN_EXR")}}, {QStringLiteral("default"), QStringLiteral("PNG")}}},
                {QStringLiteral("render"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}, {QStringLiteral("default"), false}}}
            }, {}),
            wrap(QStringLiteral("export_blender_camera_script"),
                 [win, getTl](const QJsonObject &args, QString *err) -> QJsonObject {
                if (!rejectUnknownArguments(args, {QStringLiteral("outputDir"), QStringLiteral("width"), QStringLiteral("height"),
                                                   QStringLiteral("startFrame"), QStringLiteral("endFrame"),
                                                   QStringLiteral("imageFormat"), QStringLiteral("render")}, err))
                    return {};
                // Bounded so a single call cannot generate an unbounded script / render.
                constexpr int kMaxMcpFrameSpan = 10000;
                auto boundedInt = [&](const QString &name, int def, int lo, int hi, int *out) {
                    if (!positiveInteger(args, name, def, out, err))
                        return false;
                    if (*out < lo || *out > hi)
                        return setError(err, QStringLiteral("%1 must be between %2 and %3").arg(name).arg(lo).arg(hi));
                    return true;
                };
                blender::vfx::BlenderRenderSpec spec;
                if (!boundedInt(QStringLiteral("width"), 1920, 16, 8192, &spec.width)
                    || !boundedInt(QStringLiteral("height"), 1080, 16, 8192, &spec.height)
                    || !boundedInt(QStringLiteral("startFrame"), 1, 1, 1000000, &spec.startFrame)
                    || !boundedInt(QStringLiteral("endFrame"), spec.startFrame, 1, 1000000, &spec.endFrame))
                    return {};
                if (spec.endFrame < spec.startFrame)
                    return setError(err, QStringLiteral("endFrame must be >= startFrame")), QJsonObject();
                if (spec.endFrame - spec.startFrame + 1 > kMaxMcpFrameSpan)
                    return setError(err, QStringLiteral("frame range must not exceed %1 frames").arg(kMaxMcpFrameSpan)), QJsonObject();
                if (args.contains(QStringLiteral("outputDir"))) {
                    if (!args.value(QStringLiteral("outputDir")).isString())
                        return setError(err, QStringLiteral("outputDir must be a string")), QJsonObject();
                    spec.outputDir = args.value(QStringLiteral("outputDir")).toString().trimmed();
                }
                if (args.contains(QStringLiteral("imageFormat"))) {
                    const QString fmt = args.value(QStringLiteral("imageFormat")).toString();
                    if (fmt != QStringLiteral("PNG") && fmt != QStringLiteral("OPEN_EXR"))
                        return setError(err, QStringLiteral("imageFormat must be PNG or OPEN_EXR")), QJsonObject();
                    spec.imageFormat = fmt;
                }
                bool render = false;
                if (args.contains(QStringLiteral("render"))) {
                    if (!args.value(QStringLiteral("render")).isBool())
                        return setError(err, QStringLiteral("render must be a boolean")), QJsonObject();
                    render = args.value(QStringLiteral("render")).toBool();
                }
                if (render && spec.outputDir.isEmpty())
                    return setError(err, QStringLiteral("outputDir is required when render=true")), QJsonObject();

                // Same source as the GUI dialog: the full keyframed project camera and fps.
                Camera3D cam;
                if (win) {
                    cam = win->m_projectCamera;
                    spec.fps = win->m_projectConfig.fps > 0 ? static_cast<double>(win->m_projectConfig.fps) : 30.0;
                } else if (Timeline *tl = getTl()) {
                    cam.setCamera(tl->projectCamera());
                }
                if (render) {
                    // Below the 120 s stdio-bridge request timeout so the client sees the result.
                    constexpr int kMcpRenderTimeoutMs = 90000;
                    const auto res = blender::vfx::renderCameraToFrames(cam, spec, kMcpRenderTimeoutMs);
                    if (!res.ok)
                        return setError(err, res.error.isEmpty() ? QStringLiteral("Blender render failed") : res.error), QJsonObject();
                    return res.toJson();
                }
                const QString script = blender::vfx::generateCameraBpyScript(cam, spec);
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("fps"), spec.fps},
                    {QStringLiteral("animated"), cam.hasAnimation()},
                    {QStringLiteral("scriptLength"), script.size()},
                    {QStringLiteral("script"), script}
                };
            })
        });
        // 14. Wave 95: render_cel_animation (86 tools total)
        reg->registerTool({
            QStringLiteral("render_cel_animation"),
            QStringLiteral("2D セル作画ドキュメント（JSON）を連番 PNG へ書き出し、ファイル一覧を返す。キャンバスは 32〜8192 px、コマ数は最大 10000、fps は 1〜120。"),
            schemaWithRequired(QJsonObject{
                {QStringLiteral("document"), QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}}},
                {QStringLiteral("outputDir"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("prefix"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("default"), QStringLiteral("cel_")}}}
            }, {QStringLiteral("document"), QStringLiteral("outputDir")}),
            wrap(QStringLiteral("render_cel_animation"),
                 [](const QJsonObject &args, QString *err) -> QJsonObject {
                if (!rejectUnknownArguments(args, {QStringLiteral("document"), QStringLiteral("outputDir"), QStringLiteral("prefix")}, err))
                    return {};
                if (!args.value(QStringLiteral("document")).isObject())
                    return setError(err, QStringLiteral("document must be an object")), QJsonObject();
                const QJsonObject docJson = args.value(QStringLiteral("document")).toObject();
                // Reject (rather than silently clamp) out-of-range sizes so the caller
                // knows the output would differ from the request.
                for (const QString &dim : {QStringLiteral("width"), QStringLiteral("height")}) {
                    if (!docJson.contains(dim))
                        continue;
                    const QJsonValue v = docJson.value(dim);
                    const double d = v.toDouble(-1.0);
                    if (!v.isDouble() || !std::isfinite(d) || std::floor(d) != d
                        || d < celanim::kMinCanvasDimension || d > celanim::kMaxCanvasDimension)
                        return setError(err, QStringLiteral("document.%1 must be an integer between %2 and %3")
                                                 .arg(dim).arg(celanim::kMinCanvasDimension).arg(celanim::kMaxCanvasDimension)),
                               QJsonObject();
                }
                if (docJson.contains(QStringLiteral("fps"))) {
                    const QJsonValue v = docJson.value(QStringLiteral("fps"));
                    const double fps = v.toDouble(-1.0);
                    if (!v.isDouble() || !std::isfinite(fps) || fps < celanim::kMinFps || fps > celanim::kMaxFps)
                        return setError(err, QStringLiteral("document.fps must be between %1 and %2")
                                                 .arg(celanim::kMinFps).arg(celanim::kMaxFps)),
                               QJsonObject();
                }
                if (docJson.value(QStringLiteral("frames")).toArray().size() > celanim::kMaxFrameCount)
                    return setError(err, QStringLiteral("document.frames must not exceed %1 frames").arg(celanim::kMaxFrameCount)), QJsonObject();
                QString outDir;
                if (!requiredString(args, QStringLiteral("outputDir"), &outDir, err))
                    return {};
                if (outDir.trimmed().isEmpty())
                    return setError(err, QStringLiteral("outputDir must not be empty")), QJsonObject();
                QString prefix = QStringLiteral("cel_");
                if (args.contains(QStringLiteral("prefix"))) {
                    if (!args.value(QStringLiteral("prefix")).isString())
                        return setError(err, QStringLiteral("prefix must be a string")), QJsonObject();
                    prefix = args.value(QStringLiteral("prefix")).toString();
                }
                const auto doc = celanim::CelAnimationDocument::fromJson(docJson);
                QString expErr;
                const QStringList files = doc.exportPngSequence(outDir.trimmed(), prefix, &expErr);
                if (files.isEmpty())
                    return setError(err, expErr.isEmpty() ? QStringLiteral("Cel export failed") : expErr), QJsonObject();
                QJsonArray arr;
                for (const QString &f : files) arr.append(f);
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("frameCount"), files.size()},
                    {QStringLiteral("fps"), doc.fps},
                    {QStringLiteral("prefix"), celanim::sanitizeFilePrefix(prefix)},
                    {QStringLiteral("files"), arr}
                };
            })
        });
    };
    registerWave70Tools(
        m_window, m_registry,
        [this]() { return timeline(); },
        [this](const QString &n, ToolHandler h) { return guardedWrite(n, std::move(h)); });
}

} // namespace mcp
