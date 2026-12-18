#include "ArchiveUtils.h"

#include <QtGlobal>
#include <algorithm>
#include <array>
#include <cstring>

namespace archive {

namespace {

constexpr int kMaxBits = 15;
constexpr int kMaxLitLenCodes = 288;
constexpr int kMaxDistCodes = 32;

quint16 readU16Le(const uchar *p)
{
    return static_cast<quint16>(p[0]) | (static_cast<quint16>(p[1]) << 8);
}

quint32 readU32Le(const uchar *p)
{
    return static_cast<quint32>(p[0])
         | (static_cast<quint32>(p[1]) << 8)
         | (static_cast<quint32>(p[2]) << 16)
         | (static_cast<quint32>(p[3]) << 24);
}

void appendU16Le(QByteArray &buf, quint16 v)
{
    buf.append(static_cast<char>(v & 0xFFu));
    buf.append(static_cast<char>((v >> 8) & 0xFFu));
}

void appendU32Le(QByteArray &buf, quint32 v)
{
    buf.append(static_cast<char>(v & 0xFFu));
    buf.append(static_cast<char>((v >> 8) & 0xFFu));
    buf.append(static_cast<char>((v >> 16) & 0xFFu));
    buf.append(static_cast<char>((v >> 24) & 0xFFu));
}

quint32 computeCrc32(const QByteArray &data)
{
    quint32 crc = 0xFFFFFFFFu;
    const auto *p = reinterpret_cast<const uchar *>(data.constData());
    for (int i = 0; i < data.size(); ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
    return crc ^ 0xFFFFFFFFu;
}

struct BitReader {
    const uchar *data = nullptr;
    qint64 size = 0;
    qint64 bytePos = 0;
    quint64 bitBuf = 0;
    int bitCount = 0;

    bool ensureBits(int n)
    {
        while (bitCount < n) {
            if (bytePos >= size)
                return false;
            bitBuf |= static_cast<quint64>(data[bytePos++]) << bitCount;
            bitCount += 8;
        }
        return true;
    }

    bool readBits(int n, quint32 &out)
    {
        if (n == 0) {
            out = 0;
            return true;
        }
        if (!ensureBits(n))
            return false;
        out = static_cast<quint32>(bitBuf & ((1ULL << n) - 1ULL));
        bitBuf >>= n;
        bitCount -= n;
        return true;
    }

    void alignToByte()
    {
        const int discard = bitCount & 7;
        bitBuf >>= discard;
        bitCount -= discard;
    }

    bool readByteAligned(uchar &out)
    {
        if (bitCount >= 8) {
            out = static_cast<uchar>(bitBuf & 0xFFu);
            bitBuf >>= 8;
            bitCount -= 8;
            return true;
        }
        if (bytePos >= size)
            return false;
        out = data[bytePos++];
        return true;
    }
};

struct HuffmanTree {
    std::array<int, kMaxBits + 1> count{};
    std::array<int, kMaxLitLenCodes> symbols{};
    int maxLen = 0;

    bool build(const int *lengths, int numSymbols)
    {
        count.fill(0);
        maxLen = 0;
        for (int i = 0; i < numSymbols; ++i) {
            const int len = lengths[i];
            if (len < 0 || len > kMaxBits)
                return false;
            if (len > 0) {
                ++count[len];
                if (len > maxLen)
                    maxLen = len;
            }
        }
        if (maxLen == 0)
            return true;

        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0)
                return false;
        }

        std::array<int, kMaxBits + 1> offsets{};
        offsets[1] = 0;
        for (int len = 1; len < kMaxBits; ++len)
            offsets[len + 1] = offsets[len] + count[len];

        for (int sym = 0; sym < numSymbols; ++sym) {
            const int len = lengths[sym];
            if (len > 0)
                symbols[offsets[len]++] = sym;
        }
        return true;
    }

    bool decode(BitReader &br, int &outSym) const
    {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= maxLen; ++len) {
            quint32 bit = 0;
            if (!br.readBits(1, bit))
                return false;
            code |= static_cast<int>(bit);
            const int cnt = count[len];
            if (code - cnt < first) {
                outSym = symbols[index + (code - first)];
                return true;
            }
            index += cnt;
            first = (first + cnt) << 1;
            code <<= 1;
        }
        return false;
    }
};

