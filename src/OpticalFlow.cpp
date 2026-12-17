#include "OpticalFlow.h"
#include "VideoEffect.h"    // videoeffect::parallelRows

#include <QColor>
#include <QPainter>

#include <algorithm>  // std::min, std::max, std::clamp
#include <atomic>
#include <cfenv>
#include <cmath>      // std::sqrt, std::atan2, std::floor, std::round, std::isnan
#include <cstdint>    // std::int64_t
#include <limits>     // std::numeric_limits
#include <new>        // std::bad_alloc

namespace opticalflow {

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

namespace {

// Gives the current thread the given rounding mode for one scope and puts its
// own back afterwards. A negative mode leaves the thread untouched.
class ScopedRoundingMode
{
public:
    explicit ScopedRoundingMode(int mode)
    {
        if (mode < 0)
            return;
        const int current = std::fegetround();
        if (current != mode) {
            m_previous = current;
            std::fesetround(mode);
        }
    }
    ~ScopedRoundingMode()
    {
        if (m_previous >= 0)
            std::fesetround(m_previous);
    }
    ScopedRoundingMode(const ScopedRoundingMode&) = delete;
    ScopedRoundingMode& operator=(const ScopedRoundingMode&) = delete;

private:
    int m_previous = -1;
};

// Runs fn(start, end) over [0, count). Pool workers do not take over the
// caller's rounding mode, so for floating-point work each chunk adopts it. If
// it cannot be read, such work stays on the calling thread.
template <typename Fn>
void runRowsSafe(int count, int grain, bool usesFloat, const Fn& fn)
{
    if (count <= 0) return;
    const int callerRound = usesFloat ? std::fegetround() : -1;
    if (usesFloat && callerRound < 0) {
        fn(0, count);
        return;
    }

    // parallelRows hands out contiguous chunks in order and, if handing one out
    // fails, waits for those already started before rethrowing. So everything
    // below doneEnd has run; only the remainder is run again here.
    std::atomic<int> doneEnd{0};
    try {
        videoeffect::parallelRows(count, grain, [&fn, &doneEnd, callerRound](int start, int end) {
            const ScopedRoundingMode rounding(callerRound);
            fn(start, end);
            int seen = doneEnd.load();
            while (seen < end && !doneEnd.compare_exchange_weak(seen, end)) {
            }
        });
    } catch (const std::bad_alloc&) {
        const int done = doneEnd.load();
        if (done < count) fn(done, count);
    }
}

// True if v really holds width*height vectors.
bool isValidFlowField(const FlowField& flow)
{
    return flow.width > 0 && flow.height > 0
        && static_cast<std::int64_t>(flow.width) * flow.height
               <= static_cast<std::int64_t>(flow.v.size());
}

// Sizes an empty field to width x height zero vectors. Returns false if that
// many cannot be addressed or allocated.
bool allocateFlow(FlowField& flow, int width, int height)
{
    if (width <= 0 || height <= 0) return false;
    const std::int64_t count = static_cast<std::int64_t>(width) * height;
    constexpr std::int64_t kMaxCount = static_cast<std::int64_t>(
        std::numeric_limits<qsizetype>::max() / sizeof(QPointF));
    if (count > kMaxCount) return false;
    try {
        flow.v.resize(static_cast<qsizetype>(count));
    } catch (const std::bad_alloc&) {
        return false;
    }
    flow.width  = width;
    flow.height = height;
    return true;
}

// Convert any QImage format to 8-bit grayscale (Format_Grayscale8).
QImage toGray(const QImage& img)
{
    if (img.isNull()) return {};
    if (img.format() == QImage::Format_Grayscale8) return img;
    return img.convertToFormat(QImage::Format_Grayscale8);
}

// Downsample image by factor 2 (simple 2×2 box average) → grayscale.
QImage downsample2(const QImage& src)
{
    if (src.isNull() || src.width() < 2 || src.height() < 2) return src;
    int w2 = src.width()  / 2;
    int h2 = src.height() / 2;
    QImage dst(w2, h2, QImage::Format_Grayscale8);
    if (dst.isNull()) return {};  // the caller abandons the estimate
    for (int y = 0; y < h2; ++y) {
        const uchar* r0 = src.scanLine(y * 2);
        const uchar* r1 = src.scanLine(y * 2 + 1);
        uchar* d = dst.scanLine(y);
        for (int x = 0; x < w2; ++x) {
            int v = (static_cast<int>(r0[x*2])   + static_cast<int>(r0[x*2+1])
                   + static_cast<int>(r1[x*2])   + static_cast<int>(r1[x*2+1])) / 4;
            d[x] = static_cast<uchar>(v);
        }
    }
    return dst;
}

// Sum of absolute differences between two blocks of size bs×bs.
// (ax,ay) top-left in image a; (bx,by) top-left in image b.
// Returns the largest int64 if any block pixel is out of bounds.
std::int64_t sad(const QImage& a, const QImage& b,
                 int ax, int ay, int bx, int by, int bs)
{
    constexpr std::int64_t kOutOfBounds = std::numeric_limits<std::int64_t>::max();
    int aw = a.width(),  ah = a.height();
    int bw = b.width(),  bh = b.height();
    if (ax < 0 || ay < 0 || ax + bs > aw || ay + bs > ah) return kOutOfBounds;
    if (bx < 0 || by < 0 || bx + bs > bw || by + bs > bh) return kOutOfBounds;
    std::int64_t acc = 0;
    for (int dy = 0; dy < bs; ++dy) {
        const uchar* ra = a.scanLine(ay + dy) + ax;
        const uchar* rb = b.scanLine(by + dy) + bx;
        for (int dx = 0; dx < bs; ++dx) {
            acc += std::abs(static_cast<int>(ra[dx]) - static_cast<int>(rb[dx]));
        }
    }
    return acc;
}

// True if candidate (dx, dy) with cost s beats the current best. Lower SAD wins;
// on an equal in-bounds SAD the smaller displacement wins, so flat or identical
// frames resolve to (0, 0) instead of the first offset scanned.
bool betterMatch(std::int64_t s, int dx, int dy,
                 std::int64_t bestSad, int bestDx, int bestDy)
{
    if (s < bestSad) return true;
    if (s != bestSad || s == std::numeric_limits<std::int64_t>::max()) return false;
    const std::int64_t mag  = static_cast<std::int64_t>(dx) * dx
                            + static_cast<std::int64_t>(dy) * dy;
    const std::int64_t best = static_cast<std::int64_t>(bestDx) * bestDx
                            + static_cast<std::int64_t>(bestDy) * bestDy;
    return mag < best;
}

// Build Gaussian pyramid (grayscale).  Level 0 = full res.
QVector<QImage> buildPyramid(const QImage& img, int levels)
{
    QVector<QImage> pyr;
    pyr.reserve(levels);
    QImage cur = toGray(img);
    pyr.push_back(cur);
    for (int l = 1; l < levels; ++l) {
        cur = downsample2(cur);
        pyr.push_back(cur);
    }
    return pyr;
}

// One 3×3 box-average smoothing pass over a flow field.
FlowField smoothFlow(const FlowField& f)
{
    if (!isValidFlowField(f)) return {};

    FlowField out;
    out.width  = f.width;
    out.height = f.height;
    try {
        out.v.resize(f.v.size());
    } catch (const std::bad_alloc&) {
        return {};
    }

    QPointF* outData = out.v.data();  // detach once, before the workers start

    runRowsSafe(f.height, 16, true, [&f, outData](int yStart, int yEnd) {
        for (int y = yStart; y < yEnd; ++y) {
            for (int x = 0; x < f.width; ++x) {
                double sx = 0.0, sy = 0.0;
                int cnt = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        int nx = x + dx, ny = y + dy;
                        if (nx >= 0 && nx < f.width && ny >= 0 && ny < f.height) {
                            const QPointF& q = f.v[static_cast<qsizetype>(ny) * f.width + nx];
                            sx += q.x();
                            sy += q.y();
                            ++cnt;
                        }
                    }
                }
                if (cnt > 0) {
                    outData[static_cast<qsizetype>(y) * f.width + x] = QPointF(sx / cnt, sy / cnt);
                } else {
                    outData[static_cast<qsizetype>(y) * f.width + x] = QPointF(0.0, 0.0);
                }
            }
        }
    });
    return out;
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// FlowField::at
// ---------------------------------------------------------------------------
QPointF FlowField::at(int x, int y) const
{
    if (!isValidFlowField(*this)) return QPointF(0.0, 0.0);
    x = std::clamp(x, 0, width  - 1);
    y = std::clamp(y, 0, height - 1);
    return v[static_cast<qsizetype>(y) * width + x];
}

// ---------------------------------------------------------------------------
// estimateFlow
// ---------------------------------------------------------------------------
FlowField estimateFlow(const QImage& a, const QImage& b, const FlowParams& p)
{
    if (a.isNull() || b.isNull()) return {};
    if (a.width() <= 0 || a.height() <= 0) return {};

    // Normalise b to same size as a if needed.
    QImage bScaled = (b.size() != a.size()) ? b.scaled(a.size(), Qt::IgnoreAspectRatio,
                                                         Qt::SmoothTransformation) : b;

    // Capped so that the block size shifts below stay well defined.
    int levels     = std::clamp(p.levels, 1, 16);
    // Clamped to the image so huge values cannot overflow the block / search
    // loops below (blocks and offsets past the image are out of bounds anyway).
    const int maxDim = std::max(a.width(), a.height());
    int blockSize  = std::max(1, std::min(p.blockSize, maxDim));
    int searchRange = std::clamp(p.searchRange, 1, maxDim);

    // Build pyramids (index 0 = full res, index levels-1 = coarsest).
    QVector<QImage> pyrA = buildPyramid(a,       levels);
    QVector<QImage> pyrB = buildPyramid(bScaled, levels);
    // Scaling, grayscale conversion or downsampling failed: give up.
    for (int l = 0; l < levels; ++l) {
        if (pyrA[l].isNull() || pyrB[l].isNull() || pyrA[l].size() != pyrB[l].size())
            return {};
    }

    int fullW = a.width();
    int fullH = a.height();

    // Flow at each pyramid level (in that level's coordinate space).
    // We start at the coarsest level with zero initial flow and refine.

    // Coarsest level dimensions.
    int coarseW = pyrA[levels - 1].width();
    int coarseH = pyrA[levels - 1].height();

    // Grid of flow vectors at the current working level.
    // We store one vector per *block* at coarse levels but expand to per-pixel
    // at the end.  For simplicity we store per-pixel throughout (wastes a bit
    // of memory on coarse levels but is clearer).

    // Current flow (per-pixel, in the coordinate space of the current level).
    FlowField cur;
    if (!allocateFlow(cur, coarseW, coarseH)) return {};

    // Coarsest-level block matching.
    {
        const QImage& la = pyrA[levels - 1];
        const QImage& lb = pyrB[levels - 1];
        int lw = la.width(), lh = la.height();
        int bs = std::max(1, blockSize >> (levels - 1));  // scale block size
        // Thin images (e.g. 64x1) would otherwise make every SAD window out of bounds.
        bs = std::clamp(bs, 1, std::max(1, std::min(lw, lh)));
        // Search range is per-level (not scaled further). Offsets past the level
        // are out of bounds, so clamping keeps ++dx far from INT_MAX.
        const int sr = std::clamp(searchRange, 0, std::max(lw, lh));

        // Blocks are independent (integer SAD, disjoint writes), so block rows
        // run in parallel.
        const int blockRows = lh > 0 ? (lh - 1) / bs + 1 : 0;
        QPointF* curData = cur.v.data();

        runRowsSafe(blockRows, std::max(1, 16 / bs), false, [&, curData](int rowStart, int rowEnd) {
            for (int row = rowStart; row < rowEnd; ++row) {
                const int by = row * bs;
                for (int bx = 0; bx < lw; bx += bs) {
                    int bestDx = 0, bestDy = 0;
                    std::int64_t bestSad = std::numeric_limits<std::int64_t>::max();

                    for (int dy = -sr; dy <= sr; ++dy) {
                        for (int dx = -sr; dx <= sr; ++dx) {
                            const std::int64_t s = sad(la, lb, bx, by, bx + dx, by + dy, bs);
                            if (betterMatch(s, dx, dy, bestSad, bestDx, bestDy)) {
                                bestSad = s;
                                bestDx  = dx;
                                bestDy  = dy;
                            }
                        }
                    }
                    // Assign to all pixels in this block.
                    for (int py = by; py < std::min(by + bs, lh); ++py) {
                        for (int px = bx; px < std::min(bx + bs, lw); ++px) {
                            curData[static_cast<qsizetype>(py) * lw + px] = QPointF(
                                static_cast<double>(bestDx),
                                static_cast<double>(bestDy));
                        }
                    }
                }
            }
        });
    }

    // Refine from coarse to fine (levels-2 down to 0).
    for (int l = levels - 2; l >= 0; --l) {
        const QImage& la = pyrA[l];
        const QImage& lb = pyrB[l];
        int lw = la.width(), lh = la.height();
        int bs = std::max(1, blockSize >> l);
        // Thin images (e.g. 64x1) would otherwise make every SAD window out of bounds.
        bs = std::clamp(bs, 1, std::max(1, std::min(lw, lh)));
        // Refinement search window (small), clamped as on the coarsest level.
        const int sr = std::clamp(searchRange, 0, std::max(lw, lh));

        // Upsample cur flow into the new level's coordinate space.
        // downsample2() returns its input unchanged when either side is < 2
        // (e.g. 64x1), so a level is not always half the size of the finer one.
        // Scale each axis by 2 only when that axis was actually halved;
        // otherwise the displacement would be doubled at every level.
        FlowField next;
        if (!allocateFlow(next, lw, lh)) return {};

        const int prevW = cur.width;
        const int prevH = cur.height;
        const bool upX = prevW < lw;
        const bool upY = prevH < lh;
        const double scaleX = upX ? 2.0 : 1.0;
        const double scaleY = upY ? 2.0 : 1.0;

        for (int py = 0; py < lh; ++py) {
            for (int px = 0; px < lw; ++px) {
                // Map this fine-level pixel to the coarser level.
                int cx = std::clamp(upX ? px / 2 : px, 0, prevW - 1);
                int cy = std::clamp(upY ? py / 2 : py, 0, prevH - 1);
                QPointF q = cur.v[static_cast<qsizetype>(cy) * prevW + cx];
                next.v[static_cast<qsizetype>(py) * lw + px] = QPointF(q.x() * scaleX, q.y() * scaleY);
            }
        }

        // Refine on a block grid with a small search around the propagated estimate.
        // Each block reads its initial estimate from its own pixels only, so
        // block rows are independent here as well.
        const int blockRows = lh > 0 ? (lh - 1) / bs + 1 : 0;
        QPointF* nextData = next.v.data();

        runRowsSafe(blockRows, std::max(1, 16 / bs), false, [&, nextData](int rowStart, int rowEnd) {
            for (int row = rowStart; row < rowEnd; ++row) {
                const int by = row * bs;
                for (int bx = 0; bx < lw; bx += bs) {
                    // Use the centre pixel's propagated flow as the initial estimate.
                    int cx = std::min(bx + bs / 2, lw - 1);
                    int cy = std::min(by + bs / 2, lh - 1);
                    QPointF init = nextData[static_cast<qsizetype>(cy) * lw + cx];
                    int initDx = static_cast<int>(std::round(init.x()));
                    int initDy = static_cast<int>(std::round(init.y()));

                    int bestDx = initDx, bestDy = initDy;
                    std::int64_t bestSad = std::numeric_limits<std::int64_t>::max();

                    // Small refinement window ±sr around the propagated estimate.
                    for (int dy = -sr; dy <= sr; ++dy) {
                        for (int dx = -sr; dx <= sr; ++dx) {
                            int tdx = initDx + dx;
                            int tdy = initDy + dy;
                            const std::int64_t s = sad(la, lb, bx, by, bx + tdx, by + tdy, bs);
                            if (betterMatch(s, tdx, tdy, bestSad, bestDx, bestDy)) {
                                bestSad = s;
                                bestDx  = tdx;
                                bestDy  = tdy;
                            }
                        }
                    }

                    // Write refined flow to all pixels in this block.
                    for (int py = by; py < std::min(by + bs, lh); ++py) {
                        for (int px = bx; px < std::min(bx + bs, lw); ++px) {
                            nextData[static_cast<qsizetype>(py) * lw + px] = QPointF(
                                static_cast<double>(bestDx),
                                static_cast<double>(bestDy));
                        }
                    }
                }
            }
        });

        cur = std::move(next);
    }

    // At this point cur is at full resolution (level 0).
    // But if levels==1, the coarse pass already worked at level 0 with the
    // per-block blockSize; cur.width/height may still equal fullW/fullH since
    // pyrA[0] == a.  Ensure the output dimensions match a exactly.
    if (cur.width != fullW || cur.height != fullH) {
        // Rescale by nearest-neighbour (should rarely happen).
        FlowField scaled;
        if (!allocateFlow(scaled, fullW, fullH)) return {};
        double sx = static_cast<double>(cur.width)  / fullW;
        double sy = static_cast<double>(cur.height) / fullH;
        double scaleVx = (cur.width  > 0) ? (static_cast<double>(fullW)  / cur.width)  : 1.0;
        double scaleVy = (cur.height > 0) ? (static_cast<double>(fullH)  / cur.height) : 1.0;
        for (int y = 0; y < fullH; ++y) {
            for (int x = 0; x < fullW; ++x) {
                int cx2 = std::clamp(static_cast<int>(x * sx), 0, cur.width  - 1);
                int cy2 = std::clamp(static_cast<int>(y * sy), 0, cur.height - 1);
                QPointF q = cur.v[static_cast<qsizetype>(cy2) * cur.width + cx2];
                scaled.v[static_cast<qsizetype>(y) * fullW + x] = QPointF(q.x() * scaleVx, q.y() * scaleVy);
            }
        }
        cur = std::move(scaled);
    }

    // Optional smoothing.
    if (p.smooth) {
        cur = smoothFlow(cur);
    }

    return cur;
}

// ---------------------------------------------------------------------------
// warpImage
// ---------------------------------------------------------------------------
QImage warpImage(const QImage& src, const FlowField& flow, double t)
{
    if (src.isNull()) return {};

    int w = src.width();
    int h = src.height();
    // An empty or short buffer, or a field of another size, is a mismatch
    // (see the header): checked before t==0 so it never passes as src.
    if (!isValidFlowField(flow) || flow.width != w || flow.height != h) return {};
    // For t==0, return a copy of src (no warp).
    if (t == 0.0) return src.copy();

    QImage out(w, h, QImage::Format_ARGB32);
    // Convert src to ARGB32 for uniform pixel access.
    const QImage srcARGB = src.format() == QImage::Format_ARGB32
        ? src
        : src.convertToFormat(QImage::Format_ARGB32);
    if (srcARGB.isNull() || out.isNull() || w <= 0 || h <= 0) return {};

    const uchar* srcBits = srcARGB.constBits();
    const qsizetype srcStride = srcARGB.bytesPerLine();
    uchar* dstBits = out.bits();
    const qsizetype dstStride = out.bytesPerLine();

    runRowsSafe(h, 16, true, [=, &flow](int yStart, int yEnd) {
        for (int y = yStart; y < yEnd; ++y) {
            QRgb* dstLine = reinterpret_cast<QRgb*>(dstBits + static_cast<qsizetype>(y) * dstStride);
            for (int x = 0; x < w; ++x) {
                QPointF fv = flow.at(x, y);
                double sx = x + t * fv.x();
                double sy = y + t * fv.y();

                // std::clamp passes NaN through; such a pixel is transparent black.
                if (std::isnan(sx) || std::isnan(sy)) {
                    dstLine[x] = 0;
                    continue;
                }

                // Edge-clamp.
                sx = std::clamp(sx, 0.0, static_cast<double>(w - 1));
                sy = std::clamp(sy, 0.0, static_cast<double>(h - 1));

                // Bilinear interpolation.
                int x0 = static_cast<int>(std::floor(sx));
                int y0 = static_cast<int>(std::floor(sy));
                int x1 = std::min(x0 + 1, w - 1);
                int y1 = std::min(y0 + 1, h - 1);
                double fx = sx - x0;
                double fy = sy - y0;

                const QRgb* row0 = reinterpret_cast<const QRgb*>(srcBits + static_cast<qsizetype>(y0) * srcStride);
                const QRgb* row1 = reinterpret_cast<const QRgb*>(srcBits + static_cast<qsizetype>(y1) * srcStride);
                QRgb c00 = row0[x0];
                QRgb c10 = row0[x1];
                QRgb c01 = row1[x0];
                QRgb c11 = row1[x1];

                double w00 = (1.0 - fx) * (1.0 - fy);
                double w10 = fx         * (1.0 - fy);
                double w01 = (1.0 - fx) * fy;
                double w11 = fx         * fy;

                int r = static_cast<int>(w00 * qRed(c00)   + w10 * qRed(c10)
                                       + w01 * qRed(c01)   + w11 * qRed(c11));
                int g = static_cast<int>(w00 * qGreen(c00) + w10 * qGreen(c10)
                                       + w01 * qGreen(c01) + w11 * qGreen(c11));
                int b2 = static_cast<int>(w00 * qBlue(c00)  + w10 * qBlue(c10)
                                        + w01 * qBlue(c01)  + w11 * qBlue(c11));
                int a  = static_cast<int>(w00 * qAlpha(c00) + w10 * qAlpha(c10)
                                        + w01 * qAlpha(c01) + w11 * qAlpha(c11));

                r  = std::clamp(r,  0, 255);
                g  = std::clamp(g,  0, 255);
                b2 = std::clamp(b2, 0, 255);
                a  = std::clamp(a,  0, 255);

                dstLine[x] = qRgba(r, g, b2, a);
            }
        }
    });
    return out;
}

// ---------------------------------------------------------------------------
// flowToColor
// ---------------------------------------------------------------------------
QImage flowToColor(const FlowField& flow)
{
    if (!isValidFlowField(flow)) return {};

    // Find max magnitude for normalisation.
    double maxMag = 1.0;  // avoid division by zero; at least 1 px
    for (const QPointF& q : flow.v) {
        double mag = std::sqrt(q.x() * q.x() + q.y() * q.y());
        if (mag > maxMag) maxMag = mag;
    }

    QImage out(flow.width, flow.height, QImage::Format_RGB32);
    if (out.isNull()) return {};

    uchar* outBits = out.bits();
    const qsizetype outStride = out.bytesPerLine();

    runRowsSafe(flow.height, 16, true, [&flow, outBits, outStride, maxMag](int yStart, int yEnd) {
        for (int y = yStart; y < yEnd; ++y) {
            QRgb* line = reinterpret_cast<QRgb*>(outBits + static_cast<qsizetype>(y) * outStride);
            for (int x = 0; x < flow.width; ++x) {
                const QPointF& q = flow.v[static_cast<qsizetype>(y) * flow.width + x];
                double mag = std::sqrt(q.x() * q.x() + q.y() * q.y());

                // Hue: atan2 result in [-π, π] → [0, 360).
                double angle = std::atan2(q.y(), q.x());  // radians
                double hue = angle * (180.0 / M_PI);       // degrees
                if (hue < 0.0) hue += 360.0;

                double val = std::min(1.0, mag / maxMag);

                // Convert HSV(hue, 1, val) → RGB.
                QColor c = QColor::fromHsvF(hue / 360.0, 1.0, val);
                line[x] = c.rgb();
            }
        }
    });
    return out;
}

} // namespace opticalflow
