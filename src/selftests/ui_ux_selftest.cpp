#include "SelftestRegistry.h"

#include "../ColorGradingPanel.h"
#include "../CredentialDialog.h"
#include "../EffectControlsPanel.h"
#include "../EffectLibraryPanel.h"
#include "../FeatureGuideDialog.h"
#include "../MainWindow.h"
#include "../ThemeManager.h"
#include "../Timeline.h"
#include "../TimelineClipBadges.h"
#include "../libavcore/AudioExtract.h"
#include "../VideoPlayer.h"
#include "../WorkspaceManager.h"

#include <algorithm>
#include <cmath>
#include <functional>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QDebug>
#include <QDockWidget>
#include <QFileInfo>
#include <QFontInfo>
#include <QFontMetrics>
#include <QGroupBox>
#include <QImage>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScrollArea>
#include <QSettings>
#include <QSignalSpy>
#include <QSlider>
#include <QSplitter>
#include <QStringList>
#include <QStyle>
#include <QStyleOptionButton>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBrowser>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

#ifdef Q_OS_WIN
#include <QUuid>
#include <qt_windows.h>
#endif

namespace {

bool checkColorGrading()
{
    ColorGradingPanel panel;
    const auto *tabs = panel.findChild<QTabWidget *>(QStringLiteral("colorGradingTabs"));
    const QStringList titles{QStringLiteral("基本"), QStringLiteral("ホイール"),
                             QStringLiteral("カーブ"), QStringLiteral("セカンダリ"),
                             QStringLiteral("仕上げ")};
    if (!panel.widget() || !tabs || tabs->count() != titles.size())
        return false;

    for (int index = 0; index < tabs->count(); ++index) {
        const auto *page = qobject_cast<QScrollArea *>(tabs->widget(index));
        if (!page || !page->widget() || tabs->tabText(index) != titles.at(index))
            return false;
    }

    const auto *layout = qobject_cast<QVBoxLayout *>(panel.widget()->layout());
    if (!layout || layout->count() < 2 || layout->indexOf(tabs) < 0)
        return false;
    const auto *reset = qobject_cast<QPushButton *>(layout->itemAt(layout->count() - 1)->widget());
    return reset && reset->text() == QStringLiteral("すべてリセット");
}

bool checkEffectLibrary()
{
    EffectLibraryPanel panel;
    const auto *splitter = panel.findChild<QSplitter *>(QStringLiteral("EffectLibrarySplitter"));
    const auto *grid = panel.findChild<QListWidget *>(QStringLiteral("EffectLibraryGrid"));
    const auto *inspector = panel.findChild<QScrollArea *>(QStringLiteral("EffectLibraryInspector"));
    return splitter && grid && inspector && inspector->widget()
        && splitter->orientation() == Qt::Vertical && splitter->count() == 2
        && splitter->widget(0) == grid && splitter->widget(1) == inspector;
}

bool checkEffectControls()
{
    effectctrl::EffectControlsPanel panel;
    const auto *header = panel.findChild<QLabel *>(QStringLiteral("effectControlsClipHeader"));
    const auto buttons = panel.findChildren<QToolButton *>();
    const auto toggle = std::find_if(buttons.cbegin(), buttons.cend(), [](const QToolButton *button) {
        return button->text() == QStringLiteral("レイヤースタイル");
    });

    const auto checkboxes = panel.findChildren<QCheckBox *>();
    const auto shadow = std::find_if(checkboxes.cbegin(), checkboxes.cend(), [](const QCheckBox *box) {
        return box->text() == QStringLiteral("ドロップシャドウ");
    });
    const auto *styleGroup = shadow == checkboxes.cend()
        ? nullptr : qobject_cast<QGroupBox *>((*shadow)->parentWidget());

    return panel.windowTitle() == QStringLiteral("エフェクトコントロール")
        && header && header->isHidden()
        && toggle != buttons.cend() && (*toggle)->isCheckable() && !(*toggle)->isChecked()
        && styleGroup && styleGroup->isHidden();
}

bool checkTimeline()
{
    Timeline timeline;
    auto *slider = timeline.findChild<QSlider *>(QStringLiteral("timelineZoomSlider"));
    const auto *summary = timeline.findChild<QLabel *>(QStringLiteral("timelineSelectionSummary"));
    if (!slider || slider->orientation() != Qt::Horizontal || !summary
        || !timeline.findChild<QPushButton *>(QStringLiteral("timelineZoomOutBtn"))
        || !timeline.findChild<QPushButton *>(QStringLiteral("timelineZoomInBtn"))
        || !timeline.findChild<QPushButton *>(QStringLiteral("timelineZoomFitBtn"))
        || timeline.videoTracks().isEmpty()) {
        return false;
    }

    auto *track = timeline.videoTracks().first();
    QSignalSpy sliderChanges(slider, &QSlider::valueChanged);

    // 2 pps is the logarithmic midpoint. An off-step value detects feedback
    // that would round-trip through the slider and overwrite the requested zoom.
    timeline.setZoomLevel(2.003);
    const int midpoint = slider->minimum() + (slider->maximum() - slider->minimum()) / 2;
    if (slider->value() != midpoint || std::abs(track->pixelsPerSecond() - 2.003) > 1e-9
        || sliderChanges.count() != 0) {
        return false;
    }

    slider->setValue(slider->maximum());
    if (slider->value() != slider->maximum() || sliderChanges.count() != 1
        || std::abs(track->pixelsPerSecond() - 200.0) > 1e-9) {
        return false;
    }

    ClipInfo clip;
    clip.displayName = QStringLiteral("UI fixture");
    clip.duration = clip.outPoint = 12.0;
    track->setClips({clip});
    if (!summary->text().isEmpty() || !timeline.selectClipByIndex(false, 0, 0, nullptr)
        || !summary->text().contains(clip.displayName)
        || !summary->text().contains(QStringLiteral("00:12"))) {
        return false;
    }
    timeline.clearSelection();
    if (!summary->text().isEmpty() || timeline.audioTracks().isEmpty())
        return false;

    timeline.addAudioTrack(false);
    ClipInfo audioClip;
    audioClip.duration = audioClip.outPoint = 10.0;
    audioClip.linkGroup = 0;
    audioClip.displayName = QStringLiteral("Voice");
    timeline.audioTracks().at(0)->setClips({audioClip});
    audioClip.displayName = QStringLiteral("BGM");
    timeline.audioTracks().at(1)->setClips({audioClip});

    if (!timeline.selectClipByIndex(true, 0, 0, nullptr)
        || summary->text() != QStringLiteral("選択: Voice (00:10)")) {
        return false;
    }
    timeline.selectClipsInRange(0.0, 5.0, 2, 2, false);
    if (summary->text() != QStringLiteral("選択: BGM (00:10)"))
        return false;

    timeline.clearSelection();
    return summary->text().isEmpty();
}

QString checkLinkedEffectBadgeClicks()
{
    Timeline timeline;
    timeline.setLinkedSelectionEnabled(true);
    timeline.addVideoTrack(false);
    timeline.setZoomLevel(80);
    auto *video = timeline.videoTracks().value(1);
    auto *audio = timeline.audioTracks().value(0);
    if (!video || !audio) return QStringLiteral("missing V2 or A1");
    video->setRowHeight(72);
    audio->setRowHeight(72);

    ClipInfo first{};
    first.duration = 1;
    ClipInfo sound{};
    sound.duration = 4;
    sound.linkGroup = 7;
    sound.clipEqEnabled = true;
    ClipInfo picture{};
    picture.duration = 4;
    picture.linkGroup = sound.linkGroup;
    picture.displayName = QStringLiteral("Linked picture");
    VideoEffect blur;
    blur.type = VideoEffectType::Blur;
    picture.effects.append(blur);
    video->setClips({first, picture});
    audio->setClips({sound});

    effectctrl::EffectControlsPanel panel;
    panel.setTimeline(&timeline);
    auto *header = panel.findChild<QLabel *>(QStringLiteral("effectControlsClipHeader"));
    if (!header) return QStringLiteral("effect controls header missing");
    QSignalSpy selected(&timeline, &Timeline::clipSelectedOnTrack);
    QSignalSpy clicked(&timeline, &Timeline::clipEffectsBadgeClicked);
    QSignalSpy audioClicked(audio, &TimelineTrack::clipEffectsBadgeClicked);
    QSignalSpy dragStarted(audio, &TimelineTrack::linkedDragStarted);
    // Deliver directly to the hidden rows, without requiring a native window.
    const auto clickPill = [](TimelineTrack *row, int index) {
        const QPoint pos(row->clipStartX(index) + 15, 58);
        const QPoint global = row->mapToGlobal(pos);
        QMouseEvent press(QEvent::MouseButtonPress, pos, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(row, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, pos, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(row, &release);
    };
    clickPill(audio, 0);
    if (!audioClicked.isEmpty() || !clicked.isEmpty())
        return QStringLiteral("audio EQ badge emitted clipEffectsBadgeClicked");
    if (dragStarted.isEmpty()) return QStringLiteral("audio EQ badge blocked drag initiation");
    if (selected.isEmpty() || selected.last().at(0).toInt() != -1
        || audio->selectedClip() != 0 || video->selectedClip() != 1)
        return QStringLiteral("audio click did not establish A1 selection linked to V2 clip 1");

    selected.clear();
    QString headerAtClick;
    QObject::connect(&timeline, &Timeline::clipEffectsBadgeClicked, &panel, [&](int) {
        panel.refreshFromCurrentClip();
        if (!header->isHidden()) headerAtClick = header->text();
    });
    clickPill(video, 1);
    if (selected.size() != 1 || selected.first().at(0).toInt() != 1 || selected.first().at(1).toInt() != 1)
        return QStringLiteral("expected one clipSelectedOnTrack(1, 1) after linked audio selection");
    if (clicked.size() != 1 || clicked.first().first().toInt() != 1)
        return QStringLiteral("expected one clipEffectsBadgeClicked(1) on V2");
    if (timeline.activeVideoTrackIndex() != 1 || video->selectedClip() != 1 || audio->selectedClip() != 0)
        return QStringLiteral("V2 did not become active with the linked pair selected");
    if (headerAtClick != QStringLiteral("V2 • Linked picture"))
        return QStringLiteral("wrong effect controls header at badge notification: '%1'").arg(headerAtClick);
    return {};
}

QString checkEffectPillContextMenu()
{
    Timeline timeline;
    auto *track = timeline.videoTracks().first();
    track->setRowHeight(72);
    track->setPixelsPerSecond(80);

    VideoEffect blur;
    blur.type = VideoEffectType::Blur;
    blur.enabled = true;
    VideoEffect sharpen;
    sharpen.type = VideoEffectType::Sharpen;
    sharpen.enabled = true;
    ClipInfo clip;
    clip.duration = clip.outPoint = 8.0;
    clip.effects = {blur, sharpen};
    const QString blurTrackName = QStringLiteral("effect.0.radius");
    const QString sharpenTrackName = QStringLiteral("effect.1.amount");
    const QString shiftedTrackName = QStringLiteral("effect.0.amount");
    KeyframeTrack blurTrack(blurTrackName, 0.0);
    blurTrack.addKeyframe(1.0, 6.0);
    clip.keyframes.addTrack(blurTrack);
    KeyframeTrack sharpenTrack(sharpenTrackName, 0.0);
    sharpenTrack.addKeyframe(1.0, 3.0);
    clip.keyframes.addTrack(sharpenTrack);
    track->setClips({clip});
    timeline.saveUndoState(QStringLiteral("Effect pill fixture"));

    const QString openText = QStringLiteral("エフェクトコントロールを開く");
    QSignalSpy opened(&timeline, &Timeline::clipEffectsBadgeClicked);
    QSignalSpy refreshed(&timeline, &Timeline::clipSelectedOnTrack);
    enum class PillAction { Toggle, Remove, Open, Dismiss };
    const auto rightClickPill = [&](int effectIndex, PillAction requestedAction, bool locked,
                                    const std::function<void()> &beforeTrigger = {}) {
        const auto &effects = track->clips().first().effects;
        const QString name = VideoEffect::typeName(effects.at(effectIndex).type);
        const QString toggleText = QStringLiteral("「%1」を無効にする").arg(name);
        const QString deleteText = QStringLiteral("「%1」を削除").arg(name);
        const bool canMoveEarlier = effectIndex > 0;
        const bool canMoveLater = effectIndex + 1 < effects.size();
        QString failure = QStringLiteral("right-click did not open an effect pill menu");
        QObject driver;
        QTimer::singleShot(0, &driver, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            const auto closeMenu = qScopeGuard([menu] { menu->close(); });
            if (menu->objectName() != QStringLiteral("EffectPillContextMenu"))
                return;

            QAction *toggle = nullptr;
            QAction *remove = nullptr;
            QAction *open = nullptr;
            QAction *add = nullptr;
            QAction *earlier = nullptr;
            QAction *later = nullptr;
            for (auto *action : menu->actions()) {
                if (action->text() == toggleText) toggle = action;
                if (action->text() == deleteText) remove = action;
                if (action->text() == openText) open = action;
                if (action->text() == QStringLiteral("エフェクトを追加")) add = action;
                if (action->text() == QStringLiteral("前へ移動")) earlier = action;
                if (action->text() == QStringLiteral("後ろへ移動")) later = action;
            }
            if (!toggle || !remove || !open || !add || !add->menu()
                || bool(earlier) != canMoveEarlier || bool(later) != canMoveLater
                || menu->actions().size() != 5 + int(canMoveEarlier) + int(canMoveLater)) {
                failure = QStringLiteral("effect pill menu did not target %1").arg(name);
                return;
            }
            if (toggle->isEnabled() == locked || remove->isEnabled() == locked || !open->isEnabled()
                || add->isEnabled() == locked || (earlier && earlier->isEnabled() == locked)
                || (later && later->isEnabled() == locked)) {
                failure = QStringLiteral("effect pill menu has incorrect lock state");
                return;
            }
            if (requestedAction == PillAction::Dismiss) {
                failure.clear();
                return;
            }
            if (requestedAction != PillAction::Open
                && (track->selectedClip() != 0 || timeline.activeVideoTrackIndex() != 0)) {
                failure = QStringLiteral("effect pill menu did not select its clip");
                return;
            }
            if (beforeTrigger)
                beforeTrigger();
            refreshed.clear();
            QAction *chosen = requestedAction == PillAction::Toggle ? toggle
                : requestedAction == PillAction::Remove ? remove : open;
            chosen->trigger();
            failure.clear();
        });

        QFont font = track->font();
        font.setPixelSize(11);
        font.setBold(true);
        const QFontMetrics metrics(font);
        int x = track->clipStartX(0) + 8 + 5;
        for (int i = 0; i < effectIndex; ++i)
            x += metrics.horizontalAdvance(VideoEffect::typeName(effects.at(i).type)) + 12 + 3;
        const QPoint pos(x, track->rowHeight() - 14);
        QMouseEvent press(QEvent::MouseButtonPress, pos, track->mapToGlobal(pos),
                          Qt::RightButton, Qt::RightButton, Qt::NoModifier);
        QApplication::sendEvent(track, &press);
        return failure;
    };
    const auto effectsMatch = [&](bool secondPresent, bool secondEnabled) {
        if (track->clipCount() != 1)
            return false;
        const auto &effects = track->clips().first().effects;
        return effects.size() == (secondPresent ? 2 : 1)
            && effects.first().type == blur.type && effects.first().enabled
            && (!secondPresent || (effects.at(1).type == sharpen.type
                                   && effects.at(1).enabled == secondEnabled));
    };

    if (const QString failure = rightClickPill(1, PillAction::Toggle, false); !failure.isEmpty())
        return failure;
    if (!effectsMatch(true, false) || refreshed.isEmpty() || !opened.isEmpty())
        return QStringLiteral("toggle did not disable only Sharpen and refresh Effect Controls");
    timeline.undo();
    if (!effectsMatch(true, true))
        return QStringLiteral("undo did not re-enable Sharpen");

    if (const QString failure = rightClickPill(1, PillAction::Remove, false); !failure.isEmpty())
        return failure;
    if (!effectsMatch(false, false) || refreshed.isEmpty() || !opened.isEmpty())
        return QStringLiteral("delete did not remove only Sharpen and refresh Effect Controls");
    timeline.undo();
    if (!effectsMatch(true, true))
        return QStringLiteral("undo did not restore Sharpen");

    if (const QString failure = rightClickPill(0, PillAction::Remove, false); !failure.isEmpty())
        return failure;
    if (track->clipCount() != 1)
        return QStringLiteral("deleting the Blur pill changed the clip count");
    {
        const auto &edited = track->clips().first();
        if (edited.effects.size() != 1 || edited.effects.first().type != sharpen.type
            || edited.keyframes.hasTrack(blurTrackName) || edited.keyframes.hasTrack(sharpenTrackName)
            || edited.keyframes.valueAt(shiftedTrackName, 1.0) != 3.0)
            return QStringLiteral("deleting the Blur pill did not remove its keyframes and remap Sharpen's");
    }
    timeline.undo();
    if (!effectsMatch(true, true))
        return QStringLiteral("undo did not restore both effects after deleting Blur");
    {
        const auto &restored = track->clips().first().keyframes;
        if (restored.valueAt(blurTrackName, 1.0) != 6.0
            || restored.valueAt(sharpenTrackName, 1.0) != 3.0
            || restored.hasTrack(shiftedTrackName))
            return QStringLiteral("undo did not restore both original effect keyframe tracks");
    }

    track->setLocked(true);
    if (const QString failure = rightClickPill(1, PillAction::Open, true); !failure.isEmpty())
        return failure;
    if (!effectsMatch(true, true) || opened.size() != 1 || opened.first().first().toInt() != 0)
        return QStringLiteral("locked pill menu did not open Effect Controls for the selected clip");

    track->setLocked(false);
    VideoEffect mosaic;
    mosaic.type = VideoEffectType::Mosaic;
    ClipInfo staleMenuClip;
    staleMenuClip.duration = staleMenuClip.outPoint = clip.duration;
    staleMenuClip.effects = {blur, sharpen, mosaic};
    track->setClips({staleMenuClip});
    const auto removeBlurWhileMenuIsOpen = [&] { auto updated = track->clips(); updated[0].effects.removeAt(0); track->setClips(updated); };
    if (const QString failure = rightClickPill(1, PillAction::Remove, false, removeBlurWhileMenuIsOpen);
        !failure.isEmpty())
        return failure;
    if (track->clipCount() != 1)
        return QStringLiteral("stale Sharpen menu changed the clip count");
    const auto &remaining = track->clips().first().effects;
    if (remaining.size() != 2 || remaining.at(0).type != sharpen.type || !remaining.at(0).enabled
        || remaining.at(1).type != mosaic.type || !remaining.at(1).enabled)
        return QStringLiteral("stale Sharpen delete action changed the remaining effects");

    ClipInfo secondClip;
    secondClip.duration = secondClip.outPoint = 2.0;
    track->setClips({clip, secondClip});
    track->setSelectedClip(0);
    track->toggleClipSelection(1);
    const auto selected = track->selectedClips();
    QSignalSpy selectionChanged(track, &TimelineTrack::selectionChanged);
    if (const QString failure = rightClickPill(0, PillAction::Dismiss, false); !failure.isEmpty())
        return failure;
    if (selected != QList<int>{0, 1} || track->selectedClips() != selected || !selectionChanged.isEmpty())
        return QStringLiteral("right-clicking a selected effect pill changed the multi-selection");

    timeline.addVideoTrack(false);
    auto *otherTrack = timeline.videoTracks().at(1);
    otherTrack->setClips({secondClip});
    otherTrack->toggleClipSelection(0);
    if (timeline.activeVideoTrackIndex() != 1 || track->selectedClips() != selected)
        return QStringLiteral("expected V2 to be active with V1 clips 0 and 1 selected and clip 1 primary");

    opened.clear();
    if (const QString failure = rightClickPill(0, PillAction::Open, false); !failure.isEmpty())
        return failure;
    if (track->selectedClips() != QList<int>{1, 0} || otherTrack->selectedClips() != QList<int>{0})
        return QStringLiteral("opening Effect Controls did not preserve the selection and make V1 clip 0 primary");
    if (timeline.activeVideoTrackIndex() != 0 || opened.size() != 1 || opened.first().first().toInt() != 0)
        return QStringLiteral("expected one Effect Controls request for V1 clip 0");
    return {};
}

QString checkEffectPillReorderAndQuickAdd()
{
    Timeline timeline;
    auto *track = timeline.videoTracks().first();
    track->setRowHeight(72);
    track->setPixelsPerSecond(80);

    ClipInfo clip;
    clip.duration = clip.outPoint = 8.0;
    clip.effects = {VideoEffect::createBlur(), VideoEffect::createSepia()};
    const QString firstName = QStringLiteral("effect.0.shared");
    const QString secondName = QStringLiteral("effect.1.shared");
    const QString blurRadius = QStringLiteral("effect.0.radius");
    const QString movedRadius = QStringLiteral("effect.1.radius");
    for (const auto &name : {firstName, secondName, blurRadius}) {
        KeyframeTrack keyframes(name, 0.0);
        keyframes.addKeyframe(1.0, name == firstName ? 6.0 : name == secondName ? 3.0 : 9.0);
        clip.keyframes.addTrack(keyframes);
    }
    clip.keyframes.setLoopOutMode(firstName, LoopMode::Cycle);
    clip.keyframes.setLoopOutMode(secondName, LoopMode::PingPong);
    ClipInfo emptyClip;
    emptyClip.duration = emptyClip.outPoint = 4.0;
    track->setClips({clip, emptyClip});
    timeline.saveUndoState(QStringLiteral("Effect reorder and add fixture"));

    const auto matchesOrder = [&](bool swapped) {
        if (track->clipCount() != 2)
            return false;
        const auto &edited = track->clips().first();
        return edited.effects.size() == 2
            && edited.effects.at(0).type == (swapped ? VideoEffectType::Sepia : VideoEffectType::Blur)
            && edited.effects.at(1).type == (swapped ? VideoEffectType::Blur : VideoEffectType::Sepia)
            && edited.keyframes.valueAt(firstName, 1.0) == (swapped ? 3.0 : 6.0)
            && edited.keyframes.valueAt(secondName, 1.0) == (swapped ? 6.0 : 3.0)
            && edited.keyframes.loopOutMode(firstName) == (swapped ? LoopMode::PingPong : LoopMode::Cycle)
            && edited.keyframes.loopOutMode(secondName) == (swapped ? LoopMode::Cycle : LoopMode::PingPong)
            && edited.keyframes.valueAt(swapped ? movedRadius : blurRadius, 1.0) == 9.0
            && !edited.keyframes.hasTrack(swapped ? blurRadius : movedRadius);
    };
    const auto sendMouse = [&](QEvent::Type type, QPoint pos, Qt::MouseButton button, Qt::MouseButtons buttons) {
        QMouseEvent event(type, pos, track->mapToGlobal(pos), button, buttons, Qt::NoModifier);
        QApplication::sendEvent(track, &event);
    };
    const auto press = [&](QPoint pos, Qt::MouseButton button) {
        sendMouse(QEvent::MouseButtonPress, pos, button, button);
    };
    const auto release = [&](QPoint pos) {
        sendMouse(QEvent::MouseButtonRelease, pos, Qt::LeftButton, Qt::NoButton);
    };
    const auto actionNamed = [](const QMenu &menu, const QString &text) -> QAction * {
        for (auto *action : menu.actions()) {
            if (action->text() == text)
                return action;
        }
        return nullptr;
    };
    const auto useMenu = [&](QPoint pos, Qt::MouseButton button, const QString &name,
                             const std::function<bool(QMenu &)> &interact) {
        bool handled = false;
        QObject driver;
        QTimer::singleShot(0, &driver, [&] {
            if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
                const auto closeMenu = qScopeGuard([menu] { menu->close(); });
                handled = menu->objectName() == name && interact(*menu);
            }
        });
        press(pos, button);
        return handled;
    };
    const QString contextName = QStringLiteral("EffectPillContextMenu");
    const QString quickAddName = QStringLiteral("QuickAddEffectMenu");
    const int y = track->rowHeight() - 14;
    const QPoint firstPill(track->clipStartX(0) + 13, y);
    QFont font = track->font();
    font.setPixelSize(11);
    font.setBold(true);
    const QPoint secondPill = firstPill
        + QPoint(QFontMetrics(font).horizontalAdvance(VideoEffect::typeName(VideoEffectType::Blur)) + 15, 0);
    QSignalSpy opened(&timeline, &Timeline::clipEffectsBadgeClicked);
    if (!useMenu(firstPill, Qt::RightButton, contextName, [&](QMenu &menu) {
            auto *later = actionNamed(menu, QStringLiteral("後ろへ移動"));
            if (!later || !later->isEnabled())
                return false;
            later->trigger();
            return true;
        }) || !matchesOrder(true))
        return QStringLiteral("moving a pill later did not reorder its effects and keyframes");
    timeline.undo();
    if (!matchesOrder(false))
        return QStringLiteral("undo did not restore the context-menu reorder");

    press(secondPill, Qt::LeftButton);
    sendMouse(QEvent::MouseMove, firstPill, Qt::NoButton, Qt::LeftButton);
    const bool unchangedBeforeDrop = matchesOrder(false);
    release(firstPill);
    if (!unchangedBeforeDrop || !matchesOrder(true) || !opened.isEmpty())
        return QStringLiteral("effect pill drag did not reorder the effects and keyframes on drop");
    timeline.undo();
    if (!matchesOrder(false))
        return QStringLiteral("undo did not restore the drag reorder");

    press(firstPill, Qt::LeftButton);
    const bool deferred = opened.isEmpty();
    release(firstPill);
    if (!deferred || opened.size() != 1 || opened.first().first().toInt() != 0 || track->selectedClip() != 0)
        return QStringLiteral("clicking a draggable pill did not select the clip and open Effect Controls");

    const QPoint jitteredPill = firstPill + QPoint(3, 2);
    for (const bool sendMove : {false, true}) {
        opened.clear();
        track->setSelectedClip(1);
        press(firstPill, Qt::LeftButton);
        if (sendMove)
            sendMouse(QEvent::MouseMove, jitteredPill, Qt::NoButton, Qt::LeftButton);
        const bool deferredWithJitter = opened.isEmpty();
        release(jitteredPill);
        if (!deferredWithJitter || opened.size() != 1 || opened.first().first().toInt() != 0
            || track->selectedClip() != 0 || !matchesOrder(false))
            return QStringLiteral("small pointer movement prevented a draggable pill click on release");
    }

    const QString addText = QStringLiteral("エフェクトを追加");
    const QString grayscale = VideoEffect::typeName(VideoEffectType::Grayscale);
    const auto addViaContextMenu = [&](bool locked) {
        return useMenu(firstPill, Qt::RightButton, contextName, [&](QMenu &menu) {
            auto *add = actionNamed(menu, addText);
            if (!add || !add->menu() || add->isEnabled() == locked)
                return false;
            auto *effect = actionNamed(*add->menu(), grayscale);
            if (!effect || effect->isEnabled() == locked)
                return false;
            effect->trigger();
            return true;
        });
    };
    if (!addViaContextMenu(false) || track->clips().first().effects.size() != 3
        || track->clips().first().effects.last().type != VideoEffectType::Grayscale)
        return QStringLiteral("adding Grayscale from the pill context menu failed");
    timeline.undo();
    if (!matchesOrder(false))
        return QStringLiteral("undo did not restore the context-menu add");
    track->setLocked(true);
    if (!addViaContextMenu(true) || !matchesOrder(false))
        return QStringLiteral("the locked pill context menu allowed an effect to be added");
    track->setLocked(false);

    // Quick Add follows every visible pill, including the keyframe badge.
    int populatedPlusX = track->clipStartX(0) + 16;
    const QFontMetrics metrics(font);
    for (const auto &badge : collectClipBadges(track->clips().first(), false))
        populatedPlusX += metrics.horizontalAdvance(badge.label) + 15;
    const QPoint populatedPlus(populatedPlusX, y);
    const QPoint plus(track->clipStartX(1) + 16, y);
    const auto grabPlus = [track](QPoint pos) {
        return track->grab(QRect(pos - QPoint(4, 4), QSize(9, 9))).toImage();
    };
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(track, &leave);
    const QImage populatedIdle = grabPlus(populatedPlus);
    const QImage emptyIdle = grabPlus(plus);
    sendMouse(QEvent::MouseMove, populatedPlus, Qt::NoButton, Qt::NoButton);
    const QImage populatedHovered = grabPlus(populatedPlus);
    if (populatedIdle.isNull() || emptyIdle.isNull() || populatedHovered.isNull()
        || populatedHovered == populatedIdle || grabPlus(plus) != emptyIdle)
        return QStringLiteral("hovering the clip with effects did not paint its plus button exclusively");
    sendMouse(QEvent::MouseMove, plus, Qt::NoButton, Qt::NoButton);
    const QImage emptyHovered = grabPlus(plus);
    if (emptyHovered.isNull() || emptyHovered == emptyIdle || grabPlus(populatedPlus) != populatedIdle)
        return QStringLiteral("hovering the empty clip did not move the painted plus button");

    const auto dismissMenu = [](QMenu &) { return true; };
    if (useMenu(populatedPlus, Qt::LeftButton, quickAddName, dismissMenu))
        return QStringLiteral("a hidden plus button on the clip with effects accepted a click");
    release(populatedPlus);

    sendMouse(QEvent::MouseMove, populatedPlus, Qt::NoButton, Qt::NoButton);
    if (useMenu(plus, Qt::LeftButton, quickAddName, dismissMenu))
        return QStringLiteral("a hidden plus button on the empty clip accepted a click");
    release(plus);

    sendMouse(QEvent::MouseMove, populatedPlus, Qt::NoButton, Qt::NoButton);
    if (!useMenu(populatedPlus, Qt::RightButton, QString{}, [&](QMenu &menu) {
            return actionNamed(menu, QStringLiteral("メニューをカスタマイズ…")) != nullptr;
        }))
        return QStringLiteral("right-clicking the hovered plus did not open the regular clip context menu");
    sendMouse(QEvent::MouseMove, populatedPlus, Qt::NoButton, Qt::NoButton);
    if (!useMenu(populatedPlus, Qt::LeftButton, quickAddName, dismissMenu))
        return QStringLiteral("the hovered plus button on the clip with effects did not open Quick Add");

    sendMouse(QEvent::MouseMove, plus, Qt::NoButton, Qt::NoButton);
    const QString glow = VideoEffect::typeName(VideoEffectType::Glow);
    if (!useMenu(plus, Qt::LeftButton, quickAddName, [&](QMenu &menu) {
            auto *action = actionNamed(menu, glow);
            if (!action || !action->isEnabled())
                return false;
            action->trigger();
            return true;
        }) || track->clips().at(1).effects.size() != 1
        || track->clips().at(1).effects.first().type != VideoEffectType::Glow || !matchesOrder(false))
        return QStringLiteral("the hovered clip's plus button did not add Glow to that clip");
    timeline.undo();
    if (!matchesOrder(false) || !track->clips().at(1).effects.isEmpty())
        return QStringLiteral("undo did not restore the plus-button add");

    sendMouse(QEvent::MouseMove, plus, Qt::NoButton, Qt::NoButton);
    if (!useMenu(plus, Qt::LeftButton, quickAddName, [&](QMenu &menu) {
            auto *action = actionNamed(menu, glow);
            if (!action || !action->isEnabled())
                return false;
            track->setLocked(true);
            action->trigger();
            return true;
        }) || !track->clips().at(1).effects.isEmpty())
        return QStringLiteral("the plus menu did not reject an add after its track was locked");
    return {};
}

QString checkAudioFadeHandles()
{
    const bool envelopeEditMode = TimelineTrack::envelopeEditMode();
    const auto restoreEnvelopeMode = qScopeGuard([envelopeEditMode] {
        TimelineTrack::setEnvelopeEditMode(envelopeEditMode);
    });
    TimelineTrack::setEnvelopeEditMode(false);

    Timeline timeline;
    auto &track = *timeline.audioTracks().first();
    track.setRowHeight(72);
    track.setPixelsPerSecond(80);
    ClipInfo clip{};
    clip.duration = 4.0;
    track.setClips({clip});
    timeline.saveUndoState(QStringLiteral("Audio fade fixture"));

    QSignalSpy modified(&track, &TimelineTrack::modified);
    QSignalSpy completed(&track, &TimelineTrack::interactionCompleted);
    const auto sendMouse = [&](QEvent::Type type, const QPoint &pos, Qt::MouseButton button,
                               Qt::MouseButtons buttons) {
        QMouseEvent event(type, pos, track.mapToGlobal(pos), button, buttons, Qt::NoModifier);
        QApplication::sendEvent(&track, &event);
    };
    const auto press = [&](const QPoint &pos) {
        sendMouse(QEvent::MouseButtonPress, pos, Qt::LeftButton, Qt::LeftButton);
    };
    const auto move = [&](const QPoint &pos) {
        sendMouse(QEvent::MouseMove, pos, Qt::NoButton, Qt::LeftButton);
    };
    const auto release = [&](const QPoint &pos) {
        sendMouse(QEvent::MouseButtonRelease, pos, Qt::LeftButton, Qt::NoButton);
    };
    const auto current = [&]() -> const ClipInfo & { return track.clips().at(0); };
    const auto committed = [&](int count, const QString &label) {
        return modified.size() == count && completed.size() == count
            && completed.last().first().toString() == label;
    };
    using T = TransitionType;
    const QString fadeInLabel = QStringLiteral("Adjust audio fade in");
    const QString fadeOutLabel = QStringLiteral("Adjust audio fade out");
    const QPoint left(track.clipStartX(0), 6);
    const QPoint right = left + QPoint(320, 0);
    const QPoint fadeIn = left + QPoint(40, 0);
    const QPoint fadeOut = right - QPoint(40, 0);

    press(left + QPoint(6, 0));
    move(fadeIn);
    const bool liveFadeIn = current().leadIn.type == T::FadeIn && current().leadIn.duration > 0.0
        && modified.isEmpty() && completed.isEmpty();
    release(fadeIn);
    if (!liveFadeIn || track.selectedClip() != 0 || !committed(1, fadeInLabel))
        return QStringLiteral("audio fade-in handle did not select, preview and commit the fade");

    const QPoint activeIn = left + QPoint(qRound(current().leadIn.duration * track.pixelsPerSecond()), 0);
    press(activeIn);
    move(left);
    release(left);
    if (current().leadIn.type != T::None || current().leadIn.duration != 0.0 || !committed(2, fadeInLabel))
        return QStringLiteral("audio fade-in handle did not clear the fade at the clip edge");

    press(right - QPoint(6, 0));
    move(fadeOut);
    release(fadeOut);
    const double originalOut = current().trailOut.duration;
    if (current().trailOut.type != T::FadeOut || originalOut <= 0.0 || !committed(3, fadeOutLabel))
        return QStringLiteral("audio fade-out handle did not create and commit the fade");

    const QPoint activeOut = right - QPoint(qRound(originalOut * track.pixelsPerSecond()), 0);
    press(activeOut);
    move(left - QPoint(80, 0));
    const bool extendedOut = current().trailOut.duration > originalOut
        && current().trailOut.duration <= current().effectiveDuration();
    sendMouse(QEvent::MouseButtonPress, left, Qt::RightButton, Qt::LeftButton | Qt::RightButton);
    const bool restoredOnPress = current().trailOut.type == T::FadeOut
        && current().trailOut.duration == originalOut;
    sendMouse(QEvent::MouseButtonRelease, left, Qt::RightButton, Qt::LeftButton);
    release(left);
    if (!extendedOut || !restoredOnPress || !committed(3, fadeOutLabel))
        return QStringLiteral("right click did not roll back the live audio fade-out adjustment");

    press(activeOut);
    move(right);
    const bool clearedOut = current().trailOut.type == T::None;
    sendMouse(QEvent::MouseMove, right, Qt::NoButton, Qt::NoButton);
    release(right);
    if (!clearedOut || current().trailOut.type != T::FadeOut
        || current().trailOut.duration != originalOut || !committed(3, fadeOutLabel))
        return QStringLiteral("losing the left button did not roll back the live audio fade-out adjustment");

    timeline.undo();
    if (current().trailOut.type != T::None)
        return QStringLiteral("undo did not remove the committed audio fade-out");
    timeline.redo();
    if (current().trailOut.type != T::FadeOut || current().trailOut.duration != originalOut)
        return QStringLiteral("redo did not restore the committed audio fade-out");

    track.setPixelsPerSecond(80);
    press(left + QPoint(6, 0));
    move(right + QPoint(80, 0));
    const double available = current().effectiveDuration() - originalOut;
    const bool clampedIn = current().leadIn.type == T::FadeIn
        && qFuzzyCompare(current().leadIn.duration, available);
    timeline.setTrackLocked(TrackKind::Audio, 0, true);
    release(right);
    if (!clampedIn || current().leadIn.type != T::None || !committed(3, fadeOutLabel))
        return QStringLiteral("audio fade-in overlapped fade-out or failed to roll back on track lock");

    timeline.setTrackLocked(TrackKind::Audio, 0, false);
    clip.leadIn.type = T::CrossDissolve;
    track.setClips({clip});
    press(left + QPoint(6, 0));
    move(fadeIn);
    release(fadeIn);
    if (current().leadIn.type != T::CrossDissolve || current().leadIn.duration != clip.leadIn.duration
        || !committed(3, fadeOutLabel))
        return QStringLiteral("audio fade handle replaced a cross dissolve");

    clip.leadIn = {};
    clip.trailOut = {T::CrossDissolve, 1.0};
    track.setClips({clip});
    const QPoint pastRight = right + QPoint(80, 0);
    press(left + QPoint(6, 0));
    move(pastRight);
    release(pastRight);
    if (current().leadIn.type != T::FadeIn || current().leadIn.duration != 3.0
        || current().trailOut.type != T::CrossDissolve || current().trailOut.duration != 1.0
        || !committed(4, fadeInLabel))
        return QStringLiteral("audio fade-in did not clamp to 3.0s before the trailing cross dissolve");

    clip.trailOut = {T::FadeOut, -1.0};
    track.setClips({clip});
    press(left + QPoint(6, 0));
    move(pastRight);
    release(pastRight);
    if (current().leadIn.type != T::FadeIn || current().leadIn.duration != current().effectiveDuration()
        || current().trailOut.duration != -1.0 || !committed(5, fadeInLabel))
        return QStringLiteral("negative fade-out duration extended the available fade-in beyond the clip");

    clip.trailOut = {};
    clip.volumeEnvelope = {{0.0, audio::kMaxClipGain}, {clip.effectiveDuration(), audio::kMaxClipGain}};
    track.setClips({clip});
    track.clearClipSelection();
    // Both positions are inside the fade handle and keyframe hit radii.
    const QPoint keyframeHoverPositions[] = {left + QPoint(3, -3), right + QPoint(-3, -3)};
    for (const auto &pos : keyframeHoverPositions) {
        sendMouse(QEvent::MouseMove, pos, Qt::NoButton, Qt::NoButton);
        if (track.cursor().shape() != Qt::SizeHorCursor)
            return QStringLiteral("expected a fade cursor over the overlapping hit region with envelope editing off");
    }
    track.setSelectedClip(0);
    TimelineTrack::setEnvelopeEditMode(true);
    for (const auto &pos : keyframeHoverPositions) {
        sendMouse(QEvent::MouseMove, pos, Qt::NoButton, Qt::NoButton);
        if (track.cursor().shape() == Qt::SizeHorCursor)
            return QStringLiteral("envelope keyframe hover showed a horizontal resize cursor");
    }

    TimelineTrack::setEnvelopeEditMode(false);
    clip.volumeEnvelope.clear();
    clip.leadIn = {T::FadeIn, 0.5};
    track.setClips({clip});
    timeline.saveUndoState(QStringLiteral("Audio fade curve fixture"));

    const auto rightClickFade = [&](const QString &actionText, bool locked) {
        QString failure = QStringLiteral("right-click did not open the audio fade curve menu");
        QObject driver;
        QTimer::singleShot(0, &driver, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            const auto closeMenu = qScopeGuard([menu] { menu->close(); });
            if (menu->objectName() != QStringLiteral("AudioFadeCurveMenu"))
                return;

            QAction *chosen = nullptr;
            int curveCount = 0;
            int actionCount = 0;
            for (auto *action : menu->actions()) {
                if (action->isSeparator())
                    continue;
                ++actionCount;
                if (action->isEnabled() == locked) {
                    failure = QStringLiteral("audio fade action has incorrect lock state: %1").arg(action->text());
                    return;
                }
                if (action->isCheckable()) {
                    ++curveCount;
                    const bool isDefault = action->text() == QStringLiteral("イコールパワー (既定)");
                    if (action->isChecked() != isDefault) {
                        failure = QStringLiteral("audio fade menu did not check the default curve");
                        return;
                    }
                }
                if (action->text() == actionText)
                    chosen = action;
            }
            if (curveCount != 4 || actionCount != 5 || (!locked && !chosen)) {
                failure = QStringLiteral("audio fade curve menu has incorrect actions");
                return;
            }
            if (chosen)
                chosen->trigger();
            failure.clear();
        });
        const QPoint pos(track.clipStartX(0) + qRound(clip.leadIn.duration * track.pixelsPerSecond()), 6);
        sendMouse(QEvent::MouseButtonPress, pos, Qt::RightButton, Qt::RightButton);
        sendMouse(QEvent::MouseButtonRelease, pos, Qt::RightButton, Qt::NoButton);
        return failure;
    };

