#include "SelftestRegistry.h"
#include "../LumetriScopes.h"

#include <QApplication>
#include <QCheckBox>
#include <QLayout>
#include <QPointer>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <numeric>

namespace {

constexpr int kTimeoutMs = 3000;
constexpr int kSmallPanelWidth = 200;
constexpr int kSmallPanelHeight = 100;

QImage solid(int width, int height, QRgb color)
{
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(color);
    return image;
}

bool formatIsDensity(const QImage &image, int width, int height)
{
    return image.size() == QSize(width, height)
        && image.format() == QImage::Format_ARGB32_Premultiplied;
}

int alpha(const QImage &image, int x, int y)
{
    return qAlpha(image.pixel(x, y));
}

bool nearRgb(QRgb a, QRgb b)
{
    return std::abs(qRed(a) - qRed(b)) <= 2
        && std::abs(qGreen(a) - qGreen(b)) <= 2
        && std::abs(qBlue(a) - qBlue(b)) <= 2;
}

QImage renderCanvas(QWidget &canvas)
{
    QImage image(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    canvas.render(&image);
    return image;
}

int traceRow(int intensity, int height)
{
    return height - 1 - intensity * (height - 1) / 255;
}

bool isParadeTrace(QRgb pixel, int channel)
{
    const int rgb[] = {qRed(pixel), qGreen(pixel), qBlue(pixel)};
    return rgb[channel] > 120
        && rgb[channel] > qMax(rgb[(channel + 1) % 3], rgb[(channel + 2) % 3]) + 35;
}

double percentile(std::vector<double> &samples, int percent)
{
    std::sort(samples.begin(), samples.end());
    return samples[(samples.size() * percent + 99) / 100 - 1];
}

} // namespace

class LumetriScopesAsyncTest
{
    using TestState = LumetriScopes::WorkerTestState;
    using Snapshot = LumetriScopes::Snapshot;

    static void setup(LumetriScopes &scopes)
    {
        scopes.m_workerTest = std::make_shared<TestState>();
        scopes.m_testNowMs = 0;
        scopes.show();
    }

    static QCheckBox *toggle(LumetriScopes &scopes, const char *name)
    {
        for (auto *box : scopes.findChildren<QCheckBox *>()) {
            if (box->text() == QString::fromLatin1(name))
                return box;
        }
        return nullptr;
    }

    static void holdWorker(LumetriScopes &scopes, bool hold)
    {
        auto &test = *scopes.m_workerTest;
        {
            std::lock_guard<std::mutex> lock(test.mutex);
            test.hold = hold;
        }
        test.changed.notify_all();
    }

    static bool waitForWorker(LumetriScopes &scopes, quint64 TestState::*progress)
    {
        const quint64 generation = scopes.m_inFlightGeneration;
        if (generation == 0)
            return false;

        auto &test = *scopes.m_workerTest;
        std::unique_lock<std::mutex> lock(test.mutex);
        return test.changed.wait_for(lock, std::chrono::milliseconds(kTimeoutMs),
                                     [&] { return test.*progress == generation; });
    }

    static void drainCompletion(LumetriScopes &scopes)
    {
        QCoreApplication::sendPostedEvents(scopes.m_completionContext.get(), QEvent::MetaCall);
    }

    static Snapshot submit(LumetriScopes &scopes, const QImage &frame)
    {
        *scopes.m_testNowMs += 100;
        scopes.setFrame(frame);
        scopes.dispatchDue();
        if (!scopes.waitForIdleForTest(kTimeoutMs))
            return {};
        return scopes.m_snapshot;
    }

