#include "../ExternalPluginChain.h"
#include "../ProjectFile.h"
#include "../SurroundPanner.h"
#include "../Timeline.h"
#include "../color/BayerDngDecoder.h"
#include "../color/CameraRawDevelop.h"
#include "../gpu/GpuShaderPipeline.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QImage>
#include <QTemporaryDir>

#include <cmath>
#include <cstdint>

#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif

namespace {

size_t currentWorkingSetMB()
{
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
        return static_cast<size_t>(pmc.WorkingSetSize / (1024 * 1024));
#endif
    return 0;
}

bool gate1CompoundUndoRedo()
{
    Timeline tl;
    tl.addVideoTrack();
    tl.saveUndoState(QStringLiteral("Initial"));

    // Step 1: add clip
    ClipInfo c;
    c.filePath = QStringLiteral("shot_A.dng");
    c.displayName = QStringLiteral("Shot A");
    c.duration = 10.0;
    c.inPoint = 0.0;
    c.outPoint = 10.0;
    tl.videoTracks()[0]->setClips({c});
    tl.saveUndoState(QStringLiteral("Add Clip"));

    // Step 2: Camera RAW edit 1
    cameraraw::CameraRawParams raw1;
    raw1.enabled = true;
    raw1.exposureEv = 1.5;
    raw1.colorTempK = 7200.0;
    if (!cameraraw::applyCameraRawToClip(&tl, 0, 0, raw1)) {
        qWarning() << "[wave65] G1 fail: applyCameraRawToClip(raw1)";
        return false;
    }

    // Step 3: trim clip duration
    {
        auto clips = tl.videoTracks()[0]->clips();
        clips[0].duration = 6.0;
        clips[0].outPoint = 6.0;
        tl.videoTracks()[0]->setClips(clips);
        tl.saveUndoState(QStringLiteral("Trim Clip"));
    }

    // Step 4: Camera RAW edit 2
    cameraraw::CameraRawParams raw2 = raw1;
    raw2.saturation = 1.6;
    raw2.highlightRecovery = 0.7;
    if (!cameraraw::applyCameraRawToClip(&tl, 0, 0, raw2)) {
        qWarning() << "[wave65] G1 fail: applyCameraRawToClip(raw2)";
        return false;
    }

    // Undo 4 -> 3 (raw2 -> raw1, duration still 6.0)
    tl.undo();
    if (tl.videoTracks()[0]->clipCount() != 1
        || !(tl.videoTracks()[0]->clips()[0].cameraRaw == raw1)
        || std::abs(tl.videoTracks()[0]->clips()[0].duration - 6.0) > 1e-6) {
        qWarning() << "[wave65] G1 fail: Undo step 4->3 mismatch";
        return false;
    }

    // Undo 3 -> 2 (duration back to 10.0, raw1 preserved)
    tl.undo();
    if (std::abs(tl.videoTracks()[0]->clips()[0].duration - 10.0) > 1e-6
        || !(tl.videoTracks()[0]->clips()[0].cameraRaw == raw1)) {
        qWarning() << "[wave65] G1 fail: Undo step 3->2 mismatch";
        return false;
    }

    // Undo 2 -> 1 (raw back to default)
    tl.undo();
    if (!tl.videoTracks()[0]->clips()[0].cameraRaw.isDefault()) {
        qWarning() << "[wave65] G1 fail: Undo step 2->1 raw not default";
        return false;
    }

    // Undo 1 -> 0 (0 clips)
    tl.undo();
    if (tl.videoTracks()[0]->clipCount() != 0) {
        qWarning() << "[wave65] G1 fail: Undo step 1->0 clipCount != 0";
        return false;
    }

    // Redo 0 -> 1 -> 2 -> 3 -> 4
    tl.redo();
    if (tl.videoTracks()[0]->clipCount() != 1) {
        qWarning() << "[wave65] G1 fail: Redo 0->1";
        return false;
    }
    tl.redo();
    if (!(tl.videoTracks()[0]->clips()[0].cameraRaw == raw1)) {
        qWarning() << "[wave65] G1 fail: Redo 1->2";
        return false;
    }
    tl.redo();
    if (std::abs(tl.videoTracks()[0]->clips()[0].duration - 6.0) > 1e-6) {
        qWarning() << "[wave65] G1 fail: Redo 2->3";
        return false;
    }
    tl.redo();
    if (!(tl.videoTracks()[0]->clips()[0].cameraRaw == raw2)) {
        qWarning() << "[wave65] G1 fail: Redo 3->4";
        return false;
    }

    qInfo() << "[wave65] G1 PASS: compound 4-step Undo/Redo exact state restoration";
    return true;
}

bool gate2UndoBranchTruncation()
{
    Timeline tl;
    tl.addVideoTrack();
    ClipInfo c;
    c.filePath = QStringLiteral("branch.dng");
    c.duration = 5.0;
    c.outPoint = 5.0;
    tl.videoTracks()[0]->setClips({c});
    tl.saveUndoState(QStringLiteral("Base"));

    cameraraw::CameraRawParams r1;
    r1.enabled = true;
    r1.exposureEv = 1.0;
    cameraraw::applyCameraRawToClip(&tl, 0, 0, r1);

    cameraraw::CameraRawParams r2 = r1;
    r2.exposureEv = 2.0;
    cameraraw::applyCameraRawToClip(&tl, 0, 0, r2);

    tl.undo(); // back to r1
    if (!tl.canRedo()) {
        qWarning() << "[wave65] G2 fail: expected canRedo() after undo";
        return false;
    }

    cameraraw::CameraRawParams rBranch = r1;
    rBranch.tint = -35.0;
    cameraraw::applyCameraRawToClip(&tl, 0, 0, rBranch);

    if (tl.canRedo()) {
        qWarning() << "[wave65] G2 fail: redo stack not truncated on new branch";
        return false;
    }
    if (!(tl.videoTracks()[0]->clips()[0].cameraRaw == rBranch)) {
        qWarning() << "[wave65] G2 fail: branch state mismatch";
        return false;
    }

    qInfo() << "[wave65] G2 PASS: Undo branching truncates redo stack cleanly";
    return true;
}

bool gate3UnifiedProjectPersistence(const QString &tmpDir)
{
    ProjectData pd;
    pd.config.width = 3840;
    pd.config.height = 2160;
    pd.config.fps = 24.0;

    ClipInfo clip;
    clip.filePath = QStringLiteral("A001_C001.dng");
    clip.displayName = QStringLiteral("RAW Shot");
    clip.duration = 12.0;
    clip.outPoint = 12.0;
    clip.cameraRaw.enabled = true;
    clip.cameraRaw.exposureEv = 1.25;
    clip.cameraRaw.iso = 1600;
    clip.cameraRaw.colorTempK = 6500.0;
    clip.cameraRaw.decodeGamma = cameraraw::RawGammaSpace::LogC3;
    pd.videoTracks.append(QList<ClipInfo>{clip});

    // Surround 5.1 state
    pd.surroundState.exportSurround51 = true;
    pd.surroundState.includeLfeInDownmix = true;
    surround::SurroundPanParams sp;
    sp.panX = -0.6;
    sp.panY = 0.4;
    sp.lfeSend = 0.5;
    pd.surroundState.setTrackParams(0, sp);

    // External plugin chains (OFX + VST3) persisted in ProjectData (isolated from global singleton)
    extplugin::ExternalPluginProjectState expectedExt;
    extplugin::OfxClipPluginSlot ofx;
    ofx.pluginName = QStringLiteral("OFXFilmGrain");
    ofx.enabled = true;
    ofx.params = {0.35, 1.2};
    expectedExt.ofxClipChains.insert(QStringLiteral("A001_C001.dng"), {ofx});

    extplugin::Vst3TrackPluginSlot vst;
    vst.pluginId = QStringLiteral("vst3.comp.master");
    vst.pluginName = QStringLiteral("Master Comp");
    vst.enabled = true;
    vst.params = {-12.0, 4.0, 0.01};
    expectedExt.vst3TrackChains.insert(0, {vst});
    pd.externalPlugins = expectedExt;
    pd.hasExternalPlugins = true;

    // Seed a distinct sentinel in ExternalPluginChainManager to verify save/load does NOT clobber it
    extplugin::ExternalPluginProjectState sentinelExt;
    extplugin::OfxClipPluginSlot sentinelOfx;
    sentinelOfx.pluginName = QStringLiteral("LiveSessionOnlyOFX");
    sentinelOfx.enabled = true;
    sentinelOfx.params = {99.0};
    sentinelExt.ofxClipChains.insert(QStringLiteral("live_session.mov"), {sentinelOfx});
    extplugin::ExternalPluginChainManager::instance().setState(sentinelExt);

    const QString path = tmpDir + QStringLiteral("/wave65_unified.veditor");
    if (!ProjectFile::save(path, pd)) {
        qWarning() << "[wave65] G3 fail: ProjectFile::save";
        return false;
    }

    ProjectData loaded;
    QString err;
    if (!ProjectFile::load(path, loaded, &err)) {
        qWarning() << "[wave65] G3 fail: ProjectFile::load:" << err;
        return false;
    }

    if (loaded.videoTracks.size() != 1 || loaded.videoTracks[0].size() != 1) {
        qWarning() << "[wave65] G3 fail: videoTracks/clips count mismatch";
        return false;
    }
    if (!(loaded.videoTracks[0][0].cameraRaw == clip.cameraRaw)) {
        qWarning() << "[wave65] G3 fail: CameraRaw mismatch after round-trip";
        return false;
    }
    if (!(loaded.surroundState == pd.surroundState)) {
        qWarning() << "[wave65] G3 fail: SurroundProjectState mismatch after round-trip";
        return false;
    }
    if (!loaded.hasExternalPlugins || !(loaded.externalPlugins == expectedExt)) {
        qWarning() << "[wave65] G3 fail: loaded.externalPlugins mismatch after round-trip";
        return false;
    }
    if (!(extplugin::ExternalPluginChainManager::instance().state() == sentinelExt)) {
        qWarning() << "[wave65] G3 fail: ProjectFile::load clobbered ExternalPluginChainManager singleton";
        return false;
    }
    extplugin::ExternalPluginChainManager::instance().clear();

    qInfo() << "[wave65] G3 PASS: unified .veditor round-trip (CameraRAW + Surround5.1 + OFX/VST3)";
    return true;
}

bool gate4Gpu4K60FrameGradeStress(gpupipe::GpuShaderPipeline &pipe)
{
    QImage src(3840, 2160, QImage::Format_RGBA8888);
    src.fill(QColor(110, 120, 130, 255));

    gpupipe::GpuGradeParams gp;
    gp.raw.enabled = true;
    gp.raw.exposureEv = 0.5;
    gp.raw.colorTempK = 6400.0;
    gp.lift = {0.02f, 0.0f, -0.01f};
    gp.gamma = {1.05f, 1.0f, 0.98f};
    gp.gain = {1.08f, 1.02f, 0.96f};

    // Warmup 2 frames so texture pool is allocated before baseline memory reading
    for (int i = 0; i < 2; ++i) {
        QImage w = pipe.processGrade(src, gp);
        if (w.isNull()) {
            qWarning() << "[wave65] G4 fail: warmup frame null";
            return false;
        }
    }

    const size_t memBefore = currentWorkingSetMB();
    QElapsedTimer timer;
    timer.start();
    constexpr int kFrames = 60;
    for (int i = 0; i < kFrames; ++i) {
        gp.raw.exposureEv = 0.25 + 0.01 * (i % 20);
        QImage out = pipe.processGrade(src, gp);
        if (out.isNull() || out.width() != 3840 || out.height() != 2160) {
            qWarning() << "[wave65] G4 fail: frame" << i << "invalid";
            return false;
        }
    }
    const double avgMs = static_cast<double>(timer.elapsed()) / kFrames;
    const size_t memAfter = currentWorkingSetMB();
    const long long deltaMB = static_cast<long long>(memAfter) - static_cast<long long>(memBefore);

    if (deltaMB > 64) {
        qWarning() << "[wave65] G4 fail: memory leak detected deltaMB=" << deltaMB;
        return false;
    }

    qInfo() << "[wave65] G4 PASS: 4K 60f GPU Grade stress avg=" << QString::number(avgMs, 'f', 2)
            << "ms mem=" << memBefore << "MB->" << memAfter << "MB (delta=" << deltaMB << "MB)";
    return true;
}

bool gate5Gpu4K30FrameFxStress(gpupipe::GpuShaderPipeline &pipe)
{
    QImage src(3840, 2160, QImage::Format_RGBA8888);
    src.fill(QColor(140, 140, 140, 255));

    gpupipe::GpuFxParams fx;
    fx.blurRadius = 3.0f;
    fx.sharpenAmount = 0.4f;
    fx.vignetteStrength = 0.55f;
    fx.vignetteRadius = 0.7f;

    // Warmup
    if (pipe.processFx(src, fx).isNull()) {
        qWarning() << "[wave65] G5 fail: warmup FX frame null";
        return false;
    }

    const size_t memBefore = currentWorkingSetMB();
    QElapsedTimer timer;
    timer.start();
    constexpr int kFrames = 30;
    QImage lastOut;
    for (int i = 0; i < kFrames; ++i) {
        lastOut = pipe.processFx(src, fx);
        if (lastOut.isNull() || lastOut.width() != 3840 || lastOut.height() != 2160) {
            qWarning() << "[wave65] G5 fail: FX frame" << i << "invalid";
            return false;
        }
    }
    const double avgMs = static_cast<double>(timer.elapsed()) / kFrames;
    const size_t memAfter = currentWorkingSetMB();
    const long long deltaMB = static_cast<long long>(memAfter) - static_cast<long long>(memBefore);

    // Vignette must darken corner vs center
    const int centerR = qRed(lastOut.pixel(1920, 1080));
    const int cornerR = qRed(lastOut.pixel(8, 8));
    if (cornerR >= centerR || deltaMB > 64) {
        qWarning() << "[wave65] G5 fail: cornerR=" << cornerR << "centerR=" << centerR
                   << "deltaMB=" << deltaMB;
        return false;
    }

    qInfo() << "[wave65] G5 PASS: 4K 30f GPU FX stress avg=" << QString::number(avgMs, 'f', 2)
            << "ms centerR=" << centerR << "cornerR=" << cornerR
            << "mem=" << memBefore << "MB->" << memAfter << "MB (delta=" << deltaMB << "MB)";
    return true;
}

bool gate6Gpu4KZeroCopyChain(gpupipe::GpuShaderPipeline &pipe)
{
    QImage base(3840, 2160, QImage::Format_RGBA8888);
    base.fill(QColor(180, 160, 140, 255));
    QImage top(3840, 2160, QImage::Format_RGBA8888);
    top.fill(QColor(128, 128, 128, 255));

    gpupipe::GpuGradeParams gp;
    gp.raw.enabled = true;
    gp.raw.exposureEv = 0.25;

    constexpr int kFrames = 15;
    QImage out;
    for (int i = 0; i < kFrames; ++i) {
        out = pipe.runZeroCopyChain(base, top, gp, gpupipe::GpuBlendMode::Multiply, 1.0f);
        if (out.isNull() || out.width() != 3840 || out.height() != 2160) {
            qWarning() << "[wave65] G6 fail: zero-copy frame" << i << "null";
            return false;
        }
    }
    const int r = qRed(out.pixel(1920, 1080));
    if (r <= 40 || r >= 160) {
        qWarning() << "[wave65] G6 fail: unexpected Multiply output red=" << r;
        return false;
    }

    qInfo() << "[wave65] G6 PASS: 4K 15f Zero-Copy VRAM chain (Grade+Multiply, r=" << r << ")";
    return true;
}

bool gate7DngLruEvictionStress(const QString &tmpDir)
{
    bayerdng::clearDngCache();
    QStringList paths;
    for (int i = 0; i < 12; ++i) {
        bayerdng::RawBayerImage raw;
        raw.width = 32;
        raw.height = 32;
        raw.bitsPerSample = 16;
        raw.pattern = bayerdng::BayerPattern::RGGB;
        raw.samples.assign(32 * 32, static_cast<uint16_t>(10000 + i * 3000));
        const QString p = tmpDir + QStringLiteral("/lru_%1.dng").arg(i);
        if (!bayerdng::writeUncompressedDng(p, raw)) {
            qWarning() << "[wave65] G7 fail: writeUncompressedDng #" << i;
            return false;
        }
        paths.append(p);
    }

    for (const QString &p : paths) {
        QImage img = bayerdng::decodeDngCached16(p);
        if (img.isNull() || img.format() != QImage::Format_RGBA64) {
            qWarning() << "[wave65] G7 fail: decodeDngCached16 failed for" << p;
            return false;
        }
    }

    const int count = bayerdng::dngCacheEntryCount();
    if (count > 8 || count <= 0) {
        qWarning() << "[wave65] G7 fail: LRU cache bound violated count=" << count;
        return false;
    }

    // Re-decode oldest entry (was evicted) -> must succeed cleanly
    QImage reloaded = bayerdng::decodeDngCached16(paths.first());
    if (reloaded.isNull() || bayerdng::dngCacheEntryCount() > 8) {
        qWarning() << "[wave65] G7 fail: re-decode after LRU eviction failed";
        return false;
    }

    qInfo() << "[wave65] G7 PASS: DNG 12-file LRU eviction stress (bound=" << bayerdng::dngCacheEntryCount() << "/8)";
    return true;
}

bool gate8CleanTeardown()
{
    bayerdng::clearDngCache();
    extplugin::ExternalPluginChainManager::instance().clear();
    if (bayerdng::dngCacheEntryCount() != 0
        || !extplugin::ExternalPluginChainManager::instance().state().isDefault()) {
        qWarning() << "[wave65] G8 fail: global teardown incomplete";
        return false;
    }
    qInfo() << "[wave65] G8 PASS: clean global cache & plugin state teardown";
    return true;
}

} // namespace

