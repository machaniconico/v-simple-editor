#include "VideoEffect.h"
#include "VideoEffectKeyers.h"
#include "VideoEffectTables.h"
#include "EffectParamSchema.h"
#include "LensEdgeFill.h"
#include "FractalNoise.h"
#include "WarpDistortion.h"
#include <QColorSpace>
#include <QPainter>
#include <QTransform>
#include <QtMath>
#include <QStringList>
#include <QThread>
#include <QThreadPool>
#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

// --- Helpers ---

static inline int clamp255(int v) { return qBound(0, v, 255); }
static inline int clamp255d(double v) { return qBound(0, static_cast<int>(std::round(v)), 255); }
static inline double luma709(int r, int g, int b) { return 0.2126 * r + 0.7152 * g + 0.0722 * b; }
static inline double smoothstep(double t)
{
    t = qBound(0.0, t, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

static inline double smoothstepEdges(double edge0, double edge1, double x)
{
    if (edge1 <= edge0)
        return x < edge0 ? 0.0 : 1.0;
    return smoothstep((x - edge0) / (edge1 - edge0));
}

static inline bool nearPointValue(double a, double b)
{
    return std::abs(a - b) <= 1e-9;
}

static inline bool nearUnitValue(double a, double b)
{
    return std::abs(a - b) <= 1e-9;
}

static inline void rgbToHsl01(double r, double g, double b,
                              double &h, double &s, double &l)
{
    const double maxC = std::max({ r, g, b });
    const double minC = std::min({ r, g, b });
    l = (maxC + minC) * 0.5;
    h = 0.0;
    s = 0.0;
    if (maxC > minC) {
        const double d = maxC - minC;
        s = (l > 0.5) ? d / (2.0 - maxC - minC) : d / (maxC + minC);
        if (maxC == r)
            h = (g - b) / d + (g < b ? 6.0 : 0.0);
        else if (maxC == g)
            h = (b - r) / d + 2.0;
        else
            h = (r - g) / d + 4.0;
        h /= 6.0;
    }
}

static inline double rgbSaturation01(int r, int g, int b)
{
    const int maxC = std::max({ r, g, b });
    const int minC = std::min({ r, g, b });
    return static_cast<double>(maxC - minC) / 255.0;
}

// ===== RGBA8888 直接読み出し (P2-2) =====
// clip stage の主な入力は straight alpha の RGBA8888。出力形式は各エフェクトの従来どおりに保ち、
// 中間の convertToFormat() 複写だけを省く。

// convertToFormat() が引き継ぐメタデータを、新しく確保した出力にも写す。
static void copyImageMetadata(const QImage &from, QImage &to)
{
    to.setDevicePixelRatio(from.devicePixelRatio());
    to.setDotsPerMeterX(from.dotsPerMeterX());
    to.setDotsPerMeterY(from.dotsPerMeterY());
    to.setOffset(from.offset());
    to.setColorSpace(from.colorSpace());
    const QStringList keys = from.textKeys();
    for (const QString &key : keys)
        to.setText(key, from.text(key));
}

namespace {
// 画素を QRgb として読むビュー。RGBA8888 は複写せず読み出し時に並べ替え、
// それ以外は従来どおり ARGB32 へ変換してから読む。
class ArgbSource
{
public:
    explicit ArgbSource(const QImage &input)
        : m_image(input.format() == QImage::Format_RGBA8888
                      ? input : input.convertToFormat(QImage::Format_ARGB32))
        , m_bits(m_image.constBits())
        , m_bytesPerLine(m_image.bytesPerLine())
        , m_width(m_image.width())
        , m_height(m_image.height())
        , m_rgba(m_image.format() == QImage::Format_RGBA8888)
    {
    }

    const QImage &image() const { return m_image; }
    int width() const { return m_width; }
    int height() const { return m_height; }

    // 座標は端クランプ。
    QRgb pixel(int x, int y) const
    {
        const uchar *p = m_bits + qBound(0, y, m_height - 1) * m_bytesPerLine
                         + qBound(0, x, m_width - 1) * 4;
        return m_rgba ? qRgba(p[0], p[1], p[2], p[3]) : *reinterpret_cast<const QRgb *>(p);
    }

    // y 行を QRgb の並びで返す。scratch は RGBA8888 のときだけ使う (スレッドごとに持つこと)。
    const QRgb *row(int y, std::vector<QRgb> &scratch) const
    {
        const uchar *p = m_bits + y * m_bytesPerLine;
        if (!m_rgba)
            return reinterpret_cast<const QRgb *>(p);
        scratch.resize(static_cast<std::size_t>(m_width));
        QRgb *const out = scratch.data();
        for (int x = 0; x < m_width; ++x)
            out[x] = qRgba(p[x * 4], p[x * 4 + 1], p[x * 4 + 2], p[x * 4 + 3]);
        return out;
    }

private:
    QImage m_image;
    const uchar *m_bits;
    qsizetype m_bytesPerLine;
    int m_width;
    int m_height;
    bool m_rgba;
};
} // namespace

// img を行単位で並列に上書きする。fn(line, y)。
template <typename Fn>
static void parallelImageRows(QImage &img, Fn fn)
{
    // bits() は呼び出し側で 1 回だけ取る (scanLine() の detach をワーカーで競合させない)。
    uchar *const bits = img.bits();
    const qsizetype bpl = img.bytesPerLine();
    videoeffect::parallelRows(img.height(), 16, [&](int yStart, int yEnd) {
        for (int y = yStart; y < yEnd; ++y)
            fn(bits + y * bpl, y);
    });
}

// 新しい ARGB32 を行単位で並列に埋める。fn(dstLine, y)。
template <typename Fn>
static QImage generateArgbRows(int w, int h, Fn fn)
{
    QImage result(w, h, QImage::Format_ARGB32);
    parallelImageRows(result, [&](uchar *line, int y) {
        fn(reinterpret_cast<QRgb *>(line), y);
    });
    return result;
}

// 出力画素を座標から作る (任意位置を参照する幾何変換用)。fn(x, y) -> QRgb。
template <typename Fn>
static QImage generateArgb(int w, int h, Fn fn)
{
    return generateArgbRows(w, h, [&](QRgb *dst, int y) {
        for (int x = 0; x < w; ++x)
            dst[x] = fn(x, y);
    });
}

// 同じ位置の入力画素から出力画素を作る。op(px, x, y) -> QRgb。
template <typename Op>
static QImage mapArgb(const ArgbSource &src, Op op)
{
    const int w = src.width();
    QImage result(w, src.height(), QImage::Format_ARGB32);
    uchar *const bits = result.bits();
    const qsizetype bpl = result.bytesPerLine();
    videoeffect::parallelRows(result.height(), 16, [&](int yStart, int yEnd) {
        std::vector<QRgb> scratch;
        for (int y = yStart; y < yEnd; ++y) {
            const QRgb *line = src.row(y, scratch);
            QRgb *dst = reinterpret_cast<QRgb *>(bits + y * bpl);
            for (int x = 0; x < w; ++x)
                dst[x] = op(line[x], x, y);
        }
    });
    return result;
}

// 上書き用の ARGB32 を返す。RGBA8888 は行並列で並べ替える。
static QImage argb32Copy(const QImage &input)
{
    if (input.format() != QImage::Format_RGBA8888)
        return input.convertToFormat(QImage::Format_ARGB32);
    const ArgbSource src(input);
    QImage out = mapArgb(src, [](QRgb px, int, int) { return px; });
    copyImageMetadata(input, out);
    return out;
}

// RGB888 を返すエフェクトの点演算。op(s, d, x, y) は s[0..2] を読んでから d[0..2] を書く。
// RGBA8888 入力は 4 byte 刻みで直接読み (alpha は捨てる)、それ以外は従来どおり
// RGB888 へ変換して同じバッファを上書きする。
template <typename Op>
static QImage mapRgb888(const QImage &input, Op op)
{
    const bool rgba = input.format() == QImage::Format_RGBA8888;
    QImage out = rgba ? QImage(input.size(), QImage::Format_RGB888)
                      : input.convertToFormat(QImage::Format_RGB888);
    if (rgba)
        copyImageMetadata(input, out);
    const int w = out.width();
    uchar *const dstBits = out.bits();
    const qsizetype dstBpl = out.bytesPerLine();
    const uchar *const srcBits = rgba ? input.constBits() : dstBits;
    const qsizetype srcBpl = rgba ? input.bytesPerLine() : dstBpl;
    // 入力の 1 画素の byte 数はコンパイル時定数にして内側ループの番地計算を固定する。
    auto rows = [&](auto step) {
        videoeffect::parallelRows(out.height(), 16, [&](int yStart, int yEnd) {
            for (int y = yStart; y < yEnd; ++y) {
                const uchar *s = srcBits + y * srcBpl;
                uchar *d = dstBits + y * dstBpl;
                for (int x = 0; x < w; ++x)
                    op(s + x * step(), d + x * 3, x, y);
            }
        });
    };
    if (rgba)
        rows(std::integral_constant<int, 4>{});
    else
        rows(std::integral_constant<int, 3>{});
    return out;
}

// RGB888 の作業バッファを返す。
static QImage rgb888Copy(const QImage &input)
{
    if (input.format() != QImage::Format_RGBA8888)
        return input.convertToFormat(QImage::Format_RGB888);
    return mapRgb888(input, [](const uchar *s, uchar *d, int, int) {
        d[0] = s[0];
        d[1] = s[1];
        d[2] = s[2];
    });
}

static inline std::uint32_t glitchHash(int row, int seed)
{
    std::uint32_t x = static_cast<std::uint32_t>(row) * 0x45d9f3bu
                    ^ static_cast<std::uint32_t>(seed) * 0x9e3779b9u;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static inline std::uint32_t grainHash(std::uint32_t value)
{
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return value;
}

quint32 videoeffect::grainFrameSeed(const QImage &input)
{
    const ArgbSource image(input);
    std::uint32_t hash = 2166136261u;
    hash = (hash ^ static_cast<std::uint32_t>(image.width())) * 16777619u;
    hash = (hash ^ static_cast<std::uint32_t>(image.height())) * 16777619u;
    std::vector<QRgb> scratch;
    for (int y = 0; y < image.height(); ++y) {
        const QRgb *line = image.row(y, scratch);
        for (int x = 0; x < image.width(); ++x)
            hash = (hash ^ static_cast<std::uint32_t>(line[x])) * 16777619u;
    }
    return grainHash(hash);
}

static inline void addPremultipliedArgbSample(const ArgbSource &img, int x, int y,
                                              double &rSum, double &gSum,
                                              double &bSum, double &aSum)
{
    const QRgb px = img.pixel(x, y);
    const double alpha = static_cast<double>(qAlpha(px));
    const double alphaWeight = alpha / 255.0;
    rSum += qRed(px) * alphaWeight;
    gSum += qGreen(px) * alphaWeight;
    bSum += qBlue(px) * alphaWeight;
    aSum += alpha;
}

static inline QRgb rgbaFromPremultipliedAverages(double r, double g,
                                                 double b, double a)
{
    if (a <= 0.0)
        return qRgba(0, 0, 0, 0);

    const double invAlpha = 255.0 / a;
    return qRgba(clamp255d(r * invAlpha),
                 clamp255d(g * invAlpha),
                 clamp255d(b * invAlpha),
                 clamp255d(a));
}

static inline QRgb rgbaFromPremultipliedSums(double rSum, double gSum,
                                             double bSum, double aSum,
                                             double sampleCount)
{
    return rgbaFromPremultipliedAverages(rSum / sampleCount,
                                         gSum / sampleCount,
                                         bSum / sampleCount,
                                         aSum / sampleCount);
}

// 各出力画素の加算列 (kx / ky 昇順、端クランプ込み) を元実装と同一に保つ。
// 移動和は double の丸め順序が変わり 1 LSB ずれうるため使わない。
// 代わりに出力 kSumBlock 要素ぶんの和を局所配列に持ち、k 昇順に 1 タップずつ足す
// (各要素の加算列は 0.0 + p[-r] + ... + p[+r] のままで、要素間だけを並べて計算する)。
// buf を横パスで tmp へ、縦パスで buf へ書き戻す。tmp は buf と同じ要素数の作業領域。
static bool boxBlurRgbBufferInPlace(double *buf, double *tmp, int w, int h, int radius)
{
    if (radius <= 0 || w <= 0 || h <= 0)
        return true; // 何もしないのは失敗ではない

    const int count = radius * 2 + 1;
    const int rowLen = w * 3;
    constexpr int kSumBlock = 16;
    constexpr int kColumnTile = 256; // 縦パスの列タイル (double 数)。参照行をキャッシュに留める

    // 作業バッファの確保失敗はここで受け、例外を外へ出さず false を返す。
    // 失敗時の buf の内容は不定なので、呼び出し側は使わないこと。
    std::atomic<bool> allocFailed{false};

    // 外側の try は parallelRows 自体の確保失敗 (呼び出し側スレッド) を受ける。
    try {
        // 横パス: 左右 radius 画素ぶん端の値を複製した行を作れば、端も内側と同じ k 昇順の和になる。
        videoeffect::parallelRows(h, 16, [&](int yStart, int yEnd) {
            try {
                std::vector<double> padded(static_cast<std::size_t>(w + 2 * radius) * 3);
                double *const pad = padded.data();
                for (int y = yStart; y < yEnd; ++y) {
                    const double *row = buf + static_cast<std::ptrdiff_t>(y) * rowLen;
                    std::memcpy(pad + radius * 3, row, static_cast<std::size_t>(rowLen) * sizeof(double));
                    for (int e = 0; e < radius; ++e) {
                        double *left = pad + e * 3;
                        double *right = pad + (radius + w + e) * 3;
                        const double *last = row + (w - 1) * 3;
                        left[0] = row[0];
                        left[1] = row[1];
                        left[2] = row[2];
                        right[0] = last[0];
                        right[1] = last[1];
                        right[2] = last[2];
                    }
                    double *out = tmp + static_cast<std::ptrdiff_t>(y) * rowLen;
                    int i = 0;
                    for (; i + kSumBlock <= rowLen; i += kSumBlock) {
                        double acc[kSumBlock] = {};
                        const double *p = pad + i;
                        for (int k = 0; k < count; ++k, p += 3) {
                            for (int t = 0; t < kSumBlock; ++t)
                                acc[t] += p[t];
                        }
                        for (int t = 0; t < kSumBlock; ++t)
                            out[i + t] = acc[t] / count;
                    }
                    for (; i < rowLen; ++i) {
                        double acc = 0.0;
                        // 添字で読む (p += 3 だと最終反復で配列末尾を越えるポインタを作る)。
                        const double *base = pad + i;
                        for (int k = 0; k < count; ++k)
                            acc += base[static_cast<std::ptrdiff_t>(k) * 3];
                        out[i] = acc / count;
                    }
                }
            } catch (const std::bad_alloc &) {
                allocFailed.store(true);
            }
        });

        // 横パスが一部でも失敗すると tmp に未初期化の行が残るので、縦パスへ進まない。
        if (allocFailed.load())
            return false;

        // 縦パス: 出力行ごとに完結する。列タイル単位で ky 昇順に足す (各要素の加算順は元実装と同一)。
        videoeffect::parallelRows(h, 16, [&](int yStart, int yEnd) {
            try {
                std::vector<const double *> rows(static_cast<std::size_t>(count));
                for (int j0 = 0; j0 < rowLen; j0 += kColumnTile) {
                    const int j1 = std::min(rowLen, j0 + kColumnTile);
                    for (int y = yStart; y < yEnd; ++y) {
                        for (int k = 0; k < count; ++k) {
                            rows[k] = tmp
                                + static_cast<std::ptrdiff_t>(qBound(0, y - radius + k, h - 1)) * rowLen;
                        }
                        double *out = buf + static_cast<std::ptrdiff_t>(y) * rowLen;
                        int j = j0;
                        for (; j + kSumBlock <= j1; j += kSumBlock) {
                            double acc[kSumBlock] = {};
                            for (int k = 0; k < count; ++k) {
                                const double *r = rows[k] + j;
                                for (int t = 0; t < kSumBlock; ++t)
                                    acc[t] += r[t];
                            }
                            for (int t = 0; t < kSumBlock; ++t)
                                out[j + t] = acc[t] / count;
                        }
                        for (; j < j1; ++j) {
                            double acc = 0.0;
                            for (int k = 0; k < count; ++k)
                                acc += rows[k][j];
                            out[j] = acc / count;
                        }
                    }
                }
            } catch (const std::bad_alloc &) {
                allocFailed.store(true);
            }
        });
    } catch (const std::bad_alloc &) {
        return false;
    }

    return !allocFailed.load();
}

static QVector<QPointF> sanitizedCurvePoints(const QVector<QPointF> &input)
{
    QVector<QPointF> pts = input;
    if (pts.size() < 2)
        return ClipCurveData::identityPoints();

    std::sort(pts.begin(), pts.end(),
              [](const QPointF &a, const QPointF &b) { return a.x() < b.x(); });
    pts.first().setX(0.0);
    pts.last().setX(255.0);
    for (QPointF &p : pts) {
        p.setX(std::clamp(p.x(), 0.0, 255.0));
        p.setY(std::clamp(p.y(), 0.0, 255.0));
    }
    return pts;
}

static QVector<int> buildCurveLutUncached(const QVector<QPointF> &input)
{
    QVector<int> out(256);
    const QVector<QPointF> pts = sanitizedCurvePoints(input);
    if (pts.size() < 2) {
        for (int x = 0; x < 256; ++x)
            out[x] = x;
        return out;
    }

    auto getPoint = [&](int idx) -> QPointF {
        const int n = pts.size();
        if (idx < 0)
            return QPointF(2.0 * pts[0].x() - pts[1].x(),
                           2.0 * pts[0].y() - pts[1].y());
        if (idx >= n)
            return QPointF(2.0 * pts[n - 1].x() - pts[n - 2].x(),
                           2.0 * pts[n - 1].y() - pts[n - 2].y());
        return pts[idx];
    };

    auto evalSegment = [&](int seg, double t) -> QPointF {
        const QPointF p0 = getPoint(seg - 1);
        const QPointF p1 = getPoint(seg);
        const QPointF p2 = getPoint(seg + 1);
        const QPointF p3 = getPoint(seg + 2);
        const double t2 = t * t;
        const double t3 = t2 * t;
        const double xv = 0.5 * ((2.0 * p1.x())
            + (-p0.x() + p2.x()) * t
            + (2.0 * p0.x() - 5.0 * p1.x() + 4.0 * p2.x() - p3.x()) * t2
            + (-p0.x() + 3.0 * p1.x() - 3.0 * p2.x() + p3.x()) * t3);
        const double yv = 0.5 * ((2.0 * p1.y())
            + (-p0.y() + p2.y()) * t
            + (2.0 * p0.y() - 5.0 * p1.y() + 4.0 * p2.y() - p3.y()) * t2
            + (-p0.y() + 3.0 * p1.y() - 3.0 * p2.y() + p3.y()) * t3);
        return QPointF(xv, yv);
    };

    constexpr int samplesPerSeg = 64;
    const int nSeg = pts.size() - 1;
    QVector<QPointF> samples;
    samples.reserve(nSeg * samplesPerSeg + 1);
    for (int s = 0; s < nSeg; ++s) {
        for (int i = 0; i < samplesPerSeg; ++i)
            samples.append(evalSegment(s, static_cast<double>(i) / samplesPerSeg));
    }
    samples.append(pts.last());

    std::sort(samples.begin(), samples.end(),
              [](const QPointF &a, const QPointF &b) { return a.x() < b.x(); });

    int sIdx = 0;
    for (int x = 0; x < 256; ++x) {
        const double xd = static_cast<double>(x);
        while (sIdx + 1 < samples.size() - 1 && samples[sIdx + 1].x() < xd)
            ++sIdx;
        double y = samples[sIdx].y();
        if (sIdx + 1 < samples.size() && samples[sIdx + 1].x() > samples[sIdx].x()) {
            double t = (xd - samples[sIdx].x())
                       / (samples[sIdx + 1].x() - samples[sIdx].x());
            t = std::clamp(t, 0.0, 1.0);
            y = samples[sIdx].y() + t * (samples[sIdx + 1].y() - samples[sIdx].y());
        }
        out[x] = std::clamp(static_cast<int>(std::lround(y)), 0, 255);
    }
    out[0] = std::clamp(static_cast<int>(std::lround(pts.first().y())), 0, 255);
    out[255] = std::clamp(static_cast<int>(std::lround(pts.last().y())), 0, 255);
    return out;
}

// toLuts() は毎フレーム R/G/B/Luma の 4 本を作るので、スレッドごとに直近 4 本を保持する。
// 制御点はビット単位で比較する (QPointF::operator== はファジー比較のため使わない)。
static QVector<int> buildCurveLut(const QVector<QPointF> &input)
{
    struct Entry {
        QVector<QPointF> points;
        QVector<int> lut;
    };
    constexpr int kEntries = 4;
    thread_local Entry cache[kEntries];
    thread_local int nextSlot = 0;

    for (const Entry &entry : cache) {
        if (entry.lut.size() == 256 && entry.points.size() == input.size()
            && (input.isEmpty()
                || std::memcmp(entry.points.constData(), input.constData(),
                               sizeof(QPointF) * static_cast<std::size_t>(input.size())) == 0))
            return entry.lut;
    }
    Entry &slot = cache[nextSlot];
    nextSlot = (nextSlot + 1) % kEntries;
    // 先にローカルで構築してから差し替える (bad_alloc 時に points と lut が食い違わない)。
    QVector<int> newLut = buildCurveLutUncached(input);
    slot.lut = std::move(newLut);
    slot.points = input;
    return slot.lut;
}

static bool isIdentityPointSet(const QVector<QPointF> &pts)
{
    const QVector<QPointF> clean = sanitizedCurvePoints(pts);
    return clean.size() == 2
        && nearPointValue(clean[0].x(), 0.0)
        && nearPointValue(clean[0].y(), 0.0)
        && nearPointValue(clean[1].x(), 255.0)
        && nearPointValue(clean[1].y(), 255.0);
}

static bool isIdentityLut(const QVector<int> &lut)
{
    if (lut.size() != 256)
        return false;
    for (int i = 0; i < 256; ++i) {
        if (lut[i] != i)
            return false;
    }
    return true;
}

static double sampleCurveLutLinear(const QVector<int> &lut, double coord01)
{
    if (lut.size() != 256)
        return std::clamp(coord01, 0.0, 1.0);

    const double texel = std::clamp(coord01, 0.0, 1.0) * 256.0 - 0.5;
    if (texel <= 0.0)
        return std::clamp(lut[0] / 255.0, 0.0, 1.0);
    if (texel >= 255.0)
        return std::clamp(lut[255] / 255.0, 0.0, 1.0);

    const int i0 = std::clamp(static_cast<int>(std::floor(texel)), 0, 255);
    const int i1 = std::clamp(i0 + 1, 0, 255);
    const double t = texel - i0;
    const double v0 = std::clamp(lut[i0] / 255.0, 0.0, 1.0);
    const double v1 = std::clamp(lut[i1] / 255.0, 0.0, 1.0);
    return v0 + (v1 - v0) * t;
}

// --- Per-clip RGB/Luma curve data ---

QVector<QPointF> ClipCurveData::identityPoints()
{
    return { QPointF(0.0, 0.0), QPointF(255.0, 255.0) };
}

QVector<QVector<QPointF>> ClipCurveData::identityEditorPoints()
{
    QVector<QVector<QPointF>> out;
    out.reserve(ChannelCount);
    for (int i = 0; i < ChannelCount; ++i)
        out.append(identityPoints());
    return out;
}

bool ClipCurveData::isIdentity() const
{
    if (points.isEmpty())
        return true;
    for (int i = 0; i < ChannelCount; ++i) {
        if (i >= points.size()) {
            continue;
        }
        if (!isIdentityPointSet(points[i]))
            return false;
    }
    return true;
}

void ClipCurveData::setPoints(const QVector<QVector<QPointF>> &editorPoints)
{
    QVector<QVector<QPointF>> clean;
    clean.reserve(ChannelCount);
    for (int i = 0; i < ChannelCount; ++i) {
        if (i < editorPoints.size())
            clean.append(sanitizedCurvePoints(editorPoints[i]));
        else
            clean.append(identityPoints());
    }
    points = clean;
    if (isIdentity())
        points.clear();
}

QVector<QVector<QPointF>> ClipCurveData::editorPointsOrIdentity() const
{
    if (points.isEmpty())
        return identityEditorPoints();

    QVector<QVector<QPointF>> clean;
    clean.reserve(ChannelCount);
    for (int i = 0; i < ChannelCount; ++i) {
        if (i < points.size())
            clean.append(sanitizedCurvePoints(points[i]));
        else
            clean.append(identityPoints());
    }
    return clean;
}

QVector<QVector<int>> ClipCurveData::toLuts() const
{
    const QVector<QVector<QPointF>> pts = editorPointsOrIdentity();
    QVector<QVector<int>> out;
    out.reserve(ChannelCount);
    for (int i = 0; i < ChannelCount; ++i)
        out.append(buildCurveLut(i < pts.size() ? pts[i] : identityPoints()));
    return out;
}

bool HslSecondaryGrade::hasAdjustment() const
{
    return !nearUnitValue(liftR, 0.0) || !nearUnitValue(liftG, 0.0)
        || !nearUnitValue(liftB, 0.0) || !nearUnitValue(gammaR, 1.0)
        || !nearUnitValue(gammaG, 1.0) || !nearUnitValue(gammaB, 1.0)
        || !nearUnitValue(gainR, 1.0) || !nearUnitValue(gainG, 1.0)
        || !nearUnitValue(gainB, 1.0);
}

bool HslSecondaryGrade::isDefault() const
{
    const HslSecondaryGrade d;
    return enabled == d.enabled
        && nearUnitValue(hueCenter, d.hueCenter)
        && nearUnitValue(hueRange, d.hueRange)
        && nearUnitValue(satMin, d.satMin)
        && nearUnitValue(satMax, d.satMax)
        && nearUnitValue(lumaMin, d.lumaMin)
        && nearUnitValue(lumaMax, d.lumaMax)
        && nearUnitValue(softness, d.softness)
        && !hasAdjustment();
}

// --- VideoEffect factory ---

QString VideoEffect::typeName(VideoEffectType t)
{
    switch (t) {
    case VideoEffectType::None:      return "None";
    case VideoEffectType::Blur:      return "Blur";
    case VideoEffectType::Sharpen:   return "Sharpen";
    case VideoEffectType::Mosaic:    return "Mosaic";
    case VideoEffectType::LumaKey: return "ルマキー";
    case VideoEffectType::ColorKey: return "カラーキー";
    case VideoEffectType::ChromaKey: return "Chroma Key";
    case VideoEffectType::Vignette:  return "Vignette";
    case VideoEffectType::Sepia:     return "Sepia";
    case VideoEffectType::Grayscale: return "Grayscale";
    case VideoEffectType::Invert:    return "Invert";
    case VideoEffectType::Noise:          return "Noise";
    case VideoEffectType::DisplacementMap: return "Displacement Map";
    case VideoEffectType::FractalNoiseGen: return "Fractal Noise";
    case VideoEffectType::GaussianBlur: return "ガウスブラー";
    case VideoEffectType::DirectionalBlur: return "方向ブラー";
    case VideoEffectType::RadialBlur: return "放射ブラー";
    case VideoEffectType::Glow: return "グロー";
    case VideoEffectType::FindEdges: return "輪郭検出";
    case VideoEffectType::Emboss: return "エンボス";
    case VideoEffectType::Posterize: return "ポスタリゼーション";
    case VideoEffectType::Threshold: return "2階調(しきい値)";
    case VideoEffectType::Solarize: return "ソラリゼーション";
    case VideoEffectType::Levels: return "レベル補正";
    case VideoEffectType::Tint: return "色合い(Tint)";
    case VideoEffectType::BlackWhite: return "白黒";
    case VideoEffectType::Exposure: return "露出";
    case VideoEffectType::HueSaturation: return "色相/彩度";
    case VideoEffectType::RGBSplit: return "RGBスプリット";
    case VideoEffectType::WaveWarp: return "波形ワープ";
    case VideoEffectType::Ripple: return "リップル";
    case VideoEffectType::GlitchVHS: return "グリッチ(VHS)";
    case VideoEffectType::GradientRamp: return "グラデーション";
    case VideoEffectType::Fill: return "塗りつぶし";
    case VideoEffectType::Bloom: return "ブルーム";
    case VideoEffectType::Scanlines: return "走査線(CRT)";
    case VideoEffectType::Halftone: return "ハーフトーン";
    case VideoEffectType::Curves: return "カーブ";
    case VideoEffectType::ChannelMixer: return "チャンネルミキサー";
    case VideoEffectType::Vibrance: return "自然な彩度";
    case VideoEffectType::PhotoFilter: return "フォトフィルター";
    case VideoEffectType::Tritone: return "トライトーン";
    case VideoEffectType::BrightnessContrast: return "明るさ・コントラスト";
    case VideoEffectType::Bulge: return "バルジ(球面)";
    case VideoEffectType::Twirl: return "ツイスト(渦)";
    case VideoEffectType::Flip: return "反転 (Flip/Flop)";
    case VideoEffectType::Mirror: return "ミラー";
    case VideoEffectType::PolarCoordinates: return "極座標";
    case VideoEffectType::MotionTile: return "モーションタイル";
    case VideoEffectType::CornerPinSimple: return "コーナーピン(簡易)";
    case VideoEffectType::FilmGrain: return "フィルムグレイン";
    case VideoEffectType::RollingShutterRepair: return "ローリングシャッター補正";
    case VideoEffectType::Echo: return "エコー(残像)";
    case VideoEffectType::LogToRec709: return "カメラ Log → Rec.709";
    case VideoEffectType::WarpWave: return "ワープ: ウェーブ";
    case VideoEffectType::WarpRipple: return "ワープ: リップル";
    case VideoEffectType::WarpSpherize: return "ワープ: 球面化";
    case VideoEffectType::WarpFisheye: return "ワープ: 魚眼";
    case VideoEffectType::WarpPinch: return "ワープ: ピンチ";
    case VideoEffectType::BroadcastSafe: return "放送セーフ";
    case VideoEffectType::LeaveColor: return "色を残す";
    case VideoEffectType::LensDistortion: return "レンズ歪み補正";
    }
    return "Unknown";
}

QVector<VideoEffectType> VideoEffect::allTypes()
{
    return { VideoEffectType::Blur, VideoEffectType::Sharpen, VideoEffectType::Mosaic,
             VideoEffectType::ChromaKey, VideoEffectType::Vignette, VideoEffectType::Sepia,
             VideoEffectType::Grayscale, VideoEffectType::Invert, VideoEffectType::Noise,
             VideoEffectType::DisplacementMap, VideoEffectType::FractalNoiseGen,
             VideoEffectType::GaussianBlur, VideoEffectType::DirectionalBlur,
             VideoEffectType::RadialBlur, VideoEffectType::Glow,
             VideoEffectType::FindEdges, VideoEffectType::Emboss,
             VideoEffectType::Posterize, VideoEffectType::Threshold,
             VideoEffectType::Solarize, VideoEffectType::Levels,
             VideoEffectType::Tint, VideoEffectType::BlackWhite,
             VideoEffectType::Exposure, VideoEffectType::HueSaturation,
             VideoEffectType::RGBSplit, VideoEffectType::WaveWarp,
             VideoEffectType::Ripple, VideoEffectType::GlitchVHS,
             VideoEffectType::GradientRamp, VideoEffectType::Fill,
             VideoEffectType::Bloom, VideoEffectType::Scanlines,
             VideoEffectType::Halftone, VideoEffectType::Curves,
             VideoEffectType::ChannelMixer, VideoEffectType::Vibrance,
             VideoEffectType::PhotoFilter, VideoEffectType::Tritone,
             VideoEffectType::BrightnessContrast, VideoEffectType::Bulge,
             VideoEffectType::Twirl, VideoEffectType::Mirror,
             VideoEffectType::PolarCoordinates, VideoEffectType::MotionTile,
             VideoEffectType::CornerPinSimple, VideoEffectType::FilmGrain,
             VideoEffectType::Echo, VideoEffectType::LensDistortion,
             VideoEffectType::RollingShutterRepair, VideoEffectType::Flip,
             VideoEffectType::LumaKey, VideoEffectType::ColorKey, VideoEffectType::LogToRec709,
             VideoEffectType::WarpWave, VideoEffectType::WarpRipple,
             VideoEffectType::WarpSpherize, VideoEffectType::WarpFisheye,
             VideoEffectType::WarpPinch, VideoEffectType::BroadcastSafe,
             VideoEffectType::LeaveColor };
}

VideoEffect VideoEffect::createBroadcastSafe(int standard, double maxChroma)
{
    VideoEffect effect;
    effect.type = VideoEffectType::BroadcastSafe;
    effect.param1 = standard;
    effect.param2 = maxChroma;
    return effect;
}

VideoEffect VideoEffect::createLeaveColor(QColor color, double tolerance, double desaturation)
{
    VideoEffect effect;
    effect.type = VideoEffectType::LeaveColor;
    effect.keyColor = color;
    effect.param1 = tolerance;
    effect.param2 = desaturation;
    return effect;
}

VideoEffect VideoEffect::createLogToRec709(int input, double exposure, int output)
{
    VideoEffect e;
    e.type = VideoEffectType::LogToRec709;
    effectctrl::setParamValue(e, "input", input);
    effectctrl::setParamValue(e, "exposure", exposure);
    effectctrl::setParamValue(e, "output", output);
    return e;
}

VideoEffect VideoEffect::createBlur(double r)
    { VideoEffect e; e.type = VideoEffectType::Blur; e.param1 = r; return e; }
VideoEffect VideoEffect::createSharpen(double a)
    { VideoEffect e; e.type = VideoEffectType::Sharpen; e.param1 = a; return e; }
VideoEffect VideoEffect::createMosaic(double b)
    { VideoEffect e; e.type = VideoEffectType::Mosaic; e.param1 = b; return e; }
VideoEffect VideoEffect::createLumaKey(double lower, double upper, double softness)
{
    VideoEffect e; e.type = VideoEffectType::LumaKey;
    e.param1 = lower; e.param2 = upper; e.param3 = softness; return e;
}
VideoEffect VideoEffect::createColorKey(QColor color, double tolerance, double softness)
{
    VideoEffect e; e.type = VideoEffectType::ColorKey; e.keyColor = color;
    e.param1 = tolerance; e.param2 = softness; return e;
}

VideoEffect VideoEffect::createChromaKey(QColor c, double tol, double soft)
    { VideoEffect e; e.type = VideoEffectType::ChromaKey; e.keyColor = c; e.param1 = tol; e.param2 = soft; return e; }
VideoEffect VideoEffect::createVignette(double i, double r)
    { VideoEffect e; e.type = VideoEffectType::Vignette; e.param1 = i; e.param2 = r; return e; }
VideoEffect VideoEffect::createSepia(double i)
    { VideoEffect e; e.type = VideoEffectType::Sepia; e.param1 = i; return e; }
VideoEffect VideoEffect::createGrayscale()
    { VideoEffect e; e.type = VideoEffectType::Grayscale; return e; }
VideoEffect VideoEffect::createInvert()
    { VideoEffect e; e.type = VideoEffectType::Invert; return e; }
VideoEffect VideoEffect::createNoise(double a)
    { VideoEffect e; e.type = VideoEffectType::Noise; e.param1 = a; return e; }
VideoEffect VideoEffect::createDisplacementMap(double h, double v, int m)
    { VideoEffect e; e.type = VideoEffectType::DisplacementMap; e.param1 = h; e.param2 = v; e.param3 = static_cast<double>(m); return e; }
VideoEffect VideoEffect::createFractalNoise(double s, int o, double evol)
    { VideoEffect effect; effect.type = VideoEffectType::FractalNoiseGen; effect.param1 = s; effect.param2 = static_cast<double>(o); effect.param3 = evol; return effect; }
VideoEffect VideoEffect::createGaussianBlur(double r)
    { VideoEffect e; e.type = VideoEffectType::GaussianBlur; e.param1 = r; return e; }
VideoEffect VideoEffect::createDirectionalBlur(double a, double l)
    { VideoEffect e; e.type = VideoEffectType::DirectionalBlur; e.param1 = a; e.param2 = l; return e; }
VideoEffect VideoEffect::createRadialBlur(double a, int m)
    { VideoEffect e; e.type = VideoEffectType::RadialBlur; e.param1 = a; e.param2 = static_cast<double>(m); return e; }
VideoEffect VideoEffect::createGlow(double t, double r, double i)
    { VideoEffect e; e.type = VideoEffectType::Glow; e.param1 = t; e.param2 = r; e.param3 = i; return e; }
VideoEffect VideoEffect::createFindEdges(double i)
    { VideoEffect e; e.type = VideoEffectType::FindEdges; e.param1 = i; return e; }
VideoEffect VideoEffect::createEmboss(double a, double m)
    { VideoEffect e; e.type = VideoEffectType::Emboss; e.param1 = a; e.param2 = m; return e; }
VideoEffect VideoEffect::createPosterize(double l)
    { VideoEffect e; e.type = VideoEffectType::Posterize; e.param1 = l; return e; }
VideoEffect VideoEffect::createThreshold(double l)
    { VideoEffect e; e.type = VideoEffectType::Threshold; e.param1 = l; return e; }
VideoEffect VideoEffect::createSolarize(double t)
    { VideoEffect e; e.type = VideoEffectType::Solarize; e.param1 = t; return e; }
VideoEffect VideoEffect::createLevels(double b, double w, double g)
    { VideoEffect e; e.type = VideoEffectType::Levels; e.param1 = b; e.param2 = w; e.param3 = g; return e; }
VideoEffect VideoEffect::createTint(double a, QColor c)
    { VideoEffect e; e.type = VideoEffectType::Tint; e.param1 = a; e.keyColor = c; return e; }
VideoEffect VideoEffect::createBlackWhite(double r, double g, double b)
    { VideoEffect e; e.type = VideoEffectType::BlackWhite; e.param1 = r; e.param2 = g; e.param3 = b; return e; }
VideoEffect VideoEffect::createExposure(double s)
    { VideoEffect e; e.type = VideoEffectType::Exposure; e.param1 = s; return e; }
VideoEffect VideoEffect::createHueSaturation(double h, double s, double l)
    { VideoEffect e; e.type = VideoEffectType::HueSaturation; e.param1 = h; e.param2 = s; e.param3 = l; return e; }
VideoEffect VideoEffect::createRGBSplit(double x, double y)
    { VideoEffect e; e.type = VideoEffectType::RGBSplit; e.param1 = x; e.param2 = y; return e; }
VideoEffect VideoEffect::createWaveWarp(double a, double w, double p)
    { VideoEffect e; e.type = VideoEffectType::WaveWarp; e.param1 = a; e.param2 = w; e.param3 = p; return e; }
VideoEffect VideoEffect::createRipple(double a, double w, double p)
    { VideoEffect e; e.type = VideoEffectType::Ripple; e.param1 = a; e.param2 = w; e.param3 = p; return e; }
VideoEffect VideoEffect::createGlitchVHS(double i, double b, double s)
    { VideoEffect e; e.type = VideoEffectType::GlitchVHS; e.param1 = i; e.param2 = b; e.param3 = s; return e; }
VideoEffect VideoEffect::createGradientRamp(int t, double a, double o, QColor c)
    { VideoEffect e; e.type = VideoEffectType::GradientRamp; e.param1 = static_cast<double>(t); e.param2 = a; e.param3 = o; e.keyColor = c; return e; }
VideoEffect VideoEffect::createFill(QColor c, double o)
    { VideoEffect e; e.type = VideoEffectType::Fill; e.param1 = o; e.keyColor = c; return e; }
VideoEffect VideoEffect::createBloom(double t, double r, double i)
    { VideoEffect e; e.type = VideoEffectType::Bloom; e.param1 = t; e.param2 = r; e.param3 = i; return e; }
VideoEffect VideoEffect::createScanlines(double s, double d, double o)
    { VideoEffect e; e.type = VideoEffectType::Scanlines; e.param1 = s; e.param2 = d; e.param3 = o; return e; }
VideoEffect VideoEffect::createHalftone(double s, double a)
    { VideoEffect e; e.type = VideoEffectType::Halftone; e.param1 = s; e.param2 = a; return e; }
VideoEffect VideoEffect::createCurves(double s, double h, double m)
    { VideoEffect e; e.type = VideoEffectType::Curves; e.param1 = s; e.param2 = h; e.param3 = m; return e; }
VideoEffect VideoEffect::createChannelMixer(double r, double g, double b)
    { VideoEffect e; e.type = VideoEffectType::ChannelMixer; e.param1 = r; e.param2 = g; e.param3 = b; return e; }
VideoEffect VideoEffect::createVibrance(double v)
    { VideoEffect e; e.type = VideoEffectType::Vibrance; e.param1 = v; return e; }
VideoEffect VideoEffect::createPhotoFilter(QColor c, double d)
    { VideoEffect e; e.type = VideoEffectType::PhotoFilter; e.keyColor = c; e.param1 = d; return e; }
VideoEffect VideoEffect::createTritone(QColor c, double b)
    { VideoEffect e; e.type = VideoEffectType::Tritone; e.keyColor = c; e.param1 = b; return e; }
VideoEffect VideoEffect::createBrightnessContrast(double b, double c)
    { VideoEffect e; e.type = VideoEffectType::BrightnessContrast; e.param1 = b; e.param2 = c; return e; }
VideoEffect VideoEffect::createBulge(double a, double r)
    { VideoEffect e; e.type = VideoEffectType::Bulge; e.param1 = a; e.param2 = r; return e; }
VideoEffect VideoEffect::createTwirl(double a, double r)
    { VideoEffect e; e.type = VideoEffectType::Twirl; e.param1 = a; e.param2 = r; return e; }
VideoEffect VideoEffect::createMirror(int m)
    { VideoEffect e; e.type = VideoEffectType::Mirror; e.param1 = static_cast<double>(m); return e; }
VideoEffect VideoEffect::createPolarCoordinates(int t, double a)
    { VideoEffect e; e.type = VideoEffectType::PolarCoordinates; e.param1 = static_cast<double>(t); e.param2 = a; return e; }
VideoEffect VideoEffect::createMotionTile(int x, int y, bool m)
    { VideoEffect e; e.type = VideoEffectType::MotionTile; e.param1 = static_cast<double>(x); e.param2 = static_cast<double>(y); e.param3 = m ? 1.0 : 0.0; return e; }
VideoEffect VideoEffect::createCornerPinSimple(double h, double v)
    { VideoEffect e; e.type = VideoEffectType::CornerPinSimple; e.param1 = h; e.param2 = v; return e; }
VideoEffect VideoEffect::createFilmGrain(double a, int s, double c, bool perFrame)
    { VideoEffect e; e.type = VideoEffectType::FilmGrain; e.param1 = a; e.param2 = static_cast<double>(s); e.param3 = c; e.keyColor = QColor(perFrame ? 1 : 0, 0, 0); return e; }
VideoEffect VideoEffect::createLensDistortion(double k1, double k2, double scale,
                                               double centerX, double centerY)
{
    VideoEffect e;
    e.type = VideoEffectType::LensDistortion;
    effectctrl::setParamValue(e, QStringLiteral("k1"), k1);
    effectctrl::setParamValue(e, QStringLiteral("k2"), k2);
    effectctrl::setParamValue(e, QStringLiteral("scale"), scale);
    effectctrl::setParamValue(e, QStringLiteral("centerX"), centerX);
    effectctrl::setParamValue(e, QStringLiteral("centerY"), centerY);
    return e;
}

VideoEffect VideoEffect::createRollingShutterRepair(double rate, int direction, double strength)
{
    VideoEffect e;
    e.type = VideoEffectType::RollingShutterRepair;
    e.param1 = qBound(0.0, rate, 1.0);
    e.param2 = qBound(0, direction, 1);
    e.param3 = qBound(0.0, strength, 1.0);
    return e;
}

VideoEffect VideoEffect::createEcho(double delay, int count, double decay, int blend)
    { VideoEffect e; e.type = VideoEffectType::Echo; e.param1 = delay; e.param2 = static_cast<double>(count); e.param3 = decay; e.keyColor = QColor(qBound(0, blend, 3), 0, 0); return e; }

// ===== EffectParamSchema helper accessors =====

namespace effectctrl {

static double encodedColorValue(const QColor &color)
{
    return color.isValid() ? static_cast<double>(color.rgb()) : 0.0;
}

static QColor defaultColorForParam(const VideoEffect &effect, const QString &paramName, double encodedDefault)
{
    if (encodedDefault != 0.0) {
        const auto rgb = static_cast<QRgb>(static_cast<unsigned int>(std::llround(encodedDefault)));
        return QColor::fromRgb(rgb);
    }

    if (paramName == QStringLiteral("color") && effect.type == VideoEffectType::ChromaKey)
        return QColor(0, 255, 0);
    if ((paramName == QStringLiteral("keyColor") || paramName == QStringLiteral("color"))
        && effect.type == VideoEffectType::PhotoFilter)
        return QColor(236, 138, 0);
    if ((paramName == QStringLiteral("keyColor") || paramName == QStringLiteral("color"))
        && effect.type == VideoEffectType::Tritone)
        return QColor(0, 0, 0);
    if ((paramName == QStringLiteral("keyColor") || paramName == QStringLiteral("color"))
        && (effect.type == VideoEffectType::Tint
            || effect.type == VideoEffectType::GradientRamp
            || effect.type == VideoEffectType::Fill))
        return QColor(255, 255, 255);

    return effect.keyColor;
}

double paramValue(const VideoEffect &effect, const QString &paramName)
{
    if (effect.type == VideoEffectType::BroadcastSafe || effect.type == VideoEffectType::LeaveColor) {
        const auto schema = paramSchemaFor(effect.type);
        for (int i = 0; i < schema.size(); ++i) {
            if (schema[i].name != paramName) continue;
            if (schema[i].type == ParamType::Color) return encodedColorValue(effect.keyColor);
            return i == 0 ? effect.param1 : effect.param2;
        }
        return 0.0;
    }
    if (effect.type >= VideoEffectType::WarpWave && effect.type <= VideoEffectType::WarpPinch) {
        const auto schema = paramSchemaFor(effect.type);
        for (int i = 0; i < schema.size(); ++i)
            if (schema[i].name == paramName)
                return i == 0 ? effect.param1 : (i == 1 ? effect.param2 : effect.param3);
        return 0.0;
    }
    if (effect.type == VideoEffectType::LogToRec709) {
        if (paramName == "input") return effect.param1;
        if (paramName == "exposure") return effect.param2;
        if (paramName == "output") return effect.param3;
    }
    if (effect.type == VideoEffectType::LumaKey) {
        if (paramName == "lower") return effect.param1;
        if (paramName == "upper") return effect.param2;
        if (paramName == "softness") return effect.param3;
    }
    if (effect.type == VideoEffectType::ColorKey) {
        if (paramName == "tolerance") return effect.param1;
        if (paramName == "softness") return effect.param2;
    }
    if (effect.type == VideoEffectType::LensDistortion) {
        if (paramName == "k1") return effect.param1;
        if (paramName == "k2") return effect.param2;
        if (paramName == "scale") return effect.param3;
        const unsigned packed = effect.keyColor.rgb() & 0xffffffu;
        if (paramName == "centerX") return (int(packed >> 12) - 2000) / 4000.0;
        if (paramName == "centerY") return (int(packed & 4095u) - 2000) / 4000.0;
    }
    auto schema = paramSchemaFor(effect.type);
    for (const auto &def : schema) {
        if (def.name == paramName) {
            if (def.type == ParamType::Color) return encodedColorValue(colorParamValue(effect, paramName));
            if (paramName == "radius" && effect.type == VideoEffectType::Blur)
                return effect.param1;
            if (paramName == "amount" && effect.type == VideoEffectType::Sharpen)
                return effect.param1;
            if (paramName == "blockSize" && effect.type == VideoEffectType::Mosaic)
                return effect.param1;
            if (paramName == "tolerance" && effect.type == VideoEffectType::ChromaKey)
                return effect.param1;
            if (paramName == "softness" && effect.type == VideoEffectType::ChromaKey)
                return effect.param2;
            if (paramName == "intensity" && effect.type == VideoEffectType::Vignette)
                return effect.param1;
            if (paramName == "radius" && effect.type == VideoEffectType::Vignette)
                return effect.param2;
            if (paramName == "intensity" && effect.type == VideoEffectType::Sepia)
                return effect.param1;
            if (paramName == "amount" && effect.type == VideoEffectType::Noise)
                return effect.param1;
            if (paramName == "radius" && effect.type == VideoEffectType::GaussianBlur)
                return effect.param1;
            if (paramName == "angle" && effect.type == VideoEffectType::DirectionalBlur)
                return effect.param1;
            if (paramName == "length" && effect.type == VideoEffectType::DirectionalBlur)
                return effect.param2;
            if (paramName == "amount" && effect.type == VideoEffectType::RadialBlur)
                return effect.param1;
            if (paramName == "mode" && effect.type == VideoEffectType::RadialBlur)
                return effect.param2;
            if (paramName == "threshold" && effect.type == VideoEffectType::Glow)
                return effect.param1;
            if (paramName == "radius" && effect.type == VideoEffectType::Glow)
                return effect.param2;
            if (paramName == "intensity" && effect.type == VideoEffectType::Glow)
                return effect.param3;
            if (paramName == "intensity" && effect.type == VideoEffectType::FindEdges)
                return effect.param1;
            if (paramName == "angle" && effect.type == VideoEffectType::Emboss)
                return effect.param1;
            if (paramName == "amount" && effect.type == VideoEffectType::Emboss)
                return effect.param2;
            if (paramName == "levels" && effect.type == VideoEffectType::Posterize)
                return effect.param1;
            if (paramName == "level" && effect.type == VideoEffectType::Threshold)
                return effect.param1;
            if (paramName == "threshold" && effect.type == VideoEffectType::Solarize)
                return effect.param1;
            if (paramName == "inputBlack" && effect.type == VideoEffectType::Levels)
                return effect.param1;
            if (paramName == "inputWhite" && effect.type == VideoEffectType::Levels)
                return effect.param2;
            if (paramName == "gamma" && effect.type == VideoEffectType::Levels)
                return effect.param3;
            if (paramName == "amount" && effect.type == VideoEffectType::Tint)
                return effect.param1;
            if (paramName == "redWeight" && effect.type == VideoEffectType::BlackWhite)
                return effect.param1;
            if (paramName == "greenWeight" && effect.type == VideoEffectType::BlackWhite)
                return effect.param2;
            if (paramName == "blueWeight" && effect.type == VideoEffectType::BlackWhite)
                return effect.param3;
            if (paramName == "stops" && effect.type == VideoEffectType::Exposure)
                return effect.param1;
            if (paramName == "hueDegrees" && effect.type == VideoEffectType::HueSaturation)
                return effect.param1;
            if (paramName == "saturation" && effect.type == VideoEffectType::HueSaturation)
                return effect.param2;
            if (paramName == "lightness" && effect.type == VideoEffectType::HueSaturation)
                return effect.param3;
            if (paramName == "offsetX" && effect.type == VideoEffectType::RGBSplit)
                return effect.param1;
            if (paramName == "offsetY" && effect.type == VideoEffectType::RGBSplit)
                return effect.param2;
            if (paramName == "amplitude" && effect.type == VideoEffectType::WaveWarp)
                return effect.param1;
            if (paramName == "wavelength" && effect.type == VideoEffectType::WaveWarp)
                return effect.param2;
            if (paramName == "phase" && effect.type == VideoEffectType::WaveWarp)
                return effect.param3;
            if (paramName == "amplitude" && effect.type == VideoEffectType::Ripple)
                return effect.param1;
            if (paramName == "wavelength" && effect.type == VideoEffectType::Ripple)
                return effect.param2;
            if (paramName == "phase" && effect.type == VideoEffectType::Ripple)
                return effect.param3;
            if (paramName == "intensity" && effect.type == VideoEffectType::GlitchVHS)
                return effect.param1;
            if (paramName == "blockHeight" && effect.type == VideoEffectType::GlitchVHS)
                return effect.param2;
            if (paramName == "seed" && effect.type == VideoEffectType::GlitchVHS)
                return effect.param3;
            if (paramName == "type" && effect.type == VideoEffectType::GradientRamp)
                return effect.param1;
            if (paramName == "angle" && effect.type == VideoEffectType::GradientRamp)
                return effect.param2;
            if (paramName == "opacity" && effect.type == VideoEffectType::GradientRamp)
                return effect.param3;
            if (paramName == "opacity" && effect.type == VideoEffectType::Fill)
                return effect.param1;
            if (paramName == "threshold" && effect.type == VideoEffectType::Bloom)
                return effect.param1;
            if (paramName == "radius" && effect.type == VideoEffectType::Bloom)
                return effect.param2;
            if (paramName == "intensity" && effect.type == VideoEffectType::Bloom)
                return effect.param3;
            if (paramName == "lineSpacing" && effect.type == VideoEffectType::Scanlines)
                return effect.param1;
            if (paramName == "darkness" && effect.type == VideoEffectType::Scanlines)
                return effect.param2;
            if (paramName == "opacity" && effect.type == VideoEffectType::Scanlines)
                return effect.param3;
            if (paramName == "dotSize" && effect.type == VideoEffectType::Halftone)
                return effect.param1;
            if (paramName == "angle" && effect.type == VideoEffectType::Halftone)
                return effect.param2;
            if (paramName == "shadows" && effect.type == VideoEffectType::Curves)
                return effect.param1;
            if (paramName == "highlights" && effect.type == VideoEffectType::Curves)
                return effect.param2;
            if (paramName == "midContrast" && effect.type == VideoEffectType::Curves)
                return effect.param3;
            if (paramName == "redFromRed" && effect.type == VideoEffectType::ChannelMixer)
                return effect.param1;
            if (paramName == "greenFromGreen" && effect.type == VideoEffectType::ChannelMixer)
                return effect.param2;
            if (paramName == "blueFromBlue" && effect.type == VideoEffectType::ChannelMixer)
                return effect.param3;
            if (paramName == "vibrance" && effect.type == VideoEffectType::Vibrance)
                return effect.param1;
            if (paramName == "density" && effect.type == VideoEffectType::PhotoFilter)
                return effect.param1;
            if (paramName == "blend" && effect.type == VideoEffectType::Tritone)
                return effect.param1;
            if (paramName == "brightness" && effect.type == VideoEffectType::BrightnessContrast)
                return effect.param1;
            if (paramName == "contrast" && effect.type == VideoEffectType::BrightnessContrast)
                return effect.param2;
            if (paramName == "amount" && effect.type == VideoEffectType::Bulge)
                return effect.param1;
            if (paramName == "radius" && effect.type == VideoEffectType::Bulge)
                return effect.param2;
            if (paramName == "angle" && effect.type == VideoEffectType::Twirl)
                return effect.param1;
            if (paramName == "radius" && effect.type == VideoEffectType::Twirl)
                return effect.param2;
            if (paramName == "mode" && (effect.type == VideoEffectType::Mirror
                                      || effect.type == VideoEffectType::Flip))
                return effect.param1;
            if (paramName == "type" && effect.type == VideoEffectType::PolarCoordinates)
                return effect.param1;
            if (paramName == "amount" && effect.type == VideoEffectType::PolarCoordinates)
                return effect.param2;
            if (paramName == "tilesX" && effect.type == VideoEffectType::MotionTile)
                return effect.param1;
            if (paramName == "tilesY" && effect.type == VideoEffectType::MotionTile)
                return effect.param2;
            if (paramName == "mirrorEdges" && effect.type == VideoEffectType::MotionTile)
                return effect.param3;
            if (paramName == "horizontalTilt" && effect.type == VideoEffectType::CornerPinSimple)
                return effect.param1;
            if (paramName == "verticalTilt" && effect.type == VideoEffectType::CornerPinSimple)
                return effect.param2;
            if (paramName == "amount" && effect.type == VideoEffectType::FilmGrain)
                return effect.param1;
            if (paramName == "size" && effect.type == VideoEffectType::FilmGrain)
                return effect.param2;
            if (paramName == "colorAmount" && effect.type == VideoEffectType::FilmGrain)
                return effect.param3;
            if (paramName == "seedPerFrame" && effect.type == VideoEffectType::FilmGrain)
                return effect.keyColor.red() != 0 ? 1.0 : 0.0;
            if (paramName == "rate" && effect.type == VideoEffectType::RollingShutterRepair)
                return effect.param1;
            if (paramName == "direction" && effect.type == VideoEffectType::RollingShutterRepair)
                return effect.param2;
            if (paramName == "strength" && effect.type == VideoEffectType::RollingShutterRepair)
                return effect.param3;
            if (paramName == "delaySec" && effect.type == VideoEffectType::Echo)
                return effect.param1;
            if (paramName == "count" && effect.type == VideoEffectType::Echo)
                return effect.param2;
            if (paramName == "decay" && effect.type == VideoEffectType::Echo)
                return effect.param3;
            if (paramName == "blend" && effect.type == VideoEffectType::Echo)
                return static_cast<double>(qBound(0, effect.keyColor.red(), 3));
            return def.defaultVal;
        }
    }
    return 0.0;
}

void setParamValue(VideoEffect &effect, const QString &paramName, double value)
{
    if (effect.type == VideoEffectType::BroadcastSafe || effect.type == VideoEffectType::LeaveColor) {
        const auto schema = paramSchemaFor(effect.type);
        for (int i = 0; i < schema.size(); ++i) {
            const auto &def = schema[i];
            if (def.name != paramName) continue;
            if (!std::isfinite(value)) value = def.defaultVal;
            if (def.type == ParamType::Color) {
                effect.keyColor = defaultColorForParam(effect, paramName, value);
            } else {
                double &target = i == 0 ? effect.param1 : effect.param2;
                target = std::clamp(value, def.minVal, def.maxVal);
                if (def.type == ParamType::Int) target = std::round(target);
            }
            return;
        }
        return;
    }
    if (effect.type >= VideoEffectType::WarpWave && effect.type <= VideoEffectType::WarpPinch) {
        const auto schema = paramSchemaFor(effect.type);
        for (int i = 0; i < schema.size(); ++i) {
            const auto &def = schema[i];
            if (def.name != paramName) continue;
            if (!std::isfinite(value)) value = def.defaultVal;
            double &target = i == 0 ? effect.param1 : (i == 1 ? effect.param2 : effect.param3);
            target = std::clamp(value, def.minVal, def.maxVal);
            return;
        }
        return;
    }
    if (effect.type == VideoEffectType::LogToRec709) {
        if (!std::isfinite(value)) value = 0.0;
        if (paramName == "input") effect.param1 = std::round(std::clamp(value, 0.0, 3.0));
        if (paramName == "exposure") effect.param2 = std::clamp(value, -3.0, 3.0);
        if (paramName == "output") effect.param3 = std::round(std::clamp(value, 0.0, 2.0));
        return;
    }
    if (effect.type == VideoEffectType::LumaKey || effect.type == VideoEffectType::ColorKey) {
        if (!std::isfinite(value)) value = 0.0;
        if (effect.type == VideoEffectType::LumaKey) {
            if (paramName == "lower") { effect.param1 = qBound(0.0, value, 1.0); return; }
            if (paramName == "upper") { effect.param2 = qBound(0.0, value, 1.0); return; }
            if (paramName == "softness") { effect.param3 = qBound(0.0, value, 0.5); return; }
        } else {
            if (paramName == "tolerance") { effect.param1 = qBound(0.0, value, 1.0); return; }
            if (paramName == "softness") { effect.param2 = qBound(0.0, value, 0.5); return; }
        }
    }
    if (effect.type == VideoEffectType::LensDistortion) {
        if (!std::isfinite(value)) value = paramName == "scale" ? 1.0 : 0.0;
        if (paramName == "k1") { effect.param1 = qBound(-0.5, value, 0.5); return; }
        if (paramName == "k2") { effect.param2 = qBound(-0.5, value, 0.5); return; }
        if (paramName == "scale") { effect.param3 = qBound(0.5, value, 2.0); return; }
        if (paramName == "centerX" || paramName == "centerY") {
            const unsigned encoded = static_cast<unsigned>(
                std::lround(qBound(-0.5, value, 0.5) * 4000.0) + 2000);
            unsigned packed = effect.keyColor.rgb() & 0xffffffu;
            packed = paramName == "centerX"
                ? (packed & 4095u) | (encoded << 12)
                : (packed & 0xfff000u) | encoded;
            effect.keyColor = QColor::fromRgba((effect.keyColor.rgba() & 0xff000000u) | packed);
            return;
        }
    }
    auto schema = paramSchemaFor(effect.type);
    for (const auto &def : schema) {
        if (def.name == paramName) {
            if (def.type == ParamType::Color) {
                setColorParam(effect, paramName, defaultColorForParam(effect, paramName, value));
                return;
            }
            if (paramName == "radius" && effect.type == VideoEffectType::Blur) {
                effect.param1 = value; return;
            }
            if (paramName == "amount" && effect.type == VideoEffectType::Sharpen) {
                effect.param1 = value; return;
            }
            if (paramName == "blockSize" && effect.type == VideoEffectType::Mosaic) {
                effect.param1 = value; return;
            }
            if (paramName == "tolerance" && effect.type == VideoEffectType::ChromaKey) {
                effect.param1 = value; return;
            }
            if (paramName == "softness" && effect.type == VideoEffectType::ChromaKey) {
                effect.param2 = value; return;
            }
            if (paramName == "intensity" && effect.type == VideoEffectType::Vignette) {
                effect.param1 = value; return;
            }
            if (paramName == "radius" && effect.type == VideoEffectType::Vignette) {
                effect.param2 = value; return;
            }
            if (paramName == "intensity" && effect.type == VideoEffectType::Sepia) {
                effect.param1 = value; return;
            }
            if (paramName == "amount" && effect.type == VideoEffectType::Noise) {
                effect.param1 = value; return;
            }
            if (paramName == "radius" && effect.type == VideoEffectType::GaussianBlur) {
                effect.param1 = value; return;
            }
            if (paramName == "angle" && effect.type == VideoEffectType::DirectionalBlur) {
                effect.param1 = value; return;
            }
            if (paramName == "length" && effect.type == VideoEffectType::DirectionalBlur) {
                effect.param2 = value; return;
            }
            if (paramName == "amount" && effect.type == VideoEffectType::RadialBlur) {
                effect.param1 = value; return;
            }
            if (paramName == "mode" && effect.type == VideoEffectType::RadialBlur) {
                effect.param2 = value; return;
            }
            if (paramName == "threshold" && effect.type == VideoEffectType::Glow) {
                effect.param1 = value; return;
            }
            if (paramName == "radius" && effect.type == VideoEffectType::Glow) {
                effect.param2 = value; return;
            }
            if (paramName == "intensity" && effect.type == VideoEffectType::Glow) {
                effect.param3 = value; return;
            }
            if (paramName == "intensity" && effect.type == VideoEffectType::FindEdges) {
                effect.param1 = value; return;
            }
            if (paramName == "angle" && effect.type == VideoEffectType::Emboss) {
                effect.param1 = value; return;
            }
            if (paramName == "amount" && effect.type == VideoEffectType::Emboss) {
                effect.param2 = value; return;
            }
            if (paramName == "levels" && effect.type == VideoEffectType::Posterize) {
                effect.param1 = value; return;
            }
            if (paramName == "level" && effect.type == VideoEffectType::Threshold) {
                effect.param1 = value; return;
            }
            if (paramName == "threshold" && effect.type == VideoEffectType::Solarize) {
                effect.param1 = value; return;
            }
            if (paramName == "inputBlack" && effect.type == VideoEffectType::Levels) {
                effect.param1 = value; return;
            }
            if (paramName == "inputWhite" && effect.type == VideoEffectType::Levels) {
                effect.param2 = value; return;
            }
            if (paramName == "gamma" && effect.type == VideoEffectType::Levels) {
                effect.param3 = value; return;
            }
            if (paramName == "amount" && effect.type == VideoEffectType::Tint) {
                effect.param1 = value; return;
            }
            if (paramName == "redWeight" && effect.type == VideoEffectType::BlackWhite) {
                effect.param1 = value; return;
            }
            if (paramName == "greenWeight" && effect.type == VideoEffectType::BlackWhite) {
                effect.param2 = value; return;
            }
            if (paramName == "blueWeight" && effect.type == VideoEffectType::BlackWhite) {
                effect.param3 = value; return;
            }
            if (paramName == "stops" && effect.type == VideoEffectType::Exposure) {
                effect.param1 = value; return;
            }
            if (paramName == "hueDegrees" && effect.type == VideoEffectType::HueSaturation) {
                effect.param1 = value; return;
            }
            if (paramName == "saturation" && effect.type == VideoEffectType::HueSaturation) {
                effect.param2 = value; return;
            }
            if (paramName == "lightness" && effect.type == VideoEffectType::HueSaturation) {
                effect.param3 = value; return;
            }
            if (paramName == "offsetX" && effect.type == VideoEffectType::RGBSplit) {
                effect.param1 = value; return;
            }
            if (paramName == "offsetY" && effect.type == VideoEffectType::RGBSplit) {
                effect.param2 = value; return;
            }
            if (paramName == "amplitude" && effect.type == VideoEffectType::WaveWarp) {
                effect.param1 = value; return;
            }
            if (paramName == "wavelength" && effect.type == VideoEffectType::WaveWarp) {
                effect.param2 = value; return;
            }
            if (paramName == "phase" && effect.type == VideoEffectType::WaveWarp) {
                effect.param3 = value; return;
            }
            if (paramName == "amplitude" && effect.type == VideoEffectType::Ripple) {
                effect.param1 = value; return;
            }
            if (paramName == "wavelength" && effect.type == VideoEffectType::Ripple) {
                effect.param2 = value; return;
            }
            if (paramName == "phase" && effect.type == VideoEffectType::Ripple) {
                effect.param3 = value; return;
            }
            if (paramName == "intensity" && effect.type == VideoEffectType::GlitchVHS) {
                effect.param1 = value; return;
            }
            if (paramName == "blockHeight" && effect.type == VideoEffectType::GlitchVHS) {
                effect.param2 = value; return;
            }
            if (paramName == "seed" && effect.type == VideoEffectType::GlitchVHS) {
                effect.param3 = value; return;
            }
            if (paramName == "type" && effect.type == VideoEffectType::GradientRamp) {
                effect.param1 = value; return;
            }
            if (paramName == "angle" && effect.type == VideoEffectType::GradientRamp) {
                effect.param2 = value; return;
            }
            if (paramName == "opacity" && effect.type == VideoEffectType::GradientRamp) {
                effect.param3 = value; return;
            }
            if (paramName == "opacity" && effect.type == VideoEffectType::Fill) {
                effect.param1 = value; return;
            }
            if (paramName == "threshold" && effect.type == VideoEffectType::Bloom) {
                effect.param1 = value; return;
            }
            if (paramName == "radius" && effect.type == VideoEffectType::Bloom) {
                effect.param2 = value; return;
            }
            if (paramName == "intensity" && effect.type == VideoEffectType::Bloom) {
                effect.param3 = value; return;
            }
            if (paramName == "lineSpacing" && effect.type == VideoEffectType::Scanlines) {
                effect.param1 = value; return;
            }
            if (paramName == "darkness" && effect.type == VideoEffectType::Scanlines) {
                effect.param2 = value; return;
            }
            if (paramName == "opacity" && effect.type == VideoEffectType::Scanlines) {
                effect.param3 = value; return;
            }
            if (paramName == "dotSize" && effect.type == VideoEffectType::Halftone) {
                effect.param1 = value; return;
            }
            if (paramName == "angle" && effect.type == VideoEffectType::Halftone) {
                effect.param2 = value; return;
            }
            if (paramName == "shadows" && effect.type == VideoEffectType::Curves) {
                effect.param1 = value; return;
            }
            if (paramName == "highlights" && effect.type == VideoEffectType::Curves) {
                effect.param2 = value; return;
            }
            if (paramName == "midContrast" && effect.type == VideoEffectType::Curves) {
                effect.param3 = value; return;
            }
            if (paramName == "redFromRed" && effect.type == VideoEffectType::ChannelMixer) {
                effect.param1 = value; return;
            }
            if (paramName == "greenFromGreen" && effect.type == VideoEffectType::ChannelMixer) {
                effect.param2 = value; return;
            }
            if (paramName == "blueFromBlue" && effect.type == VideoEffectType::ChannelMixer) {
                effect.param3 = value; return;
            }
            if (paramName == "vibrance" && effect.type == VideoEffectType::Vibrance) {
                effect.param1 = value; return;
            }
            if (paramName == "density" && effect.type == VideoEffectType::PhotoFilter) {
                effect.param1 = value; return;
            }
            if (paramName == "blend" && effect.type == VideoEffectType::Tritone) {
                effect.param1 = value; return;
            }
            if (paramName == "brightness" && effect.type == VideoEffectType::BrightnessContrast) {
                effect.param1 = value; return;
            }
            if (paramName == "contrast" && effect.type == VideoEffectType::BrightnessContrast) {
                effect.param2 = value; return;
            }
            if (paramName == "amount" && effect.type == VideoEffectType::Bulge) {
                effect.param1 = value; return;
            }
            if (paramName == "radius" && effect.type == VideoEffectType::Bulge) {
                effect.param2 = value; return;
            }
            if (paramName == "angle" && effect.type == VideoEffectType::Twirl) {
                effect.param1 = value; return;
            }
            if (paramName == "radius" && effect.type == VideoEffectType::Twirl) {
                effect.param2 = value; return;
            }
            if (paramName == "mode" && (effect.type == VideoEffectType::Mirror
                                      || effect.type == VideoEffectType::Flip)) {
                effect.param1 = value; return;
            }
            if (paramName == "type" && effect.type == VideoEffectType::PolarCoordinates) {
                effect.param1 = value; return;
            }
            if (paramName == "amount" && effect.type == VideoEffectType::PolarCoordinates) {
                effect.param2 = value; return;
            }
            if (paramName == "tilesX" && effect.type == VideoEffectType::MotionTile) {
                effect.param1 = value; return;
            }
            if (paramName == "tilesY" && effect.type == VideoEffectType::MotionTile) {
                effect.param2 = value; return;
            }
            if (paramName == "mirrorEdges" && effect.type == VideoEffectType::MotionTile) {
                effect.param3 = value; return;
            }
            if (paramName == "horizontalTilt" && effect.type == VideoEffectType::CornerPinSimple) {
                effect.param1 = value; return;
            }
            if (paramName == "verticalTilt" && effect.type == VideoEffectType::CornerPinSimple) {
                effect.param2 = value; return;
            }
            if (paramName == "amount" && effect.type == VideoEffectType::FilmGrain) {
                effect.param1 = value; return;
            }
            if (paramName == "size" && effect.type == VideoEffectType::FilmGrain) {
                effect.param2 = value; return;
            }
            if (paramName == "colorAmount" && effect.type == VideoEffectType::FilmGrain) {
                effect.param3 = value; return;
            }
            if (paramName == "seedPerFrame" && effect.type == VideoEffectType::FilmGrain) {
                QColor storage = effect.keyColor.isValid() ? effect.keyColor : QColor(0, 0, 0);
                storage.setRed(value >= 0.5 ? 1 : 0);
                effect.keyColor = storage;
                return;
            }
            if (paramName == "rate" && effect.type == VideoEffectType::RollingShutterRepair) {
                effect.param1 = value; return;
            }
            if (paramName == "direction" && effect.type == VideoEffectType::RollingShutterRepair) {
                effect.param2 = value; return;
            }
            if (paramName == "strength" && effect.type == VideoEffectType::RollingShutterRepair) {
                effect.param3 = value; return;
            }
            if (paramName == "delaySec" && effect.type == VideoEffectType::Echo) {
                effect.param1 = value; return;
            }
            if (paramName == "count" && effect.type == VideoEffectType::Echo) {
                effect.param2 = value; return;
            }
            if (paramName == "decay" && effect.type == VideoEffectType::Echo) {
                effect.param3 = value; return;
            }
            if (paramName == "blend" && effect.type == VideoEffectType::Echo) {
                QColor storage = effect.keyColor.isValid() ? effect.keyColor : QColor(0, 0, 0);
                storage.setRed(qBound(0, static_cast<int>(std::round(value)), 3));
                effect.keyColor = storage;
                return;
            }
            return;
        }
    }
}

QColor colorParamValue(const VideoEffect &effect, const QString &paramName)
{
    if (paramName == "color" && (effect.type == VideoEffectType::ColorKey
        || effect.type == VideoEffectType::LeaveColor))
        return effect.keyColor;
    if (paramName == "color" && effect.type == VideoEffectType::ChromaKey)
        return effect.keyColor;
    if ((paramName == "keyColor" || paramName == "color") && effect.type == VideoEffectType::Tint)
        return effect.keyColor;
    if ((paramName == "keyColor" || paramName == "color") && effect.type == VideoEffectType::GradientRamp)
        return effect.keyColor;
    if ((paramName == "keyColor" || paramName == "color") && effect.type == VideoEffectType::Fill)
        return effect.keyColor;
    if ((paramName == "keyColor" || paramName == "color") && effect.type == VideoEffectType::PhotoFilter)
        return effect.keyColor;
    if ((paramName == "keyColor" || paramName == "color") && effect.type == VideoEffectType::Tritone)
        return effect.keyColor;
    return QColor();
}

void setColorParam(VideoEffect &effect, const QString &paramName, QColor color)
{
    if (paramName == "color" && (effect.type == VideoEffectType::ColorKey
        || effect.type == VideoEffectType::LeaveColor))
        effect.keyColor = color;
    if (paramName == "color" && effect.type == VideoEffectType::ChromaKey)
        effect.keyColor = color;
    if ((paramName == "keyColor" || paramName == "color") && effect.type == VideoEffectType::Tint)
        effect.keyColor = color;
    if ((paramName == "keyColor" || paramName == "color") && effect.type == VideoEffectType::GradientRamp)
        effect.keyColor = color;
    if ((paramName == "keyColor" || paramName == "color") && effect.type == VideoEffectType::Fill)
        effect.keyColor = color;
    if ((paramName == "keyColor" || paramName == "color") && effect.type == VideoEffectType::PhotoFilter)
        effect.keyColor = color;
    if ((paramName == "keyColor" || paramName == "color") && effect.type == VideoEffectType::Tritone)
        effect.keyColor = color;
}

} // namespace effectctrl

namespace colorwarper {
namespace {
thread_local bool disabledForTest = false;
thread_local int callsForTest = 0;
}
void setDisabledForTest(bool disabled) { disabledForTest = disabled; }
void resetCallCountForTest() { callsForTest = 0; }
int callCountForTest() { return callsForTest; }
void apply(float &r, float &g, float &b, const HueSatWarp &warp)
{
    const float mx = std::max(r, std::max(g, b));
    const float mn = std::min(r, std::min(g, b));
    const float dl = mx - mn;
    const float v = mx;
    const float s = mx > 0.0f ? dl / mx : 0.0f;
    float h = dl <= 1e-6f ? 0.0f : (mx == r ? 60.0f * ((g-b)/dl)
        : mx == g ? 60.0f * ((b-r)/dl) + 120.0f : 60.0f * ((r-g)/dl) + 240.0f);
    if (h < 0.0f) h += 360.0f;
    // Achromatic pixels have undefined hue, but s'=0: leave them unchanged.
    if (s == 0.0f) return;
    const float hi = h / 30.0f;
    const int h0 = static_cast<int>(std::floor(hi)) % 12;
    const int h1 = (h0 + 1) % 12;
    const float fh = hi - std::floor(hi);
    const float ri = std::clamp(s, 0.0f, 1.0f) * 2.0f;
    const int r0 = std::clamp(static_cast<int>(std::floor(ri)), 0, 1);
    const int r1 = r0 + 1;
    const float fr = ri - static_cast<float>(r0);
    auto interpolate = [&](const float (&nodes)[3][12]) {
        const float a = nodes[r0][h0] * (1.0f-fh) + nodes[r0][h1] * fh;
        const float b = nodes[r1][h0] * (1.0f-fh) + nodes[r1][h1] * fh;
        return a * (1.0f-fr) + b * fr;
    };
    const float shift = interpolate(warp.hueShiftDeg);
    const float scale = interpolate(warp.satScale);
    if (shift == 0.0f && scale == 1.0f) return;
    h = std::fmod(h + shift + 360.0f, 360.0f);
    const float sat = std::clamp(s * scale, 0.0f, 1.0f);
    const float c = v * sat;
    const float x = c * (1.0f - std::abs(std::fmod(h / 60.0f, 2.0f) - 1.0f));
    const float m = v - c;
    switch (static_cast<int>(std::floor(h / 60.0f))) {
    case 0: r=c; g=x; b=0; break;
    case 1: r=x; g=c; b=0; break;
    case 2: r=0; g=c; b=x; break;
    case 3: r=0; g=x; b=c; break;
    case 4: r=x; g=0; b=c; break;
    default: r=c; g=0; b=x; break;
    }
    r += m; g += m; b += m;
}
} // namespace colorwarper

// ===== Color Correction Processing =====

QImage VideoEffectProcessor::applyColorCorrection(const QImage &input, const ColorCorrection &cc)
{
    if (cc.isDefault()) return input;
    QImage img = rgb888Copy(input);

    const bool hasWarp = !colorwarper::disabledForTest && !cc.hueSatWarp.isDefault();
    const bool hasLog = cc.logShadowR != 0.0 || cc.logShadowG != 0.0 || cc.logShadowB != 0.0
                     || cc.logMidR != 0.0 || cc.logMidG != 0.0 || cc.logMidB != 0.0
                     || cc.logHighR != 0.0 || cc.logHighG != 0.0 || cc.logHighB != 0.0;

    // 8bit のチャンネル独立段 (Exposure / Brightness・Contrast / Temperature・Tint /
    // Gamma / 非 Log 時の LGG) は、各 adjust* と同じ式・丸めで作った 256 エントリ LUT を
    // チャンネル別に L2[L1[v]] と合成しておき、非独立段の直前と最後にまとめて 1 パスで適用する。
    uint8_t lut[3][256];
    bool lutPending = false;
    auto resetLut = [&]() {
        for (int c = 0; c < 3; ++c)
            for (int i = 0; i < 256; ++i)
                lut[c][i] = static_cast<uint8_t>(i);
        lutPending = false;
    };
    auto composeLut = [&](const uint8_t (&stage)[3][256]) {
        for (int c = 0; c < 3; ++c)
            for (int i = 0; i < 256; ++i)
                lut[c][i] = stage[c][lut[c][i]];
        lutPending = true;
    };
    auto flushLut = [&]() {
        if (!lutPending)
            return;
        const int w = img.width(), h = img.height();
        // bits() は呼び出し側で 1 回だけ取る (scanLine() の detach をワーカーで競合させない)。
        uchar *const bits = img.bits();
        const qsizetype bpl = img.bytesPerLine();
        videoeffect::parallelRows(h, 16, [&](int yStart, int yEnd) {
            for (int y = yStart; y < yEnd; ++y) {
                uint8_t *line = bits + y * bpl;
                for (int x = 0; x < w; ++x) {
                    line[x * 3 + 0] = lut[0][line[x * 3 + 0]];
                    line[x * 3 + 1] = lut[1][line[x * 3 + 1]];
                    line[x * 3 + 2] = lut[2][line[x * 3 + 2]];
                }
            }
        });
        resetLut();
    };
    // adjustTemperatureTint と同じ式のチャンネル別 LUT。
    auto composeTemperatureTint = [&](double temperature, double tint) {
        double rShift = temperature * 0.5;   // warm = +red
        double bShift = -temperature * 0.5;  // warm = -blue
        double gShift = -tint * 0.3;         // +tint = -green (magenta)
        double mShift = tint * 0.2;          // +tint = +red/blue (magenta)
        uint8_t stage[3][256];
        for (int i = 0; i < 256; ++i) {
            stage[0][i] = static_cast<uint8_t>(clamp255(i + static_cast<int>(rShift + mShift)));
            stage[1][i] = static_cast<uint8_t>(clamp255(i + static_cast<int>(gShift)));
            stage[2][i] = static_cast<uint8_t>(clamp255(i + static_cast<int>(bShift + mShift)));
        }
        composeLut(stage);
    };
    resetLut();

    if (cc.exposure != 0.0) {
        // adjustExposure と同じ式。
        double factor = std::pow(2.0, cc.exposure);
        uint8_t stage[3][256];
        for (int i = 0; i < 256; ++i)
            stage[0][i] = stage[1][i] = stage[2][i] =
                static_cast<uint8_t>(clamp255(static_cast<int>(i * factor)));
        composeLut(stage);
    }
    if (cc.brightness != 0.0 || cc.contrast != 0.0) {
        // adjustBrightnessContrast と同じ式。
        double bFactor = cc.brightness * 2.55;
        double cFactor = (100.0 + cc.contrast) / 100.0;
        cFactor *= cFactor;
        uint8_t stage[3][256];
        for (int i = 0; i < 256; ++i) {
            double v = i + bFactor;
            v = ((v / 255.0 - 0.5) * cFactor + 0.5) * 255.0;
            stage[0][i] = stage[1][i] = stage[2][i] =
                static_cast<uint8_t>(clamp255(static_cast<int>(v)));
        }
        composeLut(stage);
    }
    if (cc.highlights != 0.0 || cc.shadows != 0.0) {
        flushLut();
        adjustHighlightsShadows(img, cc.highlights, cc.shadows);
    }
    if (!hasLog && !hasWarp && cc.saturation != 0.0) {
        flushLut();
        adjustSaturation(img, cc.saturation);
    }
    if (cc.hue != 0.0) {
        flushLut();
        adjustHue(img, cc.hue);
    }
    if (!hasLog && !hasWarp && (cc.temperature != 0.0 || cc.tint != 0.0))
        composeTemperatureTint(cc.temperature, cc.tint);
    if (cc.gamma != 1.0) {
        // adjustGamma と同じ式。
        uint8_t stage[3][256];
        double invGamma = 1.0 / cc.gamma;
        for (int i = 0; i < 256; ++i)
            stage[0][i] = stage[1][i] = stage[2][i] =
                static_cast<uint8_t>(clamp255(static_cast<int>(std::pow(i / 255.0, invGamma) * 255.0)));
        composeLut(stage);
    }

    // Lift/Gamma/Gain followed by Log range wheels — must match GLSL
    // applyLiftGammaGain() and applyLogWheels().
    const bool hasOffset = cc.offsetR != 0.0 || cc.offsetG != 0.0 || cc.offsetB != 0.0;
    const bool hasLGG = hasOffset || cc.liftR != 0.0 || cc.liftG != 0.0 || cc.liftB != 0.0
                     || cc.gammaR != 0.0 || cc.gammaG != 0.0 || cc.gammaB != 0.0
                     || cc.gainR != 0.0 || cc.gainG != 0.0 || cc.gainB != 0.0;
    if (hasLGG || hasLog) {
        // Stage 2 / 3 のループ不変量 (画素ループ内と同じ式の値)。
        const double invIg[3] = {
            1.0 / std::max(std::pow(2.0, cc.gammaR), 1e-3),
            1.0 / std::max(std::pow(2.0, cc.gammaG), 1e-3),
            1.0 / std::max(std::pow(2.0, cc.gammaB), 1e-3),
        };
        const double gainFactor[3] = {
            std::pow(2.0, cc.gainR * 2.0),
            std::pow(2.0, cc.gainG * 2.0),
            std::pow(2.0, cc.gainB * 2.0),
        };
        const double lift[3] = { cc.liftR, cc.liftG, cc.liftB };
        const double offset[3] = { cc.offsetR, cc.offsetG, cc.offsetB };

        // Log 前の値はチャンネル独立なので、8bit 入力 (保留中の LUT 適用後) → double の表にする。
        double pre[3][256];
        for (int c = 0; c < 3; ++c) {
            for (int i = 0; i < 256; ++i) {
                double v = lut[c][i] / 255.0;
                if (hasLGG) {
                    // Stage 1 — Lift: additive offset (matches GLSL: color + uLift where uLift = liftR*0.5)
                    v += lift[c] * 0.5;
                    // Offset uses the same Stage 1 scale as lift: uniform across
                    // shadows and highlights, before the gamma/gain transforms.
                    if (hasOffset)
                        v += offset[c] * 0.5;
                    // Stage 2 — Gamma: internalGamma = pow(2, gammaR) — matches GPU contract
                    v = std::pow(std::max(v, 0.0), invIg[c]);
                    // Stage 3 — Gain: multiplicative scaling; matches GPU pow(2, gainR*2)
                    v *= gainFactor[c];
                }
                pre[c][i] = v;
            }
        }

        if (!hasLog) {
            uint8_t stage[3][256];
            for (int c = 0; c < 3; ++c)
                for (int i = 0; i < 256; ++i)
                    stage[c][i] = static_cast<uint8_t>(qBound(0.0, pre[c][i], 1.0) * 255.0);
            // pre は保留中の LUT を合成済みなので、置き換える。
            for (int c = 0; c < 3; ++c)
                for (int i = 0; i < 256; ++i)
                    lut[c][i] = stage[c][i];
            lutPending = true;
        } else {
            auto smoothstep = [](double edge0, double edge1, double value) {
                const double t = qBound(0.0, (value - edge0) / (edge1 - edge0), 1.0);
                return t * t * (3.0 - 2.0 * t);
            };
            const int w = img.width(), h = img.height();
            uchar *const bits = img.bits();
            const qsizetype bpl = img.bytesPerLine();
            videoeffect::parallelRows(h, 16, [&](int yStart, int yEnd) {
                for (int y = yStart; y < yEnd; ++y) {
                    uint8_t *line = bits + y * bpl;
                    for (int x = 0; x < w; ++x) {
                        double r = pre[0][line[x * 3 + 0]];
                        double g = pre[1][line[x * 3 + 1]];
                        double b = pre[2][line[x * 3 + 2]];

                        r = qBound(0.0, r, 1.0);
                        g = qBound(0.0, g, 1.0);
                        b = qBound(0.0, b, 1.0);
                        const double luminance = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                        const double wS = 1.0 - smoothstep(0.15, 0.45, luminance);
                        const double wH = smoothstep(0.55, 0.85, luminance);
                        const double wM = qBound(0.0, 1.0 - wS - wH, 1.0);
                        r += 0.5 * (wS * cc.logShadowR + wM * cc.logMidR + wH * cc.logHighR);
                        g += 0.5 * (wS * cc.logShadowG + wM * cc.logMidG + wH * cc.logHighG);
                        b += 0.5 * (wS * cc.logShadowB + wM * cc.logMidB + wH * cc.logHighB);

                        line[x * 3 + 0] = static_cast<uint8_t>(qBound(0.0, r, 1.0) * 255.0);
                        line[x * 3 + 1] = static_cast<uint8_t>(qBound(0.0, g, 1.0) * 255.0);
                        line[x * 3 + 2] = static_cast<uint8_t>(qBound(0.0, b, 1.0) * 255.0);
                    }
                }
            });
            // 保留中の LUT は pre に合成済み。
            resetLut();
        }
    }

    if (hasWarp) {
        flushLut();
        // Count branch entries, not pixels, to keep instrumentation inexpensive.
        // 回数は呼び出し側スレッドで数える (並列領域の外)。
        if (colorwarper::callsForTest < 2147483647) ++colorwarper::callsForTest;
        const int w = img.width();
        uchar *const bits = img.bits();
        const qsizetype bpl = img.bytesPerLine();
        videoeffect::parallelRows(img.height(), 16, [&](int yStart, int yEnd) {
            for (int y = yStart; y < yEnd; ++y) {
                uchar *line = bits + y * bpl;
                for (int x = 0; x < w; ++x) {
                    float r = line[3*x] / 255.0f;
                    float g = line[3*x+1] / 255.0f;
                    float b = line[3*x+2] / 255.0f;
                    colorwarper::apply(r, g, b, cc.hueSatWarp);
                    line[3*x] = static_cast<uchar>(std::clamp(r, 0.0f, 1.0f) * 255.0f + 0.5f);
                    line[3*x+1] = static_cast<uchar>(std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f);
                    line[3*x+2] = static_cast<uchar>(std::clamp(b, 0.0f, 1.0f) * 255.0f + 0.5f);
                }
            }
        });
    }

    if ((hasLog || hasWarp) && cc.saturation != 0.0) {
        flushLut();
        adjustSaturation(img, cc.saturation);
    }
    if ((hasLog || hasWarp) && (cc.temperature != 0.0 || cc.tint != 0.0))
        composeTemperatureTint(cc.temperature, cc.tint);
    flushLut();

    return img;
}

QImage VideoEffectProcessor::applyHslSecondary(const QImage &input,
                                               const HslSecondaryGrade &hsl)
{
    if (!hsl.isActive())
        return input;

    QImage img = input.convertToFormat(QImage::Format_RGBA8888);
    const double hueCenter = std::fmod(std::fmod(hsl.hueCenter, 360.0) + 360.0, 360.0);
    const double hueRange = std::clamp(hsl.hueRange, 0.0, 180.0);
    const double softness = std::clamp(hsl.softness, 0.0, 50.0);
    const double satMin = std::clamp(hsl.satMin, 0.0, 1.0);
    const double satMax = std::clamp(hsl.satMax, 0.0, 1.0);
    const double lumaMin = std::clamp(hsl.lumaMin, 0.0, 1.0);
    const double lumaMax = std::clamp(hsl.lumaMax, 0.0, 1.0);
    const double satEdge = softness * 0.01;

    const int w = img.width();
    parallelImageRows(img, [&](uchar *line, int) {
        for (int x = 0; x < w; ++x) {
            uchar *px = line + x * 4;
            const double r0 = px[0] / 255.0;
            const double g0 = px[1] / 255.0;
            const double b0 = px[2] / 255.0;

            double hh = 0.0;
            double ss = 0.0;
            double ll = 0.0;
            rgbToHsl01(r0, g0, b0, hh, ss, ll);

            double hDist = std::abs(hh * 360.0 - hueCenter);
            hDist = std::min(hDist, 360.0 - hDist);
            const double hWeight = 1.0 - smoothstepEdges(hueRange - softness,
                                                         hueRange + softness,
                                                         hDist);
            const double sWeight = smoothstepEdges(satMin - satEdge, satMin, ss)
                * (1.0 - smoothstepEdges(satMax, satMax + satEdge, ss));
            const double lWeight = smoothstepEdges(lumaMin - satEdge, lumaMin, ll)
                * (1.0 - smoothstepEdges(lumaMax, lumaMax + satEdge, ll));
            const double qMask = std::clamp(hWeight * sWeight * lWeight, 0.0, 1.0);
            if (qMask <= 0.0)
                continue;

            double r = r0 + hsl.liftR;
            double g = g0 + hsl.liftG;
            double b = b0 + hsl.liftB;
            r = std::pow(std::max(r, 0.0), 1.0 / std::max(hsl.gammaR, 1e-3));
            g = std::pow(std::max(g, 0.0), 1.0 / std::max(hsl.gammaG, 1e-3));
            b = std::pow(std::max(b, 0.0), 1.0 / std::max(hsl.gammaB, 1e-3));
            r *= hsl.gainR;
            g *= hsl.gainG;
            b *= hsl.gainB;

            const double outR = r0 + (r - r0) * qMask;
            const double outG = g0 + (g - g0) * qMask;
            const double outB = b0 + (b - b0) * qMask;
            px[0] = static_cast<uchar>(clamp255d(outR * 255.0));
            px[1] = static_cast<uchar>(clamp255d(outG * 255.0));
            px[2] = static_cast<uchar>(clamp255d(outB * 255.0));
        }
    });
    return img;
}

QImage VideoEffectProcessor::applyRgbLumaCurves(const QImage &input,
                                                const ClipCurveData &curves)
{
    if (!curves.hasCurves())
        return input;
    return applyRgbLumaCurves(input, curves.toLuts());
}

QImage VideoEffectProcessor::applyRgbLumaCurves(const QImage &input,
                                                const QVector<QVector<int>> &curves)
{
    if (curves.size() < ClipCurveData::ChannelCount)
        return input;
    if (isIdentityLut(curves[ClipCurveData::ChannelR])
        && isIdentityLut(curves[ClipCurveData::ChannelG])
        && isIdentityLut(curves[ClipCurveData::ChannelB])
        && isIdentityLut(curves[ClipCurveData::ChannelLuma])) {
        return input;
    }

    // R/G/B の曲線値は入力 byte i に対する sampleCurveLutLinear(lut, i / 255.0) を前計算する
    // (画素ごとの px / 255.0 と同じ引数なので値はビット単位で同一)。
    double rLut[256];
    double gLut[256];
    double bLut[256];
    for (int i = 0; i < 256; ++i) {
        rLut[i] = sampleCurveLutLinear(curves[ClipCurveData::ChannelR], i / 255.0);
        gLut[i] = sampleCurveLutLinear(curves[ClipCurveData::ChannelG], i / 255.0);
        bLut[i] = sampleCurveLutLinear(curves[ClipCurveData::ChannelB], i / 255.0);
    }
    // 輝度曲線は y709 が連続値なので、sampleCurveLutLinear を同じ式のまま展開する。
    // lumaTexels[i] は std::clamp(lut[i] / 255.0, 0.0, 1.0) と同じ値。
    const QVector<int> &lumaLut = curves[ClipCurveData::ChannelLuma];
    const bool lumaSampled = lumaLut.size() == 256;
    double lumaTexels[256] = {};
    if (lumaSampled) {
        for (int i = 0; i < 256; ++i)
            lumaTexels[i] = std::clamp(lumaLut[i] / 255.0, 0.0, 1.0);
    }
    const double *const lt = lumaTexels;
    const auto sampleLuma = [lt, lumaSampled](double coord01) {
        if (!lumaSampled)
            return std::clamp(coord01, 0.0, 1.0);
        const double texel = std::clamp(coord01, 0.0, 1.0) * 256.0 - 0.5;
        if (texel <= 0.0)
            return lt[0];
        if (texel >= 255.0)
            return lt[255];
        // 0 < texel < 255 なので切り捨て == floor、i0 + 1 <= 255。
        const int i0 = static_cast<int>(texel);
        const double t = texel - i0;
        const double v0 = lt[i0];
        const double v1 = lt[i0 + 1];
        return v0 + (v1 - v0) * t;
    };

    // RGBA8888 入力は複写せず新しい出力へ直接書く (alpha はそのまま写す)。
    const bool rgba = input.format() == QImage::Format_RGBA8888;
    QImage img = rgba ? QImage(input.size(), QImage::Format_RGBA8888)
                      : input.convertToFormat(QImage::Format_RGBA8888);
    if (rgba)
        copyImageMetadata(input, img);
    const int w = img.width();
    uchar *const dstBits = img.bits();
    const qsizetype dstBpl = img.bytesPerLine();
    const uchar *const srcBits = rgba ? input.constBits() : dstBits;
    const qsizetype srcBpl = rgba ? input.bytesPerLine() : dstBpl;
    videoeffect::parallelRows(img.height(), 16, [&](int yStart, int yEnd) {
        for (int y = yStart; y < yEnd; ++y) {
            const uchar *s = srcBits + y * srcBpl;
            uchar *d = dstBits + y * dstBpl;
            for (int x = 0; x < w; ++x) {
                const uchar *sp = s + x * 4;
                uchar *px = d + x * 4;
                double r = rLut[sp[0]];
                double g = gLut[sp[1]];
                double b = bLut[sp[2]];
                const uchar alpha = sp[3];

                const double y709 = std::clamp(0.299 * r + 0.587 * g + 0.114 * b,
                                               0.0, 1.0);
                const double yCurved = sampleLuma(y709);
                const double dy = yCurved - y709;
                r += dy;
                g += dy;
                b += dy;

                px[0] = static_cast<uchar>(clamp255d(r * 255.0));
                px[1] = static_cast<uchar>(clamp255d(g * 255.0));
                px[2] = static_cast<uchar>(clamp255d(b * 255.0));
                px[3] = alpha;
            }
        }
    });
    return img;
}

void VideoEffectProcessor::adjustBrightnessContrast(QImage &img, double brightness, double contrast)
{
    uint8_t lut[256];
    double bFactor = brightness * 2.55;
    double cFactor = (100.0 + contrast) / 100.0;
    cFactor *= cFactor;

    for (int i = 0; i < 256; ++i) {
        double v = i + bFactor;
        v = ((v / 255.0 - 0.5) * cFactor + 0.5) * 255.0;
        lut[i] = static_cast<uint8_t>(clamp255(static_cast<int>(v)));
    }

    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        int bytes = img.width() * 3;
        for (int x = 0; x < bytes; ++x)
            line[x] = lut[line[x]];
    }
}

void VideoEffectProcessor::adjustSaturation(QImage &img, double saturation)
{
    double factor = (saturation + 100.0) / 100.0;
    const int w = img.width();
    parallelImageRows(img, [&](uchar *line, int) {
        for (int x = 0; x < w; ++x) {
            int idx = x * 3;
            int r = line[idx], g = line[idx + 1], b = line[idx + 2];
            double lum = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            line[idx]     = clamp255d(lum + factor * (r - lum));
            line[idx + 1] = clamp255d(lum + factor * (g - lum));
            line[idx + 2] = clamp255d(lum + factor * (b - lum));
        }
    });
}

void VideoEffectProcessor::adjustHue(QImage &img, double hue)
{
    double rad = hue * M_PI / 180.0;
    double cosA = std::cos(rad);
    double sinA = std::sin(rad);

    // Rotation matrix for hue shift in RGB space (Pregibon method)
    double m00 = 0.213 + 0.787 * cosA - 0.213 * sinA;
    double m01 = 0.213 - 0.213 * cosA + 0.143 * sinA;
    double m02 = 0.213 - 0.213 * cosA - 0.787 * sinA;
    double m10 = 0.715 - 0.715 * cosA - 0.715 * sinA;
    double m11 = 0.715 + 0.285 * cosA + 0.140 * sinA;
    double m12 = 0.715 - 0.715 * cosA + 0.715 * sinA;
    double m20 = 0.072 - 0.072 * cosA + 0.928 * sinA;
    double m21 = 0.072 - 0.072 * cosA - 0.283 * sinA;
    double m22 = 0.072 + 0.928 * cosA + 0.072 * sinA;

    const int w = img.width();
    parallelImageRows(img, [&](uchar *line, int) {
        for (int x = 0; x < w; ++x) {
            int idx = x * 3;
            double r = line[idx], g = line[idx + 1], b = line[idx + 2];
            line[idx]     = clamp255d(m00 * r + m10 * g + m20 * b);
            line[idx + 1] = clamp255d(m01 * r + m11 * g + m21 * b);
            line[idx + 2] = clamp255d(m02 * r + m12 * g + m22 * b);
        }
    });
}

void VideoEffectProcessor::adjustTemperatureTint(QImage &img, double temperature, double tint)
{
    double rShift = temperature * 0.5;   // warm = +red
    double bShift = -temperature * 0.5;  // warm = -blue
    double gShift = -tint * 0.3;         // +tint = -green (magenta)
    double mShift = tint * 0.2;          // +tint = +red/blue (magenta)

    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        for (int x = 0; x < img.width(); ++x) {
            int idx = x * 3;
            line[idx]     = clamp255(line[idx]     + static_cast<int>(rShift + mShift));
            line[idx + 1] = clamp255(line[idx + 1] + static_cast<int>(gShift));
            line[idx + 2] = clamp255(line[idx + 2] + static_cast<int>(bShift + mShift));
        }
    }
}

void VideoEffectProcessor::adjustGamma(QImage &img, double gamma)
{
    uint8_t lut[256];
    double invGamma = 1.0 / gamma;
    for (int i = 0; i < 256; ++i)
        lut[i] = clamp255(static_cast<int>(std::pow(i / 255.0, invGamma) * 255.0));

    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        int bytes = img.width() * 3;
        for (int x = 0; x < bytes; ++x)
            line[x] = lut[line[x]];
    }
}