    static bool sameDensity(const Snapshot &a, const Snapshot &b)
    {
        return a && b && a->histogram == b->histogram && a->peak == b->peak
            && a->waveformWidth == b->waveformWidth && a->waveform == b->waveform
            && a->vectorscope == b->vectorscope
            && a->parade.sourceHeight == b->parade.sourceHeight
            && a->parade.channels == b->parade.channels;
    }

public:
    static bool ingress()
    {
        LumetriScopes scopes;
        setup(scopes);
        auto *parade = toggle(scopes, "RGB Parade");
        if (!parade)
            return false;
        parade->setChecked(true);

        const QImage frames[] = {solid(3840, 2160, qRgb(70, 110, 150)),
                                 solid(3840, 2160, qRgb(150, 110, 70))};
        if (frames[0].isNull() || frames[1].isNull() || !submit(scopes, frames[0]))
            return false;

        std::vector<double> eligible, busy, throttled;
        constexpr int rounds = 32;
        unsigned nextFrame = 1;
        const auto timedSetFrame = [&](std::vector<double> &samples) {
            const QImage &frame = frames[nextFrame++ % 2];
            const auto start = std::chrono::steady_clock::now();
            scopes.setFrame(frame);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            samples.push_back(std::chrono::duration<double, std::milli>(elapsed).count());
        };
        eligible.reserve(rounds);
        busy.reserve(4 * rounds);
        throttled.reserve(rounds);

        for (int i = 0; i < rounds; ++i) {
            holdWorker(scopes, true);
            *scopes.m_testNowMs += 100;
            timedSetFrame(eligible);
            if (scopes.m_inFlightGeneration || !scopes.m_dispatchTimer.isActive())
                return false;
            scopes.dispatchDue();
            if (!waitForWorker(scopes, &TestState::claimed))
                return false;

            const quint64 active = scopes.m_inFlightGeneration;
            for (int j = 0; j < 4; ++j)
                timedSetFrame(busy);

            if (i == 0) {
                int heartbeat = 0;
                QObject context;
                QMetaObject::invokeMethod(&context, [&] { ++heartbeat; }, Qt::QueuedConnection);
                QCoreApplication::processEvents();
                if (heartbeat != 1 || scopes.m_inFlightGeneration != active)
                    return false;
            }
            holdWorker(scopes, false);
            if (!waitForWorker(scopes, &TestState::posted))
                return false;
            drainCompletion(scopes);
            if (scopes.m_inFlightGeneration || !scopes.m_snapshot
                || scopes.m_snapshot->generation != active) {
                return false;
            }
        }

        *scopes.m_testNowMs += 100;
        scopes.dispatchDue();
        if (!scopes.waitForIdleForTest(kTimeoutMs))
            return false;

        // Include both calls made with a worker in flight and calls made when
        // the worker is idle but the next dispatch deadline is still ahead.
        for (int i = 0; i < rounds; ++i)
            timedSetFrame(throttled);
        if (scopes.m_inFlightGeneration || !scopes.m_dispatchTimer.isActive())
            return false;

        const double eligibleMedian = percentile(eligible, 50);
        const double eligibleP95 = percentile(eligible, 95);
        const double busyMedian = percentile(busy, 50);
        const double busyP95 = percentile(busy, 95);
        const double throttledMedian = percentile(throttled, 50);
        const double throttledP95 = percentile(throttled, 95);
        std::printf("[lumetri-scopes-async] ingress ms eligible median=%.4f p95=%.4f"
                    " busy median=%.4f p95=%.4f throttled median=%.4f p95=%.4f\n",
                    eligibleMedian, eligibleP95, busyMedian, busyP95, throttledMedian, throttledP95);

        const auto &test = *scopes.m_workerTest;
#ifndef NDEBUG
        constexpr double medianLimit = 0.2, p95Limit = 2.0;
#else
        constexpr double medianLimit = 0.1, p95Limit = 1.0;
#endif
        return eligibleMedian < medianLimit && eligibleP95 < p95Limit
            && busyMedian < medianLimit && busyP95 < p95Limit
            && throttledMedian < medianLimit && throttledP95 < p95Limit
            && test.dispatched == rounds + 2 && test.preparations == test.dispatched
            && test.scales == test.dispatched && test.sampleSize.width() * test.sampleSize.height() <= 10000
            && scopes.m_snapshot && scopes.m_snapshot->waveformWidth == 133
            && scopes.m_snapshot->waveform.size() == 133u * 75u;
    }

