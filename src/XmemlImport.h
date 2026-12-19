#pragma once

#include "MarkerData.h"
#include "Timeline.h"

#include <QString>
#include <QStringList>
#include <QVector>

// ---------------------------------------------------------------------------
// FCP7 XML (xmeml v4 / v5) Importer — Adobe Premiere Pro & DaVinci Resolve
// ---------------------------------------------------------------------------

namespace xmeml {

struct ImportResult {
    QString title;
    double fps = 30.0;  // timing fallback when no <rate> is present
    // Sequence frame size; 0 x 0 when the source does not state both, so the
    // imported sequence inherits the project resolution instead of a forced 1080p.
    int width = 0;
    int height = 0;

    // Primary sequence tracks (index 0 = V1 / A1).
    QVector<QVector<ClipInfo>> videoTracks{QVector<ClipInfo>{}};
    QVector<QVector<ClipInfo>> audioTracks{QVector<ClipInfo>{}};

    // Sequence-level markers.
    QVector<Marker> markers;

    // Additional / nested sequences found in the same xmeml document.
    QVector<TimelineSequence> sequences;

    QStringList warnings;
    QString error;
    int resolvedFiles = 0;
    int unresolvedFiles = 0;
};

// Parse an FCP7 XML (xmeml) document string.
// `directory` is used as a fallback search folder for missing/relative media paths.
ImportResult parseXml(const QString &xml, const QString &directory = QString());

// Read and parse an FCP7 XML (.xml) file from disk.
ImportResult readXmeml(const QString &filePath);

// Apply the parsed xmeml result to Timeline as a new sequence (plus any nested/extra
// sequences and markers). Maps provisional linkGroups via Timeline::allocateLinkGroup().
bool applyImport(Timeline &timeline, ImportResult &result, QStringList *warnings = nullptr);

} // namespace xmeml