    if (const QString failure = rightClickFade(QStringLiteral("S字カーブ"), false); !failure.isEmpty())
        return failure;
    if (current().leadIn.easing != TransitionEasing::EaseInOut)
        return QStringLiteral("audio fade menu did not apply the S-curve");
    timeline.undo();
    if (current().leadIn.easing != TransitionEasing::Linear || current().leadIn.type != T::FadeIn
        || current().leadIn.duration != clip.leadIn.duration)
        return QStringLiteral("undo did not restore the original audio fade curve");

    timeline.setTrackLocked(TrackKind::Audio, 0, true);
    if (const QString failure = rightClickFade({}, true); !failure.isEmpty())
        return failure;
    timeline.setTrackLocked(TrackKind::Audio, 0, false);

    if (const QString failure = rightClickFade(QStringLiteral("フェードを削除"), false); !failure.isEmpty())
        return failure;
    if (current().leadIn.type != T::None || current().leadIn.duration != 0.0)
        return QStringLiteral("audio fade menu did not remove the fade");
    return {};
}

QString checkTimelineVisualBadgesAndWaveform()
{
    using T = TransitionType;
    ClipInfo clip{};
    clip.displayName = QStringLiteral("A<&B");
    clip.duration = clip.waveform.duration = 6;
    clip.inPoint = 1;
    clip.outPoint = 5;
    clip.waveform.peaks = {1.f, .125f, .75f, .25f, .5f, 1.f};
    if (waveformPeakForClipPixel(clip, 0, 4) != .125
        || waveformPeakForClipPixel(clip, 3, 4) != .5
        || waveformPeakForClipPixel(clip, 0, 1) != .75)
        return QStringLiteral("trimmed waveform peaks");
    clip.reversed = true;
    clip.volume = 2;
    if (waveformPeakForClipPixel(clip, 0, 4) != 1
        || waveformPeakForClipPixel(clip, 3, 4) != .25
        || waveformPeakForClipPixel(clip, 1, 2) != 1.5)
        return QStringLiteral("reversed waveform peaks with volume gain");

    VideoEffect fx;
    fx.type = VideoEffectType::Blur;
    fx.enabled = false;
    clip.effects.append(fx);
    clip.lutFilePath = QStringLiteral("fixture.cube");
    clip.clipEqEnabled = true;
    clip.leadIn.type = T::FadeIn;
    clip.trailOut.type = T::CrossDissolve;
    const auto badges = collectClipBadges(clip, true);
    if (badges.size() != 4 || !badges.first().muted
        || badges.first().label != VideoEffect::typeName(fx.type)
        || badges.at(1).category != BadgeCategory::Color
        || badges.last().category != BadgeCategory::Audio)
        return QStringLiteral("effect badge order, category or disabled state");

    const QFontMetrics fm(QApplication::font());
    if (transitionDisplayLabel(T::FadeIn, .5, 500, fm) != QStringLiteral("フェードイン 0.5s")
        || transitionDisplayLabel(T::FadeIn, .5, fm.horizontalAdvance("イン 0.5s"), fm) != "イン 0.5s"
        || transitionDisplayLabel(T::CrossDissolve, .5, fm.horizontalAdvance("X 0.5s"), fm) != "X 0.5s"
        || transitionDisplayLabel(T::FadeIn, .5, 1, fm) != "0.5s"
        || transitionBadgeColor(T::FadeIn) == transitionBadgeColor(T::CrossDissolve)
        || transitionBadgeColor(T::WipeLeft) != transitionBadgeColor(T::PushRight)
        || transitionBadgeColor(T::SlideUp) == transitionBadgeColor(T::Glitch))
        return QStringLiteral("transition label sizing or color grouping");
    const QString tip = formatClipRichTooltip(clip, true, true);
    const QString summary = formatSelectionSummary(clip, true);
    if (!tip.contains("A&lt;&amp;B") || !tip.contains("(無効)") || !tip.contains("オフライン")
        || !tip.contains("リバース") || !tip.contains("端をドラッグ") || !tip.contains("終了")
        || !summary.startsWith("選択: A<&B (00:04) | FX: ") || !summary.contains("LUT")
        || !summary.contains(" | Tr: 開始: フェードイン") || !summary.contains("クロスディゾルブ"))
        return QStringLiteral("rich tooltip or selection summary");

    TimelineTrack track;
    track.setIsAudioTrack(true);
    track.setRowHeight(72);
    track.setPixelsPerSecond(80);
    track.resize(340, 72);
    track.setClips({clip});
    const QImage processed = track.grab().toImage();
    ClipInfo plain{};
    plain.duration = 4;
    plain.volume = 1.0;
    plain.displayName = clip.displayName;
    track.setClips({plain});
    const QImage original = track.grab().toImage();
    if (processed.isNull() || original.isNull() || original == processed)
        return QStringLiteral("processed and plain clip images missing or identical");

    {
        const bool envelopeEditMode = TimelineTrack::envelopeEditMode();
        TimelineTrack::setEnvelopeEditMode(false);
        const auto restoreMode = qScopeGuard([envelopeEditMode] {
            TimelineTrack::setEnvelopeEditMode(envelopeEditMode);
        });
        QSignalSpy modified(&track, &TimelineTrack::modified);
        QSignalSpy completed(&track, &TimelineTrack::interactionCompleted);
        QSignalSpy clipMoved(&track, &TimelineTrack::linkedDragStarted);
        const int x = track.clipStartX(0) + 100;
        const auto sendMouse = [&](QEvent::Type type, const QPoint &pos, Qt::MouseButton button,
                                   Qt::MouseButtons buttons) {
            QMouseEvent event(type, pos, track.mapToGlobal(pos), button, buttons, Qt::NoModifier);
            QApplication::sendEvent(&track, &event);
        };
        constexpr int lineTopY = 6;
        constexpr int resizeHandleHeight = 6;
        constexpr int lineClearance = 4;
        const int zeroY = track.rowHeight() - resizeHandleHeight - lineClearance;
        const QPoint unity(x, (lineTopY + zeroY) / 2);
        const QPoint raised = unity - QPoint(0, 6);
        sendMouse(QEvent::MouseButtonPress, unity, Qt::LeftButton, Qt::LeftButton);
        sendMouse(QEvent::MouseMove, raised, Qt::NoButton, Qt::LeftButton);
        const double raisedGain = track.clips().at(0).volume;
        const bool committedDuringMove = !modified.isEmpty();
        sendMouse(QEvent::MouseButtonRelease, raised, Qt::LeftButton, Qt::NoButton);
        if (!(raisedGain > 1.0 && raisedGain <= 2.0) || committedDuringMove)
            return QStringLiteral("clip volume did not rise live before modification was committed");
        if (track.selectedClip() != 0 || !clipMoved.isEmpty()
            || modified.size() != 1 || completed.size() != 1
            || completed.first().first().toString() != QStringLiteral("Adjust clip volume"))
            return QStringLiteral("upward volume drag did not select and commit the gain change");

        const QPoint bottom(x, track.rowHeight() - 1);
        sendMouse(QEvent::MouseButtonPress, raised, Qt::LeftButton, Qt::LeftButton);
        sendMouse(QEvent::MouseMove, bottom, Qt::NoButton, Qt::LeftButton);
        sendMouse(QEvent::MouseButtonRelease, bottom, Qt::LeftButton, Qt::NoButton);
        const auto &quietClip = track.clips().at(0);
        if (quietClip.volume != 0.0
            || !quietClip.volumeEnvelope.isEmpty() || modified.size() != 2 || completed.size() != 2)
            return QStringLiteral("B1: downward volume drag did not commit zero gain");

        const QPoint zero(x, zeroY);
        const QPoint unmuted = zero - QPoint(0, 8);
        sendMouse(QEvent::MouseButtonPress, zero, Qt::LeftButton, Qt::LeftButton);
        sendMouse(QEvent::MouseMove, unmuted, Qt::NoButton, Qt::LeftButton);
        sendMouse(QEvent::MouseButtonRelease, unmuted, Qt::LeftButton, Qt::NoButton);
        if (track.clips().at(0).volume <= 0.0 || !clipMoved.isEmpty()
            || modified.size() != 3 || completed.size() != 3)
            return QStringLiteral("B1: could not grab the zero gain line and raise the volume");

        track.setClips({plain});
        modified.clear();
        completed.clear();
        const QPoint offsetPress = unity + QPoint(0, 3);
        const QPoint horizontal = offsetPress + QPoint(50, 0);
        sendMouse(QEvent::MouseButtonPress, offsetPress, Qt::LeftButton, Qt::LeftButton);
        sendMouse(QEvent::MouseMove, horizontal, Qt::NoButton, Qt::LeftButton);
        const double horizontalGain = track.clips().at(0).volume;
        sendMouse(QEvent::MouseButtonRelease, horizontal, Qt::LeftButton, Qt::NoButton);
        if (horizontalGain != 1.0 || track.clips().at(0).volume != 1.0 || !clipMoved.isEmpty()
            || !modified.isEmpty() || !completed.isEmpty())
            return QStringLiteral("B2: horizontal drag from a 3 px offset changed the clip");

        sendMouse(QEvent::MouseButtonPress, unity, Qt::LeftButton, Qt::LeftButton);
        sendMouse(QEvent::MouseMove, raised, Qt::NoButton, Qt::LeftButton);
        const double gainBeforeCancel = track.clips().at(0).volume;
        sendMouse(QEvent::MouseButtonPress, raised, Qt::RightButton, Qt::LeftButton | Qt::RightButton);
        const double gainAfterCancel = track.clips().at(0).volume;
        sendMouse(QEvent::MouseButtonRelease, raised, Qt::RightButton, Qt::LeftButton);
        sendMouse(QEvent::MouseButtonRelease, raised, Qt::LeftButton, Qt::NoButton);
        if (gainBeforeCancel <= 1.0 || gainAfterCancel != 1.0 || track.clips().at(0).volume != 1.0
            || !modified.isEmpty() || !completed.isEmpty())
            return QStringLiteral("B3: right click did not roll back the live volume adjustment");
    }

    if (const QString fadeFailure = checkAudioFadeHandles(); !fadeFailure.isEmpty())
        return fadeFailure;
    if (const QString menuFailure = checkEffectPillContextMenu(); !menuFailure.isEmpty())
        return menuFailure;
    if (const QString effectFailure = checkEffectPillReorderAndQuickAdd(); !effectFailure.isEmpty())
        return effectFailure;

    track.setClips({clip});
    for (double pps : {20., 5.}) {
        track.setPixelsPerSecond(pps);
        if (track.grab().isNull())
        return QStringLiteral("render failed at %1 pixels/sec").arg(pps);
    }
    // Restored clips can share one source. A missing neighbour must stay empty.
    QTemporaryDir dir;
    if (!dir.isValid()) return QStringLiteral("temporary waveform directory unavailable");
    plain.filePath = dir.filePath("audio.wav");
    plain.duration = 1;
    if (!libavcore::writePcm16AsWav(plain.filePath, QByteArray(32000, char(32)), 16000, 1))
        return QStringLiteral("WAV fixture creation failed");
    ClipInfo missing = plain;
    missing.filePath = dir.filePath("missing.wav");
    Timeline timeline;
    auto *audio = timeline.audioTracks().first();
    audio->setClips({missing, plain, plain});
    if (!QTest::qWaitFor([audio] {
        const auto &clips = audio->clips();
        return clips.size() == 3 && clips.at(0).waveform.isEmpty()
            && !clips.at(1).waveform.isEmpty() && !clips.at(2).waveform.isEmpty();
    }, 5000))
        return QStringLiteral("shared WAV did not populate both clips or missing file gained a waveform");
    return checkLinkedEffectBadgeClicks();
}

