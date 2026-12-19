// Phase 2 Track A (P2-1 parallelRows・GaussianBlur 分割 / P2-2 RGBA8888 統一)
// R3 独立受け入れテスト。
//
// 最適化実装より先に SPEC の契約から作成し、ロックする。正解は最適化対象外の
// スカラー参照実装 veditor_ref (VideoEffectRef.cpp) と、ワーカー幅 1 の出力。
//
// applyBlur / applyGaussianBlur / applyBloom などは private のため、すべて
// VideoEffectProcessor::applyEffect / veditor_ref::applyEffect を経由して呼ぶ。

#include "SelftestRegistry.h"

#include "../CreativeEffects.h"
#include "../VideoEffect.h"
#include "../VideoEffectRef.h"

#include <QImage>
#include <QString>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace {

struct Tally {
    int passed = 0;
    int failed = 0;

    void gate(const char *name, bool ok, const QString &detail = QString())
    {
        if (ok)
            ++passed;
        else
            ++failed;
        std::printf("[%s] %s%s%s\n", ok ? "PASS" : "FAIL", name,
                    detail.isEmpty() ? "" : " : ", detail.toUtf8().constData());
        std::fflush(stdout);
    }

    int finish(const char *suite) const
    {
        std::printf("%s: %d passed, %d failed\n", suite, passed, failed);
        std::fflush(stdout);
        selftests::reportTally(passed, failed, 0);
        return failed == 0 ? 0 : 1;
    }
};

// 決定論的乱数 (xorshift32)。実行環境に依存しない。
struct Rng {
    std::uint32_t state;
    explicit Rng(std::uint32_t seed) : state(seed ? seed : 1u) {}
    std::uint32_t next()
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }
};

// alpha は {0, 64, 128, 255} の 4 値。RGB888 を指定した場合は alpha が落ちる。
QImage makeImage(int width, int height, QImage::Format format)
{
    static const int kAlphas[] = {0, 64, 128, 255};
    QImage image(width, height, QImage::Format_ARGB32);
    Rng rng(0x9e3779b9u ^ static_cast<std::uint32_t>(width * 4099 + height));
    for (int y = 0; y < height; ++y) {
        QRgb *line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < width; ++x) {
            const std::uint32_t noise = rng.next();
            const int r = (x * 255 / std::max(1, width - 1) + static_cast<int>(noise & 63u)) % 256;
            const int g = (y * 255 / std::max(1, height - 1) + static_cast<int>((noise >> 8) & 63u)) % 256;
            const int b = static_cast<int>((noise >> 16) & 255u);
            const int a = kAlphas[(noise >> 24) & 3u];
            line[x] = qRgba(r, g, b, a);
        }
    }
    return image.convertToFormat(format);
}

// 画素バイトの完全一致。scanline 末尾のパディングは未初期化なので比較しない。
bool sameBytes(const QImage &a, const QImage &b)
{
    if (a.isNull() || b.isNull())
        return a.isNull() == b.isNull();
    if (a.size() != b.size() || a.format() != b.format())
        return false;
    const std::size_t rowBytes =
        static_cast<std::size_t>(a.width()) * static_cast<std::size_t>(a.depth() / 8);
    for (int y = 0; y < a.height(); ++y) {
        if (std::memcmp(a.constScanLine(y), b.constScanLine(y), rowBytes) != 0)
            return false;
    }
    return true;
}

// P2-2 で出力形式が変わり得るため、veditor_ref との比較は RGBA8888 に揃えた論理画素で行う。
// 許可する 3 形式はすべて非 premultiplied で、この変換は可逆 (RGB888 は alpha=255)。
// premultiplied などの非可逆な形式と null は不一致とする。
bool samePixels(const QImage &actual, const QImage &expected)
{
    auto allowed = [](const QImage &image) {
        return !image.isNull()
            && (image.format() == QImage::Format_RGBA8888
                || image.format() == QImage::Format_RGB888
                || image.format() == QImage::Format_ARGB32);
    };
    if (!allowed(actual) || !allowed(expected))
        return false;
    return sameBytes(actual.convertToFormat(QImage::Format_RGBA8888),
                     expected.convertToFormat(QImage::Format_RGBA8888));
}

bool hasNonOpaquePixel(const QImage &image)
{
    const QImage rgba = image.convertToFormat(QImage::Format_RGBA8888);
    for (int y = 0; y < rgba.height(); ++y) {
        const uchar *line = rgba.constScanLine(y);
        for (int x = 0; x < rgba.width(); ++x) {
            if (line[x * 4 + 3] != 255)
                return true;
        }
    }
    return false;
}

