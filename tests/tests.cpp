#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <random>

#include "book.hpp"
#include "replay.hpp"
#include "synth.hpp"
#include "tape.hpp"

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

int main() {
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
    };
    for (auto [name, fn] : tests) {
        fn();
        printf("ok  %s\n", name);
    }
}
