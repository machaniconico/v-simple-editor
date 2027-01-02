#pragma once

#include <QImage>
#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>
#include <QtMath>
#include <array>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

// BT.709 Y'CbCr conversion helpers for vectorscope rendering.
namespace LumetriColor {
inline void rgbToYCbCr709(int r, int g, int b, float &y, float &cb, float &cr)
{
    y  = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    cb = -0.1146f * r - 0.3854f * g + 0.5000f * b + 128.0f;
    cr =  0.5000f * r - 0.4542f * g - 0.0458f * b + 128.0f;
}

inline void rgbToYCbCr709(int r, int g, int b, int &y, int &cb, int &cr)
{
    float fy, fcb, fcr;
    rgbToYCbCr709(r, g, b, fy, fcb, fcr);
    y  = qBound(0, qRound(fy),  255);
    cb = qBound(0, qRound(fcb), 255);
    cr = qBound(0, qRound(fcr), 255);
}
} // namespace LumetriColor

struct RgbParadeData {
    using ColumnHistogram = std::array<int, 256>;

    std::array<std::vector<ColumnHistogram>, 3> channels;
    int sourceHeight = 0;

    int width() const { return static_cast<int>(channels[0].size()); }
    bool isEmpty() const { return channels[0].empty(); }
};

RgbParadeData computeRgbParadeData(const QImage &frame);
QImage renderRgbParadeImage(const RgbParadeData &data, int width, int height);

// Lumetri-style scopes with one worker and a GUI-owned presentation snapshot.
class LumetriScopes : public QWidget
{
    Q_OBJECT
public:
    explicit LumetriScopes(QWidget *parent = nullptr);
    ~LumetriScopes() override;

public slots:
    // GUI thread only. Externally backed pixels must stay immutable while shared.
    void setFrame(const QImage &frame);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    class ScopeCanvas;
    friend class LumetriScopesAsyncTest;

    enum Scope : unsigned {
        Histogram = 1u << 0,
        Waveform = 1u << 1,
        Vectorscope = 1u << 2,
        Parade = 1u << 3,
    };

    struct ScopeJob {
        quint64 generation;
        quint64 serial;
        unsigned mask;
        QImage frame;
    };

    struct ScopeSnapshot {
        quint64 generation = 0;
        quint64 serial = 0;
        unsigned mask = 0;
        std::array<RgbParadeData::ColumnHistogram, 3> histogram{};
        int peak = 0;
        int waveformWidth = 0;
        std::vector<quint8> waveform; // Row-major luma on the sampled grid.
        QImage vectorscope;
        RgbParadeData parade;
    };

    struct WorkerMailbox {
        std::mutex mutex;
        std::condition_variable ready;
        std::optional<ScopeJob> job;
        bool stop = false;
    };

    struct PreparationStats {
        int preparations = 0;
        int scales = 0;
        QSize sampleSize;
    };

    // Installed before the first dispatch by the selftest. Its barrier and
    // progress notifications use a separate mutex from the production mailbox.
    struct WorkerTestState {
        std::mutex mutex;
        std::condition_variable changed;
        bool hold = false;
        bool stop = false;
        bool exited = false;
        quint64 claimed = 0;
        quint64 posted = 0;
        int preparations = 0;
        int scales = 0;
        QSize sampleSize;
        // GUI thread only, retained by the destruction test.
        int dispatched = 0;
        int delivered = 0;
    };

    using Snapshot = std::shared_ptr<const ScopeSnapshot>;

    void invalidate();
    qint64 nowMs() const;
    void scheduleDispatch();
    void dispatchDue();
    void acceptSnapshot(Snapshot snapshot);
    bool waitForIdleForTest(int timeoutMs);

    static void runWorker(WorkerMailbox &mailbox, QObject *context,
                          const std::function<void(Snapshot)> &deliver,
                          const std::shared_ptr<WorkerTestState> &test);
    static Snapshot buildSnapshot(const ScopeJob &job, PreparationStats &stats);

    ScopeCanvas *m_canvas = nullptr;
    QElapsedTimer m_clock;
    QTimer m_dispatchTimer;
    std::unique_ptr<QObject> m_completionContext;

    QImage m_latestFrame;
    Snapshot m_snapshot;
    quint64 m_latestSerial = 0;
    quint64 m_generation = 0;
    quint64 m_inFlightGeneration = 0;
    qint64 m_nextDispatchMs = 0;
    bool m_pending = false;
    unsigned m_enabledMask = Histogram | Waveform | Vectorscope;

    WorkerMailbox m_mailbox;
    std::thread m_worker;
    std::shared_ptr<WorkerTestState> m_workerTest;
    std::optional<qint64> m_testNowMs;
    static constexpr int kThrottleMs = 100;
};
