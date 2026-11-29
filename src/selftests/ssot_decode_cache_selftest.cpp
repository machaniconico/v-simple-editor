#include "SelftestRegistry.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"
#include "../libavcore/Encode.h"
#include "../playback/SsotDecodeCache.h"

#include <QColor>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>
#include <cmath>
#include <cstring>
#include <iostream>
#include <thread>
#include <vector>

namespace {

bool imagesByteIdentical(const QImage &a, const QImage &b)
{
    if (a.isNull() && b.isNull())
        return true;
    if (a.isNull() || b.isNull())
        return false;
    if (a.size() != b.size() || a.format() != b.format())
        return false;
    const std::size_t rowBytes = static_cast<std::size_t>(a.width()) * 4;
    for (int y = 0; y < a.height(); ++y) {
        if (std::memcmp(a.constScanLine(y), b.constScanLine(y), rowBytes) != 0)
            return false;
    }
    return true;
}

bool writeSyntheticVideo(const QString &path, int width, int height,
                         int fps, int frameCount, int colorOffset = 0)
{
    libavcore::EncodeRequest req;
    req.width = width;
    req.height = height;
    req.fps = fps;
    req.fpsNum = fps;
    req.fpsDen = 1;
    req.videoBitrateBits = 1200000;
    req.outputPath = path.toStdString();
    req.videoCodecName = "mpeg4";
    req.hwVendorHint = "none";
    req.useHardwareAccel = false;

    libavcore::FrameEncoder enc;
    if (enc.open(req))
        return false;

    QImage img(width, height, QImage::Format_RGB888);
    for (int i = 0; i < frameCount; ++i) {
        const int r = (30 + i * 3 + colorOffset) % 256;
        const int g = (200 - i * 2 + colorOffset * 2 + 256) % 256;
        const int b = (80 + i * 5 + colorOffset * 3) % 256;
        img.fill(QColor(r, g, b));
        QPainter p(&img);
        const int barX = (i * 5) % std::max(1, width - 20);
        p.fillRect(barX, height / 4, 20, height / 2, QColor(255 - r, 255 - g, 255 - b));
        p.end();
        if (!enc.pushFrame(img, i))
            return false;
    }
    return !enc.finalize().has_value();
}

} // namespace

