#include "experiments.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numeric>
#include <stdexcept>

namespace bf {
namespace {

constexpr uint64_t kSec = 1'000'000'000ull;
constexpr uint64_t kMargin = 300 * kSec;  // stay five minutes clear of the open and close

double quantile(std::vector<double> v, double q) {
    if (v.empty()) return NAN;
    std::sort(v.begin(), v.end());
    const double x = q * double(v.size() - 1);
    const size_t i = size_t(x);
    if (i + 1 == v.size() || v[i] == v[i + 1]) return v[i];  // also keeps inf - inf out
    return v[i] + (x - double(i)) * (v[i + 1] - v[i]);
}
double mean(const std::vector<double>& v) {
    return v.empty() ? NAN : std::accumulate(v.begin(), v.end(), 0.0) / double(v.size());
}

struct Csv {
    std::unique_ptr<FILE, int (*)(FILE*)> f{nullptr, fclose};
    Csv(const std::string& path, const char* header) {
        if (path.empty()) return;
        f.reset(fopen(path.c_str(), "w"));
        if (!f) throw std::runtime_error("cannot write " + path);
        fprintf(f.get(), "%s\n", header);
    }
};

// The real market at a moment in time.
struct Touch {
    Quote bid, ask;
    bool ok() const { return bid.qty && ask.qty && bid.price < ask.price; }
    double mid() const { return (double(bid.price) + double(ask.price)) / 2; }
    double best_for(Side taker) const { return taker == Side::Buy ? ask.price : bid.price; }
};
Touch touch_at(const Setup& s, uint64_t ts) {
    const size_t i = first_event_after(s.tape, ts);
    if (!i) return {};
    return {s.base.at[i - 1].bid, s.base.at[i - 1].ask};
}

std::vector<uint64_t> moments(const Tape& t, int every_s, uint64_t room) {
    if (every_s <= 0) throw std::runtime_error("the interval must be positive");
    std::vector<uint64_t> v;
    for (uint64_t ts = t.open + kMargin; ts + room + kMargin < t.close; ts += uint64_t(every_s) * kSec) v.push_back(ts);
    return v;
}

// Prices every order of every job against the real book at its moment,
// which no order of ours has touched. Returns costs[job][order].
std::vector<std::vector<Cost>> walk_real_book(const Tape& t, const std::vector<Job>& jobs) {
    struct Ask {
        uint64_t ts;
        size_t job, k;
    };
    std::vector<Ask> asks;
    std::vector<std::vector<Cost>> out(jobs.size());
    for (size_t j = 0; j < jobs.size(); j++) {
        out[j].resize(jobs[j].orders.size());
        for (size_t k = 0; k < jobs[j].orders.size(); k++) asks.push_back({jobs[j].orders[k].ts, j, k});
    }
    std::stable_sort(asks.begin(), asks.end(), [](const Ask& a, const Ask& b) { return a.ts < b.ts; });
    Book b;
    size_t at = 0;
    for (const Ask& a : asks) {
        for (; at < t.events.size() && t.events[at].ts <= a.ts; at++) apply(b, t.events[at], {});
        const Injection& in = jobs[a.job].orders[a.k];
        out[a.job][a.k] = b.price_of(in.side, any_price(in.side), in.qty);
    }
    return out;
}

const char* name(Side s) { return s == Side::Buy ? "buy" : "sell"; }

void describe(const Setup& s, size_t worlds) {
    printf("%s, %zu worlds. Incoming orders %s; replaced orders %s.\n", s.tape.symbol.c_str(), worlds,
           s.rules.chase ? "chase any price" : "pay no worse than they really did",
           s.rules.requote ? "come back after being filled" : "stay gone once filled");
}

}  // namespace

SharedDay::SharedDay(const Tape& t, const Baseline& b)
    : tape{t.symbol, {t.events, &memory}, {t.fills, &memory}, t.messages, t.open, t.close}, base{{b.at, &memory}} {}

void probe(const Setup& s, const std::vector<int>& sizes, int every_s) {
    std::vector<Job> jobs;
    std::vector<Touch> touch;
    for (uint64_t ts : moments(s.tape, every_s, 0)) {
        const Touch q = touch_at(s, ts);
        if (!q.ok()) continue;
        for (int size : sizes)
            for (Side side : {Side::Buy, Side::Sell}) {
                jobs.push_back({{{ts, side, size}}, s.rules});
                touch.push_back(q);
            }
    }
    const auto out = run_jobs(s.tape, s.base, jobs, s.how, s.workers);
    describe(s, jobs.size());
    Csv csv(s.csv, "symbol,ts_ns,side,size,filled,cost_bps,healed_s,price_off_s,takers_changed,others_extra_usd,others_unfilled");

    printf("%8s | %9s | %7s %9s %9s | %9s %9s | %8s %8s %12s\n", "", "own cost", "healed", "to heal", "to heal", "price off",
           "price off", "takers", "takers", "others pay");
    printf("%8s | %9s | %7s %9s %9s | %9s %9s | %8s %8s %12s\n", "shares", "med bps", "by close", "med s", "p90 s", "med s", "p90 s",
           "med", "p90", "mean $");
    for (int size : sizes) {
        std::vector<double> cost, heal, off, takers, extra;
        size_t healed = 0, n = 0;
        for (size_t j = 0; j < jobs.size(); j++) {
            const Injection& in = jobs[j].orders[0];
            if (in.qty != size) continue;
            const Outcome& o = out[j];
            const Cost& c = in.side == Side::Buy ? o.bought : o.sold;
            const double sign = in.side == Side::Buy ? 1 : -1;
            const double bps = sign * (double(c.notional) / double(c.qty) / touch[j].best_for(in.side) - 1) * 1e4;
            // A world that never healed counts as healing at infinity.
            const double h = o.healed_ts ? double(o.healed_ts - in.ts) / 1e9 : INFINITY;
            n++;
            healed += o.healed_ts != 0;
            cost.push_back(bps);
            heal.push_back(h);
            off.push_back(double(o.price_off_ns) / 1e9);
            takers.push_back(o.takers_changed);
            extra.push_back(double(o.others_extra) / 1e4);
            if (csv.f)
                fprintf(csv.f.get(), "%s,%llu,%s,%d,%lld,%.4f,%.6f,%.6f,%u,%.4f,%lld\n", s.tape.symbol.c_str(),
                        (unsigned long long)in.ts, name(in.side), size, (long long)c.qty, bps, h, off.back(), o.takers_changed,
                        extra.back(), (long long)o.others_unfilled);
        }
        printf("%8d | %9.2f | %6.1f%% %9.1f %9.1f | %9.2f %9.2f | %8.0f %8.0f %12.2f\n", size, quantile(cost, .5),
               100.0 * double(healed) / double(n), quantile(heal, .5), quantile(heal, .9), quantile(off, .5), quantile(off, .9),
               quantile(takers, .5), quantile(takers, .9), mean(extra));
    }
}

void slices(const Setup& s, const std::vector<int>& totals, int count, const std::vector<int>& gaps_s, int every_s) {
    if (count < 1) throw std::runtime_error("need at least one slice");
    struct Key {
        int total, gap;
        double mid;
    };
    std::vector<Job> jobs;
    std::vector<Key> keys;
    const int longest = *std::max_element(gaps_s.begin(), gaps_s.end());
    for (uint64_t ts : moments(s.tape, every_s, uint64_t(longest) * kSec * uint64_t(count))) {
        const Touch q = touch_at(s, ts);
        if (!q.ok()) continue;
        for (int total : totals)
            for (int gap : gaps_s)
                for (Side side : {Side::Buy, Side::Sell}) {
                    Job j{{}, s.rules};
                    for (int k = 0; k < count; k++) j.orders.push_back({ts + uint64_t(k) * uint64_t(gap) * kSec, side, total / count});
                    jobs.push_back(std::move(j));
                    keys.push_back({total, gap, q.mid()});
                }
    }
    const auto walked = walk_real_book(s.tape, jobs);
    const auto out = run_jobs(s.tape, s.base, jobs, s.how, s.workers);
    describe(s, jobs.size());
    printf("%d equal slices. Mean cost against the starting mid price, in basis points.\n", count);
    Csv csv(s.csv, "symbol,ts_ns,side,total,gap_s,touch_bps,walk_bps,replay_bps,short");
    printf("%8s %6s | %8s %8s %8s | %18s %18s\n", "shares", "gap s", "touch", "walk", "replay", "walk misses", "95% interval");
    for (int total : totals)
        for (int gap : gaps_s) {
            std::vector<double> touch, walk, real, miss;
            for (size_t j = 0; j < jobs.size(); j++) {
                if (keys[j].total != total || keys[j].gap != gap) continue;
                const auto& os = jobs[j].orders;
                const double sign = os[0].side == Side::Buy ? 1 : -1;
                double at_touch = 0, notional = 0, qty = 0;
                for (size_t k = 0; k < os.size(); k++) {
                    at_touch += touch_at(s, os[k].ts).best_for(os[k].side) / double(os.size());
                    notional += double(walked[j][k].notional);
                    qty += double(walked[j][k].qty);
                }
                const Cost& c = os[0].side == Side::Buy ? out[j].bought : out[j].sold;
                auto bps = [&](double price) { return sign * (price / keys[j].mid - 1) * 1e4; };
                touch.push_back(bps(at_touch));
                walk.push_back(bps(notional / qty));
                real.push_back(bps(double(c.notional) / double(c.qty)));
                miss.push_back(real.back() - walk.back());
                if (csv.f)
                    fprintf(csv.f.get(), "%s,%llu,%s,%d,%d,%.4f,%.4f,%.4f,%lld\n", s.tape.symbol.c_str(),
                            (unsigned long long)os[0].ts, name(os[0].side), total, gap, touch.back(), walk.back(), real.back(),
                            (long long)out[j].short_qty);
            }
            const double m = mean(miss);
            double var = 0;
            for (double x : miss) var += (x - m) * (x - m);
            const double half = 1.96 * std::sqrt(var / double(miss.size() - 1) / double(miss.size()));
            printf("%8d %6d | %8.3f %8.3f %8.3f | %18.3f %8.3f to %6.3f\n", total, gap, mean(touch), mean(walk), mean(real), m,
                   m - half, m + half);
        }
}

void imbalance(const Setup& s, const std::vector<int>& sizes, double threshold, int hold_s, int every_s) {
    std::vector<Job> jobs;
    std::vector<int> size_of;
    const uint64_t hold = uint64_t(hold_s) * kSec;
    size_t looked = 0, signals = 0;
    for (uint64_t ts : moments(s.tape, every_s, hold)) {
        const Touch q = touch_at(s, ts), later = touch_at(s, ts + hold);
        looked++;
        if (!q.ok() || !later.ok()) continue;
        const double tilt = double(q.bid.qty - q.ask.qty) / double(q.bid.qty + q.ask.qty);
        if (std::fabs(tilt) < threshold) continue;
        signals++;
        const Side in = tilt > 0 ? Side::Buy : Side::Sell;
        for (int size : sizes) {
            jobs.push_back({{{ts, in, size}, {ts + hold, opposite(in), size}}, s.rules});
            size_of.push_back(size);
        }
    }
    const auto walked = walk_real_book(s.tape, jobs);
    const auto out = run_jobs(s.tape, s.base, jobs, s.how, s.workers);
    describe(s, jobs.size());
    printf("Checked every %d s, traded when the imbalance passed %.2f (%zu of %zu times), held %d s.\n", every_s, threshold, signals,
           looked, hold_s);
    printf("Mean profit per share in cents, priced four ways.\n");
    Csv csv(s.csv, "symbol,ts_ns,side,size,mid_c,touch_c,walk_c,replay_c");
    printf("%8s | %8s %8s %8s %8s | %12s\n", "shares", "mid", "touch", "walk", "replay", "walk misses");
    for (int size : sizes) {
        std::vector<double> mid, touch, walk, real;
        for (size_t j = 0; j < jobs.size(); j++) {
            if (size_of[j] != size) continue;
            const Injection &a = jobs[j].orders[0], &b = jobs[j].orders[1];
            const Touch q0 = touch_at(s, a.ts), q1 = touch_at(s, b.ts);
            const double sign = a.side == Side::Buy ? 1 : -1;
            auto avg = [](const Cost& c) { return double(c.notional) / double(c.qty); };
            const Cost &first = a.side == Side::Buy ? out[j].bought : out[j].sold,
                       &second = a.side == Side::Buy ? out[j].sold : out[j].bought;
            mid.push_back(sign * (q1.mid() - q0.mid()) / 100);
            touch.push_back(sign * (q1.best_for(b.side) - q0.best_for(a.side)) / 100);
            walk.push_back(sign * (avg(walked[j][1]) - avg(walked[j][0])) / 100);
            real.push_back(sign * (avg(second) - avg(first)) / 100);
            if (csv.f)
                fprintf(csv.f.get(), "%s,%llu,%s,%d,%.4f,%.4f,%.4f,%.4f\n", s.tape.symbol.c_str(), (unsigned long long)a.ts,
                        name(a.side), size, mid.back(), touch.back(), walk.back(), real.back());
        }
        printf("%8d | %8.3f %8.3f %8.3f %8.3f | %12.3f\n", size, mean(mid), mean(touch), mean(walk), mean(real),
               mean(walk) - mean(real));
    }
}

void waiting(const Setup& s, const std::vector<int>& sizes, const std::vector<int>& waits_s, int every_s) {
    constexpr uint64_t kLater = 10 * kSec;  // judge a fill by the price this much later
    const Tape& t = s.tape;
    struct Key {
        int size, wait;
        uint64_t touched, passed;  // first real trade at our price, and beyond it; 0 if none
    };
    std::vector<Job> jobs;
    std::vector<Key> keys;
    const int longest = *std::max_element(waits_s.begin(), waits_s.end());
    for (uint64_t ts : moments(t, every_s, uint64_t(longest) * kSec + kLater)) {
        const Touch q = touch_at(s, ts);
        if (!q.ok()) continue;
        for (Side side : {Side::Buy, Side::Sell}) {
            const uint32_t price = side == Side::Buy ? q.bid.price : q.ask.price;
            uint64_t touched = 0, passed = 0;
            for (size_t i = first_event_after(t, ts); i < t.events.size() && t.events[i].ts <= ts + uint64_t(longest) * kSec && !passed; i++) {
                const Event& e = t.events[i];
                // The market reaches our price by trading there, or when the
                // other side's best price comes to meet it.
                auto reach = [&](uint32_t p) {
                    if (!crosses(opposite(side), p, price)) return;
                    if (!touched) touched = e.ts;
                    if (p != price && !passed) passed = e.ts;
                };
                if (e.kind == Kind::Take && e.side != side) reach(e.price);  // the worst price it paid
                const Quote other = side == Side::Buy ? s.base.at[i].ask : s.base.at[i].bid;
                if (other.qty) reach(other.price);
            }
            for (int wait : waits_s)
                for (int size : sizes) {
                    const uint64_t until = ts + uint64_t(wait) * kSec;
                    jobs.push_back({{{ts, side, size, Injection::Rest, price}, {until, side, 0, Injection::Cancel}}, s.rules});
                    keys.push_back({size, wait, touched <= until ? touched : 0, passed <= until ? passed : 0});
                }
        }
    }
    const auto out = run_jobs(t, s.base, jobs, s.how, s.workers);
    describe(s, jobs.size());
    printf("Orders placed at the best price, then cancelled. Gain is cents per share against the mid price 10 s after the fill.\n");
    Csv csv(s.csv, "symbol,ts_ns,side,size,wait_s,touched,passed,filled,gain_c");
    printf("%8s %6s | %8s %8s | %8s %8s | %10s %10s %12s\n", "", "", "price", "price", "replay", "replay", "reached", "replay",
           "never");
    printf("%8s %6s | %8s %8s | %8s %8s | %10s %10s %12s\n", "shares", "wait s", "reached%", "passed %", "any %", "full %", "gain",
           "gain", "filled gain");
    for (int size : sizes)
        for (int wait : waits_s) {
            double n = 0, touched = 0, passed = 0, any = 0, full = 0;
            std::vector<double> naive, real, phantom;
            for (size_t j = 0; j < jobs.size(); j++) {
                if (keys[j].size != size || keys[j].wait != wait) continue;
                const Injection& in = jobs[j].orders[0];
                const Cost& c = in.side == Side::Buy ? out[j].bought : out[j].sold;
                auto gain = [&](uint64_t at) {
                    return (in.side == Side::Buy ? 1 : -1) * (touch_at(s, at + kLater).mid() - in.price) / 100;
                };
                n++;
                touched += keys[j].touched != 0;
                passed += keys[j].passed != 0;
                any += c.qty > 0;
                full += c.qty == size;
                if (keys[j].touched) naive.push_back(gain(keys[j].touched));
                if (c.qty) real.push_back(gain(out[j].first_fill_ts));
                if (keys[j].touched && !c.qty) phantom.push_back(naive.back());
                if (csv.f)
                    fprintf(csv.f.get(), "%s,%llu,%s,%d,%d,%d,%d,%lld,%.4f\n", t.symbol.c_str(), (unsigned long long)in.ts,
                            name(in.side), size, wait, keys[j].touched != 0, keys[j].passed != 0, (long long)c.qty,
                            c.qty ? real.back() : NAN);
            }
            printf("%8d %6d | %8.1f %8.1f | %8.1f %8.1f | %10.3f %10.3f %12.3f\n", size, wait, 100 * touched / n, 100 * passed / n,
                   100 * any / n, 100 * full / n, mean(naive), mean(real), mean(phantom));
        }
}

static std::vector<Job> spread(const Setup& s, int worlds, int size) {
    std::vector<Job> jobs;
    const uint64_t first = s.tape.open + kMargin, span = s.tape.close - s.tape.open - 2 * kMargin;
    for (int i = 0; i < worlds; i++)
        jobs.push_back({{{first + span * uint64_t(i) / uint64_t(worlds), i % 2 ? Side::Buy : Side::Sell, size}}, s.rules});
    return jobs;
}

void anatomy(const Setup& s, int worlds, int size) {
    const std::vector<Job> jobs = spread(s, worlds, size);
    const SharedDay shared(s.tape, s.base);
    auto measure = [&](const Tape& t, const Baseline& b) {
        std::vector<Anatomy> runs;
        for (int i = 0; i < 5; i++) runs.push_back(dissect(t, b, jobs));
        std::sort(runs.begin(), runs.end(), [](const Anatomy& x, const Anatomy& y) { return x.fork_us < y.fork_us; });
        return runs[runs.size() / 2];
    };
    const Anatomy plain = measure(s.tape, s.base), sh = measure(shared.tape, shared.base);
    printf("%s, %d worlds of %d shares, one at a time, median of 5 runs. %.0f MB of tape and baseline; the book is %.0f KB.\n",
           s.tape.symbol.c_str(), worlds, size, plain.data_mb, plain.book_kb);
    printf("%-26s %14s %14s\n", "microseconds per world", "ordinary", "shared");
    auto row = [](const char* what, double x, double y) { printf("%-26s %14.1f %14.1f\n", what, x, y); };
    row("copy: copy the book", plain.copy_us, sh.copy_us);
    row("copy: replay", plain.copy_run_us, sh.copy_run_us);
    row("fork: fork()", plain.fork_us, sh.fork_us);
    row("fork: replay in child", plain.child_run_us, sh.child_run_us);
    row("fork: start, exit, wait", plain.reap_us, sh.reap_us);
    row("fork: page faults (count)", plain.child_faults, sh.child_faults);
    row("copy: total", plain.copy_us + plain.copy_run_us, sh.copy_us + sh.copy_run_us);
    row("fork: total", plain.fork_us + plain.child_run_us + plain.reap_us, sh.fork_us + sh.child_run_us + sh.reap_us);
}

void bench(const Setup& s, int worlds, int size) {
    const std::vector<Job> jobs = spread(s, worlds, size);
    printf("%s, %d worlds of %d shares, %d workers\n", s.tape.symbol.c_str(), worlds, size, s.workers);
    struct Row {
        const char* name;
        Method how;
        int workers;
    };
    const Row rows[] = {{"scratch", Method::Scratch, 1}, {"copy", Method::Copy, 1},         {"fork", Method::Fork, 1},
                        {"scratch", Method::Scratch, s.workers}, {"copy", Method::Copy, s.workers}, {"fork", Method::Fork, s.workers}};
    std::vector<double> best(std::size(rows), INFINITY);
    for (int round = 0; round < 3; round++)
        for (size_t r = 0; r < std::size(rows); r++) {
            const auto t0 = std::chrono::steady_clock::now();
            run_jobs(s.tape, s.base, jobs, rows[r].how, rows[r].workers);
            best[r] = std::min(best[r], std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        }
    printf("%-8s %8s %10s %14s %10s\n", "method", "workers", "best of 3", "per world", "vs scratch");
    for (size_t r = 0; r < std::size(rows); r++)
        printf("%-8s %8d %8.2f s %11.3f ms %9.1fx\n", rows[r].name, rows[r].workers, best[r], best[r] * 1e3 / worlds,
               best[r < 3 ? 0 : 3] / best[r]);
}

}  // namespace bf