void VideoEffectProcessor::adjustHighlightsShadows(QImage &img, double highlights, double shadows)
{
    double hFactor = highlights / 100.0;
    double sFactor = shadows / 100.0;

    const int w = img.width();
    parallelImageRows(img, [&](uchar *line, int) {
        for (int x = 0; x < w; ++x) {
            int idx = x * 3;
            int r = line[idx], g = line[idx + 1], b = line[idx + 2];
            double lum = (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255.0;

            // Smooth weight: highlights affect bright pixels, shadows affect dark
            double hWeight = lum * lum;            // stronger for brighter
            double sWeight = (1.0 - lum) * (1.0 - lum); // stronger for darker

            double adjust = hFactor * hWeight * 100.0 + sFactor * sWeight * 100.0;
            line[idx]     = clamp255(r + static_cast<int>(adjust));
            line[idx + 1] = clamp255(g + static_cast<int>(adjust));
            line[idx + 2] = clamp255(b + static_cast<int>(adjust));
        }
    });
}

void VideoEffectProcessor::adjustExposure(QImage &img, double exposure)
{
    double factor = std::pow(2.0, exposure);
    uint8_t lut[256];
    for (int i = 0; i < 256; ++i)
        lut[i] = clamp255(static_cast<int>(i * factor));

    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        int bytes = img.width() * 3;
        for (int x = 0; x < bytes; ++x)
            line[x] = lut[line[x]];
    }
}

