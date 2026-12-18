#pragma once

#include "FcpxmlImport.h"
#include "Timeline.h"
#include "XmemlImport.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

// ---------------------------------------------------------------------------
// Native NLE Project Importers:
//   - Adobe Premiere Pro (.prproj — gzip XML or plain XML)
//   - DaVinci Resolve (.drp — ZIP archive of project/timeline/mediapool XMLs)
//   - Final Cut Pro X bundle (.fcpxmld / .fcpbundle)
// ---------------------------------------------------------------------------

namespace nativenle {

// Premiere Pro internal tick frequency: 254,016,000,000 ticks per second.
constexpr double kPremiereTicksPerSecond = 254016000000.0;

// Parse uncompressed Premiere Pro XML (<PremiereData>).
xmeml::ImportResult parsePrprojXml(const QString &xml, const QString &directory = QString());

// Read and parse an Adobe Premiere Pro project (.prproj, gzipped or plain XML).
xmeml::ImportResult readPrproj(const QString &filePath);

// Parse a DaVinci Resolve .drp archive from raw ZIP bytes.
xmeml::ImportResult parseDrpArchive(const QByteArray &zipData, const QString &directory = QString());

// Read and parse a DaVinci Resolve project (.drp) from disk.
xmeml::ImportResult readDrp(const QString &filePath);

// Read a Final Cut Pro .fcpxml file OR a .fcpxmld / .fcpbundle directory.
fcpx::xml::ImportResult readFcpxmlOrBundle(const QString &path);

} // namespace nativenle