bool buildFixedTrees(HuffmanTree &litLenTree, HuffmanTree &distTree)
{
    int litLengths[kMaxLitLenCodes];
    for (int i = 0; i <= 143; ++i) litLengths[i] = 8;
    for (int i = 144; i <= 255; ++i) litLengths[i] = 9;
    for (int i = 256; i <= 279; ++i) litLengths[i] = 7;
    for (int i = 280; i <= 287; ++i) litLengths[i] = 8;

    int distLengths[kMaxDistCodes];
    for (int i = 0; i < kMaxDistCodes; ++i) distLengths[i] = 5;

    return litLenTree.build(litLengths, 288) && distTree.build(distLengths, 32);
}

bool decodeBlock(BitReader &br,
                 const HuffmanTree &litLenTree,
                 const HuffmanTree &distTree,
                 QByteArray &out,
                 qint64 maxOutBytes,
                 QString *error)
{
    static constexpr int kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static constexpr int kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static constexpr int kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
        8193, 12289, 16385, 24577
    };
    static constexpr int kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    for (;;) {
        int sym = 0;
        if (!litLenTree.decode(br, sym)) {
            if (error) *error = QStringLiteral("DEFLATE ハフマン符号の復号に失敗しました。");
            return false;
        }
        if (sym < 256) {
            if (out.size() >= maxOutBytes) {
                if (error) *error = QStringLiteral("展開サイズが上限を超えました。");
                return false;
            }
            out.append(static_cast<char>(sym));
        } else if (sym == 256) {
            return true;
        } else {
            const int lenIdx = sym - 257;
            if (lenIdx < 0 || lenIdx >= 29) {
                if (error) *error = QStringLiteral("不正な DEFLATE 長さシンボルです。");
                return false;
            }
            quint32 extra = 0;
            if (!br.readBits(kLenExtra[lenIdx], extra)) {
                if (error) *error = QStringLiteral("DEFLATE ストリームが途中で終了しました。");
                return false;
            }
            const int matchLen = kLenBase[lenIdx] + static_cast<int>(extra);

            int distSym = 0;
            if (!distTree.decode(br, distSym) || distSym < 0 || distSym >= 30) {
                if (error) *error = QStringLiteral("不正な DEFLATE 距離シンボルです。");
                return false;
            }
            quint32 distExtra = 0;
            if (!br.readBits(kDistExtra[distSym], distExtra)) {
                if (error) *error = QStringLiteral("DEFLATE 距離ビットが途中で終了しました。");
                return false;
            }
            const int dist = kDistBase[distSym] + static_cast<int>(distExtra);
            if (dist <= 0 || dist > out.size()) {
                if (error) *error = QStringLiteral("DEFLATE 参照距離が出力バッファ範囲外です。");
                return false;
            }
            if (static_cast<qint64>(out.size()) + matchLen > maxOutBytes) {
                if (error) *error = QStringLiteral("展開サイズが上限を超えました。");
                return false;
            }
            const int start = out.size() - dist;
            for (int i = 0; i < matchLen; ++i)
                out.append(out.at(start + i));
        }
    }
}

