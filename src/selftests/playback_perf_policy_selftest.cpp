#include "playback/PlaybackPerfPolicy.h"
#include <QDebug>

int runPlaybackPerfPolicySelftest()
{
    using Policy = playback::PlaybackPerfPolicy;
    using Direct = Policy::Direct;
    using Canvas = Policy::Canvas;
#define CHECK_POLICY(expr) do { if (!(expr)) { \
    qCritical() << "playback-perf-policy failed" << __LINE__ << #expr; return 1; \
} } while (false)
    const Canvas play{true};
    for (QSize size : {QSize(1920,1080), QSize(3840,2160), QSize(1080,1920),
                       QSize(1919,1079), QSize(0,1), QSize(1,0), QSize(1,1), QSize()}) {
        for (int base : {1,2,4,8}) {
            for (int adaptive : {1,2,4}) {
                const QSize expected = size.isEmpty() ? size :
                    QSize(qMax(2, size.width()/base/adaptive), qMax(2, size.height()/base/adaptive));
                CHECK_POLICY(Policy::canvas(size, play, base, adaptive).size == expected);
                CHECK_POLICY(Policy::canvas(size, {}, base, adaptive).size == size);
            }
        }
    }
    const QSize hd(1920,1080), uhd(3840,2160);
    const QSize odd(1919,1079);
    const auto reduced = Policy::canvas(uhd, play, 2, 1, &hd);
    CHECK_POLICY(reduced.size == hd && reduced.divisor == 2);
    CHECK_POLICY(Policy::canvas(uhd, play, 2, 1, &odd).size == uhd);
    CHECK_POLICY(Policy::canvas(odd, play, 2, 1, &odd).divisor == 1);
    const Direct valid{play, uhd, hd, uhd, hd, 1, true, true, true, true, true};
    CHECK_POLICY(Policy::canDirect(valid));
    for (auto flag : {&Canvas::text, &Canvas::matte, &Canvas::hdr, &Canvas::pixelDependent}) {
        auto d = valid;
        d.canvas.*flag = true;
        CHECK_POLICY(!Policy::canDirect(d));
        CHECK_POLICY(Policy::canvas(uhd, d.canvas, 2, 4).size == uhd);
    }
    for (auto flag : {&Direct::forward, &Direct::primaryV1, &Direct::opaqueRgb,
                      &Direct::squarePixels, &Direct::identity, &Direct::transition,
                      &Direct::keyed, &Direct::effects, &Direct::fitContain, &Direct::fitCover}) {
        auto d = valid;
        d.*flag = !(d.*flag);
        CHECK_POLICY(!Policy::canDirect(d));
    }
    for (auto field : {&Direct::source, &Direct::decoded, &Direct::output, &Direct::target}) {
        auto d = valid;
        d.*field = QSize(3839,2160);
        CHECK_POLICY(!Policy::canDirect(d));
    }
    auto d = valid;
    d.target = uhd;
    CHECK_POLICY(!Policy::canDirect(d));
    d = valid;
    d.canvas.playback = false;
    CHECK_POLICY(!Policy::canDirect(d));
    for (int count : {0,2,3}) {
        d = valid;
        d.activeCount = count;
        CHECK_POLICY(!Policy::canDirect(d));
    }
    qInfo() << "playback-perf-policy PASS";
    return 0;
#undef CHECK_POLICY
}
