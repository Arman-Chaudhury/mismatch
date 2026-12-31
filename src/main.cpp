#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include "replay.hpp"

using namespace bf;

static int cmd_verify(int argc, char** argv) {
    if (argc < 2) throw std::runtime_error("usage: butterfly verify FEED SYMBOL...");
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

int main(int argc, char** argv) try {
    if (argc >= 2 && !strcmp(argv[1], "verify")) return cmd_verify(argc - 2, argv + 2);
    fprintf(stderr, "usage: butterfly verify FEED SYMBOL...\n");
    return 2;
} catch (const std::exception& e) {
    fprintf(stderr, "butterfly: %s\n", e.what());
    return 1;
}
