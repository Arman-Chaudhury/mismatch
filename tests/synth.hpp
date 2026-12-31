// Writes a small random trading day in ITCH 5.0 format, so every command and
// test can run without NASDAQ's data. Executions come from NaiveBook, not
// from the book under test.
#pragma once
#include <zlib.h>

#include <algorithm>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "tape.hpp"

namespace mm {

// The obvious order book: one unsorted list, searched every time.
struct NaiveBook {
    struct O {
        uint64_t ref;
        Side side;
        uint32_t price;
        int32_t left;
    };
    std::vector<O> os;

    O* find(uint64_t ref) {
        for (O& o : os)
            if (o.ref == ref) return &o;
        return nullptr;
    }
    O* front(Side s) {
        O* b = nullptr;
        for (O& o : os) {
            if (o.side != s) continue;
            bool better = b && (s == Side::Buy ? o.price > b->price : o.price < b->price);
            if (!b || better || (o.price == b->price && o.ref < b->ref)) b = &o;
        }
        return b;
    }
    void reduce(uint64_t ref, int32_t q) {
        O* o = find(ref);
        if (o && (o->left -= std::min(q, o->left)) == 0) os.erase(os.begin() + (o - os.data()));
    }
    std::vector<Fill> take(Side taker, uint32_t limit, int64_t qty) {
        std::vector<Fill> fs;
        while (qty > 0) {
            O* o = front(opposite(taker));
            if (!o || (taker == Side::Buy ? o->price > limit : o->price < limit)) break;
            int32_t q = int32_t(std::min<int64_t>(qty, o->left));
            fs.push_back({o->ref, o->price, q});
            qty -= q;
            reduce(o->ref, q);
        }
        return fs;
    }
};

class SynthFeed {
   public:
    // n messages for symbol TEST between 9:30 and 16:00.
    static void write(const std::string& path, int n, uint32_t seed) {
        SynthFeed f;
        f.run(n, seed);
        gzFile g = gzopen(path.c_str(), "wb");
        if (!g || gzwrite(g, f.out_.data(), unsigned(f.out_.size())) != int(f.out_.size()) || gzclose(g) != Z_OK)
            throw std::runtime_error("cannot write " + path);
    }

   private:
    static constexpr uint64_t kSec = 1'000'000'000ull, kOpen = 34'200 * kSec, kClose = 57'600 * kSec;

    void put(uint64_t v, int n) {
        for (int i = n - 1; i >= 0; i--) out_.push_back(uint8_t(v >> (8 * i)));
    }
    void head(char type, int len, uint64_t ts) {
        put(uint64_t(len), 2), put(uint64_t(type), 1), put(7, 2), put(0, 2), put(ts, 6);
    }
    void text(const char* s) { out_.insert(out_.end(), s, s + 8); }
    void system(char code, uint64_t ts) { head('S', 12, ts), put(uint64_t(code), 1); }

    void run(int n, uint32_t seed) {
        std::mt19937 rng(seed);
        auto r = [&](int lo, int hi) { return lo + int(rng() % uint32_t(hi - lo + 1)); };
        head('R', 39, 0), text("TEST    ");
        out_.resize(out_.size() + 20);
        system('Q', kOpen);
        NaiveBook b;
        uint64_t next = 1;
        int mid = 1'000'000;  // $100.00
        for (int i = 0; i < n; i++) {
            const uint64_t ts = kOpen + (kClose - kOpen) * uint64_t(i) / uint64_t(n);
            if (r(0, 9) == 0) mid += 100 * r(-1, 1);
            const int what = b.os.size() < 40 ? 0 : b.os.size() > 300 ? 60 : r(0, 99);  // 60 deletes
            if (what < 48) {
                Side s = r(0, 1) ? Side::Buy : Side::Sell;
                add(b, ts, ++next, s, passive(b, s, mid, r(1, 12)), 100 * r(1, 5));
            } else if (what < 78) {
                uint64_t ref = b.os[size_t(r(0, int(b.os.size()) - 1))].ref;
                head('D', 19, ts), put(ref, 8);
                b.reduce(ref, INT32_MAX);
            } else if (what < 82) {
                auto& o = b.os[size_t(r(0, int(b.os.size()) - 1))];
                if (o.left < 2) continue;
                int32_t q = r(1, o.left - 1);
                head('X', 23, ts), put(o.ref, 8), put(uint64_t(q), 4);
                b.reduce(o.ref, q);
            } else if (what < 90) {
                auto o = b.os[size_t(r(0, int(b.os.size()) - 1))];
                b.reduce(o.ref, INT32_MAX);
                uint32_t px = passive(b, o.side, mid, r(1, 12));
                int32_t q = 100 * r(1, 5);
                head('U', 35, ts), put(o.ref, 8), put(++next, 8), put(uint64_t(q), 4), put(px, 4);
                b.os.push_back({next, o.side, px, q});
            } else {
                Side s = r(0, 1) ? Side::Buy : Side::Sell;
                for (const Fill& f : b.take(s, s == Side::Buy ? UINT32_MAX : 0, 50 * r(1, 16)))
                    head('E', 31, ts), put(f.ref, 8), put(uint64_t(f.qty), 4), put(1, 8);
            }
        }
        system('M', kClose);
    }
    void add(NaiveBook& b, uint64_t ts, uint64_t ref, Side s, uint32_t px, int32_t q) {
        head('A', 36, ts), put(ref, 8), put(s == Side::Buy ? 'B' : 'S', 1), put(uint64_t(q), 4), text("TEST    "), put(px, 4);
        b.os.push_back({ref, s, px, q});
    }
    // A price on this side that does not cross the other.
    static uint32_t passive(NaiveBook& b, Side s, int mid, int ticks) {
        int px = s == Side::Buy ? mid - 100 * ticks : mid + 100 * ticks;
        if (auto* o = b.front(opposite(s)))
            px = s == Side::Buy ? std::min(px, int(o->price) - 100) : std::max(px, int(o->price) + 100);
        return uint32_t(px);
    }

    std::vector<uint8_t> out_;
};

}  // namespace mm
