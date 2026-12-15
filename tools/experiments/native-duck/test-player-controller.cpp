#include "../../../src/player/live_duck_controller.hpp"
#include <cstdlib>
#include <iostream>

using namespace lightplay::player::experimental;
using O = LiveDuckController::Outcome;
#define CHECK(x) do { if (!(x)) { std::cerr << "Failed line " << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
struct Fake final : DuckPort {
    int holds = 0, stops = 0, publications = 0, starts = 0;
    bool canHold = true, canStart = true, canPublish = true, badAck = false;
    std::uint64_t armed = 0;
    std::optional<DuckReceipt> receipt = DuckReceipt{0,0,3000000};
    bool pauseAndMute() override { ++holds; return canHold; }
    void stopAndFlush() override { ++stops; armed = 0; }
    bool sameArmedGraph(std::uint64_t generation) override { return armed == generation; }
    std::optional<DuckReceipt> readDuckReceipt() override { return receipt; }
    bool publishDuck(std::int64_t seq, std::int64_t until) override {
        ++publications;
        if (!canPublish || !receipt) return false;
        if (!badAck) receipt = DuckReceipt{seq,receipt->nextUs,until};
        return true;
    }
    bool resumeProtected() override { ++starts; return canStart; }
};
static std::uint64_t arm(Fake& f, LiveDuckController& c) {
    auto ticket = c.retire();
    CHECK(ticket.has_value());
    f.armed = *ticket;
    f.receipt = DuckReceipt{0,0,3000000};
    CHECK(c.resume(*ticket,3000000) == O::applied);
    return *ticket;
}
int main() {
    Fake f;
    LiveDuckController c(f);
    auto g = arm(f,c);
    f.receipt->nextUs = 1700000;
    CHECK(c.publish(g,1,5000000) == O::applied);
    CHECK(c.publish(g,1,5000000) == O::ignoredStale);
    CHECK(f.publications == 1);
    auto old = g;
    g = arm(f,c); // seek/cancel/open retire old timeline before accepting new work
    CHECK(c.publish(old,2,6000000) == O::ignoredStale);
    CHECK(c.resume(old,3000000) == O::ignoredStale);
    CHECK(f.publications == 1);
    f.receipt->nextUs = 2800000;
    CHECK(c.publish(g,1,5500000) == O::held);
    CHECK(f.publications == 1);
    CHECK(c.publish(g,1,5500000) == O::ignoredStale);
    g = arm(f,c);
    f.badAck = true;
    CHECK(c.publish(g,1,5500000) == O::held);
    CHECK(f.publications == 2);
    f.badAck = false;
    g = arm(f,c);
    f.armed = g+1;
    CHECK(c.publish(g,1,5500000) == O::held);
    CHECK(f.publications == 2);
    g = arm(f,c);
    CHECK(c.publish(g,2,5500000) == O::held);
    CHECK(f.publications == 2);
    g = arm(f,c);
    f.receipt.reset();
    CHECK(c.publish(g,1,5500000) == O::held);
    g = arm(f,c);
    f.canHold = false;
    CHECK(!c.retire());
    CHECK(f.stops == 1);
    CHECK(c.publish(g,1,5500000) == O::ignoredStale);
    f.canHold = true;
    f.canStart = false;
    const auto next = c.retire();
    CHECK(next);
    f.armed = *next;
    f.receipt = DuckReceipt{0,0,3000000};
    CHECK(c.resume(*next,3000000) == O::held);
    CHECK(c.publish(*next,1,5500000) == O::ignoredStale);
    std::cout << "PLAYER_DUCK_GATE_PASS stale seek/cancel, deadline, sequence, graph, acknowledgement, readback, hold and resume failures\n";
}