bool checkVideoPlayer()
{
    // A hidden player exposes its controls without initializing the GL widget.
    VideoPlayer player;
    const auto labels = player.findChildren<QLabel *>();
    const auto timecode = std::find_if(labels.cbegin(), labels.cend(), [](const QLabel *label) {
        return label->text() == QStringLiteral("00:00 / 00:00");
    });
    const auto buttons = player.findChildren<QPushButton *>();
    const auto play = std::find_if(buttons.cbegin(), buttons.cend(), [](const QPushButton *button) {
        return button->accessibleName() == QStringLiteral("再生");
    });

    return timecode != labels.cend() && QFontInfo((*timecode)->font()).fixedPitch()
        && play != buttons.cend() && (*play)->toolTip().contains(QStringLiteral("(Space)"));
}

bool canCreateOpenGlContext()
{
    QOpenGLContext context;
    QOffscreenSurface surface;
    surface.create();
    if (!context.create() || !surface.isValid() || !context.makeCurrent(&surface))
        return false;

    context.doneCurrent();
    return true;
}

QString checkFeatureGuidePages()
{
    FeatureGuideDialog dialog;
    const auto *tabs = dialog.findChild<QTabWidget *>("FeatureGuideTabs");
    if (dialog.objectName() != "FeatureGuideDialog" || !tabs || tabs->count() != 3)
        return QStringLiteral("expected a three-tab feature guide");
    const QStringList titles{"クイックスタート", "ツール・パネル一覧", "ワークスペース"};
    const QList<QStringList> terms{
        {"素材", "カット", "テキスト", "エフェクト", "書き出", "Ctrl+E"},
        {"左パネル", "左上", "左下", "素材", "エフェクトコントロール",
         "右パネル", "カラー", "オーディオ", "Ctrl+C"},
        {"編集", "エフェクト", "カラー", "オーディオ"}
    };
    for (int i = 0; i < tabs->count(); ++i) {
        const auto *page = qobject_cast<QTextBrowser *>(tabs->widget(i));
        if (!page || tabs->tabText(i) != titles[i])
            return QStringLiteral("missing guide page %1").arg(titles[i]);
        const QString text = page->toPlainText();
        for (const auto &term : terms[i]) {
            if (!text.contains(term))
                return QStringLiteral("%1 does not explain %2").arg(titles[i], term);
        }
    }
    return {};
}