int runWave65Undo4kAuditSelftest()
{
    qInfo() << "=== Wave 65 Compound Undo/Redo, 4K Stability & Persistence Audit Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave65] Failed to create QTemporaryDir";
        return 1;
    }

    gpupipe::GpuShaderPipeline pipe;
    QString gpuErr;
    if (!pipe.initialize(/*allowWarpFallback=*/true, &gpuErr)) {
        qWarning() << "[wave65] Failed to initialize GpuShaderPipeline:" << gpuErr;
        return 1;
    }
    qInfo() << "[wave65] GPU adapter:" << pipe.adapterName() << "warp=" << pipe.isWarp();

    const bool g1 = gate1CompoundUndoRedo();
    const bool g2 = gate2UndoBranchTruncation();
    const bool g3 = gate3UnifiedProjectPersistence(tmpDir.path());
    const bool g4 = gate4Gpu4K60FrameGradeStress(pipe);
    const bool g5 = gate5Gpu4K30FrameFxStress(pipe);
    const bool g6 = gate6Gpu4KZeroCopyChain(pipe);
    const bool g7 = gate7DngLruEvictionStress(tmpDir.path());
    const bool g8 = gate8CleanTeardown();

    const int passed = (g1 ? 1 : 0) + (g2 ? 1 : 0) + (g3 ? 1 : 0) + (g4 ? 1 : 0)
                     + (g5 ? 1 : 0) + (g6 ? 1 : 0) + (g7 ? 1 : 0) + (g8 ? 1 : 0);
    qInfo() << "=== Wave 65 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
