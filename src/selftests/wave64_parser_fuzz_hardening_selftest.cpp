#include "../ExternalPluginChain.h"
#include "../HardwareController.h"
#include "../LutImporter.h"
#include "../ProjectFile.h"
#include "../SubtitleIO.h"
#include "../SurroundPanner.h"
#include "../color/BayerDngDecoder.h"
#include "../color/CameraRawDevelop.h"

#include <QByteArray>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>

#include <cmath>
#include <cstdint>
#include <limits>
#include <random>

namespace {

bool writeBytes(const QString &path, const QByteArray &data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    return f.write(data) == data.size();
}

bool gate1CubeLutHardening(const QString &tmpDir)
{
    // 1. NaN entry in .cube must be rejected
    const QString nanCube = tmpDir + QStringLiteral("/nan.cube");
    if (!writeBytes(nanCube,
                    "LUT_3D_SIZE 2\n"
                    "0 0 0\n"
                    "1 0 0\n"
                    "0 1 0\n"
                    "1 1 0\n"
                    "0 0 1\n"
                    "1 0 1\n"
                    "0 1 1\n"
                    "nan 1 1\n")) {
        return false;
    }
    const LutData lutNan = LutImporter::loadCubeFile(nanCube);
    if (lutNan.isValid()) {
        qWarning() << "[wave64] G1 fail: NaN .cube accepted";
        return false;
    }

    // 2. Inf entry in .cube must be rejected
    const QString infCube = tmpDir + QStringLiteral("/inf.cube");
    if (!writeBytes(infCube,
                    "LUT_1D_SIZE 2\n"
                    "0 0 0\n"
                    "inf 1 1\n")) {
        return false;
    }
    if (LutImporter::loadCubeFile(infCube).isValid()) {
        qWarning() << "[wave64] G1 fail: Inf .cube accepted";
        return false;
    }

    // 3. Huge LUT_3D_SIZE must be rejected
    const QString hugeCube = tmpDir + QStringLiteral("/huge.cube");
    if (!writeBytes(hugeCube, "LUT_3D_SIZE 999999\n0 0 0\n"))
        return false;
    if (LutImporter::loadCubeFile(hugeCube).isValid()) {
        qWarning() << "[wave64] G1 fail: huge LUT_3D_SIZE accepted";
        return false;
    }

    // 4. Inverted domain must be rejected
    const QString badDom = tmpDir + QStringLiteral("/baddom.cube");
    if (!writeBytes(badDom,
                    "LUT_1D_SIZE 2\n"
                    "DOMAIN_MIN 1.0 0.0 0.0\n"
                    "DOMAIN_MAX 0.5 1.0 1.0\n"
                    "0 0 0\n"
                    "1 1 1\n")) {
        return false;
    }
    if (LutImporter::loadCubeFile(badDom).isValid()) {
        qWarning() << "[wave64] G1 fail: inverted DOMAIN accepted";
        return false;
    }

    // 5. Excess lines over size^3 must be rejected
    const QString excessCube = tmpDir + QStringLiteral("/excess.cube");
    if (!writeBytes(excessCube,
                    "LUT_1D_SIZE 2\n"
                    "0 0 0\n"
                    "0.5 0.5 0.5\n"
                    "1 1 1\n")) {
        return false;
    }
    if (LutImporter::loadCubeFile(excessCube).isValid()) {
        qWarning() << "[wave64] G1 fail: excess rows accepted";
        return false;
    }

    // 6. generatePreview with tiny/invalid size (0, 1) must not divide by zero
    LutData emptyLut;
    const QImage p0 = LutImporter::generatePreview(emptyLut, 0);
    const QImage p1 = LutImporter::generatePreview(emptyLut, 1);
    if (p0.isNull() || p1.isNull() || p0.width() < 2 || p1.width() < 2) {
        qWarning() << "[wave64] G1 fail: generatePreview(0/1) invalid";
        return false;
    }

    qInfo() << "[wave64] G1 PASS: .cube LUT boundary/NaN/Inf/overflow hardening";
    return true;
}

bool gate2SubtitleHardening(const QString &tmpDir)
{
    // 1. Overflowing hours timestamp must return -1
    if (subtitle::parseSrtTimestamp(QStringLiteral("99999999999999999999:00:00,000")) != -1) {
        qWarning() << "[wave64] G2 fail: huge SRT hours not rejected";
        return false;
    }
    if (subtitle::parseSrtTimestamp(QStringLiteral("2000000:00:00,000")) != -1) {
        qWarning() << "[wave64] G2 fail: >999999 SRT hours not rejected";
        return false;
    }
    if (subtitle::parseVttTimestamp(QStringLiteral("99999999999999999999:00:00.000")) != -1) {
        qWarning() << "[wave64] G2 fail: huge VTT hours not rejected";
        return false;
    }

    // 2. Negative ms formatting must clamp to 00:00:00,000
    if (subtitle::formatSrtTimestamp(-5000) != QStringLiteral("00:00:00,000")
        || subtitle::formatVttTimestamp(-1) != QStringLiteral("00:00:00.000")) {
        qWarning() << "[wave64] G2 fail: negative timestamp formatting";
        return false;
    }

    // 3. Corrupt / overflow-timestamp SRT file must fail cleanly
    const QString badSrt = tmpDir + QStringLiteral("/bad.srt");
    if (!writeBytes(badSrt,
                    "1\n"
                    "99999999999999999999:00:00,000 --> 99999999999999999999:00:01,000\n"
                    "Overflow cue\n\n"
                    "2\n"
                    "00:00:05,000 --> 00:00:01,000\n"
                    "Reversed cue\n")) {
        return false;
    }
    const subtitle::ImportResult rBad = subtitle::importSrt(badSrt);
    if (rBad.success || !rBad.clips.isEmpty()) {
        qWarning() << "[wave64] G2 fail: malformed SRT unexpectedly succeeded";
        return false;
    }

    // 4. Raw invalid UTF-8 binary bytes must not crash
    const QString binSrt = tmpDir + QStringLiteral("/bin.srt");
    QByteArray garbage(512, '\xFF');
    garbage[0] = '\x80';
    garbage[1] = '\x00';
    garbage[2] = '\xFE';
    if (!writeBytes(binSrt, garbage))
        return false;
    const subtitle::ImportResult rBin = subtitle::importSrt(binSrt);
    if (!rBin.clips.isEmpty()) {
        qWarning() << "[wave64] G2 fail: binary garbage parsed clips";
        return false;
    }

    qInfo() << "[wave64] G2 PASS: subtitle SRT/VTT overflow & malformed input hardening";
    return true;
}

bool gate3ProjectFileFuzz(const QString &tmpDir)
{
    const QList<QByteArray> malformedCorpus = {
        QByteArray(""),
        QByteArray("   "),
        QByteArray("{"),
        QByteArray("[]"),
        QByteArray("null"),
        QByteArray("{\"version\": \"not-a-number\"}"),
        QByteArray("{\"version\": 9999999, \"videoTracks\": \"oops\", \"audioTracks\": 123}"),
        QByteArray("{\"videoTracks\": [{\"clips\": [{\"startTime\": -1e308, \"duration\": 1e308}]}]}"),
        QByteArray("{\"surround51\": \"invalid\", \"externalPlugins\": [1,2,3]}"),
        QByteArray("\xFF\xFE\x00\x00\x01\x02\x03"),
        QByteArray(2048, '{'),
        QByteArray("{\"videoTracks\": [null, 42, {}, {\"clips\": [null, \"bad\", {\"filePath\": 123}]}]}"),
    };

    int rejectedCount = 0;
    for (int i = 0; i < malformedCorpus.size(); ++i) {
        const QString p = tmpDir + QStringLiteral("/fuzz_%1.veditor").arg(i);
        if (!writeBytes(p, malformedCorpus[i]))
            return false;
        ProjectData data;
        QString err;
        const bool ok = ProjectFile::load(p, data, &err);
        if (!ok)
            ++rejectedCount;
    }
    // At least the invalid JSON syntax cases (empty, "{", "[]", "null", binary, 2048*'{') must fail cleanly
    if (rejectedCount < 6) {
        qWarning() << "[wave64] G3 fail: expected >=6 malformed .veditor rejections, got" << rejectedCount;
        return false;
    }

    qInfo() << "[wave64] G3 PASS: ProjectFile fuzz corpus (" << malformedCorpus.size()
            << "cases, rejected=" << rejectedCount << ", 0 crashes)";
    return true;
}

bool gate4SurroundNanHardening()
{
    const double qnan = std::numeric_limits<double>::quiet_NaN();
    const double pinf = std::numeric_limits<double>::infinity();

    QJsonObject badPan;
    badPan[QStringLiteral("panX")] = qnan;
    badPan[QStringLiteral("panY")] = pinf;
    badPan[QStringLiteral("centerWeight")] = -pinf;
    badPan[QStringLiteral("lfeSend")] = qnan;
    badPan[QStringLiteral("divergence")] = 999.0;

    const surround::SurroundPanParams p = surround::SurroundPanParams::fromJson(badPan);
    if (!std::isfinite(p.panX) || !std::isfinite(p.panY) || !std::isfinite(p.centerWeight)
        || !std::isfinite(p.lfeSend) || !std::isfinite(p.divergence)) {
        qWarning() << "[wave64] G4 fail: non-finite SurroundPanParams survived fromJson";
        return false;
    }
    if (p.panX != 0.0 || p.panY != 1.0 || p.centerWeight != 0.0 || p.lfeSend != 0.0 || p.divergence != 1.0) {
        qWarning() << "[wave64] G4 fail: unexpected fallback values" << p.panX << p.panY << p.divergence;
        return false;
    }

    const auto gains = surround::computeVbapGains(p);
    for (double g : gains) {
        if (!std::isfinite(g) || g < 0.0) {
            qWarning() << "[wave64] G4 fail: non-finite VBAP gain";
            return false;
        }
    }

    QJsonObject badState;
    QJsonObject tracks;
    tracks[QStringLiteral("-5")] = badPan;
    tracks[QStringLiteral("999999")] = badPan;
    tracks[QStringLiteral("2")] = badPan;
    badState[QStringLiteral("tracks")] = tracks;

    const surround::SurroundProjectState st = surround::SurroundProjectState::fromJson(badState);
    if (st.trackParams.contains(-5) || st.trackParams.contains(999999) || !st.trackParams.contains(2)) {
        qWarning() << "[wave64] G4 fail: SurroundProjectState track index filtering failed";
        return false;
    }

    qInfo() << "[wave64] G4 PASS: SurroundPanner NaN/Inf/track-index hardening";
    return true;
}

bool gate5CameraRawNanHardening()
{
    const double qnan = std::numeric_limits<double>::quiet_NaN();
    const double pinf = std::numeric_limits<double>::infinity();

    QJsonObject bad;
    bad[QStringLiteral("enabled")] = true;
    bad[QStringLiteral("exposureEv")] = qnan;
    bad[QStringLiteral("iso")] = -999;
    bad[QStringLiteral("baseIso")] = 999999;
    bad[QStringLiteral("colorTempK")] = pinf;
    bad[QStringLiteral("tint")] = -pinf;
    bad[QStringLiteral("highlightRecovery")] = qnan;
    bad[QStringLiteral("shadowLift")] = qnan;
    bad[QStringLiteral("contrast")] = pinf;
    bad[QStringLiteral("saturation")] = qnan;
    bad[QStringLiteral("decodeGamma")] = 999;
    bad[QStringLiteral("colorSpace")] = -7;

    const cameraraw::CameraRawParams p = cameraraw::CameraRawParams::fromJson(bad);
    if (!std::isfinite(p.exposureEv) || !std::isfinite(p.colorTempK) || !std::isfinite(p.tint)
        || !std::isfinite(p.highlightRecovery) || !std::isfinite(p.shadowLift)
        || !std::isfinite(p.contrast) || !std::isfinite(p.saturation)) {
        qWarning() << "[wave64] G5 fail: non-finite CameraRawParams";
        return false;
    }
    if (p.iso != 100 || p.baseIso != 12800 || p.decodeGamma != cameraraw::RawGammaSpace::Rec709
        || p.colorSpace != cameraraw::RawColorSpace::Rec709) {
        qWarning() << "[wave64] G5 fail: iso/enum bounds failed";
        return false;
    }

    QImage img(16, 16, QImage::Format_RGBA8888);
    img.fill(QColor(120, 140, 160, 255));
    const QImage out = cameraraw::developFrame(img, p);
    if (out.isNull() || out.size() != img.size()) {
        qWarning() << "[wave64] G5 fail: developFrame returned null";
        return false;
    }

    qInfo() << "[wave64] G5 PASS: CameraRawParams NaN/Inf/enum hardening";
    return true;
}

bool gate6ExternalPluginChainHardening()
{
    const double qnan = std::numeric_limits<double>::quiet_NaN();
    const double pinf = std::numeric_limits<double>::infinity();

    QJsonObject slotObj;
    slotObj[QStringLiteral("pluginName")] = QStringLiteral("TestOFX");
    slotObj[QStringLiteral("pluginId")] = QStringLiteral("vst.test");
    QJsonArray hugeParams;
    hugeParams.append(qnan);
    hugeParams.append(pinf);
    for (int i = 0; i < 400; ++i)
        hugeParams.append(0.5);
    slotObj[QStringLiteral("params")] = hugeParams;

    QJsonArray manySlots;
    for (int i = 0; i < 100; ++i)
        manySlots.append(slotObj);

    QJsonObject ofxClips;
    ofxClips[QStringLiteral("")] = manySlots;
    ofxClips[QStringLiteral("clipA")] = manySlots;

    QJsonObject vstTracks;
    vstTracks[QStringLiteral("-1")] = manySlots;
    vstTracks[QStringLiteral("99999")] = manySlots;
    vstTracks[QStringLiteral("0")] = manySlots;

    QJsonObject root;
    root[QStringLiteral("ofxClips")] = ofxClips;
    root[QStringLiteral("vst3Tracks")] = vstTracks;

    const extplugin::ExternalPluginProjectState st = extplugin::ExternalPluginProjectState::fromJson(root);
    if (st.ofxClipChains.contains(QStringLiteral("")) || !st.ofxClipChains.contains(QStringLiteral("clipA"))) {
        qWarning() << "[wave64] G6 fail: empty clipKey not filtered";
        return false;
    }
    if (st.ofxClipChains[QStringLiteral("clipA")].size() != 64) {
        qWarning() << "[wave64] G6 fail: OFX slot cap failed, got"
                   << st.ofxClipChains[QStringLiteral("clipA")].size();
        return false;
    }
    const auto &firstOfx = st.ofxClipChains[QStringLiteral("clipA")].first();
    if (firstOfx.params.size() != 256 || firstOfx.params[0] != 0.0 || firstOfx.params[1] != 0.0) {
        qWarning() << "[wave64] G6 fail: OFX params cap or NaN sanitization failed";
        return false;
    }
    if (st.vst3TrackChains.contains(-1) || st.vst3TrackChains.contains(99999)
        || st.vst3TrackChains[0].size() != 64) {
        qWarning() << "[wave64] G6 fail: VST3 track index or slot cap failed";
        return false;
    }

    qInfo() << "[wave64] G6 PASS: ExternalPluginProjectState NaN/DoS cap hardening";
    return true;
}

bool gate7HardwareControllerHardening()
{
    const double qnan = std::numeric_limits<double>::quiet_NaN();
    const double pinf = std::numeric_limits<double>::infinity();

    QJsonArray bindings;
    for (int i = 0; i < 1200; ++i) {
        QJsonObject b;
        b[QStringLiteral("protocol")] = QStringLiteral("MidiCC");
        b[QStringLiteral("channel")] = (i == 0) ? -50 : 9999;
        b[QStringLiteral("code")] = (i == 0) ? -1 : 999999;
        b[QStringLiteral("actionId")] = QStringLiteral("transport.jog");
        b[QStringLiteral("sensitivity")] = (i == 0) ? qnan : ((i == 1) ? pinf : 50000.0);
        bindings.append(b);
    }
    QJsonObject profObj;
    profObj[QStringLiteral("name")] = QStringLiteral("FuzzProfile");
    profObj[QStringLiteral("bindings")] = bindings;

    const hwctrl::ControllerProfile p = hwctrl::ControllerProfile::fromJson(profObj);
    if (p.bindings.size() != 1024) {
        qWarning() << "[wave64] G7 fail: binding cap failed, got" << p.bindings.size();
        return false;
    }
    if (p.bindings[0].channel != 0 || p.bindings[0].code != 0 || p.bindings[0].sensitivity != 1.0) {
        qWarning() << "[wave64] G7 fail: binding[0] clamp/NaN fallback failed";
        return false;
    }
    if (p.bindings[1].channel != 255 || p.bindings[1].code != 65535 || p.bindings[1].sensitivity != 1.0) {
        qWarning() << "[wave64] G7 fail: binding[1] Inf fallback failed";
        return false;
    }
    if (p.bindings[2].sensitivity != 1000.0) {
        qWarning() << "[wave64] G7 fail: binding[2] sensitivity upper clamp failed";
        return false;
    }

    hwctrl::HardwareControllerRouter router;
    router.setProfile(p);
    hwctrl::ControllerEvent nanEv;
    nanEv.protocol = hwctrl::ControllerProtocol::MidiCC;
    nanEv.channel = 0;
    nanEv.code = 0;
    nanEv.value = qnan;
    if (router.dispatchEvent(nanEv)) {
        qWarning() << "[wave64] G7 fail: NaN controller event was dispatched";
        return false;
    }

    qInfo() << "[wave64] G7 PASS: HardwareController NaN/range/binding-cap hardening";
    return true;
}

bool gate8BayerDngMaliciousTiffCorpus(const QString &tmpDir)
{
    auto appendU16 = [](QByteArray &b, uint16_t v) {
        b.append(static_cast<char>(v & 0xFF));
        b.append(static_cast<char>((v >> 8) & 0xFF));
    };
    auto appendU32 = [](QByteArray &b, uint32_t v) {
        b.append(static_cast<char>(v & 0xFF));
        b.append(static_cast<char>((v >> 8) & 0xFF));
        b.append(static_cast<char>((v >> 16) & 0xFF));
        b.append(static_cast<char>((v >> 24) & 0xFF));
    };

    // 1. Cyclic IFD offset pointing back to offset 8
    QByteArray cyclic;
    cyclic.append("II", 2);
    appendU16(cyclic, 42);
    appendU32(cyclic, 8);
    appendU16(cyclic, 0); // 0 entries
    appendU32(cyclic, 8); // next IFD = self (cycle!)

    // 2. Huge width/height (0x7FFFFFFF)
    QByteArray hugeDim;
    hugeDim.append("II", 2);
    appendU16(hugeDim, 42);
    appendU32(hugeDim, 8);
    appendU16(hugeDim, 2); // 2 entries
    // Tag 256 (ImageWidth) = 0x7FFFFFFF
    appendU16(hugeDim, 256); appendU16(hugeDim, 4); appendU32(hugeDim, 1); appendU32(hugeDim, 0x7FFFFFFFu);
    // Tag 257 (ImageLength) = 0x7FFFFFFF
    appendU16(hugeDim, 257); appendU16(hugeDim, 4); appendU32(hugeDim, 1); appendU32(hugeDim, 0x7FFFFFFFu);
    appendU32(hugeDim, 0);

    QList<QByteArray> corpus = { QByteArray(), QByteArray("II\x2a\x00"), cyclic, hugeDim };

    // Add 32 deterministic random-byte blobs prefixed with valid TIFF magic
    std::mt19937 rng(642026);
    for (int i = 0; i < 32; ++i) {
        QByteArray blob("II", 2);
        appendU16(blob, 42);
        const int len = 16 + static_cast<int>(rng() % 240);
        for (int k = 0; k < len; ++k)
            blob.append(static_cast<char>(rng() & 0xFF));
        corpus.append(blob);
    }

    for (int i = 0; i < corpus.size(); ++i) {
        const QString p = tmpDir + QStringLiteral("/mal_%1.dng").arg(i);
        if (!writeBytes(p, corpus[i]))
            return false;
        QString err;
        const QImage out = bayerdng::decodeDngFile16(p, &err);
        if (!out.isNull()) {
            qWarning() << "[wave64] G8 fail: malicious DNG #" << i << "decoded non-null";
            return false;
        }
    }

    qInfo() << "[wave64] G8 PASS: BayerDngDecoder malicious TIFF/DNG corpus (" << corpus.size()
            << "cases, 0 crashes)";
    return true;
}

} // namespace

int runWave64ParserFuzzHardeningSelftest()
{
    qInfo() << "=== Wave 64 Parser Boundary & Fuzz Hardening Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave64] Failed to create QTemporaryDir";
        return 1;
    }

    const bool g1 = gate1CubeLutHardening(tmpDir.path());
    const bool g2 = gate2SubtitleHardening(tmpDir.path());
    const bool g3 = gate3ProjectFileFuzz(tmpDir.path());
    const bool g4 = gate4SurroundNanHardening();
    const bool g5 = gate5CameraRawNanHardening();
    const bool g6 = gate6ExternalPluginChainHardening();
    const bool g7 = gate7HardwareControllerHardening();
    const bool g8 = gate8BayerDngMaliciousTiffCorpus(tmpDir.path());

    const int passed = (g1 ? 1 : 0) + (g2 ? 1 : 0) + (g3 ? 1 : 0) + (g4 ? 1 : 0)
                     + (g5 ? 1 : 0) + (g6 ? 1 : 0) + (g7 ? 1 : 0) + (g8 ? 1 : 0);
    qInfo() << "=== Wave 64 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