QString checkBeginnerGuides(MainWindow &window, QSettings &preferences)
{
    const auto *guideButton = window.findChild<QPushButton *>(QStringLiteral("welcomeFeatureGuideButton"));
    if (!guideButton || !guideButton->isEnabled() || !guideButton->text().contains(QStringLiteral("機能ガイド")))
        return QStringLiteral("missing or disabled welcome feature guide button");

    auto *toolbar = window.findChild<QToolBar *>("MainToolBar");
    auto *popup = window.findChild<ToolGuidePopup *>("ToolGuidePopup", Qt::FindDirectChildrenOnly);
    if (!toolbar || !popup || popup->isWindow() || popup->focusPolicy() != Qt::NoFocus)
        return QStringLiteral("missing toolbar or non-focusing child overlay");
    auto *box = popup->findChild<QCheckBox *>("toolGuideDontShowCheck");
    auto *dismiss = popup->findChild<QToolButton *>();
    QAction *toggle = nullptr;
    QAction *help = nullptr;
    QAction *textTool = nullptr;
    QAction *workspace = nullptr;
    for (auto *action : window.menuBar()->findChildren<QAction *>()) {
        if (action->text() == "ツール切替ガイドを表示")
            toggle = action;
        if (action->text() == "機能ガイド / クイックスタート...")
            help = action;
    }
    if (!help || !help->toolTip().contains("基本手順"))
        return QStringLiteral("missing feature guide menu action or help text");
    for (auto *button : toolbar->findChildren<QToolButton *>()) {
        auto *action = button->defaultAction();
        if (!action || !button->parentWidget()->actions().contains(action))
            continue;
        const auto tip = button->property("toolbarShortTip").toString();
        if (!tip.startsWith("<b>") || tip.count("<br>") < 2)
            return QStringLiteral("missing rich toolbar tip for %1").arg(action->text());
        if (action->text() == "テキスト")
            textTool = action;
        if (action->data().toString() == "カラー")
            workspace = action;
    }
    if (!box || !dismiss || !toggle || !toggle->isChecked() || !textTool || !workspace)
        return QStringLiteral("missing guide controls or guides disabled by default");

    // G6 leaves the editing workspace selected. Use explicit visibility with the hidden parent.
    popup->hide();
    textTool->setChecked(true);
    if (popup->isHidden() || box->isChecked())
        return QStringLiteral("text tool did not show a fresh guide");
    dismiss->click();
    textTool->setChecked(false);
    if (!popup->isHidden() || !toggle->isChecked())
        return QStringLiteral("closing the guide should dismiss it once");
    workspace->trigger();
    if (popup->isHidden())
        return QStringLiteral("workspace did not show a guide");
    box->click();
    dismiss->click();
    if (!popup->isHidden() || toggle->isChecked() || preferences.value("showToolGuides", true).toBool())
        return QStringLiteral("guide opt-out was not saved");
    textTool->setChecked(true);
    workspace->trigger();
    if (!popup->isHidden())
        return QStringLiteral("a disabled guide appeared");
    toggle->trigger();
    workspace->trigger();
    if (popup->isHidden() || box->isChecked() || !preferences.value("showToolGuides", false).toBool())
        return QStringLiteral("View menu did not restore guides");
    return {};
}

