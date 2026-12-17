#include "LutImporter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QTextStream>
#include <QRegularExpression>
#include <QPainter>
#include <QtMath>
#include <QMutex>
#include <QMutexLocker>
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

static inline int clamp255(int v) { return qBound(0, v, 255); }

// ===== LutImporter =====

namespace {

LutData parseCubeFile(const QString &filePath);
LutData parseCubeBytes(const QString &filePath, const QByteArray &bytes);

// 64bit FNV-1a(キャッシュキーの内容ハッシュ用)
quint64 fnv1a64(const QByteArray &bytes)
{
    quint64 h = 14695981039346656037ULL;
    for (const char c : bytes) {
        h ^= static_cast<quint8>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

// loadCubeFile の LRU キャッシュ(8 件)。キー = 正規化絶対パス + mtime(ms) + サイズ + 内容の FNV-1a 64bit。
// 同サイズ・同 mtime で中身だけ書き換わっても旧 LUT を返さないよう、内容ハッシュを含める。
// ファイルは 1 回だけ読み、ハッシュとミス時のパースに同じバイト列を使う(再オープンによる TOCTOU を避ける)。
// 開けない・存在しないときはキャッシュを使わず毎回パースし直す。
// パースはロック外で行い、挿入だけをロック内で行う(同一キーの同時ミスは後勝ちで上書き、
// どちらも同じファイル状態のパース結果なので内容は等価)。有効な LUT だけを保持する。
struct LutCacheKey {
    QString path;
    qint64 mtimeMs = 0;
    qint64 size = 0;
    quint64 contentHash = 0;
    bool operator==(const LutCacheKey &o) const
    {
        return mtimeMs == o.mtimeMs && size == o.size && contentHash == o.contentHash
            && path == o.path;
    }
};

struct LutCacheEntry {
    LutCacheKey key;
    std::shared_ptr<const LutData> lut;
};

constexpr size_t kLutCacheCapacity = 8;
QMutex lutCacheMutex;
std::vector<LutCacheEntry> lutCache; // 先頭が最近使用

std::shared_ptr<const LutData> lutCacheFind(const LutCacheKey &key)
{
    QMutexLocker locker(&lutCacheMutex);
    for (size_t i = 0; i < lutCache.size(); ++i) {
        if (lutCache[i].key == key) {
            LutCacheEntry hit = lutCache[i];
            lutCache.erase(lutCache.begin() + static_cast<std::ptrdiff_t>(i));
            lutCache.insert(lutCache.begin(), hit);
            return hit.lut;
        }
    }
    return nullptr;
}

void lutCacheInsert(const LutCacheKey &key, std::shared_ptr<const LutData> lut)
{
    QMutexLocker locker(&lutCacheMutex);
    // 同じパスの古い版(mtime/サイズ違い)と同一キーの重複を除く
    lutCache.erase(std::remove_if(lutCache.begin(), lutCache.end(),
                                  [&](const LutCacheEntry &e) { return e.key.path == key.path; }),
                   lutCache.end());
    lutCache.insert(lutCache.begin(), LutCacheEntry{key, std::move(lut)});
    if (lutCache.size() > kLutCacheCapacity)
        lutCache.resize(kLutCacheCapacity);
}

} // namespace

LutData LutImporter::loadCubeFile(const QString &filePath)
{
    const QFileInfo fi(filePath);
    if (filePath.isEmpty() || !fi.exists() || !fi.isFile())
        return parseCubeFile(filePath);

    // バイナリで 1 回だけ読む(開けなければ従来どおり parseCubeFile が空 lut を返す)
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
        return parseCubeFile(filePath);
    const QByteArray bytes = file.readAll();
    file.close();

    const LutCacheKey key{QDir::cleanPath(fi.absoluteFilePath()),
                          fi.lastModified().toMSecsSinceEpoch(), fi.size(), fnv1a64(bytes)};
    if (std::shared_ptr<const LutData> cached = lutCacheFind(key)) {
        LutData lut = *cached;
        lut.filePath = filePath; // 呼び出し側が渡したパス文字列を返す(従来互換)
        return lut;
    }

    // ハッシュと同じバイト列からパースする(ファイルを再度開かない)
    LutData lut = parseCubeBytes(filePath, bytes);
    if (lut.isValid())
        lutCacheInsert(key, std::make_shared<const LutData>(lut));
    return lut;
}

namespace {

LutData parseCubeFile(const QString &filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        LutData lut;
        lut.filePath = filePath;
        lut.type = LutType::Cube3D;
        return lut;
    }
    return parseCubeBytes(filePath, file.readAll());
}

LutData parseCubeBytes(const QString &filePath, const QByteArray &bytes)
{
    LutData lut;
    lut.filePath = filePath;
    lut.type = LutType::Cube3D;

    QFileInfo fi(filePath);
    lut.name = fi.completeBaseName();

    // readLine は改行(\r\n 含む)を除去するので、Text モードなしでも CRLF の結果は同じ
    QTextStream in(bytes, QIODevice::ReadOnly);
    bool is1D = false;
    bool badDomain = false;
    bool badEntry = false;
    constexpr qsizetype kMaxCubeTableEntries = 256LL * 256LL * 256LL; // 256^3 max

    while (!in.atEnd()) {
        QString line = in.readLine().trimmed();

        // Skip empty lines and comments
        if (line.isEmpty() || line.startsWith('#'))
            continue;

        // Parse TITLE
        if (line.startsWith("TITLE")) {
            // TITLE "Some Name"
            int q1 = line.indexOf('"');
            int q2 = line.lastIndexOf('"');
            if (q1 >= 0 && q2 > q1)
                lut.name = line.mid(q1 + 1, q2 - q1 - 1);
            continue;
        }

        // Parse LUT size
        if (line.startsWith("LUT_3D_SIZE")) {
            lut.size = line.mid(11).trimmed().toInt();
            lut.type = LutType::Cube3D;
            is1D = false;
            if (lut.size < 2 || lut.size > 256) {
                lut.size = 0;
                lut.table.clear();
                return lut;
            }
            continue;
        }
        if (line.startsWith("LUT_1D_SIZE")) {
            lut.size = line.mid(11).trimmed().toInt();
            lut.type = LutType::Cube1D;
            is1D = true;
            if (lut.size < 2 || lut.size > 65536) {
                lut.size = 0;
                lut.table.clear();
                return lut;
            }
            continue;
        }

        // DOMAIN_MIN / DOMAIN_MAX r g b: exactly three finite floats, trailing # comment allowed
        if (line.startsWith("DOMAIN_MIN") || line.startsWith("DOMAIN_MAX")) {
            const bool isMin = line.startsWith("DOMAIN_MIN");
            const int hash = line.indexOf('#');
            if (hash >= 0)
                line.truncate(hash);
            const QStringList parts = line.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
            if (parts.isEmpty() || parts[0] != (isMin ? "DOMAIN_MIN" : "DOMAIN_MAX"))
                continue;
            bool ok = parts.size() == 4;
            float v[3] = {0, 0, 0};
            for (int i = 0; ok && i < 3; ++i) {
                bool okv = false;
                v[i] = parts[i + 1].toFloat(&okv);
                ok = okv && std::isfinite(v[i]);
            }
            if (!ok)
                badDomain = true;
            else
                (isMin ? lut.domainMin : lut.domainMax) = QVector3D(v[0], v[1], v[2]);
            continue;
        }
        if (line[0].isLetter())
            continue;

        // Parse RGB triplet
        QStringList parts = line.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
        if (parts.size() >= 3) {
            bool okR = false, okG = false, okB = false;
            float r = parts[0].toFloat(&okR);
            float g = parts[1].toFloat(&okG);
            float b = parts[2].toFloat(&okB);
            if (!okR || !okG || !okB || !std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) {
                badEntry = true;
                break;
            }
            const qsizetype limit = (lut.size > 0)
                ? (is1D ? qsizetype(lut.size) : qsizetype(lut.size) * lut.size * lut.size)
                : kMaxCubeTableEntries;
            if (lut.table.size() >= limit) {
                badEntry = true;
                break;
            }
            lut.table.append(QVector3D(r, g, b));
        }
    }

    // A malformed entry, malformed domain, or domain with max <= min invalidates the LUT
    if (badEntry || badDomain || lut.domainMax.x() <= lut.domainMin.x() || lut.domainMax.y() <= lut.domainMin.y()
        || lut.domainMax.z() <= lut.domainMin.z()) {
        lut.size = 0;
        lut.table.clear();
        return lut;
    }

    // Validate table size
    if (lut.type == LutType::Cube3D) {
        qint64 expected = qint64(lut.size) * lut.size * lut.size;
        if (lut.table.size() != expected) {
            lut.size = 0;
            lut.table.clear();
        }
    } else {
        if (lut.table.size() != lut.size) {
            lut.size = 0;
            lut.table.clear();
        }
    }

    return lut;
}

} // namespace

QVector3D LutImporter::trilinearInterpolate(const QVector<QVector3D> &table, int size,
                                             float r, float g, float b)
{
    // Scale input (0-1) to LUT grid coordinates
    float maxIdx = static_cast<float>(size - 1);
    float rIdx = qBound(0.0f, r * maxIdx, maxIdx);
    float gIdx = qBound(0.0f, g * maxIdx, maxIdx);
    float bIdx = qBound(0.0f, b * maxIdx, maxIdx);

    // Integer and fractional parts
    int r0 = qMin(static_cast<int>(rIdx), size - 2);
    int g0 = qMin(static_cast<int>(gIdx), size - 2);
    int b0 = qMin(static_cast<int>(bIdx), size - 2);
    int r1 = r0 + 1;
    int g1 = g0 + 1;
    int b1 = b0 + 1;

    float rFrac = rIdx - r0;
    float gFrac = gIdx - g0;
    float bFrac = bIdx - b0;

    // .cube 3D layout: R changes fastest, then G, then B
    // index = r + g * size + b * size * size
    auto idx = [&](int ri, int gi, int bi) -> int {
        return ri + gi * size + bi * size * size;
    };

    // Fetch 8 corners of the cube
    QVector3D c000 = table[idx(r0, g0, b0)];
    QVector3D c100 = table[idx(r1, g0, b0)];
    QVector3D c010 = table[idx(r0, g1, b0)];
    QVector3D c110 = table[idx(r1, g1, b0)];
    QVector3D c001 = table[idx(r0, g0, b1)];
    QVector3D c101 = table[idx(r1, g0, b1)];
    QVector3D c011 = table[idx(r0, g1, b1)];
    QVector3D c111 = table[idx(r1, g1, b1)];

    // Trilinear interpolation
    QVector3D c00 = c000 * (1.0f - rFrac) + c100 * rFrac;
    QVector3D c10 = c010 * (1.0f - rFrac) + c110 * rFrac;
    QVector3D c01 = c001 * (1.0f - rFrac) + c101 * rFrac;
    QVector3D c11 = c011 * (1.0f - rFrac) + c111 * rFrac;

    QVector3D c0 = c00 * (1.0f - gFrac) + c10 * gFrac;
    QVector3D c1 = c01 * (1.0f - gFrac) + c11 * gFrac;

    return c0 * (1.0f - bFrac) + c1 * bFrac;
}

QVector3D LutImporter::sample(const LutData &lut, const QVector3D &rgb01)
{
    const QVector3D n = gpuDomainRemap(lut, rgb01);
    if (lut.type == LutType::Cube3D)
        return trilinearInterpolate(lut.table, lut.size, n[0], n[1], n[2]);

    // 1D LUT: per-channel linear interpolation; the last row is reached at n == 1
    const float maxIdx = static_cast<float>(lut.size - 1);
    QVector3D out;
    for (int c = 0; c < 3; ++c) {
        const float idx = qBound(0.0f, n[c] * maxIdx, maxIdx);
        const int i0 = qMin(static_cast<int>(idx), lut.size - 2);
        const float frac = idx - i0;
        out[c] = lut.table[i0][c] * (1.0f - frac) + lut.table[i0 + 1][c] * frac;
    }
    return out;
}

QVector3D LutImporter::gpuDomainRemap(const LutData &lut, const QVector3D &rgb01)
{
    QVector3D n;
    for (int c = 0; c < 3; ++c) {
        const float lo = lut.domainMin[c];
        n[c] = qBound(0.0f, (rgb01[c] - lo) / (lut.domainMax[c] - lo), 1.0f);
    }
    return n;
}

float LutImporter::gpuTexelCoord(int n, float x)
{
    return (qBound(0.0f, x, 1.0f) * static_cast<float>(n - 1) + 0.5f) / static_cast<float>(n);
}

QImage LutImporter::applyLut(const QImage &image, const LutData &lutData)
{
    if (!lutData.isValid())
        return image;

    QImage img = image.convertToFormat(QImage::Format_RGB888);
    int w = img.width(), h = img.height();

    if (lutData.type == LutType::Cube3D) {
        for (int y = 0; y < h; ++y) {
            uint8_t *line = img.scanLine(y);
            for (int x = 0; x < w; ++x) {
                float r = line[x * 3]     / 255.0f;
                float g = line[x * 3 + 1] / 255.0f;
                float b = line[x * 3 + 2] / 255.0f;

                QVector3D mapped = sample(lutData, QVector3D(r, g, b));

                line[x * 3]     = clamp255(static_cast<int>(mapped.x() * 255.0f));
                line[x * 3 + 1] = clamp255(static_cast<int>(mapped.y() * 255.0f));
                line[x * 3 + 2] = clamp255(static_cast<int>(mapped.z() * 255.0f));
            }
        }
    } else {
        // 1D LUT — apply per-channel independently
        for (int y = 0; y < h; ++y) {
            uint8_t *line = img.scanLine(y);
            for (int x = 0; x < w; ++x) {
                const QVector3D mapped = sample(lutData, QVector3D(line[x * 3] / 255.0f,
                                                                    line[x * 3 + 1] / 255.0f,
                                                                    line[x * 3 + 2] / 255.0f));
                line[x * 3]     = clamp255(static_cast<int>(mapped.x() * 255.0f));
                line[x * 3 + 1] = clamp255(static_cast<int>(mapped.y() * 255.0f));
                line[x * 3 + 2] = clamp255(static_cast<int>(mapped.z() * 255.0f));
            }
        }
    }

    return img;
}

QImage LutImporter::applyLutWithIntensity(const QImage &image, const LutData &lutData,
                                           double intensity)
{
    if (!lutData.isValid() || intensity <= 0.0)
        return image;

    if (intensity >= 1.0)
        return applyLut(image, lutData);

    QImage original = image.convertToFormat(QImage::Format_RGB888);
    QImage lutApplied = applyLut(image, lutData);

    int w = original.width(), h = original.height();
    float t = static_cast<float>(intensity);

    for (int y = 0; y < h; ++y) {
        const uint8_t *origLine = original.constScanLine(y);
        uint8_t *lutLine = lutApplied.scanLine(y);
        for (int x = 0; x < w * 3; ++x) {
            float orig = origLine[x];
            float lut  = lutLine[x];
            lutLine[x] = clamp255(static_cast<int>(orig * (1.0f - t) + lut * t));
        }
    }

    return lutApplied;
}

QImage LutImporter::generatePreview(const LutData &lutData, int previewSize)
{
    if (previewSize < 2)
        previewSize = 2;
    // Create a colour gradient image: horizontal = hue, vertical = brightness
    QImage gradient(previewSize, previewSize, QImage::Format_RGB888);

    for (int y = 0; y < previewSize; ++y) {
        uint8_t *line = gradient.scanLine(y);
        float brightness = 1.0f - static_cast<float>(y) / (previewSize - 1);
        for (int x = 0; x < previewSize; ++x) {
            float hue = static_cast<float>(x) / (previewSize - 1);

            // Convert HSV to RGB (saturation = 0.8, value = brightness)
            float h = hue * 360.0f;
            float s = 0.8f;
            float v = brightness;

            float c = v * s;
            float hh = h / 60.0f;
            float xc = c * (1.0f - std::fabs(std::fmod(hh, 2.0f) - 1.0f));
            float m = v - c;

            float r = 0, g = 0, b = 0;
            if      (hh < 1) { r = c; g = xc; }
            else if (hh < 2) { r = xc; g = c; }
            else if (hh < 3) { g = c; b = xc; }
            else if (hh < 4) { g = xc; b = c; }
            else if (hh < 5) { r = xc; b = c; }
            else              { r = c; b = xc; }

            line[x * 3]     = clamp255(static_cast<int>((r + m) * 255.0f));
            line[x * 3 + 1] = clamp255(static_cast<int>((g + m) * 255.0f));
            line[x * 3 + 2] = clamp255(static_cast<int>((b + m) * 255.0f));
        }
    }

    // Apply the LUT to the gradient
    return applyLut(gradient, lutData);
}

// ===== LutLibrary =====

LutLibrary &LutLibrary::instance()
{
    static LutLibrary lib;
    return lib;
}

LutLibrary::LutLibrary()
{
    registerBuiltins();
    loadPaths();
}

// --- Query ---

QVector<LutData> LutLibrary::allLuts() const
{
    return m_luts;
}

QVector<LutData> LutLibrary::builtInLuts() const
{
    QVector<LutData> result;
    for (const auto &lut : m_luts)
        if (lut.isBuiltIn()) result.append(lut);
    return result;
}

LutData LutLibrary::findByName(const QString &name) const
{
    for (const auto &lut : m_luts)
        if (lut.name == name) return lut;
    return LutData{};
}

// --- Mutate ---

bool LutLibrary::addLut(const QString &filePath)
{
    LutData lut = LutImporter::loadCubeFile(filePath);
    if (!lut.isValid())
        return false;

    // Reject duplicates
    for (const auto &existing : m_luts)
        if (existing.name == lut.name) return false;

    m_luts.append(lut);
    return true;
}

bool LutLibrary::removeLut(const QString &name)
{
    for (int i = 0; i < m_luts.size(); ++i) {
        if (m_luts[i].name == name) {
            if (m_luts[i].isBuiltIn()) return false;   // cannot remove built-in LUTs
            m_luts.removeAt(i);
            return true;
        }
    }
    return false;
}

// --- Persist ---

QString LutLibrary::libraryPath()
{
    QString dir = QDir::homePath() + "/.veditor";
    QDir().mkpath(dir);
    return dir + "/luts.json";
}

bool LutLibrary::savePaths() const
{
    QJsonArray arr;
    for (const auto &lut : m_luts) {
        if (lut.isBuiltIn()) continue;          // only persist user-loaded LUT paths
        QJsonObject obj;
        obj["name"]     = lut.name;
        obj["filePath"] = lut.filePath;
        arr.append(obj);
    }

    QFile file(libraryPath());
    if (!file.open(QIODevice::WriteOnly)) return false;

    QJsonDocument doc(arr);
    file.write(doc.toJson(QJsonDocument::Indented));
    return true;
}

bool LutLibrary::loadPaths()
{
    QFile file(libraryPath());
    if (!file.exists()) return true;            // first run — nothing to load
    if (!file.open(QIODevice::ReadOnly)) return false;

    QJsonParseError err;
    QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError) return false;

