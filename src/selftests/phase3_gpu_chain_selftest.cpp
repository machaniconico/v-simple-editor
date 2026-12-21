// Phase 3 Track B: VRAM 常駐 GPU チェーンと本番耐性の R3 受け入れセルフテスト。
//   runGpuChainParitySelftest        (--selftest=gpu-chain-parity, 41 gates)
//     G1: identity チェーンの bit-exact (maxChannelDiff == 0)
//     G2: 非 identity の Grade / FX で alpha を保持 (alphaDiff == 0)
//     G3: runFullClipChain vs processGrade -> processFx (maxDiff <= 2, MSE <= 1.0)
//     G4: 3D LUT 単体 vs CPU LutImporter::applyLut (maxDiff <= 1)、および本番 renderFrameAt の
//         GPU on / off parity (RAW + LGG の暗部、LGG のみ、LGG + LUT。maxDiff <= 2)
//     G5: GaussianBlur (1080p、radius 10、不透明 / 半透明) の GPU vs CPU applyEffect (maxDiff <= 2)。
//         共有パイプ経由の tryGpuApplyGaussianBlur も同じ基準。cpuMs / gpuMs を出力。
//         不透明の隣の透明画素の rgb parity (sigma 0.5 / 1 / 3)、sigma < 0.5・非有限の半径の決定的な
//         辞退 (null、一過性フラグ・遮断器は不変)、過大な半径の丸め (Gauss は 50、FX の blur は 20)
//     G6: Bloom (1080p 明点、threshold 180 / radius 12 / intensity 1.2) の GPU vs CPU (maxDiff <= 2)。
//         luma709 == threshold ちょうどの画素を含む。cpuMs / gpuMs を出力。
//         半透明 / 透明を含む入力 (maxRgb <= 1、alpha 一致)、applyClipFxPack 経由の
//         GaussianBlur -> Bloom が純 CPU と一致 (maxRgb <= 1、alpha 一致。Blur は CPU に回る)
//         Bloom -> Bloom / LGG -> Bloom / LGG -> Exposure(+4) / 別々の調整クリップの Bloom -> Bloom
//         (Adj->Adj、renderFrameAt) の ±1 LSB 増幅の回帰 (純 CPU と maxRgb == 0)。
//     G7-G9: RadialBlur (Spin / Zoom), Sharpen, Vignette の CPU parity と境界条件。
//     G10-G12: Glow, 3-pass BoxBlur, Mosaic の CPU parity と境界条件。
//     G13-G16: RGBSplit, FindEdges, LensDistortion and VRAM effect chains.
//     G17-G20: DirectionalBlur, Emboss, WaveWarp and Ripple CPU parity.
//     G36-G38: Phase 11 effects (54 total), invalid parameters and 4K timing.
//     G39-G41: Phase 12 effects (59 total), invalid parameters and 4K timing.
//     G33-G35: Phase 10 effects, grade fusion, exact-input guards and 4K timing.
//     G29-G32: Color/tone, fused spatial chain, transitions and 4K timing.
//     G23-G28: Keyers, Bulge, Twirl and Vibrance CPU and timeline parity.
//     G22: Native RGBA64 precision, alpha, RAW parity and 4K timing.
//     G21: LGG / LUT and effect-chain fusion, alpha carry and device removal.
//   runGpuFallbackRobustnessSelftest (--selftest=gpu-fallback-robustness, 8 gates)
//     G1: RGBA64 は GPU を辞退し、circuit breaker に数えない
//     G1b: FP64 非対応ではフラクタル系を辞退し、パイプラインと失敗回数を維持する
//     G2: 過大サイズ / 空画像は null を返し、クラッシュしない
//     G3: device removed の注入で CPU fallback し、次の呼び出しで復帰する。本番 renderFrameAt の
//         fallback フレームは ClipStageCache に残らない
//     G3b: 一時的な GPU 失敗で描いたフレームは GpuSmartRenderCache の LRU に残らない
//     G4: 連続 3 回の失敗で circuit breaker が開き、reset まで閉じない
//     G4b: circuit breaker が開いた後の LUT クリップは GpuSmartRenderCache の LRU に入り、
//          prefetchFrames も保存できる
//     G5: 本番経路の WARP は既定で無効
//   runGpuResourceLeakSelftest       (--selftest=gpu-resource-leak, 2 gates)
//     G1: サイズを変えながら runFullClipChain を 60 回実行
//     G2: 4 個の .cube を交互に適用しても取り違えない
//
// 登録上はいずれも needsQApplication=false。parity / robustness は Timeline (QWidget) を使うので、
// QApplication が無いときだけ関数内で作る。

#include "../LutImporter.h"
#include "../Overlay.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"
#include "../color/CameraRawDevelop.h"
#include "../gpu/GpuShaderPipeline.h"
#include "../gpu/GpuSmartRenderCache.h"
#include "../playback/SsotDecodeCache.h"
#include "../VideoEffect.h"

#include <QApplication>
#include <QByteArray>
#include <QColor>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QString>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

namespace {

constexpr const char *kPipeEnv = "VEDITOR_GPU_SHADER_PIPE";

struct GateLog {
    int passed = 0;
    int failed = 0;

    void operator()(const char *id, bool ok, const QString &detail = {})
    {
        if (ok) {
            ++passed;
            std::cout << "[PASS] " << id;
        } else {
            ++failed;
            std::cout << "[FAIL] " << id;
        }
        if (!detail.isEmpty())
            std::cout << " : " << detail.toStdString();
        std::cout << "\n";
    }

    int finish(const char *name) const
    {
        std::cout << name << " summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
        return failed == 0 ? 0 : 1;
    }
};

// テストが触るプロセス全体の GPU 状態を、どの経路で抜けても元に戻す。
class GpuStateRestorer
{
public:
    GpuStateRestorer()
        : m_envWasSet(qEnvironmentVariableIsSet(kPipeEnv))
        , m_env(qgetenv(kPipeEnv))
        , m_allowWarp(gpupipe::allowWarpInProductionForTest())
    {
    }

    ~GpuStateRestorer()
    {
        gpupipe::forceGpuNoDoublesForTest(false);
        gpupipe::injectGpuDeviceRemovedForTest(false);
        gpupipe::resetGpuCircuitBreakerForTest();
        gpupipe::setAllowWarpInProductionForTest(m_allowWarp);
        gpupipe::clearGpuLutCache();
        gpupipe::ClipStageCache::instance().clear();
        if (m_envWasSet)
            qputenv(kPipeEnv, m_env);
        else
            qunsetenv(kPipeEnv);
    }

    GpuStateRestorer(const GpuStateRestorer &) = delete;
    GpuStateRestorer &operator=(const GpuStateRestorer &) = delete;

private:
    bool m_envWasSet;
    QByteArray m_env;
    bool m_allowWarp;
};

// 決定的なテスト画像: 横 / 縦グラデーション、高コントラストの縁、alpha = 0 / 64 / 128 / 255。
QImage makeTestImage(int w, int h)
{
    static constexpr uchar kAlpha[4] = {0, 64, 128, 255};
    QImage img(w, h, QImage::Format_RGBA8888);
    for (int y = 0; y < h; ++y) {
        uchar *line = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const bool checker = ((x / 8) + (y / 8)) % 2 == 0;
            const bool bar = x >= w / 2 && x < w / 2 + 3;
            line[x * 4 + 0] = bar ? 255 : static_cast<uchar>(x * 255 / std::max(1, w - 1));
            line[x * 4 + 1] = bar ? 255 : static_cast<uchar>(y * 255 / std::max(1, h - 1));
            line[x * 4 + 2] = bar ? 0 : (checker ? 16 : 240);
            line[x * 4 + 3] = kAlpha[((x / 16) + (y / 16)) % 4];
        }
    }
    return img;
}

// CPU の LUT 経路は RGB888 に落ちるので、参照値は alpha を 255 にした複製から作る。
QImage makeOpaqueCopy(const QImage &src)
{
    QImage out = src.copy();
    for (int y = 0; y < out.height(); ++y) {
        uchar *line = out.scanLine(y);
        for (int x = 0; x < out.width(); ++x)
            line[x * 4 + 3] = 255;
    }
    return out;
}

struct ImageDiff {
    int maxRgb = 999;
    int maxAlpha = 999;
    double mseRgb = 1e9;
};

ImageDiff compareRgba(const QImage &a, const QImage &b)
{
    ImageDiff d;
    if (a.isNull() || b.isNull() || a.size() != b.size())
        return d;
    const QImage ia = a.convertToFormat(QImage::Format_RGBA8888);
    const QImage ib = b.convertToFormat(QImage::Format_RGBA8888);
    d.maxRgb = 0;
    d.maxAlpha = 0;
    double sumSq = 0.0;
    for (int y = 0; y < ia.height(); ++y) {
        const uchar *la = ia.constScanLine(y);
        const uchar *lb = ib.constScanLine(y);
        for (int x = 0; x < ia.width(); ++x) {
            for (int c = 0; c < 3; ++c) {
                const int delta = std::abs(int(la[x * 4 + c]) - int(lb[x * 4 + c]));
                d.maxRgb = std::max(d.maxRgb, delta);
                sumSq += static_cast<double>(delta) * delta;
            }
            d.maxAlpha = std::max(d.maxAlpha, std::abs(int(la[x * 4 + 3]) - int(lb[x * 4 + 3])));
        }
    }
    d.mseRgb = sumSq / (3.0 * ia.width() * ia.height());
    return d;
}

// GaussianBlur / Bloom の CPU vs GPU 比較。CPU は前乗算の和が 0 の画素を (0,0,0,0) にし、
// それ以外は alpha が 0 に丸まっても rgb を残す。両方の alpha が 0 の画素は見えないので rgb を比べない
// (alpha は全画素で比べる)。
ImageDiff compareVisibleRgba(const QImage &cpu, const QImage &gpu)
{
    ImageDiff d;
    if (cpu.isNull() || gpu.isNull() || cpu.size() != gpu.size())
        return d;
    const QImage ia = cpu.convertToFormat(QImage::Format_RGBA8888);
    const QImage ib = gpu.convertToFormat(QImage::Format_RGBA8888);
    d.maxRgb = 0;
    d.maxAlpha = 0;
    double sumSq = 0.0;
    qint64 counted = 0;
    for (int y = 0; y < ia.height(); ++y) {
        const uchar *la = ia.constScanLine(y);
        const uchar *lb = ib.constScanLine(y);
        for (int x = 0; x < ia.width(); ++x) {
            d.maxAlpha = std::max(d.maxAlpha, std::abs(int(la[x * 4 + 3]) - int(lb[x * 4 + 3])));
            if (la[x * 4 + 3] == 0 && lb[x * 4 + 3] == 0)
                continue;
            for (int c = 0; c < 3; ++c) {
                const int delta = std::abs(int(la[x * 4 + c]) - int(lb[x * 4 + c]));
                d.maxRgb = std::max(d.maxRgb, delta);
                sumSq += static_cast<double>(delta) * delta;
            }
            ++counted;
        }
    }
    d.mseRgb = counted > 0 ? sumSq / (3.0 * static_cast<double>(counted)) : 0.0;
    return d;
}

// Bloom 用: 暗いグラデーションの背景に明点 (白・色付き) と、luma709 がちょうど 180 になる灰色 (180,180,180)。
QImage makeBloomTestImage(int w, int h)
{
    QImage img(w, h, QImage::Format_RGBA8888);
    for (int y = 0; y < h; ++y) {
        uchar *line = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            uchar r = static_cast<uchar>(20 + x * 60 / std::max(1, w - 1));
            uchar g = static_cast<uchar>(10 + y * 50 / std::max(1, h - 1));
            uchar b = 40;
            const int cx = x % 160;
            const int cy = y % 120;
            const int dx = cx - 80;
            const int dy = cy - 60;
            const int d2 = dx * dx + dy * dy;
            if (d2 <= 64) {
                r = g = b = 255;
            } else if (d2 <= 196) {
                r = 255; g = 220; b = 120;
            } else if (cx < 12 && cy < 12) {
                r = g = b = 180; // luma709 == 180 (閾値ちょうど)
            } else if (cx >= 148 && cy < 6) {
                r = 230; g = 60; b = 250; // luma が閾値付近の色付き画素
            }
            line[x * 4 + 0] = r;
            line[x * 4 + 1] = g;
            line[x * 4 + 2] = b;
            line[x * 4 + 3] = 255;
        }
    }
    return img;
}

// 全チャンネルの memcmp 一致。形式変換を挟まないので、出力は RGBA8888 でなければならない。
bool isByteExact(const QImage &expected, const QImage &actual)
{
    if (expected.isNull() || actual.isNull() || expected.size() != actual.size())
        return false;
    if (expected.format() != QImage::Format_RGBA8888 || actual.format() != QImage::Format_RGBA8888)
        return false;
    const size_t rowBytes = static_cast<size_t>(expected.width()) * 4;
    for (int y = 0; y < expected.height(); ++y) {
        if (std::memcmp(expected.constScanLine(y), actual.constScanLine(y), rowBytes) != 0)
            return false;
    }
    return true;
}

// variant ごとに結果がはっきり異なる n^3 の .cube を書く (R が最も速く変化する並び)。
bool writeCubeLut(const QString &path, int n, int variant)
{
    QByteArray body = "TITLE \"Phase3_" + QByteArray::number(variant) + "\"\n";
    body += "LUT_3D_SIZE " + QByteArray::number(n) + "\n";
    for (int bi = 0; bi < n; ++bi) {
        for (int gi = 0; gi < n; ++gi) {
            for (int ri = 0; ri < n; ++ri) {
                const double r = static_cast<double>(ri) / (n - 1);
                const double g = static_cast<double>(gi) / (n - 1);
                const double b = static_cast<double>(bi) / (n - 1);
                double out[3] = {0.0, 0.0, 0.0};
                switch (variant) {
                case 0:
                    out[0] = std::pow(b, 0.8);
                    out[1] = r * 0.9;
                    out[2] = 0.5 * g + 0.5 * b * b;
                    break;
                case 1:
                    out[0] = 1.0 - r;
                    out[1] = 1.0 - g;
                    out[2] = 1.0 - b;
                    break;
                case 2:
                    out[0] = g;
                    out[1] = b;
                    out[2] = r;
                    break;
                default:
                    out[0] = 0.4 * r + 0.1;
                    out[1] = 0.6 * g * g;
                    out[2] = 0.3 * b + 0.6;
                    break;
                }
                body += QByteArray::number(out[0], 'f', 6) + " "
                      + QByteArray::number(out[1], 'f', 6) + " "
                      + QByteArray::number(out[2], 'f', 6) + "\n";
            }
        }
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    return f.write(body) == body.size();
}

std::vector<float> toFloatTable(const LutData &lut)
{
    std::vector<float> rgb;
    rgb.reserve(static_cast<size_t>(lut.table.size()) * 3);
    for (const QVector3D &v : lut.table) {
        rgb.push_back(v.x());
        rgb.push_back(v.y());
        rgb.push_back(v.z());
    }
    return rgb;
}

gpupipe::GpuGradeParams makeGrade()
{
    gpupipe::GpuGradeParams gp;
    gp.raw.enabled = true;
    gp.raw.exposureEv = 0.4;
    gp.raw.colorTempK = 6800.0;
    gp.raw.contrast = 0.2;
    gp.raw.saturation = 1.2;
    gp.lift  = {0.04f, 0.0f, 0.02f};
    gp.gamma = {1.15f, 1.0f, 0.9f};
    gp.gain  = {1.1f, 1.0f, 0.92f};
    return gp;
}

gpupipe::GpuFxParams makeFx(float blur, float sharpen, float vignette)
{
    gpupipe::GpuFxParams fx;
    fx.blurRadius = blur;
    fx.sharpenAmount = sharpen;
    fx.vignetteStrength = vignette;
    fx.vignetteRadius = 0.7f;
    return fx;
}

gpupipe::GpuClipChainParams makeChain(bool hasGrade, const gpupipe::GpuGradeParams &grade,
                                      bool hasFx, const gpupipe::GpuFxParams &fx,
                                      const QString &cubePath = {})
{
    gpupipe::GpuClipChainParams p;
    p.hasGrade = hasGrade;
    p.grade = grade;
    p.hasFx = hasFx;
    p.fx = fx;
    p.lutCubePath = cubePath;
    return p;
}

gpupipe::GpuClipChainParams makeLutOnlyChain(const QString &cubePath)
{
    gpupipe::GpuGradeParams grade;
    grade.lutIntensity = 1.0f;
    return makeChain(true, grade, false, gpupipe::GpuFxParams{}, cubePath);
}

// Timeline (QWidget) 用。QApplication が既にあれば何もしない。戻り値は呼び出し側の関数の
// 先頭で受けて、他のオブジェクトより後に破棄させる。
std::unique_ptr<QApplication> makeApplicationIfMissing()
{
    static int argc = 1;
    static char arg0[] = "phase3-gpu-chain";
    static char *argv[] = {arg0, nullptr};
    if (QCoreApplication::instance())
        return nullptr;
    qputenv("QT_QPA_PLATFORM", "offscreen");
    return std::make_unique<QApplication>(argc, argv);
}

bool hasWidgetApplication()
{
    return qobject_cast<QApplication *>(QCoreApplication::instance()) != nullptr;
}

constexpr int kStillSide = 64;

// shape クリップのソースは ARGB32_Premultiplied で ClipStageCache の対象外になるので、
// 本番経路の検査は PNG を元にしたクリップ (デコード結果は RGBA8888) で行う。
ClipInfo makeStillClip(const QString &pngPath)
{
    ClipInfo clip;
    clip.filePath = pngPath;
    clip.inPoint = 0.0;
    clip.outPoint = 2.0;
    clip.duration = 2.0;
    clip.speed = 1.0;
    return clip;
}

enum class PipeMode { Off, On, DeviceRemoved };

struct StillRender {
    QImage image;
    int gpuFailures = 0;
    bool broken = false;
    int cacheEntries = 0; // この 1 回の描画で ClipStageCache に残った数。
};

// 本番の tlrender::renderFrameAt で先頭フレームを 1 回描画する。前の回のキャッシュや失敗回数が
// 混ざらないように、毎回 ClipStageCache と circuit breaker を初期化する。
// GPU 状態の復元は呼び出し側の GpuStateRestorer が行う。
// clipsByTrack[t] をトラック t (0 = V1) に 1 つずつ置いて描画する。
StillRender renderStillTracks(const QVector<ClipInfo> &clipsByTrack, PipeMode mode)
{
    qputenv(kPipeEnv, mode == PipeMode::Off ? "0" : "1");
    gpupipe::resetGpuCircuitBreakerForTest();
    gpupipe::injectGpuDeviceRemovedForTest(mode == PipeMode::DeviceRemoved);
    gpupipe::ClipStageCache::instance().clear();

    Timeline tl;
    tl.setProjectOutputConfig(kStillSide, kStillSide, true, 30.0);
    while (tl.videoTracks().size() < clipsByTrack.size())
        tl.addVideoTrack(/*recordUndo=*/false);
    for (int t = 0; t < clipsByTrack.size(); ++t)
        tl.videoTracks()[t]->addClip(clipsByTrack[t]);

    StillRender r;
    r.image = tlrender::renderFrameAt(&tl, 0, QSize(kStillSide, kStillSide));
    r.gpuFailures = gpupipe::gpuConsecutiveFailureCount();
    r.broken = gpupipe::isGpuCircuitBroken();
    r.cacheEntries = gpupipe::ClipStageCache::instance().stats().entryCount;

    gpupipe::injectGpuDeviceRemovedForTest(false);
    playback::SsotDecodeCache::instance().clear(); // 一時ファイルを開いたままにしない。
    return r;
}

StillRender renderStill(const ClipInfo &clip, PipeMode mode)
{
    return renderStillTracks({clip}, mode);
}

// GpuSmartRenderCache のゲートが終わるときに、失敗の注入 / breaker / キャッシュを持ち越さない。
void resetGpuFrameTestState()
{
    gpupipe::injectGpuDeviceRemovedForTest(false);
    gpupipe::resetGpuCircuitBreakerForTest();
    gpupipe::ClipStageCache::instance().clear();
    playback::SsotDecodeCache::instance().clear();
}

enum class Expect { Black, Graded };

// graded を GPU off / on で描画して比べる。素通しや両方 CPU での偽 PASS を防ぐため、
// グレードなしの描画が source と一致すること、on の回が fallback なし (キャッシュに入る) こと、
// 失敗を注入すると GPU の失敗が数えられる (renderer が GPU を呼んでいる) ことも確かめる。
bool checkRendererParity(const char *name, const QImage &source, const ClipInfo &graded,
                         Expect expect, QString *detail)
{
    const StillRender plain = renderStill(makeStillClip(graded.filePath), PipeMode::Off);
    const StillRender cpu = renderStill(graded, PipeMode::Off);
    const StillRender gpu = renderStill(graded, PipeMode::On);
    const StillRender injected = renderStill(graded, PipeMode::DeviceRemoved);

    const ImageDiff decode = compareRgba(source, plain.image);
    const ImageDiff parity = compareRgba(cpu.image, gpu.image);

    QImage black(source.size(), QImage::Format_RGBA8888);
    black.fill(QColor(0, 0, 0, 255));
    const int cpuFromBlack = compareRgba(black, cpu.image).maxRgb;
    const int gpuFromBlack = compareRgba(black, gpu.image).maxRgb;
    const bool expected = expect == Expect::Black
        ? cpuFromBlack <= 2 && gpuFromBlack <= 2
        : compareRgba(source, cpu.image).maxRgb > 8;

    const bool ok = decode.maxRgb == 0 && decode.maxAlpha == 0
                 && parity.maxRgb <= 2 && parity.maxAlpha == 0 && expected
                 && cpu.cacheEntries == 1 && gpu.cacheEntries == 1
                 && gpu.gpuFailures == 0 && !gpu.broken && injected.gpuFailures > 0;
    *detail += QStringLiteral(" [%1 decode=%2 diff=%3 a=%4 cpuMax=%5 gpuMax=%6 cache=%7/%8 gpuCalls=%9]")
                   .arg(QLatin1String(name)).arg(decode.maxRgb).arg(parity.maxRgb)
                   .arg(parity.maxAlpha).arg(cpuFromBlack).arg(gpuFromBlack)
                   .arg(cpu.cacheEntries).arg(gpu.cacheEntries).arg(injected.gpuFailures);
    return ok;
}

} // namespace

