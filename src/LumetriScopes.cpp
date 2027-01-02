#include "LumetriScopes.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QEventLoop>
#include <QHideEvent>
#include <QHBoxLayout>
#include <QPainter>
#include <QShowEvent>
#include <QVBoxLayout>

#include <chrono>
#include <cmath>
#include <utility>

namespace {

constexpr int kSampleBudget = 10000;
constexpr int kMaxSampleAxis = 1024;
constexpr unsigned kScopeCount = 4;
const char *const kScopeNames[kScopeCount] = {
    "Histogram", "Luma Waveform", "Vectorscope", "RGB Parade",
};
const QColor kScopeBackground(20, 20, 22);
const QColor kParadeBackgrounds[] = {{32, 20, 20}, {20, 30, 22}, {20, 22, 34}};
const QColor kParadeTraces[] = {{235, 80, 80, 150}, {80, 225, 95, 150}, {95, 135, 245, 150}};

QImage downsampleToBudget(const QImage &src, int &scales)
{
    const qint64 area = qint64(src.width()) * src.height();
    const int longAxis = qMax(src.width(), src.height());
    if (area <= kSampleBudget && longAxis <= kMaxSampleAxis)
        return src;

    const double scale = qMin(std::sqrt(double(kSampleBudget) / double(area)),
                              double(kMaxSampleAxis) / longAxis);
    const int width = qMax(1, static_cast<int>(src.width() * scale));
    const int height = qBound(1, static_cast<int>(src.height() * scale), kSampleBudget / width);
    ++scales;
    return src.scaled(width, height, Qt::IgnoreAspectRatio, Qt::FastTransformation);
}

// The public parade API retains its original sampling grid and 16-pixel minima.
QImage downsampleLegacyParade(const QImage &src)
{
    const qint64 area = qint64(src.width()) * src.height();
    if (area <= kSampleBudget)
        return src;
    const double scale = std::sqrt(double(kSampleBudget) / double(area));
    const int width = qMax(16, static_cast<int>(src.width() * scale));
    const int height = qMax(16, static_cast<int>(src.height() * scale));
    return src.scaled(width, height, Qt::IgnoreAspectRatio, Qt::FastTransformation);
}

RgbParadeData accumulateRgbParade(const QImage &src)
{
    RgbParadeData data;
    if (src.isNull())
        return data;

    data.sourceHeight = src.height();
    for (auto &channel : data.channels) {
        channel.resize(src.width());
        for (auto &bins : channel)
            bins.fill(0);
    }

    for (int y = 0; y < src.height(); ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(src.constScanLine(y));
        for (int x = 0; x < src.width(); ++x) {
            const QRgb px = line[x];
            ++data.channels[0][x][qRed(px)];
            ++data.channels[1][x][qGreen(px)];
            ++data.channels[2][x][qBlue(px)];
        }
    }

    return data;
}

void paintIreGuides(QPainter &p, const QRect &target);

QRect paradePanel(const QRect &target, int channel)
{
    const int left = channel * target.width() / 3;
    const int right = (channel + 1) * target.width() / 3;
    return QRect(target.left() + left, target.top(), right - left, target.height());
}

void paintRgbParadeData(QPainter &p, const QRect &target, const RgbParadeData &data)
{
    p.fillRect(target, kScopeBackground);

    const int H = target.height();
    if (target.isEmpty())
        return;

    for (int c = 0; c < 3; ++c) {
        const QRect panel = paradePanel(target, c);
        if (panel.width() <= 0)
            continue;

        p.fillRect(panel, kParadeBackgrounds[c]);
        if (c > 0) {
            p.setPen(QPen(QColor(90, 90, 95, 140), 1));
            p.drawLine(panel.left(), panel.top(), panel.left(), panel.bottom());
        }

        if (!data.isEmpty()) {
            const double xs = static_cast<double>(panel.width())
                              / static_cast<double>(data.width());
            const double ys = H > 1 ? static_cast<double>(H - 1) / 255.0 : 0.0;
            p.setPen(QPen(kParadeTraces[c], 1));
            for (int x = 0; x < data.width(); ++x) {
                const int sx = panel.left()
                               + qMin(panel.width() - 1, static_cast<int>(x * xs));
                const auto &bins = data.channels[c][x];
                for (int intensity = 0; intensity < 256; ++intensity) {
                    const int count = bins[intensity];
                    if (count <= 0)
                        continue;
                    const int sy = target.top() + H - 1
                                   - static_cast<int>(intensity * ys);
                    for (int i = 0; i < count; ++i)
                        p.drawPoint(sx, sy);
                }
            }
        }

        paintIreGuides(p, panel);
    }
}

} // namespace

