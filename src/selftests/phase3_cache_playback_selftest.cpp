// Phase 3 Track A (P3-1 構造化フレームキー + clip-stage cache + 統合メモリ予算 +
// in-flight 重複排除 / P3-2 再生キャッシュ配線の土台) の R3 独立受け入れテスト。
//
// 実装より先に SPEC の契約から作成し、ロックする。Phase 3 の公開 API
// (ClipStageCache / renderOrFetchWithFn / recommendedUnifiedBudgetBytes) が揃うまで
// このファイルはコンパイルできないので、CMakeLists.txt への追加は実装と同時に行う。
//
//   --selftest=frame-key-completeness    runFrameKeyCompletenessSelftest()
//   --selftest=cache-concurrency-stress  runCacheConcurrencyStressSelftest()
//   --selftest=cache-budget-eviction     runCacheBudgetEvictionSelftest()
//
// Timeline が QWidget のため、いずれも QApplication が必要 (needsApp = true)。
//
// 呼び出し形の前提: computeClipKey() には Timeline のクリップ型 ClipInfo を渡す。
//
// キー系の gate は「変更でキーが変わる」と「元に戻すと元のキーに戻る」を対で見る。
// 後者が無いと、呼ぶたびに違う値を返すキー (カウンタやポインタ混入) でも通ってしまう。

#include "../ProxyManager.h"
#include "../Timeline.h"
#include "../gpu/GpuShaderPipeline.h"
#include "../gpu/GpuSmartRenderCache.h"

#include <QByteArray>
#include <QColor>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDevice>
#include <QImage>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <thread>
#include <vector>

namespace {

struct Phase3Gates {
    const char *suite = "";
    int passed = 0;
    int failed = 0;

    explicit Phase3Gates(const char *name) : suite(name) {}

    void gate(const char *name, bool ok, const QString &detail = QString())
    {
        ok ? ++passed : ++failed;
        std::printf("[%s] %s %s%s%s\n", ok ? "PASS" : "FAIL", suite, name,
                    detail.isEmpty() ? "" : " : ", detail.toUtf8().constData());
        std::fflush(stdout);
    }

    int finish(int expected) const
    {
        std::printf("%s: %d passed, %d failed (expected %d gates)\n",
                    suite, passed, failed, expected);
        std::fflush(stdout);
        return (failed == 0 && passed == expected) ? 0 : 1;
    }
};

// QSettings と環境変数の両方を退避する。env は setting より優先されるので、
// ガードの生存中は env を外して setting のトグルが効く状態にする。
class GpuToggleGuard
{
public:
    GpuToggleGuard()
        : m_hadEnv(qEnvironmentVariableIsSet("VEDITOR_GPU_SHADER_PIPE"))
        , m_env(qgetenv("VEDITOR_GPU_SHADER_PIPE"))
    {
        {
            QSettings s(QStringLiteral("VSimpleEditor"), QStringLiteral("VSimpleEditor"));
            m_hadKey = s.contains(QStringLiteral("gpu/shaderPipelineEnabled"));
        }
        m_setting = gpupipe::gpuShaderPipeSettingEnabled();
        qunsetenv("VEDITOR_GPU_SHADER_PIPE");
    }

    ~GpuToggleGuard()
    {
        gpupipe::setGpuShaderPipeSettingEnabled(m_setting);
        if (!m_hadKey) {
            QSettings s(QStringLiteral("VSimpleEditor"), QStringLiteral("VSimpleEditor"));
            s.remove(QStringLiteral("gpu/shaderPipelineEnabled"));
            s.sync();
        }
        if (m_hadEnv)
            qputenv("VEDITOR_GPU_SHADER_PIPE", m_env);
        else
            qunsetenv("VEDITOR_GPU_SHADER_PIPE");
    }