bool decodeDynamicTrees(BitReader &br,
                        HuffmanTree &litLenTree,
                        HuffmanTree &distTree,
                        QString *error)
{
    quint32 hlit = 0, hdist = 0, hclen = 0;
    if (!br.readBits(5, hlit) || !br.readBits(5, hdist) || !br.readBits(4, hclen)) {
        if (error) *error = QStringLiteral("動的ハフマンヘッダの読み込みに失敗しました。");
        return false;
    }
    const int numLitLen = static_cast<int>(hlit) + 257;
    const int numDist = static_cast<int>(hdist) + 1;
    const int numCodeLen = static_cast<int>(hclen) + 4;
    if (numLitLen > kMaxLitLenCodes || numDist > kMaxDistCodes) {
        if (error) *error = QStringLiteral("動的ハフマンテーブルサイズが不正です。");
        return false;
    }

    static constexpr int kCodeLenOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };
    int codeLenLengths[19] = {};
    for (int i = 0; i < numCodeLen; ++i) {
        quint32 bits = 0;
        if (!br.readBits(3, bits)) {
            if (error) *error = QStringLiteral("コード長テーブルが途中で終了しました。");
            return false;
        }
        codeLenLengths[kCodeLenOrder[i]] = static_cast<int>(bits);
    }

    HuffmanTree codeLenTree;
    if (!codeLenTree.build(codeLenLengths, 19)) {
        if (error) *error = QStringLiteral("コード長ハフマン木の構築に失敗しました。");
        return false;
    }

    int lengths[kMaxLitLenCodes + kMaxDistCodes] = {};
    const int total = numLitLen + numDist;
    int idx = 0;
    while (idx < total) {
        int sym = 0;
        if (!codeLenTree.decode(br, sym)) {
            if (error) *error = QStringLiteral("動的コード長の復号に失敗しました。");
            return false;
        }
        if (sym < 16) {
            lengths[idx++] = sym;
        } else if (sym == 16) {
            if (idx == 0) {
                if (error) *error = QStringLiteral("不正なコード長リピート(16)です。");
                return false;
            }
            quint32 rep = 0;
            if (!br.readBits(2, rep))
                return false;
            const int count = static_cast<int>(rep) + 3;
            const int prev = lengths[idx - 1];
            if (idx + count > total) {
                if (error) *error = QStringLiteral("コード長リピートが範囲外です。");
                return false;
            }
            for (int r = 0; r < count; ++r)
                lengths[idx++] = prev;
        } else if (sym == 17) {
            quint32 rep = 0;
            if (!br.readBits(3, rep))
                return false;
            const int count = static_cast<int>(rep) + 3;
            if (idx + count > total) {
                if (error) *error = QStringLiteral("ゼロリピート(17)が範囲外です。");
                return false;
            }
            for (int r = 0; r < count; ++r)
                lengths[idx++] = 0;
        } else if (sym == 18) {
            quint32 rep = 0;
            if (!br.readBits(7, rep))
                return false;
            const int count = static_cast<int>(rep) + 11;
            if (idx + count > total) {
                if (error) *error = QStringLiteral("ゼロリピート(18)が範囲外です。");
                return false;
            }
            for (int r = 0; r < count; ++r)
                lengths[idx++] = 0;
        } else {
            if (error) *error = QStringLiteral("不正なコード長シンボルです。");
            return false;
        }
    }

    if (!litLenTree.build(lengths, numLitLen)
        || !distTree.build(lengths + numLitLen, numDist)) {
        if (error) *error = QStringLiteral("動的ハフマン木の構築に失敗しました。");
        return false;
    }
    return true;
}

} // namespace