RgbParadeData computeRgbParadeData(const QImage &frame)
{
    return accumulateRgbParade(downsampleLegacyParade(frame).convertToFormat(QImage::Format_RGB32));
}

QImage renderRgbParadeImage(const RgbParadeData &data, int width, int height)
{
    if (width <= 0 || height <= 0)
        return QImage();

    QImage image(width, height, QImage::Format_ARGB32_Premultiplied);
    image.fill(kScopeBackground);
    QPainter p(&image);
    paintRgbParadeData(p, QRect(0, 0, width, height), data);
    p.end();
    return image;
}

namespace {

QImage transparentDensity(int width, int height)
{
    QImage density(width, height, QImage::Format_ARGB32_Premultiplied);
    density.fill(Qt::transparent);
    return density;
}

std::vector<quint8> sampleWaveform(const QImage &src)
{
    std::vector<quint8> samples;
    samples.reserve(src.width() * src.height());
    for (int y = 0; y < src.height(); ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(src.constScanLine(y));
        for (int x = 0; x < src.width(); ++x) {
            const QRgb pixel = line[x];
            const int luma = qRound(0.299 * qRed(pixel) + 0.587 * qGreen(pixel)
                                    + 0.114 * qBlue(pixel));
            samples.push_back(static_cast<quint8>(luma));
        }
    }
    return samples;
}

QImage rasterizeVectorscope(const QImage &src)
{
    QImage density = transparentDensity(256, 256);
    QPainter p(&density);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(255, 255, 255, 60));

    const int area = src.width() * src.height();
    const int count = qMin(area, 4096);
    const int intervals = qMax(1, count - 1);
    for (int i = 0; i < count; ++i) {
        const int index = i * (area - 1) / intervals;
        const auto *line = reinterpret_cast<const QRgb *>(src.constScanLine(index / src.width()));
        const QRgb pixel = line[index % src.width()];
        float luma, cb, cr;
        LumetriColor::rgbToYCbCr709(qRed(pixel), qGreen(pixel), qBlue(pixel), luma, cb, cr);
        p.drawEllipse(QPointF(cb, 256.0 - cr), 2.0, 2.0);
    }
    p.end();
    return density;
}

void paintHistogram(QPainter &p, const QRect &target,
                    const std::array<RgbParadeData::ColumnHistogram, 3> &histogram, int peak)
{
    if (peak <= 0)
        return;

    const double xs = target.width() / 256.0;
    const double ys = double(target.height()) / peak;
    const QColor colors[] = {{230, 70, 70, 170}, {80, 220, 90, 170}, {90, 130, 240, 170}};
    for (int c = 0; c < 3; ++c) {
        p.setPen(colors[c]);
        for (int i = 0; i < 256; ++i) {
            const int h = static_cast<int>(histogram[c][i] * ys);
            const int x = static_cast<int>(i * xs);
            p.drawLine(x, target.height(), x, target.height() - h);
        }
    }
    p.setPen(QColor(180, 180, 180));
    p.drawText(4, 12, QString::fromLatin1(kScopeNames[0]));
}

void paintIreGuides(QPainter &p, const QRect &target)
{
    const int middle = target.bottom() - static_cast<int>(128 * ((target.height() - 1) / 255.0));
    p.setPen(QPen(QColor(120, 120, 120, 120), 1, Qt::DashLine));
    p.drawLine(target.left(), target.bottom(), target.right(), target.bottom());
    p.drawLine(target.left(), middle, target.right(), middle);
    p.drawLine(target.left(), target.top(), target.right(), target.top());
}