int runGpuChainParitySelftest()
{
    const auto ownedApp = makeApplicationIfMissing();
    GateLog gate;
    const GpuStateRestorer restore;

    gpupipe::GpuShaderPipeline gpu;
    gpupipe::GpuShaderPipeline ref; // 逐次実行の参照側。LUT 状態を共有させない。
    QString initErr;
    QString refErr;
    if (!gpu.initialize(true, &initErr) || !ref.initialize(true, &refErr)) {
        gate("G0_D3D11Init", false, QStringLiteral("err=%1 refErr=%2").arg(initErr, refErr));
        return gate.finish("gpu-chain-parity");
    }
    std::cout << "adapter=" << gpu.adapterName().toStdString() << " warp=" << int(gpu.isWarp()) << "\n";

    QTemporaryDir tmp;
    const QString cubePath = tmp.path() + QStringLiteral("/parity.cube");
    if (!tmp.isValid() || !writeCubeLut(cubePath, 17, 0)) {
        gate("G0_LutFixture", false, QStringLiteral("cube の作成に失敗"));
        return gate.finish("gpu-chain-parity");
    }
    const LutData lut = LutImporter::loadCubeFile(cubePath);

    const QImage src = makeTestImage(256, 144);

    // ── G1: identity は bit-exact ───────────────────────────────────────────
    {
        const gpupipe::GpuGradeParams defGrade;
        const gpupipe::GpuFxParams defFx;
        bool ok = true;
        QString detail;
        auto check = [&](const char *name, const gpupipe::GpuClipChainParams &p) {
            QString err;
            const QImage out = gpu.runFullClipChain(src, p, nullptr, &err);
            const bool exact = isByteExact(src, out);
            const ImageDiff d = compareRgba(src, out);
            ok = ok && exact;
            detail += QStringLiteral("[%1 exact=%2 rgb=%3 a=%4 err=%5]")
                          .arg(QLatin1String(name)).arg(int(exact)).arg(d.maxRgb).arg(d.maxAlpha).arg(err);
        };
        check("stagesOff", makeChain(false, defGrade, false, defFx));
        check("defaultGradeFx", makeChain(true, defGrade, true, defFx));
        check("defaultGrade", makeChain(true, defGrade, false, defFx));
        check("defaultFx", makeChain(false, defGrade, true, defFx));
        // has* が false の段は、値が非 identity でも適用してはならない。
        check("disabledStagesIgnored",
              makeChain(false, makeGrade(), false, makeFx(3.0f, 1.5f, 0.6f)));
        gate("G1_IdentityBitExact", ok, detail);
    }

    // ── G2: alpha 保持 ──────────────────────────────────────────────────────
    {
        bool ok = true;
        QString detail;
        auto check = [&](const char *name, const gpupipe::GpuClipChainParams &p) {
            QString err;
            const QImage out = gpu.runFullClipChain(src, p, nullptr, &err);
            const ImageDiff d = compareRgba(src, out);
            // maxRgb > 8 は「実際に処理された」ことの確認 (入力の素通しを通さない)。
            const bool caseOk = !out.isNull() && out.size() == src.size()
                             && d.maxAlpha == 0 && d.maxRgb > 8;
            ok = ok && caseOk;
            detail += QStringLiteral("[%1 a=%2 rgbChange=%3 err=%4]")
                          .arg(QLatin1String(name)).arg(d.maxAlpha).arg(d.maxRgb).arg(err);
        };
        check("gradeOnly", makeChain(true, makeGrade(), false, gpupipe::GpuFxParams{}));
        check("blurVignette", makeChain(false, {}, true, makeFx(3.0f, 0.0f, 0.6f)));
        check("sharpenVignette", makeChain(false, {}, true, makeFx(0.0f, 1.5f, 0.6f)));
        check("gradeAllFx", makeChain(true, makeGrade(), true, makeFx(3.0f, 1.5f, 0.6f)));
        gate("G2_AlphaPreserved", ok, detail);
    }

    // ── G3: 1 回のチェーン vs 逐次実行 (B-class parity) ──────────────────────
    {
        bool ok = true;
        QString detail;
        auto check = [&](const char *name, const gpupipe::GpuFxParams &fx, bool useLut) {
            gpupipe::GpuGradeParams grade = makeGrade();
            if (useLut) {
                grade.lutIntensity = 0.8f;
                if (!ref.uploadLut3D(lut.size, toFloatTable(lut))) {
                    ok = false;
                    detail += QStringLiteral("[%1 ref LUT upload failed]").arg(QLatin1String(name));
                    return;
                }
            }
            const QImage graded = ref.processGrade(src, grade);
            const QImage seq = ref.processFx(graded, fx);
            ref.clearLut3D();

            QString err;
            const QImage chain = gpu.runFullClipChain(
                src, makeChain(true, grade, true, fx, useLut ? cubePath : QString()), nullptr, &err);
            const ImageDiff d = compareRgba(seq, chain);
            const ImageDiff vsSrc = compareRgba(src, chain);
            const bool caseOk = !seq.isNull() && !chain.isNull()
                             && d.maxRgb <= 2 && d.mseRgb <= 1.0 && d.maxAlpha == 0
                             && vsSrc.maxAlpha == 0 && vsSrc.maxRgb > 8;
            ok = ok && caseOk;
            detail += QStringLiteral("[%1 max=%2 mse=%3 a=%4 err=%5]")
                          .arg(QLatin1String(name)).arg(d.maxRgb).arg(d.mseRgb, 0, 'f', 4)
                          .arg(vsSrc.maxAlpha).arg(err);
        };
        check("blurVignette", makeFx(3.0f, 0.0f, 0.6f), false);
        check("sharpenVignette", makeFx(0.0f, 1.5f, 0.6f), false);
        check("allFx", makeFx(3.0f, 1.5f, 0.6f), false);
        check("lutSharpenVignette", makeFx(0.0f, 1.5f, 0.6f), true);
        gate("G3_ChainVsSequentialParity", ok, detail);
    }

    // ── G4: 3D LUT 単体の CPU parity ────────────────────────────────────────
    {
        const QImage cpu = LutImporter::applyLut(makeOpaqueCopy(src), lut);
        QString err;
        const QImage out = gpu.runFullClipChain(src, makeLutOnlyChain(cubePath), nullptr, &err);
        const ImageDiff d = compareRgba(cpu, out);
        const ImageDiff vsSrc = compareRgba(src, out);
        // 直後の identity 呼び出しに LUT が残留しないこと。
        const QImage after = gpu.runFullClipChain(
            src, makeChain(true, {}, false, gpupipe::GpuFxParams{}));
        const bool noResidue = isByteExact(src, after);

        // 本番 renderFrameAt の GPU on / off parity。
        gpupipe::setAllowWarpInProductionForTest(gpu.isWarp());
        const QImage dark = [] {
            QImage img(kStillSide, kStillSide, QImage::Format_RGBA8888);
            img.fill(QColor(1, 1, 1, 255));
            return img;
        }();
        const QImage gradient = makeOpaqueCopy(makeTestImage(kStillSide, kStillSide));
        const QString darkPath = tmp.path() + QStringLiteral("/dark.png");
        const QString gradientPath = tmp.path() + QStringLiteral("/gradient.png");
        // チャンネル入れ替えの LUT は傾き 1 なので、LGG の 8bit 丸め差を増幅しない。
        const QString permutePath = tmp.path() + QStringLiteral("/permute.cube");
        bool rendererOk = hasWidgetApplication() && dark.save(darkPath, "PNG")
                       && gradient.save(gradientPath, "PNG") && writeCubeLut(permutePath, 17, 2);
        QString rendererDetail = QStringLiteral("fixtures=%1").arg(int(rendererOk));
        if (rendererOk) {
            // RAW と LGG を融合すると、この暗部は 0 ではなく約 44 になる。
            ClipInfo rawLgg = makeStillClip(darkPath);
            rawLgg.cameraRaw.enabled = true;
            rawLgg.cameraRaw.exposureEv = -1.1;
            ColorCorrection &darkCc = rawLgg.colorCorrection;
            darkCc.gammaR = darkCc.gammaG = darkCc.gammaB = 1.0;
            darkCc.gainR = darkCc.gainG = darkCc.gainB = 1.0;
            rendererOk = checkRendererParity("rawLggDark", dark, rawLgg, Expect::Black,
                                             &rendererDetail);

            ClipInfo lgg = makeStillClip(gradientPath);
            lgg.colorCorrection.liftR = 0.2;
            lgg.colorCorrection.gammaG = 0.3;
            lgg.colorCorrection.gainB = -0.25;
            rendererOk = checkRendererParity("lgg", gradient, lgg, Expect::Graded,
                                             &rendererDetail) && rendererOk;

            lgg.lutFilePath = permutePath;
            lgg.lutIntensity = 1.0;
            rendererOk = checkRendererParity("lggLut", gradient, lgg, Expect::Graded,
                                             &rendererDetail) && rendererOk;
        }

        const bool ok = lut.isValid() && !out.isNull() && d.maxRgb <= 1
                     && vsSrc.maxAlpha == 0 && vsSrc.maxRgb > 8 && noResidue && rendererOk;
        gate("G4_Lut3DCpuParity", ok,
             QStringLiteral("maxRgb=%1 alpha=%2 noResidue=%3 err=%4 renderer: %5")
                 .arg(d.maxRgb).arg(vsSrc.maxAlpha).arg(int(noResidue)).arg(err, rendererDetail));
    }

    // GaussianBlur / Bloom は G1-G4 と同じく初期化できたアダプタ (WARP を含む) で GPU 成功を要求する。
    // 共有パイプ経由の try* は G4 と同じく WARP 許可をこのアダプタに合わせ、パイプを有効にして呼ぶ。
    const QSize hd(1920, 1080);

    // ── G5: GaussianBlur の CPU parity (不透明 / 半透明) ─────────────────────
    {
        constexpr double kRadius = 10.0;
        const VideoEffect effect = VideoEffect::createGaussianBlur(kRadius);
        const QImage translucent = makeTestImage(hd.width(), hd.height());
        const QImage opaque = makeOpaqueCopy(translucent);
        bool ok = true;
        QString detail;
        auto check = [&](const char *name, const QImage &input) {
            QElapsedTimer cpuTimer;
            cpuTimer.start();
            const QImage cpu = VideoEffectProcessor::applyEffect(input, effect);
            const double cpuMs = static_cast<double>(cpuTimer.nsecsElapsed()) / 1e6;
            double gpuMs = 0.0;
            QString err;
            const QImage out = gpu.applyGaussianBlur(input, kRadius, &gpuMs, &err);
            const ImageDiff d = compareVisibleRgba(cpu, out);
            const ImageDiff vsSrc = compareRgba(input, out);

            qputenv(kPipeEnv, "1");
            gpupipe::setAllowWarpInProductionForTest(gpu.isWarp());
            gpupipe::resetGpuCircuitBreakerForTest();
            double sharedMs = 0.0;
            const QImage shared = gpupipe::tryGpuApplyGaussianBlur(input, kRadius, &sharedMs);
            const bool sharedTransient = gpupipe::lastGpuCallHadTransientFailure();
            const ImageDiff ds = compareVisibleRgba(cpu, shared);

            const bool pass = !cpu.isNull() && !out.isNull() && !shared.isNull()
                && out.format() == cpu.format() && shared.format() == cpu.format()
                && d.maxRgb <= 2 && d.maxAlpha <= 2 && ds.maxRgb <= 2 && ds.maxAlpha <= 2
                && !sharedTransient && vsSrc.maxRgb > 8;
            ok = ok && pass;
            std::cout << "  GaussianBlur " << name << " " << hd.width() << "x" << hd.height()
                      << " radius=" << kRadius << " cpuMs=" << cpuMs << " gpuMs=" << gpuMs
                      << " sharedGpuMs=" << sharedMs << "\n";
            detail += QStringLiteral("%1: maxRgb=%2 a=%3 mse=%4 shared=%5/%6 fmt=%7/%8 err=%9; ")
                          .arg(QLatin1String(name)).arg(d.maxRgb).arg(d.maxAlpha)
                          .arg(d.mseRgb, 0, 'f', 4).arg(ds.maxRgb).arg(ds.maxAlpha)
                          .arg(int(cpu.format())).arg(int(out.format())).arg(err);
        };
        check("opaque", opaque);
        check("translucent", translucent);

        // 透明 (alpha 0) 画素の rgb parity。不透明ブロックの隣の alpha 0 画素は、出力 alpha が 0 に
        // 丸まっても CPU が rgb を残すので、出力 alpha に関係なく入力 alpha 0 の全画素で rgb を比べる。
        const QImage edges = [] {
            QImage img(256, 144, QImage::Format_RGBA8888);
            for (int y = 0; y < img.height(); ++y) {
                uchar *line = img.scanLine(y);
                for (int x = 0; x < img.width(); ++x) {
                    const bool solid = (x / 12 + y / 12) % 3 == 0;
                    line[x * 4 + 0] = solid ? static_cast<uchar>(40 + x % 200) : 37;
                    line[x * 4 + 1] = solid ? static_cast<uchar>(220 - y % 150) : 200;
                    line[x * 4 + 2] = solid ? static_cast<uchar>((x * 7 + y * 3) % 256) : 90;
                    line[x * 4 + 3] = solid ? 255 : 0;
                }
            }
            return img;
        }();
        for (const double r : {0.5, 1.0, 3.0}) {
            const QImage cpu = VideoEffectProcessor::applyEffect(edges, VideoEffect::createGaussianBlur(r));
            QString err;
            const QImage out = gpu.applyGaussianBlur(edges, r, nullptr, &err);
            const ImageDiff dv = compareVisibleRgba(cpu, out);
            int transparentMaxRgb = 999;
            qint64 transparentKeptRgb = 0; // CPU が alpha 0 のまま rgb を残した画素数 (診断用)
            if (!cpu.isNull() && !out.isNull() && cpu.size() == out.size()) {
                transparentMaxRgb = 0;
                const QImage ic = cpu.convertToFormat(QImage::Format_RGBA8888);
                const QImage ig = out.convertToFormat(QImage::Format_RGBA8888);
                for (int y = 0; y < edges.height(); ++y) {
                    const uchar *ls = edges.constScanLine(y);
                    const uchar *lc = ic.constScanLine(y);
                    const uchar *lg = ig.constScanLine(y);
                    for (int x = 0; x < edges.width(); ++x) {
                        if (ls[x * 4 + 3] != 0)
                            continue;
                        if (lc[x * 4 + 3] == 0 && (lc[x * 4] | lc[x * 4 + 1] | lc[x * 4 + 2]) != 0)
                            ++transparentKeptRgb;
                        for (int c = 0; c < 3; ++c)
                            transparentMaxRgb = std::max(transparentMaxRgb,
                                                         std::abs(int(lc[x * 4 + c]) - int(lg[x * 4 + c])));
                    }
                }
            }
            const bool pass = !out.isNull() && transparentMaxRgb <= 2 && dv.maxRgb <= 2 && dv.maxAlpha <= 2;
            ok = ok && pass;
            detail += QStringLiteral("transparentEdges r=%1: rgb=%2 kept=%3 visible=%4/%5 err=%6; ")
                          .arg(r).arg(transparentMaxRgb).arg(transparentKeptRgb)
                          .arg(dv.maxRgb).arg(dv.maxAlpha).arg(err);
        }

        // sigma < 0.5 は float の重みがアンダーフローするので決定的に辞退する
        // (null を返し、一過性フラグも遮断器も触らない)。非有限の半径も同じ。
        qputenv(kPipeEnv, "1");
        gpupipe::setAllowWarpInProductionForTest(gpu.isWarp());
        auto checkDecline = [&](const char *name, double r) {
            gpupipe::resetGpuCircuitBreakerForTest();
            const QImage direct = gpu.applyGaussianBlur(edges, r);
            const QImage shared = gpupipe::tryGpuApplyGaussianBlur(edges, r);
            const bool transient = gpupipe::lastGpuCallHadTransientFailure();
            const int failures = gpupipe::gpuConsecutiveFailureCount();
            const bool broken = gpupipe::isGpuCircuitBroken();
            const bool pass = direct.isNull() && shared.isNull() && !transient && failures == 0 && !broken;
            ok = ok && pass;
            detail += QStringLiteral("decline %1: direct=%2 shared=%3 transient=%4 failures=%5 broken=%6; ")
                          .arg(QLatin1String(name)).arg(int(direct.isNull())).arg(int(shared.isNull()))
                          .arg(int(transient)).arg(failures).arg(int(broken));
        };
        checkDecline("sigma0.05", 0.05);
        checkDecline("sigma0.49", 0.49);
        checkDecline("nan", std::nan(""));
        checkDecline("inf", std::numeric_limits<double>::infinity());
        checkDecline("-inf", -std::numeric_limits<double>::infinity());

        // 過大な半径: GaussianBlur は CPU と同じく sigma 50 に丸めて処理する (辞退ではない)。
        // FX の blurRadius は float のまま 20 に丸めてから int 化する (巨大値の int キャストで UB にしない)。
        // 非有限の blurRadius はぼかしなし (blurRadius = 0 と同じ出力)。
        {
            gpupipe::resetGpuCircuitBreakerForTest();
            const QImage huge = gpupipe::tryGpuApplyGaussianBlur(edges, 1e30);
            const bool hugeTransient = gpupipe::lastGpuCallHadTransientFailure();
            const QImage cap = gpu.applyGaussianBlur(edges, 50.0);
            const ImageDiff dh = compareRgba(cap, huge);
            const bool hugeOk = !huge.isNull() && !hugeTransient && dh.maxRgb == 0 && dh.maxAlpha == 0;

            auto fxChain = [&](float blur) {
                return gpu.runFullClipChain(edges, makeChain(false, {}, true, makeFx(blur, 0.0f, 0.6f)));
            };
            const QImage fxCap = fxChain(20.0f);
            const QImage fxNone = fxChain(0.0f);
            const bool fxHugeOk = !fxCap.isNull() && isByteExact(fxCap, fxChain(1e30f))
                               && isByteExact(fxCap, fxChain(std::numeric_limits<float>::max()));
            const bool fxNonFiniteOk = !fxNone.isNull()
                && isByteExact(fxNone, fxChain(std::numeric_limits<float>::infinity()))
                && isByteExact(fxNone, fxChain(std::nanf("")));
            ok = ok && hugeOk && fxHugeOk && fxNonFiniteOk;
            detail += QStringLiteral("oversized: gauss=%1 (rgb=%2 transient=%3) fxClamp=%4 fxNonFinite=%5; ")
                          .arg(int(hugeOk)).arg(dh.maxRgb).arg(int(hugeTransient))
                          .arg(int(fxHugeOk)).arg(int(fxNonFiniteOk));
        }
        gate("G5_GaussianBlurCpuParity", ok, detail);
    }

    // ── G6: Bloom の CPU parity ──────────────────────────────────────────────
    {
        constexpr double kThreshold = 180.0;
        constexpr double kRadius = 12.0;
        constexpr double kIntensity = 1.2;
        const VideoEffect effect = VideoEffect::createBloom(kThreshold, kRadius, kIntensity);
        const QImage input = makeBloomTestImage(hd.width(), hd.height());

        QElapsedTimer cpuTimer;
        cpuTimer.start();
        const QImage cpu = VideoEffectProcessor::applyEffect(input, effect);
        const double cpuMs = static_cast<double>(cpuTimer.nsecsElapsed()) / 1e6;
        double gpuMs = 0.0;
        QString err;
        const QImage out = gpu.applyBloom(input, kThreshold, kRadius, kIntensity, &gpuMs, &err);
        const ImageDiff d = compareVisibleRgba(cpu, out);
        const ImageDiff vsSrc = compareRgba(input, out);

        qputenv(kPipeEnv, "1");
        gpupipe::setAllowWarpInProductionForTest(gpu.isWarp());
        gpupipe::resetGpuCircuitBreakerForTest();
        double sharedMs = 0.0;
        const QImage shared = gpupipe::tryGpuApplyBloom(input, kThreshold, kRadius, kIntensity, &sharedMs);
        const bool sharedTransient = gpupipe::lastGpuCallHadTransientFailure();
        const ImageDiff ds = compareVisibleRgba(cpu, shared);

        std::cout << "  Bloom " << hd.width() << "x" << hd.height() << " threshold=" << kThreshold
                  << " radius=" << kRadius << " intensity=" << kIntensity << " cpuMs=" << cpuMs
                  << " gpuMs=" << gpuMs << " sharedGpuMs=" << sharedMs << "\n";
        bool ok = !cpu.isNull() && !out.isNull() && !shared.isNull()
            && out.format() == cpu.format() && shared.format() == cpu.format()
            && d.maxRgb <= 2 && d.maxAlpha == 0 && ds.maxRgb <= 2 && ds.maxAlpha == 0
            && !sharedTransient && vsSrc.maxRgb > 8;
        QString detail = QStringLiteral("maxRgb=%1 a=%2 mse=%3 shared=%4/%5 fmt=%6/%7 vsSrc=%8 err=%9; ")
                             .arg(d.maxRgb).arg(d.maxAlpha).arg(d.mseRgb, 0, 'f', 4)
                             .arg(ds.maxRgb).arg(ds.maxAlpha).arg(int(cpu.format())).arg(int(out.format()))
                             .arg(vsSrc.maxRgb).arg(err);

        // 半透明 (0 < alpha < 255) と完全透明 (alpha 0) を含む入力。alpha 0 同士の rgb は見えないので
        // compareVisibleRgba で除外し、alpha は全画素で一致を要求する。
        static constexpr uchar kBloomAlpha[4] = {255, 128, 0, 200};
        QImage translucent = input.copy();
        for (int y = 0; y < translucent.height(); ++y) {
            uchar *line = translucent.scanLine(y);
            for (int x = 0; x < translucent.width(); ++x)
                line[x * 4 + 3] = kBloomAlpha[((x / 40) + (y / 30)) % 4];
        }
        {
            QElapsedTimer translucentTimer;
            translucentTimer.start();
            const QImage tCpu = VideoEffectProcessor::applyEffect(translucent, effect);
            const double tCpuMs = static_cast<double>(translucentTimer.nsecsElapsed()) / 1e6;
            double tGpuMs = 0.0;
            QString tErr;
            const QImage tOut = gpu.applyBloom(translucent, kThreshold, kRadius, kIntensity, &tGpuMs, &tErr);
            const ImageDiff td = compareVisibleRgba(tCpu, tOut);
            gpupipe::resetGpuCircuitBreakerForTest();
            const QImage tShared = gpupipe::tryGpuApplyBloom(translucent, kThreshold, kRadius, kIntensity);
            const bool tTransient = gpupipe::lastGpuCallHadTransientFailure();
            const ImageDiff tds = compareVisibleRgba(tCpu, tShared);
            std::cout << "  Bloom translucent " << hd.width() << "x" << hd.height()
                      << " cpuMs=" << tCpuMs << " gpuMs=" << tGpuMs << "\n";
            const bool tOk = !tCpu.isNull() && !tOut.isNull() && !tShared.isNull()
                && td.maxRgb <= 1 && td.maxAlpha == 0 && tds.maxRgb <= 1 && tds.maxAlpha == 0
                && !tTransient;
            ok = ok && tOk;
            detail += QStringLiteral("translucent: maxRgb=%1 a=%2 shared=%3/%4 err=%5; ")
                          .arg(td.maxRgb).arg(td.maxAlpha).arg(tds.maxRgb).arg(tds.maxAlpha).arg(tErr);
        }

        // 閾値の増幅の回帰。どちらも GPU パイプ on の結果が純 CPU と完全一致すること。
        // Bloom -> Bloom: 1 段目の intensity を float32 にすると 127 が 128 になり、2 段目の閾値
        // 127.5 を越える。1 段目は後ろに有効な Bloom があるので CPU。
        {
            ClipInfo bloomBloom;
            bloomBloom.isAdjustment = true;
            bloomBloom.inPoint = 0.0;
            bloomBloom.outPoint = 2.0;
            bloomBloom.duration = 2.0;
            bloomBloom.effects = { VideoEffect::createBloom(0.0, 0.0, 0.7499999999),
                                   VideoEffect::createBloom(127.5, 0.0, 1.0) };
            QImage gray(kStillSide, kStillSide, QImage::Format_RGBA8888);
            gray.fill(QColor(85, 85, 85, 255));
            const tlrender::EchoFrameProvider none = [](double, double) { return QImage(); };
            qputenv(kPipeEnv, "0");
            const QImage bbCpu = tlrender::applyClipFxPackWithEcho(gray, bloomBloom, 1.0, 1.0, none);
            qputenv(kPipeEnv, "1");
            gpupipe::setAllowWarpInProductionForTest(gpu.isWarp());
            gpupipe::resetGpuCircuitBreakerForTest();
            const QImage bbGpu = tlrender::applyClipFxPackWithEcho(gray, bloomBloom, 1.0, 1.0, none);
            const bool bbTransient = gpupipe::lastGpuCallHadTransientFailure();
            const int bbFailures = gpupipe::gpuConsecutiveFailureCount();
            const ImageDiff bb = compareRgba(bbCpu, bbGpu);
            const bool bbOk = !bbCpu.isNull() && !bbGpu.isNull() && bb.maxRgb == 0
                && bb.maxAlpha == 0 && !bbTransient && bbFailures == 0;
            ok = ok && bbOk;
            detail += QStringLiteral("Bloom->Bloom: maxRgb=%1 a=%2 transient=%3 failures=%4; ")
                          .arg(bb.maxRgb).arg(bb.maxAlpha).arg(int(bbTransient)).arg(bbFailures);
        }
        // LGG -> Bloom: 灰 115 + lift 0.1 は CPU が 127、GPU LGG が 128。本番 renderFrameAt で確かめる。
        {
            QImage gray(kStillSide, kStillSide, QImage::Format_RGBA8888);
            gray.fill(QColor(115, 115, 115, 255));
            const QString grayPath = tmp.path() + QStringLiteral("/gray115.png");
            const bool saved = hasWidgetApplication() && gray.save(grayPath, "PNG");
            bool lbOk = saved;
            ImageDiff lb;
            int lbFailures = 0;
            if (saved) {
                gpupipe::setAllowWarpInProductionForTest(gpu.isWarp());
                ClipInfo lggBloom = makeStillClip(grayPath);
                lggBloom.colorCorrection.liftR = 0.1;
                lggBloom.colorCorrection.liftG = 0.1;
                lggBloom.colorCorrection.liftB = 0.1;
                lggBloom.effects = { VideoEffect::createBloom(127.5, 0.0, 1.0) };
                const StillRender lbCpu = renderStill(lggBloom, PipeMode::Off);
                const StillRender lbGpu = renderStill(lggBloom, PipeMode::On);
                lb = compareRgba(lbCpu.image, lbGpu.image);
                lbFailures = lbGpu.gpuFailures;
                lbOk = !lbCpu.image.isNull() && !lbGpu.image.isNull() && lb.maxRgb == 0
                    && lb.maxAlpha == 0 && lbFailures == 0 && !lbGpu.broken;
            }
            ok = ok && lbOk;
            detail += QStringLiteral("LGG->Bloom: fixture=%1 maxRgb=%2 a=%3 failures=%4; ")
                          .arg(int(saved)).arg(lb.maxRgb).arg(lb.maxAlpha).arg(lbFailures);
        }
        // LGG -> Exposure(+4): 灰 3 + lift 0.1 + gain -1 は LGG 後が 3.9375 (CPU 3 / GPU LGG 4 の
        // ±1 LSB) で、Exposure +4 (16 倍) が飽和させずに 48 / 64 へ増幅する。閾値系以外の
        // エフェクトでも LGG が CPU に回ることを本番 renderFrameAt で確かめる。
        {
            QImage gray(kStillSide, kStillSide, QImage::Format_RGBA8888);
            gray.fill(QColor(3, 3, 3, 255));
            const QString grayPath = tmp.path() + QStringLiteral("/gray3.png");
            const bool saved = hasWidgetApplication() && gray.save(grayPath, "PNG");
            bool leOk = saved;
            ImageDiff le;
            int leFailures = 0;
            if (saved) {
                gpupipe::setAllowWarpInProductionForTest(gpu.isWarp());
                ClipInfo lggExposure = makeStillClip(grayPath);
                lggExposure.colorCorrection.liftR = 0.1;
                lggExposure.colorCorrection.liftG = 0.1;
                lggExposure.colorCorrection.liftB = 0.1;
                lggExposure.colorCorrection.gainR = -1.0;
                lggExposure.colorCorrection.gainG = -1.0;
                lggExposure.colorCorrection.gainB = -1.0;
                lggExposure.effects = { VideoEffect::createExposure(4.0) };
                const StillRender leCpu = renderStill(lggExposure, PipeMode::Off);
                const StillRender leGpu = renderStill(lggExposure, PipeMode::On);
                le = compareRgba(leCpu.image, leGpu.image);
                leFailures = leGpu.gpuFailures;
                leOk = !leCpu.image.isNull() && !leGpu.image.isNull() && le.maxRgb == 0
                    && le.maxAlpha == 0 && leFailures == 0 && !leGpu.broken;
            }
            ok = ok && leOk;
            detail += QStringLiteral("LGG->Exposure: fixture=%1 maxRgb=%2 a=%3 failures=%4; ")
                          .arg(int(saved)).arg(le.maxRgb).arg(le.maxAlpha).arg(leFailures);
        }
        // 調整クリップをまたぐ Bloom -> Bloom (Astra r4): 不透明な灰 85 を V3 に置き、renderFrameAt が
        // 上のトラックから V1 へ掛ける順で V2 = Bloom(0, 0, 0.7499999999)、V1 = Bloom(127.5, 0, 1) の
        // 調整クリップを重ねる。1 段目は後ろに調整クリップが控えるので CPU に回り、純 CPU と完全一致
        // (以前は CPU 127 / GPU 192)。最後の調整クリップは GPU を使う (失敗の注入で GPU 失敗が数えられる)。
        // 単独の Bloom 調整クリップも GPU で純 CPU に一致する (2 段目は 127 が閾値 127.5 未満で素通し)。
        {
            QImage gray(kStillSide, kStillSide, QImage::Format_RGBA8888);
            gray.fill(QColor(85, 85, 85, 255));
            const QString grayPath = tmp.path() + QStringLiteral("/gray85.png");
            const bool saved = hasWidgetApplication() && gray.save(grayPath, "PNG");
            const auto makeAdjustment = [](const VideoEffect &bloom) {
                ClipInfo adjustment;
                adjustment.isAdjustment = true;
                adjustment.inPoint = 0.0;
                adjustment.outPoint = 2.0;
                adjustment.duration = 2.0;
                adjustment.speed = 1.0;
                adjustment.effects = { bloom };
                return adjustment;
            };
            bool aaOk = saved;
            bool singleOk = saved;
            ImageDiff aa, single;
            int aaFailures = 0, aaInjected = 0, singleFailures = 0, singleInjected = 0;
            if (saved) {
                gpupipe::setAllowWarpInProductionForTest(gpu.isWarp());
                const ClipInfo grayClip = makeStillClip(grayPath);
                const QVector<ClipInfo> stack = {
                    makeAdjustment(VideoEffect::createBloom(127.5, 0.0, 1.0)),          // V1: 2 段目
                    makeAdjustment(VideoEffect::createBloom(0.0, 0.0, 0.7499999999)),   // V2: 1 段目
                    grayClip };                                                         // V3: 灰 85
                const StillRender aaCpu = renderStillTracks(stack, PipeMode::Off);
                const StillRender aaGpu = renderStillTracks(stack, PipeMode::On);
                const StillRender aaInj = renderStillTracks(stack, PipeMode::DeviceRemoved);
                aa = compareRgba(aaCpu.image, aaGpu.image);
                aaFailures = aaGpu.gpuFailures;
                aaInjected = aaInj.gpuFailures;
                aaOk = !aaCpu.image.isNull() && !aaGpu.image.isNull() && aa.maxRgb == 0
                    && aa.maxAlpha == 0 && aaFailures == 0 && !aaGpu.broken && aaInjected > 0;

                const QVector<ClipInfo> one = {
                    makeAdjustment(VideoEffect::createBloom(127.5, 0.0, 1.0)), grayClip };
                const StillRender oneCpu = renderStillTracks(one, PipeMode::Off);
                const StillRender oneGpu = renderStillTracks(one, PipeMode::On);
                const StillRender oneInj = renderStillTracks(one, PipeMode::DeviceRemoved);
                single = compareRgba(oneCpu.image, oneGpu.image);
                singleFailures = oneGpu.gpuFailures;
                singleInjected = oneInj.gpuFailures;
                singleOk = !oneCpu.image.isNull() && !oneGpu.image.isNull() && single.maxRgb == 0
                    && single.maxAlpha == 0 && singleFailures == 0 && !oneGpu.broken
                    && singleInjected > 0;
            }
            ok = ok && aaOk && singleOk;
            detail += QStringLiteral("Adj->Adj: fixture=%1 maxRgb=%2 a=%3 failures=%4 finalGpu=%5; ")
                          .arg(int(saved)).arg(aa.maxRgb).arg(aa.maxAlpha).arg(aaFailures).arg(aaInjected);
            detail += QStringLiteral("Adj single: maxRgb=%1 a=%2 failures=%3 gpu=%4; ")
                          .arg(single.maxRgb).arg(single.maxAlpha).arg(singleFailures).arg(singleInjected);
        }

        // GaussianBlur -> Bloom を本番の applyClipFxPack (調整レイヤーの applyClipFxPackWithEcho は
        // applyClipFxPack をそのまま呼ぶ) に通し、GPU パイプ off (純 CPU) の結果と比べる。後ろに有効な
        // Bloom があるので GaussianBlur は CPU、Bloom だけが GPU になり、閾値で ±1 LSB が増幅されない。
        // 不透明 (通常ループ) と半透明 (alpha carry ループ) の両方を通す。
        ClipInfo chainClip;
        chainClip.isAdjustment = true;
        chainClip.inPoint = 0.0;
        chainClip.outPoint = 2.0;
        chainClip.duration = 2.0;
        chainClip.effects = { VideoEffect::createGaussianBlur(3.0), effect };
        const tlrender::EchoFrameProvider noEcho = [](double, double) { return QImage(); };
        auto checkChain = [&](const char *name, const QImage &chainInput) {
            qputenv(kPipeEnv, "0");
            QElapsedTimer chainTimer;
            chainTimer.start();
            const QImage chainCpu = tlrender::applyClipFxPackWithEcho(chainInput, chainClip, 1.0, 1.0, noEcho);
            const double chainCpuMs = static_cast<double>(chainTimer.nsecsElapsed()) / 1e6;
            qputenv(kPipeEnv, "1");
            gpupipe::setAllowWarpInProductionForTest(gpu.isWarp());
            gpupipe::resetGpuCircuitBreakerForTest();
            chainTimer.restart();
            const QImage chainGpu = tlrender::applyClipFxPackWithEcho(chainInput, chainClip, 1.0, 1.0, noEcho);
            const double chainGpuMs = static_cast<double>(chainTimer.nsecsElapsed()) / 1e6;
            const bool chainTransient = gpupipe::lastGpuCallHadTransientFailure();
            const int chainFailures = gpupipe::gpuConsecutiveFailureCount();
            const ImageDiff dc = compareVisibleRgba(chainCpu, chainGpu);
            const ImageDiff dcSrc = compareRgba(chainInput, chainGpu);
            std::cout << "  GaussianBlur->Bloom (applyClipFxPack) " << name << " " << hd.width() << "x"
                      << hd.height() << " cpuMs=" << chainCpuMs << " gpuMs=" << chainGpuMs << "\n";
            const bool chainOk = !chainCpu.isNull() && !chainGpu.isNull()
                && dc.maxRgb <= 1 && dc.maxAlpha == 0 && !chainTransient && chainFailures == 0
                && dcSrc.maxRgb > 8;
            ok = ok && chainOk;
            detail += QStringLiteral("chain %1: maxRgb=%2 a=%3 transient=%4 failures=%5 vsSrc=%6; ")
                          .arg(QLatin1String(name)).arg(dc.maxRgb).arg(dc.maxAlpha)
                          .arg(int(chainTransient)).arg(chainFailures).arg(dcSrc.maxRgb);
        };
        checkChain("opaque", input);
        checkChain("translucent", translucent);
        gate("G6_BloomCpuParity", ok, detail);
    }

    // G7-G16 include hidden RGB (alpha 0), the CPU output format and both entry points.
    qputenv(kPipeEnv, "1");
    gpupipe::setAllowWarpInProductionForTest(gpu.isWarp());
    gpupipe::resetGpuCircuitBreakerForTest();
    const QImage pattern = makeTestImage(hd.width(), hd.height());
    const QImage unsupported(8, 8, QImage::Format_RGBA64);
    const double nanParam = std::numeric_limits<double>::quiet_NaN();
    const double infParam = std::numeric_limits<double>::infinity();
    auto declined = [](const QImage &out) {
        return out.isNull() && !gpupipe::lastGpuCallHadTransientFailure()
            && gpupipe::gpuConsecutiveFailureCount() == 0 && !gpupipe::isGpuCircuitBroken();
    };
    // A forced device failure proves the renderer attempted the terminal GPU
    // effect exactly once, then returned the same frame as the CPU-only path.
    auto checkFallback = [&](const VideoEffect &effect) {
        ClipInfo clip;
        clip.isAdjustment = true;
        clip.outPoint = clip.duration = 2.0;
        clip.effects = {effect};
        const tlrender::EchoFrameProvider none = [](double, double) { return QImage(); };
        qputenv(kPipeEnv, "0");
        const QImage cpu = tlrender::applyClipFxPackWithEcho(src, clip, 1.0, 1.0, none);
        qputenv(kPipeEnv, "1");
        gpupipe::injectGpuDeviceRemovedForTest(true);
        const QImage fallback = tlrender::applyClipFxPackWithEcho(src, clip, 1.0, 1.0, none);
        gpupipe::injectGpuDeviceRemovedForTest(false);
        const bool attempted = gpupipe::lastGpuCallHadTransientFailure()
            && gpupipe::gpuConsecutiveFailureCount() == 1 && !gpupipe::isGpuCircuitBroken();
        gpupipe::resetGpuCircuitBreakerForTest();
        return attempted && !cpu.isNull() && cpu == fallback;
    };
    auto checkEffect = [&](const char *name, const QImage &input, const VideoEffect &effect,
                           auto direct, auto shared, int tolerance = 2) {
        QElapsedTimer timer;
        timer.start();
        const QImage cpu = VideoEffectProcessor::applyEffect(input, effect);
        const double cpuMs = double(timer.nsecsElapsed()) / 1e6;
        double gpuMs = 0, sharedMs = 0;
        QString err;
        const QImage out = direct(&gpuMs, &err);
        const QImage viaShared = shared(&sharedMs);
        const ImageDiff d = compareRgba(cpu, out);
        const ImageDiff ds = compareRgba(cpu, viaShared);
        std::cout << "  " << name << " " << input.width() << "x" << input.height()
                  << " cpuMs=" << cpuMs << " gpuMs=" << gpuMs << " sharedGpuMs=" << sharedMs
                  << " maxRgb=" << d.maxRgb << " alpha=" << d.maxAlpha
                  << " shared=" << ds.maxRgb << "/" << ds.maxAlpha
                  << " err=" << err.toStdString() << "\n";
        return !cpu.isNull() && !out.isNull() && !viaShared.isNull()
            && out.format() == cpu.format() && viaShared.format() == cpu.format()
            && d.maxRgb <= tolerance && d.maxAlpha <= tolerance
            && ds.maxRgb <= tolerance && ds.maxAlpha <= tolerance
            && !gpupipe::lastGpuCallHadTransientFailure() && !gpupipe::gpuConsecutiveFailureCount();
    };
    {
        auto radial = [&](const char *name, const QImage &input, double amount, int mode) {
            return checkEffect(name, input, VideoEffect::createRadialBlur(amount, mode),
                [&](double *ms, QString *err) { return gpu.applyRadialBlur(input, amount, mode, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyRadialBlur(input, amount, mode, ms); });
        };
        const QImage opaque = makeOpaqueCopy(pattern);
        bool ok = radial("Spin opaque", opaque, 12, 0);
        ok &= radial("Spin translucent", pattern, 12, 0);
        ok &= radial("Zoom opaque", opaque, 15, 1);
        ok &= radial("Zoom translucent", pattern, 15, 1);
        ok &= radial("Spin 30 degree ties", src, 30, 0);
        ok &= radial("Zoom clamped", makeTestImage(97, 65), 75, 1);
        for (double amount : {0.0, -1.0}) {
            ok &= gpu.applyRadialBlur(src, amount, 0).cacheKey() == src.cacheKey();
            ok &= gpupipe::tryGpuApplyRadialBlur(src, amount, 1).cacheKey() == src.cacheKey();
        }
        for (double amount : {nanParam, infParam}) {
            ok &= gpu.applyRadialBlur(src, amount, 0).isNull();
            ok &= declined(gpupipe::tryGpuApplyRadialBlur(src, amount, 1));
        }
        ok &= declined(gpupipe::tryGpuApplyRadialBlur(unsupported, 12, 0));
        ok &= checkFallback(VideoEffect::createRadialBlur(12, 0));
        gate("G7_RadialBlurCpuParity", ok);
    }
    {
        bool ok = checkEffect("Sharpen", pattern, VideoEffect::createSharpen(1.2),
            [&](double *ms, QString *err) { return gpu.applySharpen(pattern, 1.2, ms, err); },
            [&](double *ms) { return gpupipe::tryGpuApplySharpen(pattern, 1.2, ms); });
        for (const QSize size : {QSize(2, 5), QSize(5, 2)}) {
            const QImage tiny = makeTestImage(size.width(), size.height());
            ok &= gpu.applySharpen(tiny, 1.2).isNull();
            ok &= declined(gpupipe::tryGpuApplySharpen(tiny, 1.2));
        }
        ok &= declined(gpupipe::tryGpuApplySharpen(unsupported, 1.2));
        for (double amount : {nanParam, infParam}) {
            ok &= gpu.applySharpen(src, amount).isNull();
            ok &= declined(gpupipe::tryGpuApplySharpen(src, amount));
        }
        ok &= checkFallback(VideoEffect::createSharpen(1.2));
        gate("G8_SharpenCpuParity", ok);
    }
    {
        bool ok = true;
        for (double radius : {0.45, 1.0}) {
            ok &= checkEffect(radius == 1 ? "Vignette boundary" : "Vignette",
                pattern, VideoEffect::createVignette(0.65, radius),
                [&](double *ms, QString *err) { return gpu.applyVignette(pattern, 0.65, radius, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyVignette(pattern, 0.65, radius, ms); },
                radius == 1 ? 0 : 2);
        }
        ok &= declined(gpupipe::tryGpuApplyVignette(unsupported, 0.65, 0.45));
        for (double bad : {nanParam, infParam}) {
            ok &= gpu.applyVignette(src, bad, 0.45).isNull();
            ok &= gpu.applyVignette(src, 0.65, bad).isNull();
            ok &= declined(gpupipe::tryGpuApplyVignette(src, bad, 0.45));
            ok &= declined(gpupipe::tryGpuApplyVignette(src, 0.65, bad));
        }
        ok &= checkFallback(VideoEffect::createVignette(0.65, 0.45));
        gate("G9_VignetteCpuParity", ok);
    }
    {
        auto glow = [&](const char *name, const QImage &input, double t, double r, double intensity) {
            return checkEffect(name, input, VideoEffect::createGlow(t, r, intensity),
                [&](double *ms, QString *err) { return gpu.applyGlow(input, t, r, intensity, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyGlow(input, t, r, intensity, ms); });
        };
        bool ok = glow("Glow opaque", makeOpaqueCopy(pattern), 170, 14, 1.8);
        ok &= glow("Glow translucent", pattern, 170, 14, 1.8);
        ok &= glow("Glow unblurred", src, 170, 0, 1.8);
        ok &= glow("Glow clamped", src, -1, 100, 4);
        for (double intensity : {0.0, -1.0}) {
            ok &= gpu.applyGlow(src, 170, 14, intensity).cacheKey() == src.cacheKey();
            ok &= gpupipe::tryGpuApplyGlow(src, 170, 14, intensity).cacheKey() == src.cacheKey();
        }
        for (double bad : {nanParam, infParam}) {
            ok &= gpu.applyGlow(src, bad, 14, 1.8).isNull();
            ok &= gpu.applyGlow(src, 170, bad, 1.8).isNull();
            ok &= gpu.applyGlow(src, 170, 14, bad).isNull();
            ok &= declined(gpupipe::tryGpuApplyGlow(src, bad, 14, 1.8));
            ok &= declined(gpupipe::tryGpuApplyGlow(src, 170, bad, 1.8));
            ok &= declined(gpupipe::tryGpuApplyGlow(src, 170, 14, bad));
        }
        ok &= declined(gpupipe::tryGpuApplyGlow(unsupported, 170, 14, 1.8));
        ok &= checkFallback(VideoEffect::createGlow(170, 14, 1.8));
        gate("G10_GlowCpuParity", ok);
    }
    {
        auto blur = [&](const QImage &input, double radius) {
            return checkEffect("BoxBlur", input, VideoEffect::createBlur(radius),
                [&](double *ms, QString *err) { return gpu.applyBoxBlur(input, radius, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyBoxBlur(input, radius, ms); });
        };
        bool ok = blur(pattern, 6);
        ok &= blur(makeTestImage(7, 1), 64.9);
        ok &= blur(src, -1);
        for (double bad : {100.0, 65.0, std::numeric_limits<double>::max(), nanParam, infParam}) {
            ok &= gpu.applyBoxBlur(src, bad).isNull();
            ok &= declined(gpupipe::tryGpuApplyBoxBlur(src, bad));
        }
        ok &= declined(gpupipe::tryGpuApplyBoxBlur(unsupported, 6));
        ok &= checkFallback(VideoEffect::createBlur(6));
        gate("G11_BoxBlurCpuParity", ok);
    }
    {
        auto mosaic = [&](const QImage &input, double size) {
            return checkEffect("Mosaic", input, VideoEffect::createMosaic(size),
                [&](double *ms, QString *err) { return gpu.applyMosaic(input, size, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyMosaic(input, size, ms); }, 0);
        };
        bool ok = mosaic(pattern, 12);
        // 1920 and 1080 are both multiples of 12. Exercise both partial edges separately.
        ok &= mosaic(makeTestImage(1919, 1079), 12);
        ok &= mosaic(makeTestImage(65, 67), 64.9);
        ok &= mosaic(src, -1);
        for (double bad : {128.0, 65.0, std::numeric_limits<double>::max(), nanParam, infParam}) {
            ok &= gpu.applyMosaic(src, bad).isNull();
            ok &= declined(gpupipe::tryGpuApplyMosaic(src, bad));
        }
        ok &= declined(gpupipe::tryGpuApplyMosaic(unsupported, 12));
        ok &= checkFallback(VideoEffect::createMosaic(12));
        gate("G12_MosaicCpuParity", ok);
    }

    {
        auto split = [&](double x, double y) {
            return checkEffect("RGBSplit", src, VideoEffect::createRGBSplit(x, y),
                [&](double *ms, QString *err) { return gpu.applyRGBSplit(src, x, y, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyRGBSplit(src, x, y, ms); }, 0);
        };
        bool ok = split(6.5, -3.5);
        ok &= split(-80, 74);
        ok &= gpu.applyRGBSplit(src, 0, 0).cacheKey() == src.cacheKey();
        ok &= gpupipe::tryGpuApplyRGBSplit(src, -0.49, 0.49).cacheKey() == src.cacheKey();
        ok &= gpu.applyRGBSplit(src, nanParam, 1).isNull();
        ok &= declined(gpupipe::tryGpuApplyRGBSplit(unsupported, 1, 2));
        ok &= declined(gpupipe::tryGpuApplyRGBSplit(src, nanParam, 1));
        ok &= declined(gpupipe::tryGpuApplyRGBSplit(src, 1, infParam));
        ok &= checkFallback(VideoEffect::createRGBSplit(-4, 8));
        gate("G13_RgbSplitCpuParity", ok);
    }
    {
        bool ok = true;
        for (double intensity : {0.45, 1.5, 3.0}) {
            ok &= checkEffect("FindEdges", src, VideoEffect::createFindEdges(intensity),
                [&](double *ms, QString *err) { return gpu.applyFindEdges(src, intensity, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyFindEdges(src, intensity, ms); });
            ok &= compareRgba(src, gpu.applyFindEdges(src, intensity)).maxAlpha == 0;
        }
        ok &= gpu.applyFindEdges(src, 0).cacheKey() == src.cacheKey();
        ok &= gpupipe::tryGpuApplyFindEdges(src, 0).cacheKey() == src.cacheKey();
        ok &= gpu.applyFindEdges(src, infParam).isNull();
        ok &= declined(gpupipe::tryGpuApplyFindEdges(unsupported, 1));
        ok &= declined(gpupipe::tryGpuApplyFindEdges(src, nanParam));
        ok &= checkFallback(VideoEffect::createFindEdges(1.25));
        gate("G14_FindEdgesCpuParity", ok);
    }
    {
        using Processor = VideoEffectProcessor;
        auto lens = [&](double k1, double k2, double scale, double x, double y, bool transparent) {
            const Processor::TransparentEdgeFillScope fill(transparent);
            return checkEffect("LensDistortion", src, VideoEffect::createLensDistortion(k1, k2, scale, x, y),
                [&](double *ms, QString *err) {
                    return gpu.applyLensDistortion(src, k1, k2, scale, x, y, transparent, ms, err);
                },
                [&](double *ms) {
                    return gpupipe::tryGpuApplyLensDistortion(src, k1, k2, scale, x, y, false, ms);
                });
        };
        bool ok = lens(-0.26, 0.04, 1.1, 0.12, -0.08, false);
        ok &= lens(0.3, 0, 1, 0, 0, false);
        ok &= lens(0.3, 0, 1, 0, 0, true);
        Processor::resetLensDistortionInvocationCount();
        ok &= gpu.applyLensDistortion(src, 0, 0, 1, 0, 0).cacheKey() == src.cacheKey();
        ok &= gpupipe::tryGpuApplyLensDistortion(src, 0, 0, 1, 0, 0).cacheKey() == src.cacheKey();
        Processor::setLensDistortionEnabledForTesting(false);
        ok &= gpupipe::tryGpuApplyLensDistortion(src, 0.3, 0, 1, 0, 0).cacheKey() == src.cacheKey();
        Processor::setLensDistortionEnabledForTesting(true);
        ok &= Processor::lensDistortionInvocationCount() == 0;
        const QImage black = gpu.applyLensDistortion(src, 0.3, 0, 1, 0, 0);
        const QImage clear = gpupipe::tryGpuApplyLensDistortion(src, 0.3, 0, 1, 0, 0, true);
        ok &= !black.isNull() && !clear.isNull() && black.pixel(0, 0) == qRgb(0, 0, 0)
            && clear.pixel(0, 0) == qRgba(0, 0, 0, 0) && Processor::lensDistortionInvocationCount() == 2;
        ok &= gpu.applyLensDistortion(src, 0, 0, nanParam, 0, 0).isNull();
        ok &= declined(gpupipe::tryGpuApplyLensDistortion(unsupported, 0.3, 0, 1, 0, 0));
        ok &= declined(gpupipe::tryGpuApplyLensDistortion(src, 0, 0, 1, infParam, 0));
        ok &= checkFallback(VideoEffect::createLensDistortion(0.3));
        Processor::resetLensDistortionInvocationCount();
        gate("G15_LensDistortionCpuParity", ok);
    }
    {
        using Fx = VideoEffectType;
        using Op = gpupipe::GpuEffectOp;
        auto chain = [&](const char *name, const std::vector<Op> &ops, int maxRgbTol = 2) {
            QElapsedTimer timer;
            timer.start();
            QImage cpu = src;
            for (const auto &op : ops) {
                VideoEffect effect;
                effect.type = op.type;
                effect.param1 = op.param1;
                effect.param2 = op.param2;
                effect.param3 = op.param3;
                if (op.type == Fx::LensDistortion)
                    effect = VideoEffect::createLensDistortion(op.param1, op.param2, op.param3,
                                                               op.centerX, op.centerY);
                const VideoEffectProcessor::TransparentEdgeFillScope fill(op.transparentEdge);
                cpu = VideoEffectProcessor::applyEffect(cpu, effect);
            }
            const double cpuMs = double(timer.nsecsElapsed()) / 1e6;
            double gpuMs = 0, sharedMs = 0;
            QString err;
            const QImage out = gpu.applyEffectChain(src, ops, &gpuMs, &err);
            const QImage shared = gpupipe::tryGpuApplyEffectChain(src, ops, &sharedMs);
            const ImageDiff d = compareRgba(cpu, out);
            const ImageDiff ds = compareRgba(cpu, shared);
            std::cout << "  " << name << " cpuMs=" << cpuMs << " gpuMs=" << gpuMs
                      << " sharedGpuMs=" << sharedMs << " maxRgb=" << d.maxRgb << " alpha=" << d.maxAlpha
                      << " shared=" << ds.maxRgb << "/" << ds.maxAlpha << " err=" << err.toStdString() << "\n";
            return out.format() == cpu.format() && shared.format() == cpu.format()
                && d.maxRgb <= maxRgbTol && d.maxAlpha <= 2 && ds.maxRgb <= maxRgbTol && ds.maxAlpha <= 2
                && !gpupipe::lastGpuCallHadTransientFailure();
        };
        // GaussianBlur's +-1 rounding is amplified by Sharpen's high-pass kernel (tol <= 3).
        bool ok = chain("GaussianBlur->Sharpen->Vignette",
                        {{Fx::GaussianBlur, 2}, {Fx::Sharpen, 0.4}, {Fx::Vignette, 0.65, 0.45}}, 3);
        ok &= chain("Glow->RGBSplit->FindEdges",
                    {{Fx::Glow, 170, 6, 1.2}, {Fx::RGBSplit, -4, 3}, {Fx::FindEdges, 0.5}});
        ok &= chain("LensDistortion->BoxBlur->Vignette",
                    {{Fx::LensDistortion, 0.3, 0, 1, 0, 0, true}, {Fx::Blur, 3}, {Fx::Vignette, 0.6, 0.5}});
        ok &= chain("Mosaic->RGBSplit->Bloom",
                    {{Fx::Mosaic, 7}, {Fx::RGBSplit, 3, -5}, {Fx::Bloom, 120, 4, 1.1}});
        ok &= chain("Sharpen->RadialBlur", {{Fx::Sharpen, 1}, {Fx::RadialBlur, 5, 1}});
        ok &= chain("Spin->RGBSplit", {{Fx::RadialBlur, 12, 0}, {Fx::RGBSplit, 3, 1}});
        ok &= chain("BoxBlur->RGBSplit", {{Fx::Blur, 2}, {Fx::RGBSplit, 1, 2}});
        ok &= chain("Vignette->IdentityLens", {{Fx::Vignette, 0.5, 0.6}, {Fx::LensDistortion, 0, 0, 1}});
        ok &= declined(gpupipe::tryGpuApplyEffectChain(src, {{Fx::RGBSplit, 2}, {Fx::Sharpen, nanParam}}));

        // The timeline carries lens alpha separately across the two RGB888 passes.
        ClipInfo clip;
        clip.isAdjustment = true;
        clip.outPoint = clip.duration = 2.0;
        clip.effects = {VideoEffect::createLensDistortion(0.3), VideoEffect::createBlur(3),
                        VideoEffect::createVignette(0.6, 0.5)};
        const tlrender::EchoFrameProvider none = [](double, double) { return QImage(); };
        auto render = [&]() { return tlrender::applyClipFxPackWithEcho(src, clip, 1, 1, none); };
        qputenv(kPipeEnv, "0");
        const QImage cpu = render();
        qputenv(kPipeEnv, "1");
        VideoEffectProcessor::resetLensDistortionInvocationCount();
        const ImageDiff timeline = compareRgba(cpu, render());
        ok &= timeline.maxRgb <= 2 && timeline.maxAlpha <= 2
            && VideoEffectProcessor::lensDistortionInvocationCount() == 1;
        gpupipe::injectGpuDeviceRemovedForTest(true);
        const QImage fallback = render();
        gpupipe::injectGpuDeviceRemovedForTest(false);
        ok &= fallback == cpu && gpupipe::lastGpuCallHadTransientFailure()
            && gpupipe::gpuConsecutiveFailureCount() == 2
            && VideoEffectProcessor::lensDistortionInvocationCount() == 2;
        gpupipe::resetGpuCircuitBreakerForTest();
        VideoEffectProcessor::resetLensDistortionInvocationCount();
        gate("G16_MultiEffectZeroCopyChainParity", ok);
    }

    {
        bool ok = true;
        for (double angle : {-47.5, 0.0, 30.0, 135.0}) {
            ok &= checkEffect("DirectionalBlur", src, VideoEffect::createDirectionalBlur(angle, 8.5),
                [&](double *ms, QString *err) { return gpu.applyDirectionalBlur(src, angle, 8.5, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyDirectionalBlur(src, angle, 8.5, ms); });
        }
        ok &= gpu.applyDirectionalBlur(src, 30, 0).cacheKey() == src.cacheKey();
        ok &= gpupipe::tryGpuApplyDirectionalBlur(src, 30, 0).cacheKey() == src.cacheKey();
        ok &= gpu.applyDirectionalBlur(src, nanParam, 2).isNull();
        ok &= declined(gpupipe::tryGpuApplyDirectionalBlur(src, 30, infParam));
        ok &= checkFallback(VideoEffect::createDirectionalBlur(37, 8.5));
        gate("G17_DirectionalBlurCpuParity", ok);
    }
    {
        bool ok = true;
        for (double angle : {-47.5, 0.0, 30.0, 135.0}) {
            ok &= checkEffect("Emboss", src, VideoEffect::createEmboss(angle, 1.7),
                [&](double *ms, QString *err) { return gpu.applyEmboss(src, angle, 1.7, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyEmboss(src, angle, 1.7, ms); });
        }
        ok &= gpu.applyEmboss(src, 30, 0).cacheKey() == src.cacheKey();
        ok &= gpupipe::tryGpuApplyEmboss(src, 30, 0).cacheKey() == src.cacheKey();
        ok &= gpu.applyEmboss(src, nanParam, 2).isNull();
        ok &= declined(gpupipe::tryGpuApplyEmboss(src, 30, infParam));
        ok &= checkFallback(VideoEffect::createEmboss(37, 1.7));
        gate("G18_EmbossCpuParity", ok);
    }
    {
        bool ok = true;
        for (double phase : {0.0, 33.5, 270.0}) {
            ok &= checkEffect("WaveWarp", src, VideoEffect::createWaveWarp(9, 36, phase),
                [&](double *ms, QString *err) { return gpu.applyWaveWarp(src, 9, 36, phase, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyWaveWarp(src, 9, 36, phase, ms); });
        }
        ok &= gpu.applyWaveWarp(src, 0, 32, 45).cacheKey() == src.cacheKey();
        ok &= gpupipe::tryGpuApplyWaveWarp(src, 0, 32, 45).cacheKey() == src.cacheKey();
        ok &= gpu.applyWaveWarp(src, 8, nanParam, 45).isNull();
        ok &= declined(gpupipe::tryGpuApplyWaveWarp(src, 8, 32, infParam));
        ok &= checkFallback(VideoEffect::createWaveWarp(9, 36, 37));
        gate("G19_WaveWarpCpuParity", ok);
    }
    {
        bool ok = true;
        for (double phase : {0.0, 33.5, 270.0}) {
            ok &= checkEffect("Ripple", src, VideoEffect::createRipple(12, 41.5, phase),
                [&](double *ms, QString *err) { return gpu.applyRipple(src, 12, 41.5, phase, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyRipple(src, 12, 41.5, phase, ms); });
        }
        const QImage odd = makeTestImage(129, 97);
        ok &= checkEffect("Ripple center axes", odd, VideoEffect::createRipple(9, 36, 30),
            [&](double *ms, QString *err) { return gpu.applyRipple(odd, 9, 36, 30, ms, err); },
            [&](double *ms) { return gpupipe::tryGpuApplyRipple(odd, 9, 36, 30, ms); });
        ok &= gpu.applyRipple(src, 0, 32, 45).cacheKey() == src.cacheKey();
        ok &= gpupipe::tryGpuApplyRipple(src, 0, 32, 45).cacheKey() == src.cacheKey();
        ok &= gpu.applyRipple(src, 8, nanParam, 45).isNull();
        ok &= declined(gpupipe::tryGpuApplyRipple(src, 8, 32, infParam));
        ok &= checkFallback(VideoEffect::createRipple(12, 41.5, 37));
        gate("G20_RippleCpuParity", ok);
    }
    {
        using Fx = VideoEffectType;
        using Op = gpupipe::GpuEffectOp;
        ClipInfo clip;
        clip.isAdjustment = true;
        clip.outPoint = clip.duration = 2.0;
        clip.colorCorrection.liftR = 0.2;
        clip.colorCorrection.gammaG = 0.3;
        clip.colorCorrection.gainB = -0.25;
        gpupipe::GpuClipChainParams grade;
        grade.hasGrade = true;
        grade.grade.lift[0] = 0.1f;
        grade.grade.gain[0] = 1.1f;
        grade.grade.gamma[1] = float(std::pow(2.0, 0.3));
        grade.grade.gain[2] = float(std::pow(2.0, -0.5));
        const tlrender::EchoFrameProvider none = [](double, double) { return QImage(); };
        auto fused = [&](const char *name, const std::vector<Op> &ops, int tolerance) {
            clip.effects.clear();
            for (const auto &op : ops) {
                VideoEffect effect;
                effect.type = op.type;
                effect.param1 = op.param1;
                effect.param2 = op.param2;
                effect.param3 = op.param3;
                clip.effects.push_back(effect);
            }
            qputenv(kPipeEnv, "0");
            QElapsedTimer timer;
            timer.start();
            // With an adjustment clip these two public stages call
            // gradeClipNativeFrame and applyClipFxPack respectively.
            const QImage graded = tlrender::prepareClipSourceForEcho(src, clip, 1);
            const QImage cpu = tlrender::applyClipFxPackWithEcho(graded, clip, 1, 1, none);
            const double cpuMs = double(timer.nsecsElapsed()) / 1e6;
            const QImage stack = tlrender::applyClipFxStackFromSource(src, clip, 1);
            qputenv(kPipeEnv, "1");
            double gpuMs = 0, sharedMs = 0;
            QString err;
            const QImage direct = gpu.applyGradeAndEffectChain(src, grade, ops, &gpuMs, &err);
            const QImage shared = gpupipe::tryGpuApplyGradeAndEffectChain(src, grade, ops, &sharedMs);
            const QImage timeline = tlrender::applyClipFxStackFromSource(src, clip, 1);
            bool ok = !cpu.isNull() && stack == cpu && !gpupipe::gpuConsecutiveFailureCount();
            std::cout << "  " << name << " cpuMs=" << cpuMs << " gpuMs=" << gpuMs
                      << " sharedGpuMs=" << sharedMs << " err=" << err.toStdString();
            for (const auto &out : {direct, shared, timeline}) {
                const auto d = compareRgba(cpu, out);
                std::cout << " rgb/alpha=" << d.maxRgb << "/" << d.maxAlpha;
                ok &= out.format() == QImage::Format_RGBA8888 && d.maxRgb <= tolerance && d.maxAlpha <= 2;
            }
            std::cout << "\n";
            gpupipe::injectGpuDeviceRemovedForTest(true);
            const QImage fallback = tlrender::applyClipFxStackFromSource(src, clip, 1);
            gpupipe::injectGpuDeviceRemovedForTest(false);
            // Fusion, then the ordinary suffix and terminal effect (or LUT
            // and suffix) each encounter the injected device removal.
            ok &= fallback == cpu && gpupipe::isGpuCircuitBroken();
            gpupipe::resetGpuCircuitBreakerForTest();
            return ok;
        };
        bool ok = fused("LGG->GaussianBlur->Sharpen->Vignette",
                        {{Fx::GaussianBlur, 2}, {Fx::Sharpen, 0.4}, {Fx::Vignette, 0.65, 0.45}}, 3);
        ok &= declined(gpupipe::tryGpuApplyGradeAndEffectChain(src, grade, {{Fx::Bloom, 127.5, 2, 1}}));
        ok &= declined(gpupipe::tryGpuApplyGradeAndEffectChain(src, grade,
                                                               {{Fx::RGBSplit, 1}, {Fx::Glow, 128, 2, 1}}));
        clip.lutFilePath = grade.lutCubePath = cubePath;
        clip.lutIntensity = grade.grade.lutIntensity = 0.75f;
        ok &= fused("LGG+LUT->WaveWarp->Emboss", {{Fx::WaveWarp, 9, 36, 30}, {Fx::Emboss, 45, 0.6}}, 2);
        ok &= fused("LGG+LUT->Vignette->Ripple->Emboss",
                    {{Fx::Vignette, 0.5, 0.6}, {Fx::Ripple, 7, 37, 45}, {Fx::Emboss, -30, 0.5}}, 2);
        // Invert leaves an opaque RGB result and a separate translucent
        // carrier. Both active and bypassed warps must restart from raw RGB.
        clip.colorCorrection = {};
        clip.lutFilePath.clear();
        for (const auto &warp : {VideoEffect::createWaveWarp(7, 36, 30), VideoEffect::createRipple(7, 37, 45),
                                 VideoEffect::createWaveWarp(0, 36, 30), VideoEffect::createRipple(0, 37, 45)}) {
            clip.effects = {VideoEffect::createInvert(), warp, VideoEffect::createEmboss(45, 0.6)};
            qputenv(kPipeEnv, "0");
            const QImage cpu = tlrender::applyClipFxStackFromSource(src, clip, 1);
            qputenv(kPipeEnv, "1");
            const QImage out = tlrender::applyClipFxStackFromSource(src, clip, 1);
            const auto d = compareRgba(cpu, out);
            ok &= !out.isNull() && d.maxAlpha == 0 && d.maxRgb <= 2 && !gpupipe::gpuConsecutiveFailureCount();
        }
        gate("G21_GradeAndEffectChainZeroCopyParity", ok);
    }

    {
        gpupipe::resetGpuCircuitBreakerForTest();
        QImage ramp(4097, 17, QImage::Format_RGBA64);
        for (int y = 0; y < ramp.height(); ++y) {
            auto *line = reinterpret_cast<QRgba64 *>(ramp.scanLine(y));
            for (int x = 0; x < ramp.width(); ++x)
                line[x] = QRgba64::fromRgba64(18000 + x, 12000 + y * 900, 44000 - x,
                                              32001 + x + 100 * y);
        }
        gpupipe::GpuGradeParams raw;
        raw.raw.enabled = true;
        raw.raw.exposureEv = 0.4;
        raw.raw.colorTempK = 6350;
        const auto grade16 = makeChain(true, raw, false, {});
        auto chain16 = makeChain(true, raw, true, makeFx(2, 0, 0.45f), cubePath);
        chain16.grade.lutIntensity = 0.6f;
        auto sharp16 = chain16;
        sharp16.fx = makeFx(0, 0.8f, 0.45f);

        int worst = 0;
        int minLevels = 65536;
        auto check16 = [&](const QImage &input, const QImage &out, const QImage &cpu = QImage()) {
            if (out.size() != input.size() || out.format() != input.format())
                return false;
            std::vector<bool> seen(65536);
            int levels = 0;
            bool fine = false;
            for (int y = 0; y < out.height(); ++y) {
                const auto *in = reinterpret_cast<const QRgba64 *>(input.constScanLine(y));
                const auto *line = reinterpret_cast<const QRgba64 *>(out.constScanLine(y));
                const auto *expected = cpu.isNull() ? nullptr
                    : reinterpret_cast<const QRgba64 *>(cpu.constScanLine(y));
                for (int x = 0; x < out.width(); ++x) {
                    const auto px = line[x];
                    if (px.alpha() != in[x].alpha())
                        return false;
                    if (!seen[px.red()]) {
                        seen[px.red()] = true;
                        ++levels;
                    }
                    fine |= px.red() % 257 != 0;
                    if (expected) {
                        worst = std::max({worst, std::abs(int(px.red()) - expected[x].red()),
                            std::abs(int(px.green()) - expected[x].green()),
                            std::abs(int(px.blue()) - expected[x].blue())});
                    }
                }
            }
            minLevels = std::min(minLevels, levels);
            return levels > 256 && fine && worst <= 512;
        };
        bool ok = true;
        for (const auto &input : {ramp, ramp.convertToFormat(QImage::Format_RGBA64_Premultiplied)}) {
            const QImage cpu = cameraraw::developFrame(input, raw.raw);
            ok &= !cpu.isNull() && check16(input, gpu.processGrade16(input, raw), cpu);
            ok &= check16(input, gpupipe::tryGpuRunFullClipChain16(input, grade16), cpu);
            const QImage blurred = gpu.runFullClipChain16(input, chain16);
            const QImage sharpened = gpupipe::tryGpuRunFullClipChain16(input, sharp16);
            ok &= check16(input, blurred) && check16(input, sharpened);
            ok &= blurred != sharpened && blurred != gpu.runFullClipChain16(input, grade16);
        }

        ClipInfo clip;
        clip.cameraRaw = raw.raw;
        clip.lutFilePath = cubePath;
        clip.lutIntensity = 0.6;
        auto timelineGrade = [&](const gpupipe::GpuClipChainParams &expected) {
            const QImage out = tlrender::prepareClipSourceForEcho(ramp, clip, 0.0);
            return check16(ramp, out) && out == gpu.runFullClipChain16(ramp, expected);
        };
        auto timelineChain = chain16;
        timelineChain.hasFx = false;
        ok &= timelineGrade(timelineChain);
        clip.cameraRaw = {};
        timelineChain.grade.raw = {};
        ok &= timelineGrade(timelineChain);
        clip.colorCorrection.liftR = 0.2;
        timelineChain.grade.lift[0] = 0.1f;
        timelineChain.grade.gain[0] = 1.1f;
        ok &= timelineGrade(timelineChain);

        for (const QImage &bad : {QImage(), src.convertToFormat(QImage::Format_RGBA8888),
                                  QImage(8193, 1, QImage::Format_RGBA64), QImage(1, 8193, QImage::Format_RGBA64)}) {
            ok &= gpu.processGrade16(bad, raw).isNull() && gpu.runFullClipChain16(bad, chain16).isNull();
            ok &= declined(gpupipe::tryGpuRunFullClipChain16(bad, chain16));
        }
        auto invalid = chain16;
        invalid.grade.raw.tint = nanParam;
        ok &= gpu.processGrade16(ramp, invalid.grade).isNull() && gpu.runFullClipChain16(ramp, invalid).isNull();
        ok &= declined(gpupipe::tryGpuRunFullClipChain16(ramp, invalid));
        invalid = chain16;
        invalid.grade.gamma[1] = std::numeric_limits<float>::infinity();
        ok &= declined(gpupipe::tryGpuRunFullClipChain16(ramp, invalid));
        invalid = chain16;
        invalid.fx.blurRadius = std::numeric_limits<float>::quiet_NaN();
        ok &= declined(gpupipe::tryGpuRunFullClipChain16(ramp, invalid));

        const QImage uhd = ramp.scaled(3840, 2160);
        double ms = 0;
        const QImage result = gpu.runFullClipChain16(uhd, chain16, &ms);
        ok &= result.size() == QSize(3840, 2160) && result.format() == QImage::Format_RGBA64 && ms > 0;
        gate("G22_Rgba64GpuGradeAndFxPrecision16", ok,
             QStringLiteral("minRedLevels=%1 maxRawDiff16=%2 4K RGBA64 Grade+FX=%3 ms")
                 .arg(minLevels).arg(worst).arg(ms, 0, 'f', 2));
    }

    // Compare the renderer and the explicit VRAM chain independently, so a
    // renderer fallback cannot conceal a missing pass or a broken carrier.
    auto carried = [&](const QImage &input, QVector<VideoEffect> effects, int alphaTolerance = 0) {
        ClipInfo clip;
        clip.isAdjustment = true;
        clip.outPoint = clip.duration = 2;
        clip.effects = effects;
        std::vector<gpupipe::GpuEffectOp> ops;
        for (const auto &e : effects) {
            gpupipe::GpuEffectOp op{e.type, e.param1, e.param2, e.param3};
            op.keyColor = e.keyColor;
            op.carryAlpha = true;
            ops.push_back(op);
        }
        qputenv(kPipeEnv, "0");
        const QImage cpu = tlrender::applyClipFxStackFromSource(input, clip, 1);
        qputenv(kPipeEnv, "1");
        const QImage timeline = tlrender::applyClipFxStackFromSource(input, clip, 1);
        const QImage chain = gpu.applyEffectChain(input, ops);
        for (const auto &out : {timeline, chain}) {
            const auto d = compareRgba(cpu, out);
            if (out.format() != QImage::Format_RGBA8888 || d.maxRgb > 2 || d.maxAlpha > alphaTolerance) {
                std::cout << "  carry maxRgb=" << d.maxRgb << " alpha=" << d.maxAlpha << "\n";
                return false;
            }
        }
        return !gpupipe::gpuConsecutiveFailureCount();
    };
    const QColor green(10, 245, 20);
    QImage screen = src.copy();
    for (int y = 0; y < screen.height(); ++y) {
        for (int x = 0; x < screen.width() / 2; ++x) {
            const int spill = (x / 16) * 10;
            screen.setPixelColor(x, y, QColor(10 + spill, 245, 20, (y % 4) * 85));
        }
    }
    const auto chroma = VideoEffect::createChromaKey(green, 20, 40);
    const auto vignette = VideoEffect::createVignette(0.6, 0.4);
    {
        bool ok = checkEffect("ChromaKey", screen, chroma,
            [&](double *ms, QString *err) { return gpu.applyChromaKey(screen, green, 20, 40, ms, err); },
            [&](double *ms) { return gpupipe::tryGpuApplyChromaKey(screen, green, 20, 40, ms); }, 1);
        for (const auto &input : {screen, makeOpaqueCopy(screen)})
            ok &= carried(input, {chroma, VideoEffect::createGaussianBlur(2), vignette}, 1);
        ok &= carried(screen, {chroma, vignette});
        ok &= carried(screen, {chroma, vignette, VideoEffect::createLensDistortion(0.3)}, 2);
        ok &= declined(gpupipe::tryGpuApplyChromaKey(src, green, nanParam, 10));
        ok &= checkFallback(chroma);
        gate("G23_ChromaKeyCpuParity", ok);
    }
    {
        bool ok = true;
        for (double soft : {0.0, 0.15, 0.8}) {
            const auto key = VideoEffect::createLumaKey(0.72, 0.23, soft);
            ok &= checkEffect("LumaKey", src, key,
                [&](double *ms, QString *err) { return gpu.applyLumaKey(src, 0.72, 0.23, soft, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyLumaKey(src, 0.72, 0.23, soft, ms); }, 1);
            ok &= carried(makeOpaqueCopy(src), {key, VideoEffect::createBlur(2)}, soft == 0 ? 0 : 1);
        }
        QImage ramp(256, 1, QImage::Format_ARGB32);
        for (int x = 0; x < 256; ++x)
            ramp.setPixel(x, 0, qRgba(x, x, x, 127));
        ok &= checkEffect("LumaKey hard endpoints", ramp, VideoEffect::createLumaKey(0.2, 0.6, 0),
            [&](double *ms, QString *err) { return gpu.applyLumaKey(ramp, 0.2, 0.6, 0, ms, err); },
            [&](double *ms) { return gpupipe::tryGpuApplyLumaKey(ramp, 0.2, 0.6, 0, ms); }, 0);
        VideoEffectProcessor::setKeyersEnabledForTesting(false);
        ok &= gpu.applyLumaKey(src, 0, 1, 0).cacheKey() == src.cacheKey();
        ok &= gpupipe::tryGpuApplyColorKey(src, green, 1, 0).cacheKey() == src.cacheKey();
        VideoEffectProcessor::setKeyersEnabledForTesting(true);
        ok &= declined(gpupipe::tryGpuApplyLumaKey(src, 0, 1, infParam));
        ok &= checkFallback(VideoEffect::createLumaKey());
        gate("G24_LumaKeyCpuParity", ok);
    }
    {
        bool ok = true;
        for (double soft : {0.0, 0.12}) {
            const auto key = VideoEffect::createColorKey(green, 0.06, soft);
            ok &= checkEffect("ColorKey", screen, key,
                [&](double *ms, QString *err) { return gpu.applyColorKey(screen, green, 0.06, soft, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyColorKey(screen, green, 0.06, soft, ms); }, 1);
            ok &= carried(screen, {key, vignette}, soft == 0 ? 0 : 1);
        }
        ok &= declined(gpupipe::tryGpuApplyColorKey(src, green, 0, nanParam));
        ok &= checkFallback(VideoEffect::createColorKey(green, 0.1, 0.2));
        gate("G25_ColorKeyCpuParity", ok);
    }
    const QImage oddWarp = makeTestImage(129, 97);
    {
        bool ok = true;
        for (const auto &input : {src, oddWarp}) {
            for (double value : {-120.0, 70.0}) {
                ok &= checkEffect("Bulge", input, VideoEffect::createBulge(value, 0.9),
                    [&](double *ms, QString *err) { return gpu.applyBulge(input, value, 0.9, ms, err); },
                    [&](double *ms) { return gpupipe::tryGpuApplyBulge(input, value, 0.9, ms); }, 0);
            }
        }
        const auto warp = VideoEffect::createBulge(75, 1);
        ok &= carried(screen, {chroma, warp, vignette});
        ok &= carried(screen, {chroma, vignette, warp});
        ok &= gpu.applyBulge(src, 0, 1).cacheKey() == src.cacheKey();
        ok &= gpupipe::tryGpuApplyBulge(src, 20, 0).cacheKey() == src.cacheKey();
        ok &= declined(gpupipe::tryGpuApplyBulge(src, nanParam, 1));
        ok &= checkFallback(warp);
        gate("G26_BulgeCpuParity", ok);
    }
    {
        bool ok = true;
        for (const auto &input : {src, oddWarp}) {
            for (double value : {-135.0, 270.0}) {
                ok &= checkEffect("Twirl", input, VideoEffect::createTwirl(value, 0.9),
                    [&](double *ms, QString *err) { return gpu.applyTwirl(input, value, 0.9, ms, err); },
                    [&](double *ms) { return gpupipe::tryGpuApplyTwirl(input, value, 0.9, ms); }, 0);
            }
        }
        const auto warp = VideoEffect::createTwirl(75, 1);
        ok &= carried(screen, {chroma, warp, vignette});
        ok &= carried(screen, {chroma, vignette, warp});
        ok &= gpu.applyTwirl(src, 0, 1).cacheKey() == src.cacheKey();
        ok &= gpupipe::tryGpuApplyTwirl(src, 20, 0).cacheKey() == src.cacheKey();
        ok &= declined(gpupipe::tryGpuApplyTwirl(src, nanParam, 1));
        ok &= checkFallback(warp);
        gate("G27_TwirlCpuParity", ok);
    }
    {
        bool ok = true;
        for (double value : {-120.0, 40.0, 100.0}) {
            ok &= checkEffect("Vibrance", src, VideoEffect::createVibrance(value),
                [&](double *ms, QString *err) { return gpu.applyVibrance(src, value, ms, err); },
                [&](double *ms) { return gpupipe::tryGpuApplyVibrance(src, value, ms); }, 1);
            ok &= compareRgba(src, gpu.applyVibrance(src, value)).maxAlpha == 0;
        }
        const QImage rgb = src.convertToFormat(QImage::Format_RGB888);
        ok &= gpu.applyVibrance(rgb, 0).cacheKey() == rgb.cacheKey();
        ok &= gpupipe::tryGpuApplyVibrance(rgb, 0).cacheKey() == rgb.cacheKey();
        ok &= gpu.applyVibrance(rgb, 50).format() == QImage::Format_ARGB32;
        ok &= declined(gpupipe::tryGpuApplyVibrance(src, infParam));
        ok &= checkFallback(VideoEffect::createVibrance(80));
        gpupipe::GpuClipChainParams grade;
        grade.hasGrade = true;
        grade.grade.lift[0] = 0.1f;
        using Fx = VideoEffectType;
        for (const auto type : {Fx::LumaKey, Fx::ChromaKey, Fx::ColorKey, Fx::Vibrance})
            ok &= declined(gpupipe::tryGpuApplyGradeAndEffectChain(src, grade, {{type, 0.5, 0.1}}));
        ok &= !gpu.applyGradeAndEffectChain(src, grade, {{Fx::Bulge, 75, 1}, {Fx::Twirl, -90, 0.8},
                                                       {Fx::Vibrance, -40}}).isNull();
        gate("G28_VibranceCpuParity", ok);
    }

    using Fx = VideoEffectType;
    using Op = gpupipe::GpuEffectOp;
    Op tint{Fx::Tint, 0.42};
    tint.keyColor = QColor(213, 91, 147);
    const std::vector<Op> tones{{Fx::Exposure, 0.5}, {Fx::HueSaturation, -37, -20, 7}, tint};
    auto toEffect = [](const Op &op) {
        VideoEffect e;
        e.type = op.type;
        e.param1 = op.param1;
        e.param2 = op.param2;
        e.param3 = op.param3;
        e.keyColor = op.keyColor;
        return e;
    };
    {
        bool ok = true;
        const std::vector<Op> cases{
            tones[0], {Fx::BrightnessContrast, 12, -34}, tones[1], {Fx::Levels, 23, 211, 1.4},
            {Fx::BlackWhite, 0.45, 0.72, -0.17}, {Fx::Sepia, 0.8}, {Fx::Grayscale},
            {Fx::Invert}, {Fx::Posterize, 6.5}, {Fx::Threshold, 127.5}, tint,
            {Fx::Exposure, -8}, {Fx::BrightnessContrast, -120, 150}, {Fx::Levels, 255, 12, 0},
            {Fx::HueSaturation, 200, 140, -32}, {Fx::Posterize, 1}, {Fx::Threshold, 128}};
        for (const auto &op : cases) {
            const auto cpu = VideoEffectProcessor::applyEffect(src, toEffect(op));
            QString err;
            double ms = 0, sharedMs = 0;
            const auto direct = gpu.applyEffectChain(src, {op}, &ms, &err);
            const auto shared = gpupipe::tryGpuApplyEffectChain(src, {op}, &sharedMs);
            const auto d = compareRgba(cpu, direct);
            std::cout << "  tone=" << int(op.type) << " rgb/alpha=" << d.maxRgb << "/" << d.maxAlpha
                      << " ms=" << ms << " err=" << err.toStdString() << "\n";
            ok &= d.maxRgb <= 2 && d.maxAlpha == 0 && direct.format() == cpu.format()
               && direct == shared && ms > 0 && sharedMs > 0;
        }
        for (const auto &op : std::vector<Op>{{Fx::Exposure}, {Fx::BrightnessContrast}, {Fx::HueSaturation},
                                             {Fx::Levels, 0, 255, 1}, {Fx::Posterize, 256}, {Fx::Tint, -1}})
            ok &= gpu.applyEffectChain(src, {op}).cacheKey() == src.cacheKey();
        ok &= declined(gpupipe::tryGpuApplyEffectChain(unsupported, tones));
        ok &= declined(gpupipe::tryGpuApplyEffectChain(src, {{Fx::Exposure, nanParam}}));
        gate("G29_ColorToneCpuParity", ok);
    }
    {
        auto ops = tones;
        ops.push_back({Fx::GaussianBlur, 2});
        ops.push_back({Fx::Vignette, 0.6, 0.45});
        ClipInfo clip;
        clip.isAdjustment = true;
        clip.outPoint = clip.duration = 2;
        clip.colorCorrection.gainB = -0.5;
        for (const auto &op : ops) clip.effects.push_back(toEffect(op));
        gpupipe::GpuClipChainParams grade;
        grade.hasGrade = true;
        grade.grade.gain[2] = 0.5f;
        qputenv(kPipeEnv, "0");
        const auto cpu = tlrender::applyClipFxStackFromSource(src, clip, 1);
        qputenv(kPipeEnv, "1");
        double ms = 0;
        const auto fused = gpu.applyGradeAndEffectChain(src, grade, ops, &ms);
        const auto timeline = tlrender::applyClipFxStackFromSource(src, clip, 1);
        const auto d = compareRgba(cpu, fused);

        // Shift the red ramp to just below a byte boundary before steep tones.
        clip.colorCorrection.liftR = 2.0 * (1.0 - 1e-7) / 255.0;
        clip.colorCorrection.gammaG = 0.2;
        const auto levels = VideoEffect::createLevels(100, 110, 1.0);
        const auto contrast = VideoEffect::createBrightnessContrast(0, 100);
        auto timelineDiff = [&](const QVector<VideoEffect> &effects) {
            clip.effects = effects;
            qputenv(kPipeEnv, "0");
            const auto cpuFrame = tlrender::applyClipFxStackFromSource(src, clip, 1);
            qputenv(kPipeEnv, "1");
            const auto gpuFrame = tlrender::applyClipFxStackFromSource(src, clip, 1);
            return compareRgba(cpuFrame, gpuFrame);
        };
        const auto levelsDiff = timelineDiff({levels});
        const auto contrastDiff = timelineDiff({contrast});
        const auto stackedDiff = timelineDiff({levels, contrast});
        const auto meetsParity = [](const ImageDiff &diff) { return diff.maxRgb <= 2 && diff.maxAlpha == 0; };
        gate("G30_GradeToneSpatialFusion",
             ms > 0 && meetsParity(d) && fused == timeline
                 && meetsParity(levelsDiff) && meetsParity(contrastDiff) && meetsParity(stackedDiff),
             QStringLiteral("gpuMs=%1 rgb=%2 alpha=%3 timeline=%4 levels=%5/%6 contrast=%7/%8 stacked=%9/%10")
                 .arg(ms).arg(d.maxRgb).arg(d.maxAlpha).arg(compareRgba(cpu, timeline).maxRgb)
                 .arg(levelsDiff.maxRgb).arg(levelsDiff.maxAlpha)
                 .arg(contrastDiff.maxRgb).arg(contrastDiff.maxAlpha)
                 .arg(stackedDiff.maxRgb).arg(stackedDiff.maxAlpha));
    }
    using T = TransitionType;
    Transition clock;
    clock.type = T::ClockWipe;
    clock.softness = 0.37;
    clock.borderWidth = 3.5;
    clock.borderColor = QColor(231, 45, 79);
    {
        bool ok = true;
        const QImage target = makeTestImage(103, 117).mirrored(true, true);
        for (T type : {T::CrossDissolve, T::FadeIn, T::FadeOut, T::WipeLeft, T::WipeRight,
                       T::WipeUp, T::WipeDown, T::BarnDoorHorizontal, T::BarnDoorVertical,
                       T::BarnDoorHClose, T::BarnDoorVClose, T::IrisRound, T::IrisRoundClose,
                       T::IrisBox, T::IrisBoxClose, T::ClockWipe, T::ClockWipeCCW}) {
            for (bool edges : {false, true}) {
                Transition tr = edges ? clock : Transition{};
                tr.type = type;
                for (double p : {0.0, 0.37, 0.5, 1.0}) {
                    qputenv(kPipeEnv, "0");
                    const auto cpu = OverlayRenderer::applyTransition(src, target, tr, p);
                    qputenv(kPipeEnv, "1");
                    double ms = 0;
                    QString err;
                    const auto out = gpu.applyTransition(src, target, tr, p, &ms, &err);
                    const int before = OverlayRenderer::edgeParamsCallCountForTest();
                    const auto overlay = OverlayRenderer::applyTransition(src, target, tr, p);
                    const auto d = compareRgba(cpu, out);
                    const bool pass = d.maxRgb <= 2 && d.maxAlpha == 0 && ms > 0 && out == overlay
                        && out.format() == cpu.format() && !gpupipe::gpuConsecutiveFailureCount()
                        && OverlayRenderer::edgeParamsCallCountForTest() == before + int(edges && supportsEdgeParams(type));
                    if (!pass)
                        std::cout << "  transition=" << int(type) << " edges=" << edges << " p=" << p
                                  << " rgb=" << d.maxRgb << " err=" << err.toStdString() << "\n";
                    ok &= pass;
                }
            }
        }
        Transition slide;
        slide.type = T::SlideLeft;
        ok &= declined(gpupipe::tryGpuApplyTransition(src, target, slide, 0.5));
        ok &= declined(gpupipe::tryGpuApplyTransition(src, unsupported, clock, 0.5));
        qputenv(kPipeEnv, "0");
        const auto cpu = OverlayRenderer::applyTransition(src, target, clock, 0.4);
        qputenv(kPipeEnv, "1");
        gpupipe::injectGpuDeviceRemovedForTest(true);
        const auto fallback = OverlayRenderer::applyTransition(src, target, clock, 0.4);
        gpupipe::injectGpuDeviceRemovedForTest(false);
        ok &= fallback == cpu && gpupipe::gpuConsecutiveFailureCount() == 1;
        gpupipe::resetGpuCircuitBreakerForTest();
        gate("G31_TransitionCpuParity", ok);
    }
    {
        const auto a = makeOpaqueCopy(makeTestImage(3840, 2160));
        const auto b = a.mirrored(true, true);
        bool ok = true;
        double transitionMs[3]{}, chainMs[3]{};
        // Warm the texture pool first, then measure steady-state wall time
        // including D3D upload and synchronized staging readback.
        ok &= !gpu.applyTransition(a, b, clock, 0.4).isNull() && !gpu.applyEffectChain(a, tones).isNull();
        for (int i = 0; i < 3; ++i) {
            ok &= !gpu.applyTransition(a, b, clock, 0.37, &transitionMs[i]).isNull();
            ok &= !gpu.applyEffectChain(a, tones, &chainMs[i]).isNull();
            ok &= transitionMs[i] > 0 && chainMs[i] > 0;
        }
        qputenv(kPipeEnv, "0");
        const auto reference = OverlayRenderer::applyTransition(a, b, clock, 0.37);
        qputenv(kPipeEnv, "1");
        const auto d = compareRgba(reference, gpu.applyTransition(a, b, clock, 0.37));
        ok &= d.maxRgb <= 2 && d.maxAlpha == 0;
        std::sort(transitionMs, transitionMs+3);
        std::sort(chainMs, chainMs+3);
        if (gpu.adapterName().contains(QStringLiteral("5090")))
            ok &= transitionMs[1] < 50 && chainMs[1] < 50;
        gate("G32_4KTransitionAndToneTiming", ok, QStringLiteral("median transitionMs=%1 chainMs=%2 rgb=%3")
             .arg(transitionMs[1]).arg(chainMs[1]).arg(d.maxRgb));
    }

    const auto colored = [](Op op, QColor color) {
        op.keyColor = color;
        return op;
    };
    const auto fill = colored({Fx::Fill, 0.28}, QColor(23, 185, 71, 0));
    const auto ramp = colored({Fx::GradientRamp, 0, -137, 0.65}, QColor(240, 49, 117));
    const auto leave = colored({Fx::LeaveColor, 0.15, 0.9}, QColor(252, 0, 15));
    const auto photo = colored({Fx::PhotoFilter, 65}, QColor(255, 127, 33));
    const std::vector<Op> phase10Chain{{Fx::Flip, 2}, {Fx::Mirror, 1}, {Fx::ChannelMixer, 75, 90, 100},
                                      {Fx::Scanlines, 4, 0.45, 0.8}, fill, ramp};
    {
        QImage input = makeTestImage(257, 145);
        // Strict solarization ties and inclusive HSV boundaries on both sides of red.
        for (int i = 0; i < 256; ++i) {
            input.setPixelColor(i, 0, QColor(i,i,i,i));
            input.setPixelColor(i, 1, QColor(240,i,0,64));
            input.setPixelColor(i, 2, QColor(240,0,i,128));
        }
        bool ok = true;
        // Identity grading exercises the fused alpha carrier without
        // introducing a grade rounding difference before a hard cutoff.
        gpupipe::GpuClipChainParams identity;
        identity.hasGrade = true;
        auto check = [&](const QImage &image, const Op &op) {
            const auto cpu = VideoEffectProcessor::applyEffect(image, toEffect(op));
            QString err;
            double ms = 0;
            const auto direct = gpu.applyEffectChain(image, {op}, &ms, &err);
            const auto shared = gpupipe::tryGpuApplyEffectChain(image, {op});
            const auto fused = gpu.applyGradeAndEffectChain(image, identity, {op});
            ok &= fused == direct.convertToFormat(QImage::Format_RGBA8888);
            const auto d = compareRgba(cpu, direct);
            std::cout << "  phase10=" << int(op.type) << " p1=" << op.param1
                      << " rgb/alpha=" << d.maxRgb << "/" << d.maxAlpha
                      << " ms=" << ms << " err=" << err.toStdString() << "\n";
            ok &= d.maxRgb <= 2 && d.maxAlpha == 0 && direct.format() == cpu.format()
               && direct == shared && ms > 0;
        };
        for (const auto &op : phase10Chain) check(input, op);
        for (const auto &op : std::vector<Op>{
                 {Fx::ChannelMixer, 210, -10, 113.5}, colored({Fx::Tritone, 0.8}, QColor(44,11,91)),
                 photo, colored({Fx::PhotoFilter, 120}, Qt::black), {Fx::Solarize, 128},
                 {Fx::Solarize, 54.213}, {Fx::BroadcastSafe, 0, 0.62}, {Fx::BroadcastSafe, 0, 0},
                 leave, colored({Fx::LeaveColor, 1.0/6, 1}, Qt::red),
                 {Fx::Scanlines, 2.5, 1.2, 0.75}, {Fx::Halftone, 6.5, 27},
                 {Fx::Halftone, 4, 0}, {Fx::Mirror, 0}, {Fx::Mirror, 2}, {Fx::Mirror, 3},
                 {Fx::Flip, -1}, {Fx::Flip, 0.5}, colored({Fx::GradientRamp, 1, 90, 1}, Qt::blue)})
            check(input, op);
        QImage dotTie = makeTestImage(4, 5);
        dotTie.setPixelColor(0, 0, QColor(180, 248, 192, 64));
        check(dotTie, {Fx::Halftone, 5, 0});
        check(src.convertToFormat(QImage::Format_RGB888), {Fx::Flip, 5});
        check(makeTestImage(1,1), {Fx::GradientRamp, 1, 0, 1});
        for (const auto &op : std::vector<Op>{{Fx::ChannelMixer, 100, 100, 100}, {Fx::Tritone},
                 {Fx::PhotoFilter}, {Fx::Solarize, 255}, {Fx::BroadcastSafe, 0.5, 1},
                 {Fx::LeaveColor, 0.1, 0}, {Fx::Scanlines, 3, 0, 1}, {Fx::Mirror, -1},
                 {Fx::Mirror, 4}, {Fx::Fill, -1}, {Fx::GradientRamp, 1, 0, 0}})
            ok &= gpu.applyEffectChain(input, {op}).cacheKey() == input.cacheKey();
        for (const Op &op : {Op{Fx::Fill, nanParam}, Op{Fx::Mirror, nanParam}}) {
            ok &= !gpupipe::canGpuApplyEffect(input.size(), op);
            ok &= gpu.applyEffectChain(input, {op}).isNull();
        }
        gate("G33_Phase10CpuParity", ok);
    }
    {
        ClipInfo clip;
        clip.isAdjustment = true;
        clip.outPoint = clip.duration = 2;
        clip.colorCorrection.gainB = -0.5;
        for (const auto &op : phase10Chain) clip.effects.push_back(toEffect(op));
        gpupipe::GpuClipChainParams grade;
        grade.hasGrade = true;
        grade.grade.gain[2] = 0.5f;
        auto timeline = [&](bool enabled) {
            qputenv(kPipeEnv, enabled ? "1" : "0");
            return tlrender::applyClipFxStackFromSource(src, clip, 1);
        };
        const auto cpu = timeline(false);
        const auto rendered = timeline(true);
        const auto fused = gpu.applyGradeAndEffectChain(src, grade, phase10Chain);
        const auto d = compareRgba(cpu, fused);
        bool ok = d.maxRgb <= 2 && d.maxAlpha == 0 && fused == rendered;
        clip.colorCorrection.liftR = 2.0 * (1.0 - 1e-7) / 255.0;
        for (const auto &op : std::vector<Op>{{Fx::Solarize, 128}, leave, {Fx::Halftone, 7, 19}, photo}) {
            clip.effects = {toEffect(fill), toEffect({Fx::Flip, 1}), toEffect(op)};
            const auto reference = timeline(false);
            const auto diff = compareRgba(reference, timeline(true));
            ok &= diff.maxRgb <= 2 && diff.maxAlpha == 0;
        }
        gate("G34_Phase10GradeAndExactInput", ok, QStringLiteral("rgb=%1 alpha=%2")
             .arg(d.maxRgb).arg(d.maxAlpha));
    }
    {
        const auto uhd = makeTestImage(3840, 2160);
        auto reference = uhd;
        for (const auto &op : phase10Chain)
            reference = VideoEffectProcessor::applyEffect(reference, toEffect(op));
        const auto d = compareRgba(reference, gpu.applyEffectChain(uhd, phase10Chain));
        bool ok = d.maxRgb <= 2 && d.maxAlpha == 0;
        double samples[3]{};
        for (double &ms : samples) {
            const auto result = gpu.applyEffectChain(uhd, phase10Chain, &ms);
            ok &= !result.isNull() && ms > 0;
        }
        std::sort(samples, samples+3);
        if (gpu.adapterName().contains(QStringLiteral("5090"))) ok &= samples[1] < 50;
        gate("G35_Phase10_4KChainTiming", ok, QStringLiteral("median chainMs=%1 rgb=%2 alpha=%3")
             .arg(samples[1]).arg(d.maxRgb).arg(d.maxAlpha));
    }

    const std::vector<Op> phase11Chain{
        {Fx::LogToRec709, 1, -0.5, 2}, {Fx::Curves, 15, -20, -10},
        {Fx::PolarCoordinates, 0, 0.7}, {Fx::MotionTile, 3, 2, 1},
        {Fx::CornerPinSimple, 32, -17}, {Fx::WarpWave, 12, 4, 0.25},
        {Fx::WarpRipple, 9, 3.5, 0.45}, {Fx::WarpSpherize, -0.35, 0.4},
        {Fx::WarpFisheye, 0.5}, {Fx::WarpPinch, 0.6, 0.32}
    };
    {
        bool ok = true;
        gpupipe::GpuClipChainParams identity;
        identity.hasGrade = true;
        auto check = [&](const QImage &image, const Op &op) {
            const auto cpu = VideoEffectProcessor::applyEffect(image, toEffect(op));
            QString err;
            double ms = 0;
            const auto direct = gpu.applyEffectChain(image, {op}, &ms, &err);
            const auto shared = gpupipe::tryGpuApplyEffectChain(image, {op});
            const auto fused = gpu.applyGradeAndEffectChain(image, identity, {op});
            const auto d = compareRgba(cpu, direct);
            const bool pass = gpupipe::canGpuApplyEffect(image.size(), op) && ms > 0
                && direct.format() == cpu.format() && d.maxRgb <= 2 && d.maxAlpha <= 2
                && shared == direct && fused == direct.convertToFormat(QImage::Format_RGBA8888);
            std::cout << "  phase11=" << int(op.type) << " p=" << op.param1 << "," << op.param2
                      << "," << op.param3 << " rgb/alpha=" << d.maxRgb << "/" << d.maxAlpha
                      << " ok=" << pass << " err=" << err.toStdString() << "\n";
            ok &= pass;
            return d;
        };
        const auto odd = makeTestImage(257, 145);
        for (const auto &op : phase11Chain) {
            check(odd, op);
            check(src, op);
        }
        for (int alpha : {1, 3}) {
            QImage lowAlpha(odd.size(), QImage::Format_RGBA8888);
            lowAlpha.fill(QColor(100, 100, 100, alpha));
            std::cout << "  WarpWave alpha=" << alpha;
            const auto d = check(lowAlpha, {Fx::WarpWave, 12, 4, 0.25});
            // Uniform rows have no interpolation error to mask transpose rounding.
            ok &= d.maxRgb == 0 && d.maxAlpha == 0;
        }
        for (int camera = 0; camera < 4; ++camera)
            for (int output = 0; output < 3; ++output)
                check(odd, {Fx::LogToRec709, double(camera), 3, double(output)});
        for (const auto &op : std::vector<Op>{
                 {Fx::Curves, -100, 100, 100}, {Fx::MotionTile, 2.5, 4.5, 0},
                 {Fx::PolarCoordinates, 1, 1}, {Fx::CornerPinSimple, -100, 100},
                 {Fx::WarpWave, 100, 20, 0}, {Fx::WarpRipple, 100, 20, 1},
                 {Fx::WarpSpherize, 1, 1}, {Fx::WarpFisheye, 1}, {Fx::WarpPinch, 1, 1}})
            check(makeTestImage(256, 144), op);
        for (const auto &op : std::vector<Op>{{Fx::Curves}, {Fx::PolarCoordinates, 1, 0},
                 {Fx::CornerPinSimple}, {Fx::MotionTile, 1, 1, 1}, {Fx::WarpWave, 0, 1},
                 {Fx::WarpRipple, 10, 1, 0}, {Fx::WarpSpherize, 1, 0},
                 {Fx::WarpFisheye}, {Fx::WarpPinch, 0, 1}})
            ok &= gpu.applyEffectChain(src, {op}).cacheKey() == src.cacheKey();
        gate("G36_Phase11CpuParity", ok);
    }
    {
        bool ok = true;
        auto reject = [&](const Op &op) {
            ok &= !gpupipe::canGpuApplyEffect(src.size(), op)
               && gpu.applyEffectChain(src, {op}).isNull()
               && declined(gpupipe::tryGpuApplyEffectChain(src, {op}));
        };
        for (const auto &op : phase11Chain) {
            for (double bad : {nanParam, infParam, -infParam}) {
                for (auto field : {&Op::param1, &Op::param2, &Op::param3, &Op::centerX, &Op::centerY}) {
                    auto invalid = op;
                    invalid.*field = bad;
                    reject(invalid);
                }
            }
            auto outside = op;
            outside.param1 = 101;
            reject(outside);
            ok &= !gpupipe::canGpuApplyEffect(QSize(8193, 1), op);
        }
        reject({Fx::WarpRipple, 5, 0, 1});
        reject({Fx::MotionTile, 1, 11});
        reject({Fx::LogToRec709, 0, 0, 3});
        gate("G37_Phase11InvalidParams", ok);
    }
    {
        const auto uhd = makeTestImage(3840, 2160);
        auto reference = uhd;
        for (const auto &op : phase11Chain)
            reference = VideoEffectProcessor::applyEffect(reference, toEffect(op));
        double cold = 0;
        const auto d = compareRgba(reference, gpu.applyEffectChain(uhd, phase11Chain, &cold));
        bool ok = d.maxRgb <= 2 && d.maxAlpha <= 2 && cold > 0;
        double samples[3]{};
        for (double &ms : samples) {
            const auto result = gpu.applyEffectChain(uhd, phase11Chain, &ms);
            ok &= !result.isNull() && ms > 0;
        }
        std::sort(samples, samples+3);
        if (gpu.adapterName().contains(QStringLiteral("5090"))) ok &= samples[1] < 50;
        gate("G38_Phase11_4KChainTiming", ok, QStringLiteral("coldMs=%1 median chainMs=%2 rgb=%3 alpha=%4")
             .arg(cold).arg(samples[1]).arg(d.maxRgb).arg(d.maxAlpha));
    }

    const std::vector<Op> phase12Chain{
        {Fx::FractalNoiseGen, 4, 5, 0.375}, {Fx::DisplacementMap, 50, -37, 0},
        {Fx::GlitchVHS, 0.5, 12, 1}, {Fx::Noise, 20}, {Fx::FilmGrain, 0.3, 2, 0.45}
    };
    {
        bool ok = true;
        const auto odd = makeTestImage(257, 145);
        auto check = [&](const QImage &image, const Op &op) {
            const auto cpu = VideoEffectProcessor::applyEffect(image, toEffect(op));
            QString err;
            double ms = 0;
            const auto direct = gpu.applyEffectChain(image, {op}, &ms, &err);
            const auto d = compareRgba(cpu, direct);
            const bool pass = gpupipe::canGpuApplyEffect(image.size(), op) && ms > 0
                && direct.format() == cpu.format() && d.maxRgb <= 2 && d.maxAlpha == 0
                && gpupipe::tryGpuApplyEffectChain(image, {op}) == direct;
            std::cout << "  phase12=" << int(op.type) << " p=" << op.param1 << "," << op.param2
                      << "," << op.param3 << " rgb/alpha=" << d.maxRgb << "/" << d.maxAlpha
                      << " ok=" << pass << " err=" << err.toStdString() << "\n";
            ok &= pass;
        };
        for (const auto &op : phase12Chain) {
            check(odd, op);
            check(src, op);
        }
        for (const auto &op : std::vector<Op>{
                 {Fx::Noise, 0}, {Fx::Noise, 99.9}, {Fx::FractalNoiseGen, 4, 5, 0},
                 {Fx::FractalNoiseGen, 100, 8, 359.9}, {Fx::FractalNoiseGen, 0.1, 1, 360},
                 {Fx::DisplacementMap, -200, 200, 1}, {Fx::DisplacementMap, 127.5, -42.5, 0},
                 {Fx::GlitchVHS, 1, 4, 1000}, {Fx::GlitchVHS, 0.27, 23.5, 11.5},
                 {Fx::FilmGrain, 1, 3.5, 1}})
            check(odd, op);
        Op seeded{Fx::FilmGrain, 0.3, 1, 0};
        seeded.keyColor = QColor(1, 0, 0);
        check(odd, seeded);
        seeded.keyColor = QColor(255, 12, 34);
        const auto glitch = phase12Chain[2];
        const auto moved = VideoEffectProcessor::applyEffect(odd, toEffect(glitch));
        check(moved, seeded);
        const auto d = compareRgba(VideoEffectProcessor::applyEffect(moved, toEffect(seeded)),
                                   gpu.applyEffectChain(odd, {glitch, seeded}));
        ok &= d.maxRgb <= 2 && d.maxAlpha == 0;
        for (const auto &op : std::vector<Op>{{Fx::GlitchVHS, 0, 4}, {Fx::DisplacementMap},
                                              {Fx::FilmGrain, 0, 1}})
            ok &= gpu.applyEffectChain(src, {op}).cacheKey() == src.cacheKey();
        ok &= carried(odd, {VideoEffect::createNoise(), VideoEffect::createDisplacementMap(),
                            VideoEffect::createGlitchVHS(), VideoEffect::createFilmGrain()});
        ok &= carried(odd, {VideoEffect::createFractalNoise(), VideoEffect::createDisplacementMap(30, -15, 1)});
        gate("G39_Phase12CpuParity", ok);
    }
    {
        bool ok = true;
        auto reject = [&](const Op &op) {
            ok &= !gpupipe::canGpuApplyEffect(src.size(), op)
               && gpu.applyEffectChain(src, {op}).isNull()
               && declined(gpupipe::tryGpuApplyEffectChain(src, {op}));
        };
        for (const auto &op : phase12Chain) {
            for (double bad : {nanParam, infParam, -infParam}) {
                for (auto field : {&Op::param1, &Op::param2, &Op::param3, &Op::centerX, &Op::centerY}) {
                    auto invalid = op;
                    invalid.*field = bad;
                    reject(invalid);
                }
            }
            ok &= !gpupipe::canGpuApplyEffect(QSize(8193, 1), op);
        }
        for (const auto &op : std::vector<Op>{
                 {Fx::Noise, -1}, {Fx::Noise, 101}, {Fx::DisplacementMap, -201, 0, 1},
                 {Fx::DisplacementMap, 1, 201}, {Fx::DisplacementMap, 0, 0, 2},
                 {Fx::FractalNoiseGen, 0, 5}, {Fx::FractalNoiseGen, 4, 9}, {Fx::FractalNoiseGen, 4, 5, 361},
                 {Fx::GlitchVHS, 1.1, 4}, {Fx::GlitchVHS, 1, 3}, {Fx::GlitchVHS, 1, 4, 1001},
                 {Fx::FilmGrain, -1, 1}, {Fx::FilmGrain, 1, 5}, {Fx::FilmGrain, 1, 1, 2},
                 {Fx::Echo}, {Fx::RollingShutterRepair}})
            reject(op);
        gate("G40_Phase12InvalidParams", ok);
    }
    {
        const auto uhd = makeTestImage(3840, 2160);
        auto reference = uhd;
        for (const auto &op : phase12Chain)
            reference = VideoEffectProcessor::applyEffect(reference, toEffect(op));
        double cold = 0;
        const auto d = compareRgba(reference, gpu.applyEffectChain(uhd, phase12Chain, &cold));
        bool ok = d.maxRgb <= 2 && d.maxAlpha <= 2 && cold > 0;
        double samples[3]{};
        for (double &ms : samples) {
            const auto result = gpu.applyEffectChain(uhd, phase12Chain, &ms);
            ok &= !result.isNull() && ms > 0;
        }
        std::sort(samples, samples+3);
        if (gpu.adapterName().contains(QStringLiteral("5090"))) ok &= samples[1] < 50;
        gate("G41_Phase12_4KChainTiming", ok, QStringLiteral("coldMs=%1 median chainMs=%2 rgb=%3 alpha=%4")
             .arg(cold).arg(samples[1]).arg(d.maxRgb).arg(d.maxAlpha));
    }

    return gate.finish("gpu-chain-parity");
}

int runGpuFallbackRobustnessSelftest()
{
    const auto ownedApp = makeApplicationIfMissing();
    GateLog gate;

    // 何かを変更する前に既定値を読む。
    const bool defaultAllowWarp = gpupipe::allowWarpInProductionForTest();
    const GpuStateRestorer restore;
    qputenv(kPipeEnv, "1");
    gpupipe::injectGpuDeviceRemovedForTest(false);
    gpupipe::resetGpuCircuitBreakerForTest();

    gpupipe::GpuShaderPipeline probe;
    QString initErr;
    if (!probe.initialize(true, &initErr)) {
        gate("G0_D3D11Init", false, initErr);
        return gate.finish("gpu-fallback-robustness");
    }
    const bool warpOnly = probe.isWarp();
    std::cout << "adapter=" << probe.adapterName().toStdString() << " warp=" << int(warpOnly) << "\n";

    QTemporaryDir tmp;
    const QString cubePath = tmp.path() + QStringLiteral("/robust.cube");
    if (!tmp.isValid() || !writeCubeLut(cubePath, 9, 0)) {
        gate("G0_LutFixture", false, QStringLiteral("cube の作成に失敗"));
        return gate.finish("gpu-fallback-robustness");
    }

    // WARP しかない CI でも GPU 経路の失敗処理を検証できるようにする。
    gpupipe::setAllowWarpInProductionForTest(warpOnly);

    const QImage src = makeTestImage(256, 144);
    gpupipe::GpuGradeParams grade = makeGrade();
    grade.lutIntensity = 0.8f; // device 再生成後の LUT 再アップロードも通す。
    const gpupipe::GpuFxParams fx = makeFx(0.0f, 1.5f, 0.6f);
    const gpupipe::GpuClipChainParams params = makeChain(true, grade, true, fx, cubePath);

    auto run = [&]() { return gpupipe::tryGpuRunFullClipChain(src, params); };
    const QImage baseline = run();
    auto matchesBaseline = [&](const QImage &img) {
        const ImageDiff d = compareRgba(baseline, img);
        return d.maxRgb <= 2 && d.maxAlpha == 0;
    };
    auto injectedFailure = [&]() {
        gpupipe::injectGpuDeviceRemovedForTest(true);
        return run().isNull();
    };

    // ── G1: RGBA64 は静かに辞退する ─────────────────────────────────────────
    {
        bool declined = true;
        const QImage::Format formats[] = {QImage::Format_RGBA64, QImage::Format_RGBA64_Premultiplied};
        for (const QImage::Format format : formats) {
            QImage deep(64, 36, format);
            deep.fill(QColor(128, 96, 64, 255));
            // breaker の閾値 (3) を超える回数を呼んでも失敗に数えないこと。
            for (int i = 0; i < 4; ++i) {
                declined = declined && gpupipe::tryGpuRunFullClipChain(deep, params).isNull();
                declined = declined && gpupipe::tryGpuApplyFx(deep, fx).isNull();
            }
        }
        const int count = gpupipe::gpuConsecutiveFailureCount();
        const bool broken = gpupipe::isGpuCircuitBroken();
        const bool ok = !baseline.isNull() && declined && count == 0 && !broken && !run().isNull();
        gate("G1_Rgba64DeclinesWithoutTrip", ok,
             QStringLiteral("baselineOk=%1 declined=%2 failures=%3 broken=%4")
                 .arg(int(!baseline.isNull())).arg(int(declined)).arg(count).arg(int(broken)));
    }

    // G1b: FP64 非対応は通常・グレード融合ともに辞退し、既存の LUT を保持する。
    {
        using Fx = VideoEffectType;
        using Op = gpupipe::GpuEffectOp;
        gpupipe::GpuClipChainParams fusion;
        fusion.hasGrade = true;
        fusion.grade.gain[0] = 1.1f;
        gpupipe::forceGpuNoDoublesForTest(true);
        const auto declined = [&](const QImage &out) {
            return out.isNull() && !gpupipe::lastGpuCallHadTransientFailure()
                && gpupipe::gpuConsecutiveFailureCount() == 0 && !gpupipe::isGpuCircuitBroken()
                && gpupipe::cachedGpuLutPath() == cubePath;
        };
        bool ok = true;
        for (const auto &op : std::vector<Op>{{Fx::FractalNoiseGen, 4, 5, 0.375},
                                              {Fx::DisplacementMap, 50, -37, 0}}) {
            const std::vector<Op> ops{{Fx::Invert}, op};
            ok &= declined(gpupipe::tryGpuApplyEffectChain(src, {op}));
            ok &= declined(gpupipe::tryGpuApplyEffectChain(src, ops));
            ok &= declined(gpupipe::tryGpuApplyGradeAndEffectChain(src, fusion, ops));
            ok &= probe.applyEffectChain(src, ops).isNull();
            ok &= probe.applyGradeAndEffectChain(src, fusion, ops).isNull();
        }
        ok &= declined(gpupipe::tryGpuApplyEffectChain(src, {{Fx::DisplacementMap}}));
        ok &= !gpupipe::tryGpuApplyEffectChain(src, {{Fx::Invert}}).isNull();
        // A decline must also preserve an existing strike, unlike a successful dispatch.
        ok &= injectedFailure();
        gpupipe::injectGpuDeviceRemovedForTest(false);
        ok &= gpupipe::gpuConsecutiveFailureCount() == 1 && gpupipe::lastGpuCallHadTransientFailure();
        ok &= gpupipe::tryGpuApplyEffectChain(src, {{Fx::FractalNoiseGen, 4, 5}}).isNull();
        ok &= gpupipe::gpuConsecutiveFailureCount() == 1 && !gpupipe::lastGpuCallHadTransientFailure();
        gpupipe::forceGpuNoDoublesForTest(false);
        ok &= matchesBaseline(run()) && gpupipe::gpuConsecutiveFailureCount() == 0;
        gate("G1b_NoDoublesDeclinesWithoutTrip", ok);
    }

    // ── G2: 過大サイズ / 空画像 ─────────────────────────────────────────────
    {
        const bool emptyOk = gpupipe::tryGpuRunFullClipChain(QImage(), params).isNull()
                          && probe.runFullClipChain(QImage(), params).isNull();
        bool oversizedOk = true;
        const QSize sizes[] = {QSize(16385, 16), QSize(16, 16385), QSize(16384, 16384)};
        for (const QSize &size : sizes) {
            QImage oversized(size, QImage::Format_RGBA8888);
            if (!oversized.isNull())
                oversized.fill(0u);
            oversizedOk = oversizedOk && gpupipe::tryGpuRunFullClipChain(oversized, params).isNull();
        }
        gpupipe::resetGpuCircuitBreakerForTest();
        const bool stillUsable = matchesBaseline(run());
        gate("G2_OversizedAndEmptyDecline", emptyOk && oversizedOk && stillUsable,
             QStringLiteral("empty=%1 oversized=%2 usableAfter=%3")
                 .arg(int(emptyOk)).arg(int(oversizedOk)).arg(int(stillUsable)));
    }

    // ── G3: device removed の注入 ───────────────────────────────────────────
    {
        gpupipe::resetGpuCircuitBreakerForTest();
        const int before = gpupipe::gpuConsecutiveFailureCount();
        const bool failedSoft = injectedFailure();
        const int after = gpupipe::gpuConsecutiveFailureCount();
        const bool notBroken = !gpupipe::isGpuCircuitBroken();
        gpupipe::injectGpuDeviceRemovedForTest(false);
        const bool recovered = matchesBaseline(run());
        const int afterSuccess = gpupipe::gpuConsecutiveFailureCount();

        // 本番 renderFrameAt: CPU fallback のフレームを GPU キーでキャッシュしない。
        // LUT を付けないので失敗は 1 回で、breaker の状態変化が保存を止めることはない。
        const QString stillPath = tmp.path() + QStringLiteral("/fallback.png");
        const bool saved = makeOpaqueCopy(makeTestImage(kStillSide, kStillSide))
                               .save(stillPath, "PNG");
        bool stageOk = hasWidgetApplication() && saved;
        QString stageDetail = QStringLiteral("fixtures=%1").arg(int(stageOk));
        if (stageOk) {
            ClipInfo lgg = makeStillClip(stillPath);
            lgg.colorCorrection.liftR = 0.2;
            ClipInfo raw = makeStillClip(stillPath);
            raw.cameraRaw.enabled = true;
            raw.cameraRaw.exposureEv = 0.8;
            const std::pair<const char *, const ClipInfo *> cases[] = {{"lgg", &lgg}, {"raw", &raw}};
            for (const auto &[name, clip] : cases) {
                // 対照: 成功した回はキャッシュに入る (対象外のクリップでの偽 PASS を防ぐ)。
                const StillRender healthy = renderStill(*clip, PipeMode::On);
                const StillRender failed = renderStill(*clip, PipeMode::DeviceRemoved);
                const bool caseOk = !healthy.image.isNull() && healthy.cacheEntries == 1
                                 && healthy.gpuFailures == 0 && !failed.image.isNull()
                                 && failed.gpuFailures > 0 && !failed.broken
                                 && failed.cacheEntries == 0;
                stageOk = stageOk && caseOk;
                stageDetail += QStringLiteral(" [%1 cached=%2 failures=%3 cachedAfterFailure=%4]")
                                   .arg(QLatin1String(name)).arg(healthy.cacheEntries)
                                   .arg(failed.gpuFailures).arg(failed.cacheEntries);
            }
            gpupipe::resetGpuCircuitBreakerForTest();
        }

        const bool ok = before == 0 && failedSoft && after == 1 && notBroken
                     && recovered && afterSuccess == 0 && stageOk;
        gate("G3_DeviceRemovedFallback", ok,
             QStringLiteral("before=%1 null=%2 after=%3 notBroken=%4 recovered=%5 afterSuccess=%6 stage: %7")
                 .arg(before).arg(int(failedSoft)).arg(after).arg(int(notBroken))
                 .arg(int(recovered)).arg(afterSuccess).arg(stageDetail));
    }

    // G3b / G4b 共通の fixture: 有効な .cube を付けた静止画クリップ (RAW は既定) と、その CPU 出力。
    const QImage lutSource = makeOpaqueCopy(makeTestImage(kStillSide, kStillSide));
    const QString lutStillPath = tmp.path() + QStringLiteral("/lut-still.png");
    const bool lutStillSaved = lutSource.save(lutStillPath, "PNG");
    ClipInfo lutClip = makeStillClip(lutStillPath);
    lutClip.lutFilePath = cubePath;
    lutClip.lutIntensity = 1.0;
    QImage lutCpu;
    if (hasWidgetApplication() && lutStillSaved) {
        lutCpu = renderStill(lutClip, PipeMode::Off).image;
        qputenv(kPipeEnv, "1"); // renderStill(Off) が "0" にするので戻す。
    }
    // LUT が実際に掛かっていなければ (素通し)、以降の比較は意味を持たない。
    const bool lutFixtureOk = !lutCpu.isNull() && compareRgba(lutSource, lutCpu).maxRgb > 8;
    auto matchesLutCpu = [&](const QImage &img) {
        const ImageDiff d = compareRgba(lutCpu, img);
        return d.maxRgb == 0 && d.maxAlpha == 0;
    };

    // ── G3b: 一時的な GPU 失敗のフレームは LRU に残さない ───────────────────
    {
        bool ok = lutFixtureOk;
        QString detail = QStringLiteral("fixtures=%1").arg(int(lutFixtureOk));
        if (ok) {
            resetGpuFrameTestState();
            Timeline tl;
            tl.setProjectOutputConfig(kStillSide, kStillSide, true, 30.0);
            tl.videoTracks().first()->addClip(lutClip);
            gpupipe::GpuSmartRenderCache cache;

            gpupipe::injectGpuDeviceRemovedForTest(true);
            const QImage failed = cache.renderOrFetch(&tl, 0, QSize(kStillSide, kStillSide));
            const int failures = gpupipe::gpuConsecutiveFailureCount();
            const bool broken = gpupipe::isGpuCircuitBroken();
            const int entriesAfterFailure = cache.stats().entryCount;

            // 対照: 成功した回は入る (空キーなど、そもそも保存しないフレームでの偽 PASS を防ぐ)。
            gpupipe::injectGpuDeviceRemovedForTest(false);
            gpupipe::resetGpuCircuitBreakerForTest();
            gpupipe::ClipStageCache::instance().clear();
            const QImage healthy = cache.renderOrFetch(&tl, 0, QSize(kStillSide, kStillSide));
            const int healthyFailures = gpupipe::gpuConsecutiveFailureCount();
            const int entriesAfterSuccess = cache.stats().entryCount;

            ok = !failed.isNull() && matchesLutCpu(failed) && failures > 0 && !broken
                 && entriesAfterFailure == 0 && !healthy.isNull() && healthyFailures == 0
                 && entriesAfterSuccess == 1;
            detail += QStringLiteral(" cpuMatch=%1 failures=%2 broken=%3 entries=%4->%5 healthyFailures=%6")
                          .arg(int(matchesLutCpu(failed))).arg(failures).arg(int(broken))
                          .arg(entriesAfterFailure).arg(entriesAfterSuccess).arg(healthyFailures);
        }
        resetGpuFrameTestState();
        gate("G3b_TransientFailureNotInFrameCache", ok, detail);
    }

    // ── G4: 3-strike circuit breaker ────────────────────────────────────────
    {
        gpupipe::resetGpuCircuitBreakerForTest();

        // 成功を挟んだ 2 + 2 回の失敗は「連続 3 回」ではない。
        bool nonConsecutive = injectedFailure();
        nonConsecutive = injectedFailure() && nonConsecutive;
        gpupipe::injectGpuDeviceRemovedForTest(false);
        nonConsecutive = !run().isNull() && nonConsecutive;
        nonConsecutive = injectedFailure() && nonConsecutive;
        nonConsecutive = injectedFailure() && nonConsecutive;
        nonConsecutive = !gpupipe::isGpuCircuitBroken() && nonConsecutive;
        const int countBeforeThird = gpupipe::gpuConsecutiveFailureCount();

        const bool thirdNull = injectedFailure();
        const bool opened = gpupipe::isGpuCircuitBroken();
        const int countAtOpen = gpupipe::gpuConsecutiveFailureCount();

        gpupipe::injectGpuDeviceRemovedForTest(false);
        const bool firstBlocked = run().isNull();
        const bool secondBlocked = run().isNull();
        const bool staysOpen = gpupipe::isGpuCircuitBroken();

        gpupipe::resetGpuCircuitBreakerForTest();
        const bool closed = !gpupipe::isGpuCircuitBroken()
                         && gpupipe::gpuConsecutiveFailureCount() == 0;
        const bool resumed = matchesBaseline(run());

        const bool ok = nonConsecutive && countBeforeThird == 2 && thirdNull && opened
                     && countAtOpen == 3 && firstBlocked && secondBlocked && staysOpen
                     && closed && resumed;
        gate("G4_ThreeStrikeCircuitBreaker", ok,
             QStringLiteral("nonConsecutive=%1 count=%2->%3 opened=%4 blocked=%5 staysOpen=%6 closed=%7 resumed=%8")
                 .arg(int(nonConsecutive)).arg(countBeforeThird).arg(countAtOpen).arg(int(opened))
                 .arg(int(firstBlocked && secondBlocked)).arg(int(staysOpen))
                 .arg(int(closed)).arg(int(resumed)));
    }

    // ── G4b: breaker が開いた後は CPU の絵が定常状態なので、LRU に入れる ────
    {
        bool ok = lutFixtureOk;
        QString detail = QStringLiteral("fixtures=%1").arg(int(lutFixtureOk));
        if (ok) {
            resetGpuFrameTestState();
            Timeline tl;
            tl.setProjectOutputConfig(kStillSide, kStillSide, true, 30.0);
            tl.videoTracks().first()->addClip(lutClip);
            gpupipe::GpuSmartRenderCache cache;
            const QSize outSize(kStillSide, kStillSide);

            // breaker が閉じている健全な GPU 経路で 1 枚入れておく。
            const QImage beforeBreak = cache.renderOrFetch(&tl, 0, outSize);
            const int entriesBeforeBreak = cache.stats().entryCount;
            const quint64 missesBeforeBreak = cache.stats().misses;

            bool allNull = true;
            for (int i = 0; i < 3; ++i)
                allNull = injectedFailure() && allNull;
            const bool opened = gpupipe::isGpuCircuitBroken();
            gpupipe::injectGpuDeviceRemovedForTest(false);
            gpupipe::ClipStageCache::instance().clear();

            // breaker が開いた後は、開く前の GPU エントリを引かず CPU で描き直して別キーで入れる。
            const QImage first = cache.renderOrFetch(&tl, 0, outSize);
            const int entriesAfterFirst = cache.stats().entryCount;
            const quint64 missesAfterFirst = cache.stats().misses;
            const bool skippedPreBreak = missesAfterFirst == missesBeforeBreak + 1
                                      && entriesAfterFirst == entriesBeforeBreak + 1;
            const quint64 hitsBeforeSecond = cache.stats().hits;
            const QImage second = cache.renderOrFetch(&tl, 0, outSize);
            const quint64 hits = cache.stats().hits - hitsBeforeSecond;
            // フレーム 0..1 (30 fps) を先読みする。単一フレームの PNG は tUs=0 でだけ復号できる。
            // 静止画クリップは時刻が違っても同じ内容キーになるため、空にしてから先読みする。
            cache.clear();
            const int prefetched = cache.prefetchFrames(&tl, 0, 2, 30.0, outSize);
            const bool staysOpen = gpupipe::isGpuCircuitBroken();

            ok = !beforeBreak.isNull() && entriesBeforeBreak == 1 && allNull && opened
                 && skippedPreBreak && matchesLutCpu(first) && matchesLutCpu(second)
                 && hits >= 1 && prefetched >= 1 && staysOpen;
            detail += QStringLiteral(" preBreakEntries=%1 opened=%2 misses=%3->%4 entries=%5 cpuMatch=%6/%7 hits=%8 prefetched=%9 staysOpen=%10")
                          .arg(entriesBeforeBreak).arg(int(allNull && opened))
                          .arg(missesBeforeBreak).arg(missesAfterFirst).arg(entriesAfterFirst)
                          .arg(int(matchesLutCpu(first))).arg(int(matchesLutCpu(second)))
                          .arg(hits).arg(prefetched).arg(int(staysOpen));
        }
        resetGpuFrameTestState();
        gate("G4b_PostBreakerOpenFrameCacheAndPrefetch", ok, detail);
    }

    // ── G5: 本番経路の WARP 無効化 ──────────────────────────────────────────
    {
        gpupipe::setAllowWarpInProductionForTest(true);
        const bool setTrue = gpupipe::allowWarpInProductionForTest();
        gpupipe::setAllowWarpInProductionForTest(false);
        const bool setFalse = !gpupipe::allowWarpInProductionForTest();
        gpupipe::resetGpuCircuitBreakerForTest();

        bool behaviour = false;
        if (warpOnly) {
            const bool refused = run().isNull()
                && gpupipe::tryGpuApplyFx(src, fx).isNull()
                && gpupipe::tryGpuApplyLut3D(src, cubePath, 1.0f).isNull()
                && gpupipe::tryGpuDevelopCameraRaw(src, grade.raw).isNull();
            gpupipe::setAllowWarpInProductionForTest(true);
            behaviour = refused && !run().isNull();
        } else {
            // 実 GPU がある環境では、既定 (WARP 不許可) のまま GPU 経路が使える。
            behaviour = !probe.isWarp() && matchesBaseline(run());
        }
        const bool ok = !defaultAllowWarp && setTrue && setFalse && behaviour;
        gate("G5_WarpDisabledInProduction", ok,
             QStringLiteral("default=%1 setter=%2 warpOnly=%3 behaviour=%4")
                 .arg(int(defaultAllowWarp)).arg(int(setTrue && setFalse))
                 .arg(int(warpOnly)).arg(int(behaviour)));
    }

    return gate.finish("gpu-fallback-robustness");
}

int runGpuResourceLeakSelftest()
{
    GateLog gate;

    const GpuStateRestorer restore;
    qputenv(kPipeEnv, "1");
    gpupipe::injectGpuDeviceRemovedForTest(false);
    gpupipe::resetGpuCircuitBreakerForTest();
    gpupipe::clearGpuLutCache();

    gpupipe::GpuShaderPipeline gpu;
    gpupipe::GpuShaderPipeline ref;
    QString initErr;
    QString refErr;
    if (!gpu.initialize(true, &initErr) || !ref.initialize(true, &refErr)) {
        gate("G0_D3D11Init", false, QStringLiteral("err=%1 refErr=%2").arg(initErr, refErr));
        return gate.finish("gpu-resource-leak");
    }
    std::cout << "adapter=" << gpu.adapterName().toStdString() << " warp=" << int(gpu.isWarp()) << "\n";
    gpupipe::setAllowWarpInProductionForTest(gpu.isWarp());

    // ── G1: サイズを切り替えながら 60 回 ────────────────────────────────────
    {
        constexpr int kRuns = 60;
        const QSize sizes[4] = {QSize(128, 72), QSize(320, 180), QSize(640, 360), QSize(257, 131)};
        const gpupipe::GpuGradeParams grade = makeGrade();
        const gpupipe::GpuFxParams fx = makeFx(2.0f, 0.0f, 0.6f);
        const gpupipe::GpuClipChainParams params = makeChain(true, grade, true, fx);

        QImage inputs[4];
        QImage expected[4];
        for (int i = 0; i < 4; ++i) {
            inputs[i] = makeTestImage(sizes[i].width(), sizes[i].height());
            expected[i] = ref.processFx(ref.processGrade(inputs[i], grade), fx);
        }

        QImage first[4];
        int good = 0;
        QString firstFailure;
        for (int i = 0; i < kRuns; ++i) {
            const int s = i % 4;
            QString err;
            const QImage out = gpu.runFullClipChain(inputs[s], params, nullptr, &err);
            const ImageDiff d = compareRgba(expected[s], out);
            if (first[s].isNull())
                first[s] = out;
            const bool ok = !out.isNull() && out.size() == sizes[s] && err.isEmpty()
                         && d.maxRgb <= 2 && d.maxAlpha == 0
                         && compareRgba(first[s], out).maxRgb == 0;
            if (ok)
                ++good;
            else if (firstFailure.isEmpty())
                firstFailure = QStringLiteral("run=%1 size=%2x%3 max=%4 a=%5 err=%6")
                                   .arg(i).arg(sizes[s].width()).arg(sizes[s].height())
                                   .arg(d.maxRgb).arg(d.maxAlpha).arg(err);
        }
        gate("G1_RepeatedChainAcrossSizes", good == kRuns,
             QStringLiteral("%1/%2 %3").arg(good).arg(kRuns).arg(firstFailure));
    }

    // ── G2: 複数 LUT の交互適用 ─────────────────────────────────────────────
    {
        QTemporaryDir tmp;
        const int gridSizes[4] = {5, 9, 17, 33};
        const QImage src = makeTestImage(256, 144);
        const QImage opaque = makeOpaqueCopy(src);
        QString paths[4];
        QImage cpu[4];
        bool fixtures = tmp.isValid();
        for (int i = 0; i < 4 && fixtures; ++i) {
            paths[i] = tmp.path() + QStringLiteral("/multi%1.cube").arg(i);
            fixtures = writeCubeLut(paths[i], gridSizes[i], i);
            if (!fixtures)
                break;
            const LutData lut = LutImporter::loadCubeFile(paths[i]);
            fixtures = lut.isValid();
            cpu[i] = LutImporter::applyLut(opaque, lut);
        }
        // 4 つの参照が互いに区別できなければ、取り違えを検出できない。
        for (int i = 0; i < 4 && fixtures; ++i) {
            for (int j = i + 1; j < 4; ++j)
                fixtures = fixtures && compareRgba(cpu[i], cpu[j]).maxRgb > 16;
        }

        int worstShared = 0;
        int worstChain = 0;
        int worstAlpha = 0;
        if (fixtures) {
            for (int round = 0; round < 3; ++round) {
                for (int i = 0; i < 4; ++i) {
                    const QImage shared = gpupipe::tryGpuApplyLut3D(src, paths[i], 1.0f);
                    const QImage chain = gpu.runFullClipChain(src, makeLutOnlyChain(paths[i]));
                    worstShared = std::max(worstShared, compareRgba(cpu[i], shared).maxRgb);
                    worstChain = std::max(worstChain, compareRgba(cpu[i], chain).maxRgb);
                    worstAlpha = std::max({worstAlpha, compareRgba(src, shared).maxAlpha,
                                           compareRgba(src, chain).maxAlpha});
                }
            }
        }

        gpupipe::clearGpuLutCache();
        const bool cleared = gpupipe::cachedGpuLutPath().isEmpty();
        const bool reusable = fixtures
            && compareRgba(cpu[0], gpupipe::tryGpuApplyLut3D(src, paths[0], 1.0f)).maxRgb <= 1;
        gpupipe::clearGpuLutCache();
        const bool clearedAgain = gpupipe::cachedGpuLutPath().isEmpty();

        const bool ok = fixtures && worstShared <= 1 && worstChain <= 1 && worstAlpha == 0
                     && cleared && reusable && clearedAgain;
        gate("G2_MultiEntryLutCache", ok,
             QStringLiteral("fixtures=%1 shared=%2 chain=%3 alpha=%4 cleared=%5 reusable=%6")
                 .arg(int(fixtures)).arg(worstShared).arg(worstChain).arg(worstAlpha)
                 .arg(int(cleared && clearedAgain)).arg(int(reusable)));
    }

    return gate.finish("gpu-resource-leak");
}
