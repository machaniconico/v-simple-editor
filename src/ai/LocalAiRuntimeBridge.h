#pragma once

#include "TranscriptTextEditor.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace localai {

struct LocalAiEnvironment {
    bool whisperCliAvailable = false;
    QString whisperCliPath;
    bool whisperModelAvailable = false;
    QString whisperModelPath;
    bool onnxRuntimeAvailable = false;
    QString onnxRuntimeDllPath;
    QStringList discoveredOnnxModels;
    QString voiceIsolationBackend; // "onnx_neural" or "builtin_stft_wiener"
    QString transcriptionBackend;  // "whisper_cpp_local" or "srt_import_only"

    QJsonObject toJson() const;
};

struct WhisperTranscribeResult {
    bool ok = false;
    transcript::TranscriptDocument document;
    QString backend;
    int elapsedMs = 0;
    QString error;
};

// Discovers local Whisper.cpp CLI/models and ONNX Runtime DLL/models via env overrides
// (VEDITOR_WHISPER_CLI, VEDITOR_WHISPER_MODEL, VEDITOR_ONNXRUNTIME_DLL) & standard paths.
LocalAiEnvironment probeLocalAiEnvironment(const QString &modelsSearchDir = QString());

// Runs local whisper-cli out-of-process with hard timeout and parses the resulting SRT
// directly into a word-level TranscriptDocument.
WhisperTranscribeResult transcribeAudioWithWhisperCli(const QString &audioPath,
                                                      const QString &language = QStringLiteral("auto"),
                                                      int timeoutMs = 60000,
                                                      const QString &modelsSearchDir = QString());

// Returns "onnx_neural" when ONNX Runtime + voice model are installed, otherwise "builtin_stft_wiener".
QString selectVoiceIsolationBackend(const QString &modelsSearchDir = QString());

} // namespace localai
