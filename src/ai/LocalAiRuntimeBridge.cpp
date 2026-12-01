#include "LocalAiRuntimeBridge.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace localai {

QJsonObject LocalAiEnvironment::toJson() const
{
    QJsonArray onnxArr;
    for (const QString &m : discoveredOnnxModels)
        onnxArr.append(m);
    return QJsonObject{
        {QStringLiteral("whisperCliAvailable"), whisperCliAvailable},
        {QStringLiteral("whisperCliPath"), whisperCliPath},
        {QStringLiteral("whisperModelAvailable"), whisperModelAvailable},
        {QStringLiteral("whisperModelPath"), whisperModelPath},
        {QStringLiteral("onnxRuntimeAvailable"), onnxRuntimeAvailable},
        {QStringLiteral("onnxRuntimeDllPath"), onnxRuntimeDllPath},
        {QStringLiteral("discoveredOnnxModels"), onnxArr},
        {QStringLiteral("voiceIsolationBackend"), voiceIsolationBackend},
        {QStringLiteral("transcriptionBackend"), transcriptionBackend}
    };
}

LocalAiEnvironment probeLocalAiEnvironment(const QString &modelsSearchDir)
{
    LocalAiEnvironment env;

    // 1. Whisper CLI discovery
    const QString envCli = qEnvironmentVariable("VEDITOR_WHISPER_CLI").trimmed();
    if (!envCli.isEmpty() && QFileInfo(envCli).isFile()) {
        env.whisperCliAvailable = true;
        env.whisperCliPath = envCli;
    } else {
        for (const QString &name : {QStringLiteral("whisper-cli"), QStringLiteral("whisper")}) {
            const QString found = QStandardPaths::findExecutable(name);
            if (!found.isEmpty()) {
                env.whisperCliAvailable = true;
                env.whisperCliPath = found;
                break;
            }
        }
    }

    // 2. Models directory candidates
    QStringList modelDirs;
    if (!modelsSearchDir.isEmpty())
        modelDirs << modelsSearchDir;
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty())
        modelDirs << (appDir + QStringLiteral("/models"));
    modelDirs << QDir::current().filePath(QStringLiteral("models"));

    // Whisper GGML model discovery
    const QString envModel = qEnvironmentVariable("VEDITOR_WHISPER_MODEL").trimmed();
    if (!envModel.isEmpty() && QFileInfo(envModel).isFile()) {
        env.whisperModelAvailable = true;
        env.whisperModelPath = envModel;
    } else {
        for (const QString &d : modelDirs) {
            QDir dir(d);
            if (!dir.exists()) continue;
            const QStringList bins = dir.entryList({QStringLiteral("ggml-*.bin")}, QDir::Files);
            if (!bins.isEmpty()) {
                env.whisperModelAvailable = true;
                env.whisperModelPath = dir.filePath(bins.first());
                break;
            }
        }
    }

    // 3. ONNX Runtime DLL discovery
    QStringList ortCandidates;
    const QString envOrt = qEnvironmentVariable("VEDITOR_ONNXRUNTIME_DLL").trimmed();
    if (!envOrt.isEmpty())
        ortCandidates << envOrt;
    if (!appDir.isEmpty())
        ortCandidates << (appDir + QStringLiteral("/onnxruntime.dll"));
    ortCandidates << QStringLiteral("C:/vcpkg/installed/x64-windows/bin/onnxruntime.dll")
                  << QStringLiteral("C:/Windows/System32/onnxruntime.dll");
    for (const QString &p : ortCandidates) {
        if (QFileInfo(p).isFile()) {
            env.onnxRuntimeAvailable = true;
            env.onnxRuntimeDllPath = p;
            break;
        }
    }

    // 4. ONNX models scan
    for (const QString &d : modelDirs) {
        QDir dir(d);
        if (!dir.exists()) continue;
        for (const QString &f : dir.entryList({QStringLiteral("*.onnx")}, QDir::Files)) {
            const QString full = dir.filePath(f);
            if (!env.discoveredOnnxModels.contains(full))
                env.discoveredOnnxModels.append(full);
        }
    }

    env.transcriptionBackend = (env.whisperCliAvailable && env.whisperModelAvailable)
        ? QStringLiteral("whisper_cpp_local")
        : QStringLiteral("srt_import_only");

    env.voiceIsolationBackend = (env.onnxRuntimeAvailable && !env.discoveredOnnxModels.isEmpty())
        ? QStringLiteral("onnx_neural")
        : QStringLiteral("builtin_stft_wiener");

    return env;
}

