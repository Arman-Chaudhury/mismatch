// Runs many what-if worlds that start at different moments of one day.
#pragma once
#include <vector>

#include "world.hpp"

namespace bf {

struct Job {
    std::vector<Injection> orders;  // sorted by time, not empty
    Rules rules;
};

enum class Method {
    Fork,     // one pass over the day; fork() a child at each moment
    Copy,     // one pass over the day; copy the Book for a pool of threads
    Scratch,  // rebuild the book from the start of the day for every job
};

// Results are in the order of jobs and do not depend on method or workers.
std::vector<Outcome> run_jobs(const Tape& t, const Baseline& base, const std::vector<Job>& jobs, Method how, int workers);

}  // namespace bf
