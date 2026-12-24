#include "EffectKeyframeEdits.h"
#include "EffectControlsPanel.h"
#include "EffectControlsToolbar.h"
#include "EffectKeyframeToggle.h"
#include "EffectRowWidget.h"
#include "EffectParamSchema.h"
#include "EffectPreset.h"
#include "Keyframe.h"
#include "MainWindow.h"
#include "Timeline.h"
#include <QAbstractButton>
#include <QAction>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QCheckBox>
#include <QColorDialog>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QToolButton>
#include <QHash>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QMessageBox>
#include <algorithm>
#include <cmath>

namespace effectctrl {

namespace {

// These shared widgets have no public label setters. Limit overrides to
// known source strings so translated labels and user content are untouched.
void localizeSharedControls(QWidget *section)
{
    static const QHash<QString, QString> translations = {
        {QStringLiteral("Add Effect"), QStringLiteral("エフェクトを追加")},
        {QStringLiteral("Motion"), QStringLiteral("モーション")},
        {QStringLiteral("3D Layer"), QStringLiteral("3D レイヤー")},
        {QStringLiteral("Position-x"), QStringLiteral("位置 X")},
        {QStringLiteral("Position-y"), QStringLiteral("位置 Y")},
        {QStringLiteral("Position-z"), QStringLiteral("位置 Z")},
        {QStringLiteral("Scale-uniform"), QStringLiteral("均等スケール")},
        {QStringLiteral("Rotation-2D"), QStringLiteral("2D 回転")},
        {QStringLiteral("Rotation-X"), QStringLiteral("回転 X")},
        {QStringLiteral("Rotation-Y"), QStringLiteral("回転 Y")},
        {QStringLiteral("Rotation-Z"), QStringLiteral("回転 Z")},
        {QStringLiteral("Opacity"), QStringLiteral("不透明度")},
        {QStringLiteral("Bypass effect"), QStringLiteral("エフェクトの有効・無効を切り替え")},
        {QStringLiteral("Reset all parameters"), QStringLiteral("すべてのパラメーターをリセット")},
        {QStringLiteral("Duplicate effect"), QStringLiteral("エフェクトを複製")},
        {QStringLiteral("Remove effect"), QStringLiteral("エフェクトを削除")},
        {QStringLiteral("Move effect up"), QStringLiteral("エフェクトを上へ移動")},
        {QStringLiteral("Move effect down"), QStringLiteral("エフェクトを下へ移動")}
    };
    for (auto *label : section->findChildren<QLabel *>()) {
        if (translations.contains(label->text()))
            label->setText(translations.value(label->text()));
    }
    for (auto *button : section->findChildren<QAbstractButton *>()) {
        if (translations.contains(button->text()))
            button->setText(translations.value(button->text()));
        if (translations.contains(button->toolTip()))
            button->setToolTip(translations.value(button->toolTip()));
    }
}

QToolButton *makeSectionToggle(const QString &title, QWidget *parent)
{
    auto *toggle = new QToolButton(parent);
    toggle->setText(title);
    toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toggle->setArrowType(Qt::RightArrow);
    toggle->setCheckable(true);
    toggle->setFocusPolicy(Qt::StrongFocus);
    toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QObject::connect(toggle, &QToolButton::toggled, toggle, [toggle](bool expanded) {
        toggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    });
    return toggle;
}

const QStringList &motionTrackNames()
{
    static const QStringList names = {
        QStringLiteral("motion.position.x"),
        QStringLiteral("motion.position.y"),
        QStringLiteral("motion.scale"),
        QStringLiteral("motion.rotation"),
        QStringLiteral("motion.opacity"),
        QStringLiteral("motion.position.z"),
        QStringLiteral("motion.world.x"),
        QStringLiteral("motion.world.y"),
        QStringLiteral("motion.rotation.x"),
        QStringLiteral("motion.rotation.y"),
        QStringLiteral("motion.rotation.z"),
    };
    return names;
}

struct EffectTrackRef {
    QString trackName;
    QString paramName;
    int effectIndex = -1;
};

bool parseEffectTrackName(const QString &trackName, int *effectIndex, QString *paramName)
{
    static const QString prefix = QStringLiteral("effect.");
    if (!trackName.startsWith(prefix)) {
        return false;
    }

    const int indexStart = prefix.size();
    const int dotPos = trackName.indexOf(QLatin1Char('.'), indexStart);
    if (dotPos <= indexStart) {
        return false;
    }

    bool ok = false;
    const int parsedIndex = trackName.mid(indexStart, dotPos - indexStart).toInt(&ok);
    if (!ok || parsedIndex < 0) {
        return false;
    }

    if (effectIndex) {
        *effectIndex = parsedIndex;
    }
    if (paramName) {
        *paramName = trackName.mid(dotPos + 1);
    }
    return true;
}

QString effectTrackName(int effectIndex, const QString &paramName)
{
    return QStringLiteral("effect.%1.%2").arg(effectIndex).arg(paramName);
}

const QStringList &colorChannelNames()
{
    static const QStringList names = {
        QStringLiteral("r"),
        QStringLiteral("g"),
        QStringLiteral("b"),
    };
    return names;
}

QString effectColorChannelTrackName(int effectIndex,
                                    const QString &paramName,
                                    const QString &channel)
{
    return QStringLiteral("effect.%1.%2.%3")
        .arg(effectIndex)
        .arg(paramName)
        .arg(channel);
}

bool isColorParam(VideoEffectType type, const QString &paramName)
{
    const auto schema = paramSchemaFor(type);
    for (const auto &def : schema) {
        if (def.name == paramName)
            return def.type == ParamType::Color;
    }
    return false;
}

bool hasColorChannelTrack(const KeyframeManager &keyframes,
                          int effectIndex,
                          const QString &paramName)
{
    for (const QString &channel : colorChannelNames()) {
        if (keyframes.hasTrack(effectColorChannelTrackName(effectIndex, paramName, channel)))
            return true;
    }
    return false;
}

KeyframeTrack *firstColorChannelTrack(KeyframeManager &keyframes,
                                      int effectIndex,
                                      const QString &paramName)
{
    for (const QString &channel : colorChannelNames()) {
        if (auto *track = keyframes.track(effectColorChannelTrackName(effectIndex, paramName, channel)))
            return track;
    }
    return nullptr;
}

double colorChannelValue(const QColor &color, const QString &channel)
{
    if (channel == QStringLiteral("r"))
        return color.red();
    if (channel == QStringLiteral("g"))
        return color.green();
    if (channel == QStringLiteral("b"))
        return color.blue();
    return 0.0;
}

QVector<EffectTrackRef> effectKeyframeTracksAt(const KeyframeManager &keyframes, int effectIndex)
{
    QVector<EffectTrackRef> refs;
    for (const auto &track : keyframes.tracks()) {
        int parsedIndex = -1;
        QString paramName;
        if (parseEffectTrackName(track.propertyName(), &parsedIndex, &paramName)
            && parsedIndex == effectIndex) {
            refs.append(EffectTrackRef{track.propertyName(), paramName, parsedIndex});
        }
    }
    return refs;
}

QVector<EffectTrackRef> effectKeyframeTracksFrom(const KeyframeManager &keyframes, int firstEffectIndex)
{
    QVector<EffectTrackRef> refs;
    for (const auto &track : keyframes.tracks()) {
        int parsedIndex = -1;
        QString paramName;
        if (parseEffectTrackName(track.propertyName(), &parsedIndex, &paramName)
            && parsedIndex >= firstEffectIndex) {
            refs.append(EffectTrackRef{track.propertyName(), paramName, parsedIndex});
        }
    }
    return refs;
}

QString uniqueTemporaryTrackName(const KeyframeManager &keyframes,
                                 int effectIndex,
                                 const QString &paramName)
{
    QString candidate = QStringLiteral("__effect_keyframe_remap_tmp.%1.%2")
                            .arg(effectIndex)
                            .arg(paramName);
    while (keyframes.hasTrack(candidate)) {
        candidate.append(QLatin1Char('_'));
    }
    return candidate;
}

bool copyKeyframeTrack(KeyframeManager &keyframes,
                       const QString &sourceTrackName,
                       const QString &targetTrackName)
{
    const KeyframeTrack *source = keyframes.track(sourceTrackName);
    if (!source) {
        return false;
    }

    KeyframeTrack copy = *source;
    copy.setPropertyName(targetTrackName);
    keyframes.addTrack(copy);
    keyframes.setLoopOutMode(targetTrackName, keyframes.loopOutMode(sourceTrackName));
    return true;
}

} // namespace

void shiftEffectKeyframeTracks(KeyframeManager &keyframes, int firstEffectIndex, int delta)
{
    auto refs = effectKeyframeTracksFrom(keyframes, firstEffectIndex);
    std::sort(refs.begin(), refs.end(),
              [delta](const EffectTrackRef &a, const EffectTrackRef &b) {
                  if (a.effectIndex == b.effectIndex) {
                      return a.paramName < b.paramName;
                  }
                  return delta > 0
                      ? a.effectIndex > b.effectIndex
                      : a.effectIndex < b.effectIndex;
              });

    for (const auto &ref : refs) {
        keyframes.renameTrack(ref.trackName,
                              effectTrackName(ref.effectIndex + delta, ref.paramName));
    }
}

namespace {

void swapEffectKeyframeTracks(KeyframeManager &keyframes, int firstEffectIndex, int secondEffectIndex)
{
    if (firstEffectIndex == secondEffectIndex) {
        return;
    }
    if (firstEffectIndex > secondEffectIndex) {
        std::swap(firstEffectIndex, secondEffectIndex);
    }

    const auto firstRefs = effectKeyframeTracksAt(keyframes, firstEffectIndex);
    const auto secondRefs = effectKeyframeTracksAt(keyframes, secondEffectIndex);
    QVector<EffectTrackRef> temporaryRefs;

    for (const auto &ref : firstRefs) {
        const QString tempName = uniqueTemporaryTrackName(keyframes, ref.effectIndex, ref.paramName);
        if (keyframes.renameTrack(ref.trackName, tempName)) {
            temporaryRefs.append(EffectTrackRef{tempName, ref.paramName, ref.effectIndex});
        }
    }
    for (const auto &ref : secondRefs) {
        keyframes.renameTrack(ref.trackName, effectTrackName(firstEffectIndex, ref.paramName));
    }
    for (const auto &ref : temporaryRefs) {
        keyframes.renameTrack(ref.trackName, effectTrackName(secondEffectIndex, ref.paramName));
    }
}

} // namespace

void removeEffectKeyframeTracks(KeyframeManager &keyframes, int removedEffectIndex)
{
    const auto removedRefs = effectKeyframeTracksAt(keyframes, removedEffectIndex);
    for (const auto &ref : removedRefs) {
        keyframes.removeTrack(ref.trackName);
    }
    shiftEffectKeyframeTracks(keyframes, removedEffectIndex + 1, -1);
}

namespace {

void duplicateEffectKeyframeTracks(KeyframeManager &keyframes, int sourceEffectIndex)
{
    const auto sourceRefs = effectKeyframeTracksAt(keyframes, sourceEffectIndex);
    const int insertedEffectIndex = sourceEffectIndex + 1;
    shiftEffectKeyframeTracks(keyframes, insertedEffectIndex, 1);
    for (const auto &ref : sourceRefs) {
        copyKeyframeTrack(keyframes, ref.trackName,
                          effectTrackName(insertedEffectIndex, ref.paramName));
    }
}

ClipInfo *selectedClipForKey(const Timeline *timeline, const ClipKey &key)
{
    if (!timeline || !key.valid()) {
        return nullptr;
    }

    const auto &videoTracks = timeline->videoTracks();
    if (key.trackIdx < 0 || key.trackIdx >= videoTracks.size() || !videoTracks[key.trackIdx]) {
        return nullptr;
    }

    const auto &clips = videoTracks[key.trackIdx]->clips();
    if (key.clipIdx < 0 || key.clipIdx >= clips.size()) {
        return nullptr;
    }

    return &const_cast<ClipInfo &>(clips[key.clipIdx]);
}

double clipTimelineStartSeconds(const Timeline *timeline, const ClipKey &key)
{
    if (!timeline || !key.valid()) {
        return 0.0;
    }

    const auto &videoTracks = timeline->videoTracks();
    if (key.trackIdx < 0 || key.trackIdx >= videoTracks.size() || !videoTracks[key.trackIdx]) {
        return 0.0;
    }

    const auto &clips = videoTracks[key.trackIdx]->clips();
    if (key.clipIdx < 0 || key.clipIdx >= clips.size()) {
        return 0.0;
    }

    double cursor = 0.0;
    for (int i = 0; i < key.clipIdx; ++i) {
        const double clipStart = cursor + clips[i].leadInSec;
        cursor = clipStart + clips[i].effectiveDuration();
    }
    return cursor + clips[key.clipIdx].leadInSec;
}

constexpr double boundedClipLocalSeconds(double playheadSeconds,
                                         double clipStartSeconds,
                                         double clipDurationSeconds)
{
    if (clipDurationSeconds <= 0.0 || playheadSeconds <= clipStartSeconds) {
        return 0.0;
    }

    const double localSeconds = playheadSeconds - clipStartSeconds;
    return localSeconds >= clipDurationSeconds ? clipDurationSeconds : localSeconds;
}

static_assert(boundedClipLocalSeconds(7.0, 5.0, 10.0) == 2.0,
              "initial keyframe time must be clip-local seconds");

} // namespace

EffectControlsPanel::EffectControlsPanel(QWidget *parent)
    : QDockWidget(tr("エフェクトコントロール"), parent)
{
    setObjectName("EffectControlsDock");

    auto *centralWidget = new QWidget(this);
    auto *mainLayout = new QVBoxLayout(centralWidget);
    mainLayout->setContentsMargins(4, 4, 4, 4);
    mainLayout->setSpacing(4);

    auto *toolbarRow = new QWidget(centralWidget);
    auto *toolbarLayout = new QHBoxLayout(toolbarRow);
    toolbarLayout->setContentsMargins(0, 0, 0, 0);
    toolbarLayout->setSpacing(4);

    m_panelToolbar = new EffectControlsPanelToolbar(toolbarRow);
    connect(m_panelToolbar, &EffectControlsPanelToolbar::addEffectRequested,
            this, &EffectControlsPanel::onAddEffectRequested);
    localizeSharedControls(m_panelToolbar);
    toolbarLayout->addWidget(m_panelToolbar, 1);

    auto *presetButton = new QPushButton(QStringLiteral("プリセット"), toolbarRow);
    auto *presetMenu = new QMenu(presetButton);
    presetButton->setMenu(presetMenu);
    toolbarLayout->addWidget(presetButton);
    mainLayout->addWidget(toolbarRow);

    m_clipHeader = new QLabel(centralWidget);
    m_clipHeader->setObjectName(QStringLiteral("effectControlsClipHeader"));
    m_clipHeader->setTextFormat(Qt::PlainText);
    m_clipHeader->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_clipHeader->setMargin(4);
    auto headerFont = m_clipHeader->font();
    headerFont.setBold(true);
    m_clipHeader->setFont(headerFont);
    mainLayout->addWidget(m_clipHeader);

    m_expansionControls = new QWidget(centralWidget);
    auto *buttons = new QHBoxLayout(m_expansionControls);
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->setSpacing(4);
    auto *expand = new QPushButton(tr("すべて展開"), m_expansionControls);
    auto *collapse = new QPushButton(tr("すべて折りたたみ"), m_expansionControls);
    buttons->addWidget(expand);
    buttons->addWidget(collapse);
    mainLayout->addWidget(m_expansionControls);
    connect(expand, &QPushButton::clicked, m_panelToolbar, &EffectControlsPanelToolbar::expandAllRequested);
    connect(collapse, &QPushButton::clicked, m_panelToolbar, &EffectControlsPanelToolbar::collapseAllRequested);
    connect(m_panelToolbar, &EffectControlsPanelToolbar::expandAllRequested,
            this, [this] { setEffectsExpanded(true); });
    connect(m_panelToolbar, &EffectControlsPanelToolbar::collapseAllRequested,
            this, [this] { setEffectsExpanded(false); });

    const auto saveCurrentPreset = [this]() {
        ClipInfo *clip = selectedClipForKey(m_timeline, m_currentClipKey);
        if (!clip) {
            QMessageBox::information(this,
                                     QStringLiteral("エフェクトプリセット"),
                                     QStringLiteral("保存するクリップを選択してください。"));
            return;
        }

        bool ok = false;
        const QString name = QInputDialog::getText(this,
                                                   QStringLiteral("エフェクトプリセットの保存"),
                                                   QStringLiteral("プリセット名"),
                                                   QLineEdit::Normal,
                                                   QStringLiteral("マイプリセット"),
                                                   &ok).trimmed();
        if (!ok || name.isEmpty())
            return;

        const EffectPreset existing = PresetLibrary::instance().findByName(name);
        if (!existing.name.isEmpty()) {
            if (existing.isBuiltIn) {
                QMessageBox::warning(this,
                                     QStringLiteral("エフェクトプリセット"),
                                     QStringLiteral("組み込みプリセットは上書きできません。"));
                return;
            }
            const auto overwrite = QMessageBox::question(
                this,
                QStringLiteral("プリセットの上書き"),
                QStringLiteral("「%1」を上書きしますか？").arg(name),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No);
            if (overwrite != QMessageBox::Yes)
                return;
        }

        const bool includeKeyframes = QMessageBox::question(
            this,
            QStringLiteral("エフェクトプリセットの保存"),
            QStringLiteral("エフェクトのキーフレームも保存しますか？"),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::Yes) == QMessageBox::Yes;

        QString savedPath;
        if (!PresetLibrary::instance().saveClipStackPreset(name, *clip, includeKeyframes, &savedPath)) {
            QMessageBox::warning(this,
                                 QStringLiteral("エフェクトプリセット"),
                                 QStringLiteral("プリセットを保存できませんでした。"));
            return;
        }
    };

    const auto applyPreset = [this](const QString &name) {
        ClipInfo *clip = selectedClipForKey(m_timeline, m_currentClipKey);
        if (!clip || !m_timeline) {
            QMessageBox::information(this,
                                     QStringLiteral("エフェクトプリセット"),
                                     QStringLiteral("プリセットを適用するクリップを選択してください。"));
            return;
        }

        EffectPreset preset;
        if (!PresetLibrary::instance().loadClipStackPreset(name, &preset)) {
            QMessageBox::warning(this,
                                 QStringLiteral("エフェクトプリセット"),
                                 QStringLiteral("プリセットを読み込めませんでした。"));
            return;
        }

        ClipInfo applied = *clip;
        preset.applyToClipStack(applied, true);

        clip->colorCorrection = applied.colorCorrection;
        m_effects = applied.effects;
        m_timeline->setClipEffectsAndKeyframes(m_currentClipKey.trackIdx,
                                               m_currentClipKey.clipIdx,
                                               applied.effects,
                                               applied.keyframes);
        refreshFromCurrentClip();
    };

    const auto renamePreset = [this](const QString &oldName) {
        EffectPreset preset;
        if (!PresetLibrary::instance().loadClipStackPreset(oldName, &preset) || preset.isBuiltIn) {
            QMessageBox::warning(this,
                                 QStringLiteral("エフェクトプリセット"),
                                 QStringLiteral("このプリセットの名前は変更できません。"));
            return;
        }

        bool ok = false;
        const QString newName = QInputDialog::getText(this,
                                                      QStringLiteral("エフェクトプリセットの名前変更"),
                                                      QStringLiteral("新しいプリセット名"),
                                                      QLineEdit::Normal,
                                                      oldName,
                                                      &ok).trimmed();
        if (!ok || newName.isEmpty() || newName == oldName)
            return;

        if (!PresetLibrary::instance().findByName(newName).name.isEmpty()) {
            QMessageBox::warning(this,
                                 QStringLiteral("エフェクトプリセット"),
                                 QStringLiteral("同じ名前のプリセットがすでにあります。"));
            return;
        }

        preset.name = newName;
        preset.isBuiltIn = false;
        if (!PresetLibrary::instance().updatePreset(oldName, preset)) {
            QMessageBox::warning(this,
                                 QStringLiteral("エフェクトプリセット"),
                                 QStringLiteral("プリセットの名前を変更できませんでした。"));
        }
    };

    const auto deletePreset = [this](const QString &name) {
        const auto result = QMessageBox::question(
            this,
            QStringLiteral("エフェクトプリセットの削除"),
            QStringLiteral("「%1」を削除しますか？").arg(name),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (result != QMessageBox::Yes)
            return;

        if (!PresetLibrary::instance().removePreset(name)) {
            QMessageBox::warning(this,
                                 QStringLiteral("エフェクトプリセット"),
                                 QStringLiteral("プリセットを削除できませんでした。"));
        }
    };

    connect(presetMenu, &QMenu::aboutToShow, this,
            [this, presetMenu, saveCurrentPreset, applyPreset, renamePreset, deletePreset]() {
        presetMenu->clear();
        QAction *audioAction = presetMenu->addAction(QStringLiteral("オーディオをキーフレームに変換…"));
        audioAction->setEnabled(m_mainWindow && m_currentClipKey.valid());
        connect(audioAction, &QAction::triggered, this, [this] {
            if (m_mainWindow && m_currentClipKey.valid()) {
                m_mainWindow->convertAudioToKeyframes(m_currentClipKey.trackIdx, m_currentClipKey.clipIdx);
                refreshFromCurrentClip();
            }
        });
        presetMenu->addSeparator();

        QAction *saveAction = presetMenu->addAction(QStringLiteral("現在のスタックを保存..."));
        connect(saveAction, &QAction::triggered, this, saveCurrentPreset);
        presetMenu->addSeparator();

        QMenu *applyMenu = presetMenu->addMenu(QStringLiteral("適用"));
        QMenu *manageMenu = presetMenu->addMenu(QStringLiteral("管理"));

        const QVector<EffectPreset> presets = PresetLibrary::instance().allPresets();
        if (presets.isEmpty()) {
            QAction *emptyApply = applyMenu->addAction(QStringLiteral("利用できるプリセットはありません"));
            emptyApply->setEnabled(false);
        }

        bool hasUserPreset = false;
        for (const EffectPreset &preset : presets) {
            const QString label = preset.category.isEmpty()
                ? preset.name
                : QStringLiteral("%1 [%2]").arg(preset.name, preset.category);

            QAction *applyAction = applyMenu->addAction(label);
            applyAction->setEnabled(m_currentClipKey.valid());
            connect(applyAction, &QAction::triggered, this,
                    [applyPreset, name = preset.name]() { applyPreset(name); });

            if (preset.isBuiltIn)
                continue;

            hasUserPreset = true;
            QMenu *presetManageMenu = manageMenu->addMenu(preset.name);
            QAction *renameAction = presetManageMenu->addAction(QStringLiteral("名前変更..."));
            connect(renameAction, &QAction::triggered, this,
                    [renamePreset, name = preset.name]() { renamePreset(name); });
            QAction *deleteAction = presetManageMenu->addAction(QStringLiteral("削除"));
            connect(deleteAction, &QAction::triggered, this,
                    [deletePreset, name = preset.name]() { deletePreset(name); });
        }

        if (!hasUserPreset) {
            QAction *emptyManage = manageMenu->addAction(QStringLiteral("ユーザープリセットはありません"));
            emptyManage->setEnabled(false);
        }
    });

    m_scrollArea = new QScrollArea(centralWidget);
    m_scrollArea->setWidgetResizable(true);
    m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mainLayout->addWidget(m_scrollArea);

    m_scrollContent = new QWidget();
    m_scrollLayout = new QVBoxLayout(m_scrollContent);
    m_scrollLayout->setContentsMargins(2, 2, 2, 2);
    m_scrollLayout->setSpacing(4);
    m_motionWidget = new MotionSectionWidget(m_scrollContent);
    localizeSharedControls(m_motionWidget);
    m_motionWidget->setEnabled(false);
    m_scrollLayout->addWidget(m_motionWidget);
    buildLayerStyleGroup();
    m_emptyStateLabel = new QLabel(m_scrollContent);
    m_emptyStateLabel->setAlignment(Qt::AlignCenter);
    m_emptyStateLabel->setWordWrap(true);
    m_emptyStateLabel->setMargin(12);
    m_scrollLayout->addWidget(m_emptyStateLabel);
    m_scrollLayout->addStretch();
    m_scrollArea->setWidget(m_scrollContent);

    connect(m_motionWidget, &MotionSectionWidget::motionChanged,
            this, [this](const MotionState &motion) {
                if (m_timeline && m_currentClipKey.valid()) {
                    m_timeline->setClipMotion(m_currentClipKey.trackIdx,
                                              m_currentClipKey.clipIdx,
                                              motion);
                }
                emit motionChanged(motion);
            });
    connect(m_motionWidget, &MotionSectionWidget::keyframeToggled,
            this, &EffectControlsPanel::onMotionKeyframeToggled);
    connect(m_motionWidget, &MotionSectionWidget::keyframeTrackChanged,
            this, [this](const QString &) { persistEditedKeyframes(); });

    buildEmptyState();

    setWidget(centralWidget);
    setMinimumWidth(280);
}

void EffectControlsPanel::buildLayerStyleGroup()
{
    m_layerStyleToggle = makeSectionToggle(tr("レイヤースタイル"), m_scrollContent);
    m_scrollLayout->addWidget(m_layerStyleToggle);
    m_layerStyleGroup = new QGroupBox(m_scrollContent);
    m_layerStyleGroup->hide();
    connect(m_layerStyleToggle, &QToolButton::toggled, m_layerStyleGroup, &QWidget::setVisible);
    auto *form = new QFormLayout(m_layerStyleGroup);
    form->setContentsMargins(4, 4, 4, 4);
    form->setSpacing(4);

    m_shadowEnable = new QCheckBox(QStringLiteral("ドロップシャドウ"), m_layerStyleGroup);
    form->addRow(m_shadowEnable);

    m_shadowColorButton = new QPushButton(QStringLiteral("色"), m_layerStyleGroup);
    m_shadowColorButton->setMinimumWidth(64);
    form->addRow(QStringLiteral("影の色"), m_shadowColorButton);

    auto *offsetRow = new QHBoxLayout();
    m_shadowOffsetX = new QDoubleSpinBox(m_layerStyleGroup);
    m_shadowOffsetX->setRange(-500.0, 500.0);
    m_shadowOffsetX->setDecimals(1);
    m_shadowOffsetX->setSingleStep(1.0);
    m_shadowOffsetY = new QDoubleSpinBox(m_layerStyleGroup);
    m_shadowOffsetY->setRange(-500.0, 500.0);
    m_shadowOffsetY->setDecimals(1);
    m_shadowOffsetY->setSingleStep(1.0);
    offsetRow->addWidget(m_shadowOffsetX);
    offsetRow->addWidget(m_shadowOffsetY);
    form->addRow(QStringLiteral("オフセット X/Y"), offsetRow);

    m_shadowBlurRadius = new QDoubleSpinBox(m_layerStyleGroup);
    m_shadowBlurRadius->setRange(0.0, 200.0);
    m_shadowBlurRadius->setDecimals(1);
    m_shadowBlurRadius->setSingleStep(1.0);
    form->addRow(QStringLiteral("ぼかし半径"), m_shadowBlurRadius);

    auto *opacityRow = new QHBoxLayout();
    m_shadowOpacitySlider = new QSlider(Qt::Horizontal, m_layerStyleGroup);
    m_shadowOpacitySlider->setRange(0, 100);
    m_shadowOpacitySpin = new QSpinBox(m_layerStyleGroup);
    m_shadowOpacitySpin->setRange(0, 100);
    m_shadowOpacitySpin->setSuffix(QStringLiteral("%"));
    opacityRow->addWidget(m_shadowOpacitySlider, 1);
    opacityRow->addWidget(m_shadowOpacitySpin);
    form->addRow(QStringLiteral("不透明度"), opacityRow);

    m_strokeEnable = new QCheckBox(QStringLiteral("ストローク(縁取り)"), m_layerStyleGroup);
    form->addRow(m_strokeEnable);

    m_strokeColorButton = new QPushButton(QStringLiteral("色"), m_layerStyleGroup);
    m_strokeColorButton->setMinimumWidth(64);
    form->addRow(QStringLiteral("縁取り色"), m_strokeColorButton);

    m_strokeWidth = new QDoubleSpinBox(m_layerStyleGroup);
    m_strokeWidth->setRange(0.0, 200.0);
    m_strokeWidth->setDecimals(1);
    m_strokeWidth->setSingleStep(1.0);
    form->addRow(QStringLiteral("幅"), m_strokeWidth);

    connect(m_shadowEnable, &QCheckBox::toggled, this, [this](bool) {
        if (m_blockLayerStyleUi)
            return;
        updateLayerStyleControlAvailability(m_currentClipKey.valid());
        persistLayerStyleFromControls();
    });
    connect(m_shadowColorButton, &QPushButton::clicked,
            this, &EffectControlsPanel::chooseShadowColor);
    connect(m_shadowOffsetX, qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { persistLayerStyleFromControls(); });
    connect(m_shadowOffsetY, qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { persistLayerStyleFromControls(); });
    connect(m_shadowBlurRadius, qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { persistLayerStyleFromControls(); });
    connect(m_shadowOpacitySlider, &QSlider::valueChanged, this, [this](int value) {
        if (m_blockLayerStyleUi)
            return;
        QSignalBlocker blocker(m_shadowOpacitySpin);
        m_shadowOpacitySpin->setValue(value);
        persistLayerStyleFromControls();
    });
    connect(m_shadowOpacitySpin, qOverload<int>(&QSpinBox::valueChanged),
            this, [this](int value) {
        if (m_blockLayerStyleUi)
            return;
        QSignalBlocker blocker(m_shadowOpacitySlider);
        m_shadowOpacitySlider->setValue(value);
        persistLayerStyleFromControls();
    });
    connect(m_strokeEnable, &QCheckBox::toggled, this, [this](bool) {
        if (m_blockLayerStyleUi)
            return;
        updateLayerStyleControlAvailability(m_currentClipKey.valid());
        persistLayerStyleFromControls();
    });
    connect(m_strokeColorButton, &QPushButton::clicked,
            this, &EffectControlsPanel::chooseStrokeColor);
    connect(m_strokeWidth, qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { persistLayerStyleFromControls(); });

    m_scrollLayout->addWidget(m_layerStyleGroup);
    setLayerStyleControls(LayerStyle{}, false);
}

void EffectControlsPanel::setTimeline(Timeline *timeline)
{
    if (m_timeline == timeline)
        return;
    if (m_timeline)
        disconnect(m_timeline, &Timeline::clipSelectedOnTrack, this, nullptr);
    m_timeline = timeline;
    m_currentClipKey = {};
    buildEmptyState();
    if (!m_timeline)
        return;

    connect(m_timeline, &Timeline::clipSelectedOnTrack, this,
            [this](int trackIdx, int clipIdx) {
                const bool changed = trackIdx != m_currentClipKey.trackIdx || clipIdx != m_currentClipKey.clipIdx;
                m_currentClipKey = {trackIdx, clipIdx};
                refreshClip(changed);
            });
}

void EffectControlsPanel::setMainWindow(MainWindow *mw)
{
    m_mainWindow = mw;
    if (!m_mainWindow) {
        return;
    }

    connect(m_mainWindow, &MainWindow::playheadSecondsChanged, this,
            [this](double) { setPlayheadOnVisibleNavBars(currentClipLocalPlayheadSeconds()); });
    setPlayheadOnVisibleNavBars(currentClipLocalPlayheadSeconds());
}

void EffectControlsPanel::refreshFromCurrentClip()
{
    refreshClip(false);
}

void EffectControlsPanel::refreshClip(bool selectionChanged)
{
    auto *selected = selectedClipForKey(m_timeline, m_currentClipKey);
    if (!selected) {
        buildEmptyState();
        return;
    }

    auto &clip = *selected;
    QString name = clip.displayName.isEmpty() ? QFileInfo(clip.filePath).fileName() : clip.displayName;
    if (name.isEmpty())
        name = tr("クリップ %1").arg(m_currentClipKey.clipIdx + 1);
    m_clipHeader->setText(tr("V%1 • %2").arg(m_currentClipKey.trackIdx + 1).arg(name));
    m_clipHeader->setToolTip(m_clipHeader->text());
    const bool styleActive = !clip.layerStyle.isIdentity();
    const bool wasActive = m_shadowEnable->isChecked() || m_strokeEnable->isChecked();
    if (selectionChanged || (styleActive && !wasActive))
        m_layerStyleToggle->setChecked(styleActive);
    m_clipHeader->show();
    m_panelToolbar->setEnabled(true);
    m_motionWidget->show();
    m_layerStyleToggle->show();

    const double clipDurationSeconds = clip.effectiveDuration();
    const double playheadSeconds = currentClipLocalPlayheadSeconds();
    m_motionWidget->setEnabled(true);
    m_motionWidget->setMotion(MotionState{
        clip.videoScale,
        clip.videoDx,
        clip.videoDy,
        clip.rotation2DDegrees,
        clip.opacity,
        clip.is3DLayer,
        clip.layer3D.positionZ,
        clip.layer3D.rotationX,
        clip.layer3D.rotationY,
        clip.layer3D.rotationZ,
        clip.layer3D.worldX,
        clip.layer3D.worldY
    });
    setLayerStyleControls(clip.layerStyle, true);

    // Restore motion keyframe toggle states
    for (const auto &prop : motionTrackNames()) {
        bool has = clip.keyframes.hasTrack(prop);
        m_motionWidget->setPropHasTrack(prop, has);
        m_motionWidget->setPropKeyframeTrack(prop, clip.keyframes.track(prop),
                                             clipDurationSeconds, playheadSeconds);
    }

    buildEffectGroups(clip.effects, !selectionChanged);

    // Restore effect keyframe toggle states
    for (int i = 0; i < m_effectRowWidgets.size() && i < m_effects.size(); ++i) {
        auto schema = paramSchemaFor(m_effects[i].type);
        for (const auto &def : schema) {
            const bool isColor = def.type == ParamType::Color;
            QString trackName = effectTrackName(i, def.name);
            bool has = clip.keyframes.hasTrack(trackName);
            KeyframeTrack *track = clip.keyframes.track(trackName);
            if (isColor) {
                has = hasColorChannelTrack(clip.keyframes, i, def.name);
                track = firstColorChannelTrack(clip.keyframes, i, def.name);
            }
            m_effectRowWidgets[i]->setParamHasTrack(def.name, has);
            m_effectRowWidgets[i]->setParamKeyframeTrack(def.name, track,
                                                         clipDurationSeconds, playheadSeconds);
        }
    }

    setPlayheadOnVisibleNavBars(playheadSeconds);
}

void EffectControlsPanel::buildEmptyState()
{
    clearContent();
    m_effects.clear();
    m_clipHeader->hide();
    m_expansionControls->hide();
    m_panelToolbar->setEnabled(false);
    m_motionWidget->hide();
    m_layerStyleToggle->setChecked(false);
    m_layerStyleToggle->hide();
    m_motionWidget->setEnabled(false);
    m_motionWidget->setMotion(MotionState{});
    setLayerStyleControls(LayerStyle{}, false);
    for (const auto &prop : motionTrackNames()) {
        m_motionWidget->setPropHasTrack(prop, false);
        m_motionWidget->setPropKeyframeTrack(prop, nullptr, 0.0, 0.0);
    }

    m_emptyStateLabel->setText(tr("クリップを選択するとモーションとエフェクトを編集できます"));
    m_emptyStateLabel->show();
}

void EffectControlsPanel::setLayerStyleControls(const LayerStyle &style, bool hasClip)
{
    m_blockLayerStyleUi = true;

    const bool identity = style.isIdentity();
    const bool showShadowValues = hasClip && style.dropShadowEnabled && !identity;
    const bool showStrokeValues = hasClip && style.strokeEnabled && !identity;

    m_shadowEnable->setChecked(showShadowValues);
    m_shadowColor = showShadowValues ? style.shadowColor : QColor(0, 0, 0, 128);
    m_shadowOffsetX->setValue(showShadowValues ? style.shadowOffset.x() : 0.0);
    m_shadowOffsetY->setValue(showShadowValues ? style.shadowOffset.y() : 0.0);
    m_shadowBlurRadius->setValue(showShadowValues ? style.shadowBlurRadius : 0.0);
    const int opacityPercent = showShadowValues
        ? qBound(0, static_cast<int>(std::round(style.shadowOpacity * 100.0)), 100)
        : 0;
    m_shadowOpacitySlider->setValue(opacityPercent);
    m_shadowOpacitySpin->setValue(opacityPercent);

    m_strokeEnable->setChecked(showStrokeValues);
    m_strokeColor = showStrokeValues ? style.strokeColor : QColor(Qt::white);
    m_strokeWidth->setValue(showStrokeValues ? style.strokeWidth : 0.0);

    updateLayerStyleColorButton(m_shadowColorButton, m_shadowColor);
    updateLayerStyleColorButton(m_strokeColorButton, m_strokeColor);

    m_blockLayerStyleUi = false;
    updateLayerStyleControlAvailability(hasClip);
}

LayerStyle EffectControlsPanel::layerStyleFromControls() const
{
    LayerStyle style;
    style.dropShadowEnabled = m_shadowEnable->isChecked();
    style.shadowColor = m_shadowColor;
    style.shadowOffset = QPointF(m_shadowOffsetX->value(), m_shadowOffsetY->value());
    style.shadowBlurRadius = m_shadowBlurRadius->value();
    style.shadowOpacity = static_cast<double>(m_shadowOpacitySpin->value()) / 100.0;
    style.strokeEnabled = m_strokeEnable->isChecked();
    style.strokeColor = m_strokeColor;
    style.strokeWidth = m_strokeWidth->value();
    return style;
}

void EffectControlsPanel::updateLayerStyleControlAvailability(bool hasClip)
{
    if (!m_layerStyleGroup)
        return;

    m_layerStyleGroup->setEnabled(hasClip);
    const bool shadowEnabled = hasClip && m_shadowEnable->isChecked();
    m_shadowColorButton->setEnabled(shadowEnabled);
    m_shadowOffsetX->setEnabled(shadowEnabled);
    m_shadowOffsetY->setEnabled(shadowEnabled);
    m_shadowBlurRadius->setEnabled(shadowEnabled);
    m_shadowOpacitySlider->setEnabled(shadowEnabled);
    m_shadowOpacitySpin->setEnabled(shadowEnabled);

    const bool strokeEnabled = hasClip && m_strokeEnable->isChecked();
    m_strokeColorButton->setEnabled(strokeEnabled);
    m_strokeWidth->setEnabled(strokeEnabled);
}

void EffectControlsPanel::updateLayerStyleColorButton(QPushButton *button, const QColor &color)
{
    if (!button)
        return;
    button->setStyleSheet(QStringLiteral("background-color: %1;")
                              .arg(color.name(QColor::HexRgb)));
}

void EffectControlsPanel::persistLayerStyleFromControls()
{
    if (m_blockLayerStyleUi || !m_timeline || !m_currentClipKey.valid())
        return;
    m_timeline->setClipLayerStyle(m_currentClipKey.trackIdx,
                                  m_currentClipKey.clipIdx,
                                  layerStyleFromControls());
}

void EffectControlsPanel::chooseShadowColor()
{
    const QColor chosen = QColorDialog::getColor(
        m_shadowColor, this, QStringLiteral("影の色"), QColorDialog::ShowAlphaChannel);
    if (!chosen.isValid())
        return;
    m_shadowColor = chosen;
    updateLayerStyleColorButton(m_shadowColorButton, m_shadowColor);
    persistLayerStyleFromControls();
}

void EffectControlsPanel::chooseStrokeColor()
{
    const QColor chosen = QColorDialog::getColor(
        m_strokeColor, this, QStringLiteral("縁取り色"), QColorDialog::ShowAlphaChannel);
    if (!chosen.isValid())
        return;
    m_strokeColor = chosen;
    updateLayerStyleColorButton(m_strokeColorButton, m_strokeColor);
    persistLayerStyleFromControls();
}

void EffectControlsPanel::setEffectsExpanded(bool expanded)
{
    for (auto *toggle : m_effectToggles)
        toggle->setChecked(expanded);
}

void EffectControlsPanel::buildEffectGroups(const QVector<VideoEffect> &effects, bool keepExpansion)
{
    // Keep the disclosure state when keyframe edits rebuild the same rows.
    QVector<bool> expanded;
    if (keepExpansion) {
        for (int i = 0; i < m_effectToggles.size() && i < effects.size(); ++i) {
            const auto *toggle = m_effectToggles[i];
            expanded.append(toggle->isChecked() || toggle->text() != VideoEffect::typeName(effects[i].type));
        }
    }
    clearContent();
    m_effects = effects;
    m_expansionControls->setVisible(!effects.isEmpty());

    for (int i = 0; i < effects.size(); ++i) {
        const auto &effect = effects[i];
        auto *toggle = makeSectionToggle(VideoEffect::typeName(effect.type), m_scrollContent);
        m_effectToggles.append(toggle);
        m_scrollLayout->insertWidget(m_scrollLayout->count() - 1, toggle);

        auto *groupBox = new QGroupBox(m_scrollContent);
        m_effectGroupBoxes.append(groupBox);

        auto *layout = new QVBoxLayout(groupBox);
        layout->setContentsMargins(4, 4, 4, 4);

        auto *rowToolbar = new EffectControlsRowToolbar(i, groupBox);
        localizeSharedControls(rowToolbar);
        rowToolbar->setBypassed(effect.enabled);
        m_rowToolbars.append(rowToolbar);
        connect(rowToolbar, &EffectControlsRowToolbar::bypassToggled,
                this, &EffectControlsPanel::onBypassToggled);
        connect(rowToolbar, &EffectControlsRowToolbar::resetRequested,
                this, &EffectControlsPanel::onResetRequested);
        connect(rowToolbar, &EffectControlsRowToolbar::duplicateRequested,
                this, &EffectControlsPanel::onDuplicateRequested);
        connect(rowToolbar, &EffectControlsRowToolbar::removeRequested,
                this, &EffectControlsPanel::onRemoveRequested);
        connect(rowToolbar, &EffectControlsRowToolbar::moveUpRequested,
                this, &EffectControlsPanel::onMoveUpRequested);
        connect(rowToolbar, &EffectControlsRowToolbar::moveDownRequested,
                this, &EffectControlsPanel::onMoveDownRequested);

        layout->addWidget(rowToolbar, 0, Qt::AlignRight);

        auto *rowWidget = new EffectRowWidget(groupBox);
        rowWidget->setEffect(effect);
        layout->addWidget(rowWidget);
        m_effectRowWidgets.append(rowWidget);
        groupBox->hide();
        connect(toggle, &QToolButton::toggled, groupBox, &QWidget::setVisible);
        toggle->setChecked(expanded.value(i, true));

        connect(rowWidget, &EffectRowWidget::paramChanged,
                this, [this, i](const QString &paramName, const QVariant &newValue) {
                    onParamChanged(i, paramName, newValue);
                });
        connect(rowWidget, &EffectRowWidget::keyframeToggled,
                this, [this, i](const QString &paramName, bool now) {
                    onEffectKeyframeToggled(i, paramName, now);
                });
        connect(rowWidget, &EffectRowWidget::keyframeTrackChanged,
                this, [this](const QString &) { persistEditedKeyframes(); });

        m_scrollLayout->insertWidget(m_scrollLayout->count() - 1, groupBox);
    }

    if (effects.isEmpty()) {
        m_emptyStateLabel->setText(tr("「エフェクトを追加」から効果を選択してください"));
        m_emptyStateLabel->show();
    }
}

void EffectControlsPanel::onParamChanged(int effectIndex, const QString &paramName, const QVariant &newValue)
{
    if (effectIndex < 0 || effectIndex >= m_effects.size()) {
        return;
    }

    if (paramName == QStringLiteral("__effectStartSec")) {
        const double value = newValue.toDouble();
        m_effects[effectIndex].startSec = value < 0.0 ? -1.0 : value;
        emit effectsChanged(m_effects);
        return;
    }
    if (paramName == QStringLiteral("__effectEndSec")) {
        const double value = newValue.toDouble();
        m_effects[effectIndex].endSec = value < 0.0 ? -1.0 : value;
        emit effectsChanged(m_effects);
        return;
    }
    if (paramName == QStringLiteral("__effectTimingReset")) {
        m_effects[effectIndex].startSec = -1.0;
        m_effects[effectIndex].endSec = -1.0;
        emit effectsChanged(m_effects);
        return;
    }

    if (newValue.canConvert<double>()) {
        setParamValue(m_effects[effectIndex], paramName, newValue.toDouble());
    } else if (newValue.userType() == qMetaTypeId<QColor>()) {
        setColorParam(m_effects[effectIndex], paramName, newValue.value<QColor>());
    }

    emit effectsChanged(m_effects);
}

void EffectControlsPanel::clearContent()
{
    m_emptyStateLabel->hide();

    const auto remove = [this](QWidget *widget) {
        m_scrollLayout->removeWidget(widget);
        widget->hide();
        widget->deleteLater();
    };
    for (auto *toggle : m_effectToggles)
        remove(toggle);
    for (auto *group : m_effectGroupBoxes)
        remove(group);

    m_effectGroupBoxes.clear();
    m_effectToggles.clear();
    m_rowToolbars.clear();
    m_effectRowWidgets.clear();
}

void EffectControlsPanel::rebuildRowToolbars()
{
    for (int i = 0; i < m_rowToolbars.size(); ++i) {
        m_rowToolbars[i]->setEffectIndex(i);
    }
}

void EffectControlsPanel::onBypassToggled(int idx, bool enabled)
{
    if (idx < 0 || idx >= m_effects.size()) return;
    m_effects[idx].enabled = enabled;
    emit effectsChanged(m_effects);
}

void EffectControlsPanel::onResetRequested(int idx)
{
    if (idx < 0 || idx >= m_effects.size()) return;
    auto schema = paramSchemaFor(m_effects[idx].type);
    for (const auto &def : schema) {
        setParamValue(m_effects[idx], def.name, def.defaultVal);
    }
    m_effects[idx].startSec = -1.0;
    m_effects[idx].endSec = -1.0;
    emit effectsChanged(m_effects);
    persistAndRebuild();
}

void EffectControlsPanel::onDuplicateRequested(int idx)
{
    if (idx < 0 || idx >= m_effects.size()) return;
    if (!m_timeline) return;
    const ClipInfo *clip = selectedClipForKey(m_timeline, m_currentClipKey);
    if (!clip) return;

    KeyframeManager keyframes = clip->keyframes;
    duplicateEffectKeyframeTracks(keyframes, idx);
    VideoEffect copy = m_effects[idx];
    m_effects.insert(idx + 1, copy);
    m_timeline->setClipEffectsAndKeyframes(m_currentClipKey.trackIdx,
                                           m_currentClipKey.clipIdx,
                                           m_effects,
                                           keyframes);
    buildEffectGroups(m_effects);
}

void EffectControlsPanel::onRemoveRequested(int idx)
{
    if (idx < 0 || idx >= m_effects.size()) return;
    if (!m_timeline) return;
    const ClipInfo *clip = selectedClipForKey(m_timeline, m_currentClipKey);
    if (!clip) return;

    KeyframeManager keyframes = clip->keyframes;
    removeEffectKeyframeTracks(keyframes, idx);
    m_effects.remove(idx);
    m_timeline->setClipEffectsAndKeyframes(m_currentClipKey.trackIdx,
                                           m_currentClipKey.clipIdx,
                                           m_effects,
                                           keyframes);
    buildEffectGroups(m_effects);
}

void EffectControlsPanel::onMoveUpRequested(int idx)
{
    if (idx <= 0 || idx >= m_effects.size()) return;
    if (!m_timeline) return;
    const ClipInfo *clip = selectedClipForKey(m_timeline, m_currentClipKey);
    if (!clip) return;

    KeyframeManager keyframes = clip->keyframes;
    swapEffectKeyframeTracks(keyframes, idx, idx - 1);
    m_effects.swapItemsAt(idx, idx - 1);
    m_timeline->setClipEffectsAndKeyframes(m_currentClipKey.trackIdx,
                                           m_currentClipKey.clipIdx,
                                           m_effects,
                                           keyframes);
    buildEffectGroups(m_effects);
}

void EffectControlsPanel::onMoveDownRequested(int idx)
{
    if (idx < 0 || idx >= m_effects.size() - 1) return;
    if (!m_timeline) return;
    const ClipInfo *clip = selectedClipForKey(m_timeline, m_currentClipKey);
    if (!clip) return;

    KeyframeManager keyframes = clip->keyframes;
    swapEffectKeyframeTracks(keyframes, idx, idx + 1);
    m_effects.swapItemsAt(idx, idx + 1);
    m_timeline->setClipEffectsAndKeyframes(m_currentClipKey.trackIdx,
                                           m_currentClipKey.clipIdx,
                                           m_effects,
                                           keyframes);
    buildEffectGroups(m_effects);
}

void EffectControlsPanel::onAddEffectRequested(VideoEffectType type)
{
    VideoEffect effect;
    effect.type = type;
    effect.enabled = true;

    auto schema = paramSchemaFor(type);
    for (const auto &def : schema) {
        setParamValue(effect, def.name, def.defaultVal);
    }

    m_effects.append(effect);
    emit effectsChanged(m_effects);
    persistAndRebuild();
}

double EffectControlsPanel::currentPlayheadSeconds() const
{
    if (m_mainWindow) {
        return m_mainWindow->currentPlayheadSeconds();
    }
    if (m_timeline) {
        return m_timeline->playheadPosition();
    }
    return 0.0;
}

double EffectControlsPanel::currentClipLocalPlayheadSeconds() const
{
    const ClipInfo *clip = selectedClipForKey(m_timeline, m_currentClipKey);
    if (!clip) {
        return 0.0;
    }

    return boundedClipLocalSeconds(currentPlayheadSeconds(),
                                   clipTimelineStartSeconds(m_timeline, m_currentClipKey),
                                   clip->effectiveDuration());
}

void EffectControlsPanel::createKeyframeTrack(const QString &trackName, double value)
{
    ClipInfo *clip = selectedClipForKey(m_timeline, m_currentClipKey);
    if (!clip) {
        return;
    }

    const double t = currentClipLocalPlayheadSeconds();

    KeyframeTrack track(trackName, value);
    track.addKeyframe(t, value);
    clip->keyframes.addTrack(track);

    m_timeline->setClipKeyframes(clip->keyframes);
}

void EffectControlsPanel::removeKeyframeTrack(const QString &trackName, const QString &displayName)
{
    if (!m_timeline || !m_currentClipKey.valid()) {
        return;
    }

    auto result = QMessageBox::question(this,
        QStringLiteral("キーフレームの削除"),
        QStringLiteral("%1 のキーフレームをすべて削除しますか？").arg(displayName),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (result != QMessageBox::Yes) {
        return;
    }

    ClipInfo *clip = selectedClipForKey(m_timeline, m_currentClipKey);
    if (!clip) {
        return;
    }

    clip->keyframes.removeTrack(trackName);
    m_timeline->setClipKeyframes(clip->keyframes);
}

void EffectControlsPanel::onEffectKeyframeToggled(int effectIndex, const QString &paramName, bool now)
{
    if (effectIndex < 0 || effectIndex >= m_effects.size()) return;

    QString trackName = effectTrackName(effectIndex, paramName);
    QString displayName = QStringLiteral("%1: %2").arg(VideoEffect::typeName(m_effects[effectIndex].type)).arg(paramName);

    if (isColorParam(m_effects[effectIndex].type, paramName)) {
        const ClipInfo *clip = selectedClipForKey(m_timeline, m_currentClipKey);
        if (!clip) {
            refreshFromCurrentClip();
            return;
        }

        KeyframeManager keyframes = clip->keyframes;
        if (now) {
            QColor color = colorParamValue(m_effects[effectIndex], paramName);
            if (!color.isValid())
                color = QColor(0, 0, 0);

            const double t = currentClipLocalPlayheadSeconds();
            for (const QString &channel : colorChannelNames()) {
                const QString channelTrackName =
                    effectColorChannelTrackName(effectIndex, paramName, channel);
                const double value = colorChannelValue(color, channel);
                KeyframeTrack channelTrack(channelTrackName, value);
                channelTrack.addKeyframe(t, value);
                keyframes.addTrack(channelTrack);
            }
            m_timeline->setClipEffectsAndKeyframes(m_currentClipKey.trackIdx,
                                                   m_currentClipKey.clipIdx,
                                                   m_effects,
                                                   keyframes);
        } else {
            auto result = QMessageBox::question(
                this,
                QStringLiteral("キーフレームの削除"),
                QStringLiteral("%1 の RGB キーフレームをすべて削除しますか？").arg(displayName),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No);
            if (result != QMessageBox::Yes) {
                refreshFromCurrentClip();
                return;
            }

            for (const QString &channel : colorChannelNames()) {
                keyframes.removeTrack(effectColorChannelTrackName(effectIndex, paramName, channel));
            }
            m_timeline->setClipEffectsAndKeyframes(m_currentClipKey.trackIdx,
                                                   m_currentClipKey.clipIdx,
                                                   m_effects,
                                                   keyframes);
        }
        refreshFromCurrentClip();
        return;
    }

    if (now) {
        double value = 0.0;
        if (effectIndex < m_effectRowWidgets.size()) {
            value = m_effectRowWidgets[effectIndex]->getParamValueByName(paramName);
        }
        createKeyframeTrack(trackName, value);
    } else {
        removeKeyframeTrack(trackName, displayName);
    }
    refreshFromCurrentClip();
}

void EffectControlsPanel::onMotionKeyframeToggled(const QString &propPath, bool now)
{
    if (now) {
        double value = m_motionWidget->getMotionValue(propPath);
        createKeyframeTrack(propPath, value);
    } else {
        QString displayName = propPath;
        removeKeyframeTrack(propPath, displayName);
    }
    refreshFromCurrentClip();
}

void EffectControlsPanel::setPlayheadOnVisibleNavBars(double seconds)
{
    m_motionWidget->setPlayhead(seconds);
    for (auto *rowWidget : m_effectRowWidgets) {
        if (rowWidget) {
            rowWidget->setPlayhead(seconds);
        }
    }
}

void EffectControlsPanel::persistEditedKeyframes()
{
    ClipInfo *clip = selectedClipForKey(m_timeline, m_currentClipKey);
    if (!clip) {
        return;
    }

    m_timeline->setClipKeyframes(clip->keyframes);
    refreshFromCurrentClip();
}

void EffectControlsPanel::persistAndRebuild()
{
    if (m_timeline && m_currentClipKey.valid()) {
        m_timeline->setClipEffects(m_effects);
    }
    buildEffectGroups(m_effects);
}

} // namespace effectctrl
