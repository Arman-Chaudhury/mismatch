// The questions Mismatch was built to answer.
#pragma once
#include <string>
#include <vector>

#include "runner.hpp"

namespace bf {

// The same data in memory that fork() shares instead of copying on write.
struct SharedDay {
    SharedDay(const Tape& t, const Baseline& b);
    SharedMemory memory;  // first, so it outlives what is in it
    Tape tape;
    Baseline base;
};

struct Setup {
    const Tape& tape;
    const Baseline& base;
    Rules rules;
    Method how = Method::Copy;
    int workers = 1;
    std::string csv;  // write one row per world here, if not empty
};

// One market order at a time: how much does it change, and for how long?
void probe(const Setup& s, const std::vector<int>& sizes, int every_s);

// A large order bought or sold in equal slices. Prices it four ways, from
// the least to the most careful backtest.
void slices(const Setup& s, const std::vector<int>& totals, int count, const std::vector<int>& gaps_s, int every_s);

// A simple strategy: when the best bid is much larger than the best ask, or
// the reverse, trade in that direction and get out hold_s later.
void imbalance(const Setup& s, const std::vector<int>& sizes, double threshold, int hold_s, int every_s);

// One order waiting in line at the best price for a while. Compares three
// ways of deciding whether it traded: the market reaching its price fills it,
// only the market going beyond its price fills it, or it waits its turn.
void waiting(const Setup& s, const std::vector<int>& sizes, const std::vector<int>& waits_s, int every_s);

// Times the three ways of running the same worlds.
void bench(const Setup& s, int worlds, int size);

// Splits the cost of a world into its parts, for fork() and for copying.
// Runs twice: with the day's data in ordinary memory, then in shared memory.
void anatomy(const Setup& s, int worlds, int size);

}  // namespace bf
