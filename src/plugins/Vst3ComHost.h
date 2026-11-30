#pragma once

#include <QDialog>
#include <QLibrary>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>
#include <cstring>
#include <memory>

namespace vst3com {

// ============================================================================
// Minimal Binary-Compatible VST3 COM ABI Definitions (clean-room)
// ============================================================================

#if defined(_WIN32)
#define VST3_COM_API __stdcall
#else
#define VST3_COM_API
#endif

using tresult = int32_t;
using uint32  = uint32_t;
using int32   = int32_t;
using TUID    = char[16];

constexpr tresult kResultOk       = 0;
constexpr tresult kResultTrue     = 0;
constexpr tresult kResultFalse    = 1;
constexpr tresult kNoInterface    = static_cast<tresult>(0x80004002u);
constexpr tresult kInvalidArg     = static_cast<tresult>(0x80070057u);
constexpr tresult kNotImplemented = static_cast<tresult>(0x80004001u);

constexpr const char *kPlatformTypeHWND = "HWND";
constexpr const char *kViewTypeEditor   = "editor";

inline bool uidEqual(const TUID a, const TUID b)
{
    return std::memcmp(a, b, 16) == 0;
}

// Well-known VST3 interface IDs (16-byte TUIDs)
constexpr TUID kIUnknownIID       = {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46};
constexpr TUID kIPluginFactoryIID = {0x7A,0x4D,0x81,0x1C,0x52,0x11,0x4A,0x1F,0xAE,0xD9,0xD2,0xEE,0x0B,0x43,0xBF,0x9F};
constexpr TUID kIComponentIID     = {0xE8,0x31,0xFF,0x31,0xF2,0xD5,0x43,0x01,0x92,0x8E,0xBB,0xEE,0x25,0x69,0x78,0x02};
constexpr TUID kIAudioProcessorIID= {0x42,0x04,0x3F,0x99,0xB7,0xDA,0x45,0x3C,0xA5,0x69,0xE7,0x9D,0x9A,0xAE,0xC3,0x3D};
constexpr TUID kIEditControllerIID= {0xDC,0xD7,0xBB,0xE3,0x77,0x42,0x44,0x8D,0xA8,0x74,0xAA,0xCC,0x97,0x9C,0x75,0x9E};
constexpr TUID kIPlugViewIID      = {0x5B,0xC3,0x25,0x07,0xD0,0x60,0x49,0xEA,0xA6,0x15,0x1B,0x52,0x2B,0x75,0x5B,0x29};

struct FUnknown {
    virtual tresult VST3_COM_API queryInterface(const TUID iid, void **obj) = 0;
    virtual uint32  VST3_COM_API addRef() = 0;
    virtual uint32  VST3_COM_API release() = 0;
    virtual ~FUnknown() = default;
};

struct PFactoryInfo {
    char vendor[64] = {};
    char url[256]   = {};
    char email[128] = {};
    int32 flags     = 0;
};

struct PClassInfo {
    TUID cid = {};
    int32 cardinality = 0;
    char category[32] = {};
    char name[64]     = {};
};

struct IPluginFactory : public FUnknown {
    virtual tresult VST3_COM_API getFactoryInfo(PFactoryInfo *info) = 0;
    virtual int32   VST3_COM_API countClasses() = 0;
    virtual tresult VST3_COM_API getClassInfo(int32 index, PClassInfo *info) = 0;
    virtual tresult VST3_COM_API createInstance(const char *cid, const char *iid, void **obj) = 0;
};

using GetPluginFactoryFn = IPluginFactory *(VST3_COM_API *)();

struct IPluginBase : public FUnknown {
    virtual tresult VST3_COM_API initialize(FUnknown *context) = 0;
    virtual tresult VST3_COM_API terminate() = 0;
};

struct IComponent : public IPluginBase {
    virtual tresult VST3_COM_API getControllerClassId(TUID classId) = 0;
    virtual tresult VST3_COM_API setActive(bool state) = 0;
};

struct ProcessSetup {
    int32 processMode = 0;        // 0 = realtime
    int32 symbolicSampleSize = 0; // 0 = 32-bit float
    int32 maxSamplesPerBlock = 512;
    double sampleRate = 48000.0;
};

struct AudioBusBuffers {
    int32 numChannels = 2;
    uint64_t silenceFlags = 0;
    float **channelBuffers32 = nullptr;
};

struct ProcessData {
    int32 numSamples = 0;
    int32 numInputs  = 1;
    int32 numOutputs = 1;
    AudioBusBuffers *inputs  = nullptr;
    AudioBusBuffers *outputs = nullptr;
};

struct IAudioProcessor : public FUnknown {
    virtual tresult VST3_COM_API setupProcessing(ProcessSetup &setup) = 0;
    virtual tresult VST3_COM_API setProcessing(bool state) = 0;
    virtual tresult VST3_COM_API process(ProcessData &data) = 0;
};

struct ViewRect {
    int32 left   = 0;
    int32 top    = 0;
    int32 right  = 400;
    int32 bottom = 300;
    int32 width() const  { return right - left; }
    int32 height() const { return bottom - top; }
};

struct IPlugView : public FUnknown {
    virtual tresult VST3_COM_API isPlatformTypeSupported(const char *type) = 0;
    virtual tresult VST3_COM_API attached(void *parent, const char *type) = 0;
    virtual tresult VST3_COM_API removed() = 0;
    virtual tresult VST3_COM_API getSize(ViewRect *size) = 0;
    virtual tresult VST3_COM_API onSize(ViewRect *newSize) = 0;
};

struct IEditController : public IPluginBase {
    virtual int32   VST3_COM_API getParameterCount() = 0;
    virtual double  VST3_COM_API getParamNormalized(uint32 id) = 0;
    virtual tresult VST3_COM_API setParamNormalized(uint32 id, double value) = 0;
    virtual IPlugView *VST3_COM_API createView(const char *name) = 0;
};

// ============================================================================
// Host Wrapper & HWND Embedded Editor Dialog
// ============================================================================

struct Vst3ClassSummary {
    int index = -1;
    QString name;
    QString category;
    QByteArray cid;
};

// Discovers installed system VST3 binaries (resolving VST3 3.6+ bundle directories).
QStringList discoverSystemVst3Bundles();

// Resolves a VST3 3.6+ bundle directory (`Foo.vst3/Contents/x86_64-win/*.vst3`) to its binary path.
QString resolveVst3BinaryPath(const QString &bundleOrBinaryPath);

struct Vst3ModuleProbeResult {
    bool validBinary = false;
    bool isPe64 = false;
    bool hasModuleInfoJson = false;
    QString resolvedBinaryPath;
    QString moduleName;
    QString vendor;
    int declaredClassCount = 0;
    QString error;
};

// Safe zero-execution probe: verifies PE64 header and parses optional VST3 3.7.5+
// `Contents/Resources/moduleinfo.json` without calling LoadLibrary/InitDll (avoids DRM hangs).
Vst3ModuleProbeResult probeVst3BinarySafe(const QString &bundleOrBinaryPath);

class Vst3ComPluginHost
{
public:
    Vst3ComPluginHost() = default;
    ~Vst3ComPluginHost();