    const QJsonArray arr = doc.array();
    for (const auto &v : arr) {
        QJsonObject obj = v.toObject();
        QString path = obj["filePath"].toString();
        if (path.isEmpty()) continue;

        // Skip if a LUT with the same name already exists
        QString name = obj["name"].toString();
        bool exists = false;
        for (const auto &lut : m_luts) {
            if (lut.name == name) { exists = true; break; }
        }
        if (!exists)
            addLut(path);
    }
    return true;
}

// ===== Built-in LUT generators =====

void LutLibrary::registerBuiltins()
{
    m_luts.append(generateFilmEmulation());
    m_luts.append(generateTealOrange());
    m_luts.append(generateFadedFilm());
    m_luts.append(generateHighContrast());
}

// --- Film Emulation: warm shadows, cool highlights ---
LutData LutLibrary::generateFilmEmulation()
{
    const int sz = 17;
    LutData lut;
    lut.name = "Film Emulation";
    lut.type = LutType::Cube3D;
    lut.size = sz;
    lut.table.resize(sz * sz * sz);

    for (int b = 0; b < sz; ++b) {
        for (int g = 0; g < sz; ++g) {
            for (int r = 0; r < sz; ++r) {
                float rf = static_cast<float>(r) / (sz - 1);
                float gf = static_cast<float>(g) / (sz - 1);
                float bf = static_cast<float>(b) / (sz - 1);

                float luma = 0.2126f * rf + 0.7152f * gf + 0.0722f * bf;

                // Warm shadows: add red/yellow to dark areas
                float shadowWeight = 1.0f - qBound(0.0f, luma * 2.0f, 1.0f);
                float rOut = rf + shadowWeight * 0.06f;
                float gOut = gf + shadowWeight * 0.03f;
                float bOut = bf - shadowWeight * 0.02f;

                // Cool highlights: add blue to bright areas
                float highlightWeight = qBound(0.0f, (luma - 0.5f) * 2.0f, 1.0f);
                rOut -= highlightWeight * 0.03f;
                gOut -= highlightWeight * 0.01f;
                bOut += highlightWeight * 0.05f;

                // Slight S-curve for film-like contrast
                auto sCurve = [](float x) -> float {
                    return x + 0.1f * std::sin(x * 3.14159f);
                };
                rOut = sCurve(qBound(0.0f, rOut, 1.0f));
                gOut = sCurve(qBound(0.0f, gOut, 1.0f));
                bOut = sCurve(qBound(0.0f, bOut, 1.0f));

                int idx = r + g * sz + b * sz * sz;
                lut.table[idx] = QVector3D(
                    qBound(0.0f, rOut, 1.0f),
                    qBound(0.0f, gOut, 1.0f),
                    qBound(0.0f, bOut, 1.0f));
            }
        }
    }
    return lut;
}