    static bool burst()
    {
        LumetriScopes scopes;
        setup(scopes);
        holdWorker(scopes, true);
        scopes.setFrame(solid(1, 1, qRgb(0, 0, 0)));
        scopes.dispatchDue();
        if (!waitForWorker(scopes, &TestState::claimed))
            return false;

        const quint64 firstSerial = scopes.m_latestSerial;
        for (int i = 1; i <= 200; ++i)
            scopes.setFrame(solid(1, 1, qRgb(i, 0, 0)));

        auto &test = *scopes.m_workerTest;
        const quint64 lastSerial = scopes.m_latestSerial;
        if (test.dispatched != 1 || !scopes.m_pending || lastSerial != firstSerial + 200)
            return false;

        holdWorker(scopes, false);
        if (!waitForWorker(scopes, &TestState::posted))
            return false;
        drainCompletion(scopes);
        if (!scopes.m_snapshot || scopes.m_snapshot->serial != firstSerial)
            return false;

        *scopes.m_testNowMs = 99;
        scopes.dispatchDue();
        if (test.dispatched != 1 || !scopes.m_dispatchTimer.isActive())
            return false;

        *scopes.m_testNowMs = 100;
        scopes.dispatchDue();
        if (!scopes.waitForIdleForTest(kTimeoutMs) || test.dispatched != 2
            || !scopes.m_snapshot || scopes.m_snapshot->serial != lastSerial
            || scopes.m_snapshot->histogram[0][200] != 1) {
            return false;
        }

        // Freeze the clock while completing the first job so a timer must be
        // armed. Then let the real clock and Qt timer deliver the trailing job.
        *scopes.m_testNowMs = 200;
        holdWorker(scopes, true);
        scopes.setFrame(solid(1, 1, qRgb(201, 0, 0)));
        scopes.dispatchDue();
        if (!waitForWorker(scopes, &TestState::claimed))
            return false;
        scopes.setFrame(solid(1, 1, qRgb(202, 0, 0)));
        const quint64 trailingSerial = scopes.m_latestSerial;
        holdWorker(scopes, false);
        if (!waitForWorker(scopes, &TestState::posted))
            return false;
        drainCompletion(scopes);
        if (!scopes.m_dispatchTimer.isActive() || scopes.m_inFlightGeneration)
            return false;
        scopes.m_clock.restart();
        scopes.m_nextDispatchMs -= *scopes.m_testNowMs;
        scopes.m_testNowMs.reset();
        return scopes.waitForIdleForTest(kTimeoutMs) && test.dispatched == 4
            && scopes.m_snapshot && scopes.m_snapshot->serial == trailingSerial
            && scopes.m_snapshot->histogram[0][202] == 1;
    }

