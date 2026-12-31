// Applying a tape to a book, and proving the replay is exact.
#pragma once
#include <string>

#include "book.hpp"
#include "tape.hpp"

namespace bf {

// The feed does not say everything about what traders wanted. When the
// replayed book differs from the real one, two things must be assumed.
struct Rules {
    // How far would an incoming order have chased the price? false: no
    // further than the worst price it really paid. true: as far as needed.
    bool chase = false;
    // If a trader replaces an order that has already been fully bought in
    // this world, what happens? false: the exchange rejects the replace, so
    // the trader is gone. true: the new order is placed anyway.
    bool requote = false;
};

// Applies one event. Returns what it traded, which is nonzero for Take and
// for an added order that crosses.
Cost apply(Book& b, const Event& e, const Rules& r, std::vector<Fill>* out = nullptr);

struct VerifyResult {
    uint64_t takes = 0, executions = 0;
    uint64_t wrong_takes = 0;    // fills differ from NASDAQ's in any way
    uint64_t wrong_books = 0;    // best bid or ask differs from the shadow book
    uint64_t crossing_adds = 0;  // add would have traded on arrival
    uint64_t resting_at_end = 0;
    std::string first_problem;
    bool ok() const { return !wrong_takes && !wrong_books && !crossing_adds; }
};

// Replays the unmodified tape. Every incoming order must produce exactly the
// fills NASDAQ reported, in the same sequence, and the best bid and ask must
// match a second book that is built from the reported fills with no matching
// logic, after every event.
VerifyResult verify(const Tape& t);

}  // namespace bf