    GpuToggleGuard(const GpuToggleGuard &) = delete;
    GpuToggleGuard &operator=(const GpuToggleGuard &) = delete;

private:
    bool m_hadEnv = false;
    QByteArray m_env;
    bool m_hadKey = false;
    bool m_setting = false;
};

class ProxyModeGuard
{
public:
    ProxyModeGuard() : m_original(ProxyManager::instance().isProxyMode()) {}
    ~ProxyModeGuard() { ProxyManager::instance().setProxyMode(m_original); }
    ProxyModeGuard(const ProxyModeGuard &) = delete;
    ProxyModeGuard &operator=(const ProxyModeGuard &) = delete;

private:
    bool m_original = false;
};

bool writeBytes(const QString &path, const QByteArray &bytes, const QDateTime &mtime)
{
    {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return false;
        if (f.write(bytes) != bytes.size())
            return false;
    }
    // close 後に mtime を固定する (書き込みの flush で上書きされないように)。
    QFile f(path);
    if (!f.open(QIODevice::ReadWrite))
        return false;
    return f.setFileTime(mtime, QFileDevice::FileModificationTime);
}

QByteArray cubeBytes(bool inverted)
{
    QByteArray out("LUT_3D_SIZE 2\n");
    if (inverted)
        out += "# rewritten LUT: inverted table, different size\n";
    for (int b = 0; b < 2; ++b) {
        for (int g = 0; g < 2; ++g) {
            for (int r = 0; r < 2; ++r) {
                const int vr = inverted ? 1 - r : r;
                const int vg = inverted ? 1 - g : g;
                const int vb = inverted ? 1 - b : b;
                out += QByteArray::number(vr) + ".0 " + QByteArray::number(vg) + ".0 "
                     + QByteArray::number(vb) + ".0\n";
            }
        }
    }
    return out;
}

// 実サイズの 3D LUT (恒等変換)。33^3 は約 1 MiB、65^3 は約 7 MiB になる。
QByteArray identityCubeBytes(int n)
{
    QByteArray out = QByteArray("LUT_3D_SIZE ") + QByteArray::number(n) + '\n';
    out.reserve(out.size() + static_cast<qsizetype>(n) * n * n * 27);
    const double scale = 1.0 / (n - 1);
    for (int b = 0; b < n; ++b) {
        for (int g = 0; g < n; ++g) {
            for (int r = 0; r < n; ++r) {
                out += QByteArray::number(r * scale, 'f', 6) + ' '
                     + QByteArray::number(g * scale, 'f', 6) + ' '
                     + QByteArray::number(b * scale, 'f', 6) + '\n';
            }
        }
    }
    return out;
}

ClipInfo makeMediaClip(const QString &sourcePath, const QString &lutPath)
{
    ClipInfo c;
    c.filePath = sourcePath;
    c.displayName = QStringLiteral("phase3");
    c.duration = 5.0;
    c.inPoint = 0.0;
    c.outPoint = 5.0;
    c.speed = 1.0;
    c.opacity = 0.9;
    c.colorCorrection.brightness = 5.0;
    c.colorCorrection.contrast = 3.0;
    c.effects.append(VideoEffect::createBlur(5.0));
    c.lutFilePath = lutPath;
    c.lutIntensity = 0.8;

    KeyframeTrack kf(QStringLiteral("opacity"), 1.0);
    kf.addKeyframe(0.0, 1.0);
    kf.addKeyframe(4.0, 0.5);
    c.keyframes.addTrack(kf);
    return c;
}

Mask baseMask()
{
    Mask m;
    m.shape = MaskShape::Rectangle;
    m.rect = QRectF(0.1, 0.1, 0.5, 0.5);
    return m;
}

void setEffectMask(ClipInfo &c, const Mask &m)
{
    MaskSystem ms;
    ms.addMask(m);
    c.effects[0].mask = ms;
}

bool identicalImages(const QImage &a, const QImage &b)
{
    if (a.isNull() || b.isNull() || a.size() != b.size() || a.format() != b.format())
        return false;
    const size_t rowBytes = static_cast<size_t>(a.width()) * static_cast<size_t>(a.depth()) / 8;
    for (int y = 0; y < a.height(); ++y) {
        if (std::memcmp(a.constScanLine(y), b.constScanLine(y), rowBytes) != 0)
            return false;
    }
    return true;
}

QImage patternImage(int w, int h, int seed)
{
    QImage img(w, h, QImage::Format_RGBA8888);
    for (int y = 0; y < h; ++y) {
        uchar *line = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            line[x * 4 + 0] = static_cast<uchar>((x + seed * 17) & 0xff);
            line[x * 4 + 1] = static_cast<uchar>((y + seed * 31) & 0xff);
            line[x * 4 + 2] = static_cast<uchar>((x + y + seed) & 0xff);
            line[x * 4 + 3] = 255;
        }
    }
    return img;
}