    static bool histogramAndWaveform()
    {
        LumetriScopes scopes;
        setup(scopes);
        QImage frame(3, 2, QImage::Format_RGB32);
        frame.setPixel(0, 0, qRgb(0, 0, 0));
        frame.setPixel(0, 1, qRgb(0, 0, 0));
        frame.setPixel(1, 0, qRgb(255, 255, 255));
        frame.setPixel(1, 1, qRgb(0, 0, 0));
        frame.setPixel(2, 0, qRgb(255, 0, 0));
        frame.setPixel(2, 1, qRgb(255, 0, 0));
        const Snapshot snapshot = submit(scopes, frame);
        if (!snapshot || snapshot->waveformWidth != 3 || snapshot->peak != 5)
            return false;

        for (int c = 0; c < 3; ++c) {
            const auto &bins = snapshot->histogram[c];
            if (bins[0] != (c == 0 ? 3 : 5) || bins[255] != (c == 0 ? 3 : 1)
                || std::accumulate(bins.begin(), bins.end(), 0) != 6) {
                return false;
            }
        }

        const std::vector<quint8> expectedLuma{0, 255, 76, 0, 0, 76};
        if (snapshot->waveform != expectedLuma)
            return false;

        QWidget &canvas = *scopes.layout()->itemAt(0)->widget();
        canvas.setFixedSize(kSmallPanelWidth, 3 * kSmallPanelHeight);
        const Snapshot bright = submit(scopes, solid(133, 75, qRgb(230, 230, 230)));
        if (!bright)
            return false;

        const auto hasTrace = [&] {
            const QImage rendered = renderCanvas(canvas);
            const int panelHeight = rendered.height() / 3;
            const int y = panelHeight + traceRow(230, panelHeight);
            const int x = rendered.width() * 3 / 4;
            return nearRgb(rendered.pixel(x, y), qRgb(220, 220, 220))
                && nearRgb(rendered.pixel(x, y + 1), qRgb(20, 20, 22));
        };
        if (!hasTrace())
            return false;
        canvas.setFixedSize(kSmallPanelWidth + 30, 3 * (kSmallPanelHeight + 14));
        return hasTrace() && scopes.m_snapshot == bright && scopes.m_workerTest->dispatched == 2;
    }

    static bool vectorscopeAndParade()
    {
        LumetriScopes scopes;
        setup(scopes);
        auto *paradeToggle = toggle(scopes, "RGB Parade");
        auto *histogramToggle = toggle(scopes, "Histogram");
        if (!paradeToggle || !histogramToggle)
            return false;
        histogramToggle->setChecked(false);
        paradeToggle->setChecked(true);
        QWidget &canvas = *scopes.layout()->itemAt(0)->widget();
        canvas.setFixedSize(kSmallPanelWidth, 3 * kSmallPanelHeight);

        QImage frame = solid(4, 2, qRgb(128, 128, 128));
        frame.setPixel(1, 0, qRgb(255, 0, 0));
        frame.setPixel(2, 0, qRgb(0, 255, 255));
        frame.setPixel(3, 0, qRgb(64, 96, 160));
        frame.setPixel(3, 1, qRgb(64, 96, 160));
        const Snapshot snapshot = submit(scopes, frame);
        if (!snapshot || !formatIsDensity(snapshot->vectorscope, 256, 256)
            || snapshot->parade.width() != 4 || snapshot->parade.sourceHeight != 2) {
            return false;
        }

        const QImage &vector = snapshot->vectorscope;
        if (alpha(vector, 128, 128) <= 60 || alpha(vector, 99, 0) != 60
            || alpha(vector, 157, 255) != 60 || alpha(vector, 99, 255) != 0
            || alpha(vector, 157, 0) != 0) {
            return false;
        }

        const RgbParadeData referenceData = computeRgbParadeData(frame);
        if (snapshot->parade.channels != referenceData.channels
            || snapshot->parade.sourceHeight != referenceData.sourceHeight) {
            return false;
        }

        const QImage reference = renderRgbParadeImage(referenceData, kSmallPanelWidth, kSmallPanelHeight);
        const QImage rendered = renderCanvas(canvas);
        const int top = 2 * kSmallPanelHeight;
        const int mixedValues[] = {64, 96, 160};
        for (int c = 0; c < 3; ++c) {
            const auto &columns = snapshot->parade.channels[c];
            if (columns[0][128] != 2 || columns[1][c == 0 ? 255 : 0] != 1
                || columns[1][128] != 1 || columns[3][mixedValues[c]] != 2
                || columns[3][mixedValues[c] + 1] != 0) {
                return false;
            }

            const int left = c * kSmallPanelWidth / 3;
            const int right = (c + 1) * kSmallPanelWidth / 3;
            const int x = left + 3 * (right - left) / 4;
            const int y = traceRow(mixedValues[c], kSmallPanelHeight);
            for (const int row : {y - 1, y, y + 1}) {
                if (!nearRgb(rendered.pixel(x, top + row), reference.pixel(x, row)))
                    return false;
            }
        }

        QImage bright = solid(133, 75, qRgb(230, 230, 230));
        if (!submit(scopes, bright))
            return false;
        const QImage solidParade = renderCanvas(canvas);
        const int solidY = top + traceRow(230, kSmallPanelHeight);
        for (int c = 0; c < 3; ++c) {
            const int left = c * kSmallPanelWidth / 3;
            const int right = (c + 1) * kSmallPanelWidth / 3;
            int tracePixels = 0;
            for (int x = left; x < right; ++x)
                tracePixels += isParadeTrace(solidParade.pixel(x, solidY), c);
            if (tracePixels < (right - left) / 4)
                return false;
        }

        // A single sampled column, with a range of bright values, projects to
        // one vertical trace in each panel even when columns and rows collide.
        constexpr int stripeX = 100;
        bright.fill(qRgb(20, 20, 20));
        for (int y = 0; y < bright.height(); ++y)
            bright.setPixel(stripeX, y, qRgb(150 + y, 150 + y, 150 + y));
        if (!submit(scopes, bright))
            return false;
        const QImage stripedParade = renderCanvas(canvas);
        const QRgb backgrounds[] = {qRgb(32, 20, 20), qRgb(20, 30, 22), qRgb(20, 22, 34)};
        for (int c = 0; c < 3; ++c) {
            const int left = c * kSmallPanelWidth / 3;
            const int right = (c + 1) * kSmallPanelWidth / 3;
            const int x = left + stripeX * (right - left) / bright.width();
            for (int y = traceRow(224, kSmallPanelHeight); y <= traceRow(150, kSmallPanelHeight); ++y) {
                if (!isParadeTrace(stripedParade.pixel(x, top + y), c)
                    || !nearRgb(stripedParade.pixel(x + 1, top + y), backgrounds[c])) {
                    return false;
                }
            }
        }
        return true;
    }