// --- Teal & Orange: classic cinema look ---
LutData LutLibrary::generateTealOrange()
{
    const int sz = 17;
    LutData lut;
    lut.name = "Teal & Orange";
    lut.type = LutType::Cube3D;
    lut.size = sz;
    lut.table.resize(sz * sz * sz);

    for (int b = 0; b < sz; ++b) {
        for (int g = 0; g < sz; ++g) {
            for (int r = 0; r < sz; ++r) {
                float rf = static_cast<float>(r) / (sz - 1);
                float gf = static_cast<float>(g) / (sz - 1);
                float bf = static_cast<float>(b) / (sz - 1);

                float luma = 0.2126f * rf + 0.7152f * gf + 0.0722f * bf;

                // Skin/warm tones push towards orange
                float warmth = qBound(0.0f, (rf - bf) * 0.5f + 0.5f, 1.0f);
                float orangeWeight = warmth * 0.15f;
                float tealWeight = (1.0f - warmth) * 0.15f;

                float rOut = rf + orangeWeight - tealWeight * 0.3f;
                float gOut = gf - orangeWeight * 0.2f + tealWeight * 0.1f;
                float bOut = bf - orangeWeight * 0.5f + tealWeight;

                // Boost saturation slightly
                float sat = 1.1f;
                rOut = luma + (rOut - luma) * sat;
                gOut = luma + (gOut - luma) * sat;
                bOut = luma + (bOut - luma) * sat;

                int idx = r + g * sz + b * sz * sz;
                lut.table[idx] = QVector3D(
                    qBound(0.0f, rOut, 1.0f),
                    qBound(0.0f, gOut, 1.0f),
                    qBound(0.0f, bOut, 1.0f));
            }
        }
    }
    return lut;
}