QString checkMainWindow(MainWindow &window);

QString checkWindowGates(QString &guideFailure)
{
    // Match the native QSettings constructors used by MainWindow.
    const QString org = QStringLiteral("VSimpleEditor");
    const QString app = QStringLiteral("WindowState");
#ifdef Q_OS_WIN
    const auto keyPath = (QStringLiteral("Software\\VSimpleEditorUiUxSelftest-")
        + QUuid::createUuid().toString(QUuid::WithoutBraces)).toStdWString();
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, keyPath.c_str(), 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return QStringLiteral("could not create temporary workspace settings key");
    }
    const auto deleteSettings = qScopeGuard([&] {
        RegCloseKey(key);
        RegDeleteTreeW(HKEY_CURRENT_USER, keyPath.c_str());
    });
    const DWORD mark = 1;
    if (RegSetKeyValueW(key, L"Software\\VSimpleEditor\\WindowState", L"uiUxSelftest",
                        REG_DWORD, &mark, sizeof(mark)) != ERROR_SUCCESS
        || RegOverridePredefKey(HKEY_CURRENT_USER, key) != ERROR_SUCCESS) {
        return QStringLiteral("could not isolate workspace settings");
    }
    const auto restoreSettings = qScopeGuard([] {
        RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
    });
    QSettings settings(org, app);
    if (settings.value(QStringLiteral("uiUxSelftest")).toUInt() != mark)
        return QStringLiteral("could not use isolated workspace settings");
