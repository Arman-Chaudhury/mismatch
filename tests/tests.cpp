#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>

#include "book.hpp"
#include "replay.hpp"
#include "runner.hpp"
#include "synth.hpp"
#include "tape.hpp"
#include "world.hpp"

using namespace bf;

#define CHECK(x) \
    do { \
        if (!(x)) { \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x); \
            exit(1); \
        } \
    } while (0)

static std::string synth(int n, uint32_t seed) {
    std::string p = "build/synth-" + std::to_string(getpid()) + ".itch.gz";
    SynthFeed::write(p, n, seed);
    return p;
}
static Tape synth_tape(int n, uint32_t seed) {
    std::string p = synth(n, seed);
    Tape t = load_tape(p, "TEST");
    unlink(p.c_str());
    return t;
}

static void ref_map_matches_std_map() {
    std::mt19937_64 rng(1);
    RefMap m;
    std::map<uint64_t, int32_t> want;
    for (int i = 0; i < 200'000; i++) {
        uint64_t k = 1 + rng() % 3000;  // dense keys, so erases hit clusters
        if (want.count(k)) {
            m.erase(k);
            want.erase(k);
        } else {
            m.insert(k, i);
            want[k] = i;
        }
        uint64_t p = 1 + rng() % 3000;
        CHECK(m.find(p) == (want.count(p) ? want[p] : -1));
    }
    CHECK(m.size() == want.size());
}

static void lowest_reference_trades_first() {
    Book b;
    b.rest(20, Side::Sell, 100, 5);
    b.rest(10, Side::Sell, 100, 5);  // published later, received earlier
    b.rest(5, Side::Sell, 101, 5);
    std::vector<Fill> f;
    Cost c = b.take(Side::Buy, 101, 12, &f);
    CHECK((f == std::vector<Fill>{{10, 100, 5}, {20, 100, 5}, {5, 101, 2}}));
    CHECK(c.qty == 12 && c.notional == 1202);
    CHECK((b.best(Side::Sell) == Quote{101, 3}));
}

static void take_respects_limit() {
    Book b;
    b.rest(1, Side::Buy, 100, 5);
    b.rest(2, Side::Buy, 99, 5);
    CHECK(b.take(Side::Sell, 100, 10).qty == 5);
    CHECK((b.best(Side::Buy) == Quote{99, 5}));
}

static void book_matches_naive_book() {
    for (uint32_t seed = 0; seed < 200; seed++) {
        std::mt19937 rng(seed);
        auto r = [&](int lo, int hi) { return lo + int(rng() % uint32_t(hi - lo + 1)); };
        Book b;
        NaiveBook n;
        std::vector<uint64_t> refs;
        for (int i = 0; i < 500; i++) {
            int what = r(0, 9);
            if (what < 5) {
                uint64_t ref = 1 + rng() % 1'000'000;  // arrives out of reference order
                if (n.find(ref)) continue;
                Side s = r(0, 1) ? Side::Buy : Side::Sell;
                uint32_t px = uint32_t(s == Side::Buy ? r(90, 100) : r(101, 111));
                int q = r(1, 50);
                b.rest(ref, s, px, q);
                n.os.push_back({ref, s, px, q});
                refs.push_back(ref);
            } else if (what < 8 && !refs.empty()) {
                uint64_t ref = refs[rng() % refs.size()];  // often already gone
                int q = r(1, 60);
                auto* o = n.find(ref);
                CHECK(b.left(ref) == (o ? o->left : 0));
                CHECK(b.reduce(ref, q) == (o ? std::min(o->left, q) : 0));
                n.reduce(ref, q);
            } else {
                Side s = r(0, 1) ? Side::Buy : Side::Sell;
                uint32_t limit = uint32_t(r(90, 111));
                int q = r(1, 200);
                Cost before = b.price_of(s, limit, q);
                std::vector<Fill> f;
                CHECK(b.take(s, limit, q, &f) == before);
                CHECK(f == n.take(s, limit, q));
            }
            CHECK(b.orders() == n.os.size());
        }
        for (Side s : {Side::Buy, Side::Sell}) {
            std::vector<Fill> want;
            NaiveBook c = n;
            while (auto* o = c.front(s)) {
                want.push_back({o->ref, o->price, o->left});
                c.reduce(o->ref, INT32_MAX);
            }
            CHECK(b.dump(s) == want);
        }
    }
}