// deadlock した thread は join できないので、時間切れはプロセスごと FAIL で落とす。
void abortOnDeadlock(const std::atomic<int> &done, int expected, int timeoutMs, const char *what)
{
    const auto limit = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (done.load() < expected) {
        if (std::chrono::steady_clock::now() > limit) {
            std::printf("[FAIL] %s: deadlock/hang (%d of %d workers finished in %d ms)\n",
                        what, done.load(), expected, timeoutMs);
            std::fflush(stdout);
            std::_Exit(1);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

} // namespace

int runFrameKeyCompletenessSelftest()
{
    Phase3Gates t("frame-key-completeness");

    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        t.gate("setup temporary dir", false);
        return t.finish(3);
    }
    const QString lutPath = tmp.path() + QStringLiteral("/grade.cube");
    const QString srcPath = tmp.path() + QStringLiteral("/source.mp4");
    const QDateTime mtime0 = QDateTime::currentDateTimeUtc().addSecs(-3600);
    const QDateTime mtime1 = mtime0.addSecs(120);
    if (!writeBytes(lutPath, cubeBytes(false), mtime0)
        || !writeBytes(srcPath, QByteArray(4096, 'a'), mtime0)) {
        t.gate("setup fixture files", false);
        return t.finish(3);
    }

    const qint64 timeUs = 1000000;
    const QSize outSize(320, 180);

    // G1: 決定性と速度 (20 クリップが同時刻に有効。ソースは 20 個の別ファイル、
    // LUT は実サイズの 33^3 / 65^3)
    {
        const QString lut33Path = tmp.path() + QStringLiteral("/g1_33.cube");
        const QString lut65Path = tmp.path() + QStringLiteral("/g1_65.cube");
        const QByteArray lut33 = identityCubeBytes(33);
        const QByteArray lut65 = identityCubeBytes(65);
        bool fixtures = lut33.size() > 900 * 1000 && lut65.size() > 7 * 1000 * 1000
            && writeBytes(lut33Path, lut33, mtime0) && writeBytes(lut65Path, lut65, mtime0);

        constexpr int kSourceBytes = 64 * 1024;
        QStringList sources;
        for (int i = 0; i < 20; ++i) {
            const QString path = tmp.path() + QStringLiteral("/g1_source_%1.mp4").arg(i);
            fixtures = fixtures
                && writeBytes(path, QByteArray(kSourceBytes, static_cast<char>('A' + i)), mtime0);
            sources << path;
        }
        if (!fixtures) {
            t.gate("setup G1 fixture files", false);
            return t.finish(3);
        }

        Timeline tl;
        while (tl.videoTracks().size() < 20)
            tl.addVideoTrack(false);

        for (int i = 0; i < 20; ++i) {
            ClipInfo c = makeMediaClip(sources.at(i), (i % 2 == 0) ? lut33Path : lut65Path);
            c.colorCorrection.brightness = i;
            c.colorCorrection.saturation = i * 2;
            c.colorCorrection.logShadowR = 0.01 * i;
            c.effects[0].param1 = 1.0 + i;
            if (i % 3 == 0)
                c.effects.append(VideoEffect::createSepia(0.5));
            if (i % 4 == 0)
                c.effects.append(VideoEffect::createVignette(0.4, 0.7));
            tl.videoTracks().at(i)->setClips({c});
        }

        auto key = [&]() {
            return gpupipe::GpuSmartRenderCache::computeFrameKey(&tl, timeUs, outSize);
        };
        // ウォームアップ 2 回 (1 回目は内容を読み、2 回目以降はハッシュのキャッシュを使う)。
        const QByteArray k1 = key();
        const QByteArray k2 = key();

        std::vector<double> ms;
        bool stable = true;
        for (int i = 0; i < 50; ++i) {
            QElapsedTimer timer;
            timer.start();
            const QByteArray k = key();
            ms.push_back(static_cast<double>(timer.nsecsElapsed()) / 1e6);
            stable = stable && (k == k1);
        }
        std::sort(ms.begin(), ms.end());
        const double p95 = ms[47]; // nearest-rank: ceil(0.95 * 50) = 48 番目

        // 20 本目まで実際にキーへ入っていることを確認する (速度 gate の空振り防止)。
        QVector<ClipInfo> last = tl.videoTracks().at(19)->clips();
        last[0].colorCorrection.brightness += 1.0;
        tl.videoTracks().at(19)->setClips(last);
        const QByteArray edited = key();
        const bool lastCounts = edited != k1;

        // キャッシュ済みのファイルを同じ size で書き換え、mtime の変化を一度見せたあと元の
        // 時刻に戻す。キー上の size / mtime は書き換え前と同じなので、別キーになるのは
        // 内容ハッシュが読み直されたときだけ。
        bool rewritten = writeBytes(sources.at(7), QByteArray(kSourceBytes, 'z'), mtime1);
        rewritten = rewritten && !key().isEmpty()
            && writeBytes(sources.at(7), QByteArray(kSourceBytes, 'z'), mtime0);
        const bool rewriteCounts = rewritten && key() != edited;

        t.gate("G1 determinism and p95 <= 1.0 ms with 20 active clips",
               !k1.isEmpty() && k1 == k2 && stable && lastCounts && rewriteCounts && p95 <= 1.0,
               QStringLiteral("same=%1 stable=%2 lastClipCounts=%3 rewriteCounts=%4 "
                              "p95=%5ms median=%6ms")
                   .arg(k1 == k2).arg(stable).arg(lastCounts).arg(rewriteCounts)
                   .arg(p95, 0, 'f', 3).arg(ms[25], 0, 'f', 3));
    }

    // G2: leaf ごとの変更網羅
    {
        GpuToggleGuard gpuGuard;
        gpupipe::setGpuShaderPipeSettingEnabled(false);
        ProxyModeGuard proxyGuard;

        Timeline tl;
        while (tl.videoTracks().size() < 2)
            tl.addVideoTrack(false);
        TimelineTrack *v1 = tl.videoTracks().at(0);
        TimelineTrack *v2 = tl.videoTracks().at(1);
        v1->setClips({makeMediaClip(srcPath, lutPath)});

        auto key = [&]() {
            return gpupipe::GpuSmartRenderCache::computeFrameKey(&tl, timeUs, outSize);
        };

        QStringList bad;
        int checked = 0;
        using Mut = std::function<void(ClipInfo &)>;

        // original + setup の状態と、そこに mutate を足した状態を比べる。
        auto leaf = [&](const char *name, const Mut &mutate, const Mut &setup = Mut()) {
            ++checked;
            const QVector<ClipInfo> original = v1->clips();
            const QByteArray originalKey = key();

            QVector<ClipInfo> from = original;
            if (setup)
                setup(from[0]);
            QVector<ClipInfo> to = from;
            mutate(to[0]);

            v1->setClips(from);
            const QByteArray before = key();
            v1->setClips(to);
            const QByteArray after = key();
            v1->setClips(from);
            const QByteArray again = key();
            v1->setClips(original);
            const QByteArray restored = key();

            if (before.isEmpty() || before == after)
                bad << QStringLiteral("%1(unchanged)").arg(QLatin1String(name));
            if (again != before || restored != originalKey)
                bad << QStringLiteral("%1(unstable)").arg(QLatin1String(name));
        };
        auto expect = [&](const char *name, bool ok) {
            ++checked;
            if (!ok)
                bad << QLatin1String(name);
        };

        // Log wheels / HueSatWarp
        leaf("logShadowR", [](ClipInfo &c) { c.colorCorrection.logShadowR = 0.25; });
        leaf("logMidG", [](ClipInfo &c) { c.colorCorrection.logMidG = -0.25; });
        leaf("logHighB", [](ClipInfo &c) { c.colorCorrection.logHighB = 0.5; });
        leaf("hueSatWarp.hueShiftDeg[0][0]",
             [](ClipInfo &c) { c.colorCorrection.hueSatWarp.hueShiftDeg[0][0] = 15.0f; });
        leaf("hueSatWarp.satScale[1][2]",
             [](ClipInfo &c) { c.colorCorrection.hueSatWarp.satScale[1][2] = 1.5f; });

        // effect mask / clip mask
        leaf("effectMask.add", [](ClipInfo &c) { setEffectMask(c, baseMask()); });
        const Mut withMask = [](ClipInfo &c) { setEffectMask(c, baseMask()); };
        leaf("effectMask.shape", [](ClipInfo &c) {
            Mask m = baseMask();
            m.shape = MaskShape::Ellipse;
            setEffectMask(c, m);
        }, withMask);
        leaf("effectMask.rect", [](ClipInfo &c) {
            Mask m = baseMask();
            m.rect = QRectF(0.2, 0.1, 0.5, 0.5);
            setEffectMask(c, m);
        }, withMask);
        leaf("effectMask.inverted", [](ClipInfo &c) {
            Mask m = baseMask();
            m.inverted = true;
            setEffectMask(c, m);
        }, withMask);
        leaf("clip.maskSystem", [](ClipInfo &c) { c.maskSystem.addMask(baseMask()); });

        // 基本パラメータ / trim / position
        leaf("opacity", [](ClipInfo &c) { c.opacity = 0.5; });
        leaf("brightness", [](ClipInfo &c) { c.colorCorrection.brightness = 20.0; });
        leaf("contrast", [](ClipInfo &c) { c.colorCorrection.contrast = 20.0; });
        leaf("effect.param1", [](ClipInfo &c) { c.effects[0].param1 = 9.0; });
        leaf("trim.inPoint", [](ClipInfo &c) { c.inPoint = 0.5; });
        leaf("trim.outPoint", [](ClipInfo &c) { c.outPoint = 4.0; });
        leaf("position.leadInSec", [](ClipInfo &c) { c.leadInSec = 0.25; });
        leaf("position.videoDx", [](ClipInfo &c) { c.videoDx = 0.1; });
        leaf("position.videoDy", [](ClipInfo &c) { c.videoDy = 0.1; });

        // 構造化ハッシュへの置き換えで落としてはいけない leaf
        leaf("blendMode", [](ClipInfo &c) { c.blendMode = BlendMode::Multiply; });
        leaf("cameraRaw.exposureEv", [](ClipInfo &c) {
            c.cameraRaw.enabled = true;
            c.cameraRaw.exposureEv = 1.0;
        });
        leaf("hslSecondary.liftR", [](ClipInfo &c) {
            c.hslSecondary.enabled = true;
            c.hslSecondary.liftR = 0.2;
        });
        leaf("hslSecondary.softness", [](ClipInfo &c) { c.hslSecondary.softness = 25.0; },
             [](ClipInfo &c) {
                 c.hslSecondary.enabled = true;
                 c.hslSecondary.liftR = 0.2;
             });
        const Mut withCurves = [](ClipInfo &c) {
            auto pts = ClipCurveData::identityEditorPoints();
            pts[ClipCurveData::ChannelLuma].insert(1, QPointF(128.0, 150.0));
            c.colorCurves.points = pts;
        };
        leaf("colorCurves.point", [](ClipInfo &c) {
            c.colorCurves.points[ClipCurveData::ChannelLuma][1] = QPointF(128.0, 90.0);
        }, withCurves);
        leaf("keyframe.value", [](ClipInfo &c) {
            c.keyframes.track(QStringLiteral("opacity"))->setKeyframeValue(1, 0.25);
        });
        leaf("textOverlay.text", [](ClipInfo &c) {
            EnhancedTextOverlay o = c.textManager.overlays().at(0);
            o.text = QStringLiteral("after");
            c.textManager.updateOverlay(0, o);
        }, [](ClipInfo &c) {
            EnhancedTextOverlay o;
            o.text = QStringLiteral("before");
            c.textManager.addOverlay(o);
        });

        // color management state
        leaf("colorMeta.isHdr", [](ClipInfo &c) { c.colorMeta.isHdr = true; });
        leaf("colorMeta.bitDepth", [](ClipInfo &c) { c.colorMeta.bitDepth = 10; });

        // isAdjustment クリップを上のトラックに置く / 変える
        {
            const QByteArray base = key();
            ClipInfo adj;
            adj.duration = 5.0;
            adj.outPoint = 5.0;
            adj.isAdjustment = true;
            adj.effects.append(VideoEffect::createBlur(3.0));
            v2->setClips({adj});
            const QByteArray added = key();
            expect("adjustmentClip.add", added != base);

            QVector<ClipInfo> clips = v2->clips();
            clips[0].colorCorrection.logShadowR = 0.3;
            v2->setClips(clips);
            const QByteArray graded = key();
            expect("adjustmentClip.logShadowR", graded != added && graded != base);

            clips[0].effects[0].enabled = false;
            v2->setClips(clips);
            expect("adjustmentClip.effectEnabled", key() != graded);

            v2->setClips({});
            expect("adjustmentClip.remove restores", key() == base);
        }

        // Timeline の AdjustmentLayer (クリップではない方)
        {
            const QByteArray base = key();
            AdjustmentLayer layer;
            layer.timelineStartUs = 0;
            layer.timelineEndUs = 5000000;
            layer.trackIndex = 1;
            layer.gradingEnabled = false;
            const int id = tl.addAdjustmentLayer(layer);

            layer.gradingEnabled = true;
            layer.lift[0] = 20.0;
            tl.updateAdjustmentLayer(id, layer);
            const QByteArray enabled = key();
            expect("adjustmentLayer.enabled", enabled != base);

            layer.gain[1] = 10.0;
            tl.updateAdjustmentLayer(id, layer);
            expect("adjustmentLayer.modified", key() != enabled);

            tl.removeAdjustmentLayer(id);
            expect("adjustmentLayer.remove restores", key() == base);
        }

        // LUT ファイルの書き換え (パスは同じ)
        {
            const QByteArray before = key();
            const bool wrote = writeBytes(lutPath, cubeBytes(true), mtime1);
            const QByteArray after = key();
            expect("lut.fileRewritten", wrote && after != before);
            expect("lut.fileFixtureRestored", writeBytes(lutPath, cubeBytes(false), mtime0));
        }

        // source file fingerprint (パスは同じ)
        {
            const QByteArray before = key();
            const bool wrote = writeBytes(srcPath, QByteArray(8192, 'b'), mtime1);
            const QByteArray after = key();
            expect("source.fileRewritten", wrote && after != before);
            expect("source.fileFixtureRestored",
                   writeBytes(srcPath, QByteArray(4096, 'a'), mtime0));
        }

        // GPU toggle
        {
            gpupipe::setGpuShaderPipeSettingEnabled(false);
            const bool offEffective = !gpupipe::gpuShaderPipeEnabled();
            const QByteArray off = key();
            gpupipe::setGpuShaderPipeSettingEnabled(true);
            const bool onEffective = gpupipe::gpuShaderPipeEnabled();
            const QByteArray on = key();
            gpupipe::setGpuShaderPipeSettingEnabled(false);
            expect("gpuToggle", offEffective && onEffective && on != off);
            expect("gpuToggle.restores", key() == off);
        }

        // proxy mode
        {
            ProxyManager::instance().setProxyMode(false);
            const QByteArray off = key();
            ProxyManager::instance().setProxyMode(true);
            const QByteArray on = key();
            ProxyManager::instance().setProxyMode(false);
            expect("proxyMode", on != off);
            expect("proxyMode.restores", key() == off);
        }

        t.gate("G2 every leaf mutation changes computeFrameKey", bad.isEmpty(),
               QStringLiteral("checked=%1 failed=[%2]").arg(checked).arg(bad.join(QStringLiteral(", "))));
    }

    // G3: ClipStageCache のキー感度と同一性
    {
        const ClipInfo base = makeMediaClip(srcPath, lutPath);
        const qint64 ptsUs = 500000;

        auto clipKey = [&](const ClipInfo &c, qint64 pts, const QSize &size, bool gpu, bool proxy) {
            return gpupipe::ClipStageCache::computeClipKey(c, pts, size, gpu, proxy);
        };
        const QByteArray k0 = clipKey(base, ptsUs, outSize, false, false);
        const ClipInfo copy = base;

        QStringList bad;
        if (k0.isEmpty())
            bad << QStringLiteral("empty");
        if (clipKey(base, ptsUs, outSize, false, false) != k0)
            bad << QStringLiteral("repeat");
        if (clipKey(copy, ptsUs, outSize, false, false) != k0)
            bad << QStringLiteral("copy");

        auto differs = [&](const char *name, const QByteArray &k) {
            if (k == k0)
                bad << QLatin1String(name);
        };
        differs("sourcePtsUs", clipKey(base, ptsUs + 33333, outSize, false, false));
        differs("outSize", clipKey(base, ptsUs, QSize(640, 360), false, false));
        differs("gpuEnabled", clipKey(base, ptsUs, outSize, true, false));
        differs("proxyMode", clipKey(base, ptsUs, outSize, false, true));

        ClipInfo c = base;
        c.colorCorrection.logShadowR = 0.25;
        differs("logShadowR", clipKey(c, ptsUs, outSize, false, false));

        c = base;
        c.colorCorrection.hueSatWarp.hueShiftDeg[0][0] = 15.0f;
        differs("hueShiftDeg", clipKey(c, ptsUs, outSize, false, false));

        c = base;
        c.colorCorrection.hueSatWarp.satScale[1][2] = 1.5f;
        differs("satScale", clipKey(c, ptsUs, outSize, false, false));

        c = base;
        c.effects[0].param1 = 9.0;
        differs("effect.param1", clipKey(c, ptsUs, outSize, false, false));

        c = base;
        setEffectMask(c, baseMask());
        differs("effectMask", clipKey(c, ptsUs, outSize, false, false));

        if (clipKey(base, ptsUs, outSize, false, false) != k0)
            bad << QStringLiteral("unstable-after-mutations");

        t.gate("G3 ClipStageCache key sensitivity and parity", bad.isEmpty(),
               QStringLiteral("failed=[%1]").arg(bad.join(QStringLiteral(", "))));
    }

    return t.finish(3);
}

int runCacheConcurrencyStressSelftest()
{
    Phase3Gates t("cache-concurrency-stress");

    constexpr int kWorkers = 8;
    constexpr int kKeys = 64;
    constexpr qint64 kBudget = 32LL * 1024 * 1024;

    std::vector<QImage> images;
    images.reserve(kKeys);
    for (int k = 0; k < kKeys; ++k) {
        QImage img(512, 512, QImage::Format_RGBA8888); // 1 MiB: 64 枚で予算の 2 倍
        img.fill(QColor(k, 255 - k, 7, 255));
        images.push_back(img);
    }

    gpupipe::GpuSmartRenderCache cache(kBudget);
    std::atomic<int> done{0};
    std::atomic<int> corrupt{0};
    std::atomic<long long> ops{0};
    std::atomic<long long> hits{0};

    auto withinBounds = [&]() {
        const gpupipe::SmartCacheStats st = cache.stats();
        return st.usedBytes >= 0 && st.usedBytes <= st.maxBytes && st.entryCount >= 0;
    };

    // G1: 8 threads x 1.5 s
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    std::vector<std::thread> workers;
    for (int w = 0; w < kWorkers; ++w) {
        workers.emplace_back([&, w]() {
            std::mt19937 rng(1234u + static_cast<unsigned>(w));
            while (std::chrono::steady_clock::now() < deadline) {
                const int op = static_cast<int>(rng() % 1000);
                const int k = static_cast<int>(rng() % kKeys);
                const QByteArray key = QByteArray("stress-") + QByteArray::number(k);
                const qint64 timeUs = static_cast<qint64>(k) * 16667;
                if (op < 1) {
                    cache.clear();
                } else if (op < 50) {
                    cache.invalidateRange(timeUs, timeUs + 4 * 16667);
                } else if (op < 525) {
                    cache.insert(key, timeUs, images[static_cast<size_t>(k)]);
                } else {
                    QImage out;
                    if (cache.lookup(key, &out)) {
                        ++hits;
                        const QColor want(k, 255 - k, 7, 255);
                        if (out.width() != 512 || out.height() != 512
                            || out.pixelColor(0, 0) != want || out.pixelColor(511, 511) != want)
                            ++corrupt;
                    }
                }
                ++ops;
            }
            ++done;
        });
    }

    bool boundsDuringRun = true;
    const auto monitorLimit = deadline + std::chrono::seconds(20);
    while (done.load() < kWorkers && std::chrono::steady_clock::now() < monitorLimit) {
        boundsDuringRun = withinBounds() && boundsDuringRun;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    abortOnDeadlock(done, kWorkers, 1000, "cache-concurrency-stress G1");
    for (std::thread &th : workers)
        th.join();

    t.gate("G1 8-thread random lookup/insert/invalidate/clear survives",
           ops.load() > 0 && hits.load() > 0 && corrupt.load() == 0,
           QStringLiteral("ops=%1 hits=%2 corrupt=%3")
               .arg(ops.load()).arg(hits.load()).arg(corrupt.load()));

    // G2: 予算と後始末
    {
        const bool boundsAfterJoin = withinBounds();
        for (int k = 0; k < 4; ++k)
            cache.insert(QByteArray("tail-") + QByteArray::number(k), k, images[static_cast<size_t>(k)]);
        const bool filled = cache.stats().usedBytes > 0 && withinBounds();
        cache.clear();
        const gpupipe::SmartCacheStats st = cache.stats();
        t.gate("G2 byte accounting stays within budget and clear() zeroes it",
               boundsDuringRun && boundsAfterJoin && filled
                   && st.usedBytes == 0 && st.entryCount == 0,
               QStringLiteral("during=%1 afterJoin=%2 filled=%3 used=%4 entries=%5")
                   .arg(boundsDuringRun).arg(boundsAfterJoin).arg(filled)
                   .arg(st.usedBytes).arg(st.entryCount));
    }

    // G3: 同一キーの同時 miss は renderFn を 1 回だけ呼ぶ
    {
        gpupipe::GpuSmartRenderCache dedup(kBudget);
        const QByteArray key("dedup-same-key");
        const QImage expected = patternImage(64, 64, 5);
        std::atomic<int> renderCount{0};
        const std::function<QImage()> renderFn = [&]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            ++renderCount;
            return patternImage(64, 64, 5);
        };

        std::mutex mutex;
        std::condition_variable cv;
        int waiting = 0;
        std::atomic<int> finished{0};
        std::vector<QImage> results(kWorkers);
        std::vector<std::thread> threads;
        for (int w = 0; w < kWorkers; ++w) {
            threads.emplace_back([&, w]() {
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    if (++waiting == kWorkers)
                        cv.notify_all();
                    else
                        cv.wait(lock, [&]() { return waiting == kWorkers; });
                }
                results[static_cast<size_t>(w)] = dedup.renderOrFetchWithFn(key, 1000000, renderFn);
                ++finished;
            });
        }
        abortOnDeadlock(finished, kWorkers, 10000, "cache-concurrency-stress G3");
        for (std::thread &th : threads)
            th.join();

        int same = 0;
        for (const QImage &img : results)
            same += identicalImages(img, expected) ? 1 : 0;
        const int concurrentRenders = renderCount.load();

        // 完了後の再取得はキャッシュから返る。
        const QImage again = dedup.renderOrFetchWithFn(key, 1000000, renderFn);

        t.gate("G3 concurrent misses on one key render exactly once",
               same == kWorkers && concurrentRenders == 1
                   && identicalImages(again, expected) && renderCount.load() == 1,
               QStringLiteral("identical=%1/8 concurrentRenders=%2 totalRenders=%3")
                   .arg(same).arg(concurrentRenders).arg(renderCount.load()));
    }

    return t.finish(3);
}