#else
    QTemporaryDir settingsDir;
    if (!settingsDir.isValid())
        return QStringLiteral("could not create temporary workspace settings directory");
    const QString previousPath = QFileInfo(QFileInfo(QSettings(org, app).fileName()).path()).path();
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, settingsDir.path());
    const auto restoreSettings = qScopeGuard([&] {
        QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, previousPath);
    });
    QSettings settings(org, app);
    if (!settings.fileName().startsWith(settingsDir.path() + QLatin1Char('/')))
        return QStringLiteral("could not isolate workspace settings");
#endif

    const QString dockName = QStringLiteral("EffectLibraryDock");
    const QString windowStateKey = QStringLiteral("windowState");
    const QString layoutVersionKey = QStringLiteral("dockLayoutVersion");
    const QString workspaceVersionKey = QStringLiteral("workspaceLayoutVersion");
    const QString workspacesKey = QStringLiteral("workspaces");
    const QStringList hiddenDockNames{QStringLiteral("markerPanelDock"), QStringLiteral("SourceMonitorDock")};
    const auto clearDockFixture = qScopeGuard([&] {
        settings.remove(windowStateKey);
        settings.remove(layoutVersionKey);
        settings.remove(workspaceVersionKey);
        settings.remove(workspacesKey);
        settings.sync();
    });
    QByteArray rightDockState;
    {
        QMainWindow fixture;
        for (const auto &name : QStringList{dockName} + hiddenDockNames) {
            auto *dock = new QDockWidget(&fixture);
            dock->setObjectName(name);
            fixture.addDockWidget(Qt::RightDockWidgetArea, dock);
            dock->show();
        }
        rightDockState = fixture.saveState();
    }
    settings.setValue(windowStateKey, rightDockState);
    settings.remove(layoutVersionKey);
    settings.remove(workspaceVersionKey);
    settings.setValue(workspacesKey, QString());
    settings.sync();
    if (settings.status() != QSettings::NoError)
        return QStringLiteral("could not initialize workspace settings");

    QSettings preferences(org, QStringLiteral("Preferences"));
    preferences.setValue(QStringLiteral("showMenuHints"), true);
    preferences.sync();
    if (preferences.status() != QSettings::NoError)
        return QStringLiteral("could not enable menu hints for the selftest");

    const QString guideKey = QStringLiteral("showToolGuides");
    const bool hadKey = preferences.contains(guideKey);
    const QVariant saved = preferences.value(guideKey);
    const auto restoreGuides = qScopeGuard([&] {
        if (hadKey)
            preferences.setValue(guideKey, saved);
        else
            preferences.remove(guideKey);
        preferences.sync();
    });
    preferences.remove(guideKey);

    const auto checkMigratedDocks = [&](MainWindow &window) -> QString {
        auto *mediaPool = window.findChild<QDockWidget *>(QStringLiteral("MediaPoolDock"));
        auto *effectLibrary = window.findChild<QDockWidget *>(dockName);
        auto *effectControls = window.findChild<QDockWidget *>(QStringLiteral("EffectControlsDock"));
        for (auto *dock : {mediaPool, effectLibrary, effectControls}) {
            if (!dock)
                return QStringLiteral("expected all three editing docks");
            if (dock->isHidden() || window.dockWidgetArea(dock) != Qt::LeftDockWidgetArea)
                return QStringLiteral("expected %1 to be open on the left").arg(dock->objectName());
        }
        const auto topTabs = window.tabifiedDockWidgets(mediaPool);
        if (!topTabs.contains(effectLibrary) || topTabs.contains(effectControls))
            return QStringLiteral("expected Media Pool and Effect Library tabified above Effect Controls");
        for (auto *dock : window.findChildren<QDockWidget *>(QString(), Qt::FindDirectChildrenOnly)) {
            if (window.dockWidgetArea(dock) == Qt::RightDockWidgetArea && !dock->isHidden())
                return QStringLiteral("expected right dock %1 to be hidden").arg(dock->objectName());
        }
        for (const auto &name : hiddenDockNames + QStringList{QStringLiteral("HistoryDockWidget")}) {
            auto *dock = window.findChild<QDockWidget *>(name);
            if (!dock || !dock->isHidden())
                return QStringLiteral("expected %1 to be hidden").arg(name);
        }
        return {};
    };

    QString failure;
    {
        MainWindow window;
        const QString migrationFailure = checkMigratedDocks(window);
        failure = checkMainWindow(window);
        guideFailure = checkBeginnerGuides(window, preferences);
        if (!migrationFailure.isEmpty())
            return QStringLiteral("unversioned windowState migration: %1").arg(migrationFailure);
    }
    if (!failure.isEmpty())
        return failure;

    if (settings.value(workspaceVersionKey).toInt() != 3 || settings.contains(layoutVersionKey))
        return QStringLiteral("empty workspace migration did not independently version workspaces");

    settings.setValue(layoutVersionKey, 2);
    settings.sync();
    if (settings.status() != QSettings::NoError)
        return QStringLiteral("could not set version 2 on the dock layout fixture");

    {
        MainWindow migratedWindow;
        const QString migrationFailure = checkMigratedDocks(migratedWindow);
        if (!migrationFailure.isEmpty())
            return QStringLiteral("version 2 windowState migration: %1").arg(migrationFailure);
    }

    settings.setValue(layoutVersionKey, 3);
    settings.sync();
    if (settings.status() != QSettings::NoError)
        return QStringLiteral("could not version the dock layout fixture");

    {
        MainWindow restoredWindow;
        auto *dock = restoredWindow.findChild<QDockWidget *>(dockName);
        if (!dock || restoredWindow.dockWidgetArea(dock) != Qt::RightDockWidgetArea)
            return QStringLiteral("version 3 windowState did not restore EffectLibraryDock to the right");
    }

    const QString editPreset = QStringLiteral("編集");
    const QString colorPreset = QStringLiteral("カラー");
    {
        const QString customName = QStringLiteral("カスタム配置");
        const QStringList presetNames{editPreset, QStringLiteral("エフェクト"), colorPreset,
                                      QStringLiteral("オーディオ")};
        QMainWindow geometryFixture;
        const QByteArray customGeometry = geometryFixture.saveGeometry();
        workspace::WorkspaceManager workspaces;
        for (const auto &name : presetNames)
            workspaces.addOrUpdate(name, rightDockState, {});
        workspaces.addOrUpdate(customName, rightDockState, customGeometry);
        workspaces.setCurrent(colorPreset);
        settings.setValue(workspaceVersionKey, 2);
        settings.setValue(workspacesKey,
            QString::fromUtf8(QJsonDocument(workspaces.toJson()).toJson(QJsonDocument::Compact)));
        settings.sync();
        if (settings.status() != QSettings::NoError)
            return QStringLiteral("could not save the version 2 workspace fixture");

        MainWindow migratedWindow;
        auto *scopes = migratedWindow.findChild<QDockWidget *>(QStringLiteral("LumetriScopesDock"));
        auto *grading = migratedWindow.findChild<QDockWidget *>(QStringLiteral("ColorGradingPanel"));
        for (auto *dock : {scopes, grading}) {
            if (!dock || dock->isHidden() || migratedWindow.dockWidgetArea(dock) != Qt::RightDockWidgetArea)
                return QStringLiteral("version 2 migration did not apply the selected color preset");
        }

        settings.sync();
        const auto savedWorkspaces = QJsonDocument::fromJson(settings.value(workspacesKey).toString().toUtf8());
        workspaces.fromJson(savedWorkspaces.object());
        if (settings.status() != QSettings::NoError || settings.value(workspaceVersionKey).toInt() != 3
            || workspaces.currentName() != colorPreset) {
            return QStringLiteral("version 2 migration did not save version 3 and keep the selected preset");
        }
        for (const auto &name : presetNames) {
            const auto *preset = workspaces.get(name);
            if (!preset || !preset->windowState.isEmpty())
                return QStringLiteral("version 2 migration did not clear the stale layout for %1").arg(name);
        }
        const auto *custom = workspaces.get(customName);
        if (!custom || custom->windowState != rightDockState || custom->geometry != customGeometry)
            return QStringLiteral("version 2 migration changed the custom workspace");
    }

    {
        // Restart with the versioned, empty color preset saved by the migration above.
        MainWindow restartedWindow;
        auto *grading = restartedWindow.findChild<ColorGradingPanel *>(QStringLiteral("ColorGradingPanel"));
        if (!grading || grading->isHidden() || restartedWindow.dockWidgetArea(grading) != Qt::RightDockWidgetArea)
            return QStringLiteral("restarting with the empty color preset did not show Color Grading");
    }

    {
        workspace::WorkspaceManager workspaces;
        workspaces.ensureDefaults();
        workspaces.addOrUpdate(colorPreset, rightDockState, QByteArray());
        workspaces.setCurrent(colorPreset);
        settings.remove(layoutVersionKey);
        settings.remove(workspaceVersionKey);
        settings.setValue(workspacesKey,
            QString::fromUtf8(QJsonDocument(workspaces.toJson()).toJson(QJsonDocument::Compact)));
        settings.sync();
        if (settings.status() != QSettings::NoError)
            return QStringLiteral("could not save the legacy color workspace fixture");

        MainWindow migratedWindow;
        const QString migrationFailure = checkMigratedDocks(migratedWindow);
        if (!migrationFailure.isEmpty())
            return QStringLiteral("legacy color workspace migration: %1").arg(migrationFailure);

        settings.sync();
        const auto savedWorkspaces = QJsonDocument::fromJson(settings.value(workspacesKey).toString().toUtf8());
        workspaces.fromJson(savedWorkspaces.object());
        if (settings.status() != QSettings::NoError || workspaces.currentName() != editPreset)
            return QStringLiteral("legacy color workspace migration did not save editing as current");
    }

    workspace::WorkspaceManager workspaces;
    workspaces.addOrUpdate(editPreset, rightDockState, QByteArray());
    workspaces.setCurrent(editPreset);
    settings.remove(windowStateKey);
    settings.remove(layoutVersionKey);
    settings.remove(workspaceVersionKey);
    settings.setValue(workspacesKey,
        QString::fromUtf8(QJsonDocument(workspaces.toJson()).toJson(QJsonDocument::Compact)));
    settings.sync();
    if (settings.status() != QSettings::NoError)
        return QStringLiteral("could not save the legacy workspace fixture");

    {
        MainWindow migratedWindow;
        auto *dock = migratedWindow.findChild<QDockWidget *>(dockName);
        if (!dock || dock->isHidden() || migratedWindow.dockWidgetArea(dock) != Qt::LeftDockWidgetArea)
            return QStringLiteral("legacy workspace did not apply the default editing dock layout");

        settings.sync();
        const auto savedWorkspaces = QJsonDocument::fromJson(settings.value(workspacesKey).toString().toUtf8());
        workspaces.fromJson(savedWorkspaces.object());
        const auto *savedPreset = workspaces.get(editPreset);
        if (settings.status() != QSettings::NoError || !savedPreset || !savedPreset->windowState.isEmpty())
            return QStringLiteral("legacy editing workspace windowState was not cleared in settings");
        if (settings.value(workspaceVersionKey).toInt() != 3 || settings.contains(layoutVersionKey))
            return QStringLiteral("legacy workspace migration did not independently version workspaces");

        migratedWindow.addDockWidget(Qt::RightDockWidgetArea, dock);
        QAction *saveAction = nullptr;
        for (auto *action : migratedWindow.menuBar()->findChildren<QAction *>()) {
            if (action->text() == QStringLiteral("現在のレイアウトを保存...")) {
                saveAction = action;
                break;
            }
        }
        if (!saveAction)
            return QStringLiteral("save workspace action is missing");

        QTimer acceptSave;
        QObject::connect(&acceptSave, &QTimer::timeout, &migratedWindow, [&] {
            if (auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
                acceptSave.stop();
                dialog->setTextValue(editPreset);
                dialog->accept();
            }
        });
        acceptSave.start(10);
        saveAction->trigger();
        // Destroy directly so closeEvent cannot save the top-level dock layout.
    }

    settings.sync();
    if (settings.status() != QSettings::NoError || settings.value(workspaceVersionKey).toInt() != 3
        || settings.contains(layoutVersionKey) || settings.contains(windowStateKey))
        return QStringLiteral("saving the editing workspace did not keep layout versions independent");

    MainWindow restartedWindow;
    auto *dock = restartedWindow.findChild<QDockWidget *>(dockName);
    if (!dock || restartedWindow.dockWidgetArea(dock) != Qt::RightDockWidgetArea)
        return QStringLiteral("editing workspace saved after migration was lost without closeEvent");
    const auto *grading = restartedWindow.findChild<ColorGradingPanel *>(QStringLiteral("ColorGradingPanel"));
    if (!grading || !grading->isHidden())
        return QStringLiteral("restarting in the editing workspace opened Color Grading");
    return {};
}

