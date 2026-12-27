#pragma once

#include "AudibleClockTracker.h"
#include <algorithm>
#include <optional>

namespace playback::preroll {

constexpr int targetFrames = 2048;
constexpr int windowUs = (targetFrames * 1000 + 47) / 48;
constexpr int passLimit = 6;
constexpr int64_t budgetNs = 20'000'000LL;

enum class Result { Ready, NotNeeded, PartialTimeout, Cancelled };

struct Input {
    int64_t startUs, endUs, ringUs;
    int frames;
    bool audible = true;
    bool seekPending = false;
    bool ptsKnown = true;
    bool fullDrop = false;
    bool eof = false;
    bool supported = true;
};

struct Window {
    bool active = false;
    bool complete = true;
    bool blocked = false;

    // Returns true only for entries that can benefit from a priority refill.
    bool add(int64_t cursor, const Input &in)
    {
        if (!in.audible || in.endUs <= cursor || in.startUs >= in.endUs) return false;
        const auto start = std::max(cursor, in.startUs);
        // Count sample instants strictly before the exclusive boundary.
        const auto offset = [cursor](int64_t us) {
            const auto delta = uint64_t(us) - uint64_t(cursor);
            return delta >= windowUs ? targetFrames : int((delta * 48 + 999) / 1000);
        };
        const int needed = offset(in.endUs) - offset(start);
        if (needed <= 0) return false;
        active |= start == cursor;
        if (!in.supported) {
            complete = false;
            blocked = true;
            return false;
        }
        if (!in.seekPending && in.ptsKnown) {
            // Mirror readData's whole-frame late drop. Only the remaining
            // contiguous suffix may count toward this input's own target.
            const auto late = start > in.ringUs ? uint64_t(start) - uint64_t(in.ringUs) : 0;
            // More than a second exceeds even the entire 64 KiB ring.
            if (late > 1'000'000) {
                complete = false;
                blocked = true;
                return false;
            }
            const auto drop = (in.fullDrop ? late : std::min<uint64_t>(late, 2000)) * 48 / 1000;
            const auto aligned = in.ringUs + int64_t(drop * 1000 / 48);
            if (!AudibleClockTracker::isRingAlignedForSync(aligned, start)) {
                blocked = true;
            } else if (in.frames >= int(drop) + needed) {
                return false;
            }
        }
        complete = false;
        blocked |= !in.seekPending && (in.eof || (!in.ptsKnown && in.frames > 0));
        return !blocked;
    }
};

struct Request {
    uint64_t id;
    int64_t beganNs;
    int passes = passLimit;
    int64_t budget = budgetNs;

    int64_t remaining(int64_t now) const
    {
        const auto limit = std::min(budget, budgetNs);
        const auto elapsed = uint64_t(now) - uint64_t(beganNs);
        return limit <= 0 || elapsed >= uint64_t(limit) ? 0 : limit - int64_t(elapsed);
    }

    // nullopt authorizes exactly one more pass.
    std::optional<Result> decide(uint64_t current, int64_t now, int done,
                                 Window w, bool progress = true) const
    {
        if (current != id) return Result::Cancelled;
        if (budget <= 0 || passes <= 0 || !w.active) return Result::NotNeeded;
        if (done && !remaining(now)) return Result::PartialTimeout;
        if (w.complete) return Result::Ready;
        if (w.blocked || !progress || done >= std::min(passes, passLimit) || !remaining(now))
            return Result::PartialTimeout;
        return std::nullopt;
    }

    bool canStart(uint64_t pending, bool workerReleased) const
    {
        return id != 0 && id == pending && workerReleased;
    }
};

} // namespace playback::preroll
