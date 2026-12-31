#include "world.hpp"

#include <algorithm>

namespace bf {

Baseline record_baseline(const Tape& t) {
    Baseline base;
    base.at.reserve(t.events.size());
    Book b;
    for (const Event& e : t.events) {
        const Cost c = apply(b, e, {});
        base.at.push_back({b.hash(), b.best(Side::Buy), b.best(Side::Sell), c});
    }
    return base;
}

size_t first_event_after(const Tape& t, uint64_t ts) {
    auto it = std::upper_bound(t.events.begin(), t.events.end(), ts, [](uint64_t v, const Event& e) { return v < e.ts; });
    return size_t(it - t.events.begin());
}

Outcome run_world(const Tape& t, const Baseline& base, Book b, size_t from, std::span<const Injection> orders,
                  const Rules& rules, bool run_to_close) {
    Outcome o{};
    size_t next = 0;
    uint64_t now = 0;
    bool off = false;
    auto clock = [&](uint64_t ts) {  // charge the time since the last change
        if (off) o.price_off_ns += ts - now;
        now = ts;
    };
    auto compare = [&](size_t applied) {
        const Quote bid = applied ? base.at[applied - 1].bid : Quote{};
        const Quote ask = applied ? base.at[applied - 1].ask : Quote{};
        const Quote mine_b = b.best(Side::Buy), mine_a = b.best(Side::Sell);
        off = bid.price != mine_b.price || ask.price != mine_a.price;
    };
    const uint64_t end = t.close ? t.close : UINT64_MAX;

    for (size_t i = from; i < t.events.size() && t.events[i].ts < end; i++) {
        const Event& e = t.events[i];
        for (; next < orders.size() && orders[next].ts < e.ts; next++) {
            const Injection& in = orders[next];
            clock(in.ts);
            const Cost c = b.take(in.side, any_price(in.side), in.qty);
            Cost& mine = in.side == Side::Buy ? o.bought : o.sold;
            mine.qty += c.qty;
            mine.notional += c.notional;
            o.short_qty += in.qty - c.qty;
            compare(i);
        }
        clock(e.ts);
        const Cost c = apply(b, e, rules);
        o.events++;
        const Baseline::Point& real = base.at[i];
        if (e.kind == Kind::Take) {
            if (c != real.take) {
                o.takers_changed++;
                if (c.qty == real.take.qty)
                    o.others_extra += e.side == Side::Buy ? c.notional - real.take.notional : real.take.notional - c.notional;
                else
                    o.others_unfilled += real.take.qty - c.qty;
            }
        } else if (c.qty) {
            o.crossing_adds++;
        }
        compare(i + 1);
        if (b.hash() != real.hash) {
            o.healed_ts = 0;
        } else if (!o.healed_ts) {
            o.healed_ts = e.ts;
        }
        if (o.healed_ts && next == orders.size() && !run_to_close) break;
    }
    if (next < orders.size()) o.healed_ts = 0;
    return o;
}

}  // namespace bf