// ===== Video Effect Processing =====

namespace {
thread_local bool safeLeaveColorEnabled = true;
thread_local int safeLeaveColorCalls = 0;

double safeUnit(double value, double fallback)
{
    return std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : fallback;
}

QImage applySafeLeaveColor(const QImage &input, const VideoEffect &effect)
{
    if (!safeLeaveColorEnabled || input.isNull()) return input;
    videoeffect::recordSafeLeaveColorInvocation();
    const bool broadcast = effect.type == VideoEffectType::BroadcastSafe;
    if (broadcast && effect.param1 >= 0.5) return input; // Already 8-bit RGB.
    const double amount = safeUnit(effect.param2, 1.0);
    if (!broadcast && amount == 0.0) return input;
    const double tolerance = safeUnit(effect.param1, 0.15) * 180.0;
    const double targetHue = std::max(0.0, double(effect.keyColor.hsvHueF()) * 360.0);
    QImage result = argb32Copy(input);
    const int w = result.width();
    parallelImageRows(result, [&](uchar *line, int) {
        auto *row = reinterpret_cast<QRgb *>(line);
        for (int x = 0; x < w; ++x) {
            const QRgb pixel = row[x];
            if (broadcast) {
                // Full-scale BT.709 Y'CbCr code values: clamp, don't rescale
                // the entire image into studio range (legal pixels stay intact).
                const double luma = luma709(qRed(pixel), qGreen(pixel), qBlue(pixel));
                const double cb = (qBlue(pixel) - luma) / 1.8556;
                const double cr = (qRed(pixel) - luma) / 1.5748;
                const double limit = 112.0 * amount;
                const double Y = std::clamp(luma, 16.0, 235.0);
                const double Cb = std::clamp(cb, -limit, limit);
                const double Cr = std::clamp(cr, -limit, limit);
                if (Y == luma && Cb == cb && Cr == cr) continue;
                const double r = Y + 1.5748 * Cr;
                const double b = Y + 1.8556 * Cb;
                const double g = (Y - 0.2126 * r - 0.0722 * b) / 0.7152;
                row[x] = qRgba(clamp255d(r), clamp255d(g), clamp255d(b), qAlpha(pixel));
            } else {
                const QColor color = QColor::fromRgba(pixel);
                if (color.hsvSaturationF() == 0.0) continue;
                const double distance = std::abs(double(color.hsvHueF()) * 360.0 - targetHue);
                if (std::min(distance, 360.0 - distance) <= tolerance) continue;
                const QColor muted = QColor::fromHsvF(color.hsvHueF(),
                    color.hsvSaturationF() * (1.0 - amount), color.valueF());
                row[x] = qRgba(muted.red(), muted.green(), muted.blue(), qAlpha(pixel));
            }
        }
    });
    return result;
}
} // namespace