bool inflateRaw(const QByteArray &compressed,
                QByteArray *out,
                QString *error,
                qint64 maxOutBytes)
{
    if (!out)
        return false;
    out->clear();

    BitReader br;
    br.data = reinterpret_cast<const uchar *>(compressed.constData());
    br.size = compressed.size();

    bool finalBlock = false;
    while (!finalBlock) {
        quint32 bfinal = 0;
        quint32 btype = 0;
        if (!br.readBits(1, bfinal) || !br.readBits(2, btype)) {
            if (error) *error = QStringLiteral("DEFLATE ブロックヘッダの読み込みに失敗しました。");
            return false;
        }
        finalBlock = (bfinal != 0);

        if (btype == 0) {
            br.alignToByte();
            uchar b0 = 0, b1 = 0, b2 = 0, b3 = 0;
            if (!br.readByteAligned(b0) || !br.readByteAligned(b1)
                || !br.readByteAligned(b2) || !br.readByteAligned(b3)) {
                if (error) *error = QStringLiteral("非圧縮ブロックのヘッダが途中で終了しました。");
                return false;
            }
            const quint16 len = static_cast<quint16>(b0) | (static_cast<quint16>(b1) << 8);
            const quint16 nlen = static_cast<quint16>(b2) | (static_cast<quint16>(b3) << 8);
            if ((len ^ 0xFFFFu) != nlen) {
                if (error) *error = QStringLiteral("非圧縮ブロックの長さチェックに失敗しました。");
                return false;
            }
            if (static_cast<qint64>(out->size()) + len > maxOutBytes) {
                if (error) *error = QStringLiteral("展開サイズが上限を超えました。");
                return false;
            }
            for (int i = 0; i < len; ++i) {
                uchar ch = 0;
                if (!br.readByteAligned(ch)) {
                    if (error) *error = QStringLiteral("非圧縮ブロックのデータが途中で終了しました。");
                    return false;
                }
                out->append(static_cast<char>(ch));
            }
        } else if (btype == 1) {
            HuffmanTree litLenTree, distTree;
            if (!buildFixedTrees(litLenTree, distTree)) {
                if (error) *error = QStringLiteral("固定ハフマン木の構築に失敗しました。");
                return false;
            }
            if (!decodeBlock(br, litLenTree, distTree, *out, maxOutBytes, error))
                return false;
        } else if (btype == 2) {
            HuffmanTree litLenTree, distTree;
            if (!decodeDynamicTrees(br, litLenTree, distTree, error))
                return false;
            if (!decodeBlock(br, litLenTree, distTree, *out, maxOutBytes, error))
                return false;
        } else {
            if (error) *error = QStringLiteral("不正な DEFLATE ブロック種別 (3) です。");
            return false;
        }
    }
    return true;
}

bool isGzipData(const QByteArray &data)
{
    return data.size() >= 18
        && static_cast<uchar>(data[0]) == 0x1Fu
        && static_cast<uchar>(data[1]) == 0x8Bu;
}

bool gunzip(const QByteArray &compressed,
            QByteArray *out,
            QString *error,
            qint64 maxOutBytes)
{
    if (!out)
        return false;
    out->clear();

    if (!isGzipData(compressed)) {
        if (error) *error = QStringLiteral("有効な gzip データではありません。");
        return false;
    }

    const auto *p = reinterpret_cast<const uchar *>(compressed.constData());
    const int size = compressed.size();
    if (p[2] != 8) {
        if (error) *error = QStringLiteral("未対応の gzip 圧縮方式です。");
        return false;
    }
    const uchar flg = p[3];
    int pos = 10;

    if (flg & 0x04) { // FEXTRA
        if (pos + 2 > size) {
            if (error) *error = QStringLiteral("gzip FEXTRA ヘッダが破損しています。");
            return false;
        }
        const int xlen = readU16Le(p + pos);
        pos += 2 + xlen;
    }
    if (flg & 0x08) { // FNAME
        while (pos < size && p[pos] != 0) ++pos;
        ++pos;
    }
    if (flg & 0x10) { // FCOMMENT
        while (pos < size && p[pos] != 0) ++pos;
        ++pos;
    }
    if (flg & 0x02) { // FHCRC
        pos += 2;
    }
    if (pos >= size - 8) {
        if (error) *error = QStringLiteral("gzip ヘッダが途中で終了しています。");
        return false;
    }

    const QByteArray deflatePayload = QByteArray::fromRawData(
        compressed.constData() + pos, size - pos - 8);
    if (!inflateRaw(deflatePayload, out, error, maxOutBytes))
        return false;

    const quint32 expectedCrc = readU32Le(p + size - 8);
    const quint32 actualCrc = computeCrc32(*out);
    if (expectedCrc != actualCrc) {
        if (error) *error = QStringLiteral("gzip CRC32 チェックサムが一致しません。");
        return false;
    }
    return true;
}