    static bool togglesAndVisibility()
    {
        LumetriScopes scopes;
        setup(scopes);
        const QList<QCheckBox *> boxes = scopes.findChildren<QCheckBox *>();
        const char *const names[] = {"Histogram", "Luma Waveform", "Vectorscope", "RGB Parade"};
        if (boxes.size() != 4)
            return false;
        for (int i = 0; i < 4; ++i) {
            if (boxes[i]->text() != QString::fromLatin1(names[i]) || boxes[i]->isChecked() != (i < 3))
                return false;
        }

        scopes.hide();
        scopes.setFrame(solid(2, 2, qRgb(20, 20, 20)));
        if (scopes.m_dispatchTimer.isActive() || scopes.m_worker.joinable())
            return false;
        scopes.show();
        if (!scopes.waitForIdleForTest(kTimeoutMs))
            return false;
        const Snapshot paused = scopes.m_snapshot;
        if (!paused || paused->histogram[0][20] != 4 || !paused->parade.isEmpty())
            return false;

        boxes[3]->setChecked(true);
        if (scopes.m_snapshot || !scopes.waitForIdleForTest(kTimeoutMs)
            || !scopes.m_snapshot || scopes.m_snapshot->serial != paused->serial
            || scopes.m_snapshot->parade.isEmpty()) {
            return false;
        }

        *scopes.m_testNowMs += 100;
        holdWorker(scopes, true);
        scopes.setFrame(solid(2, 2, qRgb(30, 30, 30)));
        scopes.dispatchDue();
        if (!waitForWorker(scopes, &TestState::claimed))
            return false;

        boxes[1]->setChecked(false);
        if (scopes.m_snapshot || !scopes.m_pending || scopes.m_dispatchTimer.isActive())
            return false;

        holdWorker(scopes, false);
        if (!waitForWorker(scopes, &TestState::posted))
            return false;
        holdWorker(scopes, true);
        drainCompletion(scopes);
        if (scopes.m_snapshot || !waitForWorker(scopes, &TestState::claimed))
            return false;

        scopes.hide();
        scopes.setFrame(solid(2, 2, qRgb(40, 40, 40)));
        if (scopes.m_dispatchTimer.isActive())
            return false;
        scopes.show();
        holdWorker(scopes, false);
        if (!waitForWorker(scopes, &TestState::posted))
            return false;
        holdWorker(scopes, true);
        drainCompletion(scopes);
        if (scopes.m_snapshot || !waitForWorker(scopes, &TestState::claimed))
            return false;

        holdWorker(scopes, false);
        if (!scopes.waitForIdleForTest(kTimeoutMs) || !scopes.m_snapshot
            || scopes.m_snapshot->serial != scopes.m_latestSerial
            || scopes.m_snapshot->histogram[0][40] != 4 || !scopes.m_snapshot->waveform.empty()) {
            return false;
        }

        for (auto *box : boxes)
            box->setChecked(false);
        scopes.setFrame(solid(2, 2, qRgb(50, 50, 50)));
        if (scopes.m_snapshot || scopes.m_inFlightGeneration || scopes.m_dispatchTimer.isActive())
            return false;

        boxes[0]->setChecked(true);
        return scopes.waitForIdleForTest(kTimeoutMs) && scopes.m_snapshot
            && scopes.m_snapshot->mask == LumetriScopes::Histogram
            && scopes.m_snapshot->histogram[0][50] == 4;
    }