QString describe(const QImage &input)
{
    return QStringLiteral("%1x%2 format=%3")
        .arg(input.width()).arg(input.height()).arg(static_cast<int>(input.format()));
}

// ワーカー幅を固定し、スコープを抜けたら auto (0) に戻す。
class WorkerWidth {
public:
    explicit WorkerWidth(int count) { videoeffect::setWorkerThreadCountForTest(count); }
    ~WorkerWidth() { videoeffect::setWorkerThreadCountForTest(0); }
    WorkerWidth(const WorkerWidth &) = delete;
    WorkerWidth &operator=(const WorkerWidth &) = delete;
};

// デッドロックは戻り値では検出できないため、時間切れなら FAIL を出して終了する。
class Watchdog {
public:
    Watchdog(const char *gate, std::chrono::seconds limit)
        : m_thread([this, gate, limit] {
              std::unique_lock<std::mutex> lock(m_mutex);
              if (!m_wake.wait_for(lock, limit, [this] { return m_done; })) {
                  std::printf("[FAIL] %s : timed out (deadlock?)\n", gate);
                  std::fflush(stdout);
                  std::_Exit(1);
              }
          })
    {
    }
    ~Watchdog()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_done = true;
        }
        m_wake.notify_all();
        m_thread.join();
    }
    Watchdog(const Watchdog &) = delete;
    Watchdog &operator=(const Watchdog &) = delete;

private:
    std::mutex m_mutex;
    std::condition_variable m_wake;
    bool m_done = false;
    std::thread m_thread; // 他のメンバーより後に初期化する
};

using ImageOp = std::function<QImage(const QImage &)>;

struct Op {
    const char *name;
    ImageOp run;
    ImageOp ref; // 参照実装が無い場合は空
};

Op effectOp(const char *name, const VideoEffect &effect)
{
    return {name,
            [effect](const QImage &in) { return VideoEffectProcessor::applyEffect(in, effect); },
            [effect](const QImage &in) { return veditor_ref::applyEffect(in, effect); }};
}

Op colorOp(const char *name, const ColorCorrection &cc)
{
    return {name,
            [cc](const QImage &in) { return VideoEffectProcessor::applyColorCorrection(in, cc); },
            [cc](const QImage &in) { return veditor_ref::applyColorCorrection(in, cc); }};
}

VideoEffect gaussianEffect(double radius)
{
    VideoEffect effect = VideoEffect::createGaussianBlur();
    effect.param1 = radius;
    return effect;
}

VideoEffect rawEffect(VideoEffectType type, double p1, double p2 = 0.0, double p3 = 0.0)
{
    VideoEffect effect;
    effect.type = type;
    effect.param1 = p1;
    effect.param2 = p2;
    effect.param3 = p3;
    return effect;
}

// LGG + Exposure + Contrast + Log + HueSatWarp。
ColorCorrection fullColorCorrection()
{
    ColorCorrection cc;
    cc.exposure = 0.6;
    cc.contrast = 25.0;
    cc.liftR = 0.15;
    cc.gammaG = -0.2;
    cc.gainB = 0.25;
    cc.logShadowR = 0.2;
    cc.logMidG = -0.15;
    cc.logHighB = 0.3;
    for (int r = 0; r < HueSatWarp::kSatRings; ++r) {
        for (int h = 0; h < HueSatWarp::kHueNodes; ++h) {
            cc.hueSatWarp.hueShiftDeg[r][h] = static_cast<float>((h % 3 - 1) * 20 + r * 5);
            cc.hueSatWarp.satScale[r][h] = 0.6f + 0.1f * static_cast<float>((h + r) % 8);
        }
    }
    return cc;
}

// --- effects-thread-invariance ----------------------------------------------

// 幅 width の parallelRows に参加したスレッド数。2 本目が来るまで最大 5 秒待つので、
// 実際に並列な実装なら呼び出し側が全チャンクを先取りしても取りこぼさない。
int observedThreads(int width)
{
    WorkerWidth guard(width);
    std::mutex mutex;
    std::condition_variable arrived;
    std::set<std::thread::id> ids;
    bool gaveUp = false;
    videoeffect::parallelRows(64, 1, [&](int, int) {
        std::unique_lock<std::mutex> lock(mutex);
        ids.insert(std::this_thread::get_id());
        arrived.notify_all();
        if (!arrived.wait_for(lock, std::chrono::seconds(5),
                              [&] { return ids.size() >= 2 || gaveUp; })) {
            gaveUp = true;
            arrived.notify_all();
        }
    });
    return static_cast<int>(ids.size());
}

