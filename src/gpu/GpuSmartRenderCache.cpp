#include "GpuSmartRenderCache.h"
#include "GpuShaderPipeline.h"
#include "../CreativeEffects.h"
#include "../ExternalGenerator.h"
#include "../ExternalPluginChain.h"
#include "../Light3D.h"
#include "../ProxyManager.h"
#include "../PuppetEngine.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"

#include <QColorSpace>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <QStringList>
#include <QThread>
#include <QWaitCondition>
#include <QtGlobal>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <limits>
#include <list>
#include <mutex>
#include <optional>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

// windows.h はマクロ汚染を避けるため、プロジェクトのヘッダを全部読んだ後に入れる。
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace gpupipe {

namespace {

// ---------------------------------------------------------------------------
// キー生成: 値をそのままバイト列にして SHA-256 に流す (JSON は作らない)。
// 文字列・配列は長さを前置し、フィールド境界が曖昧にならないようにする。
// double は -0.0 を +0.0 に、NaN を 1 つの NaN に正規化してからビット列を入れる。
// ---------------------------------------------------------------------------
class KeyWriter
{
public:
    KeyWriter() = default;

    QByteArray finish()
    {
        flush();
        return m_hash.result();
    }

    // 小さい値は固定長バッファへ memcpy するだけにし、SHA-256 へはまとめて流す。
    // ハッシュは入力の区切り方に依らないので、流れるバイト列は 1 本ずつ流すのと同じ。
    void raw(const void *data, qsizetype size)
    {
        if (size <= 0)
            return;
        if (size <= kFlushBytes - m_pos) {
            std::memcpy(m_buf + m_pos, data, static_cast<size_t>(size));
            m_pos += size;
            return;
        }
        flush();
        if (size >= kFlushBytes) {
            m_hash.addData(QByteArrayView(static_cast<const char *>(data), size));
            return;
        }
        std::memcpy(m_buf, data, static_cast<size_t>(size));
        m_pos = size;
    }

    template<typename T>
    void pod(T value)
    {
        static_assert(std::is_trivially_copyable<T>::value, "pod() needs a trivially copyable type");
        raw(&value, static_cast<qsizetype>(sizeof(value)));
    }

    void tag(char t) { raw(&t, 1); }
    void b(bool v) { pod<quint8>(v ? 1 : 0); }
    void i(qint64 v) { pod<qint64>(v); }
    void d(double v)
    {
        if (std::isnan(v))
            v = std::numeric_limits<double>::quiet_NaN();
        else if (v == 0.0)
            v = 0.0;
        pod<double>(v);
    }
    void str(const QString &s)
    {
        i(s.size());
        raw(s.constData(), static_cast<qsizetype>(s.size()) * static_cast<qsizetype>(sizeof(QChar)));
    }
    void color(const QColor &c)
    {
        i(static_cast<int>(c.spec()));
        pod<quint64>(static_cast<quint64>(c.rgba64()));
    }
    // QFont::toString() はカーニング等を落とすので、描画に効く属性を 1 つずつ入れる。
    void font(const QFont &f)
    {
        str(f.family());
        const QStringList families = f.families();
        i(families.size());
        for (const QString &family : families)
            str(family);
        str(f.styleName());
        d(f.pointSizeF());
        i(f.pixelSize());
        i(static_cast<int>(f.weight()));
        i(static_cast<int>(f.style()));
        i(f.stretch());
        b(f.kerning());
        i(static_cast<int>(f.letterSpacingType()));
        d(f.letterSpacing());
        d(f.wordSpacing());
        i(static_cast<int>(f.capitalization()));
        i(static_cast<int>(f.hintingPreference()));
        i(static_cast<int>(f.styleStrategy()));
        i(static_cast<int>(f.styleHint()));
        b(f.underline());
        b(f.overline());
        b(f.strikeOut());
        b(f.fixedPitch());
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
        // featureTags() / variableAxisTags() の順序は保証されないので tag 値で並べる。
        QList<QFont::Tag> features = f.featureTags();
        std::sort(features.begin(), features.end(),
                  [](const QFont::Tag &l, const QFont::Tag &r) { return l.value() < r.value(); });
        i(features.size());
        for (const QFont::Tag &tag : features) {
            pod<quint32>(tag.value());
            pod<quint32>(f.featureValue(tag));
        }
        QList<QFont::Tag> axes = f.variableAxisTags();
        std::sort(axes.begin(), axes.end(),
                  [](const QFont::Tag &l, const QFont::Tag &r) { return l.value() < r.value(); });
        i(axes.size());
        for (const QFont::Tag &tag : axes) {
            pod<quint32>(tag.value());
            d(f.variableAxisValue(tag));
        }
#endif
    }
    void pt(const QPointF &p) { d(p.x()); d(p.y()); }
    void rect(const QRectF &r) { d(r.x()); d(r.y()); d(r.width()); d(r.height()); }
    void irect(const QRect &r) { i(r.x()); i(r.y()); i(r.width()); i(r.height()); }
    void size(const QSize &s) { i(s.width()); i(s.height()); }
    void vec3(const QVector3D &v) { d(v.x()); d(v.y()); d(v.z()); }

    // QJsonObject は key 順に反復されるので、同じ内容なら同じバイト列になる。
    void json(const QJsonValue &v)
    {
        i(static_cast<int>(v.type()));
        switch (v.type()) {
        case QJsonValue::Bool:
            b(v.toBool());
            break;
        case QJsonValue::Double:
            d(v.toDouble());
            break;
        case QJsonValue::String:
            str(v.toString());
            break;
        case QJsonValue::Array: {
            const QJsonArray arr = v.toArray();
            i(arr.size());
            for (const QJsonValue &e : arr)
                json(e);
            break;
        }
        case QJsonValue::Object:
            jsonObject(v.toObject());
            break;
        default:
            break;
        }
    }
    void jsonObject(const QJsonObject &o)
    {
        i(o.size());
        for (auto it = o.constBegin(); it != o.constEnd(); ++it) {
            str(it.key());
            json(it.value());
        }
    }

private:
    static constexpr qsizetype kFlushBytes = 16 * 1024;

    void flush()
    {
        if (m_pos <= 0)
            return;
        m_hash.addData(QByteArrayView(m_buf, m_pos));
        m_pos = 0;
    }

    QCryptographicHash m_hash{QCryptographicHash::Sha256};
    char m_buf[kFlushBytes];
    qsizetype m_pos = 0;
};

struct FileFingerprint {
    qint64 size = -1;
    qint64 mtime = -1; // 更新時刻。単位は statFile() の経路で決まる (tick または ms)
    QByteArray digest; // 内容の SHA-256 (32 バイト)。開けない / 読めないときは空
};

// 1 ファイル分の stat 結果。
struct FileStat {
    qint64 size = -1;       // 存在しなければ -1
    qint64 mtime = -1;      // キーに入れる更新時刻
    qint64 mtimeTicks = 0;  // LRU の検証値 (libstdc++ では負になるので番兵にしない)
    bool isFile = false;
    bool cacheable = false; // 検証値と cachePath が揃っている
    QString cachePath;      // LRU のキーにするパス
};

// 1 回のキー計算の作業状態。同じパスの stat / 読み込みは 1 回だけにする (呼び出しをまたいでは
// 持ち越さないので、書き換えは次の呼び出しで必ず見える)。
struct KeyContext {
    KeyContext() { fileStats.reserve(32); }

    KeyWriter w;
    bool uncacheable = false;
    bool creativeActive = false;
    QHash<QString, FileFingerprint> fileStats;
    QVector<QString> pendingSequences;
    QHash<QString, FileStat> preStatted; // preStatFiles() の結果。この計算の中だけで使う
};

// 全体ハッシュか 5 点サンプルかの判定。.cube と 16 MiB 以下は全体。
bool wantsFullHash(const QString &path, qint64 size)
{
    constexpr qint64 kWholeFileMax = 16 * 1024 * 1024;
    return size <= kWholeFileMax || path.endsWith(QLatin1String(".cube"), Qt::CaseInsensitive);
}

// ファイル内容の SHA-256。キー計算のたびに読み直さないよう、呼び出し側は
// cachedFileContentDigest() を使う。
// .cube と 16 MiB 以下のファイル (LUT はここに入る) は全体を 64 KiB ずつ流し込む。
// それより大きいファイル (メディア) は先頭 / 25% / 50% / 75% / 末尾の 4 KiB ずつ。
// 開けない / 読めないとき、全体読みの量が size と食い違うとき (読み込み中の切り詰め / 伸び) は空を返す。
QByteArray fileContentDigest(const QString &path, qint64 size)
{
    constexpr qint64 kChunkBytes = 64 * 1024;
    constexpr qint64 kSampleBytes = 4096;
    QFile f(path);
    if (size < 0 || !f.open(QIODevice::ReadOnly))
        return QByteArray();
    KeyWriter w;
    if (wantsFullHash(path, size)) {
        // 小さいファイルに 64 KiB を毎回確保しない (+1 は stat 後の伸びを 1 回で拾うため)。
        QByteArray buf(static_cast<qsizetype>(std::min(size + 1, kChunkBytes)), Qt::Uninitialized);
        qint64 totalRead = 0;
        for (;;) {
            const qint64 n = f.read(buf.data(), buf.size());
            if (n < 0)
                return QByteArray();
            if (n == 0)
                break;
            w.raw(buf.constData(), static_cast<qsizetype>(n));
            totalRead += n;
        }
        // 途中で長さが変わった内容は覚えない (空を返せば LRU に入らない)。
        if (totalRead != size)
            return QByteArray();
        w.i(totalRead);
    } else {
        const qint64 last = size - kSampleBytes;
        const qint64 offsets[] = {0, size / 4, size / 2, size / 4 * 3, last};
        for (const qint64 offset : offsets) {
            if (!f.seek(offset))
                return QByteArray();
            const QByteArray chunk = f.read(kSampleBytes);
            // size > 16 MiB なので各窓は必ず 4 KiB 読める。足りなければ読み込み中の切り詰めとみなし覚えない。
            if (chunk.size() != kSampleBytes)
                return QByteArray();
            w.i(chunk.size());
            w.raw(chunk.constData(), chunk.size());
        }
    }
    return w.finish();
}

// (パス, 全体ハッシュか)。.cube のリンクとリンク先のメディアが同じ正規パスになっても、
// サンプルの digest が全体ハッシュの参照に使われないようにする。
using FileHashCacheKey = std::pair<QString, bool>;

// 内容ハッシュのプロセス内 LRU。キーは FileHashCacheKey で、size と mtime (ファイルシステムの生の
// tick。NTFS は 100ns 単位) の両方が一致したときだけ有効。
class FileDigestCache
{
public:
    bool lookup(const FileHashCacheKey &key, qint64 size, qint64 mtimeTicks, QByteArray *digest)
    {
        QMutexLocker lock(&m_mutex);
        const auto it = m_index.constFind(key);
        if (it == m_index.constEnd())
            return false;
        const std::list<Entry>::iterator entry = it.value();
        if (entry->size != size || entry->mtimeTicks != mtimeTicks)
            return false;
        m_lru.splice(m_lru.begin(), m_lru, entry);
        *digest = entry->digest;
        return true;
    }

    void insert(const FileHashCacheKey &key, qint64 size, qint64 mtimeTicks, const QByteArray &digest)
    {
        QMutexLocker lock(&m_mutex);
        const auto it = m_index.find(key);
        if (it != m_index.end()) {
            m_lru.erase(it.value());
            m_index.erase(it);
        }
        m_lru.push_front(Entry{key, size, mtimeTicks, digest});
        m_index.insert(key, m_lru.begin());
        while (m_lru.size() > kMaxEntries) {
            m_index.remove(m_lru.back().key);
            m_lru.pop_back();
        }
    }

private:
    static constexpr std::size_t kMaxEntries = 256;

    struct Entry {
        FileHashCacheKey key;
        qint64 size;
        qint64 mtimeTicks;
        QByteArray digest;
    };

    QMutex m_mutex;
    std::list<Entry> m_lru;
    QHash<FileHashCacheKey, std::list<Entry>::iterator> m_index;
};

FileDigestCache &fileDigestCache()
{
    static FileDigestCache s_cache;
    return s_cache;
}

// これ以下のファイルは毎回読む。読むコストが小さく、同じ size・同じ時刻刻み内の
// 書き換えも必ず拾える。
constexpr qint64 kAlwaysHashMaxBytes = 4096;

// Qt / std::filesystem による stat。非 Windows と、Windows で 1 回の呼び出しでは
// 正しく扱えないパス (symlink などのリパースポイント、相対パス、長いパス) に使う。
FileStat statFileWithQt(const QString &path)
{
    FileStat st;
    const QFileInfo fi(path);
    if (!fi.exists())
        return st;
    st.size = fi.size();
    st.mtime = fi.lastModified().toMSecsSinceEpoch();
    st.isFile = fi.isFile();
    if (!st.isFile || st.size <= kAlwaysHashMaxBytes)
        return st;

#ifdef Q_OS_WIN
    const std::filesystem::path fsPath(path.toStdWString());
#else
    const std::filesystem::path fsPath(QFile::encodeName(path).toStdString());
#endif
    std::error_code ec;
    const auto writeTime = std::filesystem::last_write_time(fsPath, ec);
    if (ec)
        return st; // 検証キーが作れないのでキャッシュしない
    // ナノ秒へ変換すると MSVC (1601 年起点) では 64 bit を超えるので、tick のまま使う。
    st.mtimeTicks = static_cast<qint64>(writeTime.time_since_epoch().count());
    st.cacheable = true;

    // canonicalFilePath() は通常ファイルでは高くつくので、リンクのときだけ解決する
    // (リンク先の付け替えを別エントリにするため)。
    if (fi.isSymLink())
        st.cachePath = fi.canonicalFilePath();
    if (st.cachePath.isEmpty())
        st.cachePath = QDir::cleanPath(fi.absoluteFilePath());
    return st;
}

#ifdef Q_OS_WIN
// GetFileAttributesExW に直接渡せる絶対パス ("C:/..." か UNC) か。相対パスは LRU のキーが
// cwd に依存し、MAX_PATH 以上は接頭辞が要るので、どちらも Qt 側に任せる。
bool isShortAbsolutePath(const QString &path)
{
    if (path.size() < 3 || path.size() >= MAX_PATH)
        return false;
    const auto isSeparator = [](QChar c) { return c == u'/' || c == u'\\'; };
    return (path[1] == u':' && isSeparator(path[2]))
        || (isSeparator(path[0]) && isSeparator(path[1]));
}
#endif

// Windows の通常ファイルはカーネル呼び出し 1 回で size と mtime (100ns tick) を取る。
// フレームキーは毎回全ソースと LUT を stat するので、ここの回数がそのまま所要時間になる。
FileStat statFile(const QString &path)
{
#ifdef Q_OS_WIN
    if (isShortAbsolutePath(path)) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(reinterpret_cast<const wchar_t *>(path.utf16()),
                                 GetFileExInfoStandard, &fad)) {
            // リパースポイントはリンク自身の値が返るので、下の Qt 経路でリンク先を追う。
            if (!(fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                FileStat st;
                st.size = static_cast<qint64>(
                    (static_cast<quint64>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow);
                st.mtimeTicks = static_cast<qint64>(
                    (static_cast<quint64>(fad.ftLastWriteTime.dwHighDateTime) << 32)
                    | fad.ftLastWriteTime.dwLowDateTime);
                st.mtime = st.mtimeTicks;
                st.isFile = !(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
                st.cacheable = true;
                st.cachePath = path; // 暗黙共有なので複製の確保は起きない
                return st;
            }
        } else {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
                return FileStat();
            // それ以外 (アクセス拒否、共有違反など) は Qt の代替手段に任せる。
        }
    }
#endif
    return statFileWithQt(path);
}

// 並列 stat をまとめて行う最小のパス数。これ未満はスレッドを起こす費用のほうが大きい。
constexpr qsizetype kMinParallelStatPaths = 4;

// stat 専用の常駐ワーカー。スレッドは生成時にだけ起こし、実際に起動できた本数だけを待つ。
// Qt のスレッドプールはスレッド生成の失敗を呼び出し元へ伝えず、完了待ちが終わらなくなるので使わない。
class StatWorkerPool
{
public:
    StatWorkerPool()
    {
        // 呼び出し元も stat するので、裏のワーカーは 1 本少なくてよい。
        const int target = std::clamp(QThread::idealThreadCount() / 2, 2, 8) - 1;
        for (int i = 0; i < target; ++i) {
            try {
                m_workers.emplace_back([this]() { workerLoop(); });
            } catch (...) {
                break;
            }
        }
    }

    ~StatWorkerPool()
    {
        // 実行中の runBatch() が抜けるのを待ち、全ワーカーの join まで実行権を持ち続ける。
        // ロック順は runBatch() と同じ m_batchMutex -> m_mutex。
        const std::lock_guard<std::mutex> batchLock(m_batchMutex);
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            m_stop = true;
        }
        m_cvWork.notify_all();
        for (std::thread &worker : m_workers)
            worker.join();
    }

    StatWorkerPool(const StatWorkerPool &) = delete;
    StatWorkerPool &operator=(const StatWorkerPool &) = delete;

    // results は paths と同じ長さで渡す。ワーカーが 1 本も無いか、別の呼び出し元が
    // 実行中なら何もせず false を返す (同時に走らせるのは 1 組だけ)。
    bool runBatch(const QVector<QString> &paths, std::vector<std::optional<FileStat>> &results)
    {
        if (m_workers.empty())
            return false;
        const std::unique_lock<std::mutex> batch(m_batchMutex, std::try_to_lock);
        if (!batch.owns_lock())
            return false;

        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            if (m_stop)
                return false; // 停止後は組を公開しない (処理するワーカーがいない)
            m_paths = &paths;
            m_results = &results;
            m_nextIndex.store(0, std::memory_order_relaxed);
            m_remaining = m_workers.size();
            ++m_generation;
        }
        m_cvWork.notify_all();
        drain(paths, results);

        // 全ワーカーがこの組を抜けるまで、paths と results を手放さない。
        std::unique_lock<std::mutex> lock(m_mutex);
        m_cvDone.wait(lock, [this]() { return m_remaining == 0; });
        m_paths = nullptr;
        m_results = nullptr;
        return true;
    }

private:
    // 未処理の添字を 1 つずつ取って stat する (遅いパスがあっても偏らない)。例外は外へ出さず、
    // 埋まらなかった分は空のままにする (feedFileFingerprint() が直列で stat し直す)。
    void drain(const QVector<QString> &paths,
               std::vector<std::optional<FileStat>> &results) noexcept
    {
        const qsizetype count = paths.size();
        for (;;) {
            const qsizetype i = m_nextIndex.fetch_add(1, std::memory_order_relaxed);
            if (i >= count)
                break;
            try {
                results[static_cast<size_t>(i)] = statFile(paths.at(i));
            } catch (...) {
            }
        }
    }

    void workerLoop()
    {
        quint64 seen = 0; // 起動が遅れても、公開済みの組を取りこぼさない
        std::unique_lock<std::mutex> lock(m_mutex);
        for (;;) {
            m_cvWork.wait(lock, [this, &seen]() { return m_stop || m_generation != seen; });
            if (m_generation == seen)
                return; // 停止要求。公開済みの組があれば先に処理する
            seen = m_generation;
            const QVector<QString> *paths = m_paths;
            std::vector<std::optional<FileStat>> *results = m_results;
            lock.unlock();
            drain(*paths, *results);
            lock.lock();
            if (--m_remaining == 0)
                m_cvDone.notify_one();
        }
    }

    std::mutex m_batchMutex; // runBatch() の実行権
    std::mutex m_mutex;      // 以下の共有状態を守る
    std::condition_variable m_cvWork;
    std::condition_variable m_cvDone;
    const QVector<QString> *m_paths = nullptr;
    std::vector<std::optional<FileStat>> *m_results = nullptr;
    std::atomic<qsizetype> m_nextIndex{0};
    size_t m_remaining = 0;
    quint64 m_generation = 0;
    bool m_stop = false;
    std::vector<std::thread> m_workers;
};

StatWorkerPool &statPool()
{
    static StatWorkerPool s_pool;
    return s_pool;
}

// この 1 回のキー計算で使うパスを並列に stat して ctx.preStatted に入れる。
// 並列に走らせられないときは何もしない (feedFileFingerprint() が直列で stat する)。
void preStatFiles(KeyContext &ctx, const QVector<QString> &paths)
{
    const qsizetype count = paths.size();
    if (count < kMinParallelStatPaths)
        return;

    std::vector<std::optional<FileStat>> results(static_cast<size_t>(count));
    if (!statPool().runBatch(paths, results))
        return;

    ctx.preStatted.reserve(count);
    for (qsizetype i = 0; i < count; ++i) {
        std::optional<FileStat> &st = results[static_cast<size_t>(i)];
        if (st)
            ctx.preStatted.emplace(paths.at(i), std::move(*st));
    }
}

// 大きいファイルは (path, size, mtime) が変わらない限り読み直さない。
// size と mtime を保ったまま中身だけ差し替えた場合は検出できない。
QByteArray cachedFileContentDigest(const FileStat &st, const QString &path)
{
    if (st.size <= kAlwaysHashMaxBytes || !st.cacheable)
        return fileContentDigest(path, st.size);

    // 判定は fileContentDigest() に渡すのと同じ path で行う (cachePath の拡張子ではない)。
    const FileHashCacheKey cacheKey{st.cachePath, wantsFullHash(path, st.size)};

    QByteArray digest;
    if (fileDigestCache().lookup(cacheKey, st.size, st.mtimeTicks, &digest))
        return digest;
    // ハッシュ中はロックを持たない。失敗 (空) は覚えず、次回読み直す。
    digest = fileContentDigest(path, st.size);
    if (!digest.isEmpty())
        fileDigestCache().insert(cacheKey, st.size, st.mtimeTicks, digest);
    return digest;
}

void feedFileFingerprint(KeyContext &ctx, const QString &path)
{
    ctx.w.str(path);
    if (path.isEmpty())
        return;
    auto it = ctx.fileStats.constFind(path);
    if (it == ctx.fileStats.constEnd()) {
        const auto pre = ctx.preStatted.constFind(path);
        const FileStat st = pre != ctx.preStatted.constEnd() ? pre.value() : statFile(path);
        FileFingerprint fp;
        if (st.isFile)
            fp.digest = cachedFileContentDigest(st, path);
        fp.size = st.size;
        fp.mtime = st.mtime;
        it = ctx.fileStats.insert(path, std::move(fp));
    }
    const FileFingerprint &fp = it.value();
    ctx.w.i(fp.size);
    ctx.w.i(fp.mtime);
    // 読めなかったファイルは内容なしの印で区別する (path + size + mtime だけで決まる)。
    ctx.w.b(!fp.digest.isEmpty());
    if (!fp.digest.isEmpty())
        ctx.w.raw(fp.digest.constData(), fp.digest.size());
}

void feedMask(KeyWriter &w, const Mask &m)
{
    w.i(static_cast<int>(m.shape));
    w.i(static_cast<int>(m.mode));
    w.d(m.feather.amount);
    w.i(static_cast<int>(m.feather.direction));
    w.i(m.points.size());
    for (const QPointF &p : m.points)
        w.pt(p);
    w.rect(m.rect);
    w.b(m.inverted);
    w.d(m.opacity);
    w.d(m.expansion);
    w.str(m.name);
}

void feedMaskSystem(KeyWriter &w, const MaskSystem &ms)
{
    const QVector<Mask> &masks = ms.masks();
    w.i(masks.size());
    for (const Mask &m : masks)
        feedMask(w, m);
}

void feedColorCorrection(KeyWriter &w, const ColorCorrection &cc)
{
    w.tag('C');
    w.d(cc.brightness); w.d(cc.contrast); w.d(cc.saturation); w.d(cc.hue);
    w.d(cc.temperature); w.d(cc.tint); w.d(cc.gamma); w.d(cc.highlights);
    w.d(cc.shadows); w.d(cc.exposure);
    w.d(cc.offsetR); w.d(cc.offsetG); w.d(cc.offsetB);
    w.d(cc.liftR); w.d(cc.liftG); w.d(cc.liftB);
    w.d(cc.gammaR); w.d(cc.gammaG); w.d(cc.gammaB);
    w.d(cc.gainR); w.d(cc.gainG); w.d(cc.gainB);
    w.d(cc.logShadowR); w.d(cc.logShadowG); w.d(cc.logShadowB);
    w.d(cc.logMidR); w.d(cc.logMidG); w.d(cc.logMidB);
    w.d(cc.logHighR); w.d(cc.logHighG); w.d(cc.logHighB);
    for (int r = 0; r < HueSatWarp::kSatRings; ++r) {
        for (int h = 0; h < HueSatWarp::kHueNodes; ++h) {
            w.d(cc.hueSatWarp.hueShiftDeg[r][h]);
            w.d(cc.hueSatWarp.satScale[r][h]);
        }
    }
}

void feedHslSecondary(KeyWriter &w, const HslSecondaryGrade &h)
{
    w.tag('H');
    w.b(h.enabled);
    w.d(h.hueCenter); w.d(h.hueRange);
    w.d(h.satMin); w.d(h.satMax); w.d(h.lumaMin); w.d(h.lumaMax);
    w.d(h.softness);
    w.d(h.liftR); w.d(h.liftG); w.d(h.liftB);
    w.d(h.gammaR); w.d(h.gammaG); w.d(h.gammaB);
    w.d(h.gainR); w.d(h.gainG); w.d(h.gainB);
}

void feedCameraRaw(KeyWriter &w, const cameraraw::CameraRawParams &p)
{
    w.tag('R');
    w.b(p.enabled);
    w.d(p.exposureEv);
    w.i(p.iso); w.i(p.baseIso);
    w.d(p.colorTempK); w.d(p.tint);
    w.d(p.highlightRecovery); w.d(p.shadowLift);
    w.d(p.contrast); w.d(p.saturation);
    w.i(static_cast<int>(p.decodeGamma));
    w.i(static_cast<int>(p.colorSpace));
}

void feedTransition(KeyWriter &w, const Transition &t)
{
    w.i(static_cast<int>(t.type));
    w.d(t.duration);
    w.i(static_cast<int>(t.alignment));
    w.i(static_cast<int>(t.easing));
    w.d(t.softness);
    w.d(t.borderWidth);
    w.color(t.borderColor);
}

void feedTextAnimation(KeyWriter &w, const TextAnimation &a)
{
    w.i(static_cast<int>(a.type));
    w.d(a.duration);
    w.d(a.delay);
}

void feedTextOverlay(KeyWriter &w, const EnhancedTextOverlay &o)
{
    w.tag('T');
    w.str(o.text);
    w.font(o.font);
    w.color(o.color);
    w.color(o.backgroundColor);
    w.d(o.letterSpacing); w.d(o.lineSpacing);
    w.d(o.x); w.d(o.y); w.d(o.width); w.d(o.height);
    w.d(o.rotation); w.d(o.scale); w.d(o.opacity);
    w.d(o.startTime); w.d(o.endTime);
    w.color(o.outlineColor); w.i(o.outlineWidth);
    w.color(o.outline2Color); w.i(o.outline2Width);
    w.b(o.gradientEnabled);
    w.color(o.gradientStart); w.color(o.gradientEnd);
    w.d(o.gradientAngle); w.i(o.gradientType); w.d(o.gradientMidpoint);
    w.b(o.gradientReverse);
    w.i(o.gradientStops.size());
    for (const GradientStop &s : o.gradientStops) {
        w.d(s.position);
        w.color(s.color);
        w.d(s.opacity);
    }
    w.b(o.shadow.enabled);
    w.d(o.shadow.offsetX); w.d(o.shadow.offsetY); w.d(o.shadow.blur);
    w.color(o.shadow.color); w.d(o.shadow.opacity);
    w.b(o.glow.enabled);
    w.d(o.glow.radius); w.color(o.glow.color); w.d(o.glow.opacity);
    feedTextAnimation(w, o.animIn);
    feedTextAnimation(w, o.animOut);
    w.i(o.richSegments.size());
    for (const RichTextSegment &seg : o.richSegments) {
        w.str(seg.text);
        w.font(seg.font);
        w.color(seg.color);
        w.b(seg.useCustomFont);
        w.b(seg.useCustomColor);
    }
    w.i(o.rubyAnnotations.size());
    for (const RubyAnnotation &r : o.rubyAnnotations) {
        w.i(r.startIndex);
        w.i(r.length);
        w.str(r.ruby);
    }
    w.i(o.alignment);
    w.b(o.wordWrap);
    w.b(o.visible);
    w.str(o.templateName);
    w.i(o.positionKeyframes.size());
    for (const PositionKeyframe &k : o.positionKeyframes) {
        w.d(k.time);
        w.d(k.cx);
        w.d(k.cy);
    }
}

void feedTextOverlays(KeyWriter &w, const QVector<EnhancedTextOverlay> &overlays)
{
    w.i(overlays.size());
    for (const EnhancedTextOverlay &o : overlays)
        feedTextOverlay(w, o);
}

void feedKeyframes(KeyWriter &w, const KeyframeManager &km)
{
    w.tag('K');
    const QVector<KeyframeTrack> &tracks = km.tracks();
    w.i(tracks.size());
    for (const KeyframeTrack &t : tracks) {
        w.str(t.propertyName());
        w.d(t.defaultValue());
        w.i(static_cast<int>(km.loopOutMode(t.propertyName())));
        w.b(t.isStringKeyframe());
        const QVector<KeyframePoint> &pts = t.keyframes();
        w.i(pts.size());
        for (const KeyframePoint &p : pts) {
            w.d(p.time);
            w.d(p.value);
            w.i(static_cast<int>(p.interpolation));
            w.d(p.bezX1); w.d(p.bezY1); w.d(p.bezX2); w.d(p.bezY2);
            w.b(p.hasSpatialTangent);
            w.d(p.spatialOutX); w.d(p.spatialOutY);
            w.d(p.spatialInX); w.d(p.spatialInY);
        }
    }
    const QVector<StringKeyframeTrack> &stringTracks = km.stringTracks();
    w.i(stringTracks.size());
    for (const StringKeyframeTrack &t : stringTracks) {
        w.str(t.propertyName());
        w.str(t.defaultValue());
        const QVector<StringKeyframePoint> &pts = t.keyframes();
        w.i(pts.size());
        for (const StringKeyframePoint &p : pts) {
            w.d(p.time);
            w.str(p.value);
        }
    }
}

void feedEffects(KeyContext &ctx, const QVector<VideoEffect> &effects)
{
    KeyWriter &w = ctx.w;
    w.tag('F');
    w.i(effects.size());
    for (const VideoEffect &fx : effects) {
        // Noise は QRandomGenerator::global() を使うので、同じ入力でも毎回違う絵になる。
        if (fx.enabled && fx.type == VideoEffectType::Noise)
            ctx.uncacheable = true;
        w.i(static_cast<int>(fx.type));
        w.b(fx.enabled);
        w.d(fx.param1); w.d(fx.param2); w.d(fx.param3);
        w.color(fx.keyColor);
        w.d(fx.startSec); w.d(fx.endSec);
        feedMaskSystem(w, fx.mask);
    }
}

void feedRotoPath(KeyWriter &w, const RotoPath &p)
{
    w.i(p.points.size());
    for (const RotoPoint &pt : p.points) {
        w.pt(pt.position);
        w.pt(pt.handleIn);
        w.pt(pt.handleOut);
    }
    w.b(p.closed);
    w.d(p.feather);
}

// 画像の画素内容の SHA-256 (32 バイト)。行ごとに width * depth 分だけ読み、stride の
// 詰め物は無視する。サイズ / 形式 / 色空間も入れる。
QByteArray hashImagePixels(const QImage &img)
{
    KeyWriter w;
    w.size(img.size());
    w.i(static_cast<int>(img.format()));
    const auto palette = img.colorTable();
    w.i(palette.size());
    for (QRgb color : palette)
        w.i(color);
    const QColorSpace cs = img.colorSpace();
    w.b(cs.isValid());
    if (cs.isValid()) {
        w.i(static_cast<int>(cs.primaries()));
        w.i(static_cast<int>(cs.transferFunction()));
        w.d(cs.gamma());
    }
    const qsizetype rowBytes =
        (static_cast<qsizetype>(img.width()) * img.depth() + 7) / 8;
    for (int y = 0; y < img.height(); ++y)
        w.raw(img.constScanLine(y), rowBytes);
    return w.finish();
}

void feedRotoEntry(KeyWriter &w, const RotoClipEntry &e)
{
    w.str(e.clipId);
    feedRotoPath(w, e.path);
    w.i(e.keyframes.size());
    for (const RotoKeyframe &k : e.keyframes) {
        w.i(k.frameNumber);
        feedRotoPath(w, k.path);
    }
    // cacheKey / バッファのポインタは内容の同一性を保証しないので、毎回画素を読んでハッシュする。
    w.b(!e.brushMask.isNull());
    if (!e.brushMask.isNull())
        w.raw(hashImagePixels(e.brushMask).constData(), 32);
}

void feedAdjustmentLayers(KeyWriter &w, const QVector<AdjustmentLayer> &layers)
{
    // id / name は表示用の識別子で、合成結果には効かない。
    w.tag('A');
    w.i(layers.size());
    for (const AdjustmentLayer &l : layers) {
        w.i(l.timelineStartUs);
        w.i(l.timelineEndUs);
        w.i(l.trackIndex);
        w.b(l.gradingEnabled);
        for (int k = 0; k < 4; ++k) {
            w.d(l.lift[k]);
            w.d(l.gamma[k]);
            w.d(l.gain[k]);
        }
        w.i(l.rgbCurves.size());
        for (const QVector<int> &curve : l.rgbCurves) {
            w.i(curve.size());
            for (int v : curve)
                w.i(v);
        }
        w.d(l.wbTempSlider); w.d(l.wbTintSlider);
        w.d(l.vigAmount); w.d(l.vigMidpoint); w.d(l.vigRoundness); w.d(l.vigFeather);
    }
}

template<typename Map, typename FeedValue>
void feedSortedHash(KeyWriter &w, const Map &map, FeedValue feedValue)
{
    QList<QString> keys = map.keys();
    std::sort(keys.begin(), keys.end());
    w.i(keys.size());
    for (const QString &k : keys) {
        w.str(k);
        feedValue(map.value(k));
    }
}

void feedSidecars(KeyWriter &w,
                  const QHash<QString, RotoClipEntry> &roto,
                  const QHash<QString, TimelineTrackMatteEntry> &matte,
                  const QHash<QString, QString> &parent,
                  const QVector<AdjustmentLayer> &adjustments)
{
    w.tag('S');
    feedSortedHash(w, roto, [&w](const RotoClipEntry &e) { feedRotoEntry(w, e); });
    feedSortedHash(w, matte, [&w](const TimelineTrackMatteEntry &e) {
        w.i(static_cast<int>(e.matteType));
        w.str(e.matteSourceClipId);
    });
    feedSortedHash(w, parent, [&w](const QString &v) { w.str(v); });
    feedAdjustmentLayers(w, adjustments);
}

// resolveSequenceRefIdForRender (TimelineFrameRenderer.cpp) と同じ解決規則。
QString sequenceRefIdOf(const ClipInfo &c)
{
    return c.sequenceRefId.isEmpty()
        ? timeline_nesting::sequenceIdFromClipFilePath(c.filePath)
        : c.sequenceRefId;
}

// 参照関係はその場で記録し、参照先の中身は後でまとめて入れる。
void enqueueSequenceReference(KeyContext &ctx, const ClipInfo &c)
{
    const QString id = sequenceRefIdOf(c);
    ctx.w.str(id);
    ctx.pendingSequences.append(id);
}

// トランジションの借用区間 (Timeline::videoOverlapIntervals / renderer の overlap 計算) は
// トラック上の全クリップの並びとトランジションから決まり、時間窓の外のクリップの値で
// 有効クリップのソース時刻が変わる。そこで読まれる値を全クリップ分入れる。
void feedClipLayout(KeyWriter &w, const ClipInfo &c)
{
    w.d(c.leadInSec);
    w.d(c.duration); w.d(c.inPoint); w.d(c.outPoint);
    w.d(c.speed); w.b(c.reversed);
    w.b(c.visible); w.b(c.isAdjustment);
    w.b(c.isSequenceReference());
    w.i(c.timeRemapCurve.keys.size());
    for (const timeremap::TimeRemapKey &k : c.timeRemapCurve.keys) {
        w.d(k.outTime);
        w.d(k.srcTime);
    }
    feedTransition(w, c.leadIn);
    feedTransition(w, c.trailOut);
}

void feedShape(KeyWriter &w, const Shape &s)
{
    w.tag('s');
    w.i(static_cast<int>(s.type));
    const ShapeProperties &p = s.properties;
    w.d(p.size.width()); w.d(p.size.height());
    w.d(p.cornerRadius); w.d(p.radius); w.i(p.sides);
    w.d(p.outerRadius); w.d(p.innerRadius); w.i(p.points);
    w.pt(p.startPoint); w.pt(p.endPoint); w.d(p.headSize);
    w.i(p.controlPoints.size());
    for (const QPointF &cp : p.controlPoints)
        w.pt(cp);
    const ShapeFill &f = s.fill;
    w.color(f.color); w.d(f.opacity); w.b(f.enabled);
    w.b(f.gradient); w.color(f.gradientStart); w.color(f.gradientEnd); w.d(f.gradientAngle);
    const ShapeStroke &st = s.stroke;
    w.color(st.color); w.d(st.width); w.d(st.opacity); w.b(st.enabled);
    w.i(st.dashPattern.size());
    for (double dash : st.dashPattern)
        w.d(dash);
    w.i(static_cast<int>(st.cap)); w.i(static_cast<int>(st.join));
    const ShapeModifiers &m = s.modifiers;
    w.b(m.repeater.enabled); w.i(m.repeater.copies); w.pt(m.repeater.offset);
    w.d(m.repeater.rotationDeg); w.d(m.repeater.scale); w.d(m.repeater.opacityEnd);
    w.b(m.trim.enabled); w.d(m.trim.startPct); w.d(m.trim.endPct); w.d(m.trim.offsetPct);
    w.b(m.roundCorners.enabled); w.d(m.roundCorners.radius);
    w.b(m.zigZag.enabled); w.d(m.zigZag.size); w.i(m.zigZag.ridgesPerSegment); w.b(m.zigZag.smooth);
    w.b(m.wigglePath.enabled); w.d(m.wigglePath.amplitude); w.i(m.wigglePath.detail);
    w.i(m.wigglePath.seed); w.d(m.wigglePath.wigglesPerSecond);
    w.b(m.puckerBloat.enabled); w.d(m.puckerBloat.amountPct);
    w.b(m.twist.enabled); w.d(m.twist.angleDeg);
    w.b(m.offsetPath.enabled); w.d(m.offsetPath.amount);
    w.pt(s.position);
    w.d(s.rotation);
    w.d(s.scale);
    w.str(s.name);
}

// nextPinId は pin 追加時の採番用で描画に効かないので入れない。
void feedPuppetRig(KeyContext &ctx, const puppet::PuppetRig &rig)
{
    KeyWriter &w = ctx.w;
    w.tag('P');
    w.b(rig.enabled);
    w.i(rig.mesh.density); w.i(rig.mesh.expansionPx); w.i(rig.mesh.alphaThreshold);
    w.b(rig.mesh.showMesh); w.b(rig.mesh.autoKey);
    w.i(rig.pins.size());
    for (const puppet::PuppetPin &pin : rig.pins) {
        w.i(pin.id);
        w.str(pin.name);
        w.i(static_cast<int>(pin.type));
        w.pt(pin.restPos);
        w.d(pin.radius);
        w.d(pin.stiffness);
        w.i(pin.keyframes.size());
        for (const puppet::PinKeyframe &k : pin.keyframes) {
            w.d(k.timeSec);
            w.pt(k.position);
            w.d(k.rotationDeg);
            w.d(k.scale);
            w.d(k.inFront);
            w.i(static_cast<int>(k.easing));
        }
        const puppet::PinDynamics &dyn = pin.dynamics;
        w.b(dyn.wiggleEnabled);
        w.d(dyn.wiggleFreqHz); w.d(dyn.wiggleAmpUv); w.d(dyn.wiggleRotAmpDeg);
        w.i(dyn.wiggleOctaves); w.i(dyn.wiggleSeed);
        w.str(dyn.exprX); w.str(dyn.exprY); w.str(dyn.exprRot); w.str(dyn.exprScale);
        // pin の expression も random() (未シード時は global RNG) を使える。
        if (!dyn.exprX.isEmpty() || !dyn.exprY.isEmpty()
            || !dyn.exprRot.isEmpty() || !dyn.exprScale.isEmpty())
            ctx.uncacheable = true;
    }
}

// renderFrameAt (とクリップ段の描画) が読むクリップの値をすべて入れる。
// 入れないもの: displayName / label / linkGroup / anchorUid / anchorOffsetSec (編集用の情報)、
// volume / pan / clipEq / clipEqEnabled / audioChannelMode / volumeEnvelope / waveform /
// atempoEnabled (音声のみ)、uid (それ自体は描画に効かない。uid で引く creative 設定と
// puppet rig は中身を値で入れる)。
void feedClip(KeyContext &ctx, const ClipInfo &c, const Timeline *tl)
{
    KeyWriter &w = ctx.w;
    w.tag('<');

    // ソース (外部アセットは path + size + mtime)
    const bool sequenceRef = c.isSequenceReference();
    w.b(sequenceRef);
    if (sequenceRef) {
        w.str(c.filePath);
        w.str(c.sequenceRefId);
        if (tl)
            enqueueSequenceReference(ctx, c);
        else
            ctx.uncacheable = true; // タイムラインなしではネスト先の中身を決められない
    } else {
        // 外部ジェネレータ (lottie / mogrt / visualizer など) は URI 先のファイルや
        // 音声トラックを読むので、内容から決められない。
        if (extgen::isExternalGeneratorFilePath(c.filePath))
            ctx.uncacheable = true;
        feedFileFingerprint(ctx, c.filePath);
    }
    if (!c.filePath.isEmpty()
        && extplugin::ExternalPluginChainManager::instance().hasOfxForClip(c.filePath))
        ctx.uncacheable = true; // OFX プラグインの出力は外部状態に依存する
    // expression は random() (未シード時は global RNG) と音声レベルを読める。
    if (!c.expressions.isEmpty())
        ctx.uncacheable = true;

    // 時間 / トリム
    w.d(c.duration); w.d(c.inPoint); w.d(c.outPoint); w.d(c.leadInSec);
    w.d(c.speed); w.b(c.reversed);
    w.d(c.dynamicTimeOffsetSec);
    w.i(c.speedRamp.keyframes.size());
    for (const speedramp::SpeedKeyframe &k : c.speedRamp.keyframes) {
        w.i(k.clipTimeUs);
        w.d(k.speed);
    }
    w.i(c.timeRemapCurve.keys.size());
    for (const timeremap::TimeRemapKey &k : c.timeRemapCurve.keys) {
        w.d(k.outTime);
        w.d(k.srcTime);
    }
    w.i(static_cast<int>(c.timeRemapCurve.blendMode));
    w.d(c.timeRemapCurve.sourceFps);
    w.b(c.atempoEnabled);
    if (const ClipInfo *original = c.renderInPlaceOriginal.get()) {
        // roto の逆再生クランプが original の filePath / inPoint を読む。
        w.b(true);
        w.str(original->filePath);
        w.d(original->inPoint);
    } else {
        w.b(false);
    }

    // 配置 / 合成
    w.d(c.videoScale); w.d(c.videoDx); w.d(c.videoDy); w.d(c.rotation2DDegrees);
    w.b(c.is3DLayer);
    w.d(c.layer3D.positionZ); w.d(c.layer3D.rotationX); w.d(c.layer3D.rotationY);
    w.d(c.layer3D.rotationZ); w.d(c.layer3D.worldX); w.d(c.layer3D.worldY);
    w.b(c.material.acceptsLights);
    w.d(c.material.ambientCoeff); w.d(c.material.diffuseCoeff);
    w.d(c.material.specularCoeff); w.d(c.material.shininess);
    w.b(c.motionBlurEnabled); w.b(c.autoOrientEnabled); w.b(c.autoOrientToCamera);
    w.b(c.wiggle.enabled);
    w.d(c.wiggle.positionFrequency); w.pt(c.wiggle.positionAmplitude);
    w.d(c.wiggle.rotationFrequency); w.d(c.wiggle.rotationAmplitudeDeg);
    w.d(c.wiggle.scaleFrequency); w.d(c.wiggle.scaleAmplitude);
    w.i(c.wiggle.seed); w.i(c.wiggle.octaves);
    w.d(c.opacity); w.b(c.visible); w.b(c.isAdjustment);
    w.b(c.isVfxFootage); w.i(static_cast<int>(c.blendMode));
    w.d(c.vfxIntensity); w.i(c.vfxBlackLevel);
    w.b(c.fitContain); w.b(c.fitCover);
    w.b(c.layerStyle.dropShadowEnabled);
    w.color(c.layerStyle.shadowColor); w.pt(c.layerStyle.shadowOffset);
    w.d(c.layerStyle.shadowBlurRadius); w.d(c.layerStyle.shadowOpacity);
    w.b(c.layerStyle.strokeEnabled);
    w.color(c.layerStyle.strokeColor); w.d(c.layerStyle.strokeWidth);

    // カラー
    w.i(static_cast<int>(c.colorMeta.primaries));
    w.i(static_cast<int>(c.colorMeta.transfer));
    w.i(c.colorMeta.bitDepth);
    w.b(c.colorMeta.isHdr);
    feedCameraRaw(w, c.cameraRaw);
    feedColorCorrection(w, c.colorCorrection);
    w.i(c.colorCurves.points.size());
    for (const QVector<QPointF> &channel : c.colorCurves.points) {
        w.i(channel.size());
        for (const QPointF &p : channel)
            w.pt(p);
    }
    feedHslSecondary(w, c.hslSecondary);
    feedFileFingerprint(ctx, c.lutFilePath);
    w.d(c.lutIntensity);

    // FX / マスク / 変形
    feedEffects(ctx, c.effects);
    feedMaskSystem(w, c.maskSystem);
    w.i(c.maskTrackingData.regions.size());
    for (const TrackingRegion &r : c.maskTrackingData.regions) {
        w.irect(r.rect);
        w.d(r.confidence);
        w.i(r.frameNumber);
        w.pt(r.subPixelCenter);
    }
    w.i(c.maskTrackingData.startFrame); w.i(c.maskTrackingData.endFrame);
    w.d(c.maskTrackingData.fps);
    w.i(c.maskTrackingData.srcWidth); w.i(c.maskTrackingData.srcHeight);
    w.i(c.puppetPins.size());
    for (const WarpPin &p : c.puppetPins) {
        w.pt(p.originalPos);
        w.pt(p.deformedPos);
        w.d(p.radius);
        w.d(p.stiffness);
    }
    w.i(c.meshWarp.rows); w.i(c.meshWarp.cols);
    w.i(c.meshWarp.controlPoints.size());
    for (const QVector<QPointF> &row : c.meshWarp.controlPoints) {
        w.i(row.size());
        for (const QPointF &p : row)
            w.pt(p);
    }
    w.i(c.stabilizerKeyframes.size());
    for (const StabilizerKeyframe &k : c.stabilizerKeyframes) {
        w.i(k.timeUs);
        w.d(k.dx); w.d(k.dy); w.d(k.theta); w.d(k.scale);
    }
    w.size(c.stabilizerSourceSize);

    // アニメーション / テキスト / 生成物
    feedKeyframes(w, c.keyframes);
    feedTransition(w, c.leadIn);
    feedTransition(w, c.trailOut);
    feedTextOverlays(w, c.textManager.overlays());
    w.i(c.shapes.size());
    for (const Shape &s : c.shapes)
        feedShape(w, s);
    // 以下 3 つは ClipInfo 上でもともと QJsonObject として持っている値 (JSON は作らない)。
    w.jsonObject(c.text3DConfig);
    w.jsonObject(c.brushData);
    w.jsonObject(c.nodeGraphJson);

    // uid で引くグローバルストア (creative 設定 / puppet rig) は中身を値で入れる。
    if (ctx.creativeActive && !c.uid.isEmpty()) {
        const creative::ClipCreativeConfig cfg = creative::configForClip(c.uid);
        w.tag('X');
        w.b(cfg.halation.enabled);
        w.d(cfg.halation.threshold); w.d(cfg.halation.radiusPx); w.d(cfg.halation.strength);
        w.b(cfg.posterizeTime.enabled);
        w.d(cfg.posterizeTime.targetFps);
        w.b(cfg.cameraDof.enabled);
        w.d(cfg.cameraDof.focusDistance); w.d(cfg.cameraDof.aperture); w.d(cfg.cameraDof.maxBlurPx);
    }
    if (!c.uid.isEmpty() && puppet::hasRig(c.uid))
        feedPuppetRig(ctx, puppet::rigForClip(c.uid));
    w.tag('>');
}

// 逆再生の判定は描画とは別の深さで参照をたどる。描画の深さ上限で打ち切らず、
// 循環を含む到達可能なシーケンスを幅優先で 1 回ずつ入れる。
void feedReferencedSequences(KeyContext &ctx, const Timeline *tl)
{
    KeyWriter &w = ctx.w;
    w.tag('N');
    if (ctx.pendingSequences.isEmpty())
        return;
    const QVector<TimelineSequence> sequences = tl->sequences();
    const QHash<QString, Timeline::SequenceSidecars> parked = tl->parkedSidecarsBySequence();
    QHash<QString, const TimelineSequence *> byId;
    byId.reserve(sequences.size());
    for (const TimelineSequence &seq : sequences) {
        if (!byId.contains(seq.id))
            byId.insert(seq.id, &seq);
    }
    QSet<QString> visited;
    for (int head = 0; head < ctx.pendingSequences.size(); ++head) {
        const QString id = ctx.pendingSequences.at(head);
        if (id.isEmpty() || visited.contains(id))
            continue;
        visited.insert(id);
        w.tag('{');
        w.str(id);
        const TimelineSequence *seq = byId.value(id, nullptr);
        w.b(seq != nullptr);
        if (!seq)
            continue;
        w.i(seq->width); w.i(seq->height); w.d(seq->fps);
        // ネスト先は時間の対応付けが複雑なので、全クリップを入れる。
        w.i(seq->videoTracks.size());
        for (const QVector<ClipInfo> &track : seq->videoTracks) {
            w.i(track.size());
            for (const ClipInfo &c : track)
                feedClip(ctx, c, tl);
        }
        feedTextOverlays(w, seq->generatedCaptionOverlays);
        const auto it = parked.constFind(id);
        w.b(it != parked.constEnd());
        if (it != parked.constEnd())
            feedSidecars(w, it.value().roto, it.value().matte, it.value().parent, it.value().adjustments);
    }
}

void feedCamera(KeyWriter &w, const Camera3DState &cam)
{
    w.vec3(cam.position);
    w.vec3(cam.target);
    w.d(cam.fov); w.d(cam.nearPlane); w.d(cam.farPlane); w.d(cam.roll);
    w.b(cam.trueProjection);
}

// renderFrameAt の結果を変える環境変数 (motion blur / HDR / parenting / 色行列 / decode cache)。
void feedRenderEnvironment(KeyWriter &w)
{
    static const char *const kVars[] = {
        "VEDITOR_PARENTING",
        "VEDITOR_MOTION_BLUR",
        "VEDITOR_MOTION_BLUR_SHUTTER",
        "VEDITOR_MOTION_BLUR_SAMPLES",
        "VEDITOR_HDR_EXPORT16",
        "VEDITOR_HDR_MATTE16",
        "VEDITOR_HDR_ODT",
        "VEDITOR_HDR_IDT",
        "VEDITOR_COLOR_MATRIX",
        "VEDITOR_SSOT_DECODE_CACHE",
    };
    w.tag('E');
    for (const char *name : kVars) {
        const bool set = qEnvironmentVariableIsSet(name);
        w.b(set);
        if (set) {
            const QByteArray value = qgetenv(name);
            w.i(value.size());
            w.raw(value.constData(), value.size());
        }
    }
}

} // namespace