    static bool emptyAndFormats()
    {
        LumetriScopes scopes;
        setup(scopes);
        auto *parade = toggle(scopes, "RGB Parade");
        if (!parade)
            return false;
        parade->setChecked(true);

        QImage indexed(3, 2, QImage::Format_Indexed8);
        indexed.setColorTable({qRgb(20, 100, 80), qRgb(121, 12, 220)});
        for (int y = 0; y < indexed.height(); ++y) {
            for (int x = 0; x < indexed.width(); ++x)
                indexed.setPixel(x, y, (x + y) % 2);
        }
        QImage gray(3, 2, QImage::Format_Grayscale8);
        gray.fill(84);
        QImage rgba64(3, 2, QImage::Format_RGBA64);
        rgba64.fill(QColor(12, 70, 180, 173));
        rgba64.setPixelColor(2, 1, QColor(200, 190, 80, 80));
        QImage premultiplied(3, 2, QImage::Format_ARGB32_Premultiplied);
        premultiplied.fill(QColor(150, 70, 200, 128));
        premultiplied.setPixelColor(2, 1, QColor(160, 40, 90, 69));

        for (const QImage &frame : {indexed, gray, rgba64, premultiplied}) {
            const Snapshot actual = submit(scopes, frame);
            const Snapshot reference = submit(scopes, frame.convertToFormat(QImage::Format_RGB32));
            if (!sameDensity(actual, reference))
                return false;
        }

        for (const QSize size : {QSize(30000, 1), QSize(1, 30000)}) {
            const Snapshot extreme = submit(scopes, solid(size.width(), size.height(), qRgb(2, 3, 4)));
            const QSize sampled = scopes.m_workerTest->sampleSize;
            if (!extreme || sampled.isEmpty() || sampled.width() * sampled.height() > 10000
                || qMax(sampled.width(), sampled.height()) > 1024
                || qMin(sampled.width(), sampled.height()) != 1
                || extreme->histogram[0][2] != sampled.width() * sampled.height()) {
                return false;
            }
        }

        QImage mutableFrame = solid(4, 2, qRgb(30, 60, 90));
        const Snapshot beforeEdit = submit(scopes, mutableFrame);
        if (!beforeEdit)
            return false;

        *scopes.m_testNowMs += 100;
        holdWorker(scopes, true);
        scopes.setFrame(mutableFrame);
        scopes.dispatchDue();
        if (!waitForWorker(scopes, &TestState::claimed))
            return false;
        mutableFrame.fill(qRgb(200, 210, 220));
        holdWorker(scopes, false);
        if (!scopes.waitForIdleForTest(kTimeoutMs) || !sameDensity(scopes.m_snapshot, beforeEdit))
            return false;

        *scopes.m_testNowMs += 100;
        holdWorker(scopes, true);
        scopes.setFrame(mutableFrame);
        scopes.dispatchDue();
        if (!waitForWorker(scopes, &TestState::claimed))
            return false;
        const quint64 active = scopes.m_inFlightGeneration;
        scopes.setFrame(QImage());
        if (scopes.m_snapshot || !scopes.m_latestFrame.isNull() || scopes.m_pending
            || scopes.m_dispatchTimer.isActive() || scopes.m_generation == active) {
            return false;
        }

        holdWorker(scopes, false);
        if (!scopes.waitForIdleForTest(kTimeoutMs) || scopes.m_snapshot || scopes.m_inFlightGeneration)
            return false;
        if (!submit(scopes, mutableFrame))
            return false;
        scopes.setFrame(QImage(0, 0, QImage::Format_RGB32));
        return !scopes.m_snapshot && scopes.m_latestFrame.isNull() && !scopes.m_pending
            && !scopes.m_dispatchTimer.isActive() && !scopes.m_inFlightGeneration;
    }