QImage renderWaveformTrace(const QSize &size, int sampleWidth, const std::vector<quint8> &samples)
{
    QImage trace = transparentDensity(size.width(), size.height());
    QPainter p(&trace);
    p.setPen(QColor(220, 220, 220, 150));
    const int sampleCount = static_cast<int>(samples.size());
    const int bottom = size.height() - 1;
    for (int x = 0; x < sampleWidth; ++x) {
        const int left = qint64(x) * size.width() / sampleWidth;
        const int right = qint64(x + 1) * size.width() / sampleWidth;
        for (int i = x; i < sampleCount; i += sampleWidth) {
            const int y = bottom - samples[i] * qint64(bottom) / 255;
            // Cover the column on wider panels and keep at least one pixel on smaller ones.
            if (right - left > 1)
                p.drawLine(left, y, right - 1, y);
            else
                p.drawPoint(left, y);
        }
    }
    p.end();
    return trace;
}

void paintWaveform(QPainter &p, const QRect &target, int sampleWidth,
                   const std::vector<quint8> &samples, QImage &trace)
{
    if (samples.empty() || target.isEmpty())
        return;

    if (trace.size() != target.size())
        trace = renderWaveformTrace(target.size(), sampleWidth, samples);
    p.drawImage(target.topLeft(), trace);
    paintIreGuides(p, target);
    p.setPen(QColor(180, 180, 180));
    p.drawText(4, 12, QString::fromLatin1(kScopeNames[1]));
}

void paintParadeLabels(QPainter &p, const QRect &target)
{
    const char *const labels[] = {"R", "G", "B"};
    for (int c = 0; c < 3; ++c) {
        const QRect panel = paradePanel(target, c);
        if (panel.isEmpty())
            continue;
        QColor labelColor = kParadeTraces[c];
        labelColor.setAlpha(255);
        p.setPen(labelColor);
        p.drawText(panel.left() + 4, 26, QString::fromLatin1(labels[c]));
    }
    p.setPen(QColor(180, 180, 180));
    p.drawText(4, 12, QString::fromLatin1(kScopeNames[3]));
}

void paintVectorscope(QPainter &p, const QRect &target, const QImage &density)
{
    if (density.isNull())
        return;

    const int cx = target.width() / 2;
    const int cy = target.height() / 2;
    const int radius = qMin(target.width(), target.height()) / 2 - 16;
    if (radius <= 0)
        return;

    p.drawImage(QRect(cx - radius, cy - radius, radius * 2, radius * 2), density);

    struct Target {
        const char *label;
        int r, g, b;  // 75 % colour-bar values
    };
    static const Target kTargets[] = {
        {"R",  191, 0,   0  },
        {"Yl", 191, 191, 0  },
        {"G",  0,   191, 0  },
        {"Cy", 0,   191, 191},
        {"B",  0,   0,   191},
        {"Mg", 191, 0,   191},
    };

    QPointF targetPts[6];
    for (int i = 0; i < 6; ++i) {
        float fy, fcb, fcr;
        LumetriColor::rgbToYCbCr709(kTargets[i].r, kTargets[i].g,
                                    kTargets[i].b, fy, fcb, fcr);
        const double tx = cx + (fcb - 128.0) / 128.0 * radius;
        const double ty = cy - (fcr - 128.0) / 128.0 * radius;
        targetPts[i] = QPointF(tx, ty);
    }

    // Hexagon outline
    p.setPen(QPen(QColor(120, 120, 120, 100), 1, Qt::DashLine));
    for (int i = 0; i < 6; ++i)
        p.drawLine(targetPts[i], targetPts[(i + 1) % 6]);

    // Target boxes
    constexpr int kBox = 7;
    p.setPen(QPen(QColor(200, 200, 200, 160), 1));
    for (int i = 0; i < 6; ++i) {
        p.drawRect(QRectF(targetPts[i].x() - kBox / 2.0,
                          targetPts[i].y() - kBox / 2.0, kBox, kBox));
        // Label
        p.drawText(QPointF(targetPts[i].x() + 5, targetPts[i].y() + 4),
                   QString::fromLatin1(kTargets[i].label));
    }

    // Skin-tone line at +33° from +Cb axis.
    constexpr double kSkinDeg = 33.0;
    const double skinRad = qDegreesToRadians(kSkinDeg);
    const double skDx = std::cos(skinRad) * radius;
    const double skDy = -std::sin(skinRad) * radius;  // flip for screen-Y
    p.setPen(QPen(QColor(220, 180, 140, 130), 1, Qt::DotLine));
    p.drawLine(QPointF(cx, cy), QPointF(cx + skDx, cy + skDy));

    // Crosshair reference.
    p.setPen(QPen(QColor(120, 120, 120, 100), 1, Qt::DashLine));
    p.drawLine(QPointF(cx - radius, cy), QPointF(cx + radius, cy));
    p.drawLine(QPointF(cx, cy - radius), QPointF(cx, cy + radius));

    p.setPen(QColor(180, 180, 180));
    p.drawText(4, 12, QString::fromLatin1(kScopeNames[2]));
}

} // namespace

