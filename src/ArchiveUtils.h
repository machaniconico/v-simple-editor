#pragma once

#include <QByteArray>
#include <QMap>
#include <QString>

namespace archive {

// Decompress raw RFC 1951 DEFLATE stream.
bool inflateRaw(const QByteArray &compressed,
                QByteArray *out,
                QString *error = nullptr,
                qint64 maxOutBytes = 256LL * 1024 * 1024);

// Detect gzip magic bytes (0x1F 0x8B).
bool isGzipData(const QByteArray &data);

// Decompress RFC 1952 gzip payload (supports FEXTRA, FNAME, FCOMMENT, FHCRC).
bool gunzip(const QByteArray &compressed,
            QByteArray *out,
            QString *error = nullptr,
            qint64 maxOutBytes = 256LL * 1024 * 1024);

// Wrap raw bytes in a valid RFC 1952 gzip stream (using RFC 1951 stored blocks).
QByteArray gzipStore(const QByteArray &raw);

// Detect ZIP magic bytes (PK\x03\x04 or PK\x05\x06).
bool isZipData(const QByteArray &data);

// Extract all file entries from a ZIP archive (supports Store=0 and Deflate=8).
// Keys are normalized forward-slash relative paths inside the archive.
bool readZipEntries(const QByteArray &zipData,
                    QMap<QString, QByteArray> *entries,
                    QString *error = nullptr,
                    qint64 maxTotalBytes = 256LL * 1024 * 1024);

// Build a valid ZIP archive using Store (method 0) for all entries.
QByteArray writeZipStore(const QMap<QString, QByteArray> &entries);

} // namespace archive
