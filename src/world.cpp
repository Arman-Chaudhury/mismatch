#include "world.hpp"

#include <algorithm>

namespace mm {

Baseline record_baseline(const Tape& t) {
    Baseline base;
    base.at.reserve(t.events.size());
    Book b;
    uint64_t newest = 0;
    for (const Event& e : t.events) {
        const Cost c = apply(b, e, {});
        if (e.kind == Kind::Add) newest = std::max(newest, e.ref);
        if (e.kind == Kind::Replace) newest = std::max(newest, e.ref2);
        base.at.push_back({b.hash(), b.best(Side::Buy), b.best(Side::Sell), c, newest});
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
    auto fill = [&](Side side, const Cost& c, uint64_t ts) {
        if (!c.qty) return;
        Cost& mine = side == Side::Buy ? o.bought : o.sold;
        mine.qty += c.qty;
        mine.notional += c.notional;
        if (!o.first_fill_ts) o.first_fill_ts = ts;
    };
    std::vector<uint64_t> waiting;
    uint64_t last_ours = 0;
    std::vector<Fill> fills;
    auto act = [&](const Injection& in, size_t applied) {
        if (in.what == Injection::Take) {
            const Cost c = b.take(in.side, any_price(in.side), in.qty);
            fill(in.side, c, in.ts);
            o.short_qty += in.qty - c.qty;
        } else if (in.what == Injection::Rest) {
            // Odd, so it cannot be a real order, and above every order the
            // exchange has published, so it joins the back of the line. An
            // order received earlier but published later still goes ahead.
            uint64_t ref = (applied ? base.at[applied - 1].newest : 0) | 1;
            if (last_ours) ref = std::max(ref, last_ours + 2);
            last_ours = ref;
            fill(in.side, apply(b, {in.ts, ref, 0, in.price, in.qty, 0, Kind::Add, in.side}, {}), in.ts);
            if (b.left(ref)) waiting.push_back(ref);
        } else {
            for (uint64_t ref : waiting) b.reduce(ref, INT32_MAX);
            waiting.clear();
        }
    };
    const uint64_t end = t.close ? t.close : UINT64_MAX;

    for (size_t i = from; i < t.events.size() && t.events[i].ts < end; i++) {
        const Event& e = t.events[i];
        for (; next < orders.size() && orders[next].ts < e.ts; next++) {
            const Injection& in = orders[next];
            clock(in.ts);
            act(in, i);
            compare(i);
        }
        clock(e.ts);
        fills.clear();
        const Cost c = apply(b, e, rules, waiting.empty() ? nullptr : &fills);
        for (const Fill& f : fills)
            if (f.ref & 1) fill(opposite(e.side), {f.qty, int64_t(f.price) * f.qty}, e.ts);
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

}  // namespace mm