QString checkMainWindow(MainWindow &window)
{
    const auto *toolbar = window.findChild<QToolBar *>(QStringLiteral("MainToolBar"));
    if (!toolbar)
        return QStringLiteral("MainToolBar is missing");

    QMenu *editMenu = nullptr;
    for (const auto *action : window.menuBar()->actions()) {
        if (action->text() == QStringLiteral("編集(&E)"))
            editMenu = action->menu();
    }
    if (!editMenu)
        return QStringLiteral("Edit menu is missing");

    const QString pasteLabel = QStringLiteral("クリップを貼り付け(&P)");
    const QAction *pasteAction = nullptr;
    const QStringList editLabels{
        QStringLiteral("元に戻す(&U)"), QStringLiteral("やり直す(&R)"),
        QStringLiteral("クリップを削除(&D)"), QStringLiteral("クリップをコピー(&C)"),
        pasteLabel};
    for (const auto &label : editLabels) {
        const auto actions = editMenu->actions();
        const auto match = std::find_if(actions.cbegin(), actions.cend(), [&label](const QAction *action) {
            return action->text() == label;
        });
        if (match == actions.cend() || !toolbar->actions().contains(*match))
            return QStringLiteral("menu and toolbar do not share action %1").arg(label);
        if (label == pasteLabel)
            pasteAction = *match;
        if (label == editLabels.first()
            && !(*match)->toolTip().startsWith(QStringLiteral("直前の操作を取り消します"))) {
            return QStringLiteral("Undo menu tooltip at startup is incorrect: %1").arg((*match)->toolTip());
        }
    }

    const auto *workspaceBar = toolbar->findChild<QToolBar *>(QString(), Qt::FindDirectChildrenOnly);
    if (!workspaceBar || workspaceBar->windowTitle() != QStringLiteral("ワークスペース"))
        return QStringLiteral("workspace switcher is missing");
    const auto workspaceActions = workspaceBar->actions();
    if (std::none_of(workspaceActions.cbegin(), workspaceActions.cend(), [](const QAction *action) {
            return action->text() == QStringLiteral("編集") && action->isChecked();
        })) {
        return QStringLiteral("editing workspace is not selected at startup");
    }

    struct WorkspacePreset {
        QString name;
        QStringList leftTopTabs;
        QStringList leftBottomTabs;
        QStringList rightTopTabs;
        QStringList rightBottomTabs;
        QString bottomDock;
    };
    const WorkspacePreset presets[]{
        {QStringLiteral("カラー"),
         {QStringLiteral("stillGalleryDock")}, {QStringLiteral("EffectControlsDock")},
         {QStringLiteral("LumetriScopesDock")}, {QStringLiteral("ColorGradingPanel")}, {}},
        {QStringLiteral("オーディオ"),
         {QStringLiteral("MediaPoolDock")}, {QStringLiteral("EffectControlsDock")},
         {QStringLiteral("LoudnessPanelDock"), QStringLiteral("spectrumAnalyzerDock"), QStringLiteral("AudioMetersDock")},
         {QStringLiteral("AudioBusPanel")},
         QStringLiteral("AudioMixerDock")},
        {QStringLiteral("エフェクト"),
         {QStringLiteral("EffectLibraryDock"), QStringLiteral("MediaPoolDock")},
         {QStringLiteral("EffectControlsDock")},
         {}, {}, {}},
        {QStringLiteral("編集"),
         {QStringLiteral("MediaPoolDock"), QStringLiteral("EffectLibraryDock")},
         {QStringLiteral("EffectControlsDock")},
         {}, {}, {}}
    };
    const auto docks = window.findChildren<QDockWidget *>(QString(), Qt::FindDirectChildrenOnly);
    const bool wasAnimated = window.isAnimated();
    const auto restoreWindow = qScopeGuard([&window, wasAnimated] {
        window.hide();
        window.setAnimated(wasAnimated);
    });
    // Measure the docks in a visible layout with animations disabled.
    window.setAnimated(false);
    window.show();
    QCoreApplication::processEvents();
    for (const auto &preset : presets) {
        const auto actions = workspaceBar->actions();
        const auto match = std::find_if(actions.cbegin(), actions.cend(), [&preset](const QAction *action) {
            return action->text() == preset.name;
        });
        if (match == actions.cend())
            return QStringLiteral("workspace action is missing for %1").arg(preset.name);
        auto *button = qobject_cast<QToolButton *>(workspaceBar->widgetForAction(*match));
        if (!button)
            return QStringLiteral("workspace button is missing for %1").arg(preset.name);

        button->click();
        // Exercise Qt's deferred dock animation cleanup before the next layout request.
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        bool workspaceChecked = false;
        for (const auto *action : workspaceBar->actions()) {
            const bool expected = action->text() == preset.name;
            if (action->isChecked() != expected)
                return QStringLiteral("incorrect workspace selection for %1").arg(preset.name);
            workspaceChecked |= expected;
        }
        if (!workspaceChecked)
            return QStringLiteral("workspace selection is missing for %1").arg(preset.name);

        int openDocks = 0;
        for (auto *dock : docks) {
            const QString name = dock->objectName();
            Qt::DockWidgetArea expected = Qt::NoDockWidgetArea;
            if (preset.leftTopTabs.contains(name) || preset.leftBottomTabs.contains(name))
                expected = Qt::LeftDockWidgetArea;
            else if (preset.rightTopTabs.contains(name) || preset.rightBottomTabs.contains(name))
                expected = Qt::RightDockWidgetArea;
            else if (!preset.bottomDock.isEmpty() && name == preset.bottomDock)
                expected = Qt::BottomDockWidgetArea;

            // Inactive dock tabs are still explicitly open.
            if (dock->isHidden() != (expected == Qt::NoDockWidgetArea)
                || (expected != Qt::NoDockWidgetArea
                    && (dock->isFloating() || window.dockWidgetArea(dock) != expected))) {
                return QStringLiteral("%1 has incorrect dock state for %2").arg(preset.name, name);
            }
            if (!dock->isHidden())
                ++openDocks;
        }
        if (openDocks != preset.leftTopTabs.size() + preset.leftBottomTabs.size()
                            + preset.rightTopTabs.size() + preset.rightBottomTabs.size()
                            + !preset.bottomDock.isEmpty())
            return QStringLiteral("expected docks are missing for %1").arg(preset.name);

        const auto checkSplit = [&window, &preset](const QStringList &topNames,
                                                   const QString &bottomName) -> QString {
            if (topNames.isEmpty())
                return QStringLiteral("%1 has no upper dock specified for %2").arg(preset.name, bottomName);
            auto *topFirst = window.findChild<QDockWidget *>(topNames.first(), Qt::FindDirectChildrenOnly);
            auto *bottom = window.findChild<QDockWidget *>(bottomName, Qt::FindDirectChildrenOnly);
            if (!topFirst || !bottom)
                return QStringLiteral("%1 is missing split dock %2")
                    .arg(preset.name, topFirst ? bottomName : topNames.first());
            const auto topTabs = window.tabifiedDockWidgets(topFirst);
            if (topTabs.contains(bottom))
                return QStringLiteral("%1 has %2 tabified with the upper docks").arg(preset.name, bottomName);
            for (const auto &name : topNames) {
                auto *top = window.findChild<QDockWidget *>(name, Qt::FindDirectChildrenOnly);
                if (!top)
                    return QStringLiteral("%1 is missing upper dock %2").arg(preset.name, name);
                if (top != topFirst && !topTabs.contains(top))
                    return QStringLiteral("%1 has an ungrouped dock %2").arg(preset.name, name);
                // Qt moves inactive tabs out of view, so check each dock while it is active.
                top->raise();
                QCoreApplication::processEvents();
                if (top->y() < 0 || top->y() >= bottom->y())
                    return QStringLiteral("%1 does not place %2 above %3").arg(preset.name, name, bottomName);
            }
            topFirst->raise();
            return {};
        };
        const QString leftFailure = checkSplit(preset.leftTopTabs, preset.leftBottomTabs.first());
        if (!leftFailure.isEmpty())
            return leftFailure;
        if (!preset.rightTopTabs.isEmpty()) {
            const QString rightFailure = checkSplit(preset.rightTopTabs, preset.rightBottomTabs.first());
            if (!rightFailure.isEmpty())
                return rightFailure;
        }
    }

    auto *mediaPool = window.findChild<QDockWidget *>(QStringLiteral("MediaPoolDock"));
    auto *effectLibrary = window.findChild<QDockWidget *>(QStringLiteral("EffectLibraryDock"));
    if (!mediaPool || !effectLibrary)
        return QStringLiteral("missing editing tabs for the dock visibility check");
    effectLibrary->raise();
    QCoreApplication::processEvents();
    const bool mediaPoolOpen = !mediaPool->isHidden();
    window.hide();
    if (!mediaPoolOpen)
        return QStringLiteral("activating the Effect Library tab closed the Media Pool dock");

    {
        auto *history = window.findChild<QDockWidget *>(QStringLiteral("HistoryDockWidget"));
        auto *audioMeters = window.findChild<QDockWidget *>(QStringLiteral("AudioMetersDock"));
        if (!history || !audioMeters)
            return QStringLiteral("missing docks for the manual tabification check");

        const auto hideDocks = qScopeGuard([&window, history, audioMeters] {
            history->hide();
            audioMeters->hide();
            window.hide();
        });
        history->show();
        audioMeters->show();
        window.tabifyDockWidget(history, audioMeters);
        if (!window.tabifiedDockWidgets(history).contains(audioMeters))
            return QStringLiteral("could not tabify History and Audio Meters");

        window.show();
        QCoreApplication::processEvents();
        for (auto *dock : {history, audioMeters}) {
            dock->raise();
            QCoreApplication::processEvents();
            if (history->isHidden() || audioMeters->isHidden())
                return QStringLiteral("raising %1 closed a manually tabified dock").arg(dock->objectName());
        }
    }

    // The timeline context menu bypasses MainWindow's Copy action.
    auto *timeline = window.findChild<Timeline *>();
    if (!timeline || timeline->videoTracks().isEmpty() || !pasteAction)
        return QStringLiteral("missing timeline or shared Paste action");
    auto *track = timeline->videoTracks().first();
    if (track->clipCount() != 0 || timeline->hasClipboard())
        return QStringLiteral("expected an empty video track and clipboard");
    const auto clearFixture = qScopeGuard([timeline, track] {
        timeline->clearSelection();
        track->setClips({});
    });
    ClipInfo clip;
    clip.displayName = QStringLiteral("Copy fixture");
    clip.duration = clip.outPoint = 1.0;
    track->setClips({clip});
    if (!timeline->selectClipByIndex(false, 0, 0, nullptr))
        return QStringLiteral("could not select the copy fixture");
    if (pasteAction->isEnabled())
        return QStringLiteral("Paste enabled before copying");
    timeline->copySelectedClip();
    if (!pasteAction->isEnabled())
        return QStringLiteral("shared Paste action still disabled after timeline copy");
    return {};
}