bool widthInvarianceGate(QString *detail)
{
    const QImage input = makeImage(257, 131, QImage::Format_RGBA8888);
    const QImage pristine = input.copy();
    const std::vector<Op> ops = {
        colorOp("ColorCorrection", fullColorCorrection()),
        effectOp("Blur r=15", VideoEffect::createBlur(15.0)),
        effectOp("GaussianBlur r=10", gaussianEffect(10.0)),
        effectOp("Bloom", VideoEffect::createBloom(64.0, 12.0, 1.2)),
        effectOp("Glow", VideoEffect::createGlow(64.0, 10.0, 1.2)),
        effectOp("WaveWarp", VideoEffect::createWaveWarp(12.0, 80.0, 30.0)),
        effectOp("Sharpen", VideoEffect::createSharpen(1.5)),
        effectOp("FilmGrain", VideoEffect::createFilmGrain(0.3, 2, 0.5, true)),
        effectOp("Levels", VideoEffect::createLevels(20.0, 230.0, 1.3)),
        effectOp("Exposure", VideoEffect::createExposure(0.8)),
        {"CameraDofBlur 12",
         [](const QImage &in) { return creative::applyCameraDofBlur(in, 12.0); },
         ImageOp()},
    };

    std::vector<QImage> baseline;
    {
        WorkerWidth guard(1);
        if (videoeffect::workerThreadCountForTest() != 1) {
            *detail = QStringLiteral("setWorkerThreadCountForTest(1) did not take effect");
            return false;
        }
        for (const Op &op : ops) {
            const QImage out = op.run(input);
            if (out.isNull() || out.size() != input.size() || samePixels(out, input)) {
                *detail = QStringLiteral("%1: null or unchanged output (vacuous)")
                              .arg(QLatin1String(op.name));
                return false;
            }
            if (op.ref && !samePixels(out, op.ref(input))) {
                *detail = QStringLiteral("%1: width=1 differs from veditor_ref")
                              .arg(QLatin1String(op.name));
                return false;
            }
            // 共有データへの書き込みがあると後続の比較が無意味になる。
            if (!sameBytes(input, pristine)) {
                *detail = QStringLiteral("%1: input image was modified")
                              .arg(QLatin1String(op.name));
                return false;
            }
            baseline.push_back(out);
        }
    }

    for (int width : {1, 2, 3, 8, 16}) {
        if (width >= 2 && observedThreads(width) < 2) {
            *detail = QStringLiteral("width=%1 ran on a single thread (vacuous)").arg(width);
            return false;
        }
        WorkerWidth guard(width);
        if (videoeffect::workerThreadCountForTest() != width) {
            *detail = QStringLiteral("setWorkerThreadCountForTest(%1) did not take effect").arg(width);
            return false;
        }
        for (int repeat = 0; repeat < 3; ++repeat) {
            for (std::size_t i = 0; i < ops.size(); ++i) {
                if (!sameBytes(ops[i].run(input), baseline[i]) || !sameBytes(input, pristine)) {
                    *detail = QStringLiteral("%1: width=%2 repeat=%3 differs from width=1 "
                                             "or modified input")
                                  .arg(QLatin1String(ops[i].name)).arg(width).arg(repeat);
                    return false;
                }
            }
        }
    }
    return true;
}