class LumetriScopes::ScopeCanvas : public QWidget
{
public:
    explicit ScopeCanvas(LumetriScopes *owner) : QWidget(owner), m_owner(*owner)
    {
        setMinimumSize(200, 300);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), kScopeBackground);

        const unsigned mask = m_owner.m_enabledMask;
        const Snapshot &snapshot = m_owner.m_snapshot;
        // A toggle can rebuild the same frame serial with a different scope mask.
        const quint64 generation = snapshot ? snapshot->generation : 0;
        if (m_cachedGeneration != generation) {
            m_cachedGeneration = generation;
            m_waveformTrace = QImage();
            m_paradeImage = QImage();
        }
        int count = 0;
        for (unsigned i = 0; i < kScopeCount; ++i)
            count += (mask & (1u << i)) != 0;
        if (count == 0)
            return;

        const int panelHeight = height() / count;
        const QRect panel(0, 0, width(), panelHeight);
        int top = 0;
        for (unsigned i = 0; i < kScopeCount; ++i) {
            const unsigned scope = 1u << i;
            if (!(mask & scope))
                continue;

            p.save();
            p.translate(0, top);
            p.setClipRect(panel);
            switch (scope) {
            case Histogram:
                if (snapshot)
                    paintHistogram(p, panel, snapshot->histogram, snapshot->peak);
                break;
            case Waveform:
                if (snapshot)
                    paintWaveform(p, panel, snapshot->waveformWidth, snapshot->waveform,
                                  m_waveformTrace);
                break;
            case Vectorscope:
                if (snapshot)
                    paintVectorscope(p, panel, snapshot->vectorscope);
                break;
            case Parade: {
                static const RgbParadeData empty;
                if (m_paradeImage.size() != panel.size())
                    m_paradeImage = renderRgbParadeImage(snapshot ? snapshot->parade : empty,
                                                        panel.width(), panel.height());
                p.drawImage(panel.topLeft(), m_paradeImage);
                paintParadeLabels(p, panel);
                break;
            }
            }
            p.restore();
            top += panelHeight;
        }
    }

private:
    const LumetriScopes &m_owner;
    quint64 m_cachedGeneration = 0;
    QImage m_waveformTrace;
    QImage m_paradeImage;
};

LumetriScopes::LumetriScopes(QWidget *parent)
    : QWidget(parent), m_completionContext(std::make_unique<QObject>())
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->setSpacing(4);
    m_canvas = new ScopeCanvas(this);
    layout->addWidget(m_canvas, 1);

    auto *toggleRow = new QHBoxLayout();
    toggleRow->setContentsMargins(4, 0, 4, 0);
    for (unsigned i = 0; i < kScopeCount; ++i) {
        const unsigned scope = 1u << i;
        auto *checkbox = new QCheckBox(QString::fromLatin1(kScopeNames[i]), this);
        checkbox->setChecked((m_enabledMask & scope) != 0);
        toggleRow->addWidget(checkbox);
        connect(checkbox, &QCheckBox::toggled, this, [this, scope](bool checked) {
            if (checked)
                m_enabledMask |= scope;
            else
                m_enabledMask &= ~scope;
            invalidate();
            scheduleDispatch();
        });
    }
    toggleRow->addStretch();
    layout->addLayout(toggleRow);

    m_clock.start();
    m_dispatchTimer.setSingleShot(true);
    m_dispatchTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_dispatchTimer, &QTimer::timeout, this, &LumetriScopes::dispatchDue);
}