QByteArray gzipStore(const QByteArray &raw)
{
    QByteArray out;
    // Standard 10-byte gzip header
    out.append(static_cast<char>(0x1F));
    out.append(static_cast<char>(0x8B));
    out.append(static_cast<char>(0x08)); // deflate
    out.append(static_cast<char>(0x00)); // flags
    appendU32Le(out, 0);                 // mtime
    out.append(static_cast<char>(0x00)); // xfl
    out.append(static_cast<char>(0xFF)); // os = unknown

    // Split raw payload into <= 65535 byte RFC 1951 stored blocks
    int pos = 0;
    const int total = raw.size();
    do {
        const int chunk = qMin(65535, total - pos);
        const bool isFinal = (pos + chunk >= total);
        out.append(static_cast<char>(isFinal ? 0x01 : 0x00));
        const quint16 len = static_cast<quint16>(chunk);
        appendU16Le(out, len);
        appendU16Le(out, static_cast<quint16>(len ^ 0xFFFFu));
        if (chunk > 0)
            out.append(raw.constData() + pos, chunk);
        pos += chunk;
    } while (pos < total);

    appendU32Le(out, computeCrc32(raw));
    appendU32Le(out, static_cast<quint32>(raw.size()));
    return out;
}

bool isZipData(const QByteArray &data)
{
    if (data.size() < 22)
        return false;
    const auto *p = reinterpret_cast<const uchar *>(data.constData());
    const quint32 sig = readU32Le(p);
    return sig == 0x04034B50u || sig == 0x06054B50u;
}

bool readZipEntries(const QByteArray &zipData,
                    QMap<QString, QByteArray> *entries,
                    QString *error,
                    qint64 maxTotalBytes)
{
    if (!entries)
        return false;
    entries->clear();

    if (!isZipData(zipData)) {
        if (error) *error = QStringLiteral("有効な ZIP アーカイブではありません。");
        return false;
    }

    const auto *p = reinterpret_cast<const uchar *>(zipData.constData());
    const qint64 size = zipData.size();

    // Locate End of Central Directory (EOCD: 0x06054B50) scanning backwards.
    qint64 eocdPos = -1;
    const qint64 minPos = qMax<qint64>(0, size - 65557);
    for (qint64 i = size - 22; i >= minPos; --i) {
        if (readU32Le(p + i) == 0x06054B50u) {
            eocdPos = i;
            break;
        }
    }
    if (eocdPos < 0) {
        if (error) *error = QStringLiteral("ZIP の EOCD レコードが見つかりません。");
        return false;
    }

    const quint16 totalEntries = readU16Le(p + eocdPos + 10);
    const quint32 cdSize = readU32Le(p + eocdPos + 12);
    const quint32 cdOffset = readU32Le(p + eocdPos + 16);
    const qint64 cdEnd = static_cast<qint64>(cdOffset) + cdSize;
    if (cdEnd > eocdPos) {
        if (error) *error = QStringLiteral("ZIP セントラルディレクトリが破損しています。");
        return false;
    }

    qint64 totalExtracted = 0;
    qint64 pos = cdOffset;
    for (int idx = 0; idx < totalEntries; ++idx) {
        if (pos + 46 > cdEnd || readU32Le(p + pos) != 0x02014B50u) {
            if (error) *error = QStringLiteral("ZIP セントラルディレクトリエントリが不正です。");
            return false;
        }
        const quint16 method = readU16Le(p + pos + 10);
        const quint32 compSize = readU32Le(p + pos + 20);
        const quint32 uncompSize = readU32Le(p + pos + 24);
        const quint16 nameLen = readU16Le(p + pos + 28);
        const quint16 extraLen = readU16Le(p + pos + 30);
        const quint16 commentLen = readU16Le(p + pos + 32);
        const quint32 localOffset = readU32Le(p + pos + 42);

        if (pos + 46 + nameLen + extraLen + commentLen > cdEnd) {
            if (error) *error = QStringLiteral("ZIP エントリ名が範囲外です。");
            return false;
        }
        QString name = QString::fromUtf8(
            zipData.constData() + pos + 46, nameLen);
        name.replace(QLatin1Char('\\'), QLatin1Char('/'));
        pos += 46 + nameLen + extraLen + commentLen;

        if (name.endsWith(QLatin1Char('/')))
            continue; // directory entry

        if (static_cast<qint64>(localOffset) + 30 > cdOffset
            || readU32Le(p + localOffset) != 0x04034B50u) {
            if (error) *error = QStringLiteral("ZIP ローカルファイルヘッダが不正です: %1").arg(name);
            return false;
        }
        const quint16 lNameLen = readU16Le(p + localOffset + 26);
        const quint16 lExtraLen = readU16Le(p + localOffset + 28);
        const qint64 dataStart = static_cast<qint64>(localOffset) + 30 + lNameLen + lExtraLen;
        if (dataStart + compSize > cdOffset) {
            if (error) *error = QStringLiteral("ZIP エントリデータが範囲外です: %1").arg(name);
            return false;
        }
        const qint64 remaining = maxTotalBytes >= totalExtracted
            ? maxTotalBytes - totalExtracted : -1;
        const qint64 decodedSize = method == 0 ? compSize : uncompSize;
        if (decodedSize > remaining) {
            if (error) *error = QStringLiteral("ZIP 展開サイズ合計が上限を超えました。");
            return false;
        }
        if (method == 0 && compSize != uncompSize) {
            if (error) *error = QStringLiteral("ZIP Store エントリのサイズが不正です: %1").arg(name);
            return false;
        }

        QByteArray content;
        if (method == 0) {
            content = QByteArray(zipData.constData() + dataStart, compSize);
        } else if (method == 8) {
            const QByteArray compressed = QByteArray::fromRawData(
                zipData.constData() + dataStart, compSize);
            if (!inflateRaw(compressed, &content, error, remaining))
                return false;
        } else {
            // Skip unsupported compression methods without failing the whole archive
            continue;
        }
        totalExtracted += content.size();
        entries->insert(name, content);
    }

    return true;
}

