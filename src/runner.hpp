// Runs many what-if worlds that start at different moments of one day.
#pragma once
#include <memory_resource>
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

// Memory that stays shared across fork() instead of becoming copy-on-write.
// Linux does not copy page table entries for shared mappings; the child looks
// up the pages it touches when it touches them. For large data that children
// only read, that makes fork() cheaper.
class SharedMemory : public std::pmr::memory_resource {
    void* do_allocate(size_t bytes, size_t align) override;
    void do_deallocate(void* p, size_t bytes, size_t align) override;
    bool do_is_equal(const std::pmr::memory_resource& o) const noexcept override { return this == &o; }
};

// Where the time goes when each world is a child process, and when it is a
// copy. All times are microseconds per world, one world at a time.
struct Anatomy {
    double copy_us, copy_run_us;                                // copy the book; replay in place
    double fork_us, child_run_us, reap_us;                      // fork() itself; replay in the child; the rest until wait() returns
    double child_faults;                                        // page faults the child took
    double book_kb, data_mb;                                    // what is copied; what the child can see
};
Anatomy dissect(const Tape& t, const Baseline& base, const std::vector<Job>& jobs);

// Results are in the order of jobs and do not depend on method or workers.
std::vector<Outcome> run_jobs(const Tape& t, const Baseline& base, const std::vector<Job>& jobs, Method how, int workers);

}  // namespace bf
