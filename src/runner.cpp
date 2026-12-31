#include "runner.hpp"

#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <numeric>
#include <stdexcept>
#include <thread>

namespace bf {
namespace {

// Memory that parent and children both see, unlike the rest of the process,
// which fork() makes copy-on-write.
class SharedOutcomes {
   public:
    explicit SharedOutcomes(size_t n) : bytes_(std::max<size_t>(n, 1) * sizeof(Slot)) {
        void* p = mmap(nullptr, bytes_, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) throw std::runtime_error(std::string("mmap: ") + strerror(errno));
        slots_ = static_cast<Slot*>(p);
    }
    ~SharedOutcomes() { munmap(slots_, bytes_); }
    SharedOutcomes(const SharedOutcomes&) = delete;
    SharedOutcomes& operator=(const SharedOutcomes&) = delete;

    void put(size_t i, const Outcome& o) {
        slots_[i].o = o;
        slots_[i].done = 1;
    }
    const Outcome& get(size_t i) const {
        if (!slots_[i].done) throw std::runtime_error("a child exited without a result");
        return slots_[i].o;
    }

   private:
    struct Slot {
        Outcome o;
        int done;
    };
    size_t bytes_;
    Slot* slots_;
};

void reap_one() {
    int status;
    pid_t pid;
    do pid = wait(&status);
    while (pid < 0 && errno == EINTR);
    if (pid < 0) throw std::runtime_error(std::string("wait: ") + strerror(errno));
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) throw std::runtime_error("a child process failed");
}

struct Moments {
    std::vector<size_t> order;  // job indexes, earliest start first
    std::vector<size_t> from;   // per job, the first event it replays
};

Moments schedule(const Tape& t, const std::vector<Job>& jobs) {
    Moments m;
    m.order.resize(jobs.size());
    std::iota(m.order.begin(), m.order.end(), 0);
    for (const Job& j : jobs) m.from.push_back(first_event_after(t, j.orders.at(0).ts));
    std::stable_sort(m.order.begin(), m.order.end(), [&](size_t a, size_t b) { return m.from[a] < m.from[b]; });
    return m;
}

void advance(Book& b, const Tape& t, size_t& at, size_t to) {
    for (; at < to; at++) apply(b, t.events[at], {});
}

std::vector<Outcome> by_fork(const Tape& t, const Baseline& base, const std::vector<Job>& jobs, int workers) {
    const Moments m = schedule(t, jobs);
    SharedOutcomes shared(jobs.size());
    Book b;
    size_t at = 0;
    int running = 0;
    fflush(nullptr);  // or children would inherit, and might repeat, buffered output
    try {
        for (size_t j : m.order) {
            advance(b, t, at, m.from[j]);
            if (running == workers) reap_one(), running--;
            const pid_t pid = fork();
            if (pid < 0) throw std::runtime_error(std::string("fork: ") + strerror(errno));
            if (pid == 0) {
                // The child owns a private view of b, so it moves it, not copies it.
                try {
                    shared.put(j, run_world(t, base, std::move(b), at, jobs[j].orders, jobs[j].rules));
                } catch (...) {
                    _exit(1);
                }
                _exit(0);  // skip destructors and atexit handlers: they are the parent's
            }
            running++;
        }
        for (; running; running--) reap_one();
    } catch (...) {
        while (wait(nullptr) > 0) {}
        throw;
    }
    std::vector<Outcome> out;
    for (size_t j = 0; j < jobs.size(); j++) out.push_back(shared.get(j));
    return out;
}

std::vector<Outcome> by_copy(const Tape& t, const Baseline& base, const std::vector<Job>& jobs, int workers) {
    const Moments m = schedule(t, jobs);
    std::vector<Outcome> out(jobs.size());
    struct Work {
        size_t job;
        Book book;
    };
    std::deque<Work> queue;
    std::mutex mu;
    std::condition_variable room, ready;
    bool finished = false;
    std::vector<std::thread> pool;
    for (int w = 0; w < workers; w++)
        pool.emplace_back([&] {
            for (;;) {
                std::unique_lock lock(mu);
                ready.wait(lock, [&] { return finished || !queue.empty(); });
                if (queue.empty()) return;
                Work k = std::move(queue.front());
                queue.pop_front();
                lock.unlock();
                room.notify_one();
                out[k.job] = run_world(t, base, std::move(k.book), m.from[k.job], jobs[k.job].orders, jobs[k.job].rules);
            }
        });
    Book b;
    size_t at = 0;
    for (size_t j : m.order) {
        advance(b, t, at, m.from[j]);
        Work k{j, b};
        std::unique_lock lock(mu);
        room.wait(lock, [&] { return queue.size() < size_t(workers); });
        queue.push_back(std::move(k));
        lock.unlock();
        ready.notify_one();
    }
    {
        std::lock_guard lock(mu);
        finished = true;
    }
    ready.notify_all();
    for (auto& th : pool) th.join();
    return out;
}

std::vector<Outcome> from_scratch(const Tape& t, const Baseline& base, const std::vector<Job>& jobs, int workers) {
    const Moments m = schedule(t, jobs);
    std::vector<Outcome> out(jobs.size());
    std::atomic<size_t> next{0};
    std::vector<std::thread> pool;
    for (int w = 0; w < workers; w++)
        pool.emplace_back([&] {
            for (size_t j; (j = next++) < jobs.size();) {
                Book b;
                size_t at = 0;
                advance(b, t, at, m.from[j]);
                out[j] = run_world(t, base, std::move(b), at, jobs[j].orders, jobs[j].rules);
            }
        });
    for (auto& th : pool) th.join();
    return out;
}

}  // namespace

std::vector<Outcome> run_jobs(const Tape& t, const Baseline& base, const std::vector<Job>& jobs, Method how, int workers) {
    workers = std::max(workers, 1);
    switch (how) {
        case Method::Fork: return by_fork(t, base, jobs, workers);
        case Method::Copy: return by_copy(t, base, jobs, workers);
        case Method::Scratch: return from_scratch(t, base, jobs, workers);
    }
    return {};
}

}  // namespace bf