    Vst3ComPluginHost(const Vst3ComPluginHost &) = delete;
    Vst3ComPluginHost &operator=(const Vst3ComPluginHost &) = delete;

    // Loads a real `.vst3` module via QLibrary and calls GetPluginFactory.
    bool loadModule(const QString &binaryPath, int classIndex = 0, QString *errorOut = nullptr);

    // Loads from an existing COM IPluginFactory (in-process or external).
    bool loadFromFactory(IPluginFactory *factory, int classIndex = 0, QString *errorOut = nullptr);

    void unload();

    bool isLoaded() const { return m_component != nullptr && m_processor != nullptr; }
    QString pluginName() const { return m_pluginName; }
    QString vendorName() const { return m_vendorName; }
    QVector<Vst3ClassSummary> classes() const { return m_classes; }

    bool setupAndActivate(double sampleRate = 48000.0, int maxBlockSize = 1024);
    void deactivate();
    bool isActive() const { return m_active; }

    void setBypassed(bool bypass) { m_bypassed = bypass; }
    bool isBypassed() const { return m_bypassed; }

    // Processes stereo float32 audio in-place. Strict no-op when bypassed or inactive.
    bool processStereo(float *left, float *right, int numFrames);

    // Parameter control via IEditController
    int parameterCount() const;
    double getParamNormalized(uint32 paramId) const;
    bool setParamNormalized(uint32 paramId, double value);

    // Creates an IPlugView ("editor") if supported by the plugin's IEditController.
    IPlugView *createEditorView() const;

private:
    std::shared_ptr<QLibrary> m_library;
    IPluginFactory *m_factory = nullptr;
    IComponent *m_component = nullptr;
    IAudioProcessor *m_processor = nullptr;
    IEditController *m_controller = nullptr;
    bool m_controllerIsSeparate = false;
    bool m_active = false;
    bool m_bypassed = false;
    QString m_pluginName;
    QString m_vendorName;
    QVector<Vst3ClassSummary> m_classes;
};

// Hosts a VST3 plugin's native IPlugView inside a QDialog HWND container.
class Vst3EditorDialog : public QDialog
{
    Q_OBJECT

public:
    explicit Vst3EditorDialog(Vst3ComPluginHost *host, QWidget *parent = nullptr);
    ~Vst3EditorDialog() override;

    bool attachView(QString *errorOut = nullptr);
    void detachView();
    bool isViewAttached() const { return m_attached; }
    QSize embeddedViewSize() const { return m_viewSize; }

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    Vst3ComPluginHost *m_host = nullptr;
    QWidget *m_container = nullptr;
    IPlugView *m_view = nullptr;
    bool m_attached = false;
    QSize m_viewSize;
};

} // namespace vst3com