bool nestedParallelRowsGate(QString *detail)
{
    constexpr int kOuter = 64;
    constexpr int kInner = 97;
    constexpr int kRounds = 50;
    const auto value = [](int y, int x) { return y * 1009 + x * 31 + 7; };

    WorkerWidth guard(8);
    Watchdog watchdog("G2 nested parallelRows", std::chrono::seconds(120));

    for (int round = 0; round < kRounds; ++round) {
        std::vector<int> actual(kOuter * kInner, -1);
        std::vector<std::atomic<int>> hits(kOuter * kInner);
        for (std::atomic<int> &hit : hits)
            hit.store(0);
        std::atomic<int> incomplete{0};

        videoeffect::parallelRows(kOuter, 1, [&](int yStart, int yEnd) {
            for (int y = yStart; y < yEnd; ++y) {
                videoeffect::parallelRows(kInner, 1, [&, y](int xStart, int xEnd) {
                    for (int x = xStart; x < xEnd; ++x) {
                        actual[y * kInner + x] = value(y, x);
                        ++hits[y * kInner + x];
                    }
                });
                // 内側の呼び出しは、戻った時点で全行が完了していなければならない。
                for (int x = 0; x < kInner; ++x) {
                    if (actual[y * kInner + x] != value(y, x))
                        ++incomplete;
                }
            }
        });

        if (incomplete.load() != 0) {
            *detail = QStringLiteral("round %1: inner parallelRows returned before completion")
                          .arg(round);
            return false;
        }
        for (int i = 0; i < kOuter * kInner; ++i) {
            if (hits[i].load() != 1 || actual[i] != value(i / kInner, i % kInner)) {
                *detail = QStringLiteral("round %1: index %2 executed %3 times")
                              .arg(round).arg(i).arg(hits[i].load());
                return false;
            }
        }
    }

    // parallelRows を内部で使う処理を parallelRows の中から呼ぶ。
    const QImage input = makeImage(129, 67, QImage::Format_RGBA8888);
    const std::vector<Op> ops = {
        effectOp("Blur", VideoEffect::createBlur(6.0)),
        effectOp("GaussianBlur", gaussianEffect(4.0)),
        colorOp("ColorCorrection", fullColorCorrection()),
    };
    constexpr int kJobs = 24;
    std::vector<QImage> outputs(kJobs);
    videoeffect::parallelRows(kJobs, 1, [&](int start, int end) {
        for (int i = start; i < end; ++i)
            outputs[i] = ops[i % ops.size()].run(input);
    });
    for (int i = 0; i < kJobs; ++i) {
        const Op &op = ops[i % ops.size()];
        if (!samePixels(outputs[i], op.ref(input))) {
            *detail = QStringLiteral("nested %1 job %2 differs from serial reference")
                          .arg(QLatin1String(op.name)).arg(i);
            return false;
        }
    }
    return true;
}

bool heightBoundaryGate(QString *detail)
{
    const int heights[] = {1, 15, 16, 17, 31, 32, 33, 63, 64, 65};
    const int widths[] = {1, 4, 8};
    Watchdog watchdog("G3 height boundaries", std::chrono::seconds(180));

    for (int height : heights) {
        for (int width : widths) {
            WorkerWidth guard(width);
            for (int grain : {1, 16, 1000}) {
                std::vector<std::atomic<int>> hits(height);
                for (std::atomic<int> &hit : hits)
                    hit.store(0);
                std::atomic<int> badRanges{0};
                videoeffect::parallelRows(height, grain, [&](int yStart, int yEnd) {
                    if (yStart < 0 || yEnd > height || yStart > yEnd) {
                        ++badRanges;
                        return;
                    }
                    for (int y = yStart; y < yEnd; ++y)
                        ++hits[y];
                });
                bool covered = badRanges.load() == 0;
                for (const std::atomic<int> &hit : hits)
                    covered = covered && hit.load() == 1;
                if (!covered) {
                    *detail = QStringLiteral("parallelRows coverage height=%1 grain=%2 width=%3")
                                  .arg(height).arg(grain).arg(width);
                    return false;
                }
            }
        }

        const QImage input = makeImage(61, height, QImage::Format_RGBA8888);
        const std::vector<Op> ops = {
            effectOp("Blur r=3", VideoEffect::createBlur(3.0)),
            effectOp("Blur r=20", VideoEffect::createBlur(20.0)),
            effectOp("GaussianBlur r=4", gaussianEffect(4.0)),
            colorOp("ColorCorrection", fullColorCorrection()),
        };
        for (const Op &op : ops) {
            QImage baseline;
            for (int width : widths) {
                WorkerWidth guard(width);
                const QImage out = op.run(input);
                if (width == 1) {
                    baseline = out;
                    if (!samePixels(out, op.ref(input))) {
                        *detail = QStringLiteral("%1 height=%2 width=1 differs from veditor_ref")
                                      .arg(QLatin1String(op.name)).arg(height);
                        return false;
                    }
                } else if (!sameBytes(out, baseline)) {
                    *detail = QStringLiteral("%1 height=%2 width=%3 differs from width=1")
                                  .arg(QLatin1String(op.name)).arg(height).arg(width);
                    return false;
                }
            }
        }
    }
    return true;
}

// 呼び出し側スレッドの thread_local フラグを既定以外にするケース。
// engage() が返すガードを破棄すると既定値に戻る。
struct FlagCase {
    const char *name;
    std::function<std::shared_ptr<void>()> engage;
    std::function<QImage()> run;
};