LumetriScopes::~LumetriScopes()
{
    m_dispatchTimer.stop();
    ++m_generation;

    std::optional<ScopeJob> unclaimed;
    {
        std::lock_guard<std::mutex> lock(m_mailbox.mutex);
        m_mailbox.stop = true;
        unclaimed.swap(m_mailbox.job);
    }
    m_mailbox.ready.notify_one();
    if (m_workerTest) {
        {
            std::lock_guard<std::mutex> lock(m_workerTest->mutex);
            m_workerTest->stop = true;
        }
        m_workerTest->changed.notify_one();
    }
    if (m_worker.joinable())
        m_worker.join();

    // The worker can no longer post. Destroy the receiver and any queued calls
    // while the widget and its snapshot state are still alive.
    m_completionContext.reset();
}

void LumetriScopes::invalidate()
{
    ++m_generation;
    m_snapshot.reset();
    m_pending = !m_latestFrame.isNull();
    m_nextDispatchMs = 0;
    m_dispatchTimer.stop();
    m_canvas->update();
}

void LumetriScopes::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    invalidate();
    scheduleDispatch();
}

void LumetriScopes::hideEvent(QHideEvent *event)
{
    QWidget::hideEvent(event);
    invalidate();
}

void LumetriScopes::setFrame(const QImage &frame)
{
    if (frame.isNull() || frame.width() <= 0 || frame.height() <= 0) {
        m_latestFrame = QImage();
        invalidate();
        return;
    }

    m_latestFrame = frame;
    ++m_latestSerial;
    m_pending = true;
    scheduleDispatch();
}

qint64 LumetriScopes::nowMs() const
{
    return m_testNowMs ? *m_testNowMs : m_clock.elapsed();
}

void LumetriScopes::scheduleDispatch()
{
    if (!m_pending || !m_enabledMask || !isVisible() || m_inFlightGeneration
        || m_dispatchTimer.isActive()) {
        return;
    }

    // A zero-delay timer keeps mailbox access and lazy thread startup out of
    // frameComposited's direct slot, even for the first eligible frame.
    m_dispatchTimer.start(static_cast<int>(qMax(qint64(0), m_nextDispatchMs - nowMs())));
}

void LumetriScopes::dispatchDue()
{
    if (!m_pending || !m_enabledMask || !isVisible() || m_inFlightGeneration)
        return;

    const qint64 now = nowMs();
    if (now < m_nextDispatchMs) {
        scheduleDispatch();
        return;
    }

    m_dispatchTimer.stop();
    if (!m_worker.joinable()) {
        m_worker = std::thread(&LumetriScopes::runWorker, std::ref(m_mailbox),
                               m_completionContext.get(),
                               std::function<void(Snapshot)>([this](Snapshot result) {
                                   acceptSnapshot(std::move(result));
                               }),
                               m_workerTest);
    }

    m_inFlightGeneration = ++m_generation;
    m_pending = false;
    m_nextDispatchMs = nowMs() + kThrottleMs;
    if (m_workerTest)
        ++m_workerTest->dispatched;
    ScopeJob job{m_generation, m_latestSerial, m_enabledMask, m_latestFrame};
    {
        std::lock_guard<std::mutex> lock(m_mailbox.mutex);
        Q_ASSERT(!m_mailbox.job);
        m_mailbox.job.emplace(std::move(job));
    }
    m_mailbox.ready.notify_one();
}

void LumetriScopes::acceptSnapshot(Snapshot snapshot)
{
    if (m_workerTest)
        ++m_workerTest->delivered;
    if (snapshot->generation != m_inFlightGeneration)
        return;

    m_inFlightGeneration = 0;
    if (snapshot->generation == m_generation && snapshot->mask == m_enabledMask && isVisible()) {
        m_snapshot = std::move(snapshot);
        m_canvas->update();
    }
    dispatchDue();
}

