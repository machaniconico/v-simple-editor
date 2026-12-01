#pragma once

#include "Camera3D.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

class Timeline;

namespace blender::vfx {

// Shared clamps for resolution / frame range (script generator, renderer, GUI, MCP).
inline constexpr int kMinRenderDimension = 16;
inline constexpr int kMaxRenderDimension = 16384;
inline constexpr int kMaxRenderFrameNumber = 1000000;
inline constexpr int kMaxRenderFrameSpan = 100000;

struct BlenderRenderSpec {
    QString blenderExePath;           // Auto-discovered when empty
    QString blendScenePath;           // Optional .blend file to open before injecting camera
    QString outputDir;                // Directory for rendered PNG/EXR frames
    QString filePrefix = QStringLiteral("vfx_");
    int width = 1920;
    int height = 1080;
    double fps = 30.0;
    int startFrame = 1;
    int endFrame = 1;
    QString imageFormat = QStringLiteral("PNG"); // "PNG" or "OPEN_EXR"
    bool transparentBackground = true;
    bool addReferenceCube = true;
};

struct BlenderRenderResult {
    bool ok = false;
    QString blenderExeUsed;
    QString scriptPath;
    QStringList renderedFiles;
    int exitCode = -1;
    int elapsedMs = 0;
    QString error;

    QJsonObject toJson() const;
};

// Auto-discovers installed Blender executable (VEDITOR_BLENDER_EXE, PATH, or Program Files\Blender Foundation).
QString discoverBlenderExecutable();

// Generates a self-contained Blender bpy Python script that recreates the keyframed Camera3D
// animation, sets render resolution/fps/transparency, and renders [startFrame..endFrame].
QString generateCameraBpyScript(const Camera3D &camera, const BlenderRenderSpec &spec);

// Writes the generated bpy script and executes Blender in headless background mode.
BlenderRenderResult renderCameraToFrames(const Camera3D &camera,
                                         const BlenderRenderSpec &spec,
                                         int timeoutMs = 120000);

// Imports rendered frame(s) as consecutive 1/fps still clips starting at timeline
// time `insertAtSec` (inPoint = 0, outPoint = 1/fps, gap via leadInSec). Existing
// clips are never overwritten or rippled: the first unlocked video track at or above
// `videoTrackIndex` whose range is free is used, otherwise a new track is added.
// Records exactly one undo step. `placedTrackIndexOut` receives the track used.
bool importRenderedFramesToTimeline(Timeline *tl,
                                    const QStringList &framePaths,
                                    double insertAtSec,
                                    double fps = 30.0,
                                    int videoTrackIndex = 0,
                                    int *placedTrackIndexOut = nullptr);

} // namespace blender::vfx
