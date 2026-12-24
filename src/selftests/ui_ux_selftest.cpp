#include "SelftestRegistry.h"

#include "../ColorGradingPanel.h"
#include "../CredentialDialog.h"
#include "../EffectControlsPanel.h"
#include "../EffectLibraryPanel.h"
#include "../MainWindow.h"
#include "../Timeline.h"
#include "../VideoPlayer.h"

#include <algorithm>
#include <cmath>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QDebug>
#include <QFileInfo>
#include <QFontInfo>
#include <QGroupBox>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QSettings>
#include <QSignalSpy>
#include <QSlider>
#include <QSplitter>
#include <QStringList>
#include <QTabWidget>
#include <QTemporaryDir>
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

QString checkMainWindow()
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

    settings.setValue(QStringLiteral("workspaces"), QString());
    settings.sync();
    if (settings.status() != QSettings::NoError)
        return QStringLiteral("could not initialize workspace settings");

    QSettings preferences(org, QStringLiteral("Preferences"));
    preferences.setValue(QStringLiteral("showMenuHints"), true);
    preferences.sync();
    if (preferences.status() != QSettings::NoError)
        return QStringLiteral("could not enable menu hints for the selftest");

    MainWindow window;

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

    struct WorkspacePreset {
        QString name;
        QStringList rightTabs;
        QString leftDock;
        QString bottomDock;
    };
    const WorkspacePreset presets[]{
        {QStringLiteral("カラー"), {QStringLiteral("ColorGradingPanel"),
                                    QStringLiteral("LumetriScopesDock"), QStringLiteral("stillGalleryDock")},
         {}, {}},
        {QStringLiteral("オーディオ"), {QStringLiteral("AudioBusPanel"),
                                       QStringLiteral("LoudnessPanelDock"), QStringLiteral("spectrumAnalyzerDock")},
         {}, QStringLiteral("AudioMixerDock")},
        {QStringLiteral("エフェクト"), {QStringLiteral("EffectControlsDock"), QStringLiteral("EffectLibraryDock")},
         {}, {}},
        {QStringLiteral("編集"), {}, QStringLiteral("MediaPoolDock"), {}}
    };
    const auto docks = window.findChildren<QDockWidget *>(QString(), Qt::FindDirectChildrenOnly);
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
        bool workspaceChecked = false;
        for (const auto *action : workspaceBar->actions()) {
            const bool expected = action->text() == preset.name;
            if (action->isChecked() != expected)
                return QStringLiteral("incorrect workspace selection for %1").arg(preset.name);
            workspaceChecked |= expected;
        }
        if (!workspaceChecked)
            return QStringLiteral("workspace selection is missing for %1").arg(preset.name);

        QList<QDockWidget *> rightDocks;
        int openDocks = 0;
        for (auto *dock : docks) {
            const QString name = dock->objectName();
            Qt::DockWidgetArea expected = Qt::NoDockWidgetArea;
            if (preset.rightTabs.contains(name)) {
                expected = Qt::RightDockWidgetArea;
                rightDocks.append(dock);
            } else if (!preset.leftDock.isEmpty() && name == preset.leftDock) {
                expected = Qt::LeftDockWidgetArea;
            } else if (!preset.bottomDock.isEmpty() && name == preset.bottomDock) {
                expected = Qt::BottomDockWidgetArea;
            }

            // Explicit visibility works with a hidden window and inactive dock tabs.
            if (dock->isHidden() != (expected == Qt::NoDockWidgetArea)
                || (expected != Qt::NoDockWidgetArea
                    && (dock->isFloating() || window.dockWidgetArea(dock) != expected))) {
                return QStringLiteral("%1 has incorrect dock state for %2").arg(preset.name, name);
            }
            if (!dock->isHidden())
                ++openDocks;
        }
        if (openDocks != preset.rightTabs.size() + !preset.leftDock.isEmpty() + !preset.bottomDock.isEmpty())
            return QStringLiteral("expected docks are missing for %1").arg(preset.name);
        if (!rightDocks.isEmpty()) {
            const auto tabs = window.tabifiedDockWidgets(rightDocks.first());
            for (auto *dock : rightDocks.sliced(1)) {
                if (!tabs.contains(dock))
                    return QStringLiteral("%1 has an ungrouped dock %2").arg(preset.name, dock->objectName());
            }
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

    if (canCreateOpenGlContext()) {
        const QString failure = checkMainWindow();
        if (!failure.isEmpty())
            qCritical().noquote() << "[ui-ux] G6" << failure;
        check(6, "shared edit actions, Undo menu tooltip and default workspace layouts", failure.isEmpty());
    } else {
        ++skipped;
        qInfo() << "[ui-ux] SKIP G6 no usable OpenGL context for MainWindow";
    }

    qInfo().noquote() << QStringLiteral("[ui-ux] summary: %1 PASS, %2 FAIL, %3 SKIP")
                            .arg(passed).arg(failed).arg(skipped);
    selftests::reportTally(passed, failed, skipped);
    return failed == 0 ? 0 : 1;
}