void LumetriScopes::runWorker(WorkerMailbox &mailbox, QObject *context,
                              const std::function<void(Snapshot)> &deliver,
                              const std::shared_ptr<WorkerTestState> &test)
{
    for (;;) {
        std::optional<ScopeJob> job;
        {
            std::unique_lock<std::mutex> lock(mailbox.mutex);
            mailbox.ready.wait(lock, [&] { return mailbox.stop || mailbox.job.has_value(); });
            if (mailbox.stop)
                break;
            job.swap(mailbox.job);
        }

        if (test) {
            std::unique_lock<std::mutex> lock(test->mutex);
            test->claimed = job->generation;
            test->changed.notify_all();
            test->changed.wait(lock, [&] { return test->stop || !test->hold; });
            if (test->stop)
                break;
        }

        PreparationStats stats;
        const Snapshot result = buildSnapshot(*job, stats);
        job.reset();
        QMetaObject::invokeMethod(context, [deliver, result] { deliver(result); },
                                  Qt::QueuedConnection);
        if (test) {
            std::lock_guard<std::mutex> lock(test->mutex);
            test->preparations += stats.preparations;
            test->scales += stats.scales;
            test->sampleSize = stats.sampleSize;
            test->posted = result->generation;
            test->changed.notify_all();
        }
    }

    if (test) {
        std::lock_guard<std::mutex> lock(test->mutex);
        test->exited = true;
        test->changed.notify_all();
    }
}

LumetriScopes::Snapshot LumetriScopes::buildSnapshot(const ScopeJob &job, PreparationStats &stats)
{
    auto snapshot = std::make_shared<ScopeSnapshot>();
    snapshot->generation = job.generation;
    snapshot->serial = job.serial;
    snapshot->mask = job.mask;

    ++stats.preparations;
    const QImage src = downsampleToBudget(job.frame, stats.scales).convertToFormat(QImage::Format_RGB32);
    stats.sampleSize = src.size();
    if (src.isNull())
        return snapshot;

    if (job.mask & Histogram) {
        auto &bins = snapshot->histogram;
        for (int y = 0; y < src.height(); ++y) {
            const auto *line = reinterpret_cast<const QRgb *>(src.constScanLine(y));
            for (int x = 0; x < src.width(); ++x) {
                const QRgb pixel = line[x];
                snapshot->peak = qMax(snapshot->peak, ++bins[0][qRed(pixel)]);
                snapshot->peak = qMax(snapshot->peak, ++bins[1][qGreen(pixel)]);
                snapshot->peak = qMax(snapshot->peak, ++bins[2][qBlue(pixel)]);
            }
        }
    }
    if (job.mask & Waveform) {
        snapshot->waveformWidth = src.width();
        snapshot->waveform = sampleWaveform(src);
    }
    if (job.mask & Vectorscope)
        snapshot->vectorscope = rasterizeVectorscope(src);
    if (job.mask & Parade)
        snapshot->parade = accumulateRgbParade(src);
    return snapshot;
}

bool LumetriScopes::waitForIdleForTest(int timeoutMs)
{
    Q_ASSERT(m_workerTest);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (m_inFlightGeneration || m_dispatchTimer.isActive()) {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;

        if (m_inFlightGeneration) {
            auto &test = *m_workerTest;
            {
                std::unique_lock<std::mutex> lock(test.mutex);
                if (!test.changed.wait_until(lock, deadline, [&] {
                        return test.posted >= m_inFlightGeneration;
                    })) {
                    return false;
                }
            }
            QCoreApplication::sendPostedEvents(m_completionContext.get(), QEvent::MetaCall);
        } else {
            QEventLoop loop;
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now());
            if (remaining.count() <= 0)
                return false;
            QTimer::singleShot(static_cast<int>(remaining.count()), &loop, &QEventLoop::quit);
            connect(&m_dispatchTimer, &QTimer::timeout, &loop, &QEventLoop::quit);
            loop.exec();
        }
    }
    return !m_pending || !isVisible() || !m_enabledMask;
}