template <typename Set, typename Restore>
std::function<std::shared_ptr<void>()> engageWith(Set set, Restore restore)
{
    return [set, restore] {
        set();
        return std::shared_ptr<void>(nullptr, [restore](void *) { restore(); });
    };
}

bool threadLocalFlagGate(QString *detail)
{
    using P = VideoEffectProcessor;
    const QImage input = makeImage(257, 131, QImage::Format_RGBA8888);
    const auto effectRun = [input](const VideoEffect &effect) {
        return std::function<QImage()>(
            [input, effect] { return VideoEffectProcessor::applyEffect(input, effect); });
    };

    const VideoEffect lens = VideoEffect::createLensDistortion(0.4, 0.05, 1.0);

    VideoEffect masked = VideoEffect::createBlur(8.0);
    Mask rect;
    rect.shape = MaskShape::Rectangle;
    rect.rect = QRectF(0.1, 0.15, 0.55, 0.6);
    masked.mask.addMask(rect);

    const ColorCorrection warped = fullColorCorrection();

    const std::vector<FlagCase> cases = {
        {"TransparentEdgeFillScope",
         [] { return std::shared_ptr<void>(std::make_shared<P::TransparentEdgeFillScope>(true)); },
         effectRun(lens)},
        {"colorwarper disabled",
         engageWith([] { colorwarper::setDisabledForTest(true); },
                    [] { colorwarper::setDisabledForTest(false); }),
         [input, warped] { return VideoEffectProcessor::applyColorCorrection(input, warped); }},
        {"effect mask disabled",
         engageWith([] { P::setEffectMaskDisabledForTesting(true); },
                    [] { P::setEffectMaskDisabledForTesting(false); }),
         effectRun(masked)},
        {"lens distortion disabled",
         engageWith([] { P::setLensDistortionEnabledForTesting(false); },
                    [] { P::setLensDistortionEnabledForTesting(true); }),
         effectRun(lens)},
        {"flip disabled",
         engageWith([] { P::setFlipEnabledForTesting(false); },
                    [] { P::setFlipEnabledForTesting(true); }),
         effectRun(rawEffect(VideoEffectType::Flip, 0.0))},
        {"safe/leave color disabled",
         engageWith([] { P::setSafeLeaveColorEnabledForTesting(false); },
                    [] { P::setSafeLeaveColorEnabledForTesting(true); }),
         effectRun(VideoEffect::createLeaveColor(QColor(255, 0, 0), 15.0, 1.0))},
        {"keyers disabled",
         engageWith([] { P::setKeyersEnabledForTesting(false); },
                    [] { P::setKeyersEnabledForTesting(true); }),
         effectRun(VideoEffect::createLumaKey(0.2, 0.6, 0.05))},
        {"LogToRec709 disabled",
         engageWith([] { P::setLogToRec709EnabledForTesting(false); },
                    [] { P::setLogToRec709EnabledForTesting(true); }),
         effectRun(VideoEffect::createLogToRec709(0, 0.5, 0))},
        {"warp disabled",
         engageWith([] { P::setWarpEnabledForTesting(false); },
                    [] { P::setWarpEnabledForTesting(true); }),
         effectRun(rawEffect(VideoEffectType::WarpWave, 20.0, 3.0, 0.0))},
    };

    for (const FlagCase &flag : cases) {
        QImage plain;
        QImage flagged;
        {
            WorkerWidth guard(1);
            plain = flag.run();
            const std::shared_ptr<void> engaged = flag.engage();
            flagged = flag.run();
        }
        if (plain.isNull() || flagged.isNull() || sameBytes(plain, flagged)) {
            *detail = QStringLiteral("%1: flag had no effect (vacuous)")
                          .arg(QLatin1String(flag.name));
            return false;
        }

        WorkerWidth guard(8);
        for (int repeat = 0; repeat < 3; ++repeat) {
            {
                const std::shared_ptr<void> engaged = flag.engage();
                if (!sameBytes(flag.run(), flagged)) {
                    *detail = QStringLiteral("%1: width=8 did not propagate the flag (repeat %2)")
                                  .arg(QLatin1String(flag.name)).arg(repeat);
                    return false;
                }
            }
            // ガード解除後、ワーカーに前のフラグ値が残ってはならない。
            if (!sameBytes(flag.run(), plain)) {
                *detail = QStringLiteral("%1: flag leaked after restore (repeat %2)")
                              .arg(QLatin1String(flag.name)).arg(repeat);
                return false;
            }
        }
    }
    return true;
}

