// The tape is one symbol's trading day, rewritten from "what happened" into
// "what people sent", so it can be replayed into a book that differs from
// the real one.
//
// Adds, cancels, deletes and replaces are already instructions. Executions
// are not: the feed reports which resting orders were hit, never the order
// that hit them. Consecutive executions with the same timestamp on the same
// side are folded back into one incoming (taker) order, with the total size
// and, as its price limit, the worst price it is known to have paid.
#pragma once
#include <cstdint>
#include <memory_resource>
#include <string>
#include <vector>

namespace mm {

enum class Side : uint8_t { Buy, Sell };
inline Side opposite(Side s) { return s == Side::Buy ? Side::Sell : Side::Buy; }

enum class Kind : uint8_t {
    Add,      // rest qty at price
    Reduce,   // cancel qty shares, or an auction execution
    Delete,   // cancel the whole order
    Replace,  // cancel ref, add ref2 with a new price and size
    Take,     // incoming order that traded: qty shares, no worse than price
};

// Order references from the feed are doubled when loaded, so every real one is
// even and an order of ours can take the odd number right after the newest.
struct Event {
    uint64_t ts;    // nanoseconds since midnight
    uint64_t ref;
    uint64_t ref2;  // Replace: the new order. Take: index of its first fill.
    uint32_t price;
    int32_t qty;
    int32_t left;   // Replace: shares the old order really had. Take: number of fills.
    Kind kind;
    Side side;      // for Take, the side of the incoming order
};

struct Fill {
    uint64_t ref;
    uint32_t price;
    int32_t qty;
    bool operator==(const Fill&) const = default;
};

struct Tape {
    std::string symbol;
    // The memory they live in can be chosen: see SharedMemory in runner.hpp.
    std::pmr::vector<Event> events;
    std::pmr::vector<Fill> fills;  // what NASDAQ reported, for checking
    uint64_t messages = 0;    // feed messages for this symbol
    uint64_t open = 0, close = 0;
};

// Reads a gzipped (or plain) ITCH 5.0 file. Throws std::runtime_error on a
// torn or malformed file, or if the symbol is not in it.
Tape load_tape(const std::string& path, const std::string& symbol);

}  // namespace mm