WhisperTranscribeResult transcribeAudioWithWhisperCli(const QString &audioPath,
                                                      const QString &language,
                                                      int timeoutMs,
                                                      const QString &modelsSearchDir)
{
    WhisperTranscribeResult res;
    if (audioPath.isEmpty() || !QFileInfo(audioPath).isFile()) {
        res.error = QStringLiteral("Audio file does not exist: %1").arg(audioPath);
        return res;
    }

    const auto env = probeLocalAiEnvironment(modelsSearchDir);
    res.backend = env.transcriptionBackend;
    if (!env.whisperCliAvailable || !env.whisperModelAvailable) {
        res.error = QStringLiteral("Local whisper-cli or ggml model not configured (set VEDITOR_WHISPER_CLI & VEDITOR_WHISPER_MODEL)");
        return res;
    }

    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        res.error = QStringLiteral("Failed to create temporary output directory");
        return res;
    }
    const QString outPrefix = tmpDir.path() + QStringLiteral("/whisper_out");
    const QString outSrt = outPrefix + QStringLiteral(".srt");

    QElapsedTimer timer;
    timer.start();

    QProcess proc;
    QString program = env.whisperCliPath;
    QStringList args = {
        QStringLiteral("-m"), env.whisperModelPath,
        QStringLiteral("-f"), audioPath,
        QStringLiteral("-l"), language.isEmpty() ? QStringLiteral("auto") : language,
        QStringLiteral("-osrt"),
        QStringLiteral("-of"), outPrefix
    };

#ifdef Q_OS_WIN
    if (program.endsWith(QStringLiteral(".ps1"), Qt::CaseInsensitive)) {
        args.prepend(QDir::toNativeSeparators(program));
        args.prepend(QStringLiteral("-File"));
        args.prepend(QStringLiteral("Bypass"));
        args.prepend(QStringLiteral("-ExecutionPolicy"));
        args.prepend(QStringLiteral("-NoProfile"));
        program = QStringLiteral("powershell.exe");
    } else if (program.endsWith(QStringLiteral(".bat"), Qt::CaseInsensitive)
               || program.endsWith(QStringLiteral(".cmd"), Qt::CaseInsensitive)) {
        args.prepend(QDir::toNativeSeparators(program));
        args.prepend(QStringLiteral("/c"));
        program = QStringLiteral("cmd.exe");
    }
#endif

    proc.start(program, args);
    if (!proc.waitForStarted(3000)) {
        res.elapsedMs = static_cast<int>(timer.elapsed());
        res.error = QStringLiteral("Failed to launch whisper CLI: %1").arg(proc.errorString());
        return res;
    }

    if (!proc.waitForFinished(qMax(500, timeoutMs))) {
        proc.kill();
        proc.waitForFinished(1500);
        res.elapsedMs = static_cast<int>(timer.elapsed());
        res.error = QStringLiteral("Whisper CLI timed out after %1 ms").arg(timeoutMs);
        return res;
    }

    res.elapsedMs = static_cast<int>(timer.elapsed());
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        const QString stderrStr = QString::fromLocal8Bit(proc.readAllStandardError()).trimmed();
        res.error = QStringLiteral("Whisper CLI failed (exit=%1): %2").arg(proc.exitCode()).arg(stderrStr);
        return res;
    }

    QFile srtFile(outSrt);
    if (!srtFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        res.error = QStringLiteral("Whisper CLI did not produce expected SRT: %1").arg(outSrt);
        return res;
    }

    res.document = transcript::TranscriptDocument::importSrt(QString::fromUtf8(srtFile.readAll()));
    res.ok = !res.document.words.isEmpty();
    if (!res.ok)
        res.error = QStringLiteral("Whisper SRT contained 0 words");
    return res;
}

QString selectVoiceIsolationBackend(const QString &modelsSearchDir)
{
    return probeLocalAiEnvironment(modelsSearchDir).voiceIsolationBackend;
}

} // namespace localai
