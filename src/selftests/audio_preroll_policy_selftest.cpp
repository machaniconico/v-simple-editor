#include "playback/AudioPrerollPolicy.h"

#include <QDebug>
#include <limits>

int runAudioPrerollPolicySelftest()
{
    using namespace playback::preroll;
    int failures = 0;
    const auto check = [&](bool ok, const char *name) {
        if (!ok) {
            qCritical() << "audio-preroll-policy:" << name;
            ++failures;
        }
    };
    constexpr int64_t cursor = 100'000;
    const Input full{0, 200'000, cursor, targetFrames};
    const Request request{7, 0};
    using Decision = std::optional<Result>;
    constexpr auto partial = Result::PartialTimeout;
    constexpr auto skip = Result::NotNeeded;
    constexpr auto ready = Result::Ready;
    struct Case {
        const char *name;
        std::initializer_list<Input> inputs;
        Decision expected;
    };
    check(playback::AudibleClockTracker::hasOutput(false, 1.0, 0.0, true),
          "automated zero remains audible");
    const Case cases[] = {
        {"empty", {}, skip},
        {"muted", {{0, 200'000, 0, 0, false}}, skip},
        {"gap even with lookahead", {{101'000, 300'000, 101'000, 4096}}, skip},
        {"exclusive end", {{0, cursor, cursor, 0}}, skip},
        {"full", {full}, ready},
        {"short", {{0, cursor + 1000, cursor, 48}}, ready},
        {"short missing last", {{0, cursor + 1000, cursor, 47}}, std::nullopt},
        {"overlap", {{0, 200'000, cursor, 4096}, {0, 200'000, cursor, 2047}}, std::nullopt},
        {"lookahead cannot substitute", {{0, 200'000, cursor, 0}, {110'000, 200'000, 110'000, 4096}}, std::nullopt},
        {"cut", {{0, 110'000, cursor, 480}, {110'000, 200'000, 110'000, 1568}}, ready},
        {"seek pending", {{0, 200'000, cursor, 4096, true, true}}, std::nullopt},
        {"unknown PTS", {{0, 200'000, cursor, 4096, true, false, false}}, partial},
        {"stale PTS", {{0, 200'000, 90'000, 4096}}, partial},
        {"late prefix", {{0, 200'000, 90'000, 2048, true, false, true, true}}, std::nullopt},
        {"late suffix", {{0, 200'000, 90'000, 2528, true, false, true, true}}, ready},
        {"future", {{0, 200'000, 110'000, 4096}}, partial},
        {"EOF", {{0, 200'000, cursor, 2047, true, false, true, false, true}}, partial},
        {"unproven mapping", {{0, 200'000, cursor, 4096, true, false, true, false, false, false}}, partial},
        {"extreme PTS", {{0, 200'000, std::numeric_limits<int64_t>::min(), 4096}}, partial},
    };
    for (const auto &test : cases) {
        Window w;
        for (const auto &in : test.inputs) w.add(cursor, in);
        check(request.decide(7, 0, 0, w) == test.expected, test.name);
    }
    Window missing;
    missing.add(cursor, {0, 200'000, cursor, 0});
    for (int invalid : {0, -1}) {
        check(Request{7, 0, 6, invalid}.decide(7, 0, 0, missing) == skip, "budget");
        check(Request{7, 0, invalid}.decide(7, 0, 0, missing) == skip, "passes");
    }
    for (const auto time : {budgetNs - 1, budgetNs, budgetNs + 1}) {
        check(request.decide(7, time, 0, missing).has_value() == (time >= budgetNs), "deadline");
    }
    for (int limit : {1, 6, 7}) {
        int passes = 0;
        Request r{7, 0, limit};
        while (passes < 8 && !r.decide(7, passes, passes, missing)) ++passes;
        check(passes == std::min(6, limit), "pass cap");
    }
    Window filled;
    filled.add(cursor, full);
    check(request.decide(7, budgetNs, 1, filled) == partial, "pass finished late");
    check(request.decide(7, 1, 6, filled) == ready, "sixth pass filled");
    check(request.decide(7, 1, 1, missing, false) == partial, "no progress");
    check(request.decide(8, 1, 1, missing) == Result::Cancelled, "generation");
    uint64_t pending = 7;
    int starts = 0;
    const auto deliver = [&](bool released) {
        if (request.canStart(pending, released)) {
            pending = 0;
            ++starts;
        }
    };
    check(request.decide(7, 25'000'000, 1, missing) == partial, "slow pass");
    deliver(false);
    check(starts == 0, "I/O outstanding");
    deliver(true);
    deliver(true);
    pending = 8;
    deliver(true);
    check(starts == 1, "duplicate and superseded completion");
    qInfo() << "audio-preroll-policy failures" << failures;
    return failures ? 1 : 0;
}