static void hash_depends_only_on_contents() {
    Book a, b;
    a.rest(1, Side::Buy, 100, 5);
    const uint64_t one = a.hash();
    a.rest(2, Side::Buy, 100, 7);
    b.rest(2, Side::Buy, 100, 9);
    b.rest(3, Side::Sell, 105, 1);
    b.rest(1, Side::Buy, 100, 5);
    CHECK(a.hash() != b.hash());
    b.reduce(2, 2);
    b.reduce(3, 1);
    CHECK(a.hash() == b.hash());
    a.reduce(2, 7);
    CHECK(a.hash() == one);
    a.reduce(1, 5);
    CHECK(a.hash() == 0);
}

static void copies_are_independent() {
    Book a;
    a.rest(1, Side::Sell, 100, 5);
    Book b = a;
    b.take(Side::Buy, 100, 5);
    CHECK(a.left(1) == 5 && b.left(1) == 0);
}

static void executions_fold_into_one_taker() {
    Tape t = synth_tape(4000, 3);
    uint64_t swept = 0;
    size_t next = 0;
    for (const Event& e : t.events) {
        if (e.kind != Kind::Take) continue;
        CHECK(e.ref2 == next);
        next += size_t(e.left);
        int64_t q = 0;
        for (int i = 0; i < e.left; i++) {
            const Fill& f = t.fills[e.ref2 + uint64_t(i)];
            q += f.qty;
            CHECK(crosses(e.side, e.price, f.price));
        }
        CHECK(q == e.qty);
        swept += e.left > 1;
    }
    CHECK(next == t.fills.size() && swept > 20);
}

static void replay_is_exact() {
    for (uint32_t seed = 0; seed < 20; seed++) {
        VerifyResult v = verify(synth_tape(5000, seed));
        CHECK(v.ok() && v.takes > 100);
    }
}

static void verify_catches_a_tampered_tape() {
    Tape t = synth_tape(3000, 1);
    for (Fill& f : t.fills)
        if (f.qty > 1) {
            f.ref++;
            break;
        }
    CHECK(verify(t).wrong_takes == 1);
}

static void bad_feeds_are_refused() {
    std::string p = synth(500, 1);
    auto fails = [&](const std::string& path, const char* sym) {
        try {
            load_tape(path, sym);
            return false;
        } catch (const std::runtime_error&) {
            return true;
        }
    };
    CHECK(fails(p, "NOPE"));
    CHECK(fails("build/no-such-file", "TEST"));
    CHECK(truncate(p.c_str(), 4000) == 0);
    CHECK(fails(p, "TEST"));
    unlink(p.c_str());
}

static Book book_before(const Tape& t, size_t n) {
    Book b;
    for (size_t i = 0; i < n; i++) apply(b, t.events[i], {});
    return b;
}
static const Rules kAllRules[] = {{false, false}, {false, true}, {true, false}, {true, true}};

static void no_order_means_no_change() {
    Tape t = synth_tape(4000, 5);
    Baseline base = record_baseline(t);
    for (Rules r : kAllRules) {
        Outcome o = run_world(t, base, {}, 0, {}, r, true);
        CHECK(o.events == t.events.size());
        CHECK(!o.takers_changed && !o.others_extra && !o.others_unfilled && !o.price_off_ns && !o.crossing_adds);
        CHECK(o.healed_ts == t.events[0].ts);
    }
}