    static bool destruction()
    {
        const QImage frame = solid(10, 10, qRgb(30, 60, 90));
        for (int i = 0; i < 12; ++i) {
            auto scopes = std::make_unique<LumetriScopes>();
            setup(*scopes);
            holdWorker(*scopes, true);
            scopes->setFrame(frame);
            scopes->dispatchDue();
            if (!waitForWorker(*scopes, &TestState::claimed))
                return false;

            scopes->setFrame(frame);
            if (!scopes->m_pending)
                return false;
            if (i % 2 != 0) {
                holdWorker(*scopes, false);
                if (!waitForWorker(*scopes, &TestState::posted))
                    return false;
            }

            const auto state = scopes->m_workerTest;
            QPointer<QObject> context(scopes->m_completionContext.get());
            const auto start = std::chrono::steady_clock::now();
            scopes.reset();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            if (context || !state->exited || state->delivered != 0 || state->dispatched != 1
                || state->preparations != (i % 2) || (state->posted != 0) != (i % 2 != 0)
                || elapsed >= std::chrono::milliseconds(kTimeoutMs)) {
                return false;
            }
        }
        return true;
    }
};

int runLumetriScopesAsyncSelftest()
{
    const struct {
        const char *name;
        bool (*run)();
    } gates[] = {
        {"4K ingress", LumetriScopesAsyncTest::ingress},
        {"Burst and trailing frame", LumetriScopesAsyncTest::burst},
        {"Histogram and waveform", LumetriScopesAsyncTest::histogramAndWaveform},
        {"Vectorscope and parade", LumetriScopesAsyncTest::vectorscopeAndParade},
        {"Toggles and visibility", LumetriScopesAsyncTest::togglesAndVisibility},
        {"Empty and odd formats", LumetriScopesAsyncTest::emptyAndFormats},
        {"Destruction", LumetriScopesAsyncTest::destruction},
    };

    int passed = 0;
    int failed = 0;
    int gate = 0;
    for (const auto &entry : gates) {
        const bool ok = entry.run();
        std::printf("[lumetri-scopes-async] G%d %s: %s\n", ++gate, entry.name, ok ? "PASS" : "FAIL");
        ok ? ++passed : ++failed;
    }
    std::printf("[lumetri-scopes-async] summary passed=%d failed=%d\n", passed, failed);
    selftests::reportTally(passed, failed, 0);
    return failed == 0 ? 0 : 1;
}