bool videoeffect::safeLeaveColorEnabledForTest() { return safeLeaveColorEnabled; }
void videoeffect::recordSafeLeaveColorInvocation()
{
    if (safeLeaveColorCalls < 2147483647) ++safeLeaveColorCalls;
}

void VideoEffectProcessor::setSafeLeaveColorEnabledForTesting(bool enabled)
{
    safeLeaveColorEnabled = enabled;
    safeLeaveColorCalls = 0;
}

int VideoEffectProcessor::safeLeaveColorInvocationCountForTesting()
{
    return safeLeaveColorCalls;
}

namespace {
thread_local bool effectMaskDisabled = false;
thread_local int effectMaskCalls = 0;
}

void VideoEffectProcessor::setEffectMaskDisabledForTesting(bool disabled)
{
    effectMaskDisabled = disabled;
    effectMaskCalls = 0;
}

int VideoEffectProcessor::effectMaskInvocationCountForTesting() { return effectMaskCalls; }

QImage VideoEffectProcessor::blendEffectMask(const QImage &before, const QImage &after,
                                             const VideoEffect &effect)
{
    if (effectMaskDisabled || !effect.hasActiveEffectMask() || before.isNull()
        || after.isNull() || before.size() != after.size()) return after;
    ++effectMaskCalls;
    QVector<Mask> masks = effect.mask.masks();
    const double w = before.width(), h = before.height(), shortSide = qMin(w, h);
    for (Mask &mask : masks) {
        mask.rect = QRectF(mask.rect.x() * w, mask.rect.y() * h,
                           mask.rect.width() * w, mask.rect.height() * h);
        for (QPointF &point : mask.points)
            point = QPointF(point.x() * w, point.y() * h);
        mask.feather.amount *= shortSide;
        mask.expansion *= shortSide;
    }
    const QImage coverage = MaskSystem::generateMaskImage(masks, before.size());

    // RGBA8888 / RGB888 / ARGB32 は複写せず行ごとに RGBA の並びで読む。
    auto readable = [](const QImage &image) {
        switch (image.format()) {
        case QImage::Format_RGBA8888:
        case QImage::Format_RGB888:
        case QImage::Format_ARGB32:
            return image;
        default:
            return image.convertToFormat(QImage::Format_RGBA8888);
        }
    };
    const QImage base = readable(before);
    const QImage over = readable(after);
    const int width = before.width();
    auto rgbaRow = [width](const QImage &image, int y, std::vector<uchar> &scratch) -> const uchar * {
        const uchar *p = image.constScanLine(y);
        if (image.format() == QImage::Format_RGBA8888)
            return p;
        scratch.resize(static_cast<std::size_t>(width) * 4);
        uchar *const out = scratch.data();
        if (image.format() == QImage::Format_RGB888) {
            for (int x = 0; x < width; ++x) {
                out[4 * x] = p[3 * x];
                out[4 * x + 1] = p[3 * x + 1];
                out[4 * x + 2] = p[3 * x + 2];
                out[4 * x + 3] = 255;
            }
        } else {
            const QRgb *argb = reinterpret_cast<const QRgb *>(p);
            for (int x = 0; x < width; ++x) {
                out[4 * x] = static_cast<uchar>(qRed(argb[x]));
                out[4 * x + 1] = static_cast<uchar>(qGreen(argb[x]));
                out[4 * x + 2] = static_cast<uchar>(qBlue(argb[x]));
                out[4 * x + 3] = static_cast<uchar>(qAlpha(argb[x]));
            }
        }
        return out;
    };

    QImage result(before.size(), QImage::Format_RGBA8888);
    copyImageMetadata(before, result);
    uchar *const bits = result.bits();
    const qsizetype bpl = result.bytesPerLine();
    videoeffect::parallelRows(result.height(), 16, [&](int yStart, int yEnd) {
        std::vector<uchar> baseScratch, overScratch;
        for (int y = yStart; y < yEnd; ++y) {
            uchar *dst = bits + y * bpl;
            const uchar *under = rgbaRow(base, y, baseScratch);
            const uchar *src = rgbaRow(over, y, overScratch);
            const uchar *alpha = coverage.constScanLine(y);
            for (int x = 0; x < width; ++x)
                for (int c = 0; c < 4; ++c)
                    dst[4*x+c] = (under[4*x+c] * (255-alpha[x]) + src[4*x+c] * alpha[x] + 127) / 255;
        }
    });
    return result;
}