QByteArray writeZipStore(const QMap<QString, QByteArray> &entries)
{
    QByteArray zip;
    struct CdRecord {
        QByteArray name;
        quint32 crc = 0;
        quint32 size = 0;
        quint32 localOffset = 0;
    };
    QVector<CdRecord> records;
    records.reserve(entries.size());

    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
        const QByteArray nameUtf8 = it.key().toUtf8();
        const QByteArray &payload = it.value();
        const quint32 crc = computeCrc32(payload);
        const quint32 sz = static_cast<quint32>(payload.size());
        const quint32 localOffset = static_cast<quint32>(zip.size());

        appendU32Le(zip, 0x04034B50u);
        appendU16Le(zip, 20); // version needed
        appendU16Le(zip, 0);  // flags
        appendU16Le(zip, 0);  // method = store
        appendU16Le(zip, 0);  // mod time
        appendU16Le(zip, 0);  // mod date
        appendU32Le(zip, crc);
        appendU32Le(zip, sz);
        appendU32Le(zip, sz);
        appendU16Le(zip, static_cast<quint16>(nameUtf8.size()));
        appendU16Le(zip, 0);  // extra len
        zip.append(nameUtf8);
        zip.append(payload);

        records.append({nameUtf8, crc, sz, localOffset});
    }

    const quint32 cdOffset = static_cast<quint32>(zip.size());
    for (const auto &r : records) {
        appendU32Le(zip, 0x02014B50u);
        appendU16Le(zip, 20);
        appendU16Le(zip, 20);
        appendU16Le(zip, 0);
        appendU16Le(zip, 0);
        appendU16Le(zip, 0);
        appendU16Le(zip, 0);
        appendU32Le(zip, r.crc);
        appendU32Le(zip, r.size);
        appendU32Le(zip, r.size);
        appendU16Le(zip, static_cast<quint16>(r.name.size()));
        appendU16Le(zip, 0);
        appendU16Le(zip, 0);
        appendU16Le(zip, 0);
        appendU16Le(zip, 0);
        appendU32Le(zip, 0);
        appendU32Le(zip, r.localOffset);
        zip.append(r.name);
    }

    const quint32 cdSize = static_cast<quint32>(zip.size()) - cdOffset;
    appendU32Le(zip, 0x06054B50u);
    appendU16Le(zip, 0);
    appendU16Le(zip, 0);
    appendU16Le(zip, static_cast<quint16>(records.size()));
    appendU16Le(zip, static_cast<quint16>(records.size()));
    appendU32Le(zip, cdSize);
    appendU32Le(zip, cdOffset);
    appendU16Le(zip, 0);
    return zip;
}

} // namespace archive