int runCacheBudgetEvictionSelftest()
{
    Phase3Gates t("cache-budget-eviction");

    constexpr qint64 kBudget = 2LL * 1024 * 1024;

    // G1: LRU eviction と統合予算の下限
    {
        gpupipe::GpuSmartRenderCache cache(kBudget);
        bool bounded = true;
        for (int i = 0; i < 20; ++i) {
            cache.insert(QByteArray("budget-") + QByteArray::number(i), i * 16667,
                         patternImage(512, 256, i)); // 512 KiB
            const qint64 used = cache.stats().usedBytes;
            bounded = bounded && used >= 0 && used <= kBudget;
        }
        QImage newest;
        const bool newestKept = cache.lookup(QByteArray("budget-19"), &newest)
            && identicalImages(newest, patternImage(512, 256, 19));
        const bool oldestGone = !cache.lookup(QByteArray("budget-0"), nullptr);
        const gpupipe::SmartCacheStats st = cache.stats();
        const qint64 unified = gpupipe::GpuSmartRenderCache::recommendedUnifiedBudgetBytes();
        t.gate("G1 2 MiB budget is enforced and unified budget >= 128 MiB",
               bounded && st.evictions > 0 && newestKept && oldestGone
                   && unified >= 128LL * 1024 * 1024,
               QStringLiteral("bounded=%1 evictions=%2 newestKept=%3 oldestGone=%4 unified=%5")
                   .arg(bounded).arg(st.evictions).arg(newestKept).arg(oldestGone).arg(unified));
    }

    // G2: 予算より大きい 1 枚はキャッシュしない
    {
        const QImage huge = patternImage(1024, 1024, 3); // 4 MiB

        gpupipe::GpuSmartRenderCache frames(kBudget);
        frames.insert(QByteArray("huge"), 0, huge);
        QImage out;
        const bool frameHit = frames.lookup(QByteArray("huge"), &out);
        const qint64 frameUsed = frames.stats().usedBytes;

        gpupipe::ClipStageCache clips(kBudget);
        clips.insert(QByteArray("huge"), huge);
        const bool clipHit = clips.lookup(QByteArray("huge"), &out);
        const qint64 clipUsed = clips.stats().usedBytes;

        t.gate("G2 oversized image is not cached",
               !frameHit && frameUsed >= 0 && frameUsed <= kBudget
                   && !clipHit && clipUsed >= 0 && clipUsed <= kBudget,
               QStringLiteral("frameHit=%1 frameUsed=%2 clipHit=%3 clipUsed=%4")
                   .arg(frameHit).arg(frameUsed).arg(clipHit).arg(clipUsed));
    }

    // G3: ClipStageCache のランダムアクセス一致と eviction
    {
        constexpr int kFrames = 16; // 256 KiB x 16 = 予算の 2 倍
        const QSize size(256, 256);
        gpupipe::ClipStageCache cache(kBudget);
        const ClipInfo clip = makeMediaClip(QStringLiteral("phase3-budget-source.mp4"), QString());

        std::vector<QByteArray> keys;
        std::set<QByteArray> distinct;
        for (int i = 0; i < kFrames; ++i) {
            keys.push_back(gpupipe::ClipStageCache::computeClipKey(
                clip, i * 33333LL, size, false, false));
            distinct.insert(keys.back());
        }

        std::mt19937 rng(99u);
        int hit = 0;
        int miss = 0;
        int mismatch = 0;
        bool bounded = true;
        for (int i = 0; i < 100; ++i) {
            const int idx = static_cast<int>(rng() % kFrames);
            const QByteArray &key = keys[static_cast<size_t>(idx)];
            const QImage expected = patternImage(size.width(), size.height(), idx);
            QImage out;
            if (cache.lookup(key, &out)) {
                ++hit;
                if (!identicalImages(out, expected))
                    ++mismatch;
            } else {
                ++miss;
                cache.insert(key, expected);
                QImage back;
                if (!cache.lookup(key, &back) || !identicalImages(back, expected))
                    ++mismatch;
            }
            const qint64 used = cache.stats().usedBytes;
            bounded = bounded && used >= 0 && used <= kBudget;
        }
        const quint64 evictions = cache.stats().evictions;

        // キャッシュ済みの状態でクリップを変えると、新キーは miss する。
        const qint64 pts = 3 * 33333LL;
        cache.insert(keys[3], patternImage(size.width(), size.height(), 3));
        const bool cachedBefore = cache.lookup(keys[3], nullptr);

        ClipInfo changed = clip;
        changed.colorCorrection.brightness += 10.0;
        const bool brightnessMiss = !cache.lookup(
            gpupipe::ClipStageCache::computeClipKey(changed, pts, size, false, false), nullptr);
        changed = clip;
        changed.colorCorrection.logShadowR = 0.25;
        const bool logMiss = !cache.lookup(
            gpupipe::ClipStageCache::computeClipKey(changed, pts, size, false, false), nullptr);

        cache.clear();
        const gpupipe::SmartCacheStats cleared = cache.stats();

        t.gate("G3 ClipStageCache random-access parity, eviction and clean miss",
               static_cast<int>(distinct.size()) == kFrames && hit > 0 && miss > 0
                   && mismatch == 0 && bounded && evictions > 0 && cachedBefore
                   && brightnessMiss && logMiss
                   && cleared.usedBytes == 0 && cleared.entryCount == 0,
               QStringLiteral("distinct=%1 hit=%2 miss=%3 mismatch=%4 bounded=%5 evictions=%6 "
                              "cachedBefore=%7 brightnessMiss=%8 logMiss=%9")
                   .arg(distinct.size()).arg(hit).arg(miss).arg(mismatch).arg(bounded)
                   .arg(evictions).arg(cachedBefore).arg(brightnessMiss).arg(logMiss));
    }

    return t.finish(3);
}
