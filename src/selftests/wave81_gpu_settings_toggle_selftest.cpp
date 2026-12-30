#include "SelftestRegistry.h"
#include "../ColorManagementDialog.h"
#include "../MainWindow.h"
#include "../ShortcutManager.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"
#include "../VideoPlayer.h"
#include "../gpucomposite_flag.h"
#include "../libavcore/Encode.h"
#include "../playback/GpuLayerCompositor.h"
#include "../playback/HdrCompositeMath.h"
#include "../playback/hdr16live_settings.h"
#include "../playback/hdrexport16_flag.h"
#include "../playback/hdrmatte16_flag.h"
#include "../playback/hdroverlay_flag.h"
#include "../gpu/GpuShaderPipeline.h"

#include <QAction>
#include <QCheckBox>
#include <QDebug>
#include <QFile>
#include <QMenu>
#include <QSettings>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTimer>
#include <QToolButton>

#include <utility>

int runWave81GpuSettingsToggleSelftest()
{
    qInfo() << "=== Wave 81 GPU Shader Pipeline GUI Toggle & QSettings Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave81] Failed to create QTemporaryDir";
        return 1;
    }

    // Save original state to restore on exit
    const QByteArray origEnv = qgetenv("VEDITOR_GPU_SHADER_PIPE");
    const bool hadOrigEnv = qEnvironmentVariableIsSet("VEDITOR_GPU_SHADER_PIPE");
    QSettings settings(QStringLiteral("VSimpleEditor"), QStringLiteral("VSimpleEditor"));
    const bool hadOrigSetting = settings.contains(QStringLiteral("gpu/shaderPipelineEnabled"));
    const QVariant origSetting = settings.value(QStringLiteral("gpu/shaderPipelineEnabled"));

    auto restoreState = [&]() {
        gpupipe::clearGpuLutCache();
        if (hadOrigEnv)
            qputenv("VEDITOR_GPU_SHADER_PIPE", origEnv);
        else
            qunsetenv("VEDITOR_GPU_SHADER_PIPE");
        if (hadOrigSetting)
            settings.setValue(QStringLiteral("gpu/shaderPipelineEnabled"), origSetting);
        else
            settings.remove(QStringLiteral("gpu/shaderPipelineEnabled"));
        settings.sync();
        gpupipe::gpuShaderPipeSettingEnabled();
    };
    const auto restoreShaderSettings = qScopeGuard(std::move(restoreState));

    int passed = 0;

    // G1: Default is false when env & QSettings are unset
    qunsetenv("VEDITOR_GPU_SHADER_PIPE");
    settings.remove(QStringLiteral("gpu/shaderPipelineEnabled"));
    settings.sync();
    if (!gpupipe::gpuShaderPipeSettingEnabled() && !gpupipe::gpuShaderPipeEnabled()) {
        qInfo() << "[wave81] G1 PASS: default GPU shader pipeline is false";
        ++passed;
    } else {
        qWarning() << "[wave81] G1 fail: expected default false";
    }

    // G2: QSettings persistence enables gpuShaderPipeEnabled() without env var
    gpupipe::setGpuShaderPipeSettingEnabled(true);
    if (gpupipe::gpuShaderPipeSettingEnabled() && gpupipe::gpuShaderPipeEnabled()) {
        qInfo() << "[wave81] G2 PASS: QSettings=true enables gpuShaderPipeEnabled()";
        ++passed;
    } else {
        qWarning() << "[wave81] G2 fail";
    }

    // G3: Env override VEDITOR_GPU_SHADER_PIPE=0 forces OFF even when QSettings=true
    qputenv("VEDITOR_GPU_SHADER_PIPE", "0");
    if (!gpupipe::gpuShaderPipeEnabled() && gpupipe::gpuShaderPipeSettingEnabled()) {
        qInfo() << "[wave81] G3 PASS: env=0 overrides QSettings=true";
        ++passed;
    } else {
        qWarning() << "[wave81] G3 fail";
    }

    // G4: Env override VEDITOR_GPU_SHADER_PIPE=1 forces ON even when QSettings=false
    gpupipe::setGpuShaderPipeSettingEnabled(false);
    qputenv("VEDITOR_GPU_SHADER_PIPE", "1");
    if (gpupipe::gpuShaderPipeEnabled() && !gpupipe::gpuShaderPipeSettingEnabled()) {
        qInfo() << "[wave81] G4 PASS: env=1 overrides QSettings=false";
        ++passed;
    } else {
        qWarning() << "[wave81] G4 fail";
    }

    // G5: MainWindow Tools menu exposes checkable action_gpu_shader_pipe reflecting state
    qunsetenv("VEDITOR_GPU_SHADER_PIPE");
    gpupipe::setGpuShaderPipeSettingEnabled(false);
    // Keep the user's settings and explicit environment overrides intact.
    QSettings playbackSettings;
    const auto gpuKey = QLatin1String(gpucomposite::settingKey);
    const auto hdrKey = QLatin1String(hdr16live::settingKey);
    const bool hadGpu = playbackSettings.contains(gpuKey);
    const bool hadHdr = playbackSettings.contains(hdrKey);
    const QVariant savedGpu = playbackSettings.value(gpuKey);
    const QVariant savedHdr = playbackSettings.value(hdrKey);
    const QList<QByteArray> envNames{
        gpucomposite::envVarName, "VEDITOR_HDR_OVERLAY", "VEDITOR_HDR_EXPORT16",
        "VEDITOR_HDR_MATTE16", "VEDITOR_HDR_IDT", "VEDITOR_HDR_IDT_GPU", "VEDITOR_HDR_ODT"
    };
    QHash<QByteArray, QByteArray> savedEnv;
    for (const auto &name : envNames) {
        if (qEnvironmentVariableIsSet(name.constData()))
            savedEnv.insert(name, qgetenv(name.constData()));
        qunsetenv(name.constData());
    }
    const auto restorePlaybackSettings = qScopeGuard([&] {
        for (const auto &name : envNames) {
            if (savedEnv.contains(name))
                qputenv(name.constData(), savedEnv.value(name));
            else
                qunsetenv(name.constData());
        }
        if (hadGpu)
            playbackSettings.setValue(gpuKey, savedGpu);
        else
            playbackSettings.remove(gpuKey);
        if (hadHdr)
            playbackSettings.setValue(hdrKey, savedHdr);
        else
            playbackSettings.remove(hdrKey);
        playbackSettings.sync();
    });
    playbackSettings.remove(gpuKey);
    playbackSettings.remove(hdrKey);

    MainWindow win;
    QAction *gpuAct = win.findChild<QAction *>(QStringLiteral("action_gpu_shader_pipe"));
    auto *player = win.centralWidget() ? win.centralWidget()->findChild<VideoPlayer *>() : nullptr;
    auto *gpuComposite = win.findChild<QAction *>(QStringLiteral("action_gpu_composite"));
    auto *hdrComposite = win.findChild<QAction *>(QStringLiteral("action_hdr16_live_composite"));
    auto *gpuBadge = win.findChild<QToolButton *>(QStringLiteral("StatusGpuCompositeButton"));
    const bool initialCompositeState = player && gpuComposite && hdrComposite && gpuBadge
        && gpuComposite->isCheckable() && gpuComposite->isChecked()
        && hdrComposite->isCheckable() && !hdrComposite->isChecked()
        && !playbackSettings.contains(gpuKey) && !playbackSettings.contains(hdrKey)
        && player->gpuCompositeEnabled() && !player->hdr16LiveCompositeEnabled()
        && !hdroverlay::effectiveEnabled() && !hdrexport16::effectiveEnabled()
        && !hdrmatte16::effectiveEnabled()
        && gpuBadge->text() == QStringLiteral("GPU: 有効  HDR16: 無効")
        && gpuBadge->toolTip().contains(QStringLiteral("GPU シェーダーパイプライン: 無効\n"))
        && gpuBadge->toolTip().contains(QStringLiteral("GPU 合成プレビュー: 有効\n"))
        && gpuBadge->toolTip().contains(QStringLiteral("HDR16 ライブ合成プレビュー: 無効\n"));
    if (gpuAct && gpuAct->isCheckable() && !gpuAct->isChecked()) {
        qInfo() << "[wave81] G5 PASS: MainWindow action_gpu_shader_pipe checkable & initially false";
        ++passed;
    } else {
        qWarning() << "[wave81] G5 fail: action_gpu_shader_pipe missing or wrong initial state";
    }

    // G6: Toggling action_gpu_shader_pipe persists to QSettings (ON -> OFF -> ON)
    if (gpuAct) {
        gpuAct->setChecked(true);
        const bool afterOn = gpupipe::gpuShaderPipeSettingEnabled() && gpupipe::gpuShaderPipeEnabled();
        gpuAct->setChecked(false);
        const bool afterOff = !gpupipe::gpuShaderPipeSettingEnabled() && !gpupipe::gpuShaderPipeEnabled();
        if (afterOn && afterOff) {
            qInfo() << "[wave81] G6 PASS: toggling action_gpu_shader_pipe persists ON/OFF to QSettings";
            ++passed;
        } else {
            qWarning() << "[wave81] G6 fail: afterOn=" << afterOn << "afterOff=" << afterOff;
        }
    }

    // G7: TimelineFrameRenderer activates GPU fused RAW+3D LUT path via QSettings (env unset!)
    {
        const QString cubePath = tmpDir.path() + QStringLiteral("/wave81_warm.cube");
        QFile cf(cubePath);
        if (cf.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&cf);
            ts << "LUT_3D_SIZE 2\n";
            ts << "0.0 0.0 0.0\n1.0 0.0 0.0\n0.0 1.0 0.0\n1.0 1.0 0.0\n";
            ts << "0.0 0.0 1.0\n1.0 0.0 1.0\n0.0 1.0 1.0\n1.0 1.0 1.0\n";
            cf.close();
        }

        Shape s;
        s.type = ShapeType::Rectangle;
        s.position = QPointF(32, 32);
        s.properties.size = QSizeF(64, 64);
        s.fill.enabled = true;
        s.fill.color = QColor(120, 140, 160, 255);
        s.stroke.enabled = false;

        Timeline tl;
        tl.setProjectOutputConfig(64, 64, true, 30.0);
        ClipInfo clip;
        clip.inPoint = 0.0;
        clip.outPoint = 2.0;
        clip.duration = 2.0;
        clip.speed = 1.0;
        clip.shapes.append(s);
        clip.cameraRaw.enabled = true;
        clip.cameraRaw.exposureEv = 0.5;
        clip.lutFilePath = cubePath;
        clip.lutIntensity = 1.0;
        tl.videoTracks().first()->addClip(clip);

        gpupipe::clearGpuLutCache();
        if (gpuAct)
            gpuAct->setChecked(true);
        const QImage rendered = tlrender::renderFrameAt(&tl, 500000, QSize(64, 64));
        const bool usedGpuLut = (gpupipe::cachedGpuLutPath() == cubePath);
        if (!rendered.isNull() && usedGpuLut) {
            qInfo() << "[wave81] G7 PASS: TimelineFrameRenderer activated GPU fused RAW+LUT via QSettings";
            ++passed;
        } else {
            qWarning() << "[wave81] G7 fail: null=" << rendered.isNull()
                       << "cachedLut=" << gpupipe::cachedGpuLutPath();
        }
    }

    // G8: MainWindow live shortcut audit still reports 0 conflicts
    {
        const auto conflicts = shortcut::ShortcutManager::auditWidgetActions(&win);
        if (conflicts.isEmpty()) {
            qInfo() << "[wave81] G8 PASS: MainWindow live shortcut conflicts = 0";
            ++passed;
        } else {
            qWarning() << "[wave81] G8 fail: shortcut conflicts=" << conflicts.size();
        }
    }

    const auto check = [&](int gate, const char *description, bool ok) {
        qInfo() << "[wave81]" << gate << (ok ? "PASS" : "FAIL") << description;
        if (ok)
            ++passed;
    };
    check(9, "fresh settings show GPU ON and HDR16 OFF in the actions and badge",
          initialCompositeState);
    if (player && gpuComposite && hdrComposite) {
        gpuComposite->setChecked(false);
        const bool gpuOff = playbackSettings.contains(gpuKey) && !playbackSettings.value(gpuKey).toBool()
            && !player->m_gpuCompositeEnabled;
        gpuComposite->setChecked(true);
        const bool gpuOn = playbackSettings.value(gpuKey).toBool()
            && player->m_gpuCompositeEnabled && !player->m_hdr16OverlayEnabled;
        hdrComposite->setChecked(true);
        check(10, "GPU reloads and persists OFF then ON before HDR16 is enabled",
              gpuOff && gpuOn && playbackSettings.value(hdrKey).toBool()
              && player->m_hdr16OverlayEnabled
              && player->m_hdr16Export16Enabled && player->m_hdr16Matte16Enabled
              && hdrexport16::effectiveEnabled() && hdrmatte16::effectiveEnabled());

        qputenv(gpucomposite::envVarName, "0");
        player->reloadGpuCompositeSettings();
        const bool requiresGpu = !player->m_gpuCompositeEnabled && !player->m_hdr16OverlayEnabled
            && !player->m_hdr16Export16Enabled && !player->m_hdr16Matte16Enabled;
        for (int i = 1; i < 4; ++i)
            qputenv(envNames.at(i).constData(), "1");
        player->reloadGpuCompositeSettings();
        const bool hdrEnvOverrides = !player->m_gpuCompositeEnabled && player->m_hdr16OverlayEnabled
            && player->m_hdr16Export16Enabled && player->m_hdr16Matte16Enabled;

        for (int i = 0; i < 4; ++i)
            qputenv(envNames.at(i).constData(), "0");
        player->reloadGpuCompositeSettings();
        const bool forcedOff = !player->m_gpuCompositeEnabled && !player->m_hdr16OverlayEnabled
            && !player->m_hdr16Export16Enabled && !player->m_hdr16Matte16Enabled
            && !hdrexport16::effectiveEnabled() && !hdrmatte16::effectiveEnabled();
        gpuComposite->setChecked(false);
        hdrComposite->setChecked(false);
        for (int i = 0; i < 4; ++i)
            qputenv(envNames.at(i).constData(), "1");
        player->reloadGpuCompositeSettings();
        check(11, "HDR16 setting requires GPU compositing and explicit environment values override settings",
              requiresGpu && hdrEnvOverrides && forcedOff
              && playbackSettings.contains(gpuKey) && !playbackSettings.value(gpuKey).toBool()
              && playbackSettings.contains(hdrKey) && !playbackSettings.value(hdrKey).toBool()
              && !gpuComposite->isChecked() && !hdrComposite->isChecked()
              && player->m_gpuCompositeEnabled && player->m_hdr16OverlayEnabled
              && player->m_hdr16Export16Enabled && player->m_hdr16Matte16Enabled
              && hdrexport16::effectiveEnabled() && hdrmatte16::effectiveEnabled());
        for (const auto &name : envNames)
            qunsetenv(name.constData());
        gpuComposite->setChecked(true);

        const QString path = tmpDir.filePath(QStringLiteral("live-hlg.mkv"));
        libavcore::EncodeRequest request;
        request.outputPath = path.toStdString();
        request.videoCodecName = "ffv1";
        request.width = 64;
        request.height = 64;
        request.fps = 25;
        request.isHlg = true;
        QImage source(request.width, request.height, QImage::Format_RGBA8888);
        // A ramp with partially transparent layers exposes 8-bit blend rounding.
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x)
                source.setPixelColor(x, y, QColor(4 * x, 4 * y, 130));
        }
        libavcore::FrameEncoder encoder;
        bool fixtureOk = !encoder.open(request);
        for (int i = 0; fixtureOk && i < 25; ++i)
            fixtureOk = encoder.pushFrame(source, i);
        fixtureOk = fixtureOk && !encoder.finalize();

        auto tick = [&] {
            player->m_playing = true;
            player->handlePlaybackTick();
            player->pause();
        };
        if (fixtureOk) {
            PlaybackEntry v1;
            v1.filePath = path;
            v1.clipOut = v1.timelineEnd = 1.0;
            v1.opacity = 0.5;
            v1.colorMeta = {clipcolor::Primaries::Rec2020, clipcolor::Transfer::HLG, 10, true};
            PlaybackEntry v2 = v1;
            v2.sourceTrack = 1;
            v2.opacity = 0.65;
            // The mixed transfer and primaries expose accidental IDT activation.
            v2.colorMeta.primaries = clipcolor::Primaries::DisplayP3;
            v2.colorMeta.transfer = clipcolor::Transfer::Linear;
            player->setProjectOutputSize(source.size());
            player->setSequence({v1, v2});
            tick();
            auto overlayFrame = [&] {
                for (const auto *decoder : std::as_const(player->m_trackDecoders)) {
                    if (decoder->sourceTrack == 1)
                        return decoder->lastFrameRgb;
                }
                return QImage();
            };
            const QImage sdrOverlay = overlayFrame();
            check(12, "HDR16 OFF preserves the primary HDR and 8-bit overlay formats",
                  player->m_gpuCompositeEnabled && !player->m_hdr16OverlayEnabled
                  && player->m_lastV1RawFrame.format() == QImage::Format_RGBA64
                  && sdrOverlay.format() == QImage::Format_RGB888);

            player->m_evictionGracePool.append(new VideoPlayer::TrackDecoder());
            const playback::CompositeFrameKey key{1, 123, source.width(), source.height(), 1, false};
            player->m_frameCache.put(key, source);
            const bool hadCachedFrame = player->m_frameCache.stats().count > 0;
            const auto playheadUs = player->m_timelinePositionUs;
            hdrComposite->setChecked(true);
            const bool invalidated = hadCachedFrame && player->m_frameCache.stats().count == 0
                && player->m_evictionGracePool.isEmpty()
                && player->m_timelinePositionUs == playheadUs;
            check(13, "paused HDR16 toggle invalidates caches and rebuilds the overlay in place",
                  invalidated && overlayFrame().format() == QImage::Format_RGBA64);

            player->m_lastSourceFrame = QImage();
            tick();
            const QImage v1Frame = player->m_lastV1RawFrame;
            const QImage v2Frame = overlayFrame();
            GpuLayerCompositor probe;
            const bool gpuPlatformAvailable = probe.isAvailable();
            const bool formatsOk = v1Frame.format() == QImage::Format_RGBA64
                && v2Frame.format() == QImage::Format_RGBA64;
            if (!formatsOk) {
                check(14, "live V1 and V2 frames use RGBA64 formats", false);
            } else if (!gpuPlatformAvailable) {
                const QImage playbackFrame = player->m_lastSourceFrame;
                QImage sentinel(v1Frame.size(), QImage::Format_ARGB32_Premultiplied);
                sentinel.fill(Qt::magenta);
                const auto fallbackPlayhead = player->m_timelinePositionUs;
                // Force the CPU reference at the same playhead and decode precision.
                qputenv("VEDITOR_HDR_OVERLAY", "1");
                qputenv(gpucomposite::envVarName, "0");
                player->m_lastSourceFrame = sentinel;
                player->reloadGpuCompositeSettings();
                const QImage cpuPausedRef = player->m_lastSourceFrame;
                const bool cpuPausedAtPlayhead = player->m_timelinePositionUs == fallbackPlayhead;
                const bool cpuPausedForced = !player->m_gpuCompositeEnabled;
                qunsetenv(gpucomposite::envVarName);
                qunsetenv("VEDITOR_HDR_OVERLAY");
                player->m_lastSourceFrame = sentinel;
                player->reloadGpuCompositeSettings();
                const QImage gpuFallbackPaused = player->m_lastSourceFrame;
                const bool pausedPlayheadUnchanged = cpuPausedAtPlayhead
                    && player->m_timelinePositionUs == fallbackPlayhead;
                const bool pausedMatches = !cpuPausedRef.isNull() && !gpuFallbackPaused.isNull()
                    && cpuPausedRef != sentinel && gpuFallbackPaused != sentinel
                    && gpuFallbackPaused == cpuPausedRef;

                // Playback uses the proxy canvas, and every fixture frame is identical.
                qputenv("VEDITOR_HDR_OVERLAY", "1");
                qputenv(gpucomposite::envVarName, "0");
                player->reloadGpuCompositeSettings();
                player->m_lastSourceFrame = QImage();
                tick();
                const QImage cpuPlaybackRef = player->m_lastSourceFrame;
                const bool cpuForced = cpuPausedForced && !player->m_gpuCompositeEnabled;
                qunsetenv(gpucomposite::envVarName);
                qunsetenv("VEDITOR_HDR_OVERLAY");
                player->reloadGpuCompositeSettings();

                const bool playbackMatches = !playbackFrame.isNull() && playbackFrame == cpuPlaybackRef;
                const bool glUnavailable = player->m_gpuCompositor && !player->m_gpuCompositor->isAvailable();
                const bool settingsRestored = player->m_gpuCompositeEnabled && player->m_hdr16OverlayEnabled
                    && overlayFrame().format() == QImage::Format_RGBA64;
                const bool fallbackMatches = pausedMatches && pausedPlayheadUnchanged && playbackMatches
                    && cpuForced && glUnavailable && settingsRestored;
                if (!fallbackMatches)
                    qWarning() << "[wave81] G14 paused fallback/CPU sizes"
                               << gpuFallbackPaused.size() << cpuPausedRef.size()
                               << "playback fallback/CPU sizes" << playbackFrame.size() << cpuPlaybackRef.size()
                               << "paused matches" << pausedMatches << "playhead unchanged" << pausedPlayheadUnchanged
                               << "playback matches" << playbackMatches << "CPU forced" << cpuForced
                               << "GL unavailable" << glUnavailable
                               << "settings restored" << settingsRestored;
                check(14, "without OpenGL, paused redraw and playback match their forced CPU references",
                      fallbackMatches);
            } else if (!player->m_gpuCompositor || !player->m_gpuCompositor->isAvailable()) {
                check(14, "player GPU compositor is available on a GPU-capable platform", false);
            } else {
                QVector<GpuLayerInput> inputs(2);
                inputs[0].image = v2Frame;
                inputs[0].colorMeta = v2.colorMeta;
                inputs[0].desc.sourceTrack = 1;
                inputs[0].desc.srcSize = v2Frame.size();
                inputs[0].desc.opacity = v2.opacity;
                inputs[1].image = v1Frame;
                inputs[1].colorMeta = v1.colorMeta;
                inputs[1].desc.srcSize = v1Frame.size();
                inputs[1].desc.opacity = v1.opacity;
                const QSize canvas = player->m_lastSourceFrame.size();
                const QImage hdrExpected = hdrcomposite::to8bit(
                    player->m_gpuCompositor->composite16(inputs, canvas));
                const QImage idtExpected = hdrcomposite::to8bit(
                    player->m_gpuCompositor->composite16Idt(inputs, canvas));
                const QImage standardExpected = player->m_gpuCompositor->composite(inputs, canvas);
                const bool matchedHdr16 = !hdrExpected.isNull() && !standardExpected.isNull()
                    && !idtExpected.isNull() && hdrExpected != idtExpected
                    && hdrExpected != standardExpected && player->m_lastSourceFrame == hdrExpected;
                if (!matchedHdr16)
                    qWarning() << "[wave81] HDR16 matches live/IDT/8-bit:"
                               << (hdrExpected == player->m_lastSourceFrame)
                               << (hdrExpected == idtExpected) << (hdrExpected == standardExpected);
                check(14, "live V1 and V2 RGBA64 frames match GPU HDR16 compositing with IDT off",
                      matchedHdr16);
            }

            player->m_playing = true;
            const auto beforeDisableUs = player->m_timelinePositionUs;
            hdrComposite->setChecked(false);
            const bool clearedDuringPlayback = player->m_playing
                && player->m_timelinePositionUs == beforeDisableUs
                && player->m_trackDecoders.isEmpty() && !player->m_hdr16OverlayEnabled;
            tick();
            check(15, "disabling HDR16 during playback restores the 8-bit overlay on the next tick",
                  clearedDuringPlayback && overlayFrame().format() == QImage::Format_RGB888);
        } else {
            qWarning() << "[wave81] could not encode the HLG playback fixture";
        }
    }

    auto *gpuMenu = gpuBadge ? gpuBadge->menu() : nullptr;
    const bool sharesActions = gpuAct && gpuComposite && hdrComposite && gpuMenu
        && gpuMenu->actions() == QList<QAction *>{gpuAct, gpuComposite, hdrComposite};
    bool gpuMenuOpened = false;
    if (gpuMenu) {
        QObject::connect(gpuMenu, &QMenu::aboutToShow, &win, [&] {
            gpuMenuOpened = true;
            QTimer::singleShot(0, gpuMenu, &QMenu::hide);
        });
        gpuBadge->click();
    }
    check(16, "GPU badge click opens a menu sharing all three actions", sharesActions && gpuMenuOpened);
    if (sharesActions && player) {
        gpuAct->setChecked(false);
        gpuComposite->setChecked(false);
        hdrComposite->setChecked(true);
        const bool hdrNeedsGpu = gpuBadge->text() == QStringLiteral("GPU: 無効  HDR16: 無効");
        gpuMenu->actions().at(0)->trigger();
        const bool shaderBadge = gpuAct->isChecked() && gpupipe::gpuShaderPipeEnabled()
            && gpuBadge->text() == QStringLiteral("GPU: 有効  HDR16: 無効");
        gpuMenu->actions().at(1)->trigger();
        const bool hdrBadge = gpuComposite->isChecked() && player->hdr16LiveCompositeEnabled()
            && gpuBadge->text() == QStringLiteral("GPU: 有効  HDR16: 有効");
        hdrComposite->setChecked(false);
        const bool menuOff = !gpuMenu->actions().at(2)->isChecked()
            && gpuBadge->text() == QStringLiteral("GPU: 有効  HDR16: 無効");
        gpuMenu->actions().at(2)->trigger();
        check(17, "the shared actions sync in both directions and update the effective badge",
              hdrNeedsGpu && shaderBadge && hdrBadge && menuOff
              && hdrComposite->isChecked() && gpuBadge->text() == QStringLiteral("GPU: 有効  HDR16: 有効"));

        qputenv("VEDITOR_GPU_SHADER_PIPE", "0");
        qputenv(gpucomposite::envVarName, "0");
        player->reloadGpuCompositeSettings();
        check(18, "the badge reflects environment overrides while the settings stay checked",
              gpuAct->isChecked() && gpuComposite->isChecked() && hdrComposite->isChecked()
              && gpuBadge->text() == QStringLiteral("GPU: 無効  HDR16: 無効"));
        qunsetenv("VEDITOR_GPU_SHADER_PIPE");
        qunsetenv(gpucomposite::envVarName);
    }

    auto *acesBadge = win.findChild<QToolButton *>(QStringLiteral("StatusAcesButton"));
    auto *acesAction = win.findChild<QAction *>(QStringLiteral("action_color_management"));
    if (acesBadge && acesAction) {
        bool opened = false;
        const auto clickAces = [&](bool enable, bool accept) {
            QTimer dialogDriver;
            dialogDriver.setSingleShot(true);
            QObject::connect(&dialogDriver, &QTimer::timeout, &win, [&] {
                auto *dialog = win.findChild<ColorManagementDialog *>();
                if (!dialog)
                    return;
                auto *enabled = dialog->findChild<QCheckBox *>();
                opened = enabled && dialog->isVisible();
                if (enabled)
                    enabled->setChecked(enable);
                dialog->done(accept ? QDialog::Accepted : QDialog::Rejected);
            });
            opened = false;
            dialogDriver.start(0);
            acesBadge->click();
            return opened;
        };
        const QString offStyle = acesBadge->styleSheet();
        const bool initiallyOff = !acesAction->isChecked()
            && acesBadge->text() == QStringLiteral("ACES: 無効");
        const bool enabled = clickAces(true, true);
        check(19, "ACES badge click opens color management and accepting enables the accent",
              initiallyOff && enabled && acesAction->isChecked()
              && acesBadge->text() == QStringLiteral("ACES: 有効") && acesBadge->styleSheet() != offStyle
              && acesBadge->toolTip().contains(QStringLiteral("ACEScg")));
        check(20, "cancel keeps ACES enabled and accepting OFF restores the inactive badge",
              clickAces(false, false) && acesAction->isChecked()
              && acesBadge->text() == QStringLiteral("ACES: 有効")
              && clickAces(false, true) && !acesAction->isChecked()
              && acesBadge->text() == QStringLiteral("ACES: 無効") && acesBadge->styleSheet() == offStyle);
    }

    constexpr int gates = 20;
    const int failed = gates - passed;
    qInfo().noquote() << "=== Wave 81 Summary:" << passed << "/" << gates << "gates PASS ===";
    selftests::reportTally(passed, failed, 0);
    return (failed == 0) ? 0 : 1;
}
