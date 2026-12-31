// src/selftests/SelftestRegistry.h
// PRD-SPLIT-MAIN-1: Centralized selftest dispatch — table + 3 helper functions.
// The run<Foo>Selftest() implementations remain in their owning translation
// units; only the routing logic (struct, table, loops) lives here.
#pragma once

#include <cstddef>
#include <optional>
#include <QString>
#include <QStringList>

int runAutoColorSelftest();
int runLayerStyleSelftest();
int runRgbParadeSelftest();
int runLumetriScopesAsyncSelftest();
int runText3dPreviewSelftest();
int runWbEyedropperSelftest();
int runDeflickerSelftest();
int runObjectRemovalSelftest();
int runLight3DSelftest();
int runVoiceIsolationSelftest();
int runBatchExportE2ESelftest();
int runNearFrameSeekPhase5c2Selftest();

namespace selftests {

// Central dispatch entry: one row per selftest in kArgvSelftests[].
struct ArgvSelftestEntry {
    const char* name;        // --selftest=<name> kebab-case identifier
    const char* envVar;      // VEDITOR_*_SELFTEST env var, or nullptr
    int (*fn)();             // selftest function pointer
    bool needsQApplication;  // true = dispatch after QApplication construction
    const char* description; // one-line summary shown by --selftest=help
};

// The canonical selftest table (defined in SelftestRegistry.cpp).
extern const ArgvSelftestEntry kArgvSelftests[];
extern const std::size_t kArgvSelftestsCount;

// GateTally::finish() reports each completed tally to the active table entry.
// Multiple finishes in one entry are added before its declared count is checked.
void reportTally(int passed, int failed, int skipped);

bool requireSelftest(bool condition, const QString &message, QString *error);

// US-700: per-entry watchdog. armWatchdog() starts a std::thread that waits
// VEDITOR_SELFTEST_TIMEOUT_SEC seconds (default 900, 0 = disabled); on expiry
// it prints `summary: TIMEOUT after <N>s (selftest=<name>)` to stderr and
// calls std::_Exit(124). disarmWatchdog() cancels the pending timer.
// Usable before QApplication is constructed.
void armWatchdog(const char* name);
void disarmWatchdog();

// Pre-QApplication argv parse: handles --selftest=list / --selftest=help /
// QApp-free entries. Returns the selftest exit code if matched, std::nullopt
// otherwise (caller proceeds with QApplication construction).
std::optional<int> dispatchPreQApplication(int argc, char* argv[]);

// Post-QApplication argv parse: handles --selftest=all sweep, QApp-required
// entries, and env-gate (VEDITOR_*_SELFTEST integer env vars).
// Returns the selftest exit code if matched, std::nullopt otherwise.
std::optional<int> dispatchPostQApplication(const QStringList& args);

// --selftest=<unknown> guard: if any --selftest=<name> in args did not match
// list / help / all / a kArgvSelftests entry, emit stderr error + return 2.
// Returns std::nullopt if no unknown selftest argv found.
std::optional<int> validateUnknown(const QStringList& args);

} // namespace selftests
