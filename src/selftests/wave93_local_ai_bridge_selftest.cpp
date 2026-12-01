#include "../MainWindow.h"
#include "../ai/LocalAiRuntimeBridge.h"
#include "../mcp/McpEditorTools.h"
#include "../mcp/McpToolRegistry.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>

int runWave93LocalAiBridgeSelftest()
{
    qInfo() << "=== Wave 93 Local Whisper.cpp / ONNX Runtime AI Bridge Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave93] Failed to create QTemporaryDir";
        return 1;
    }

    auto clearEnv = []() {
        qunsetenv("VEDITOR_WHISPER_CLI");
        qunsetenv("VEDITOR_WHISPER_MODEL");
        qunsetenv("VEDITOR_ONNXRUNTIME_DLL");
    };
    clearEnv();

    int passed = 0;

    // G1: Clean environment gracefully falls back to builtin_stft_wiener & srt_import_only
    {
        const QString emptyModels = tmpDir.path() + QStringLiteral("/empty_models");
        QDir().mkpath(emptyModels);
        const auto env = localai::probeLocalAiEnvironment(emptyModels);
        if (env.voiceIsolationBackend == QStringLiteral("builtin_stft_wiener")
            && !env.whisperModelAvailable) {
            qInfo() << "[wave93] G1 PASS: clean env safely selects builtin_stft_wiener fallback";
            ++passed;
        } else {
            qWarning() << "[wave93] G1 fail: voiceBackend=" << env.voiceIsolationBackend;
        }
    }

    // G2: Discovering ONNX Runtime DLL + *.onnx model activates "onnx_neural" backend
    {
        const QString modelsDir = tmpDir.path() + QStringLiteral("/models_onnx");
        QDir().mkpath(modelsDir);
        const QString dummyDll = tmpDir.path() + QStringLiteral("/onnxruntime.dll");
        const QString dummyOnnx = modelsDir + QStringLiteral("/voice_isolate_v1.onnx");
        { QFile f(dummyDll); if (f.open(QIODevice::WriteOnly)) { f.write("MZ"); f.close(); } }
        { QFile f(dummyOnnx); if (f.open(QIODevice::WriteOnly)) { f.write("ONNX"); f.close(); } }
        qputenv("VEDITOR_ONNXRUNTIME_DLL", dummyDll.toUtf8());
        const auto env = localai::probeLocalAiEnvironment(modelsDir);
        clearEnv();
        if (env.onnxRuntimeAvailable
            && env.discoveredOnnxModels.size() == 1
            && env.voiceIsolationBackend == QStringLiteral("onnx_neural")) {
            qInfo() << "[wave93] G2 PASS: ONNX Runtime DLL + .onnx model activated onnx_neural backend";
            ++passed;
        } else {
            qWarning() << "[wave93] G2 fail: ort=" << env.onnxRuntimeAvailable << "backend=" << env.voiceIsolationBackend;
        }
    }

    // G3: Discovering whisper-cli + ggml-*.bin model activates "whisper_cpp_local" backend
    const QString ggmlModel = tmpDir.path() + QStringLiteral("/ggml-base.bin");
    { QFile f(ggmlModel); if (f.open(QIODevice::WriteOnly)) { f.write("GGML"); f.close(); } }
    const QString mockWhisper = tmpDir.path() + QStringLiteral("/mock_whisper.bat");
    {
        QFile f(mockWhisper);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&f);
            // Parse -of <prefix> from args and emit a valid SRT file!
            ts << "@echo off\r\n"
               << "setlocal enabledelayedexpansion\r\n"
               << "set OUT=\r\n"
               << ":loop\r\n"
               << "if \"%~1\"==\"\" goto done\r\n"
               << "if \"%~1\"==\"-of\" (set \"OUT=%~2\" & shift)\r\n"
               << "shift\r\n"
               << "goto loop\r\n"
               << ":done\r\n"
               << "> \"%OUT%.srt\" (\r\n"
               << "  echo 1\r\n"
               << "  echo 00:00:00,000 --^> 00:00:01,200\r\n"
               << "  echo Hello um Whisper\r\n"
               << ")\r\n"
               << "exit /b 0\r\n";
            f.close();
        }
    }
    {
        qputenv("VEDITOR_WHISPER_CLI", mockWhisper.toUtf8());
        qputenv("VEDITOR_WHISPER_MODEL", ggmlModel.toUtf8());
        const auto env = localai::probeLocalAiEnvironment();
        if (env.whisperCliAvailable && env.whisperModelAvailable
            && env.transcriptionBackend == QStringLiteral("whisper_cpp_local")) {
            qInfo() << "[wave93] G3 PASS: local whisper-cli + ggml model activated whisper_cpp_local";
            ++passed;
        } else {
            qWarning() << "[wave93] G3 fail: backend=" << env.transcriptionBackend;
        }
    }

    // G4: Real out-of-process whisper-cli execution -> SRT parse -> TranscriptDocument + filler removal
    const QString dummyWav = tmpDir.path() + QStringLiteral("/speech.wav");
    { QFile f(dummyWav); if (f.open(QIODevice::WriteOnly)) { f.write("RIFF....WAVE"); f.close(); } }
    {
        auto res = localai::transcribeAudioWithWhisperCli(dummyWav, QStringLiteral("en"), 10000);
        const int fillers = res.document.markFillerWordsDeleted();
        if (res.ok && res.document.words.size() == 3 && fillers == 1
            && res.document.editedTranscriptText() == QStringLiteral("Hello Whisper")) {
            qInfo() << "[wave93] G4 PASS: OOP whisper CLI transcribed & removed filler -> 'Hello Whisper' (" << res.elapsedMs << "ms)";
            ++passed;
        } else {
            qWarning() << "[wave93] G4 fail: ok=" << res.ok << "err=" << res.error << "text=" << res.document.editedTranscriptText();
        }
    }

    // G5: Missing audio file rejected cleanly
    {
        const auto res = localai::transcribeAudioWithWhisperCli(tmpDir.path() + QStringLiteral("/missing.wav"));
        if (!res.ok && !res.error.isEmpty()) {
            qInfo() << "[wave93] G5 PASS: missing audio file rejected cleanly";
            ++passed;
        } else {
            qWarning() << "[wave93] G5 fail";
        }
    }

    // G6: Unconfigured whisper env returns descriptive guidance error
    {
        clearEnv();
        const QString emptyModels = tmpDir.path() + QStringLiteral("/empty_models2");
        QDir().mkpath(emptyModels);
        const auto res = localai::transcribeAudioWithWhisperCli(dummyWav, QStringLiteral("auto"), 5000, emptyModels);
        if (!res.ok && res.error.contains(QStringLiteral("VEDITOR_WHISPER_CLI"))) {
            qInfo() << "[wave93] G6 PASS: unconfigured whisper returns clear setup guidance";
            ++passed;
        } else {
            qWarning() << "[wave93] G6 fail: err=" << res.error;
        }
    }

    // G7: LocalAiEnvironment JSON serialization complete
    {
        const QJsonObject j = localai::probeLocalAiEnvironment().toJson();
        if (j.contains(QStringLiteral("voiceIsolationBackend"))
            && j.contains(QStringLiteral("transcriptionBackend"))
            && j.contains(QStringLiteral("onnxRuntimeAvailable"))) {
            qInfo() << "[wave93] G7 PASS: LocalAiEnvironment::toJson() complete";
            ++passed;
        } else {
            qWarning() << "[wave93] G7 fail";
        }
    }

    // G8: MCP tool get_local_ai_status registered (83 tools total) & returns valid JSON
    {
        MainWindow win;
        mcp::McpToolRegistry reg;
        mcp::McpEditorTools tools(&win, &reg);
        tools.registerReadTools();
        tools.registerWriteTools();
        bool found = false; QString err;
        const QJsonObject res = reg.callTool(QStringLiteral("get_local_ai_status"), QJsonObject{}, &found, &err);
        if (reg.toolNames().size() == 83 && found && err.isEmpty()
            && res.value(QStringLiteral("ok")).toBool()
            && !res.value(QStringLiteral("voiceIsolationBackend")).toString().isEmpty()) {
            qInfo() << "[wave93] G8 PASS: MCP get_local_ai_status verified (83 tools total)";
            ++passed;
        } else {
            qWarning() << "[wave93] G8 fail: tools=" << reg.toolNames().size() << "err=" << err;
        }
    }

    clearEnv();
    qInfo() << "=== Wave 93 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
