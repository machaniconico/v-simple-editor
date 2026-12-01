#include "../Timeline.h"
#include "../gpu/GpuShaderPipeline.h"
#include "../gpu/GpuSmartRenderCache.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>

#include <cmath>
#include <vector>

namespace {
int maxRgbDiff(const QImage &a, const QImage &b)
{
    if (a.size() != b.size() || a.isNull() || b.isNull())
        return 999;
    const QImage ia = a.convertToFormat(QImage::Format_RGBA8888);
    const QImage ib = b.convertToFormat(QImage::Format_RGBA8888);
    int md = 0;
    for (int y = 0; y < ia.height(); ++y) {
        const uchar *pa = ia.constScanLine(y);
        const uchar *pb = ib.constScanLine(y);
        for (int x = 0; x < ia.width() * 4; ++x)
            md = qMax(md, std::abs(int(pa[x]) - int(pb[x])));
    }
    return md;
}
} // namespace

int runWave85GpuPlaybackCacheSelftest()
{
    qInfo() << "=== Wave 85 Full-Stage GPU Smart Render Cache & 60fps Playback Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave85] Failed to create QTemporaryDir";
        return 1;
    }

    const QString cubePath = tmpDir.path() + QStringLiteral("/wave85_grade.cube");
    {
        QFile cf(cubePath);
        if (cf.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&cf);
            ts << "LUT_3D_SIZE 2\n";
            ts << "0.0 0.0 0.0\n0.95 0.05 0.0\n0.0 0.95 0.05\n0.95 0.95 0.05\n";
            ts << "0.05 0.0 0.95\n0.95 0.05 0.95\n0.05 0.95 0.95\n1.0 1.0 1.0\n";
            cf.close();
        }
    }

    const QByteArray origEnv = qgetenv("VEDITOR_GPU_SHADER_PIPE");
    const bool hadOrigEnv = qEnvironmentVariableIsSet("VEDITOR_GPU_SHADER_PIPE");
    qputenv("VEDITOR_GPU_SHADER_PIPE", "1");

    auto &cache = gpupipe::GpuSmartRenderCache::instance();
    cache.clear();
    cache.setMaxBytes(512LL * 1024 * 1024);

    auto makeTestTimeline = [&](int w, int h, double expEv) {
        auto tl = std::make_unique<Timeline>();
        tl->setProjectOutputConfig(w, h, true, 60.0);
        Shape s;
        s.type = ShapeType::Rectangle;
        s.position = QPointF(w / 2.0, h / 2.0);
        s.properties.size = QSizeF(w, h);
        s.fill.enabled = true;
        s.fill.color = QColor(140, 120, 100, 255);
        s.stroke.enabled = false;
        ClipInfo c;
        c.inPoint = 0.0;
        c.outPoint = 5.0;
        c.duration = 5.0;
        c.speed = 1.0;
        c.shapes.append(s);
        c.cameraRaw.enabled = true;
        c.cameraRaw.exposureEv = expEv;
        c.lutFilePath = cubePath;
        c.lutIntensity = 0.85;
        tl->videoTracks().first()->addClip(c);
        return tl;
    };

    int passed = 0;

    // G1: Miss -> Populate -> Bit-exact cache hit
    {
        auto tl = makeTestTimeline(256, 144, 0.35);
        const QImage f1 = cache.renderOrFetch(tl.get(), 100000, QSize(256, 144));
        const QImage f2 = cache.renderOrFetch(tl.get(), 100000, QSize(256, 144));
        const auto st = cache.stats();
        if (!f1.isNull() && maxRgbDiff(f1, f2) == 0 && st.hits == 1 && st.misses == 1 && st.entryCount == 1) {
            qInfo() << "[wave85] G1 PASS: smart cache hit bit-exact (maxDiff=0, hits=1, misses=1)";
            ++passed;
        } else {
            qWarning() << "[wave85] G1 fail: hits=" << st.hits << "misses=" << st.misses;
        }
    }

    // G2: Parameter mutation produces distinct content-addressed key (zero stale frames)
    {
        auto tlA = makeTestTimeline(128, 72, 0.0);
        auto tlB = makeTestTimeline(128, 72, 1.5);
        const QByteArray kA = gpupipe::GpuSmartRenderCache::computeFrameKey(tlA.get(), 200000, QSize(128, 72));
        const QByteArray kB = gpupipe::GpuSmartRenderCache::computeFrameKey(tlB.get(), 200000, QSize(128, 72));
        const QImage imgA = cache.renderOrFetch(tlA.get(), 200000, QSize(128, 72));
        const QImage imgB = cache.renderOrFetch(tlB.get(), 200000, QSize(128, 72));
        if (kA != kB && maxRgbDiff(imgA, imgB) > 10) {
            qInfo() << "[wave85] G2 PASS: content-addressed key invalidates on exposure change";
            ++passed;
        } else {
            qWarning() << "[wave85] G2 fail";
        }
    }

    // G3: Dirty-range invalidation evicts only [startUs, endUs]
    {
        cache.clear();
        auto tl = makeTestTimeline(128, 72, 0.2);
        cache.renderOrFetch(tl.get(), 100000, QSize(128, 72));
        cache.renderOrFetch(tl.get(), 500000, QSize(128, 72));
        cache.renderOrFetch(tl.get(), 900000, QSize(128, 72));
        const int removed = cache.invalidateRange(400000, 600000);
        if (removed == 1 && cache.stats().entryCount == 2) {
            qInfo() << "[wave85] G3 PASS: dirty-range invalidation removed 1/3 entries cleanly";
            ++passed;
        } else {
            qWarning() << "[wave85] G3 fail: removed=" << removed << "entries=" << cache.stats().entryCount;
        }
    }

    // G4: Strict memory cap LRU eviction
    {
        gpupipe::GpuSmartRenderCache smallCache(2LL * 1024 * 1024); // 2 MB cap
        QImage block(512, 512, QImage::Format_RGBA8888); // 1 MB each
        block.fill(QColor(80, 90, 100, 255));
        for (int i = 0; i < 5; ++i)
            smallCache.insert(QByteArray("k") + QByteArray::number(i), i * 16667, block);
        const auto st = smallCache.stats();
        if (st.usedBytes <= st.maxBytes && st.entryCount == 2 && st.evictions == 3) {
            qInfo() << "[wave85] G4 PASS: LRU eviction enforced 2MB budget (entries=2, evictions=3)";
            ++passed;
        } else {
            qWarning() << "[wave85] G4 fail: used=" << st.usedBytes << "entries=" << st.entryCount << "evict=" << st.evictions;
        }
    }

    // G5: 1080p 15-frame prefetch + 60fps real-time playback simulation
    {
        cache.clear();
        auto tl = makeTestTimeline(1920, 1080, 0.4);
        const int prefetched = cache.prefetchFrames(tl.get(), 0, 15, 60.0, QSize(1920, 1080));
        const quint64 hitsBefore = cache.stats().hits;
        QElapsedTimer playTimer;
        playTimer.start();
        for (int i = 0; i < 15; ++i) {
            const qint64 tUs = static_cast<qint64>(std::llround(i * (1e6 / 60.0)));
            const QImage f = cache.renderOrFetch(tl.get(), tUs, QSize(1920, 1080));
            Q_UNUSED(f);
        }
        const double totalPlayMs = static_cast<double>(playTimer.nsecsElapsed()) / 1e6;
        const double avgMs = totalPlayMs / 15.0;
        const quint64 newHits = cache.stats().hits - hitsBefore;
        if (prefetched == 15 && newHits == 15 && avgMs < 5.0) {
            qInfo() << "[wave85] G5 PASS: 1080p 15f prefetch + 60fps playback avg="
                    << QString::number(avgMs, 'f', 3) << "ms/frame (100% cache hit)";
            ++passed;
        } else {
            qWarning() << "[wave85] G5 fail: prefetched=" << prefetched << "newHits=" << newHits << "avgMs=" << avgMs;
        }
    }

    // G6: 4K (3840x2160) cached fetch speedup vs uncached GPU render
    {
        cache.clear();
        auto tl4k = makeTestTimeline(3840, 2160, 0.3);
        QElapsedTimer tMiss, tHit;
        tMiss.start();
        const QImage fMiss = cache.renderOrFetch(tl4k.get(), 33333, QSize(3840, 2160));
        const double missMs = static_cast<double>(tMiss.nsecsElapsed()) / 1e6;
        tHit.start();
        const QImage fHit = cache.renderOrFetch(tl4k.get(), 33333, QSize(3840, 2160));
        const double hitMs = static_cast<double>(tHit.nsecsElapsed()) / 1e6;
        if (!fMiss.isNull() && !fHit.isNull() && hitMs < missMs && hitMs < 2.0) {
            qInfo() << "[wave85] G6 PASS: 4K uncached=" << QString::number(missMs, 'f', 2)
                    << "ms vs cached=" << QString::number(hitMs, 'f', 3) << "ms";
            ++passed;
        } else {
            qWarning() << "[wave85] G6 fail: missMs=" << missMs << "hitMs=" << hitMs;
        }
    }

    // G7: Multi-threaded concurrent lookup/insert stress (4 threads x 50 ops)
    {
        gpupipe::GpuSmartRenderCache mtCache(16LL * 1024 * 1024);
        QImage tile(64, 64, QImage::Format_RGBA8888);
        tile.fill(QColor(50, 100, 150, 255));
        std::vector<QThread *> threads;
        for (int th = 0; th < 4; ++th) {
            QThread *worker = QThread::create([&, th]() {
                for (int i = 0; i < 50; ++i) {
                    const QByteArray key = QByteArray("mt_") + QByteArray::number(th) + "_" + QByteArray::number(i % 10);
                    mtCache.insert(key, i * 1000, tile);
                    QImage out;
                    mtCache.lookup(key, &out);
                }
            });
            worker->start();
            threads.push_back(worker);
        }
        for (QThread *w : threads) {
            w->wait();
            delete w;
        }
        if (mtCache.stats().hits >= 150 && mtCache.stats().usedBytes <= mtCache.stats().maxBytes) {
            qInfo() << "[wave85] G7 PASS: 4-thread concurrent cache stress (hits=" << mtCache.stats().hits << ")";
            ++passed;
        } else {
            qWarning() << "[wave85] G7 fail: hits=" << mtCache.stats().hits;
        }
    }

    // G8: Clean teardown & env restore
    cache.clear();
    gpupipe::clearGpuLutCache();
    if (hadOrigEnv)
        qputenv("VEDITOR_GPU_SHADER_PIPE", origEnv);
    else
        qunsetenv("VEDITOR_GPU_SHADER_PIPE");
    if (cache.stats().entryCount == 0 && cache.stats().usedBytes == 0) {
        qInfo() << "[wave85] G8 PASS: smart cache cleared & env restored";
        ++passed;
    } else {
        qWarning() << "[wave85] G8 fail";
    }

    qInfo() << "=== Wave 85 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