// --- Faded Film: lifted blacks, muted colours ---
LutData LutLibrary::generateFadedFilm()
{
    const int sz = 17;
    LutData lut;
    lut.name = "Faded Film";
    lut.type = LutType::Cube3D;
    lut.size = sz;
    lut.table.resize(sz * sz * sz);

    for (int b = 0; b < sz; ++b) {
        for (int g = 0; g < sz; ++g) {
            for (int r = 0; r < sz; ++r) {
                float rf = static_cast<float>(r) / (sz - 1);
                float gf = static_cast<float>(g) / (sz - 1);
                float bf = static_cast<float>(b) / (sz - 1);

                float luma = 0.2126f * rf + 0.7152f * gf + 0.0722f * bf;

                // Lift blacks — raise the floor
                float lift = 0.08f;
                float rOut = rf * (1.0f - lift) + lift;
                float gOut = gf * (1.0f - lift) + lift;
                float bOut = bf * (1.0f - lift) + lift;

                // Crush whites slightly
                float ceiling = 0.95f;
                rOut = rOut * ceiling;
                gOut = gOut * ceiling;
                bOut = bOut * ceiling;

                // Desaturate — muted colours
                float desat = 0.7f;
                float lumaOut = 0.2126f * rOut + 0.7152f * gOut + 0.0722f * bOut;
                rOut = lumaOut + (rOut - lumaOut) * desat;
                gOut = lumaOut + (gOut - lumaOut) * desat;
                bOut = lumaOut + (bOut - lumaOut) * desat;

                // Slight warm tint
                rOut += 0.02f;
                bOut -= 0.01f;

                int idx = r + g * sz + b * sz * sz;
                lut.table[idx] = QVector3D(
                    qBound(0.0f, rOut, 1.0f),
                    qBound(0.0f, gOut, 1.0f),
                    qBound(0.0f, bOut, 1.0f));
            }
        }
    }
    return lut;
}

