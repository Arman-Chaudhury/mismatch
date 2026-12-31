// What-if worlds: the same day, plus orders that were never sent.
#pragma once
#include <memory_resource>
#include <span>
#include <vector>

#include "book.hpp"
#include "replay.hpp"
#include "tape.hpp"

namespace mm {

// The real day, recorded after every event so a what-if world can be
// compared with it at any point.
struct Baseline {
    struct Point {
        uint64_t hash;
        Quote bid, ask;
        Cost take;        // what the event traded, if it was a Take
        uint64_t newest;  // highest order reference seen so far
    };
    std::pmr::vector<Point> at;  // at[i] is the state after events[i]
};
Baseline record_baseline(const Tape& t);

// Something we do that nobody really did.
struct Injection {
    enum What : uint8_t {
        Take,    // trade qty shares now, at whatever price the book offers
        Rest,    // wait in line at price, behind everyone already there
        Cancel,  // withdraw every order of ours that is still waiting
    };
    uint64_t ts;
    Side side;
    int32_t qty;
    What what = Take;
    uint32_t price = 0;
};

// Plain data, so a child process can leave it in shared memory.
struct Outcome {
    Cost bought, sold;          // our own fills
    int64_t short_qty;          // shares we tried to take that the book did not have
    uint64_t first_fill_ts;     // when an order of ours first traded; 0 if never
    uint32_t takers_changed;    // later incoming orders with a different fill
    int64_t others_extra;       // extra paid (or less received) by later incoming orders that still filled fully
    int64_t others_unfilled;    // shares later incoming orders wanted, got in the real day, and did not get here
    uint32_t crossing_adds;     // resting orders that traded on arrival here
    uint64_t price_off_ns;      // total time the best bid or ask price differed from the real day
    uint64_t healed_ts;         // when the book became identical to the real one for good; 0 if not by the close
    uint64_t events;            // events replayed
};

// Index of the first event after ts; the state "at ts" is after all events
// up to and including it.
size_t first_event_after(const Tape& t, uint64_t ts);

// Runs a what-if world from start, which must be the real book just before
// events[from]. Orders must be sorted by time and none may precede it.
//
// Stops as soon as the book equals the real one with no orders of ours
// left. Every later event would then do the same thing in both worlds, so
// stopping changes no result; run_to_close skips the shortcut to test that.
Outcome run_world(const Tape& t, const Baseline& base, Book start, size_t from, std::span<const Injection> orders,
                  const Rules& rules, bool run_to_close = false);

}  // namespace mm
