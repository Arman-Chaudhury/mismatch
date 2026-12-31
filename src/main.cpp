#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "experiments.hpp"
#include "replay.hpp"
#include "synth.hpp"

using namespace mm;

static int cmd_verify(int argc, char** argv) {
    if (argc < 2) throw std::runtime_error("usage: mismatch verify FEED SYMBOL...");
    bool ok = true;
    uint64_t messages = 0, executions = 0, wrong = 0;
    printf("%-6s %10s %10s %10s %12s %12s %8s\n", "symbol", "messages", "takers", "fills", "wrong fills", "wrong books", "seconds");
    for (int i = 1; i < argc; i++) {
        Tape t = load_tape(argv[0], argv[i]);
        auto t0 = std::chrono::steady_clock::now();
        VerifyResult v = verify(t);
        double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        printf("%-6s %10llu %10llu %10llu %12llu %12llu %8.2f\n", argv[i], (unsigned long long)t.messages,
               (unsigned long long)v.takes, (unsigned long long)v.executions, (unsigned long long)v.wrong_takes,
               (unsigned long long)v.wrong_books, s);
        if (!v.ok()) printf("       first problem: %s\n", v.first_problem.c_str());
        ok &= v.ok();
        messages += t.messages, executions += v.executions, wrong += v.wrong_takes;
    }
    printf("total  %10llu messages, %llu fills, %llu wrong\n", (unsigned long long)messages, (unsigned long long)executions,
           (unsigned long long)wrong);
    return ok ? 0 : 1;
}

static const char* kUsage =
    "usage: mismatch COMMAND FEED SYMBOL [options]\n"
    "\n"
    "  verify FEED SYMBOL...   replay the day and check it against the feed\n"
    "  probe                   one market order at a time: --sizes --every\n"
    "  slices                  one order split up: --sizes --count --gaps --every\n"
    "  imbalance               a simple strategy: --sizes --threshold --hold --every\n"
    "  waiting                 an order that waits in line: --sizes --waits --every\n"
    "  bench                   time fork, copy and scratch: --worlds --size\n"
    "  anatomy                 where fork and copy spend it: --worlds --size\n"
    "  synth OUT N SEED        write a random feed for symbol TEST\n"
    "\n"
    "  --sizes 100,500   shares per order      --every 60      seconds between starts\n"
    "  --chase           incoming orders pay any price to fill\n"
    "  --requote         traders replace orders even after they were filled\n"
    "  --method copy     or fork, or scratch   --workers N     --csv FILE\n"
    "  --shared          keep the day's data in shared memory, for --method fork\n";

struct Options {
    std::map<std::string, std::string> v;

    Options(int argc, char** argv) {
        static const char* const flags[] = {"--chase", "--requote", "--shared"};
        static const char* const valued[] = {"--sizes", "--every", "--count",  "--gaps", "--waits",    "--threshold", "--hold",
                                             "--worlds", "--size", "--method", "--workers", "--csv"};
        for (int i = 0; i < argc; i++) {
            const std::string a = argv[i];
            if (std::find(std::begin(flags), std::end(flags), a) != std::end(flags)) v[a] = "1";
            else if (std::find(std::begin(valued), std::end(valued), a) == std::end(valued)) throw std::runtime_error("unknown option " + a);
            else if (i + 1 == argc) throw std::runtime_error(a + " needs a value");
            else v[a] = argv[++i];
        }
    }
    std::string text(const char* k, const char* d) const { return v.count(k) ? v.at(k) : d; }
    int number(const char* k, int d) const { return v.count(k) ? positive(v.at(k)) : d; }
    std::vector<int> list(const char* k, const char* d) const {
        std::vector<int> out;
        std::stringstream ss(text(k, d));
        for (std::string x; std::getline(ss, x, ',');) out.push_back(positive(x));
        if (out.empty()) throw std::runtime_error(std::string(k) + " is empty");
        return out;
    }
    static int positive(const std::string& x) {
        size_t used = 0;
        int n = 0;
        try {
            n = std::stoi(x, &used);
        } catch (const std::exception&) {
        }
        if (n <= 0 || used != x.size()) throw std::runtime_error("expected a positive whole number, got " + x);
        return n;
    }
};

static int cmd_experiment(const std::string& cmd, int argc, char** argv) {
    if (argc < 2) throw std::runtime_error("usage: mismatch " + cmd + " FEED SYMBOL [options]");
    const Options o(argc - 2, argv + 2);
    const std::string how = o.text("--method", "copy");
    if (how != "fork" && how != "copy" && how != "scratch") throw std::runtime_error("unknown method " + how);

    Tape tape = load_tape(argv[0], argv[1]);
    if (!tape.open || !tape.close) throw std::runtime_error("the feed has no market open or close");
    Baseline base = record_baseline(tape);
    std::optional<SharedDay> shared;
    if (o.v.count("--shared")) {
        shared.emplace(tape, base);
        // Let go of the ordinary copy, or fork() would still pay for it.
        tape = Tape{};
        base = Baseline{};
    }
    const Setup s{shared ? shared->tape : tape,
                  shared ? shared->base : base,
                  {o.v.count("--chase") > 0, o.v.count("--requote") > 0},
                  how == "fork" ? Method::Fork : how == "copy" ? Method::Copy : Method::Scratch,
                  o.number("--workers", int(std::max(1u, std::thread::hardware_concurrency()))),
                  o.text("--csv", "")};
    if (cmd == "probe") probe(s, o.list("--sizes", "100,500,1000,5000"), o.number("--every", 60));
    if (cmd == "slices")
        slices(s, o.list("--sizes", "1000,5000,10000"), o.number("--count", 10), o.list("--gaps", "1,10,60"), o.number("--every", 300));
    if (cmd == "imbalance") {
        const double th = std::stod(o.text("--threshold", "0.6"));
        imbalance(s, o.list("--sizes", "100,500,1000,5000"), th, o.number("--hold", 10), o.number("--every", 15));
    }
    if (cmd == "waiting") waiting(s, o.list("--sizes", "100,1000"), o.list("--waits", "10,60"), o.number("--every", 60));
    if (cmd == "anatomy") anatomy(s, o.number("--worlds", 200), o.number("--size", 500));
    if (cmd == "bench") bench(s, o.number("--worlds", 200), o.number("--size", 500));
    return 0;
}

int main(int argc, char** argv) try {
    const std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "verify") return cmd_verify(argc - 2, argv + 2);
    if (cmd == "synth" && argc == 5) {
        SynthFeed::write(argv[2], Options::positive(argv[3]), uint32_t(Options::positive(argv[4])));
        return 0;
    }
    for (const char* c : {"probe", "slices", "imbalance", "waiting", "anatomy", "bench"})
        if (cmd == c) return cmd_experiment(cmd, argc - 2, argv + 2);
    fputs(kUsage, stderr);
    return 2;
} catch (const std::exception& e) {
    fprintf(stderr, "mismatch: %s\n", e.what());
    return 1;
}