// The example from the README, small enough to follow by hand.
static void knock_on_by_hand() {
    Tape t;
    t.events = {
        {1, 1, 0, 1000, 100, 0, Kind::Add, Side::Sell},     // Ann
        {2, 2, 0, 1000, 100, 0, Kind::Add, Side::Sell},     // Ben
        {3, 3, 0, 1001, 100, 0, Kind::Add, Side::Sell},     // Cam
        {5, 0, 0, 1000, 100, 1, Kind::Take, Side::Buy},     // really hits Ann
        {6, 0, 1, 1000, 100, 1, Kind::Take, Side::Buy},     // really hits Ben
        {9, 3, 0, 1001, 100, 0, Kind::Delete, Side::Sell},  // Cam gives up
        {10, 4, 0, 1005, 100, 0, Kind::Add, Side::Sell},
    };
    t.fills = {{1, 1000, 100}, {2, 1000, 100}};
    CHECK(verify(t).ok());
    Baseline base = record_baseline(t);
    const Injection ours[] = {{4, Side::Buy, 100}};  // we take Ann's shares

    Outcome chase = run_world(t, base, book_before(t, 3), 3, ours, {true, false});
    CHECK((chase.bought == Cost{100, 100'000}));
    CHECK(chase.takers_changed == 1);                         // the first buyer gets Ben at the same price
    CHECK(chase.others_extra == 100 && !chase.others_unfilled);  // the second pays 1 more per share, to Cam
    CHECK(chase.healed_ts == 9);                              // Cam was leaving anyway
    CHECK(chase.price_off_ns == 4);                           // ask 1001 not 1000 from 5 to 6, then none not 1001 from 6 to 9

    Outcome stay = run_world(t, base, book_before(t, 3), 3, ours, {false, false});
    CHECK(stay.others_unfilled == 100 && stay.others_extra == 0);  // the second buyer will not pay 1001
    CHECK(stay.healed_ts == 6);
}

static void replaces_after_a_fill() {
    Tape t;
    t.events = {
        {1, 1, 0, 1000, 100, 0, Kind::Add, Side::Sell},
        {3, 1, 2, 1001, 100, 100, Kind::Replace, Side::Sell},
        {4, 9, 0, 900, 1, 0, Kind::Add, Side::Buy},
    };
    Baseline base = record_baseline(t);
    auto end_ask = [&](int32_t qty, Rules r) {
        Book b = book_before(t, 1);
        b.take(Side::Buy, UINT32_MAX, qty);
        apply(b, t.events[1], r);
        return b.best(Side::Sell);
    };
    CHECK((end_ask(30, {false, false}) == Quote{1001, 70}));  // the 30 filled count toward the total
    CHECK((end_ask(100, {false, false}) == Quote{}));         // nothing left to replace
    CHECK((end_ask(100, {false, true}) == Quote{1001, 100}));
    const Injection all[] = {{2, Side::Buy, 100}};
    CHECK(run_world(t, base, book_before(t, 1), 1, all, {false, true}).healed_ts == 3);
    CHECK(run_world(t, base, book_before(t, 1), 1, all, {false, false}).healed_ts == 0);
}

static bool same(const Outcome& a, const Outcome& b) {  // everything but the work done
    return a.bought == b.bought && a.sold == b.sold && a.short_qty == b.short_qty && a.takers_changed == b.takers_changed &&
           a.others_extra == b.others_extra && a.others_unfilled == b.others_unfilled && a.crossing_adds == b.crossing_adds &&
           a.price_off_ns == b.price_off_ns && a.first_fill_ts == b.first_fill_ts && a.healed_ts == b.healed_ts;
}

static void stopping_early_changes_nothing() {
    Tape t = synth_tape(5000, 9);
    Baseline base = record_baseline(t);
    std::mt19937_64 rng(4);  // 64 bits: times are in nanoseconds
    int healed = 0;
    uint64_t saved = 0;
    for (int i = 0; i < 400; i++) {
        const uint64_t ts = t.open + rng() % ((t.close - t.open) * 3 / 4);
        const size_t from = first_event_after(t, ts);
        std::vector<Injection> in = {{ts, rng() % 2 ? Side::Buy : Side::Sell, int32_t(50 * (1 + rng() % 30))}};
        if (i % 2) in.push_back({ts + rng() % 1'000'000'000'000ull, rng() % 2 ? Side::Buy : Side::Sell, 200});
        const Rules r = kAllRules[i % 4];
        Outcome quick = run_world(t, base, book_before(t, from), from, in, r);
        Outcome full = run_world(t, base, book_before(t, from), from, in, r, true);
        CHECK(same(quick, full));
        healed += quick.healed_ts != 0;
        saved += full.events - quick.events;
    }
    CHECK(healed > 200 && saved > 100'000);
}

static void every_method_agrees() {
    Tape t = synth_tape(5000, 11);
    Baseline base = record_baseline(t);
    std::mt19937_64 rng(8);  // 64 bits: times are in nanoseconds
    std::vector<Job> jobs;
    for (int i = 0; i < 120; i++)  // deliberately not in time order
        jobs.push_back({{{t.open + rng() % (t.close - t.open), rng() % 2 ? Side::Buy : Side::Sell, int32_t(100 * (1 + rng() % 9))}},
                        kAllRules[i % 4]});
    const auto want = run_jobs(t, base, jobs, Method::Scratch, 4);
    for (Method how : {Method::Fork, Method::Copy})
        for (int workers : {1, 4}) {
            const auto got = run_jobs(t, base, jobs, how, workers);
            CHECK(got.size() == want.size());
            for (size_t i = 0; i < got.size(); i++) CHECK(same(got[i], want[i]) && got[i].events == want[i].events);
        }
}

static void waiting_in_line_by_hand() {
    Tape t;
    t.events = {
        {1, 2, 0, 1000, 100, 0, Kind::Add, Side::Buy},    // Dee, ahead of us
        {3, 6, 0, 1000, 100, 0, Kind::Add, Side::Buy},    // Eli, behind us
        {4, 0, 0, 1000, 130, 2, Kind::Take, Side::Sell},  // really 100 from Dee, 30 from Eli
        {6, 6, 0, 1000, 70, 0, Kind::Delete, Side::Buy},
        {9, 8, 0, 990, 100, 0, Kind::Add, Side::Buy},
    };
    t.fills = {{2, 1000, 100}, {6, 1000, 30}};
    CHECK(verify(t).ok());
    Baseline base = record_baseline(t);
    const Injection ours[] = {{2, Side::Buy, 50, Injection::Rest, 1000}, {5, Side::Buy, 0, Injection::Cancel}};
    Outcome o = run_world(t, base, book_before(t, 1), 1, ours, {});
    CHECK((o.bought == Cost{30, 30'000}));  // Dee keeps her place; we get what Eli really got
    CHECK(o.first_fill_ts == 4);
    CHECK(o.takers_changed == 0);           // the seller got the same shares at the same price
    CHECK(o.healed_ts == 6);                // we left at 5, Eli's extra 30 left with him at 6

    // Received before ours but published after it: still goes first.
    t.events[1].ref = 3 * 2;
    Tape late = t;
    late.events[0].ref = 4;
    late.events[1].ref = 2;
    late.fills = {{2, 1000, 100}, {4, 1000, 30}};
    late.events[3].ref = 4;
    Baseline lb = record_baseline(late);
    CHECK(run_world(late, lb, book_before(late, 1), 1, ours, {}).bought.qty == 0);
}

// What a waiting order must fill, worked out from the tape with no book:
// it gets every share that really went to someone it ranks ahead of, and
// every new order that would have traded with it on arrival.
static int64_t fills_from_tape(const Tape& t, const Baseline& base, size_t from, const Injection& in, uint64_t until) {
    const uint64_t ours = (from ? base.at[from - 1].newest : 0) | 1;
    int64_t got = 0;
    for (size_t i = from; i < t.events.size() && t.events[i].ts <= until; i++) {
        const Event& e = t.events[i];
        if (e.side == in.side && e.kind != Kind::Take) continue;
        if (e.kind == Kind::Take && e.side != in.side)
            for (int k = 0; k < e.left; k++) {
                const Fill& f = t.fills[e.ref2 + uint64_t(k)];
                const bool worse = in.side == Side::Buy ? f.price < in.price : f.price > in.price;
                if (worse || (f.price == in.price && f.ref > ours)) got += f.qty;
            }
        else if ((e.kind == Kind::Add || e.kind == Kind::Replace) && crosses(e.side, e.price, in.price))
            got += e.qty;
    }
    return std::min<int64_t>(got, in.qty);
}

static void waiting_orders_match_the_tape() {
    int some = 0, none = 0, partial = 0, differ = 0;
    for (uint32_t seed = 0; seed < 6; seed++) {
        Tape t = synth_tape(5000, 40 + seed);
        Baseline base = record_baseline(t);
        std::mt19937_64 rng(seed);
        for (int i = 0; i < 150; i++) {
            const uint64_t ts = t.open + (t.close - t.open) / 50 + rng() % ((t.close - t.open) / 2);
            const uint64_t until = ts + rng() % 2'000'000'000'000ull;
            const size_t from = first_event_after(t, ts);
            const Side side = rng() % 2 ? Side::Buy : Side::Sell;
            const Quote q = side == Side::Buy ? base.at[from - 1].bid : base.at[from - 1].ask;
            const uint32_t away = 100 * (rng() % 3);
            const uint32_t px = side == Side::Buy ? q.price - away : q.price + away;
            const Injection in[] = {{ts, side, int32_t(50 * (1 + rng() % 12)), Injection::Rest, px}, {until, side, 0, Injection::Cancel}};
            Outcome quick = run_world(t, base, book_before(t, from), from, in, {});
            CHECK(same(quick, run_world(t, base, book_before(t, from), from, in, {}, true)));
            const int64_t got = side == Side::Buy ? quick.bought.qty : quick.sold.qty;
            const int64_t tape = fills_from_tape(t, base, from, in[0], until);
            CHECK(got <= tape);
            // With requote, a replaced order is the same size in both worlds, so
            // the line ahead of us is always the real one and the tape settles it.
            // By default, someone we shielded from a trade can move ahead of us
            // with the shares they kept, which the tape alone cannot show.
            Outcome re = run_world(t, base, book_before(t, from), from, in, {false, true});
            CHECK((side == Side::Buy ? re.bought.qty : re.sold.qty) == tape);
            differ += got != tape;
            if (!got) {
                none++;
                CHECK(!quick.takers_changed && quick.healed_ts && !quick.first_fill_ts);  // leaves no trace
            } else {
                (got < in[0].qty ? partial : some)++;
            }
        }
    }
    printf("    full %d, none %d, partial %d\n", some, none, partial);
    CHECK(some > 50 && none > 50 && partial > 20 && differ < 10);
}

// Runs every test, or only the ones named.
int main(int argc, char** argv) {
    const std::pair<const char*, void (*)()> tests[] = {
#define T(f) {#f, f}
        T(ref_map_matches_std_map),
        T(lowest_reference_trades_first),
        T(take_respects_limit),
        T(book_matches_naive_book),
        T(hash_depends_only_on_contents),
        T(copies_are_independent),
        T(executions_fold_into_one_taker),
        T(replay_is_exact),
        T(verify_catches_a_tampered_tape),
        T(bad_feeds_are_refused),
        T(no_order_means_no_change),
        T(knock_on_by_hand),
        T(replaces_after_a_fill),
        T(stopping_early_changes_nothing),
        T(every_method_agrees),
        T(waiting_in_line_by_hand),
        T(waiting_orders_match_the_tape),
    };
    int ran = 0;
    for (auto [name, fn] : tests) {
        if (argc > 1 && std::find(argv + 1, argv + argc, std::string(name)) == argv + argc) continue;
        fn();
        ran++;
        printf("ok  %s\n", name);
    }
    CHECK(ran > 0);
}