// ---------------------------------------------------------------------------
// detail::ImageLru
// ---------------------------------------------------------------------------
namespace detail {

void ImageLru::setMaxBytes(qint64 maxBytes)
{
    m_maxBytes = qMax<qint64>(0, maxBytes);
    evictToFit(0);
}

void ImageLru::clear()
{
    m_lru.clear();
    m_index.clear();
    m_usedBytes = 0;
    m_hits = 0;
    m_misses = 0;
    m_evictions = 0;
}

bool ImageLru::lookup(const QByteArray &key, QImage *outFrame, bool countMiss)
{
    auto it = m_index.find(key);
    if (it == m_index.end()) {
        if (countMiss)
            ++m_misses;
        return false;
    }
    m_lru.splice(m_lru.begin(), m_lru, it.value());
    ++m_hits;
    if (outFrame)
        *outFrame = it.value()->image;
    return true;
}

bool ImageLru::insert(const QByteArray &key, qint64 timeUs, const QImage &frame)
{
    if (key.isEmpty() || frame.isNull())
        return false;
    const qint64 bytes = frame.sizeInBytes();
    if (bytes <= 0 || bytes > m_maxBytes)
        return false;

    auto existing = m_index.find(key);
    if (existing != m_index.end()) {
        m_usedBytes -= existing.value()->bytes;
        m_lru.erase(existing.value());
        m_index.erase(existing);
    }
    evictToFit(bytes);
    m_lru.push_front(Entry{key, timeUs, bytes, frame});
    m_index.insert(key, m_lru.begin());
    m_usedBytes += bytes;
    return true;
}

int ImageLru::invalidateRange(qint64 startUs, qint64 endUs)
{
    const qint64 lo = qMin(startUs, endUs);
    const qint64 hi = qMax(startUs, endUs);
    int removed = 0;
    for (auto it = m_lru.begin(); it != m_lru.end(); ) {
        if (it->timeUs >= lo && it->timeUs <= hi) {
            m_usedBytes -= it->bytes;
            m_index.remove(it->key);
            it = m_lru.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

SmartCacheStats ImageLru::stats() const
{
    SmartCacheStats st;
    st.entryCount = static_cast<int>(m_lru.size());
    st.usedBytes = m_usedBytes;
    st.maxBytes = m_maxBytes;
    st.hits = m_hits;
    st.misses = m_misses;
    st.evictions = m_evictions;
    return st;
}

// 追加後も usedBytes <= maxBytes になるよう、追加する前に古い方から捨てる。
void ImageLru::evictToFit(qint64 incomingBytes)
{
    while (!m_lru.empty() && m_usedBytes + incomingBytes > m_maxBytes) {
        const Entry &back = m_lru.back();
        m_usedBytes -= back.bytes;
        m_index.remove(back.key);
        m_lru.pop_back();
        ++m_evictions;
    }
}

} // namespace detail

// ---------------------------------------------------------------------------
// GpuSmartRenderCache
// ---------------------------------------------------------------------------
struct GpuSmartRenderCache::InFlight {
    QWaitCondition done;
    qint64 timeUs = 0;
    quint64 epoch = 0;         // 登録時 (renderFn を呼ぶ前) の m_clearEpoch
    bool detached = false;     // clear() / invalidateRange() / 例外で外された: 結果を LRU に入れない
    bool finished = false;
    bool failed = false;
    QImage result;
};

namespace {

// このスレッドで実行中の renderFn の深さ (キャッシュのインスタンスをまたいで数える)。
// renderFn の中から別キーを要求したときに他スレッドの描画を待つと、互いの renderFn が
// 相手のキーを要求し合ったとき (T1: A→B, T2: B→A) に両方が永久に待つので、待たずに直接描く。
thread_local int g_inRenderDepth = 0;

struct RenderDepthGuard {
    RenderDepthGuard() { ++g_inRenderDepth; }
    ~RenderDepthGuard() { --g_inRenderDepth; }
    RenderDepthGuard(const RenderDepthGuard &) = delete;
    RenderDepthGuard &operator=(const RenderDepthGuard &) = delete;
};

// このスレッドで実行中の renderFn が markCurrentFrameRenderUncacheable() で印を付けたか。
thread_local bool g_renderUncacheable = false;

// renderFn の間だけ印を false から数え直す。抜けるとき (例外でも) 外側の値に戻す。外側にも
// renderFn がある (入れ子) なら、内側で立った印は外側にも OR で残す (内側の絵を含む外側の
// フレームも保存してはいけないため)。RenderDepthGuard の内側で作るので、入れ子なら深さは 2 以上。
struct UncacheableScope {
    const bool outer = g_renderUncacheable;
    UncacheableScope() { g_renderUncacheable = false; }
    ~UncacheableScope() { g_renderUncacheable = outer || (g_inRenderDepth > 1 && g_renderUncacheable); }
    bool marked() const { return g_renderUncacheable; }
    UncacheableScope(const UncacheableScope &) = delete;
    UncacheableScope &operator=(const UncacheableScope &) = delete;
};

// *uncacheable には、renderFn の中で保存しない印が付いたかを返す。
QImage callRenderFn(const std::function<QImage()> &renderFn, bool *uncacheable = nullptr)
{
    if (uncacheable)
        *uncacheable = false;
    if (!renderFn)
        return QImage();
    RenderDepthGuard guard;
    UncacheableScope scope;
    QImage rendered = renderFn();
    if (uncacheable)
        *uncacheable = scope.marked();
    return rendered;
}

} // namespace

void markCurrentFrameRenderUncacheable()
{
    g_renderUncacheable = true;
}

GpuSmartRenderCache &GpuSmartRenderCache::instance()
{
    static GpuSmartRenderCache s_cache;
    return s_cache;
}

GpuSmartRenderCache::GpuSmartRenderCache(qint64 maxBytes)
    : m_lru(maxBytes)
{
}

void GpuSmartRenderCache::setMaxBytes(qint64 maxBytes)
{
    QMutexLocker lock(&m_mutex);
    m_lru.setMaxBytes(maxBytes);
}

qint64 GpuSmartRenderCache::maxBytes() const
{
    QMutexLocker lock(&m_mutex);
    return m_lru.maxBytes();
}

void GpuSmartRenderCache::clear()
{
    QMutexLocker lock(&m_mutex);
    m_lru.clear();
    ++m_clearEpoch;
    // 描画中の slot を外す: 既に待っているスレッドにはその結果を返すが、この後の呼び出しは
    // 合流せずに描画し直し、外された結果は LRU に入らない。
    for (const std::shared_ptr<InFlight> &job : std::as_const(m_inFlight))
        job->detached = true;
    m_inFlight.clear();
}

QByteArray GpuSmartRenderCache::computeFrameKey(const Timeline *tl, qint64 timeUs, const QSize &outSize)
{
    KeyContext ctx;
    KeyWriter &w = ctx.w;
    w.tag('V');
    w.i(3); // キー形式の版
    w.i(timeUs);
    w.size(outSize);
    w.b(gpuShaderPipeEnabled());
    w.b(isGpuCircuitBroken());
    w.b(ProxyManager::instance().isProxyMode());
    feedRenderEnvironment(w);

    if (tl) {
        const double tSec = static_cast<double>(timeUs) / 1e6;
        ctx.creativeActive = creative::hasAnyActiveConfig();
        w.b(ctx.creativeActive);

        w.tag('G');
        w.d(tl->projectFrameRate());
        w.size(tl->projectOutputSize());
        w.str(tl->activeSequenceId());
        feedCamera(w, tl->projectCamera());
        feedCamera(w, tl->projectCameraAt(tSec));
        const QVector<Light3DState> lights = light3d::statesAt(tl->projectLights(), tSec);
        w.i(lights.size());
        for (const Light3DState &l : lights) {
            w.i(static_cast<int>(l.type));
            w.b(l.enabled);
            w.vec3(l.position);
            w.vec3(l.target);
            w.color(l.color);
            w.d(l.intensity);
            w.b(l.falloffEnabled);
            w.d(l.falloffRadius); w.d(l.falloffDistance);
            w.d(l.coneAngle); w.d(l.coneFeather);
        }
        w.vec3(tl->projectLightViewPosition());
        feedTextOverlays(w, tl->generatedCaptionOverlays());
        const QHash<QString, TimelineTrackMatteEntry> matteEntries = tl->trackMatteEntries();
        const QHash<QString, QString> parentEntries = tl->clipParentEntries();
        feedSidecars(w, tl->rotoEntries(), matteEntries, parentEntries, tl->adjustmentLayers());

        const auto &tracks = tl->videoTracks();
        // どこか 1 クリップにでもトランジションがあると、renderer は全トラックの借用区間を
        // 使ってソース時刻とブレンドを決める (TimelineFrameRenderer.cpp の overlap 計算)。
        bool anyTransition = false;
        for (const TimelineTrack *trk : tracks) {
            if (!trk)
                continue;
            for (const ClipInfo &c : trk->clips())
                anyTransition = anyTransition || c.leadIn.type != TransitionType::None
                                || c.trailOut.type != TransitionType::None;
        }
        const auto intervals = anyTransition ? tl->videoOverlapIntervals()
                                             : QVector<QVector<OverlapInterval>>{};

        // 中身を入れるクリップを先に選び、直列化の前に使うファイルをまとめて stat する。
        struct ActiveClip {
            int ci;
            double start;
            double end;
        };
        QVector<QVector<ActiveClip>> activeByTrack(tracks.size());
        QVector<QString> statPaths;
        QSet<QString> seenPaths;
        const auto addStatPath = [&statPaths, &seenPaths](const QString &path) {
            if (path.isEmpty() || seenPaths.contains(path))
                return;
            seenPaths.insert(path);
            statPaths.append(path);
        };
        for (int ti = 0; ti < tracks.size(); ++ti) {
            const TimelineTrack *trk = tracks.at(ti);
            if (!trk)
                continue;
            const QVector<ClipInfo> &clips = trk->clips();

            // 隣接クリップのトランジションは境界の外側の絵も借りるので、
            // トラック内で最長のトランジション長を余白にする。
            double margin = 1e-3;
            for (const ClipInfo &c : clips)
                margin = (std::max)({margin, c.leadIn.duration, c.trailOut.duration});

            // overlapPairsAt と同じ区間を使う。負の隙間は通常の選択と違い 0 に
            // 丸められるので、借用区間の両端のクリップも候補に加える。
            QSet<int> borrowed;
            if (ti < intervals.size()) {
                const auto &trackIntervals = intervals.at(ti);
                for (int j = 1; j < trackIntervals.size(); ++j) {
                    const auto &a = trackIntervals.at(j - 1);
                    const auto &b = trackIntervals.at(j);
                    if (tSec >= b.timelineStart && tSec < a.timelineEnd) {
                        borrowed.insert(a.clipIdx);
                        borrowed.insert(b.clipIdx);
                    }
                }
            }

            double cursorSec = 0.0;
            for (int ci = 0; ci < clips.size(); ++ci) {
                const ClipInfo &c = clips.at(ci);
                // activeClipOnTrack と同じ並べ方 (leadInSec をそのまま足す)。
                const double cStart = cursorSec + c.leadInSec;
                const double cEnd = cStart + c.effectiveDuration();
                cursorSec = cEnd;
                const bool bounded = std::isfinite(cStart) && std::isfinite(cEnd);
                const bool inWindow = !bounded
                    || (tSec >= cStart - margin && tSec <= cEnd + margin);
                // V1 は t <= 0 で先頭クリップに丸められる (activeClipOnTrack の clampToFirst)。
                const bool clampedFirst = ti == 0 && ci == 0 && tSec <= 0.0;
                if (!inWindow && !clampedFirst && !borrowed.contains(ci))
                    continue;
                activeByTrack[ti].append(ActiveClip{ci, cStart, cEnd});
                if (!c.isSequenceReference())
                    addStatPath(c.filePath);
                addStatPath(c.lutFilePath);
            }
        }
        preStatFiles(ctx, statPaths);

        w.b(anyTransition);
        w.i(tracks.size());
        for (int ti = 0; ti < tracks.size(); ++ti) {
            const TimelineTrack *trk = tracks.at(ti);
            w.tag('|');
            w.b(trk != nullptr);
            if (!trk)
                continue;
            // 非表示トラックのクリップもマット元などで参照されうるので除外しない。
            w.b(trk->isHidden());
            w.b(trk->isSolo());
            const QVector<ClipInfo> &clips = trk->clips();
            w.i(clips.size());
            // 時間窓の外のクリップも、借用区間を決める並び / トリム / 速度 / トランジションは入れる。
            // シーケンス参照は子の区間を展開して借用区間に入る (appendSequenceIntervals) ので、
            // トランジションがあるときは参照先の中身も入れる。
            for (const ClipInfo &c : clips) {
                feedClipLayout(w, c);
                if (anyTransition && c.isSequenceReference())
                    enqueueSequenceReference(ctx, c);
            }
            for (const ActiveClip &active : std::as_const(activeByTrack[ti])) {
                w.i(active.ci);
                w.d(active.start);
                w.d(active.end);
                feedClip(ctx, clips.at(active.ci), tl);
            }
        }

        // マット元 / 親として "trackIdx:clipIdx" で参照されるクリップは、時間窓の外でも
        // 中身を入れる (参照先の変更で古い合成結果を返さないため)。
        QStringList referenced;
        for (const TimelineTrackMatteEntry &e : matteEntries)
            referenced << e.matteSourceClipId;
        for (auto it = parentEntries.constBegin(); it != parentEntries.constEnd(); ++it)
            referenced << it.key() << it.value();
        std::sort(referenced.begin(), referenced.end());
        referenced.erase(std::unique(referenced.begin(), referenced.end()), referenced.end());
        w.tag('R');
        for (const QString &id : referenced) {
            const int colon = id.indexOf(QLatin1Char(':'));
            bool okTrack = false;
            bool okClip = false;
            const int ti = colon > 0 ? id.left(colon).toInt(&okTrack) : -1;
            const int ci = colon > 0 ? id.mid(colon + 1).toInt(&okClip) : -1;
            if (!okTrack || !okClip || ti < 0 || ti >= tracks.size() || !tracks.at(ti))
                continue;
            const QVector<ClipInfo> &clips = tracks.at(ti)->clips();
            if (ci < 0 || ci >= clips.size())
                continue;
            w.str(id);
            feedClip(ctx, clips.at(ci), tl);
        }
        feedReferencedSequences(ctx, tl);
    }
    if (ctx.uncacheable)
        return QByteArray();
    return w.finish();
}

qint64 GpuSmartRenderCache::recommendedUnifiedBudgetBytes()
{
    constexpr qint64 kMin = 128LL * 1024 * 1024;
    constexpr qint64 kMax = 2048LL * 1024 * 1024;
    qint64 physical = 0;
#ifdef Q_OS_WIN
    MEMORYSTATUSEX status;
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status))
        physical = static_cast<qint64>(status.ullTotalPhys);
#elif defined(_SC_PHYS_PAGES) && defined(_SC_PAGE_SIZE)
    const long pages = sysconf(_SC_PHYS_PAGES);
    const long pageSize = sysconf(_SC_PAGE_SIZE);
    if (pages > 0 && pageSize > 0)
        physical = static_cast<qint64>(pages) * static_cast<qint64>(pageSize);
#endif
    if (physical <= 0)
        return kMin;
    return qBound(kMin, physical / 6, kMax);
}

bool GpuSmartRenderCache::lookup(const QByteArray &key, QImage *outFrame)
{
    QMutexLocker lock(&m_mutex);
    return m_lru.lookup(key, outFrame);
}

void GpuSmartRenderCache::insert(const QByteArray &key, qint64 timeUs, const QImage &frame)
{
    QMutexLocker lock(&m_mutex);
    m_lru.insert(key, timeUs, frame);
}

int GpuSmartRenderCache::invalidateRange(qint64 startUs, qint64 endUs)
{
    const qint64 lo = qMin(startUs, endUs);
    const qint64 hi = qMax(startUs, endUs);
    QMutexLocker lock(&m_mutex);
    // 範囲外の描画中の結果も入れない (無効化の原因になった編集の前に描き始めた可能性がある)。
    ++m_clearEpoch;
    for (auto it = m_inFlight.begin(); it != m_inFlight.end(); ) {
        if (it.value()->timeUs >= lo && it.value()->timeUs <= hi) {
            it.value()->detached = true;
            it = m_inFlight.erase(it);
        } else {
            ++it;
        }
    }
    return m_lru.invalidateRange(startUs, endUs);
}

QImage GpuSmartRenderCache::renderOrFetchWithFn(const QByteArray &key, qint64 timeUs,
                                                const std::function<QImage()> &renderFn)
{
    return renderOrFetchImpl(key, timeUs, renderFn, nullptr);
}

QImage GpuSmartRenderCache::renderOrFetchImpl(const QByteArray &inputKey, qint64 timeUs,
                                              const std::function<QImage()> &renderFn,
                                              bool *inserted)
{
    // renderFn が呼び出し元のキーを書き換えても、登録と公開には同じバイト列を使う。
    const QByteArray key(inputKey.constData(), inputKey.size());
    if (inserted)
        *inserted = false;
    if (key.isEmpty()) {
        {
            QMutexLocker lock(&m_mutex);
            m_lru.countMiss();
        }
        return callRenderFn(renderFn);
    }

    std::shared_ptr<InFlight> job;
    {
        QMutexLocker lock(&m_mutex);
        // この呼び出しが始まった時点の世代。待っている間に clear() / invalidateRange() が
        // 来たら、呼び出し元のキーはもう古いかもしれないので登録も保存もしない。
        const quint64 entryEpoch = m_clearEpoch;
        for (;;) {
            QImage cached;
            if (m_lru.lookup(key, &cached, /*countMiss=*/false))
                return cached;
            if (g_inRenderDepth > 0) {
                // renderFn の中からの要求: 他スレッドの描画を待つと相互再入で両方が止まりうるので、
                // 合流せずに直接描く (結果は保存しない)。
                m_lru.countMiss();
                lock.unlock();
                return callRenderFn(renderFn);
            }
            const auto it = m_inFlight.constFind(key);
            if (it == m_inFlight.constEnd())
                break;
            const std::shared_ptr<InFlight> other = it.value();
            if (other->epoch != m_clearEpoch) {
                // 無効化 (範囲外も含む) より前に始まった描画には合流しない: 外して自分で描き直す。
                // その結果は元の待機者にだけ返り、LRU には入らない。
                other->detached = true;
                m_inFlight.remove(key);
                break;
            }
            while (!other->finished)
                other->done.wait(&m_mutex);
            if (!other->failed) {
                m_lru.countHit();
                return other->result;
            }
            if (m_clearEpoch != entryEpoch) {
                // 無効化前の要求を再登録すると古い描画結果がキャッシュに戻ってしまう。
                m_lru.countMiss();
                lock.unlock();
                return callRenderFn(renderFn);
            }
            // 先に描画していたスレッドが例外で抜けた: もう一度引き直し、必要なら自分が描く。
        }
        m_lru.countMiss();
        job = std::make_shared<InFlight>();
        job->timeUs = timeUs;
        job->epoch = m_clearEpoch; // renderFn を呼ぶ前に、mutex の中で世代を取る
        m_inFlight.insert(key, job);
    }

    // 例外で抜けても待機スレッドを必ず起こし、slot を外す (キャッシュの mutex は描画中に持たない)。
    // 例外はそのまま呼び出し元へ伝わる。
    struct Publisher {
        GpuSmartRenderCache *cache;
        const QByteArray &key;
        std::shared_ptr<InFlight> job;
        bool *inserted;
        bool succeeded;
        bool uncacheable;
        QImage image;

        ~Publisher()
        {
            QMutexLocker lock(&cache->m_mutex);
            if (!succeeded)
                job->detached = true;
            else if (!uncacheable && !job->detached && cache->m_clearEpoch == job->epoch) {
                // デストラクタは noexcept なので、確保失敗 (bad_alloc) は保存しないだけにする。
                // slot の除去と通知は下で必ず行う。
                try {
                    const bool stored = cache->m_lru.insert(key, job->timeUs, image);
                    if (inserted)
                        *inserted = stored;
                } catch (...) {
                }
            }
            job->result = image;
            job->failed = !succeeded;
            job->finished = true;
            const auto it = cache->m_inFlight.find(key);
            if (it != cache->m_inFlight.end() && it.value() == job)
                cache->m_inFlight.erase(it);
            job->done.wakeAll();
        }
    };
    Publisher publisher{this, key, job, inserted, false, false, QImage()};
    // 保存しない印が付いた絵 (GPU の一時失敗で CPU に落ちた等) は返すだけで LRU に入れない。
    QImage rendered = callRenderFn(renderFn, &publisher.uncacheable);
    publisher.image = rendered;
    publisher.succeeded = true;
    return rendered;
}

QImage GpuSmartRenderCache::renderOrFetch(Timeline *tl, qint64 timeUs, const QSize &outSize)
{
    // オフライン (欠落) メディアを含むフレームは、復帰後に古い絵が残らないようキャッシュを通さない。
    if (tl && tl->offlineClipCount() > 0)
        return tlrender::renderFrameAt(tl, timeUs, outSize);
    return renderOrFetchWithFn(computeFrameKey(tl, timeUs, outSize), timeUs,
                               [tl, timeUs, outSize]() {
                                   return tlrender::renderFrameAt(tl, timeUs, outSize);
                               });
}

int GpuSmartRenderCache::prefetchFrames(Timeline *tl, qint64 startUs, int frameCount, double fps, const QSize &outSize)
{
    if (!tl || frameCount <= 0 || !std::isfinite(fps) || fps <= 0.0)
        return 0;
    if (tl->offlineClipCount() > 0)
        return 0; // オフラインのフレームはキャッシュしない
    const double stepUs = 1e6 / fps;
    if (!std::isfinite(stepUs) || stepUs <= 0.0)
        return 0;
    constexpr qint64 kMaxUs = std::numeric_limits<qint64>::max();
    int newlyCached = 0;
    for (int i = 0; i < frameCount; ++i) {
        // 整数へのキャストと startUs への加算が qint64 をはみ出す前に止める (符号付き
        // オーバーフローは一度も評価しない)。offset は 0 以上なので kMaxUs - offset は溢れない。
        const double offsetUs = std::round(static_cast<double>(i) * stepUs);
        if (!(offsetUs < static_cast<double>(kMaxUs)))
            break;
        const qint64 offset = static_cast<qint64>(offsetUs);
        if (startUs > kMaxUs - offset)
            break;
        const qint64 tUs = startUs + offset;
        const QByteArray key = computeFrameKey(tl, tUs, outSize);
        if (key.isEmpty())
            continue; // 内容から決められないフレームは先読みしても使えない
        // 再生側と同じ経路 (同時ミスの重複排除 / clear 中の結果を入れない) を通し、
        // 実際に LRU へ保存できたフレームだけ数える。
        bool inserted = false;
        renderOrFetchImpl(key, tUs, [tl, tUs, outSize]() {
            return tlrender::renderFrameAt(tl, tUs, outSize);
        }, &inserted);
        if (inserted)
            ++newlyCached;
    }
    return newlyCached;
}

SmartCacheStats GpuSmartRenderCache::stats() const
{
    QMutexLocker lock(&m_mutex);
    return m_lru.stats();
}

// ---------------------------------------------------------------------------
// ClipStageCache
// ---------------------------------------------------------------------------
ClipStageCache &ClipStageCache::instance()
{
    static ClipStageCache s_cache;
    return s_cache;
}

ClipStageCache::ClipStageCache(qint64 maxBytes)
    : m_lru(maxBytes)
{
}

void ClipStageCache::setMaxBytes(qint64 maxBytes)
{
    QMutexLocker lock(&m_mutex);
    m_lru.setMaxBytes(maxBytes);
}

qint64 ClipStageCache::maxBytes() const
{
    QMutexLocker lock(&m_mutex);
    return m_lru.maxBytes();
}

void ClipStageCache::clear()
{
    QMutexLocker lock(&m_mutex);
    m_lru.clear();
}

QByteArray ClipStageCache::computeClipKey(const ClipInfo &clip, qint64 sourcePtsUs, const QSize &outSize,
                                          bool gpuEnabled, bool proxyMode)
{
    KeyContext ctx;
    KeyWriter &w = ctx.w;
    // FX の startSec / endSec、キーフレーム、wiggle などはクリップ内時刻で決まるが、キーに入るのは
    // sourcePtsUs だけ。タイムリマップ (フリーズ / 往復)、速度ランプ、時間窓つき FX があると、
    // 別々のクリップ内時刻が同じ sourcePtsUs に丸まって違う絵が衝突しうるのでキャッシュしない。
    if (clip.hasTimeRemap() || !clip.speedRamp.isIdentity())
        return QByteArray();
    for (const VideoEffect &fx : clip.effects) {
        if (fx.startSec > 0.0 || fx.endSec >= 0.0)
            return QByteArray();
    }
    w.tag('S');
    w.i(2); // キー形式の版
    w.i(sourcePtsUs);
    w.size(outSize);
    w.b(gpuEnabled);
    w.b(proxyMode);
    feedRenderEnvironment(w);
    ctx.creativeActive = creative::hasAnyActiveConfig();
    w.b(ctx.creativeActive);
    feedClip(ctx, clip, nullptr);
    if (ctx.uncacheable)
        return QByteArray();
    return w.finish();
}

bool ClipStageCache::lookup(const QByteArray &key, QImage *outFrame)
{
    QMutexLocker lock(&m_mutex);
    return m_lru.lookup(key, outFrame);
}

void ClipStageCache::insert(const QByteArray &key, const QImage &frame)
{
    QMutexLocker lock(&m_mutex);
    m_lru.insert(key, 0, frame);
}

SmartCacheStats ClipStageCache::stats() const
{
    QMutexLocker lock(&m_mutex);
    return m_lru.stats();
}

} // namespace gpupipe
