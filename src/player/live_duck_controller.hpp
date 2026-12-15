#pragma once
#include <cstdint>
#include <limits>
#include <optional>

namespace lightplay::player::experimental {
struct DuckReceipt {
    std::int64_t sequence, nextUs, sealUs;
};

// Control-thread only. The real adapter must prevent normal play/seek/stop
// callbacks from bypassing this gate. Never changes independent ceiling settings.
struct DuckPort {
    virtual ~DuckPort() = default;
    virtual bool pauseAndMute() = 0;  // true only on acknowledged protection
    virtual void stopAndFlush() = 0;   // fallback; never auto-resume on error
    virtual bool sameArmedGraph(std::uint64_t generation) = 0;
    virtual std::optional<DuckReceipt> readDuckReceipt() = 0;
    virtual bool publishDuck(std::int64_t seq, std::int64_t sealUs) = 0;
    virtual bool resumeProtected() = 0; // adapter handles the user's mute state
};

class LiveDuckController {
public:
    enum class Outcome { applied, ignoredStale, held };
    explicit LiveDuckController(DuckPort& port) : port_(port) {}

    // Also called before seek, cancel, stop, source change, graph rebuild.
    // Invalidate old jobs *before* any adapter operation.
    [[nodiscard]] std::optional<std::uint64_t> retire() {
        active_ = false;
        ready_ = false;
        if (generation_ == std::numeric_limits<std::uint64_t>::max()) {
            port_.stopAndFlush();
            return std::nullopt;
        }
        ++generation_;
        if (!port_.pauseAndMute()) {
            port_.stopAndFlush();
            return std::nullopt;
        }
        ready_ = true;
        return generation_;
    }

    // Caller has installed a *fresh* graph under the hold and observed its
    // creation barrier. A receipt with plausible numbers alone is not proof
    // of graph identity. No resuming until both checks succeed.
    Outcome resume(std::uint64_t ticket, std::int64_t initialSealUs) {
        if (ticket != generation_) return Outcome::ignoredStale;
        if (!ready_ || active_ || !port_.sameArmedGraph(ticket)) return hold();
        const auto r = port_.readDuckReceipt();
        if (!valid(r) || r->sequence != 0 || r->sealUs != initialSealUs)
            return hold();
        if (!port_.resumeProtected()) return hold();
        receipt_ = *r;
        active_ = true;
        return Outcome::applied;
    }

    // Advance the local published plan only after an exact native receipt.
    // The adapter supplies the immutable bounded window payload for this job.
    Outcome publish(std::uint64_t ticket, std::int64_t seq, std::int64_t until) {
        if (ticket != generation_ || !active_) return Outcome::ignoredStale;
        if (seq <= receipt_.sequence) return Outcome::ignoredStale;
        if (receipt_.sequence == std::numeric_limits<std::int64_t>::max() ||
            seq != receipt_.sequence + 1 || until <= receipt_.sealUs)
            return hold();
        if (!port_.sameArmedGraph(ticket)) return hold();
        const auto before = port_.readDuckReceipt();
        if (!valid(before) || before->sequence != receipt_.sequence ||
            before->sealUs != receipt_.sealUs || before->nextUs < receipt_.nextUs)
            return hold();
        if (until - before->nextUs > maxWindowUs || !port_.publishDuck(seq, until))
            return hold();
        const auto after = port_.readDuckReceipt();
        if (!port_.sameArmedGraph(ticket) || !valid(after) ||
            after->sequence != seq || after->sealUs != until ||
            after->nextUs < before->nextUs)
            return hold();
        receipt_ = *after;
        return Outcome::applied;
    }

private:
    static constexpr std::int64_t leadUs = 250000; // trial threshold, not UX promise
    static constexpr std::int64_t maxWindowUs = 20000000;
    static bool valid(const std::optional<DuckReceipt>& r) {
        return r && r->sequence >= 0 && r->nextUs >= 0 && r->sealUs >= r->nextUs &&
               r->sealUs - r->nextUs >= leadUs;
    }
    Outcome hold() {
        static_cast<void>(retire());
        ready_ = false;
        return Outcome::held;
    }
    DuckPort& port_;
    std::uint64_t generation_ = 0;
    bool ready_ = false, active_ = false;
    DuckReceipt receipt_{};
};
}
