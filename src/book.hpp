// A limit order book that ranks orders the way NASDAQ does: best price
// first, then lowest order reference number. NASDAQ assigns references when
// it receives an order, so this is receipt order, which is not always the
// order in which the feed publishes them.
//
// All state lives in a few flat arrays linked by index, not pointers, so
// copying a Book is a handful of memcpys and a copy is independent at once.
#pragma once
#include <cstdint>
#include <vector>

#include "tape.hpp"

namespace bf {

struct Quote {
    uint32_t price = 0;
    int64_t qty = 0;  // 0 means that side is empty
    bool operator==(const Quote&) const = default;
};

struct Cost {
    int64_t qty = 0;
    int64_t notional = 0;  // sum of price * shares, in 1/10000 dollars
    bool operator==(const Cost&) const = default;
};

// Open-addressing map from order reference to slot. Linear probing with
// backward-shift deletion, so there are no tombstones to accumulate.
class RefMap {
   public:
    RefMap() : keys_(1024), vals_(1024) {}
    int32_t find(uint64_t k) const {
        for (size_t i = home(k);; i = (i + 1) & mask()) {
            if (keys_[i] == k) return vals_[i];
            if (keys_[i] == 0) return -1;
        }
    }
    void insert(uint64_t k, int32_t v) {
        if (++n_ * 2 > keys_.size()) grow();
        put(k, v);
    }
    void erase(uint64_t k);
    size_t size() const { return n_; }
    size_t bytes() const { return keys_.size() * (sizeof(uint64_t) + sizeof(int32_t)); }

   private:
    size_t mask() const { return keys_.size() - 1; }
    size_t home(uint64_t k) const { return (k * 0x9E3779B97F4A7C15ull >> 20) & mask(); }
    void put(uint64_t k, int32_t v) {
        size_t i = home(k);
        while (keys_[i]) i = (i + 1) & mask();
        keys_[i] = k;
        vals_[i] = v;
    }
    void grow();

    std::vector<uint64_t> keys_;  // 0 is empty; NASDAQ references start above 0
    std::vector<int32_t> vals_;
    size_t n_ = 0;
};

class Book {
   public:
    // Rests an order without matching. ref must be new and nonzero.
    void rest(uint64_t ref, Side side, uint32_t price, int32_t qty);

    // Trades up to qty against the other side, at limit or better. Appends
    // to out if given.
    Cost take(Side taker, uint32_t limit, int64_t qty, std::vector<Fill>* out = nullptr);

    // What take would cost, without changing anything.
    Cost price_of(Side taker, uint32_t limit, int64_t qty) const;

    // Shares left in an order; 0 if it is not on the book.
    int32_t left(uint64_t ref) const;

    // Removes up to qty shares, keeping the order's place in line. Returns
    // the number removed; 0 if the order is not on the book.
    int32_t reduce(uint64_t ref, int32_t qty);

    Quote best(Side side) const;
    size_t orders() const { return refs_.size(); }
    size_t bytes() const {  // what copying this book copies
        return nodes_.size() * sizeof(Node) + free_.size() * sizeof(int32_t) + (bids_.size() + asks_.size()) * sizeof(Level) + refs_.bytes();
    }

    // Changes whenever the book does, and is equal for equal books. Rank
    // depends only on price and reference, so the set of (order, shares
    // left) is the whole state, and a sum of one hash per order captures it.
    uint64_t hash() const { return hash_; }

    // Every resting order in priority order, for tests.
    std::vector<Fill> dump(Side side) const;

   private:
    struct Node {
        uint64_t ref;
        uint32_t price;
        int32_t left;
        int32_t prev, next;
        Side side;
    };
    struct Level {
        uint32_t price;
        int32_t head, tail;
        int64_t qty;
    };
    using Levels = std::vector<Level>;  // worst price first, best at the back

    Levels& levels(Side s) { return s == Side::Buy ? bids_ : asks_; }
    const Levels& levels(Side s) const { return s == Side::Buy ? bids_ : asks_; }
    Levels::iterator locate(Side s, uint32_t price);
    void unlink(int32_t i, Level& l);

    std::vector<Node> nodes_;
    std::vector<int32_t> free_;
    Levels bids_, asks_;
    RefMap refs_;
    uint64_t hash_ = 0;
};

// True if a taker on this side with this limit would accept this price.
inline bool crosses(Side taker, uint32_t limit, uint32_t price) {
    return taker == Side::Buy ? price <= limit : price >= limit;
}
inline uint32_t any_price(Side taker) { return taker == Side::Buy ? UINT32_MAX : 0; }

}  // namespace bf