QImage VideoEffectProcessor::applyEffect(const QImage &input, const VideoEffect &effect)
{
    if (!effect.enabled || effect.type == VideoEffectType::None) return input;

    if (!effectMaskDisabled && effect.hasActiveEffectMask() && !input.isNull()) {
        VideoEffect unmasked = effect;
        unmasked.mask = MaskSystem();
        return blendEffectMask(input, applyEffect(input, unmasked), effect);
    }

    switch (effect.type) {
    case VideoEffectType::BroadcastSafe:
    case VideoEffectType::LeaveColor: return applySafeLeaveColor(input, effect);
    case VideoEffectType::WarpWave: return applyWarpWave(input, effect);
    case VideoEffectType::WarpRipple: return applyWarpRipple(input, effect);
    case VideoEffectType::WarpSpherize: return applyWarpSpherize(input, effect);
    case VideoEffectType::WarpFisheye: return applyWarpFisheye(input, effect);
    case VideoEffectType::WarpPinch: return applyWarpPinch(input, effect);
    case VideoEffectType::Blur:      return applyBlur(input, effect.param1);
    case VideoEffectType::Sharpen:   return applySharpen(input, effect.param1);
    case VideoEffectType::Mosaic:    return applyMosaic(input, effect.param1);
    case VideoEffectType::LumaKey: return applyLumaKey(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::ColorKey: return applyColorKey(input, effect.keyColor, effect.param1, effect.param2);
    case VideoEffectType::ChromaKey: return applyChromaKey(input, effect.keyColor, effect.param1, effect.param2);
    case VideoEffectType::Vignette:  return applyVignette(input, effect.param1, effect.param2);
    case VideoEffectType::Sepia:     return applySepia(input, effect.param1);
    case VideoEffectType::Grayscale: return applyGrayscale(input);
    case VideoEffectType::Invert:    return applyInvert(input);
    case VideoEffectType::Noise:          return applyNoise(input, effect.param1);
    case VideoEffectType::DisplacementMap: return applyDisplacementMap(input, effect.param1, effect.param2, static_cast<int>(effect.param3));
    case VideoEffectType::FractalNoiseGen: return applyFractalNoise(input, effect.param1, static_cast<int>(effect.param2), effect.param3);
    case VideoEffectType::GaussianBlur: return applyGaussianBlur(input, effect.param1);
    case VideoEffectType::DirectionalBlur: return applyDirectionalBlur(input, effect.param1, effect.param2);
    case VideoEffectType::RadialBlur: return applyRadialBlur(input, effect.param1, static_cast<int>(effect.param2));
    case VideoEffectType::Glow: return applyGlow(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::FindEdges: return applyFindEdges(input, effect.param1);
    case VideoEffectType::Emboss: return applyEmboss(input, effect.param1, effect.param2);
    case VideoEffectType::Posterize: return applyPosterize(input, effect.param1);
    case VideoEffectType::Threshold: return applyThreshold(input, effect.param1);
    case VideoEffectType::Solarize: return applySolarize(input, effect.param1);
    case VideoEffectType::Levels: return applyLevels(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::Tint: return applyTint(input, effect.param1, effect.keyColor);
    case VideoEffectType::BlackWhite: return applyBlackWhite(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::Exposure: return applyExposureEffect(input, effect.param1);
    case VideoEffectType::HueSaturation: return applyHueSaturation(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::RGBSplit: return applyRGBSplit(input, effect.param1, effect.param2);
    case VideoEffectType::WaveWarp: return applyWaveWarp(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::Ripple: return applyRipple(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::GlitchVHS: return applyGlitchVHS(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::GradientRamp: return applyGradientRamp(input, static_cast<int>(effect.param1), effect.param2, effect.param3, effect.keyColor);
    case VideoEffectType::Fill: return applyFill(input, effect.keyColor, effect.param1);
    case VideoEffectType::Bloom: return applyBloom(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::Scanlines: return applyScanlines(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::Halftone: return applyHalftone(input, effect.param1, effect.param2);
    case VideoEffectType::Curves: return applyCurves(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::ChannelMixer: return applyChannelMixer(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::Vibrance: return applyVibrance(input, effect.param1);
    case VideoEffectType::PhotoFilter: return applyPhotoFilter(input, effect.keyColor, effect.param1);
    case VideoEffectType::Tritone: return applyTritone(input, effect.keyColor, effect.param1);
    case VideoEffectType::BrightnessContrast: return applyBrightnessContrastEffect(input, effect.param1, effect.param2);
    case VideoEffectType::Bulge: return applyBulge(input, effect.param1, effect.param2);
    case VideoEffectType::Twirl: return applyTwirl(input, effect.param1, effect.param2);
    case VideoEffectType::Flip: return applyFlip(input, static_cast<int>(std::round(
        std::isfinite(effect.param1) ? std::clamp(effect.param1, 0.0, 2.0) : 0.0)));
    case VideoEffectType::Mirror: return applyMirror(input, static_cast<int>(std::round(effect.param1)));
    case VideoEffectType::PolarCoordinates: return applyPolarCoordinates(input, static_cast<int>(std::round(effect.param1)), effect.param2);
    case VideoEffectType::MotionTile: return applyMotionTile(input,
                                                             static_cast<int>(std::round(effect.param1)),
                                                             static_cast<int>(std::round(effect.param2)),
                                                             std::round(effect.param3) != 0.0);
    case VideoEffectType::CornerPinSimple: return applyCornerPinSimple(input, effect.param1, effect.param2);
    case VideoEffectType::LogToRec709: return applyLogToRec709(input, effect);
    case VideoEffectType::LensDistortion: return applyLensDistortion(input, effect);
    case VideoEffectType::FilmGrain: return applyFilmGrain(
        input, effect.param1, static_cast<int>(std::round(effect.param2)),
        effect.param3, effect.keyColor.red() != 0);
    case VideoEffectType::RollingShutterRepair: // CPU temporal SSOT in tlrender.
    case VideoEffectType::Echo:
        // Echo needs random-access source frames and is therefore composed by
        // TimelineFrameRenderer. The single-frame CPU effect remains a no-op.
        return input;
    default: return input;
    }
}

QImage VideoEffectProcessor::applyEffectStack(const QImage &input, const ColorCorrection &cc,
                                               const QVector<VideoEffect> &effects)
{
    QImage result = applyColorCorrection(input, cc);
    for (const auto &effect : effects)
        result = applyEffect(result, effect);
    return result;
}

// --- Box blur (applied N times for Gaussian approximation) ---
QImage VideoEffectProcessor::applyBlur(const QImage &input, double radius)
{
    // RGBA8888 は最初の横パスで直接読むので、RGB888 への複写は作らない。
    const bool rgba = input.format() == QImage::Format_RGBA8888;
    QImage img = rgba ? QImage(input.size(), QImage::Format_RGB888)
                      : input.convertToFormat(QImage::Format_RGB888);
    if (rgba)
        copyImageMetadata(input, img);
    int r = qMax(1, static_cast<int>(radius));
    int w = img.width(), h = img.height();
    if (w <= 0 || h <= 0)
        return img;
    QImage tmp(w, h, QImage::Format_RGB888);
    const int count = 2 * r + 1;
    const int rowLen = w * 3;
    // 書き込み先の先頭は呼び出し側で取る (scanLine() の detach をワーカーで競合させない)。
    uchar *const imgBits = img.bits();
    const qsizetype imgBpl = img.bytesPerLine();
    uchar *const tmpBits = tmp.bits();
    const qsizetype tmpBpl = tmp.bytesPerLine();

    // 3-pass box blur approximates Gaussian.
    // 各パスは端クランプした窓の整数和を移動和で求める (O(W·H))。和は整数なので
    // 窓ごとに再集計する場合と完全に一致し、各パス後の整数除算も同一。
    for (int pass = 0; pass < 3; ++pass) {
        // Horizontal pass: 窓 [x-r, x+r] (クランプ) の和
        // 初期窓 = (r+1)*p[0] + Σ_{k=1..r} p[min(k, w-1)]
        const int innerX = qMin(r, w - 1);
        const int tailX = r - innerX;
        const bool fromInput = rgba && pass == 0;
        const uchar *const inBits = fromInput ? input.constBits() : imgBits;
        const qsizetype inBpl = fromInput ? input.bytesPerLine() : imgBpl;
        const int step = fromInput ? 4 : 3;
        videoeffect::parallelRows(h, 16, [&](int yStart, int yEnd) {
            for (int y = yStart; y < yEnd; ++y) {
                const uint8_t *src = inBits + y * inBpl;
                uint8_t *dst = tmpBits + y * tmpBpl;
                int rSum = (r + 1) * src[0];
                int gSum = (r + 1) * src[1];
                int bSum = (r + 1) * src[2];
                for (int k = 1; k <= innerX; ++k) {
                    rSum += src[k * step];
                    gSum += src[k * step + 1];
                    bSum += src[k * step + 2];
                }
                const int last = (w - 1) * step;
                rSum += tailX * src[last];
                gSum += tailX * src[last + 1];
                bSum += tailX * src[last + 2];
                for (int x = 0; x < w; ++x) {
                    dst[x * 3]     = static_cast<uint8_t>(rSum / count);
                    dst[x * 3 + 1] = static_cast<uint8_t>(gSum / count);
                    dst[x * 3 + 2] = static_cast<uint8_t>(bSum / count);
                    const int outX = qBound(0, x - r, w - 1) * step;
                    const int inX = qBound(0, x + 1 + r, w - 1) * step;
                    rSum += src[inX] - src[outX];
                    gSum += src[inX + 1] - src[outX + 1];
                    bSum += src[inX + 2] - src[outX + 2];
                }
            }
        });
        // Vertical pass: 列ごとの和を行方向に移動させる。
        // チャンク先頭行 y0 の窓和 Σ_{k=-r..r} tmp[clamp(y0+k)] を整数で直接求めてから移動させる。
        // 整数和なので先頭行 0 から移動させてきた場合と完全に一致する。
        videoeffect::parallelRows(h, 16, [&](int yStart, int yEnd) {
            std::vector<int> colSum(static_cast<std::size_t>(rowLen), 0);
            // 窓 [yStart-r, yStart+r] をクランプしたときの各ソース行の重複数。
            const long long lo = static_cast<long long>(yStart) - r;
            const long long hi = static_cast<long long>(yStart) + r;
            const long long firstMid = std::max<long long>(lo, 1);
            const long long lastMid = std::min<long long>(hi, h - 2);
            long long topCount = 0;    // クランプで行 0 になる数
            long long bottomCount = 0; // クランプで行 h-1 になる数
            if (h == 1) {
                topCount = count;
            } else {
                topCount = std::max<long long>(0, std::min<long long>(hi, 0) - lo + 1);
                bottomCount = std::max<long long>(0, hi - std::max<long long>(lo, h - 1) + 1);
            }
            if (topCount > 0) {
                const uint8_t *row = tmpBits;
                const int m = static_cast<int>(topCount);
                for (int i = 0; i < rowLen; ++i)
                    colSum[i] += m * row[i];
            }
            if (bottomCount > 0) {
                const uint8_t *row = tmpBits + (h - 1) * tmpBpl;
                const int m = static_cast<int>(bottomCount);
                for (int i = 0; i < rowLen; ++i)
                    colSum[i] += m * row[i];
            }
            for (long long sy = firstMid; sy <= lastMid; ++sy) {
                const uint8_t *row = tmpBits + static_cast<qsizetype>(sy) * tmpBpl;
                for (int i = 0; i < rowLen; ++i)
                    colSum[i] += row[i];
            }
            for (int y = yStart; y < yEnd; ++y) {
                uint8_t *dstLine = imgBits + y * imgBpl;
                for (int i = 0; i < rowLen; ++i)
                    dstLine[i] = static_cast<uint8_t>(colSum[i] / count);
                const uint8_t *outRow = tmpBits + qBound(0, y - r, h - 1) * tmpBpl;
                const uint8_t *inRow = tmpBits + qBound(0, y + 1 + r, h - 1) * tmpBpl;
                for (int i = 0; i < rowLen; ++i)
                    colSum[i] += inRow[i] - outRow[i];
            }
        });
    }
    return img;
}

// Step は入力の 1 画素の byte 数。コンパイル時定数にして内側ループの番地計算を固定する。
template <int Step>
static void sharpenRows(const QImage &source, QImage &img, double amount)
{
    const int w = source.width(), h = source.height();
    // Unsharp mask: original + amount * (original - blur)
    parallelImageRows(img, [&](uchar *dst, int y) {
        const uchar *curr = source.constScanLine(y);
        if constexpr (Step == 3) {
            std::memcpy(dst, curr, static_cast<std::size_t>(w) * 3);
        } else {
            for (int x = 0; x < w; ++x) {
                dst[x * 3] = curr[x * Step];
                dst[x * 3 + 1] = curr[x * Step + 1];
                dst[x * 3 + 2] = curr[x * Step + 2];
            }
        }
        if (y == 0 || y == h - 1)
            return;
        const uchar *prev = source.constScanLine(y - 1);
        const uchar *next = source.constScanLine(y + 1);
        for (int x = 1; x < w - 1; ++x) {
            for (int c = 0; c < 3; ++c) {
                const int idx = x * Step + c;
                // 3x3 Laplacian kernel center
                int center = curr[idx] * 5
                    - prev[idx] - next[idx]
                    - curr[idx - Step] - curr[idx + Step];
                double v = curr[idx] + amount * (center - curr[idx]) * 0.25;
                dst[x * 3 + c] = static_cast<uint8_t>(clamp255d(v));
            }
        }
    });
}

QImage VideoEffectProcessor::applySharpen(const QImage &input, double amount)
{
    if (!std::isfinite(amount))
        return input;
    const bool rgba = input.format() == QImage::Format_RGBA8888;
    // 近傍は元画素を参照するので、入力は読み取り専用にして別の出力へ書く。
    const QImage source = rgba ? input : input.convertToFormat(QImage::Format_RGB888);
    const int w = source.width(), h = source.height();
    if (w < 3 || h < 3)
        return rgba ? rgb888Copy(input) : source;

    QImage img(w, h, QImage::Format_RGB888);
    copyImageMetadata(source, img);
    if (rgba)
        sharpenRows<4>(source, img, amount);
    else
        sharpenRows<3>(source, img, amount);
    return img;
}

QImage VideoEffectProcessor::applyMosaic(const QImage &input, double blockSize)
{
    QImage img = rgb888Copy(input);
    int bs = qMax(2, static_cast<int>(blockSize));
    int w = img.width(), h = img.height();

    // ブロック行は互いに独立なので、ブロック行単位で並列化する。
    const int blockRows = h / bs + (h % bs != 0 ? 1 : 0);
    uchar *const bits = img.bits();
    const qsizetype bpl = img.bytesPerLine();
    videoeffect::parallelRows(blockRows, qMax(1, 16 / bs), [&](int rowStart, int rowEnd) {
        for (int row = rowStart; row < rowEnd; ++row) {
            const int by = row * bs;
            const int endY = by + qMin(bs, h - by);
            for (int bx = 0; bx < w; bx += bs) {
                int rSum = 0, gSum = 0, bSum = 0, count = 0;
                int endX = qMin(bx + bs, w);

                for (int y = by; y < endY; ++y) {
                    const uint8_t *line = bits + y * bpl;
                    for (int x = bx; x < endX; ++x) {
                        rSum += line[x * 3];
                        gSum += line[x * 3 + 1];
                        bSum += line[x * 3 + 2];
                        ++count;
                    }
                }

                uint8_t avgR = rSum / count, avgG = gSum / count, avgB = bSum / count;
                for (int y = by; y < endY; ++y) {
                    uint8_t *line = bits + y * bpl;
                    for (int x = bx; x < endX; ++x) {
                        line[x * 3] = avgR;
                        line[x * 3 + 1] = avgG;
                        line[x * 3 + 2] = avgB;
                    }
                }
            }
        }
    });
    return img;
}

namespace {
thread_local bool keyersEnabledForTesting = true;
thread_local int keyersCallsForTesting = 0;

double keyerBound(double value, double maximum)
{
    return std::isfinite(value) ? qBound(0.0, value, maximum) : 0.0;
}
}

bool videoeffect::keyersEnabledForTest()
{
    return keyersEnabledForTesting;
}

void videoeffect::recordKeyerInvocation()
{
    if (keyersCallsForTesting < INT_MAX) ++keyersCallsForTesting;
}

void VideoEffectProcessor::setKeyersEnabledForTesting(bool enabled)
{
    keyersEnabledForTesting = enabled;
    keyersCallsForTesting = 0;
}

int VideoEffectProcessor::keyersInvocationCountForTesting()
{
    return keyersCallsForTesting;
}

QImage VideoEffectProcessor::applyLumaKey(const QImage &input, double lower,
                                         double upper, double softness)
{
    if (!keyersEnabledForTesting || input.isNull()) return input;
    videoeffect::recordKeyerInvocation();
    lower = keyerBound(lower, 1.0);
    upper = keyerBound(upper, 1.0);
    if (lower > upper) std::swap(lower, upper);
    softness = keyerBound(softness, 0.5);
    QImage img = argb32Copy(input);
    const int w = img.width();
    parallelImageRows(img, [&](uchar *bytes, int) {
        auto *line = reinterpret_cast<QRgb *>(bytes);
        for (int x = 0; x < w; ++x) {
            const QRgb pixel = line[x];
            const double luma = luma709(qRed(pixel), qGreen(pixel), qBlue(pixel)) / 255.0;
            const double distance = luma < lower ? lower - luma : (luma > upper ? luma - upper : 0.0);
            const double alpha = distance == 0.0 ? 0.0
                : (softness > 0.0 ? qMin(1.0, distance / softness) : 1.0);
            line[x] = qRgba(qRed(pixel), qGreen(pixel), qBlue(pixel),
                            clamp255d(qAlpha(pixel) * alpha));
        }
    });
    return img;
}

QImage VideoEffectProcessor::applyColorKey(const QImage &input, QColor color,
                                          double tolerance, double softness)
{
    if (!keyersEnabledForTesting || input.isNull()) return input;
    videoeffect::recordKeyerInvocation();
    tolerance = keyerBound(tolerance, 1.0);
    softness = keyerBound(softness, 0.5);
    QImage img = argb32Copy(input);
    const int w = img.width();
    parallelImageRows(img, [&](uchar *bytes, int) {
        auto *line = reinterpret_cast<QRgb *>(bytes);
        for (int x = 0; x < w; ++x) {
            const QRgb pixel = line[x];
            const double r = (qRed(pixel) - color.red()) / 255.0;
            const double g = (qGreen(pixel) - color.green()) / 255.0;
            const double b = (qBlue(pixel) - color.blue()) / 255.0;
            const double distance = std::sqrt((r*r + g*g + b*b) / 3.0);
            const double alpha = distance <= tolerance ? 0.0
                : (softness > 0.0 ? qMin(1.0, (distance - tolerance) / softness) : 1.0);
            line[x] = qRgba(qRed(pixel), qGreen(pixel), qBlue(pixel),
                            clamp255d(qAlpha(pixel) * alpha));
        }
    });
    return img;
}

QImage VideoEffectProcessor::applyChromaKey(const QImage &input, QColor keyColor,
                                             double tolerance, double softness)
{
    QImage img = argb32Copy(input);
    int kr = keyColor.red(), kg = keyColor.green(), kb = keyColor.blue();
    const int w = img.width();

    parallelImageRows(img, [&](uchar *bytes, int) {
        QRgb *line = reinterpret_cast<QRgb*>(bytes);
        for (int x = 0; x < w; ++x) {
            int r = qRed(line[x]), g = qGreen(line[x]), b = qBlue(line[x]);
            double dist = std::sqrt((r - kr) * (r - kr) + (g - kg) * (g - kg) + (b - kb) * (b - kb));

            if (dist < tolerance) {
                line[x] = qRgba(r, g, b, 0); // fully transparent
            } else if (dist < tolerance + softness) {
                double alpha = (dist - tolerance) / softness;
                line[x] = qRgba(r, g, b, static_cast<int>(alpha * 255));
            }
        }
    });
    return img;
}

QImage VideoEffectProcessor::applyVignette(const QImage &input, double intensity, double radius)
{
    int w = input.width(), h = input.height();
    double cx = w * 0.5, cy = h * 0.5;
    double maxDist = std::sqrt(cx * cx + cy * cy);

    return mapRgb888(input, [&](const uchar *s, uchar *d, int x, int y) {
        double dist = std::sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
        double normDist = dist / maxDist;
        double vignette = 1.0;
        if (normDist > radius) {
            double t = (normDist - radius) / (1.0 - radius);
            vignette = 1.0 - intensity * t * t;
            vignette = qMax(0.0, vignette);
        }
        d[0] = clamp255d(s[0] * vignette);
        d[1] = clamp255d(s[1] * vignette);
        d[2] = clamp255d(s[2] * vignette);
    });
}

QImage VideoEffectProcessor::applySepia(const QImage &input, double intensity)
{
    return mapRgb888(input, [&](const uchar *s, uchar *d, int, int) {
        int r = s[0], g = s[1], b = s[2];

        int sr = clamp255(static_cast<int>(r * 0.393 + g * 0.769 + b * 0.189));
        int sg = clamp255(static_cast<int>(r * 0.349 + g * 0.686 + b * 0.168));
        int sb = clamp255(static_cast<int>(r * 0.272 + g * 0.534 + b * 0.131));

        d[0] = clamp255d(r + intensity * (sr - r));
        d[1] = clamp255d(g + intensity * (sg - g));
        d[2] = clamp255d(b + intensity * (sb - b));
    });
}

QImage VideoEffectProcessor::applyGrayscale(const QImage &input)
{
    return mapRgb888(input, [](const uchar *s, uchar *d, int, int) {
        uint8_t gray = static_cast<uint8_t>(0.2126 * s[0] + 0.7152 * s[1] + 0.0722 * s[2]);
        d[0] = d[1] = d[2] = gray;
    });
}

QImage VideoEffectProcessor::applyInvert(const QImage &input)
{
    return mapRgb888(input, [](const uchar *s, uchar *d, int, int) {
        d[0] = 255 - s[0];
        d[1] = 255 - s[1];
        d[2] = 255 - s[2];
    });
}

QImage VideoEffectProcessor::applyNoise(const QImage &input, double amount)
{
    // Stateless RGB samples keep preview, export and GPU fallback in sync.
    const int a = int(std::clamp(amount, 0.0, 100.0));
    return mapRgb888(input, [a](const uchar *src, uchar *dst, int x, int y) {
        const quint32 base = quint32(x) * 0x9e3779b9u ^ quint32(y) * 0x85ebca6bu;
        for (int c = 0; c < 3; ++c) {
            const quint32 sample = grainHash(base ^ (c * 256u + src[c]));
            dst[c] = clamp255(src[c] + int(sample % (2 * a + 1)) - a);
        }
    });
}

QImage VideoEffectProcessor::applyDisplacementMap(const QImage &input, double hAmt, double vAmt, int mode)
{
    // Identity fast-path: the input itself, alpha included.
    if (hAmt == 0.0 && vAmt == 0.0)
        return input;

    int w = input.width(), h = input.height();
    // US-1301: displace ARGB32 so the source alpha moves with RGB (the map
    // still comes from the RGB888 values, as before).
    const ArgbSource argb(input);

    // Build or obtain the displacement map
    QImage mapImg;
    if (mode == 1) {
        // Use the image's own luminance as the map
        mapImg = rgb888Copy(input);
        parallelImageRows(mapImg, [&](uchar *line, int) {
            for (int x = 0; x < w; ++x) {
                int idx = x * 3;
                uint8_t lum = static_cast<uint8_t>(
                    0.2126 * line[idx] + 0.7152 * line[idx + 1] + 0.0722 * line[idx + 2]);
                line[idx] = line[idx + 1] = line[idx + 2] = lum;
            }
        });
    } else {
        // Generate procedural fractal noise map (mode == 0)
        FractalNoise::Params p;
        p.kind = FractalNoise::FractalKind::FBm;
        p.octaves = 5;
        p.lacunarity = 2.0;
        p.gain = 0.5;
        p.frequency = 4.0;
        p.seed = 1337;
        mapImg = FractalNoise::render(QSize(w, h), 0.0, p, true);
        // Convert grayscale8 to RGB888 for uniform access below
        if (mapImg.format() != QImage::Format_RGB888)
            mapImg = mapImg.convertToFormat(QImage::Format_RGB888);
    }

    return generateArgbRows(w, h, [&](QRgb *dstLine, int y) {
        const uint8_t *mapLine = mapImg.constScanLine(y);
        for (int x = 0; x < w; ++x) {
            // Read map value (use red channel; map is grayscale so all channels equal)
            double m = mapLine[x * 3] / 255.0;   // 0..1
            m = m * 2.0 - 1.0;                     // -1..1

            // Compute displaced source coordinates
            int sx = qBound(0, static_cast<int>(std::round(x + m * hAmt)), w - 1);
            int sy = qBound(0, static_cast<int>(std::round(y + m * vAmt)), h - 1);

            // Sample source at displaced position (nearest-neighbor)
            dstLine[x] = argb.pixel(sx, sy);
        }
    });
}

QImage VideoEffectProcessor::applyFractalNoise(const QImage &input, double scale, int octaves, double evolution)
{
    // FractalNoiseGen is a generator: it replaces the input with a fractal noise image
    // of the same dimensions.  The input image is used only for its size.
    int w = input.width(), h = input.height();

    FractalNoise::Params p;
    p.kind = FractalNoise::FractalKind::FBm;
    p.octaves = qBound(1, octaves, 8);
    p.lacunarity = 2.0;
    p.gain = 0.5;
    p.frequency = scale;
    p.seed = 1337;

    // Render as grayscale (matches FractalNoise::render output)
    QImage noiseImg = FractalNoise::render(QSize(w, h), evolution, p, true);
    return noiseImg.convertToFormat(QImage::Format_RGB888);
}

QImage VideoEffectProcessor::applyGaussianBlur(const QImage &input, double radius)
{
    const double sigma = qBound(0.0, radius, 50.0);
    if (sigma <= 0.0)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    if (w <= 0 || h <= 0)
        return result;
    if (result.isNull()) // 出力画像の確保に失敗した (巨大サイズ等)
        return input;

    const int kernelRadius = qMax(1, static_cast<int>(std::ceil(sigma * 3.0)));
    // カーネルは sigma だけで決まるので、スレッドごとに直近の 1 本を保持する。
    struct KernelCache {
        bool valid = false;
        double sigma = 0.0;
        QVector<double> kernel;
    };
    thread_local KernelCache kernelCache;
    if (!kernelCache.valid || kernelCache.sigma != sigma) {
        QVector<double> fresh(kernelRadius * 2 + 1);
        double kernelSum = 0.0;
        const double denom = 2.0 * sigma * sigma;
        for (int i = -kernelRadius; i <= kernelRadius; ++i) {
            const double weight = std::exp(-(i * i) / denom);
            fresh[i + kernelRadius] = weight;
            kernelSum += weight;
        }
        for (double &weight : fresh)
            weight /= kernelSum;
        kernelCache.kernel = fresh;
        kernelCache.sigma = sigma;
        kernelCache.valid = true;
    }
    const QVector<double> kernel = kernelCache.kernel;

    // 画像全体の中間バッファ (w*h*4 double) は持たず、kBandRows 行ずつのバンドで処理する。
    //   1. バンド [y0, y1) の縦畳み込みに要る横パス行 [y0-kr, y1+kr) ∩ [0, h) を並列に求める
    //      (前のバンドと重なる行は複写して再利用する)。
    //   2. 縦方向の加重和をバンド内で並列に求める。
    //   3. 誤差拡散つきの量子化はラスター順に逐次で行う (rErr/gErr/bErr はバンドをまたいで持ち越す)。
    // 各画素の加算列 (k 昇順・端クランプ・同じ乗算順) は元の全画面実装と同一。
    const int kr = kernelRadius;
    const int taps = kr * 2 + 1;
    const double *const kw = kernel.constData();
    const int rowLen = w * 4;
    constexpr int kBandRows = 128;
    constexpr int kColumnTile = 512; // 縦パスの列タイル (double 数)。参照行をキャッシュに留める
    const int maxHorizRows = std::min(h, kBandRows + 2 * kr);
    std::vector<double> horiz(static_cast<std::size_t>(maxHorizRows) * rowLen);
    std::vector<double> vert(static_cast<std::size_t>(std::min(h, kBandRows)) * rowLen);
    double *const horizData = horiz.data();
    double *const vertData = vert.data();
    int horizLo = 0; // horiz が保持している横パス行 [horizLo, horizHi)
    int horizHi = 0;

    // 横パス: 行 [first, last) を horiz の (行 - horizLo) 番目に書く。
    // 前乗算行の左右に kr 画素ぶん端の値を複製しておけば、端の画素も内側と同じく
    // pad[x + k] (k = 0..taps-1) の k 昇順の和になる。出力 kSumBlock 要素ぶんの和を
    // 局所配列に持って 1 タップずつ足す (各要素の加算列・乗算は元実装と同一)。
    constexpr int kSumBlock = 16;
    auto horizontalRows = [&](int first, int last) {
        videoeffect::parallelRows(last - first, 8, [&](int iStart, int iEnd) {
            std::vector<double> prem(static_cast<std::size_t>(w + 2 * kr) * 4);
            double *const pad = prem.data();
            double *const p0 = pad + kr * 4;
            std::vector<QRgb> scratch;
            for (int i = iStart; i < iEnd; ++i) {
                const int y = first + i;
                const QRgb *srcLine = src.row(y, scratch);
                // qRed(px) * alphaWeight は元実装の (qRed(px) * alphaWeight) * weight の前半と同じ値。
                for (int x = 0; x < w; ++x) {
                    const QRgb px = srcLine[x];
                    const double alpha = static_cast<double>(qAlpha(px));
                    const double alphaWeight = alpha / 255.0;
                    p0[x * 4] = qRed(px) * alphaWeight;
                    p0[x * 4 + 1] = qGreen(px) * alphaWeight;
                    p0[x * 4 + 2] = qBlue(px) * alphaWeight;
                    p0[x * 4 + 3] = alpha;
                }
                const double *last4 = p0 + (w - 1) * 4;
                for (int e = 0; e < kr; ++e) {
                    double *left = pad + e * 4;
                    double *right = p0 + (w + e) * 4;
                    for (int c = 0; c < 4; ++c) {
                        left[c] = p0[c];
                        right[c] = last4[c];
                    }
                }
                double *out = horizData + static_cast<std::ptrdiff_t>(y - horizLo) * rowLen;
                int j = 0;
                for (; j + kSumBlock <= rowLen; j += kSumBlock) {
                    double acc[kSumBlock] = {};
                    const double *p = pad + j;
                    for (int k = 0; k < taps; ++k, p += 4) {
                        const double weight = kw[k];
                        for (int t = 0; t < kSumBlock; ++t)
                            acc[t] += p[t] * weight;
                    }
                    for (int t = 0; t < kSumBlock; ++t)
                        out[j + t] = acc[t];
                }
                for (; j < rowLen; ++j) {
                    double acc = 0.0;
                    // 添字で読む (p += 4 だと最終反復で配列末尾を越えるポインタを作る)。
                    const double *base = pad + j;
                    for (int k = 0; k < taps; ++k)
                        acc += base[static_cast<std::ptrdiff_t>(k) * 4] * kw[k];
                    out[j] = acc;
                }
            }
        });
    };

    double rErr = 0.0;
    double gErr = 0.0;
    double bErr = 0.0;
    for (int y0 = 0; y0 < h; y0 += kBandRows) {
        const int y1 = std::min(h, y0 + kBandRows);
        const int needLo = std::max(0, y0 - kr);
        const int needHi = std::min(h, y1 + kr);
        if (needLo >= horizLo && needLo < horizHi) {
            // 前のバンドと重なる横パス行を先頭へ詰める (値はビット単位でそのまま)。
            std::memmove(horizData,
                         horizData + static_cast<std::ptrdiff_t>(needLo - horizLo) * rowLen,
                         static_cast<std::size_t>(horizHi - needLo) * rowLen * sizeof(double));
            horizLo = needLo;
        } else {
            horizLo = needLo;
            horizHi = needLo;
        }
        horizontalRows(horizHi, needHi);
        horizHi = needHi;

        // 縦パス: 出力要素ごとに 0.0 から k 昇順で tmp * weight を足す (元実装と同じ加算列)。
        // 出力 kSumBlock 要素ぶんの和を局所配列に持ち、k 昇順に足してから書く。
        videoeffect::parallelRows(y1 - y0, 8, [&](int iStart, int iEnd) {
            std::vector<const double *> rows(static_cast<std::size_t>(taps));
            for (int j0 = 0; j0 < rowLen; j0 += kColumnTile) {
                const int j1 = std::min(rowLen, j0 + kColumnTile);
                for (int i = iStart; i < iEnd; ++i) {
                    const int y = y0 + i;
                    for (int k = 0; k < taps; ++k) {
                        const int sy = qBound(0, y - kr + k, h - 1);
                        rows[k] = horizData + static_cast<std::ptrdiff_t>(sy - horizLo) * rowLen;
                    }
                    double *out = vertData + static_cast<std::ptrdiff_t>(i) * rowLen;
                    int j = j0;
                    for (; j + kSumBlock <= j1; j += kSumBlock) {
                        double acc[kSumBlock] = {};
                        for (int k = 0; k < taps; ++k) {
                            const double *row = rows[k] + j;
                            const double weight = kw[k];
                            for (int t = 0; t < kSumBlock; ++t)
                                acc[t] += row[t] * weight;
                        }
                        for (int t = 0; t < kSumBlock; ++t)
                            out[j + t] = acc[t];
                    }
                    for (; j < j1; ++j) {
                        double acc = 0.0;
                        for (int k = 0; k < taps; ++k)
                            acc += rows[k][j] * kw[k];
                        out[j] = acc;
                    }
                }
            }
        });

        // 誤差拡散はラスター順の逐次処理。
        for (int y = y0; y < y1; ++y) {
            const double *sums = vertData + static_cast<std::ptrdiff_t>(y - y0) * rowLen;
            QRgb *dst = reinterpret_cast<QRgb*>(result.scanLine(y));
            for (int x = 0; x < w; ++x) {
                const double rSum = sums[x * 4];
                const double gSum = sums[x * 4 + 1];
                const double bSum = sums[x * 4 + 2];
                const double aSum = sums[x * 4 + 3];
                if (aSum <= 0.0) {
                    dst[x] = qRgba(0, 0, 0, 0);
                    rErr = gErr = bErr = 0.0;
                    continue;
                }

                const double invAlpha = 255.0 / aSum;
                const double rQuant = rSum * invAlpha + rErr;
                const double gQuant = gSum * invAlpha + gErr;
                const double bQuant = bSum * invAlpha + bErr;
                dst[x] = qRgba(clamp255d(rQuant),
                               clamp255d(gQuant),
                               clamp255d(bQuant),
                               clamp255d(aSum));
                rErr = rQuant - qRed(dst[x]);
                gErr = gQuant - qGreen(dst[x]);
                bErr = bQuant - qBlue(dst[x]);
            }
        }
    }

    return result;
}

QImage VideoEffectProcessor::applyDirectionalBlur(const QImage &input, double angleDegrees, double lengthPx)
{
    const int steps = qBound(0, static_cast<int>(std::round(lengthPx)), 100);
    if (steps <= 0)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();
    const double angle = angleDegrees * M_PI / 180.0;
    const double dx = std::cos(angle);
    const double dy = std::sin(angle);
    const double sampleCount = static_cast<double>(steps * 2 + 1);

    return generateArgb(w, h, [&](int x, int y) {
        double rSum = 0.0, gSum = 0.0, bSum = 0.0, aSum = 0.0;
        for (int i = -steps; i <= steps; ++i) {
            const int sx = static_cast<int>(std::round(x + dx * i));
            const int sy = static_cast<int>(std::round(y + dy * i));
            addPremultipliedArgbSample(src, sx, sy, rSum, gSum, bSum, aSum);
        }
        return rgbaFromPremultipliedSums(rSum, gSum, bSum, aSum, sampleCount);
    });
}

QImage VideoEffectProcessor::applyRadialBlur(const QImage &input, double amount, int mode)
{
    const double blurAmount = qBound(0.0, amount, 50.0);
    if (blurAmount <= 0.0)
        return input;
    const int steps = qBound(1, static_cast<int>(std::ceil(blurAmount)), 50);

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();
    const double cx = w * 0.5;
    const double cy = h * 0.5;

    if (mode == 1) {
        const double sampleCount = static_cast<double>(steps + 1);
        const double maxZoom = blurAmount / 50.0;
        return generateArgb(w, h, [&](int x, int y) {
            double rSum = 0.0, gSum = 0.0, bSum = 0.0, aSum = 0.0;
            for (int i = 0; i <= steps; ++i) {
                const double t = static_cast<double>(i) / steps;
                const double scale = 1.0 - maxZoom * t;
                const int sx = static_cast<int>(std::round(cx + (x - cx) * scale));
                const int sy = static_cast<int>(std::round(cy + (y - cy) * scale));
                addPremultipliedArgbSample(src, sx, sy, rSum, gSum, bSum, aSum);
            }
            return rgbaFromPremultipliedSums(rSum, gSum, bSum, aSum, sampleCount);
        });
    }

    const double arc = blurAmount * M_PI / 180.0;
    const double sampleCount = static_cast<double>(steps * 2 + 1);
    return generateArgb(w, h, [&](int x, int y) {
        const double vx = x - cx;
        const double vy = y - cy;
        const double radius = std::sqrt(vx * vx + vy * vy);
        const double baseAngle = std::atan2(vy, vx);
        double rSum = 0.0, gSum = 0.0, bSum = 0.0, aSum = 0.0;
        for (int i = -steps; i <= steps; ++i) {
            const double a = baseAngle + arc * static_cast<double>(i) / steps;
            const int sx = static_cast<int>(std::round(cx + std::cos(a) * radius));
            const int sy = static_cast<int>(std::round(cy + std::sin(a) * radius));
            addPremultipliedArgbSample(src, sx, sy, rSum, gSum, bSum, aSum);
        }
        return rgbaFromPremultipliedSums(rSum, gSum, bSum, aSum, sampleCount);
    });
}

QImage VideoEffectProcessor::applyGlow(const QImage &input, double threshold, double radius, double intensity)
{
    const double glowIntensity = qBound(0.0, intensity, 3.0);
    if (glowIntensity <= 0.0)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    if (result.isNull()) // 出力画像の確保に失敗した (巨大サイズ等)
        return input;
    // 要素数は qsizetype で数える (int の w * h * 3 は 4K 超で桁あふれしうる)。
    const qsizetype pixelCount = static_cast<qsizetype>(w) * h;
    if (pixelCount > std::numeric_limits<qsizetype>::max() / (3 * static_cast<qsizetype>(sizeof(double))))
        return input;
    QVector<double> bright;
    try {
        bright = QVector<double>(pixelCount * 3, 0.0);
    } catch (const std::bad_alloc &) {
        return input;
    }
    const double t = qBound(0.0, threshold, 255.0);

    double *const brightData = bright.data();
    videoeffect::parallelRows(h, 16, [&](int yStart, int yEnd) {
        std::vector<QRgb> scratch;
        for (int y = yStart; y < yEnd; ++y) {
            const QRgb *line = src.row(y, scratch);
            for (int x = 0; x < w; ++x) {
                const int a = qAlpha(line[x]);
                if (a <= 0)
                    continue;
                const int r = qRed(line[x]);
                const int g = qGreen(line[x]);
                const int b = qBlue(line[x]);
                if (luma709(r, g, b) > t) {
                    const qsizetype idx = (static_cast<qsizetype>(y) * w + x) * 3;
                    const double alphaWeight = static_cast<double>(a) / 255.0;
                    brightData[idx] = r * alphaWeight;
                    brightData[idx + 1] = g * alphaWeight;
                    brightData[idx + 2] = b * alphaWeight;
                }
            }
        }
    });

    // double のまま範囲を絞ってから int へ変換する (巨大値・NaN の int 変換は UB)。
    const int blurRadius = !(radius > 0.0)
        ? 0
        : static_cast<int>(std::round(qBound(0.0, radius, 50.0)));
    if (blurRadius > 0) {
        // 作業領域は全要素が横パスで上書きされるので初期化しない。
        const std::unique_ptr<double[]> blurTmp(
            new (std::nothrow) double[static_cast<std::size_t>(bright.size())]);
        if (!blurTmp)
            return input;
        if (!boxBlurRgbBufferInPlace(brightData, blurTmp.get(), w, h, blurRadius))
            return input;
    }

    const double *const glowData = brightData;
    uchar *const resultBits = result.bits();
    const qsizetype resultBpl = result.bytesPerLine();
    videoeffect::parallelRows(h, 16, [&](int yStart, int yEnd) {
        std::vector<QRgb> scratch;
        for (int y = yStart; y < yEnd; ++y) {
            const QRgb *srcLine = src.row(y, scratch);
            QRgb *dstLine = reinterpret_cast<QRgb*>(resultBits + y * resultBpl);
            for (int x = 0; x < w; ++x) {
                const qsizetype idx = (static_cast<qsizetype>(y) * w + x) * 3;
                const int r = clamp255d(qRed(srcLine[x]) + glowData[idx] * glowIntensity);
                const int g = clamp255d(qGreen(srcLine[x]) + glowData[idx + 1] * glowIntensity);
                const int b = clamp255d(qBlue(srcLine[x]) + glowData[idx + 2] * glowIntensity);
                dstLine[x] = qRgba(r, g, b, qAlpha(srcLine[x]));
            }
        }
    });

    return result;
}

QImage VideoEffectProcessor::applyFindEdges(const QImage &input, double intensity)
{
    const double edgeIntensity = qBound(0.0, intensity, 2.0);
    if (edgeIntensity <= 0.0)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();

    auto sampleLuma = [&](int x, int y) -> double {
        const QRgb px = src.pixel(x, y); // 座標は端クランプ
        return luma709(qRed(px), qGreen(px), qBlue(px));
    };

    return generateArgb(w, h, [&](int x, int y) {
        const QRgb center = src.pixel(x, y);
        const double gx =
            -sampleLuma(x - 1, y - 1) + sampleLuma(x + 1, y - 1)
            -2.0 * sampleLuma(x - 1, y) + 2.0 * sampleLuma(x + 1, y)
            -sampleLuma(x - 1, y + 1) + sampleLuma(x + 1, y + 1);
        const double gy =
            -sampleLuma(x - 1, y - 1) - 2.0 * sampleLuma(x, y - 1) - sampleLuma(x + 1, y - 1)
            + sampleLuma(x - 1, y + 1) + 2.0 * sampleLuma(x, y + 1) + sampleLuma(x + 1, y + 1);
        const double edge = qBound(0.0, std::sqrt(gx * gx + gy * gy) * edgeIntensity, 255.0);
        const double blend = qBound(0.0, edgeIntensity, 1.0);
        const double invBlend = 1.0 - blend;
        return qRgba(clamp255d(qRed(center) * invBlend + edge * blend),
                     clamp255d(qGreen(center) * invBlend + edge * blend),
                     clamp255d(qBlue(center) * invBlend + edge * blend),
                     qAlpha(center));
    });
}

QImage VideoEffectProcessor::applyEmboss(const QImage &input, double angleDegrees, double amount)
{
    const double embossAmount = qBound(0.0, amount, 5.0);
    if (embossAmount <= 0.0)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();
    const double angle = angleDegrees * M_PI / 180.0;
    int dx = static_cast<int>(std::round(std::cos(angle)));
    int dy = static_cast<int>(std::round(std::sin(angle)));
    if (dx == 0 && dy == 0)
        dx = 1;

    auto sampleLuma = [&](int x, int y) -> double {
        const QRgb px = src.pixel(x, y); // 座標は端クランプ
        return luma709(qRed(px), qGreen(px), qBlue(px));
    };

    return generateArgb(w, h, [&](int x, int y) {
        const QRgb center = src.pixel(x, y);
        const double hi = sampleLuma(x + dx, y + dy);
        const double lo = sampleLuma(x - dx, y - dy);
        const double relief = qBound(0.0, 128.0 + (hi - lo) * embossAmount, 255.0);
        const double blend = qBound(0.0, embossAmount, 1.0);
        const double invBlend = 1.0 - blend;
        return qRgba(clamp255d(qRed(center) * invBlend + relief * blend),
                     clamp255d(qGreen(center) * invBlend + relief * blend),
                     clamp255d(qBlue(center) * invBlend + relief * blend),
                     qAlpha(center));
    });
}

QImage VideoEffectProcessor::applyPosterize(const QImage &input, double levels)
{
    const int levelCount = qBound(2, static_cast<int>(std::round(levels)), 256);
    if (levelCount >= 256)
        return input;

    const ArgbSource src(input);
    const double bucketSize = 256.0 / levelCount;
    const double outScale = 255.0 / (levelCount - 1);

    auto quantize = [&](int value) -> int {
        const int bucket = qMin(levelCount - 1, static_cast<int>(std::floor(value / bucketSize)));
        return clamp255d(bucket * outScale);
    };
    int lut[256];
    for (int i = 0; i < 256; ++i)
        lut[i] = quantize(i);

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        return qRgba(lut[qRed(px)],
                     lut[qGreen(px)],
                     lut[qBlue(px)],
                     qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyThreshold(const QImage &input, double level)
{
    const ArgbSource src(input);
    const double threshold = qBound(0.0, level, 255.0);

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        const int value = luma709(qRed(px), qGreen(px), qBlue(px)) >= threshold ? 255 : 0;
        return qRgba(value, value, value, qAlpha(px));
    });
}

QImage VideoEffectProcessor::applySolarize(const QImage &input, double threshold)
{
    const double t = qBound(0.0, threshold, 255.0);
    if (t >= 255.0)
        return input;

    const ArgbSource src(input);

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        if (luma709(qRed(px), qGreen(px), qBlue(px)) > t) {
            return qRgba(255 - qRed(px),
                         255 - qGreen(px),
                         255 - qBlue(px),
                         qAlpha(px));
        } else {
            return px;
        }
    });
}

QImage VideoEffectProcessor::applyLevels(const QImage &input, double inputBlack, double inputWhite, double gamma)
{
    if (inputBlack <= 0.0 && inputWhite >= 255.0 && gamma == 1.0)
        return input;

    int black = qBound(0, static_cast<int>(std::round(inputBlack)), 255);
    int white = qBound(0, static_cast<int>(std::round(inputWhite)), 255);
    if (white <= black) {
        if (black >= 255)
            black = 254;
        white = black + 1;
    }
    const double g = qBound(0.1, gamma, 5.0);
    const double scale = 1.0 / (white - black);

    const ArgbSource src(input);

    auto remap = [&](int value) -> int {
        if (value <= black)
            return 0;
        if (value >= white)
            return 255;
        const double normalized = (value - black) * scale;
        return clamp255d(std::pow(normalized, g) * 255.0);
    };
    int lut[256];
    for (int i = 0; i < 256; ++i)
        lut[i] = remap(i);

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        return qRgba(lut[qRed(px)],
                     lut[qGreen(px)],
                     lut[qBlue(px)],
                     qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyTint(const QImage &input, double amount, QColor highlightTint)
{
    const double tintAmount = qBound(0.0, amount, 1.0);
    if (tintAmount <= 0.0)
        return input;

    const ArgbSource src(input);
    const int kr = highlightTint.red();
    const int kg = highlightTint.green();
    const int kb = highlightTint.blue();

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        const double gray = luma709(qRed(px), qGreen(px), qBlue(px)) / 255.0;
        const double tr = kr * gray;
        const double tg = kg * gray;
        const double tb = kb * gray;
        return qRgba(clamp255d(qRed(px) + tintAmount * (tr - qRed(px))),
                     clamp255d(qGreen(px) + tintAmount * (tg - qGreen(px))),
                     clamp255d(qBlue(px) + tintAmount * (tb - qBlue(px))),
                     qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyBlackWhite(const QImage &input, double redWeight,
                                             double greenWeight, double blueWeight)
{
    const ArgbSource src(input);

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        const int gray = clamp255d(qRed(px) * redWeight
                                 + qGreen(px) * greenWeight
                                 + qBlue(px) * blueWeight);
        return qRgba(gray, gray, gray, qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyExposureEffect(const QImage &input, double stops)
{
    if (stops == 0.0)
        return input;

    const double gain = std::pow(2.0, qBound(-5.0, stops, 5.0));
    const ArgbSource src(input);
    int lut[256];
    for (int i = 0; i < 256; ++i)
        lut[i] = clamp255d(i * gain);

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        return qRgba(lut[qRed(px)],
                     lut[qGreen(px)],
                     lut[qBlue(px)],
                     qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyHueSaturation(const QImage &input, double hueDegrees,
                                                double saturation, double lightness)
{
    if (hueDegrees == 0.0 && saturation == 0.0 && lightness == 0.0)
        return input;

    const double hueShift = qBound(-180.0, hueDegrees, 180.0) / 360.0;
    const double satFactor = (qBound(-100.0, saturation, 100.0) + 100.0) / 100.0;
    const double lightShift = qBound(-100.0, lightness, 100.0) / 100.0;
    const ArgbSource src(input);

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        QColor color(qRed(px), qGreen(px), qBlue(px), qAlpha(px));
        float hslH = 0.0f;
        float hslS = 0.0f;
        float hslL = 0.0f;
        float hslA = 1.0f;
        color.getHslF(&hslH, &hslS, &hslL, &hslA);
        if (hslH < 0.0f)
            hslH = 0.0f;
        hslH = static_cast<float>(std::fmod(static_cast<double>(hslH) + hueShift, 1.0));
        if (hslH < 0.0f)
            hslH += 1.0f;
        hslS = static_cast<float>(qBound(0.0, static_cast<double>(hslS) * satFactor, 1.0));
        hslL = static_cast<float>(qBound(0.0, static_cast<double>(hslL) + lightShift, 1.0));
        const QColor out = QColor::fromHslF(hslH, hslS, hslL, hslA);
        return qRgba(out.red(), out.green(), out.blue(), qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyRGBSplit(const QImage &input, double offsetX, double offsetY)
{
    const int dx = qBound(-50, static_cast<int>(std::round(offsetX)), 50);
    const int dy = qBound(-50, static_cast<int>(std::round(offsetY)), 50);
    if (dx == 0 && dy == 0)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();

    return generateArgb(w, h, [&](int x, int y) {
        const QRgb rPx = src.pixel(x + dx, y + dy);
        const QRgb gPx = src.pixel(x, y);
        const QRgb bPx = src.pixel(x - dx, y - dy);
        return qRgba(qRed(rPx), qGreen(gPx), qBlue(bPx), qAlpha(gPx));
    });
}

QImage VideoEffectProcessor::applyWaveWarp(const QImage &input, double amplitude,
                                           double wavelength, double phaseDegrees)
{
    const double amp = qBound(0.0, amplitude, 100.0);
    if (amp <= 0.0)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();
    const double wave = qBound(1.0, wavelength, 500.0);
    const double phase = qBound(0.0, phaseDegrees, 360.0) * M_PI / 180.0;
    const double frequency = 2.0 * M_PI / wave;
    // 画素ループ内と同じ式で y / x ごとのオフセットを前計算する。
    std::vector<double> hOffsets(static_cast<std::size_t>(qMax(0, h)));
    std::vector<double> vOffsets(static_cast<std::size_t>(qMax(0, w)));
    for (int y = 0; y < h; ++y)
        hOffsets[static_cast<std::size_t>(y)] = std::sin(y * frequency + phase) * amp;
    for (int x = 0; x < w; ++x)
        vOffsets[static_cast<std::size_t>(x)] = std::sin(x * frequency + phase) * amp;

    return generateArgb(w, h, [&](int x, int y) {
        const double hOffset = hOffsets[static_cast<std::size_t>(y)];
        const double vOffset = vOffsets[static_cast<std::size_t>(x)];
        const int sx = static_cast<int>(std::round(x + hOffset));
        const int sy = static_cast<int>(std::round(y + vOffset));
        return src.pixel(sx, sy);
    });
}

QImage VideoEffectProcessor::applyRipple(const QImage &input, double amplitude,
                                         double wavelength, double phaseDegrees)
{
    const double amp = qBound(0.0, amplitude, 100.0);
    if (amp <= 0.0)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();
    const double wave = qBound(1.0, wavelength, 500.0);
    const double phase = qBound(0.0, phaseDegrees, 360.0) * M_PI / 180.0;
    const double frequency = 2.0 * M_PI / wave;
    const double cx = (w - 1) * 0.5;
    const double cy = (h - 1) * 0.5;

    return generateArgb(w, h, [&](int x, int y) -> QRgb {
        const double vx = x - cx;
        const double vy = y - cy;
        const double dist = std::sqrt(vx * vx + vy * vy);
        if (dist <= 1e-9) {
            return src.pixel(x, y);
        }

        const double shift = std::sin(dist * frequency + phase) * amp;
        const int sx = static_cast<int>(std::round(x + (vx / dist) * shift));
        const int sy = static_cast<int>(std::round(y + (vy / dist) * shift));
        return src.pixel(sx, sy);
    });
}

QImage VideoEffectProcessor::applyGlitchVHS(const QImage &input, double intensity,
                                            double blockHeight, double seed)
{
    const double amount = qBound(0.0, intensity, 1.0);
    if (amount <= 0.0)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();
    const int block = qBound(4, static_cast<int>(std::round(blockHeight)), 64);
    const int seedValue = qBound(0, static_cast<int>(std::round(seed)), 1000);
    const int maxShift = qMax(1, static_cast<int>(std::round(w * 0.25 * amount)));
    const int channelShift = qMax(1, static_cast<int>(std::round(3.0 * amount)));

    return generateArgbRows(w, h, [&](QRgb *dstLine, int y) {
        const int blockIndex = y / block;
        const std::uint32_t hash = glitchHash(blockIndex, seedValue);
        const int shiftRange = maxShift * 2 + 1;
        const int blockShift = static_cast<int>(hash % static_cast<std::uint32_t>(shiftRange)) - maxShift;

        for (int x = 0; x < w; ++x) {
            const int sx = x + blockShift;
            const QRgb center = src.pixel(sx, y);
            const QRgb rPx = src.pixel(sx + channelShift, y);
            const QRgb bPx = src.pixel(sx - channelShift, y);
            dstLine[x] = qRgba(qRed(rPx), qGreen(center), qBlue(bPx), qAlpha(center));
        }
    });
}

QImage VideoEffectProcessor::applyGradientRamp(const QImage &input, int type,
                                               double angleDegrees, double opacity,
                                               QColor startColor)
{
    const double rampOpacity = qBound(0.0, opacity, 1.0);
    if (rampOpacity <= 0.0)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();
    const int kr = startColor.red();
    const int kg = startColor.green();
    const int kb = startColor.blue();

    if (type == 1) {
        const double cx = (w - 1) * 0.5;
        const double cy = (h - 1) * 0.5;
        const double maxDist = qMax(1e-9, std::sqrt(cx * cx + cy * cy));
        return mapArgb(src, [&](QRgb px, int x, int y) -> QRgb {
            const double dist = std::sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
            const double blend = rampOpacity * qBound(0.0, 1.0 - dist / maxDist, 1.0);
            return qRgba(clamp255d(qRed(px) + blend * (kr - qRed(px))),
                         clamp255d(qGreen(px) + blend * (kg - qGreen(px))),
                         clamp255d(qBlue(px) + blend * (kb - qBlue(px))),
                         qAlpha(px));
        });
    }

    const double angle = angleDegrees * M_PI / 180.0;
    const double dx = std::cos(angle);
    const double dy = std::sin(angle);
    const double corners[4] = {
        0.0,
        (w - 1) * dx,
        (h - 1) * dy,
        (w - 1) * dx + (h - 1) * dy
    };
    const double minProj = *std::min_element(corners, corners + 4);
    const double maxProj = *std::max_element(corners, corners + 4);
    const double denom = qMax(1e-9, maxProj - minProj);

    return mapArgb(src, [&](QRgb px, int x, int y) -> QRgb {
        const double t = qBound(0.0, (x * dx + y * dy - minProj) / denom, 1.0);
        const double blend = rampOpacity * t;
        return qRgba(clamp255d(qRed(px) + blend * (kr - qRed(px))),
                     clamp255d(qGreen(px) + blend * (kg - qGreen(px))),
                     clamp255d(qBlue(px) + blend * (kb - qBlue(px))),
                     qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyFill(const QImage &input, QColor fillColor, double opacity)
{
    const double fillOpacity = qBound(0.0, opacity, 1.0);
    if (fillOpacity <= 0.0)
        return input;

    const ArgbSource src(input);
    const int kr = fillColor.red();
    const int kg = fillColor.green();
    const int kb = fillColor.blue();

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        return qRgba(clamp255d(qRed(px) + fillOpacity * (kr - qRed(px))),
                     clamp255d(qGreen(px) + fillOpacity * (kg - qGreen(px))),
                     clamp255d(qBlue(px) + fillOpacity * (kb - qBlue(px))),
                     qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyBloom(const QImage &input, double threshold,
                                        double radius, double intensity)
{
    const double bloomIntensity = qBound(0.0, intensity, 2.0);
    if (bloomIntensity <= 0.0)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    if (result.isNull()) // 出力画像の確保に失敗した (巨大サイズ等)
        return input;
    // 要素数は qsizetype で数える (int の w * h * 3 は 4K 超で桁あふれしうる)。
    const qsizetype pixelCount = static_cast<qsizetype>(w) * h;
    if (pixelCount > std::numeric_limits<qsizetype>::max() / (3 * static_cast<qsizetype>(sizeof(double))))
        return input;
    QVector<double> bright;
    try {
        bright = QVector<double>(pixelCount * 3, 0.0);
    } catch (const std::bad_alloc &) {
        return input;
    }
    const double t = qBound(0.0, threshold, 255.0);

    double *const brightData = bright.data();
    videoeffect::parallelRows(h, 16, [&](int yStart, int yEnd) {
        std::vector<QRgb> scratch;
        for (int y = yStart; y < yEnd; ++y) {
            const QRgb *line = src.row(y, scratch);
            for (int x = 0; x < w; ++x) {
                const int a = qAlpha(line[x]);
                if (a <= 0)
                    continue;
                const int r = qRed(line[x]);
                const int g = qGreen(line[x]);
                const int b = qBlue(line[x]);
                if (luma709(r, g, b) > t) {
                    const qsizetype idx = (static_cast<qsizetype>(y) * w + x) * 3;
                    const double alphaWeight = static_cast<double>(a) / 255.0;
                    brightData[idx] = r * alphaWeight;
                    brightData[idx + 1] = g * alphaWeight;
                    brightData[idx + 2] = b * alphaWeight;
                }
            }
        }
    });

    // double のまま範囲を絞ってから int へ変換する (巨大値・NaN の int 変換は UB)。
    const int blurRadius = !(radius > 0.0)
        ? 0
        : static_cast<int>(std::round(qBound(0.0, radius, 80.0)));
    if (blurRadius > 0) {
        // 3 回の箱ぼかしは bright と 1 本の作業領域を往復させる (パスごとの確保・複写をしない)。
        const std::unique_ptr<double[]> blurTmp(
            new (std::nothrow) double[static_cast<std::size_t>(bright.size())]);
        if (!blurTmp)
            return input;
        for (int pass = 0; pass < 3; ++pass) {
            if (!boxBlurRgbBufferInPlace(brightData, blurTmp.get(), w, h, blurRadius))
                return input;
        }
    }

    const double *const bloomData = brightData;
    uchar *const resultBits = result.bits();
    const qsizetype resultBpl = result.bytesPerLine();
    videoeffect::parallelRows(h, 16, [&](int yStart, int yEnd) {
        std::vector<QRgb> scratch;
        for (int y = yStart; y < yEnd; ++y) {
            const QRgb *srcLine = src.row(y, scratch);
            QRgb *dstLine = reinterpret_cast<QRgb*>(resultBits + y * resultBpl);
            for (int x = 0; x < w; ++x) {
                const QRgb px = srcLine[x];
                const qsizetype idx = (static_cast<qsizetype>(y) * w + x) * 3;
                const double br = qBound(0.0, bloomData[idx] * bloomIntensity, 255.0);
                const double bg = qBound(0.0, bloomData[idx + 1] * bloomIntensity, 255.0);
                const double bb = qBound(0.0, bloomData[idx + 2] * bloomIntensity, 255.0);
                dstLine[x] = qRgba(clamp255d(255.0 - (255.0 - qRed(px)) * (255.0 - br) / 255.0),
                                   clamp255d(255.0 - (255.0 - qGreen(px)) * (255.0 - bg) / 255.0),
                                   clamp255d(255.0 - (255.0 - qBlue(px)) * (255.0 - bb) / 255.0),
                                   qAlpha(px));
            }
        }
    });

    return result;
}

QImage VideoEffectProcessor::applyScanlines(const QImage &input, double lineSpacing,
                                            double darkness, double opacity)
{
    const double dark = qBound(0.0, darkness, 1.0);
    const double scanOpacity = qBound(0.0, opacity, 1.0);
    if (dark <= 0.0 || scanOpacity <= 0.0)
        return input;

    const ArgbSource src(input);
    const int spacing = qBound(2, static_cast<int>(std::round(lineSpacing)), 20);
    const double amount = dark * scanOpacity;
    const double maskAmount = amount * 0.08;

    return mapArgb(src, [&](QRgb px, int x, int y) -> QRgb {
        const double scanMul = (y % spacing) == 0 ? (1.0 - amount) : 1.0;
        double rm = scanMul;
        double gm = scanMul;
        double bm = scanMul;
        switch (x % 3) {
        case 0:
            rm *= 1.0 + maskAmount;
            gm *= 1.0 - maskAmount;
            bm *= 1.0 - maskAmount;
            break;
        case 1:
            rm *= 1.0 - maskAmount;
            gm *= 1.0 + maskAmount;
            bm *= 1.0 - maskAmount;
            break;
        default:
            rm *= 1.0 - maskAmount;
            gm *= 1.0 - maskAmount;
            bm *= 1.0 + maskAmount;
            break;
        }
        return qRgba(clamp255d(qRed(px) * rm),
                     clamp255d(qGreen(px) * gm),
                     clamp255d(qBlue(px) * bm),
                     qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyHalftone(const QImage &input, double dotSize,
                                           double angleDegrees)
{
    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();
    const double size = static_cast<double>(qBound(2, static_cast<int>(std::round(dotSize)), 30));
    const double angle = angleDegrees * M_PI / 180.0;
    const double ca = std::cos(angle);
    const double sa = std::sin(angle);
    const double cx = (w - 1) * 0.5;
    const double cy = (h - 1) * 0.5;
    const double maxRadius = size * 0.7071067811865476;

    return mapArgb(src, [&](QRgb px, int x, int y) -> QRgb {
        const double tx = x - cx;
        const double ty = y - cy;
        const double rx = tx * ca + ty * sa;
        const double ry = -tx * sa + ty * ca;
        const double cellCx = (std::floor(rx / size) + 0.5) * size;
        const double cellCy = (std::floor(ry / size) + 0.5) * size;
        const double dist = std::sqrt((rx - cellCx) * (rx - cellCx)
                                    + (ry - cellCy) * (ry - cellCy));
        const double darkness = 1.0 - luma709(qRed(px), qGreen(px), qBlue(px)) / 255.0;
        const double radius = std::sqrt(qBound(0.0, darkness, 1.0)) * maxRadius;
        const int value = dist <= radius ? 0 : 255;
        return qRgba(value, value, value, qAlpha(px));
    });
}

std::array<int, 256> videoeffect::curvesLut(double shadows, double highlights, double midContrast)
{
    const double shadowAdjust = qBound(-100.0, shadows, 100.0) / 100.0;
    const double highlightAdjust = qBound(-100.0, highlights, 100.0) / 100.0;
    const double midAdjust = qBound(-100.0, midContrast, 100.0) / 100.0;
    const double contrastFactor = std::pow(2.0, midAdjust);

    auto curve = [&](int value) -> int {
        const double v = value / 255.0;
        double out = v;
        const double shadowWeight = 1.0 - smoothstep(v);
        const double highlightWeight = smoothstep(v);
        out += shadowAdjust * 0.35 * shadowWeight * (1.0 - v);
        out += highlightAdjust * 0.35 * highlightWeight * v;
        out = 0.5 + (out - 0.5) * contrastFactor;
        return clamp255d(qBound(0.0, out, 1.0) * 255.0);
    };
    std::array<int, 256> lut;
    for (int i = 0; i < 256; ++i)
        lut[i] = curve(i);

    return lut;
}

QImage VideoEffectProcessor::applyCurves(const QImage &input, double shadows,
                                         double highlights, double midContrast)
{
    if (shadows == 0 && highlights == 0 && midContrast == 0)
        return input;
    const ArgbSource src(input);
    const auto lut = videoeffect::curvesLut(shadows, highlights, midContrast);
    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        return qRgba(lut[qRed(px)],
                     lut[qGreen(px)],
                     lut[qBlue(px)],
                     qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyChannelMixer(const QImage &input, double redFromRed,
                                               double greenFromGreen, double blueFromBlue)
{
    const double redGain = qBound(0.0, redFromRed, 200.0) / 100.0;
    const double greenGain = qBound(0.0, greenFromGreen, 200.0) / 100.0;
    const double blueGain = qBound(0.0, blueFromBlue, 200.0) / 100.0;
    if (redGain == 1.0 && greenGain == 1.0 && blueGain == 1.0)
        return input;

    const ArgbSource src(input);

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        return qRgba(clamp255d(qRed(px) * redGain),
                     clamp255d(qGreen(px) * greenGain),
                     clamp255d(qBlue(px) * blueGain),
                     qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyVibrance(const QImage &input, double vibrance)
{
    const double amount = qBound(-100.0, vibrance, 100.0) / 100.0;
    if (amount == 0.0)
        return input;

    const ArgbSource src(input);

    auto hueDegrees = [](int r, int g, int b) -> double {
        const double rd = r / 255.0;
        const double gd = g / 255.0;
        const double bd = b / 255.0;
        const double maxC = std::max({ rd, gd, bd });
        const double minC = std::min({ rd, gd, bd });
        const double chroma = maxC - minC;
        if (chroma <= 1e-9)
            return 0.0;
        double hue = 0.0;
        if (maxC == rd) {
            hue = 60.0 * std::fmod((gd - bd) / chroma, 6.0);
        } else if (maxC == gd) {
            hue = 60.0 * (((bd - rd) / chroma) + 2.0);
        } else {
            hue = 60.0 * (((rd - gd) / chroma) + 4.0);
        }
        if (hue < 0.0)
            hue += 360.0;
        return hue;
    };

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        const int r = qRed(px);
        const int g = qGreen(px);
        const int b = qBlue(px);
        const double saturation = rgbSaturation01(r, g, b);
        const double hue = hueDegrees(r, g, b);
        const bool skinHue = hue >= 15.0 && hue <= 55.0 && r > g && g >= b
            && saturation > 0.08 && saturation < 0.75;
        const double skinProtect = skinHue ? 0.45 : 1.0;
        const double boost = amount > 0.0
            ? amount * (1.0 - saturation) * 1.25 * skinProtect
            : amount * (0.6 + 0.4 * (1.0 - saturation));
        const double factor = qMax(0.0, 1.0 + boost);
        const double lum = luma709(r, g, b);
        return qRgba(clamp255d(lum + (r - lum) * factor),
                     clamp255d(lum + (g - lum) * factor),
                     clamp255d(lum + (b - lum) * factor),
                     qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyPhotoFilter(const QImage &input, QColor filterColor,
                                              double density)
{
    const double amount = qBound(0.0, density, 100.0) / 100.0;
    if (amount <= 0.0)
        return input;

    const ArgbSource src(input);
    const double fr = filterColor.red();
    const double fg = filterColor.green();
    const double fb = filterColor.blue();
    const double filterLum = luma709(filterColor.red(), filterColor.green(), filterColor.blue());

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        const double lum = luma709(qRed(px), qGreen(px), qBlue(px));
        double tr = lum;
        double tg = lum;
        double tb = lum;
        if (filterLum > 1e-9) {
            const double scale = lum / filterLum;
            tr = qBound(0.0, fr * scale, 255.0);
            tg = qBound(0.0, fg * scale, 255.0);
            tb = qBound(0.0, fb * scale, 255.0);
        }
        double outR = qRed(px) + amount * (tr - qRed(px));
        double outG = qGreen(px) + amount * (tg - qGreen(px));
        double outB = qBlue(px) + amount * (tb - qBlue(px));
        const double lumaDelta = lum - luma709(clamp255d(outR), clamp255d(outG), clamp255d(outB));
        outR += lumaDelta;
        outG += lumaDelta;
        outB += lumaDelta;
        return qRgba(clamp255d(outR),
                     clamp255d(outG),
                     clamp255d(outB),
                     qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyTritone(const QImage &input, QColor shadowColor,
                                          double blend)
{
    const double amount = qBound(0.0, blend, 1.0);
    if (amount <= 0.0)
        return input;

    const ArgbSource src(input);
    const double sr = shadowColor.red();
    const double sg = shadowColor.green();
    const double sb = shadowColor.blue();

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        const double lum = luma709(qRed(px), qGreen(px), qBlue(px)) / 255.0;
        double tr = 128.0;
        double tg = 128.0;
        double tb = 128.0;
        if (lum <= 0.5) {
            const double t = smoothstep(lum / 0.5);
            tr = sr + t * (128.0 - sr);
            tg = sg + t * (128.0 - sg);
            tb = sb + t * (128.0 - sb);
        } else {
            const double t = smoothstep((lum - 0.5) / 0.5);
            tr = 128.0 + t * 127.0;
            tg = 128.0 + t * 127.0;
            tb = 128.0 + t * 127.0;
        }
        return qRgba(clamp255d(qRed(px) + amount * (tr - qRed(px))),
                     clamp255d(qGreen(px) + amount * (tg - qGreen(px))),
                     clamp255d(qBlue(px) + amount * (tb - qBlue(px))),
                     qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyBrightnessContrastEffect(const QImage &input,
                                                           double brightness,
                                                           double contrast)
{
    const double b = qBound(-100.0, brightness, 100.0);
    const double c = qBound(-100.0, contrast, 100.0);
    if (b == 0.0 && c == 0.0)
        return input;

    const double brightnessOffset = b * 2.55;
    double contrastFactor = (100.0 + c) / 100.0;
    contrastFactor *= contrastFactor;

    uint8_t lut[256];
    for (int i = 0; i < 256; ++i) {
        double v = i + brightnessOffset;
        v = ((v / 255.0 - 0.5) * contrastFactor + 0.5) * 255.0;
        lut[i] = static_cast<uint8_t>(clamp255d(v));
    }

    const ArgbSource src(input);

    return mapArgb(src, [&](QRgb px, int, int) -> QRgb {
        return qRgba(lut[qRed(px)],
                     lut[qGreen(px)],
                     lut[qBlue(px)],
                     qAlpha(px));
    });
}

QImage VideoEffectProcessor::applyBulge(const QImage &input, double amount, double radius)
{
    const double strength = qBound(-100.0, amount, 100.0) / 100.0;
    const double normRadius = qBound(0.0, radius, 1.0);
    if (strength == 0.0 || normRadius <= 0.0)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();
    const double cx = (w - 1) * 0.5;
    const double cy = (h - 1) * 0.5;
    const double effectRadius = qMax(1e-9, qMin(w, h) * 0.5 * normRadius);

    return generateArgb(w, h, [&](int x, int y) -> QRgb {
        const double vx = x - cx;
        const double vy = y - cy;
        const double dist = std::sqrt(vx * vx + vy * vy);
        if (dist > effectRadius || dist <= 1e-9) {
            return src.pixel(x, y);
        }

        const double falloff = 1.0 - dist / effectRadius;
        const double scale = qMax(0.05, 1.0 - strength * falloff * falloff * 0.75);
        const int sx = static_cast<int>(std::round(cx + vx * scale));
        const int sy = static_cast<int>(std::round(cy + vy * scale));
        return src.pixel(sx, sy);
    });
}

QImage VideoEffectProcessor::applyTwirl(const QImage &input, double angleDegrees, double radius)
{
    const double angle = angleDegrees * M_PI / 180.0;
    const double normRadius = qBound(0.0, radius, 1.0);
    if (angle == 0.0 || normRadius <= 0.0)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();
    const double cx = (w - 1) * 0.5;
    const double cy = (h - 1) * 0.5;
    const double effectRadius = qMax(1e-9, qMin(w, h) * 0.5 * normRadius);

    return generateArgb(w, h, [&](int x, int y) -> QRgb {
        const double vx = x - cx;
        const double vy = y - cy;
        const double dist = std::sqrt(vx * vx + vy * vy);
        if (dist > effectRadius || dist <= 1e-9) {
            return src.pixel(x, y);
        }

        const double falloff = smoothstep(1.0 - dist / effectRadius);
        const double a = angle * falloff;
        const double ca = std::cos(a);
        const double sa = std::sin(a);
        const int sx = static_cast<int>(std::round(cx + vx * ca - vy * sa));
        const int sy = static_cast<int>(std::round(cy + vx * sa + vy * ca));
        return src.pixel(sx, sy);
    });
}

namespace {
thread_local bool flipEnabledForTesting = true;
thread_local int flipCallsForTesting = 0;
}

bool videoeffect::flipEnabledForTest() { return flipEnabledForTesting; }
void videoeffect::recordFlipInvocation() { ++flipCallsForTesting; }

void VideoEffectProcessor::setFlipEnabledForTesting(bool enabled)
{
    flipEnabledForTesting = enabled;
    flipCallsForTesting = 0;
}

int VideoEffectProcessor::flipInvocationCountForTesting()
{
    return flipCallsForTesting;
}

QImage VideoEffectProcessor::applyFlip(const QImage &input, int mode)
{
    if (!flipEnabledForTesting || input.isNull())
        return input;
    videoeffect::recordFlipInvocation();
    // Preserve the source format and alpha; both preview and export use this CPU path.
    return input.mirrored(mode != 1, mode != 0);
}

QImage VideoEffectProcessor::applyMirror(const QImage &input, int mode)
{
    // Mirror has no neutral mode: adding it intentionally transforms the frame.
    // Negative modes are reserved as an explicit no-op for callers/tests.
    if (mode < 0 || mode > 3)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();

    return generateArgb(w, h, [&](int x, int y) {
        int sx = x;
        int sy = y;
        switch (mode) {
        case 0:
            if (x >= w / 2)
                sx = w - 1 - x;
            break;
        case 1:
            if (x < w / 2)
                sx = w - 1 - x;
            break;
        case 2:
            if (y >= h / 2)
                sy = h - 1 - y;
            break;
        default:
            if (y < h / 2)
                sy = h - 1 - y;
            break;
        }
        return src.pixel(sx, sy);
    });
}

template<class Sample>
static QImage polarMap(int w, int h, int type, double blend, Sample sample)
{
    const double cx = (w - 1) * 0.5;
    const double cy = (h - 1) * 0.5;
    const double denomX = qMax(1, w);
    const double denomY = qMax(1, h - 1);
    const double maxRadius = qMax(1e-9, qMin(w, h) * 0.5);

    return generateArgb(w, h, [&](int x, int y) -> QRgb {
        double mappedX = x;
        double mappedY = y;
        if (type == 0) {
            const double theta = (static_cast<double>(x) / denomX) * 2.0 * M_PI - M_PI;
            const double r = (static_cast<double>(y) / denomY) * maxRadius;
            mappedX = cx + std::cos(theta) * r;
            mappedY = cy + std::sin(theta) * r;
        } else {
            const double nx = (static_cast<double>(x) - cx) / maxRadius;
            const double ny = (static_cast<double>(y) - cy) / maxRadius;
            const double r = qBound(0.0, std::sqrt(nx * nx + ny * ny), 1.0);
            const double theta = std::atan2(ny, nx);
            mappedX = ((theta + M_PI) / (2.0 * M_PI)) * denomX;
            mappedY = r * denomY;
        }

        const int sx = static_cast<int>(std::round(x + blend * (mappedX - x)));
        const int sy = static_cast<int>(std::round(y + blend * (mappedY - y)));
        return sample(sx, sy);
    });
}

QImage videoeffect::polarIndices(QSize size, int type, double blend)
{
    return polarMap(size.width(), size.height(), type, blend, [size](int x, int y) {
        return QRgb(qBound(0, x, size.width()-1)) | (QRgb(qBound(0, y, size.height()-1)) << 16);
    });
}

QImage VideoEffectProcessor::applyPolarCoordinates(const QImage &input, int type, double amount)
{
    const double blend = qBound(0.0, amount, 1.0);
    if (blend <= 0.0)
        return input;

    const ArgbSource src(input);
    return polarMap(src.width(), src.height(), type, blend,
        [&](int x, int y) { return src.pixel(x, y); });
}

QImage VideoEffectProcessor::applyMotionTile(const QImage &input, int tilesX, int tilesY, bool mirrorEdges)
{
    const int tx = qBound(1, tilesX, 10);
    const int ty = qBound(1, tilesY, 10);
    // MotionTile becomes a true transform once either tile count exceeds one;
    // the 1x1 setting is the explicit neutral case.
    if (tx == 1 && ty == 1)
        return input;

    const ArgbSource src(input);
    const int w = src.width();
    const int h = src.height();

    auto tileCoord = [mirrorEdges](int pos, int size, int tiles) -> int {
        if (size <= 1)
            return 0;
        const int scaled = pos * tiles;
        const int segment = scaled / size;
        int local = scaled % size;
        if (local < 0)
            local += size;
        if (mirrorEdges && (segment % 2) != 0)
            local = size - 1 - local;
        return qBound(0, local, size - 1);
    };

    return generateArgb(w, h, [&](int x, int y) -> QRgb {
    const int sy = tileCoord(y, h, ty);
        const int sx = tileCoord(x, w, tx);
        return src.pixel(sx, sy);
    });
}

QImage VideoEffectProcessor::applyFilmGrain(const QImage &input, double amount,
                                            int size, double colorAmount,
                                            bool seedPerFrame)
{
    const double strength = qBound(0.0, amount, 1.0);
    if (input.isNull() || strength <= 0.0)
        return input;

    const int grainSize = qBound(1, size, 4);
    const double chroma = qBound(0.0, colorAmount, 1.0);
    const ArgbSource source(input);

    // applyEffect has no frame timestamp. When per-frame seeding is enabled,
    // derive the seed from the decoded pixels so preview/export calls with the
    // same source frame produce exactly the same grain without mutable state.
    const std::uint32_t frameSeed = seedPerFrame
        ? videoeffect::grainFrameSeed(source.image())
        : 0x6d2b79f5u;
    const double amplitude = strength * 64.0;

    auto signedNoise = [](std::uint32_t value) -> double {
        const int centered = static_cast<int>(value & 0xffffu) - 32768;
        return static_cast<double>(centered) / 32768.0;
    };

    return mapArgb(source, [&](QRgb pixel, int x, int y) -> QRgb {
        const std::uint32_t cellY = static_cast<std::uint32_t>(y / grainSize);
        const std::uint32_t cellX = static_cast<std::uint32_t>(x / grainSize);
        const std::uint32_t pixelSeed = grainHash(
            frameSeed ^ (cellX * 0x9e3779b9u) ^ (cellY * 0x85ebca6bu));
        const double lumaNoise = signedNoise(pixelSeed);
        const double redNoise = signedNoise(grainHash(pixelSeed ^ 0xa511e9b3u));
        const double greenNoise = signedNoise(grainHash(pixelSeed ^ 0x63d83595u));
        const double blueNoise = signedNoise(grainHash(pixelSeed ^ 0xc2b2ae35u));
        const double lumaWeight = 1.0 - chroma;
        const int r = clamp255d(qRed(pixel) + amplitude
                                * (lumaNoise * lumaWeight + redNoise * chroma));
        const int g = clamp255d(qGreen(pixel) + amplitude
                                * (lumaNoise * lumaWeight + greenNoise * chroma));
        const int b = clamp255d(qBlue(pixel) + amplitude
                                * (lumaNoise * lumaWeight + blueNoise * chroma));
        return qRgba(r, g, b, qAlpha(pixel));
    });
}

template<class Sample>
static QImage cornerPinMap(int w, int h, double hTilt, double vTilt, Sample sample)
{
    const double cx = (w - 1) * 0.5;
    const double cy = (h - 1) * 0.5;
    const double halfW = qMax(0.5, (w - 1) * 0.5);
    const double halfH = qMax(0.5, (h - 1) * 0.5);

    return generateArgb(w, h, [&](int x, int y) -> QRgb {
        const double ny = (static_cast<double>(y) - cy) / halfH;
        const double nx = (static_cast<double>(x) - cx) / halfW;
        const double scaleX = qMax(0.25, 1.0 + hTilt * ny);
        const double scaleY = qMax(0.25, 1.0 + vTilt * nx);
        const int sx = static_cast<int>(std::round(cx + (x - cx) / scaleX));
        const int sy = static_cast<int>(std::round(cy + (y - cy) / scaleY));
        return sample(sx, sy);
    });
}

QImage videoeffect::cornerPinIndices(QSize size, double hTilt, double vTilt)
{
    return cornerPinMap(size.width(), size.height(), hTilt, vTilt, [size](int x, int y) {
        return QRgb(qBound(0, x, size.width()-1)) | (QRgb(qBound(0, y, size.height()-1)) << 16);
    });
}

QImage VideoEffectProcessor::applyCornerPinSimple(const QImage &input,
                                                  double horizontalTilt,
                                                  double verticalTilt)
{
    const double hTilt = qBound(-100.0, horizontalTilt, 100.0) / 200.0;
    const double vTilt = qBound(-100.0, verticalTilt, 100.0) / 200.0;
    if (hTilt == 0.0 && vTilt == 0.0)
        return input;

    const ArgbSource src(input);
    return cornerPinMap(src.width(), src.height(), hTilt, vTilt,
        [&](int x, int y) { return src.pixel(x, y); });
}

namespace {
thread_local bool lensDistortionEnabled = true;
thread_local int lensDistortionCalls = 0;
thread_local bool transparentEdgeFill = false;
}

VideoEffectProcessor::TransparentEdgeFillScope::TransparentEdgeFillScope(bool transparent)
    : m_previous(transparentEdgeFill)
{
    transparentEdgeFill = transparent;
}

VideoEffectProcessor::TransparentEdgeFillScope::~TransparentEdgeFillScope()
{
    transparentEdgeFill = m_previous;
}

void VideoEffectProcessor::setLensDistortionEnabledForTesting(bool enabled)
{
    lensDistortionEnabled = enabled;
}

bool VideoEffectProcessor::isLensDistortionEnabledForTesting()
{
    return lensDistortionEnabled;
}

bool VideoEffectProcessor::isTransparentEdgeFillActive()
{
    return transparentEdgeFill;
}

void VideoEffectProcessor::recordLensDistortionInvocation()
{
    ++lensDistortionCalls;
}

void VideoEffectProcessor::resetLensDistortionInvocationCount()
{
    lensDistortionCalls = 0;
}

int VideoEffectProcessor::lensDistortionInvocationCount()
{
    return lensDistortionCalls;
}

QImage VideoEffectProcessor::applyLensDistortion(const QImage &input,
                                                 const VideoEffect &effect)
{
    auto parameter = [&](const char *name, double lo, double hi, double fallback) {
        const double v = effectctrl::paramValue(effect, QString::fromLatin1(name));
        return std::isfinite(v) ? qBound(lo, v, hi) : fallback;
    };
    const double k1 = parameter("k1", -0.5, 0.5, 0.0);
    const double k2 = parameter("k2", -0.5, 0.5, 0.0);
    const double scale = parameter("scale", 0.5, 2.0, 1.0);
    const double centerX = parameter("centerX", -0.5, 0.5, 0.0);
    const double centerY = parameter("centerY", -0.5, 0.5, 0.0);
    // Return the original storage, including format, alpha and row padding.
    if (!lensDistortionEnabled || input.isNull()
        || (k1 == 0.0 && k2 == 0.0 && scale == 1.0
            && centerX == 0.0 && centerY == 0.0))
        return input;
    recordLensDistortionInvocation();
    // US-1301: ARGB32 so the source alpha is resampled with RGB (same bilinear
    // weights). Outside the source: opaque black, or transparent for alpha media.
    // RGBA8888 は直接読み、出力の ARGB32 (little-endian で B,G,R,A) に合わせて byte を選ぶ。
    static_assert(Q_BYTE_ORDER == Q_LITTLE_ENDIAN, "channel map assumes little-endian ARGB32");
    const bool rgba = input.format() == QImage::Format_RGBA8888;
    const QImage src = rgba ? input : input.convertToFormat(QImage::Format_ARGB32);
    const int srcChannel[4] = {rgba ? 2 : 0, 1, rgba ? 0 : 2, 3};
    QImage out(src.size(), QImage::Format_ARGB32);
    out.fill(videoeffect::transparentLensEdge(effect, transparentEdgeFill) ? Qt::transparent : Qt::black);
    const double shortSide = std::min(src.width(), src.height());
    const double radius = shortSide * 0.5;
    // Integer coordinates denote pixel centers. GLSL uses uv*size - 0.5.
    const double cx = (src.width() - 1) * 0.5 + centerX * shortSide;
    const double cy = (src.height() - 1) * 0.5 + centerY * shortSide;
    parallelImageRows(out, [&](uchar *dst, int py) {
        for (int px = 0; px < out.width(); ++px) {
            const double x = (px - cx) / radius;
            const double y = (py - cy) / radius;
            const double r2 = x * x + y * y;
            const double factor = (1.0 + k1 * r2 + k2 * r2 * r2) / scale;
            const double sx = cx + radius * x * factor;
            const double sy = cy + radius * y * factor;
            if (sx < 0.0 || sy < 0.0 || sx > src.width() - 1.0
                || sy > src.height() - 1.0)
                continue; // The fill; opaque black matches kFragLensDistortion.
            const int x0 = static_cast<int>(std::floor(sx));
            const int y0 = static_cast<int>(std::floor(sy));
            const int x1 = std::min(x0 + 1, src.width() - 1);
            const int y1 = std::min(y0 + 1, src.height() - 1);
            const double fx = sx - x0, fy = sy - y0;
            const uchar *a = src.constScanLine(y0);
            const uchar *b = src.constScanLine(y1);
            for (int ch = 0; ch < 4; ++ch) {
                const int from = srcChannel[ch];
                const double top = a[x0 * 4 + from] * (1.0 - fx) + a[x1 * 4 + from] * fx;
                const double bottom = b[x0 * 4 + from] * (1.0 - fx) + b[x1 * 4 + from] * fx;
                dst[px * 4 + ch] = static_cast<uchar>(clamp255d(top * (1.0 - fy) + bottom * fy));
            }
        }
    });
    return out;
}

namespace {
thread_local bool logToRec709Enabled = true;
thread_local int logToRec709Calls = 0;

}

bool videoeffect::logEnabledForTest() { return logToRec709Enabled; }
void videoeffect::recordLogInvocation() { if (logToRec709Calls < INT_MAX) ++logToRec709Calls; }

float videoeffect::decodeCameraLog(float v, int input)
{
    switch (input) {
    case 0:
        return v >= 171.2102946929f / 1023.0f
            ? std::pow(10.0f, (v * 1023.0f - 420.0f) / 261.5f) * 0.19f - 0.01f
            : (v * 1023.0f - 95.0f) * 0.01125f / (171.2102946929f - 95.0f);
    case 1:
        return v > 5.367655f * 0.010591f + 0.092809f
            ? (std::pow(10.0f, (v - 0.385537f) / 0.247190f) - 0.052272f) / 5.555556f
            : (v - 0.092809f) / 5.367655f;
    case 2:
        return v >= 0.181f
            ? std::pow(10.0f, (v - 0.598206f) / 0.241514f) - 0.00873f
            : (v - 0.125f) / 5.6f;
    default: {
        const float black = std::pow(10.0f, (95.0f - 685.0f) * 0.002f / 0.6f);
        return (std::pow(10.0f, (v * 1023.0f - 685.0f) * 0.002f / 0.6f) - black)
            / (1.0f - black);
    }
    }
}

void VideoEffectProcessor::setLogToRec709EnabledForTesting(bool enabled)
{
    logToRec709Enabled = enabled;
    logToRec709Calls = 0;
}

int VideoEffectProcessor::logToRec709InvocationCountForTesting()
{
    return logToRec709Calls;
}

void VideoEffectProcessor::logToRec709Gamut(int input, float &r, float &g, float &b)
{
    static constexpr float matrices[4][3][3] = {
        {{1.6269474f, -0.5401385f, -0.0868088f},
         {-0.1785155f, 1.4179409f, -0.2394254f},
         {-0.0444361f, -0.1959718f, 1.2404079f}},
        {{1.617523f, -0.537287f, -0.080237f},
         {-0.070573f, 1.334613f, -0.264040f},
         {-0.021102f, -0.226954f, 1.248056f}},
        {{1.806576f, -0.695697f, -0.110879f},
         {-0.170090f, 1.305955f, -0.135865f},
         {-0.025206f, -0.154468f, 1.179674f}},
        {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}
    };
    const auto &m = matrices[std::clamp(input, 0, 3)];
    const float nr = m[0][0] * r + m[0][1] * g + m[0][2] * b;
    const float ng = m[1][0] * r + m[1][1] * g + m[1][2] * b;
    const float nb = m[2][0] * r + m[2][1] * g + m[2][2] * b;
    r = nr; g = ng; b = nb;
}

QImage VideoEffectProcessor::applyLogToRec709(const QImage &input, const VideoEffect &effect)
{
    if (!logToRec709Enabled || input.isNull()) return input;
    videoeffect::recordLogInvocation();
    const auto bounded = [](double v, double low, double high) {
        return std::isfinite(v) ? std::clamp(v, low, high) : 0.0;
    };
    const int camera = static_cast<int>(std::round(bounded(effect.param1, 0.0, 3.0)));
    const int output = static_cast<int>(std::round(bounded(effect.param3, 0.0, 2.0)));
    const float exposure = std::exp2(static_cast<float>(bounded(effect.param2, -3.0, 3.0)));
    const auto encode = [output](float linear) {
        float v = std::clamp(linear, 0.0f, 1.0f);
        if (output == 0) v = std::pow(v, 1.0f / 2.4f);
        else if (output == 2)
            v = v < 0.018f ? 4.5f * v : 1.099f * std::pow(v, 0.45f) - 0.099f;
        return static_cast<uchar>(std::clamp(std::lround(v * 255.0f), 0L, 255L));
    };
    // CPU SSOT: VideoPlayer and tlrender both reach this through applyEffectStack.
    // Preserve alpha here without changing any other effect's format contract.
    QImage result = argb32Copy(input);
    const int w = result.width();
    parallelImageRows(result, [&](uchar *line, int) {
        auto *pixels = reinterpret_cast<QRgb *>(line);
        for (int x = 0; x < w; ++x) {
            const QRgb p = pixels[x];
            float r = videoeffect::decodeCameraLog(qRed(p) / 255.0f, camera) * exposure;
            float g = videoeffect::decodeCameraLog(qGreen(p) / 255.0f, camera) * exposure;
            float b = videoeffect::decodeCameraLog(qBlue(p) / 255.0f, camera) * exposure;
            logToRec709Gamut(camera, r, g, b);
            pixels[x] = qRgba(encode(r), encode(g), encode(b), qAlpha(p));
        }
    });
    return result;
}

// US-404: shared CPU kernels for clip-local preview and timeline export.
namespace {
thread_local bool g_warpEnabled = true;
thread_local int g_warpInvocations = 0;
constexpr double kWarpTau = 6.28318530717958647692;

double warpParam(double value, double low, double high)
{
    return std::isfinite(value) ? std::clamp(value, low, high) : low;
}

bool skipWarp(const QImage &image, const VideoEffect &effect)
{
    return !g_warpEnabled || image.isNull() || !std::isfinite(effect.param1)
        || effect.param1 == 0.0;
}

WarpConfig radialWarpConfig(const QImage &image, WarpType type, double radius)
{
    WarpConfig config;
    config.type = type;
    // Individual WarpDistortion kernels take pixel coordinates and radii.
    config.center = QPointF(image.width() * 0.5, image.height() * 0.5);
    config.radius = warpParam(radius, 0.0, 1.0) * std::min(image.width(), image.height());
    return config;
}
}

bool videoeffect::warpEnabledForTest() { return g_warpEnabled; }
void videoeffect::recordWarpInvocation() { ++g_warpInvocations; }

void VideoEffectProcessor::setWarpEnabledForTesting(bool enabled)
{
    g_warpEnabled = enabled;
    g_warpInvocations = 0;
}

int VideoEffectProcessor::warpInvocationCountForTesting()
{
    return g_warpInvocations;
}

QImage VideoEffectProcessor::applyWarpWave(const QImage &input, const VideoEffect &effect)
{
    if (skipWarp(input, effect)) return input;
    WarpConfig config;
    config.type = WarpType::Wave;
    config.amplitude = warpParam(effect.param1, 0.0, 100.0);
    if (config.amplitude == 0.0) return input;
    // UI frequency is cycles over image height; phase is cycles, not radians.
    config.frequency = kWarpTau * warpParam(effect.param2, 0.1, 20.0) / input.height();
    config.phase = kWarpTau * warpParam(effect.param3, 0.0, 1.0);
    ++g_warpInvocations;
    // The legacy kernel offsets Y as a function of X. Transposing both sides
    // gives horizontal displacement per row without changing that kernel.
    const QTransform transpose(0, 1, 1, 0, 0, 0);
    return WarpDistortion::applyWave(input.transformed(transpose), config.amplitude,
                                    config.frequency, config.phase).transformed(transpose);
}

QImage VideoEffectProcessor::applyWarpRipple(const QImage &input, const VideoEffect &effect)
{
    if (skipWarp(input, effect)) return input;
    WarpConfig config = radialWarpConfig(input, WarpType::Ripple, effect.param3);
    config.amplitude = warpParam(effect.param1, 0.0, 100.0);
    if (config.radius == 0.0 || config.amplitude == 0.0) return input;
    config.frequency = kWarpTau * warpParam(effect.param2, 0.1, 20.0)
        / std::min(input.width(), input.height());
    ++g_warpInvocations;
    QImage result = WarpDistortion::applyRipple(input, config.center,
                                               config.amplitude, config.frequency);
    // Ripple's legacy signature has no radius. Restore the exterior exactly.
    const ArgbSource source(input);
    const int w = result.width();
    parallelImageRows(result, [&](uchar *line, int y) {
        auto *row = reinterpret_cast<QRgb *>(line);
        for (int x = 0; x < w; ++x) {
            const double dx = x - config.center.x(), dy = y - config.center.y();
            if (dx * dx + dy * dy >= config.radius * config.radius)
                row[x] = source.pixel(x, y);
        }
    });
    return result;
}

QImage VideoEffectProcessor::applyWarpSpherize(const QImage &input, const VideoEffect &effect)
{
    if (skipWarp(input, effect)) return input;
    WarpConfig config = radialWarpConfig(input, WarpType::Spherize, effect.param2);
    if (config.radius == 0.0) return input;
    config.amount = warpParam(effect.param1, -1.0, 1.0);
    ++g_warpInvocations;
    return WarpDistortion::applySpherize(input, config.center, config.radius, config.amount);
}

QImage VideoEffectProcessor::applyWarpFisheye(const QImage &input, const VideoEffect &effect)
{
    if (skipWarp(input, effect)) return input;
    WarpConfig config = radialWarpConfig(input, WarpType::Fisheye, 0.5);
    const double amount = warpParam(effect.param1, 0.0, 1.0);
    if (amount == 0.0) return input;
    // Kernel power=1 is identity; >1 samples inward, moving features outward.
    config.amount = 1.0 + amount;
    ++g_warpInvocations;
    return WarpDistortion::applyFisheye(input, config.center, config.radius, config.amount);
}

QImage VideoEffectProcessor::applyWarpPinch(const QImage &input, const VideoEffect &effect)
{
    if (skipWarp(input, effect)) return input;
    WarpConfig config = radialWarpConfig(input, WarpType::Pinch, effect.param2);
    const double amount = warpParam(effect.param1, 0.0, 1.0);
    if (config.radius == 0.0 || amount == 0.0) return input;
    // Kernel exponent=1/amount: >1 samples outward, moving features inward.
    config.amount = 1.0 + amount;
    ++g_warpInvocations;
    return WarpDistortion::applyPinch(input, config.center, config.radius, config.amount);
}

// ===== 行単位の並列実行 (videoeffect::parallelRows) =====
// 引き継ぐ thread_local をすべて参照するため、それらの定義より後 (ファイル末尾) に置く。
namespace videoeffect {
namespace {

std::atomic<int> g_workerCountOverride{0};
thread_local bool t_inParallelRows = false;

// globalInstance() とは独立した専用プール。終了時の join 待ちを避けるため破棄しない。
QThreadPool &rowWorkerPool()
{
    static QThreadPool *const pool = new QThreadPool;
    return *pool;
}

int effectiveWorkerCount()
{
    const int forced = g_workerCountOverride.load(std::memory_order_relaxed);
    return forced > 0 ? forced : std::max(1, QThread::idealThreadCount());
}

// 呼び出し側スレッドの thread_local な挙動フラグ。ワーカーへ引き継ぐ。
// このファイルに thread_local なフラグを足したら、ここにも加えること。
struct BehaviorFlags {
    bool colorwarperDisabled;
    bool safeLeaveColor;
    bool effectMaskOff;
    bool keyers;
    bool flip;
    bool lensDistortion;
    bool transparentEdge;
    bool logToRec709;
    bool warp;
};

BehaviorFlags currentFlags()
{
    BehaviorFlags flags;
    flags.colorwarperDisabled = colorwarper::disabledForTest;
    flags.safeLeaveColor = ::safeLeaveColorEnabled;
    flags.effectMaskOff = ::effectMaskDisabled;
    flags.keyers = ::keyersEnabledForTesting;
    flags.flip = ::flipEnabledForTesting;
    flags.lensDistortion = ::lensDistortionEnabled;
    flags.transparentEdge = ::transparentEdgeFill;
    flags.logToRec709 = ::logToRec709Enabled;
    flags.warp = ::g_warpEnabled;
    return flags;
}

void installFlags(const BehaviorFlags &flags)
{
    colorwarper::disabledForTest = flags.colorwarperDisabled;
    ::safeLeaveColorEnabled = flags.safeLeaveColor;
    ::effectMaskDisabled = flags.effectMaskOff;
    ::keyersEnabledForTesting = flags.keyers;
    ::flipEnabledForTesting = flags.flip;
    ::lensDistortionEnabled = flags.lensDistortion;
    ::transparentEdgeFill = flags.transparentEdge;
    ::logToRec709Enabled = flags.logToRec709;
    ::g_warpEnabled = flags.warp;
}

// thread_local な呼び出し回数カウンタ。ワーカー上の増分は呼び出し側へ合算し、
// 呼び出し側から見える回数を逐次実行と同じにする。
constexpr int kCounterCount = 8;

void readCounters(int (&out)[kCounterCount])
{
    out[0] = colorwarper::callsForTest;
    out[1] = ::safeLeaveColorCalls;
    out[2] = ::effectMaskCalls;
    out[3] = ::keyersCallsForTesting;
    out[4] = ::flipCallsForTesting;
    out[5] = ::lensDistortionCalls;
    out[6] = ::logToRec709Calls;
    out[7] = ::g_warpInvocations;
}

void writeCounters(const int (&in)[kCounterCount])
{
    colorwarper::callsForTest = in[0];
    ::safeLeaveColorCalls = in[1];
    ::effectMaskCalls = in[2];
    ::keyersCallsForTesting = in[3];
    ::flipCallsForTesting = in[4];
    ::lensDistortionCalls = in[5];
    ::logToRec709Calls = in[6];
    ::g_warpInvocations = in[7];
}

struct RowJob {
    const std::function<void(int, int)> *fn = nullptr;
    BehaviorFlags flags{};
    std::mutex mutex;
    std::condition_variable done;
    int pending = 0;
    long long counterDelta[kCounterCount] = {};
    std::exception_ptr error;
};

// 呼び出し側スレッドで自分の担当チャンクを実行する間、入れ子呼び出しを逐次にする。
class InsideScope {
public:
    InsideScope() : m_previous(t_inParallelRows) { t_inParallelRows = true; }
    ~InsideScope() { t_inParallelRows = m_previous; }
    InsideScope(const InsideScope &) = delete;
    InsideScope &operator=(const InsideScope &) = delete;

private:
    bool m_previous;
};

// ワーカー上でタスクを実行する間だけ呼び出し側のフラグを入れ、終了時にワーカー自身の値へ戻す。
class WorkerStateScope {
public:
    explicit WorkerStateScope(const BehaviorFlags &flags)
        : m_flags(currentFlags()), m_inside(t_inParallelRows)
    {
        readCounters(m_counters);
        installFlags(flags);
        t_inParallelRows = true;
    }
    ~WorkerStateScope()
    {
        writeCounters(m_counters);
        installFlags(m_flags);
        t_inParallelRows = m_inside;
    }
    WorkerStateScope(const WorkerStateScope &) = delete;
    WorkerStateScope &operator=(const WorkerStateScope &) = delete;

    void addCounterDelta(long long (&delta)[kCounterCount]) const
    {
        int now[kCounterCount];
        readCounters(now);
        for (int i = 0; i < kCounterCount; ++i)
            delta[i] += static_cast<long long>(now[i]) - m_counters[i];
    }

private:
    BehaviorFlags m_flags;
    bool m_inside;
    int m_counters[kCounterCount];
};

void runWorkerChunk(RowJob &job, int yStart, int yEnd)
{
    long long delta[kCounterCount] = {};
    std::exception_ptr error;
    {
        WorkerStateScope scope(job.flags);
        try {
            (*job.fn)(yStart, yEnd);
        } catch (...) {
            error = std::current_exception();
        }
        scope.addCounterDelta(delta);
    }
    // 待機側は pending == 0 を見てから job を破棄するので、通知はロック内で行う。
    std::lock_guard<std::mutex> lock(job.mutex);
    for (int i = 0; i < kCounterCount; ++i)
        job.counterDelta[i] += delta[i];
    if (error && !job.error)
        job.error = error;
    if (--job.pending == 0)
        job.done.notify_all();
}

} // namespace

void setWorkerThreadCountForTest(int count)
{
    g_workerCountOverride.store(std::max(0, count), std::memory_order_relaxed);
}

int workerThreadCountForTest()
{
    return effectiveWorkerCount();
}

void parallelRows(int height, int grain, const std::function<void(int yStart, int yEnd)> &fn)
{
    if (height <= 0)
        return;
    grain = std::max(1, grain);
    const int workers = effectiveWorkerCount();
    // 入れ子 (呼び出し側の担当チャンク内・ワーカー内) は逐次。プールのタスクが別タスクを
    // 待つことはないので、プールが埋まっていてもデッドロックしない。
    if (t_inParallelRows || workers <= 1 || height <= grain) {
        // 逐次経路でも入れ子フラグを立てる。外側が逐次でロックを保持したまま内側を呼んでも、
        // 内側は逐次になりプールのタスクがそのロックを待ってデッドロックすることはない。
        InsideScope inside;
        fn(0, height);
        return;
    }
    // チャンクは grain 行以上・最大 workers 個。チャンク i は参加者 i に固定で割り当てる
    // (呼び出し側 = 0、プールのタスク = 1..chunks-1)。各参加者が必ず 1 チャンクを受け持つ。
    const int chunks = std::min(workers, height / grain);
    if (chunks <= 1) {
        InsideScope inside;
        fn(0, height);
        return;
    }
    auto chunkStart = [height, chunks](int index) {
        return static_cast<int>(static_cast<long long>(height) * index / chunks);
    };

    QThreadPool &pool = rowWorkerPool();
    {
        static std::mutex growMutex;
        std::lock_guard<std::mutex> lock(growMutex);
        if (pool.maxThreadCount() < chunks - 1)
            pool.setMaxThreadCount(chunks - 1);
    }

    RowJob job;
    job.fn = &fn;
    job.flags = currentFlags();
    job.pending = chunks - 1;
    int dispatched = 0;
    try {
        for (int i = 1; i < chunks; ++i) {
            RowJob *const jobPtr = &job;
            const int yStart = chunkStart(i);
            const int yEnd = chunkStart(i + 1);
            pool.start([jobPtr, yStart, yEnd] { runWorkerChunk(*jobPtr, yStart, yEnd); });
            ++dispatched;
        }
    } catch (...) {
        // 投入できなかった分は待たない (例外は呼び出し側へ再送出する)。
        std::lock_guard<std::mutex> lock(job.mutex);
        job.pending -= (chunks - 1) - dispatched;
        if (!job.error)
            job.error = std::current_exception();
    }

    std::exception_ptr callerError;
    {
        InsideScope inside;
        try {
            fn(chunkStart(0), chunkStart(1));
        } catch (...) {
            callerError = std::current_exception();
        }
    }

    std::unique_lock<std::mutex> lock(job.mutex);
    job.done.wait(lock, [&job] { return job.pending == 0; });
    int counters[kCounterCount];
    readCounters(counters);
    for (int i = 0; i < kCounterCount; ++i) {
        const long long sum = static_cast<long long>(counters[i]) + job.counterDelta[i];
        counters[i] = static_cast<int>(std::clamp<long long>(sum, 0, INT_MAX));
    }
    writeCounters(counters);
    if (callerError)
        std::rethrow_exception(callerError);
    if (job.error)
        std::rethrow_exception(job.error);
}

} // namespace videoeffect
