#include "replay.hpp"

#include <algorithm>
#include <map>
#include <span>
#include <unordered_map>

namespace bf {
namespace {

Cost submit(Book& b, uint64_t ref, Side side, uint32_t price, int32_t qty, std::vector<Fill>* out) {
    Cost c;
    const Quote q = b.best(opposite(side));
    if (q.qty && crosses(side, price, q.price)) c = b.take(side, price, qty, out);
    if (c.qty < qty) b.rest(ref, side, price, int32_t(qty - c.qty));
    return c;
}

// Shares per price, updated from the feed's own reports.
struct Shadow {
    std::map<uint32_t, int64_t> side[2];
    void change(Side s, uint32_t price, int64_t d) {
        auto& m = side[int(s)];
        if ((m[price] += d) == 0) m.erase(price);
    }
    Quote best(Side s) const {
        const auto& m = side[int(s)];
        if (m.empty()) return {};
        auto it = s == Side::Buy ? std::prev(m.end()) : m.begin();
        return {it->first, it->second};
    }
};

}  // namespace

Cost apply(Book& b, const Event& e, const Rules& r, std::vector<Fill>* out) {
    switch (e.kind) {
        case Kind::Add: return submit(b, e.ref, e.side, e.price, e.qty, out);
        case Kind::Reduce: b.reduce(e.ref, e.qty); return {};
        case Kind::Delete: b.reduce(e.ref, INT32_MAX); return {};
        case Kind::Take: return b.take(e.side, r.chase ? any_price(e.side) : e.price, e.qty, out);
        case Kind::Replace: {
            const int32_t have = b.reduce(e.ref, INT32_MAX);
            int32_t qty = e.qty;
            if (!r.requote) {
                if (have == 0) return {};
                // A replace states the total size wanted, counting shares
                // already filled, so extra fills here come off the new order.
                qty += have - e.left;
            }
            return qty > 0 ? submit(b, e.ref2, e.side, e.price, qty, out) : Cost{};
        }
    }
    return {};
}

VerifyResult verify(const Tape& t) {
    VerifyResult v;
    Book b;
    Shadow sh;
    std::unordered_map<uint64_t, uint32_t> price;  // for Replace, which names only the old ref
    std::vector<Fill> got;
    auto problem = [&](const Event& e, const char* what) {
        if (v.first_problem.empty())
            v.first_problem = std::string(what) + " at " + std::to_string(e.ts) + " ns, order " + std::to_string(e.ref);
    };
    for (const Event& e : t.events) {
        got.clear();
        const Cost c = apply(b, e, {}, &got);
        switch (e.kind) {
            case Kind::Add:
                sh.change(e.side, e.price, e.qty);
                price[e.ref] = e.price;
                break;
            case Kind::Reduce:
            case Kind::Delete: sh.change(e.side, e.price, -e.qty); break;
            case Kind::Replace:
                sh.change(e.side, price.at(e.ref), -e.left);
                sh.change(e.side, e.price, e.qty);
                price[e.ref2] = e.price;
                break;
            case Kind::Take: {
                std::span<const Fill> want(&t.fills[e.ref2], size_t(e.left));
                v.takes++;
                v.executions += want.size();
                for (const Fill& f : want) sh.change(opposite(e.side), f.price, -f.qty);
                // The feed may report one resting order hit twice in a row;
                // the book reports it once. Merge before comparing.
                std::vector<Fill> w;
                for (const Fill& f : want) {
                    if (!w.empty() && w.back().ref == f.ref) w.back().qty += f.qty;
                    else w.push_back(f);
                }
                if (w != got) {
                    v.wrong_takes++;
                    problem(e, "wrong fills");
                }
                break;
            }
        }
        if (e.kind != Kind::Take && c.qty) {
            v.crossing_adds++;
            problem(e, "crossing add");
        }
        if (b.best(Side::Buy) != sh.best(Side::Buy) || b.best(Side::Sell) != sh.best(Side::Sell)) {
            v.wrong_books++;
            problem(e, "wrong best price");
        }
    }
    v.resting_at_end = b.orders();
    return v;
}

}  // namespace bf