int runSsotDecodeCacheSelftest()
{
    int passed = 0;
    int failed = 0;
    auto gate = [&](const char *id, bool ok, const QString &detail) {
        if (ok) {
            ++passed;
            std::cout << "[PASS] " << id << ": " << detail.toStdString() << "\n";
        } else {
            ++failed;
            std::cout << "[FAIL] " << id << ": " << detail.toStdString() << "\n";
        }
    };

    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        gate("SETUP", false, QStringLiteral("failed to create temp dir"));
        return 1;
    }

    const QString videoPath = tmpDir.filePath(QStringLiteral("test_60f.mp4"));
    constexpr int kW = 160;
    constexpr int kH = 120;
    constexpr int kFps = 30;
    constexpr int kFrames = 60; // 2.0 seconds

    if (!writeSyntheticVideo(videoPath, kW, kH, kFps, kFrames, 0)) {
        gate("SETUP", false, QStringLiteral("failed to encode synthetic test video"));
        return 1;
    }

    // ── G1: Forward sequential bit-exact parity + seek avoidance ────────────
    std::vector<QImage> refForward(kFrames);
    {
        playback::SsotDecodeCache cache;
        cache.setEnabled(false);
        for (int i = 0; i < kFrames; ++i) {
            refForward[i] = cache.decodeFrame(videoPath, static_cast<double>(i) / kFps);
        }
    }
    {
        playback::SsotDecodeCache cache;
        cache.setEnabled(true);
        cache.resetStats();

        int exactCount = 0;
        for (int i = 0; i < kFrames; ++i) {
            const QImage got = cache.decodeFrame(videoPath, static_cast<double>(i) / kFps);
            if (!got.isNull() && imagesByteIdentical(got, refForward[i]))
                ++exactCount;
        }
        const auto st = cache.stats();
        const bool ok = (exactCount == kFrames)
            && (st.sessionOpens == 1)
            && (st.seeksPerformed == 0)
            && (st.seeksAvoided >= static_cast<quint64>(kFrames - 2));
        gate("G1", ok,
             QStringLiteral("forward sequential: %1/%2 bit-exact, opens=%3, reuses=%4, seeks=%5, avoided=%6")
                 .arg(exactCount).arg(kFrames)
                 .arg(st.sessionOpens).arg(st.sessionReuses)
                 .arg(st.seeksPerformed).arg(st.seeksAvoided));
    }

    // ── G2: Frame cache hit (exact + in-interval slow-mo) + bit-exact ───────
    {
        playback::SsotDecodeCache cache;
        cache.setEnabled(true);
        for (int i = 0; i < 20; ++i) {
            (void)cache.decodeFrame(videoPath, static_cast<double>(i) / kFps);
        }
        cache.resetStats();

        // Exact re-reads should hit Layer 1 cache.
        int exactReHits = 0;
        for (int i = 0; i < 20; ++i) {
            const QImage got = cache.decodeFrame(videoPath, static_cast<double>(i) / kFps);
            if (imagesByteIdentical(got, refForward[i]))
                ++exactReHits;
        }
        const auto stAfterExact = cache.stats();

        // In-interval slow-mo offsets (between frame i-1 and frame i) should also
        // hit Layer 1 interval cache and stay bit-exact with one-shot decode.
        playback::SsotDecodeCache refCache;
        refCache.setEnabled(false);
        int intervalExact = 0;
        for (int i = 1; i < 19; ++i) {
            const double midSec = (static_cast<double>(i) - 0.35) / kFps;
            const QImage refImg = refCache.decodeFrame(videoPath, midSec);
            const QImage gotImg = cache.decodeFrame(videoPath, midSec);
            if (!gotImg.isNull() && imagesByteIdentical(gotImg, refImg))
                ++intervalExact;
        }
        const auto stAfterInterval = cache.stats();
        const bool ok = (exactReHits == 20)
            && (stAfterExact.cacheHits == 20)
            && (stAfterExact.sessionOpens == 0)
            && (intervalExact == 18)
            && (stAfterInterval.cacheHits >= 38)
            && (stAfterInterval.seeksPerformed == 0);
        gate("G2", ok,
             QStringLiteral("frame cache: exact=%1/20, interval=%2/18, hits=%3, misses=%4, seeks=%5")
                 .arg(exactReHits).arg(intervalExact)
                 .arg(stAfterInterval.cacheHits).arg(stAfterInterval.cacheMisses)
                 .arg(stAfterInterval.seeksPerformed));
    }

    // ── G3: Reverse playback (usePreviousSourceFrame=true) GOP buffer ───────
    {
        constexpr int kRevSteps = 40;
        std::vector<double> revTimes(kRevSteps);
        for (int i = 0; i < kRevSteps; ++i) {
            revTimes[i] = 1.95 - static_cast<double>(i) / kFps;
        }

        std::vector<QImage> refRev(kRevSteps);
        {
            playback::SsotDecodeCache refCache;
            refCache.setEnabled(false);
            for (int i = 0; i < kRevSteps; ++i) {
                refRev[i] = refCache.decodeFrame(videoPath, revTimes[i], true, 0.0, false);
            }
        }

        playback::SsotDecodeCache cache;
        cache.setEnabled(true);
        cache.resetStats();

        int exactCount = 0;
        for (int i = 0; i < kRevSteps; ++i) {
            const QImage got = cache.decodeFrame(videoPath, revTimes[i], true, 0.0, false);
            if (!got.isNull() && imagesByteIdentical(got, refRev[i]))
                ++exactCount;
        }
        const auto st = cache.stats();
        const bool ok = (exactCount == kRevSteps)
            && (st.sessionOpens == 1)
            && (st.seeksAvoided >= 20);
        gate("G3", ok,
             QStringLiteral("reverse GOP: %1/%2 bit-exact, opens=%3, seeks=%4, avoided=%5")
                 .arg(exactCount).arg(kRevSteps)
                 .arg(st.sessionOpens).arg(st.seeksPerformed).arg(st.seeksAvoided));
    }

    // ── G4: EOF hold & strictFlushPts parity + post-EOF seek recovery ───────
    {
        playback::SsotDecodeCache refCache;
        refCache.setEnabled(false);
        const QImage refStrict = refCache.decodeFrame(videoPath, 2.5, false, 0.0, true);
        const QImage refLoose = refCache.decodeFrame(videoPath, 2.5, false, 0.0, false);
        const QImage refZero = refCache.decodeFrame(videoPath, 0.0, false, 0.0, false);

        playback::SsotDecodeCache cache;
        cache.setEnabled(true);
        // Advance near EOF first to exercise EOF transition on an active session.
        (void)cache.decodeFrame(videoPath, 1.9, false, 0.0, false);
        const QImage gotStrict = cache.decodeFrame(videoPath, 2.5, false, 0.0, true);
        const QImage gotLoose = cache.decodeFrame(videoPath, 2.5, false, 0.0, false);
        // After EOF, seek back to 0.0 must still recover cleanly and stay bit-exact.
        const QImage gotZero = cache.decodeFrame(videoPath, 0.0, false, 0.0, false);

        const bool ok = (refStrict.isNull() == gotStrict.isNull())
            && imagesByteIdentical(refStrict, gotStrict)
            && (refLoose.isNull() == gotLoose.isNull())
            && imagesByteIdentical(refLoose, gotLoose)
            && !gotZero.isNull()
            && imagesByteIdentical(refZero, gotZero);
        gate("G4", ok,
             QStringLiteral("EOF/flush parity: strictNull=%1/%2, looseMatch=%3, postEofZeroMatch=%4")
                 .arg(refStrict.isNull()).arg(gotStrict.isNull())
                 .arg(imagesByteIdentical(refLoose, gotLoose))
                 .arg(imagesByteIdentical(refZero, gotZero)));
    }

    // ── G5: File modification invalidation (fingerprint check) ──────────────
    {
        const QString mutPath = tmpDir.filePath(QStringLiteral("mutable.mp4"));
        bool ok = writeSyntheticVideo(mutPath, kW, kH, kFps, 15, 0);

        playback::SsotDecodeCache cache;
        cache.setEnabled(true);
        const QImage before = cache.decodeFrame(mutPath, 0.1);
        ok = ok && !before.isNull();

        // Overwrite with different frame count (guaranteed size change) and distinct color.
        QThread::msleep(20);
        ok = ok && writeSyntheticVideo(mutPath, kW, kH, kFps, 25, 110);

        playback::SsotDecodeCache refCache;
        refCache.setEnabled(false);
        const QImage expectedAfter = refCache.decodeFrame(mutPath, 0.1);
        const QImage gotAfter = cache.decodeFrame(mutPath, 0.1);

        ok = ok
            && !gotAfter.isNull()
            && !imagesByteIdentical(before, gotAfter)
            && imagesByteIdentical(expectedAfter, gotAfter);
        gate("G5", ok,
             QStringLiteral("file modification invalidation: changed=%1, matchesNew=%2")
                 .arg(!imagesByteIdentical(before, gotAfter))
                 .arg(imagesByteIdentical(expectedAfter, gotAfter)));
    }

    // ── G6: Memory budget LRU eviction + budget=0 disables Layer 1 only ─────
    {
        const qint64 singleFrameBytes = static_cast<qint64>(kW) * kH * 4;
        const qint64 budget = singleFrameBytes * 4;

        playback::SsotDecodeCache cache;
        cache.setEnabled(true);
        cache.setMemoryBudgetBytes(budget);

        int exactCount = 0;
        for (int i = 0; i < 20; ++i) {
            const QImage got = cache.decodeFrame(videoPath, static_cast<double>(i) / kFps);
            if (imagesByteIdentical(got, refForward[i]))
                ++exactCount;
        }
        const auto stBudget = cache.stats();

        cache.setMemoryBudgetBytes(0);
        const auto stZero = cache.stats();
        const QImage afterZero = cache.decodeFrame(videoPath, 0.5);
        const bool ok = (exactCount == 20)
            && (stBudget.cachedBytes <= static_cast<quint64>(budget))
            && (stBudget.cachedFrames <= 4)
            && (stZero.cachedFrames == 0)
            && (stZero.cachedBytes == 0)
            && imagesByteIdentical(afterZero, refForward[15]);
        gate("G6", ok,
             QStringLiteral("LRU budget: cachedFrames=%1 (<=4), cachedBytes=%2 (<=%3), zeroDisabled=%4")
                 .arg(stBudget.cachedFrames).arg(stBudget.cachedBytes).arg(budget)
                 .arg(stZero.cachedFrames == 0));
    }

    // ── G7: Thread safety (4 concurrent threads decoding same file) ─────────
    {
        playback::SsotDecodeCache cache;
        cache.setEnabled(true);

        std::atomic<int> mismatches{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&, t]() {
                for (int k = 0; k < 25; ++k) {
                    const int idx = (t * 7 + k * 3) % kFrames;
                    const QImage got = cache.decodeFrame(videoPath, static_cast<double>(idx) / kFps);
                    if (!imagesByteIdentical(got, refForward[idx])) {
                        mismatches.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
        }
        for (auto &th : threads)
            th.join();

        const bool ok = (mismatches.load() == 0);
        gate("G7", ok,
             QStringLiteral("4-thread concurrent decode (100 calls): mismatches=%1").arg(mismatches.load()));
    }

    // ── G8: End-to-end tlrender::renderFrameAt parity & throughput speedup ──
    {
        Timeline tl;
        tl.setProjectOutputConfig(kW, kH, true, kFps);
        ClipInfo clip;
        clip.filePath = videoPath;
        clip.inPoint = 0.0;
        clip.outPoint = 2.0;
        clip.duration = 2.0;
        clip.speed = 1.0;
        if (!tl.videoTracks().isEmpty() && tl.videoTracks().first())
            tl.videoTracks().first()->addClip(clip);

        auto &globalCache = playback::SsotDecodeCache::instance();
        globalCache.clear();
        globalCache.resetStats();

        // Baseline: cache OFF (legacy one-shot open+seek+decode per frame)
        globalCache.setEnabled(false);
        std::vector<QImage> offFrames(kFrames);
        QElapsedTimer offTimer;
        offTimer.start();
        for (int i = 0; i < kFrames; ++i) {
            const qint64 usec = static_cast<qint64>(std::llround((static_cast<double>(i) / kFps) * 1e6));
            offFrames[i] = tlrender::renderFrameAt(&tl, usec, QSize(kW, kH));
        }
        const qint64 offMs = std::max<qint64>(1, offTimer.elapsed());

        // Accelerated: cache ON
        globalCache.clear();
        globalCache.resetStats();
        globalCache.setEnabled(true);
        std::vector<QImage> onFrames(kFrames);
        QElapsedTimer onTimer;
        onTimer.start();
        for (int i = 0; i < kFrames; ++i) {
            const qint64 usec = static_cast<qint64>(std::llround((static_cast<double>(i) / kFps) * 1e6));
            onFrames[i] = tlrender::renderFrameAt(&tl, usec, QSize(kW, kH));
        }
        const qint64 onMs = std::max<qint64>(1, onTimer.elapsed());
        const auto st = globalCache.stats();

        int exactCount = 0;
        for (int i = 0; i < kFrames; ++i) {
            if (!onFrames[i].isNull() && imagesByteIdentical(offFrames[i], onFrames[i]))
                ++exactCount;
        }
        const double speedup = static_cast<double>(offMs) / static_cast<double>(onMs);
        const bool ok = (exactCount == kFrames)
            && (st.sessionOpens == 1)
            && (st.seeksAvoided >= static_cast<quint64>(kFrames - 2))
            && (onMs <= offMs);
        gate("G8", ok,
             QStringLiteral("renderFrameAt 60f: %1/%2 bit-exact, off=%3ms vs on=%4ms (%.2fx speedup), opens=%5, avoided=%6")
                 .arg(exactCount).arg(kFrames).arg(offMs).arg(onMs)
                 .arg(st.sessionOpens).arg(st.seeksAvoided)
                 .replace(QStringLiteral("%.2f"), QString::number(speedup, 'f', 2)));

        globalCache.clear();
    }

    std::cout << "ssot-decode-cache summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
