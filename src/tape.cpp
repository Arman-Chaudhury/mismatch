#include "tape.hpp"

#include <zlib.h>

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <unordered_map>

namespace bf {
namespace {

uint64_t be(const uint8_t* p, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n; i++) v = v << 8 | p[i];
    return v;
}

size_t want_len(uint8_t type) {
    switch (type) {
        case 'S': return 12;
        case 'R': return 39;
        case 'A': return 36;
        case 'F': return 40;
        case 'E': return 31;
        case 'C': return 36;
        case 'X': return 23;
        case 'D': return 19;
        case 'U': return 35;
        default: return 0;  // framed but not decoded
    }
}

struct Live {
    Side side;
    uint32_t price;
    int32_t left;
};

class Builder {
   public:
    explicit Builder(Tape& t) : t_(t) {}

    void apply(const uint8_t* m) {
        const uint64_t ts = be(m + 5, 6);
        const uint64_t ref = 2 * be(m + 11, 8);
        switch (m[0]) {
            case 'A':
            case 'F': {
                Side s = m[19] == 'B' ? Side::Buy : Side::Sell;
                add(ts, ref, s, uint32_t(be(m + 32, 4)), int32_t(be(m + 20, 4)));
                break;
            }
            case 'E': execute(ts, ref, int32_t(be(m + 19, 4))); break;
            case 'C':  // executed away from its own price: an auction, not matching
            case 'X': {
                Live& o = find(ref);
                int32_t q = int32_t(be(m + 19, 4));
                push({ts, ref, 0, o.price, q, 0, Kind::Reduce, o.side});
                shrink(ref, o, q);
                break;
            }
            case 'D': {
                Live& o = find(ref);
                push({ts, ref, 0, o.price, o.left, 0, Kind::Delete, o.side});
                live_.erase(ref);
                break;
            }
            case 'U': {
                Live o = find(ref);
                uint64_t ref2 = 2 * be(m + 19, 8);
                int32_t q = int32_t(be(m + 27, 4));
                uint32_t px = uint32_t(be(m + 31, 4));
                push({ts, ref, ref2, px, q, o.left, Kind::Replace, o.side});
                live_.erase(ref);
                live_[ref2] = {o.side, px, q};
                break;
            }
            default: break;  // hidden trades, crosses, halts: no displayed-book change
        }
    }

   private:
    Live& find(uint64_t ref) {
        auto it = live_.find(ref);
        if (it == live_.end()) throw std::runtime_error("message names unknown order " + std::to_string(ref / 2));
        return it->second;
    }
    void shrink(uint64_t ref, Live& o, int32_t q) {
        if (q > o.left) throw std::runtime_error("order " + std::to_string(ref / 2) + " reduced below zero");
        if ((o.left -= q) == 0) live_.erase(ref);
    }
    void push(Event e) {
        t_.events.push_back(e);
        taking_ = false;
    }
    void add(uint64_t ts, uint64_t ref, Side s, uint32_t px, int32_t q) {
        push({ts, ref, 0, px, q, 0, Kind::Add, s});
        live_[ref] = {s, px, q};
    }
    void execute(uint64_t ts, uint64_t ref, int32_t q) {
        Live& o = find(ref);
        Side taker = opposite(o.side);
        if (!taking_ || t_.events.back().ts != ts || t_.events.back().side != taker) {
            push({ts, 0, t_.fills.size(), o.price, 0, 0, Kind::Take, taker});
            taking_ = true;
        }
        Event& e = t_.events.back();
        e.qty += q;
        e.left++;
        e.price = taker == Side::Buy ? std::max(e.price, o.price) : std::min(e.price, o.price);
        t_.fills.push_back({ref, o.price, q});
        shrink(ref, o, q);
    }

    Tape& t_;
    std::unordered_map<uint64_t, Live> live_;
    bool taking_ = false;  // the last event is a Take still being assembled
};

struct GzCloser {
    void operator()(gzFile_s* f) const { gzclose(f); }
};

}  // namespace

Tape load_tape(const std::string& path, const std::string& symbol) {
    std::unique_ptr<gzFile_s, GzCloser> f(gzopen(path.c_str(), "rb"));
    if (!f) throw std::runtime_error("cannot open " + path);
    gzbuffer(f.get(), 1 << 20);

    Tape t;
    t.symbol = symbol;
    Builder b(t);
    int locate = -1;
    std::vector<uint8_t> m(65536);
    for (;;) {
        uint8_t lb[2];
        int n = gzread(f.get(), lb, 2);
        if (n == 0) break;
        const unsigned len = n == 2 ? unsigned(be(lb, 2)) : 0;
        if (n != 2 || gzread(f.get(), m.data(), len) != int(len)) throw std::runtime_error("feed is torn or corrupt");
        if (len < 11 || (want_len(m[0]) && want_len(m[0]) != len)) throw std::runtime_error("bad message length");

        if (m[0] == 'S') {
            if (m[11] == 'Q') t.open = be(&m[5], 6);
            if (m[11] == 'M') t.close = be(&m[5], 6);
        } else if (m[0] == 'R') {
            std::string s(reinterpret_cast<char*>(&m[11]), 8);
            s.erase(s.find_last_not_of(' ') + 1);
            if (s == symbol) locate = int(be(&m[1], 2));
        } else if (int(be(&m[1], 2)) == locate) {
            t.messages++;
            b.apply(m.data());
        }
    }
    int err = 0;
    gzerror(f.get(), &err);
    if (err != Z_OK && err != Z_STREAM_END) throw std::runtime_error("feed is torn or corrupt");
    if (locate < 0) throw std::runtime_error("symbol " + symbol + " is not in " + path);
    return t;
}

}  // namespace bf
