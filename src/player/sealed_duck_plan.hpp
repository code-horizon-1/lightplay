#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace lightplay::player::duck {

using Time = std::int64_t;
inline constexpr Time kAttackLead = 250000;
inline constexpr Time kPeakLead = 20000;
inline constexpr Time kRelease = 350000;
inline constexpr Time kClosureQuiet = 410000; // detector 400ms merge gap plus one hop
inline constexpr Time kMaxWireTime = 36000000000LL;
inline constexpr std::size_t kMaxRows = 128;

struct Event {
    Time onset{}, end{}, depthPpb{};
};
struct Row {
    Time begin{}, attack{}, hold{}, end{}, depthPpb{};
    bool operator==(const Row&) const = default;
};
struct Decision {
    Time seal{};
    std::array<Row, kMaxRows> rows{};
    std::size_t count{};
    bool publish{};
};

[[nodiscard]] inline Decision planSealedWindow(
    Time cursor, Time oldSeal, Time requestedSeal, Time observedFrom,
    Time observedUntil, bool atEof, std::span<const Event> events,
    std::span<const Row> prior) noexcept {
    const Decision held{oldSeal};
    if (cursor < 0 || cursor >= oldSeal || requestedSeal <= oldSeal ||
        requestedSeal > kMaxWireTime || requestedSeal-cursor > 20000000 ||
        observedFrom < 0 || observedFrom > std::max<Time>(0,oldSeal-kClosureQuiet-kAttackLead) ||
        observedUntil <= oldSeal || observedUntil > kMaxWireTime ||
        observedUntil-observedFrom > 20000000 ||
        prior.size() > kMaxRows || events.size() > kMaxRows)
        return held;

    Decision decision{std::min(requestedSeal,
        observedUntil-(atEof ? 0 : kAttackLead))};
    for (const auto& r : prior) {
        if (r.begin < oldSeal && r.end > cursor) {
            if (decision.count && (decision.rows[decision.count-1].begin > r.begin ||
                                  decision.rows[decision.count-1].end > r.end))
                return held;
            decision.rows[decision.count++]=r;
        }
    }

    std::array<Row, kMaxRows> additions{};
    std::size_t additionsCount=0;
    Time previousOnset=observedFrom;
    for (const auto& e : events) {
        if (e.onset < previousOnset || e.end <= e.onset || e.end > observedUntil ||
            e.end > kMaxWireTime-kRelease || e.depthPpb < 0 || e.depthPpb > 1000000000)
            return held;
        previousOnset=e.onset;
        if (e.depthPpb==0 || e.end+kRelease<=cursor) continue;
        const Row r{std::max<Time>(0,e.onset-kAttackLead),e.onset-kPeakLead,
                    e.end,e.end+kRelease,e.depthPpb};
        const bool closed=atEof || observedUntil-e.end>=kClosureQuiet;
        if (r.begin >= decision.seal) break;
        if (!closed || r.attack<=r.begin) {
            // We do not know the final gain yet. Never advance into its
            // attack; waiting here is preferable to revising audible PCM.
            decision.seal=std::min(decision.seal,r.begin);
            break;
        }
        bool committed=false;
        for (std::size_t i=0;i<decision.count;++i) {
            const auto& known=decision.rows[i];
            if (known==r) {
                committed=true;
                break;
            }
            // A restarted analysis can begin inside a long known event.
            // A different overlapping observation is never silently added.
            if (r.attack<known.hold && r.hold>known.attack) return held;
        }
        if (committed) continue;
        if (r.begin<oldSeal) return held;
        additions[additionsCount++]=r;
    }
    if (decision.seal<=oldSeal || decision.seal-cursor<250000) return held;
    for (std::size_t i=0;i<additionsCount && additions[i].begin<decision.seal;++i) {
        if (decision.count==kMaxRows) return held;
        const auto& row=additions[i];
        if (decision.count && (decision.rows[decision.count-1].begin>row.begin ||
                              decision.rows[decision.count-1].end>row.end))
            return held;
        decision.rows[decision.count++]=row;
    }
    decision.publish=true;
    return decision;
}

} // namespace lightplay::player::duck