// --- gaussian-blur-parity ---------------------------------------------------

struct Size {
    int w;
    int h;
};

bool gaussianRefGate(QString *detail)
{
    const Size sizes[] = {{1, 1}, {7, 5}, {257, 131}, {640, 360}};
    const double radii[] = {0.0, 0.5, 1.0, 3.5, 10.0, 25.0, 50.0};
    const QImage::Format formats[] = {QImage::Format_RGBA8888, QImage::Format_ARGB32};

    WorkerWidth guard(8);
    int compared = 0;
    for (const Size &size : sizes) {
        for (QImage::Format format : formats) {
            const QImage input = makeImage(size.w, size.h, format);
            const QImage pristine = input.copy();
            for (double radius : radii) {
                const VideoEffect effect = gaussianEffect(radius);
                const QImage actual = VideoEffectProcessor::applyEffect(input, effect);
                const QImage expected = veditor_ref::applyEffect(input, effect);
                const bool vacuous = size.w == 640 && radius >= 1.0
                    && samePixels(expected, input);
                const bool ok = radius <= 0.0 ? sameBytes(actual, input)
                                              : samePixels(actual, expected);
                if (vacuous || !ok || !sameBytes(input, pristine)) {
                    *detail = QStringLiteral("%1 radius=%2 %3")
                                  .arg(vacuous ? QStringLiteral("vacuous")
                                               : QStringLiteral("mismatch or modified input"))
                                  .arg(radius).arg(describe(input));
                    return false;
                }
                ++compared;
            }
        }
    }
    *detail = QStringLiteral("compared=%1").arg(compared);
    return compared > 0;
}

