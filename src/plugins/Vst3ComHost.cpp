#include "Vst3ComHost.h"

#include <QCloseEvent>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVBoxLayout>

namespace vst3com {

QString resolveVst3BinaryPath(const QString &bundleOrBinaryPath)
{
    if (bundleOrBinaryPath.isEmpty())
        return {};
    if (QFileInfo(bundleOrBinaryPath).isDir()) {
        const QString winBinDir = bundleOrBinaryPath + QStringLiteral("/Contents/x86_64-win");
        QDir d(winBinDir);
        const QStringList bins = d.entryList(QStringList{QStringLiteral("*.vst3")}, QDir::Files);
        if (!bins.isEmpty())
            return d.filePath(bins.first());
    }
    return bundleOrBinaryPath;
}

Vst3ModuleProbeResult probeVst3BinarySafe(const QString &bundleOrBinaryPath)
{
    Vst3ModuleProbeResult res;
    res.resolvedBinaryPath = resolveVst3BinaryPath(bundleOrBinaryPath);
    if (res.resolvedBinaryPath.isEmpty() || !QFileInfo(res.resolvedBinaryPath).isFile()) {
        res.error = QStringLiteral("VST3 binary not found: %1").arg(bundleOrBinaryPath);
        return res;
    }

    // Check optional VST3 3.7.5+ Contents/Resources/moduleinfo.json
    QFileInfo binFi(res.resolvedBinaryPath);
    res.moduleName = binFi.completeBaseName();
    QDir parentDir = binFi.dir();
    if (parentDir.dirName().compare(QStringLiteral("x86_64-win"), Qt::CaseInsensitive) == 0) {
        parentDir.cdUp(); // Contents
        const QString modInfoPath = parentDir.filePath(QStringLiteral("Resources/moduleinfo.json"));
        QFile mf(modInfoPath);
        if (mf.open(QIODevice::ReadOnly)) {
            const QJsonDocument doc = QJsonDocument::fromJson(mf.readAll());
            if (doc.isObject()) {
                const QJsonObject root = doc.object();
                res.hasModuleInfoJson = true;
                if (root.contains(QStringLiteral("Name")))
                    res.moduleName = root.value(QStringLiteral("Name")).toString(res.moduleName);
                const QJsonObject fInfo = root.value(QStringLiteral("Factory Info")).toObject();
                res.vendor = fInfo.value(QStringLiteral("Vendor")).toString();
                res.declaredClassCount = root.value(QStringLiteral("Classes")).toArray().size();
            }
        }
    }

    // Read-only PE/COFF header check (MZ + PE\0\0 + AMD64 0x8664) — never executes plugin code.
    QFile f(res.resolvedBinaryPath);
    if (!f.open(QIODevice::ReadOnly)) {
        res.error = QStringLiteral("Cannot open VST3 binary: %1").arg(f.errorString());
        return res;
    }
    const QByteArray dosHdr = f.read(64);
    if (dosHdr.size() < 64 || dosHdr[0] != 'M' || dosHdr[1] != 'Z') {
        res.error = QStringLiteral("Not a valid PE binary (missing MZ header)");
        return res;
    }
    uint32_t peOffset = 0;
    std::memcpy(&peOffset, dosHdr.constData() + 60, sizeof(peOffset));
    if (peOffset > 16 * 1024 * 1024 || !f.seek(peOffset)) {
        res.error = QStringLiteral("Invalid PE header offset");
        return res;
    }
    const QByteArray peHdr = f.read(6);
    if (peHdr.size() < 6 || peHdr[0] != 'P' || peHdr[1] != 'E' || peHdr[2] != '\0' || peHdr[3] != '\0') {
        res.error = QStringLiteral("Missing PE signature");
        return res;
    }
    uint16_t machine = 0;
    std::memcpy(&machine, peHdr.constData() + 4, sizeof(machine));
    res.isPe64 = (machine == 0x8664u);
    res.validBinary = true;
    return res;
}

QStringList discoverSystemVst3Bundles()
{
    QStringList found;
    QStringList searchDirs;
#ifdef Q_OS_WIN
    searchDirs << QStringLiteral("C:/Program Files/Common Files/VST3");
    const QString localApp = qEnvironmentVariable("LOCALAPPDATA");
    if (!localApp.isEmpty())
        searchDirs << (localApp + QStringLiteral("/Programs/Common/VST3"));
#else
    searchDirs << QStringLiteral("/usr/lib/vst3") << QStringLiteral("/usr/local/lib/vst3");
#endif
    for (const QString &dir : searchDirs) {
        if (!QDir(dir).exists())
            continue;
        QDirIterator it(dir, QStringList{QStringLiteral("*.vst3")},
                        QDir::Files | QDir::NoDotAndDotDot,
                        QDirIterator::Subdirectories);
        while (it.hasNext())
            found.append(it.next());
    }
    return found;
}

Vst3ComPluginHost::~Vst3ComPluginHost()
{
    unload();
}

bool Vst3ComPluginHost::loadModule(const QString &binaryPath, int classIndex, QString *errorOut)
{
    unload();
    if (binaryPath.isEmpty() || !QFileInfo::exists(binaryPath)) {
        if (errorOut) *errorOut = QStringLiteral("VST3 module does not exist: %1").arg(binaryPath);
        return false;
    }

    const QString resolvedPath = resolveVst3BinaryPath(binaryPath);

    auto lib = std::make_shared<QLibrary>(resolvedPath);
    if (!lib->load()) {
        if (errorOut) *errorOut = lib->errorString();
        return false;
    }

    // Call optional Steinberg VST3 InitDll() entry point if exported
    using InitDllFn = bool (*)();
    if (auto initDll = reinterpret_cast<InitDllFn>(lib->resolve("InitDll")))
        initDll();

    auto getFactory = reinterpret_cast<GetPluginFactoryFn>(lib->resolve("GetPluginFactory"));
    if (!getFactory) {
        if (errorOut) *errorOut = QStringLiteral("Missing GetPluginFactory export in VST3 module");
        return false;
    }

    IPluginFactory *factory = getFactory();
    if (!factory) {
        if (errorOut) *errorOut = QStringLiteral("GetPluginFactory returned nullptr");
        return false;
    }

    m_library = lib;
    if (!loadFromFactory(factory, classIndex, errorOut)) {
        factory->release();
        m_library.reset();
        return false;
    }
    factory->release(); // loadFromFactory addRefs it
    return true;
}

bool Vst3ComPluginHost::loadFromFactory(IPluginFactory *factory, int classIndex, QString *errorOut)
{
    unload();
    if (!factory) {
        if (errorOut) *errorOut = QStringLiteral("Null IPluginFactory");
        return false;
    }

    m_factory = factory;
    m_factory->addRef();

    PFactoryInfo fInfo{};
    if (m_factory->getFactoryInfo(&fInfo) == kResultOk)
        m_vendorName = QString::fromUtf8(fInfo.vendor);

    const int32 count = m_factory->countClasses();
    m_classes.clear();
    for (int32 i = 0; i < count; ++i) {
        PClassInfo cInfo{};
        if (m_factory->getClassInfo(i, &cInfo) == kResultOk) {
            Vst3ClassSummary sum;
            sum.index = i;
            sum.name = QString::fromUtf8(cInfo.name);
            sum.category = QString::fromUtf8(cInfo.category);
            sum.cid = QByteArray(cInfo.cid, 16);
            m_classes.append(sum);
        }
    }

    if (classIndex < 0 || classIndex >= m_classes.size()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid VST3 classIndex %1 (count=%2)").arg(classIndex).arg(m_classes.size());
        unload();
        return false;
    }

    const auto &chosen = m_classes.at(classIndex);
    void *compRaw = nullptr;
    if (m_factory->createInstance(chosen.cid.constData(), kIComponentIID, &compRaw) != kResultOk || !compRaw) {
        if (errorOut) *errorOut = QStringLiteral("IPluginFactory::createInstance(IComponent) failed");
        unload();
        return false;
    }
    m_component = static_cast<IComponent *>(compRaw);
    m_pluginName = chosen.name;

    if (m_component->initialize(nullptr) != kResultOk) {
        if (errorOut) *errorOut = QStringLiteral("IComponent::initialize failed");
        unload();
        return false;
    }

    void *procRaw = nullptr;
    if (m_component->queryInterface(kIAudioProcessorIID, &procRaw) != kResultOk || !procRaw) {
        if (errorOut) *errorOut = QStringLiteral("IComponent does not expose IAudioProcessor");
        unload();
        return false;
    }
    m_processor = static_cast<IAudioProcessor *>(procRaw);

    // Single-component controller query first; fall back to separate controller class ID.
    void *ctrlRaw = nullptr;
    if (m_component->queryInterface(kIEditControllerIID, &ctrlRaw) == kResultOk && ctrlRaw) {
        m_controller = static_cast<IEditController *>(ctrlRaw);
        m_controllerIsSeparate = false;
    } else {
        TUID ctrlCid{};
        if (m_component->getControllerClassId(ctrlCid) == kResultOk) {
            if (m_factory->createInstance(ctrlCid, kIEditControllerIID, &ctrlRaw) == kResultOk && ctrlRaw) {
                m_controller = static_cast<IEditController *>(ctrlRaw);
                m_controller->initialize(nullptr);
                m_controllerIsSeparate = true;
            }
        }
    }

    return true;
}

void Vst3ComPluginHost::unload()
{
    deactivate();
    if (m_controller) {
        if (m_controllerIsSeparate)
            m_controller->terminate();
        m_controller->release();
        m_controller = nullptr;
        m_controllerIsSeparate = false;
    }
    if (m_processor) {
        m_processor->release();
        m_processor = nullptr;
    }
    if (m_component) {
        m_component->terminate();
        m_component->release();
        m_component = nullptr;
    }
    if (m_factory) {
        m_factory->release();
        m_factory = nullptr;
    }
    m_library.reset();
    m_classes.clear();
    m_pluginName.clear();
    m_vendorName.clear();
}

bool Vst3ComPluginHost::setupAndActivate(double sampleRate, int maxBlockSize)
{
    if (!isLoaded())
        return false;
    ProcessSetup setup{};
    setup.processMode = 0;
    setup.symbolicSampleSize = 0;
    setup.maxSamplesPerBlock = maxBlockSize;
    setup.sampleRate = sampleRate;
    if (m_processor->setupProcessing(setup) != kResultOk)
        return false;
    if (m_component->setActive(true) != kResultOk)
        return false;
    if (m_processor->setProcessing(true) != kResultOk) {
        m_component->setActive(false);
        return false;
    }
    m_active = true;
    return true;
}

void Vst3ComPluginHost::deactivate()
{
    if (!m_active)
        return;
    if (m_processor)
        m_processor->setProcessing(false);
    if (m_component)
        m_component->setActive(false);
    m_active = false;
}

bool Vst3ComPluginHost::processStereo(float *left, float *right, int numFrames)
{
    if (!left || !right || numFrames <= 0)
        return false;
    if (m_bypassed || !m_active || !m_processor)
        return true; // strict bypass no-op

    float *channels[2] = {left, right};
    AudioBusBuffers inBus{};
    inBus.numChannels = 2;
    inBus.channelBuffers32 = channels;

    AudioBusBuffers outBus{};
    outBus.numChannels = 2;
    outBus.channelBuffers32 = channels;

    ProcessData data{};
    data.numSamples = numFrames;
    data.numInputs = 1;
    data.numOutputs = 1;
    data.inputs = &inBus;
    data.outputs = &outBus;
    return m_processor->process(data) == kResultOk;
}

int Vst3ComPluginHost::parameterCount() const
{
    return m_controller ? static_cast<int>(m_controller->getParameterCount()) : 0;
}

double Vst3ComPluginHost::getParamNormalized(uint32 paramId) const
{
    return m_controller ? m_controller->getParamNormalized(paramId) : 0.0;
}

bool Vst3ComPluginHost::setParamNormalized(uint32 paramId, double value)
{
    if (!m_controller)
        return false;
    return m_controller->setParamNormalized(paramId, value) == kResultOk;
}

IPlugView *Vst3ComPluginHost::createEditorView() const
{
    if (!m_controller)
        return nullptr;
    return m_controller->createView(kViewTypeEditor);
}

// ============================================================================
// Vst3EditorDialog (HWND native container embedding)
// ============================================================================

Vst3EditorDialog::Vst3EditorDialog(Vst3ComPluginHost *host, QWidget *parent)
    : QDialog(parent)
    , m_host(host)
{
    setWindowTitle(host && !host->pluginName().isEmpty()
                       ? QStringLiteral("VST3 Editor — %1").arg(host->pluginName())
                       : QStringLiteral("VST3 Plugin Editor"));
    setObjectName(QStringLiteral("Vst3EditorDialog"));

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    m_container = new QWidget(this);
    m_container->setObjectName(QStringLiteral("vst3_hwnd_container"));
    m_container->setAttribute(Qt::WA_NativeWindow, true);
    layout->addWidget(m_container);
}

Vst3EditorDialog::~Vst3EditorDialog()
{
    detachView();
}

bool Vst3EditorDialog::attachView(QString *errorOut)
{
    detachView();
    if (!m_host || !m_container) {
        if (errorOut) *errorOut = QStringLiteral("No VST3 host or container");
        return false;
    }
    m_view = m_host->createEditorView();
    if (!m_view) {
        if (errorOut) *errorOut = QStringLiteral("Plugin does not provide an IPlugView editor");
        return false;
    }
    if (m_view->isPlatformTypeSupported(kPlatformTypeHWND) != kResultTrue) {
        m_view->release();
        m_view = nullptr;
        if (errorOut) *errorOut = QStringLiteral("IPlugView does not support HWND embedding");
        return false;
    }

    ViewRect rect{};
    if (m_view->getSize(&rect) == kResultOk && rect.width() > 0 && rect.height() > 0) {
        m_viewSize = QSize(rect.width(), rect.height());
        m_container->setFixedSize(m_viewSize);
        resize(m_viewSize);
    }

    void *nativeHwnd = reinterpret_cast<void *>(static_cast<uintptr_t>(m_container->winId()));
    if (m_view->attached(nativeHwnd, kPlatformTypeHWND) != kResultOk) {
        m_view->release();
        m_view = nullptr;
        if (errorOut) *errorOut = QStringLiteral("IPlugView::attached(HWND) failed");
        return false;
    }

    m_attached = true;
    return true;
}

void Vst3EditorDialog::detachView()
{
    if (m_view) {
        if (m_attached)
            m_view->removed();
        m_view->release();
        m_view = nullptr;
    }
    m_attached = false;
}

void Vst3EditorDialog::closeEvent(QCloseEvent *event)
{
    detachView();
    QDialog::closeEvent(event);
}

} // namespace vst3com