// --- High Contrast: S-curve contrast boost ---
LutData LutLibrary::generateHighContrast()
{
    const int sz = 17;
    LutData lut;
    lut.name = "High Contrast";
    lut.type = LutType::Cube3D;
    lut.size = sz;
    lut.table.resize(sz * sz * sz);

    // S-curve function for strong contrast
    auto sCurve = [](float x) -> float {
        // Stronger sigmoid-like S-curve
        float t = qBound(0.0f, x, 1.0f);
        return t * t * (3.0f - 2.0f * t);   // smoothstep
    };

    for (int b = 0; b < sz; ++b) {
        for (int g = 0; g < sz; ++g) {
            for (int r = 0; r < sz; ++r) {
                float rf = static_cast<float>(r) / (sz - 1);
                float gf = static_cast<float>(g) / (sz - 1);
                float bf = static_cast<float>(b) / (sz - 1);

                // Apply S-curve per channel
                float rOut = sCurve(rf);
                float gOut = sCurve(gf);
                float bOut = sCurve(bf);

                // Boost saturation slightly to compensate for contrast
                float luma = 0.2126f * rOut + 0.7152f * gOut + 0.0722f * bOut;
                float sat = 1.15f;
                rOut = luma + (rOut - luma) * sat;
                gOut = luma + (gOut - luma) * sat;
                bOut = luma + (bOut - luma) * sat;

                int idx = r + g * sz + b * sz * sz;
                lut.table[idx] = QVector3D(
                    qBound(0.0f, rOut, 1.0f),
                    qBound(0.0f, gOut, 1.0f),
                    qBound(0.0f, bOut, 1.0f));
            }
        }
    }
    return lut;
}