bool gaussianThreadGate(QString *detail)
{
    const QImage::Format formats[] = {QImage::Format_RGBA8888, QImage::Format_ARGB32};
    const double radii[] = {10.0, 25.0};
    Watchdog watchdog("G2 gaussian thread invariance", std::chrono::seconds(180));

    for (QImage::Format format : formats) {
        const QImage input = makeImage(257, 131, format);
        QImage baseline[2];
        for (int width : {1, 2, 4, 8}) {
            WorkerWidth guard(width);
            // 半径を交互に切り替え、ワーカー側に古いカーネルが残る不具合を検出する。
            for (int repeat = 0; repeat < 3; ++repeat) {
                for (int i = 0; i < 2; ++i) {
                    const VideoEffect effect = gaussianEffect(radii[i]);
                    const QImage out = VideoEffectProcessor::applyEffect(input, effect);
                    const bool first = width == 1 && repeat == 0;
                    if (first)
                        baseline[i] = out;
                    const bool ok = first ? samePixels(out, veditor_ref::applyEffect(input, effect))
                                          : sameBytes(out, baseline[i]);
                    if (!ok) {
                        *detail = QStringLiteral("mismatch width=%1 radius=%2 repeat=%3 %4")
                                      .arg(width).arg(radii[i]).arg(repeat).arg(describe(input));
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

bool gaussianIdentityAndLargeGate(QString *detail)
{
    WorkerWidth guard(8);
    const QImage::Format formats[] = {
        QImage::Format_RGBA8888, QImage::Format_RGB888, QImage::Format_ARGB32};
    for (QImage::Format format : formats) {
        const QImage input = makeImage(257, 131, format);
        for (double radius : {0.0, -1.0, -50.0}) {
            const VideoEffect effect = gaussianEffect(radius);
            if (!sameBytes(VideoEffectProcessor::applyEffect(input, effect), input)) {
                *detail = QStringLiteral("radius=%1 changed input %2")
                              .arg(radius).arg(describe(input));
                return false;
            }
        }
    }

    const QImage large = makeImage(1920, 1080, QImage::Format_RGBA8888);
    const VideoEffect effect = gaussianEffect(10.0);
    const QImage actual = VideoEffectProcessor::applyEffect(large, effect);
    const QImage expected = veditor_ref::applyEffect(large, effect);
    if (samePixels(expected, large) || !samePixels(actual, expected)) {
        *detail = QStringLiteral("1080p radius=10 mismatch or vacuous");
        return false;
    }
    return true;
}

// --- clip-fx-format-parity --------------------------------------------------

bool clipStackGate(QString *detail)
{
    const ColorCorrection cc = fullColorCorrection();
    const QVector<VideoEffect> effects = {
        VideoEffect::createBlur(5.0),
        VideoEffect::createSharpen(1.5),
        VideoEffect::createVignette(0.6, 0.7),
        VideoEffect::createExposure(0.5),
        VideoEffect::createLevels(20.0, 230.0, 1.3),
        VideoEffect::createGlow(64.0, 8.0, 1.2),
        VideoEffect::createBloom(64.0, 10.0, 1.1),
        VideoEffect::createWaveWarp(12.0, 80.0, 30.0),
        gaussianEffect(4.0),
    };
    std::vector<Op> stages = {colorOp("ColorCorrection", cc)};
    static const char *const kNames[] = {"Blur", "Sharpen", "Vignette", "Exposure", "Levels",
                                         "Glow", "Bloom", "WaveWarp", "GaussianBlur"};
    for (int i = 0; i < effects.size(); ++i)
        stages.push_back(effectOp(kNames[i], effects[i]));

    WorkerWidth guard(8);
    const QImage input = makeImage(257, 131, QImage::Format_RGBA8888);
    const QImage pristine = input.copy();

    // 前段で alpha が落ちると後段の半透明経路が試されないため、各段を単独でも比較する。
    bool refKeptAlpha = false;
    for (const Op &stage : stages) {
        const QImage expected = stage.ref(input);
        if (!samePixels(stage.run(input), expected) || !sameBytes(input, pristine)) {
            *detail = QStringLiteral("isolated stage %1 mismatch or modified input")
                          .arg(QLatin1String(stage.name));
            return false;
        }
        refKeptAlpha = refKeptAlpha || hasNonOpaquePixel(expected);
    }
    if (!refKeptAlpha) {
        *detail = QStringLiteral("no stage exercised semi-transparent output (vacuous)");
        return false;
    }

    QImage actual = input;
    QImage expected = input;
    for (const Op &stage : stages) {
        actual = stage.run(actual);
        expected = stage.ref(expected);
        if (!samePixels(actual, expected)) {
            *detail = QStringLiteral("chained stage %1 mismatch").arg(QLatin1String(stage.name));
            return false;
        }
    }

    if (!samePixels(VideoEffectProcessor::applyEffectStack(input, cc, effects),
                    veditor_ref::applyEffectStack(input, cc, effects))
        || !sameBytes(input, pristine)) {
        *detail = QStringLiteral("applyEffectStack mismatch or modified input");
        return false;
    }
    return true;
}

bool pointOpsGate(QString *detail)
{
    ColorCorrection brightness;
    brightness.brightness = 20.0;
    ColorCorrection contrast;
    contrast.contrast = 30.0;
    ColorCorrection lgg;
    lgg.liftR = 0.2;
    lgg.gammaG = 0.3;
    lgg.gainB = -0.25;

    const std::vector<Op> ops = {
        effectOp("Sepia", VideoEffect::createSepia(0.8)),
        effectOp("Grayscale", VideoEffect::createGrayscale()),
        effectOp("Invert", VideoEffect::createInvert()),
        effectOp("Posterize", VideoEffect::createPosterize(4.0)),
        effectOp("Threshold", VideoEffect::createThreshold(128.0)),
        effectOp("Solarize", VideoEffect::createSolarize(128.0)),
        effectOp("Levels", VideoEffect::createLevels(20.0, 230.0, 1.3)),
        effectOp("Tint", VideoEffect::createTint(0.7, QColor(255, 180, 60))),
        effectOp("BlackWhite", VideoEffect::createBlackWhite(0.5, 0.3, 0.2)),
        effectOp("Exposure", VideoEffect::createExposure(0.8)),
        effectOp("HueSaturation", VideoEffect::createHueSaturation(40.0, 30.0, -10.0)),
        effectOp("Vignette", VideoEffect::createVignette(0.8, 0.5)),
        effectOp("BrightnessContrast", VideoEffect::createBrightnessContrast(20.0, 30.0)),
        colorOp("CC brightness", brightness),
        colorOp("CC contrast", contrast),
        colorOp("CC LGG", lgg),
    };
    const Size sizes[] = {{1, 1}, {61, 17}, {257, 131}};
    const QImage::Format formats[] = {
        QImage::Format_RGBA8888, QImage::Format_RGB888, QImage::Format_ARGB32};

    WorkerWidth guard(8);
    int compared = 0;
    for (const Size &size : sizes) {
        for (QImage::Format format : formats) {
            const QImage input = makeImage(size.w, size.h, format);
            const QImage pristine = input.copy();
            for (const Op &op : ops) {
                const QImage actual = op.run(input);
                const QImage expected = op.ref(input);
                const bool vacuous = size.w == 257 && samePixels(expected, input);
                if (vacuous || !samePixels(actual, expected) || !sameBytes(input, pristine)) {
                    *detail = QStringLiteral("%1 %2 %3")
                                  .arg(QLatin1String(op.name),
                                       vacuous ? QStringLiteral("vacuous")
                                               : QStringLiteral("mismatch or modified input"),
                                       describe(input));
                    return false;
                }
                ++compared;
            }
        }
    }
    *detail = QStringLiteral("compared=%1").arg(compared);
    return compared > 0;
}

bool concurrentCallersGate(QString *detail)
{
    constexpr int kThreads = 4;
    constexpr int kRounds = 8;
    constexpr int kOps = 4;
    const double blurRadii[kThreads] = {2.0, 5.0, 9.0, 15.0};
    const double gaussianRadii[kThreads] = {3.0, 7.0, 10.0, 13.0};

    const QImage input = makeImage(257, 131, QImage::Format_RGBA8888);
    const QImage pristine = input.copy();

    // スレッドごとに半径を変え、呼び出し間で状態が混ざる不具合を検出する。
    std::vector<std::vector<Op>> ops(kThreads);
    std::vector<std::vector<QImage>> expected(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        ops[t] = {
            colorOp("ColorCorrection", fullColorCorrection()),
            effectOp("GaussianBlur", gaussianEffect(gaussianRadii[t])),
            effectOp("Blur", VideoEffect::createBlur(blurRadii[t])),
            effectOp("Bloom", VideoEffect::createBloom(64.0, blurRadii[t] + 3.0, 1.2)),
        };
        for (const Op &op : ops[t])
            expected[t].push_back(op.ref(input));
    }

    WorkerWidth guard(8);
    Watchdog watchdog("G3 concurrent callers", std::chrono::seconds(300));
    std::atomic_bool start{false};
    std::atomic_int bad{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            for (int round = 0; round < kRounds; ++round) {
                for (int i = 0; i < kOps; ++i) {
                    const int index = (t + i) % kOps; // 各スレッドが別の処理から始める
                    if (!samePixels(ops[t][index].run(input), expected[t][index]))
                        ++bad;
                }
            }
        });
    }
    start.store(true, std::memory_order_release);
    for (std::thread &thread : threads)
        thread.join();

    if (bad.load() != 0 || !sameBytes(input, pristine)) {
        *detail = QStringLiteral("%1 mismatched outputs (or modified input)").arg(bad.load());
        return false;
    }
    return true;
}

} // namespace

int runEffectsThreadInvarianceSelftest()
{
    Tally tally;
    QString detail;
    bool ok = widthInvarianceGate(&detail);
    tally.gate("G1 output is independent of worker width and matches veditor_ref", ok, detail);
    detail.clear();
    ok = nestedParallelRowsGate(&detail);
    tally.gate("G2 nested parallelRows completes and matches serial", ok, detail);
    detail.clear();
    ok = heightBoundaryGate(&detail);
    tally.gate("G3 height boundary invariance", ok, detail);
    detail.clear();
    ok = threadLocalFlagGate(&detail);
    tally.gate("G4 caller thread_local flags propagate to workers", ok, detail);
    return tally.finish("effects-thread-invariance");
}

int runGaussianBlurParitySelftest()
{
    Tally tally;
    QString detail;
    bool ok = gaussianRefGate(&detail);
    tally.gate("G1 GaussianBlur matches veditor_ref", ok, detail);
    detail.clear();
    ok = gaussianThreadGate(&detail);
    tally.gate("G2 GaussianBlur is independent of worker width", ok, detail);
    detail.clear();
    ok = gaussianIdentityAndLargeGate(&detail);
    tally.gate("G3 identity radius and 1080p match", ok, detail);
    return tally.finish("gaussian-blur-parity");
}

int runClipFxFormatParitySelftest()
{
    Tally tally;
    QString detail;
    bool ok = clipStackGate(&detail);
    tally.gate("G1 clip FX stack matches veditor_ref with varying alpha", ok, detail);
    detail.clear();
    ok = pointOpsGate(&detail);
    tally.gate("G2 point ops match veditor_ref across formats", ok, detail);
    detail.clear();
    ok = concurrentCallersGate(&detail);
    tally.gate("G3 concurrent callers match veditor_ref", ok, detail);
    return tally.finish("clip-fx-format-parity");
}