QString checkCheckboxIndicators()
{
    const QPixmap checkmark(QStringLiteral(":/icons/check.svg"));
    if (checkmark.isNull())
        return QStringLiteral("could not load :/icons/check.svg as a pixmap");

    const QRegularExpression checkedImage(QStringLiteral(
        R"(QCheckBox::indicator:checked\s*\{(?:[^{};]*;)*\s*image\s*:\s*url\(\s*:/icons/check\.svg\s*\)\s*;)"));
    for (const auto &theme : ThemeManager::instance().availableThemes()) {
        if (!checkedImage.match(theme.stylesheet).hasMatch())
            return QStringLiteral("%1 is missing the checked indicator image rule").arg(theme.name);

        QCheckBox box;
        box.setStyleSheet(theme.stylesheet);
        box.ensurePolished();
        box.adjustSize();

        QStyleOptionButton option;
        option.initFrom(&box);
        const QRect interior = box.style()->subElementRect(QStyle::SE_CheckBoxIndicator, &option, &box)
                                   .adjusted(2, 2, -2, -2);
        if (interior.isEmpty() || !box.rect().contains(interior))
            return QStringLiteral("%1 has an invalid indicator area").arg(theme.name);

        const QImage unchecked = box.grab(interior).toImage();
        box.setChecked(true);
        const QImage checked = box.grab(interior).toImage();
        if (unchecked.isNull() || checked.isNull() || unchecked == checked)
            return QStringLiteral("%1 does not draw distinct checked and unchecked indicators").arg(theme.name);

        // Sample inside the border and allow for antialiasing at fractional scale factors.
        bool hasWhite = false;
        for (int y = 0; y < checked.height() && !hasWhite; ++y) {
            for (int x = 0; x < checked.width(); ++x) {
                const QColor pixel = checked.pixelColor(x, y);
                if (pixel.alpha() == 255 && pixel.red() >= 245 && pixel.green() >= 245 && pixel.blue() >= 245) {
                    hasWhite = true;
                    break;
                }
            }
        }
        if (!hasWhite)
            return QStringLiteral("%1 checked indicator has no white checkmark pixels").arg(theme.name);
    }
    return {};
}

} // namespace

int runUiUxSelftest()
{
    if (!qobject_cast<QApplication *>(QCoreApplication::instance())) {
        qCritical() << "[ui-ux] QApplication is required";
        return 1;
    }

    int passed = 0;
    int failed = 0;
    int skipped = 0;
    const auto check = [&](int gate, const char *description, bool ok) {
        if (ok) {
            ++passed;
            qInfo().noquote() << QStringLiteral("[ui-ux] PASS G%1 %2").arg(gate).arg(description);
        } else {
            ++failed;
            qCritical().noquote() << QStringLiteral("[ui-ux] FAIL G%1 %2").arg(gate).arg(description);
        }
    };

    check(1, "color-grading tabs, scroll areas and bottom reset", checkColorGrading());
    check(2, "vertical effect-library splitter with grid and inspector", checkEffectLibrary());
    check(3, "effect-controls title, clip header and collapsed layer style", checkEffectControls());
    check(4, "timeline zoom controls, selection summary and bidirectional zoom", checkTimeline());
    check(5, "monospaced player timecode and Space tooltip", checkVideoPlayer());

    const bool hasGl = canCreateOpenGlContext();
    QString guideFailure = QStringLiteral("could not initialize isolated MainWindow");
    if (hasGl) {
        const QString failure = checkWindowGates(guideFailure);
        if (!failure.isEmpty())
            qCritical().noquote() << "[ui-ux] G6" << failure;
        check(6, "shared edit actions, Undo menu tooltip, split workspace layouts, dock tabs and layout migrations",
              failure.isEmpty());
    } else {
        ++skipped;
        qInfo() << "[ui-ux] SKIP G6 no usable OpenGL context for MainWindow";
    }

    const QString failure = checkCheckboxIndicators();
    if (!failure.isEmpty())
        qCritical().noquote() << "[ui-ux] G7" << failure;
    check(7, "white checkmark renders on checked checkboxes in all four themes", failure.isEmpty());

    const QString pageFailure = checkFeatureGuidePages();
    if (!pageFailure.isEmpty())
        guideFailure = pageFailure;
    if (!hasGl && pageFailure.isEmpty()) {
        ++skipped;
        qInfo() << "[ui-ux] SKIP G8 guide pages passed, no OpenGL context for MainWindow";
    } else {
        if (!guideFailure.isEmpty())
            qCritical().noquote() << "[ui-ux] G8" << guideFailure;
        check(8, "feature guide pages, tool and workspace guides, preferences and rich tips", guideFailure.isEmpty());
    }

    const QString badgeFailure = checkTimelineVisualBadgesAndWaveform();
    if (!badgeFailure.isEmpty())
        qCritical().noquote() << "[ui-ux] G9" << badgeFailure;
    check(9, "timeline badges, effect pill menu, transitions, waveform, clip volume and audio fades",
          badgeFailure.isEmpty());

    qInfo().noquote() << QStringLiteral("[ui-ux] summary: %1 PASS, %2 FAIL, %3 SKIP")
                            .arg(passed).arg(failed).arg(skipped);
    selftests::reportTally(passed, failed, skipped);
    return failed == 0 ? 0 : 1;
}
