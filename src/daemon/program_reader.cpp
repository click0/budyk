// SPDX-License-Identifier: BSD-3-Clause
#include "daemon/program_reader.h"

#include "core/clock.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <utility>

#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

namespace budyk {

namespace {

constexpr uint64_t kSec      = 1000000000ULL;
constexpr size_t   kMaxErr   = 64 * 1024;
constexpr size_t   kMaxWords = 300;
constexpr int      kBaselineGapS = 2;   // between a run that made a baseline and the next

} // namespace

// Everything the thread touches, held by it too: a reader stopped while
// its run cannot be ended is gone before the thread.
struct ProgramReader::State {
    State(std::shared_ptr<Job> j, Names n, int interval, int timeout, int retry)
        : job(std::move(j)), names(std::move(n)), interval_s(interval > 0 ? interval : 1),
          timeout_s(timeout > 0 ? timeout : 1), retry_s(std::max(interval_s, retry)) {}

    const std::shared_ptr<Job> job;
    const Names                names;
    const int                  interval_s;
    const int                  timeout_s;
    const int                  retry_s;       // after a run that failed

    std::mutex              mtx;
    std::condition_variable cv;
    std::atomic<bool>       cancel{false};
    bool      started  = false;
    bool      stopping = false;
    bool      ended    = false;      // the thread is about to return
    pthread_t thread{};

    uint64_t  expected_ns = 0;       // the next tick that reads the group, 0: none
    uint64_t  allowed_ns  = 0;       // no run before this
    uint64_t  took_ns     = 2 * kSec;   // the last run; unknown yet: 2 s
    uint64_t  running_ns  = 0;       // a run under way began then, 0: none
    uint64_t  read_ns     = 0;       // the reading's end, 0: no reading
    bool      paused      = true;    // no tick read the group since the last run
    bool      failed      = false;   // the last run
    bool      ever_read   = false;
    bool      hang_said   = false;
    std::string logged;              // the last failure or warning said

    // When the run for a tick at `expected` starts: as long before it as
    // the last run took, half as long again, and a quarter second.
    uint64_t start_at(uint64_t expected) const {
        const uint64_t lead = took_ns + took_ns / 2 + 250000000ULL;
        return std::max(expected > lead ? expected - lead : 0, allowed_ns);
    }
    void     run(bool resumed);
    void     loop();
    static void* enter(void* self);
};

// One run, on the thread, the lock not held.
void ProgramReader::State::run(bool resumed) {
    const uint64_t begun = now_monotonic_ns();
    const Outcome  o     = job->run(cancel, resumed);
    if (o.cancelled) return;
    const uint64_t done = now_monotonic_ns();

    std::lock_guard<std::mutex> g(mtx);
    took_ns = done - begun;
    failed  = !o.why.empty();
    if (failed) {
        read_ns    = 0;
        allowed_ns = begun + static_cast<uint64_t>(retry_s) * kSec;
        if (o.why != logged) {
            std::fprintf(stderr, "budyk: reading %s failed: %s: %s; left out until it reads, "
                                 "tried again every %d s\n",
                         names.what, names.program.c_str(), o.why.c_str(), retry_s);
        }
        logged = o.why;
        return;
    }
    if (o.baseline) {
        read_ns    = 0;
        allowed_ns = begun + static_cast<uint64_t>(std::min(interval_s, kBaselineGapS)) * kSec;
    } else {
        job->publish();
        read_ns    = done;
        allowed_ns = begun + static_cast<uint64_t>(interval_s) * kSec;
    }
    if (!o.warning.empty()) {
        if (o.warning != logged) {
            std::fprintf(stderr, "budyk: %s read %s and said: %s\n", names.program.c_str(),
                         o.read.c_str(), o.warning.c_str());
        }
    } else if (!ever_read || !logged.empty()) {
        std::fprintf(stderr, "budyk: %s reads %s\n", names.program.c_str(), o.read.c_str());
    }
    ever_read = true;
    logged    = o.warning;
}

void ProgramReader::State::loop() {
    std::unique_lock<std::mutex> lk(mtx);
    while (!stopping) {
        if (expected_ns == 0) {
            cv.wait(lk);
            continue;
        }
        const uint64_t now = now_monotonic_ns();
        const uint64_t at  = start_at(expected_ns);
        if (now < at) {
            cv.wait_for(lk, std::chrono::nanoseconds(at - now));
            continue;
        }
        // One run for a tick: the next is the next tick's to ask for.
        expected_ns = 0;
        running_ns  = now;
        const bool resumed = paused;
        paused = false;
        lk.unlock();
        run(resumed);
        lk.lock();
        running_ns = 0;
    }
    ended = true;
    cv.notify_all();
}

void* ProgramReader::State::enter(void* self) {
    std::unique_ptr<std::shared_ptr<State>> held(static_cast<std::shared_ptr<State>*>(self));
    (*held)->loop();
    return nullptr;
}

ProgramReader::ProgramReader(std::shared_ptr<Job> job, Names names, int interval_s, int timeout_s,
                             int retry_s)
    : st_(new State(std::move(job), std::move(names), interval_s, timeout_s, retry_s)) {}

ProgramReader::~ProgramReader() { stop(kDefaultGraceMs); }

int ProgramReader::start() {
    std::lock_guard<std::mutex> g(st_->mtx);
    if (st_->started || st_->stopping) return -EALREADY;
    auto* held = new std::shared_ptr<State>(st_);
    const int rc = ::pthread_create(&st_->thread, nullptr, &State::enter, held);
    if (rc != 0) {
        delete held;
        return -rc;
    }
    st_->started = true;
    return 0;
}

void ProgramReader::expect(uint64_t mono_ns) {
    State& s = *st_;
    bool wake = false;
    {
        std::lock_guard<std::mutex> g(s.mtx);
        // A thread that waits for a later start, or for none, is woken; one
        // that starts sooner looks again by itself (at L3 every tick moves
        // the time on, and most start no run).
        wake = mono_ns != 0 && (s.expected_ns == 0 || s.start_at(mono_ns) < s.start_at(s.expected_ns));
        s.expected_ns = mono_ns;
        if (mono_ns == 0) s.paused = true;
    }
    if (wake) s.cv.notify_all();
}

ProgramReader::Result ProgramReader::take(uint64_t now_ns, const std::function<void()>& copy) {
    State& s = *st_;
    std::lock_guard<std::mutex> g(s.mtx);
    const uint64_t good_for = static_cast<uint64_t>(s.interval_s) * 2 * kSec + s.took_ns + 2 * kSec;
    if (s.read_ns != 0 && (now_ns <= s.read_ns || now_ns - s.read_ns <= good_for)) {
        copy();
        s.hang_said = false;
        return Result::Read;
    }
    if (s.running_ns != 0 && now_ns > s.running_ns &&
        now_ns - s.running_ns > static_cast<uint64_t>(s.timeout_s + 5) * kSec) {
        if (!s.hang_said) {
            std::fprintf(stderr, "budyk: %s does not end, killed %d s after it started: %s\n",
                         s.names.program.c_str(), s.timeout_s, s.names.hung);
        }
        s.hang_said = true;
        return Result::Failed;
    }
    return s.failed ? Result::Failed : Result::Waiting;
}

void ProgramReader::stop(int grace_ms) {
    State& s = *st_;
    std::unique_lock<std::mutex> lk(s.mtx);
    if (s.stopping) return;
    s.stopping = true;
    if (!s.started) return;
    s.cancel.store(true);
    s.cv.notify_all();
    s.cv.wait_for(lk, std::chrono::milliseconds(grace_ms), [&s] { return s.ended; });
    const bool ended = s.ended;
    lk.unlock();
    if (ended) {
        ::pthread_join(s.thread, nullptr);
        return;
    }
    // Waiting for a process no signal ends: left behind with the state.
    std::fprintf(stderr, "budyk: %s does not end: left behind\n", s.names.program.c_str());
    ::pthread_detach(s.thread);
}

// --- A run's output ----------------------------------------------------------

namespace {

// One end a child writes to and one budyk reads, as far as there is
// something: a grandchild may still hold the child's, so it is never read
// to its end.
struct Pipe {
    int          fd[2] = {-1, -1};
    std::string* to    = nullptr;
    size_t       max   = 0;

    int open(std::string* into, size_t limit) {
        to  = into;
        max = limit;
        if (::pipe2(fd, O_CLOEXEC) != 0) return -errno;
        const int fl = ::fcntl(fd[0], F_GETFL);
        if (fl < 0 || ::fcntl(fd[0], F_SETFL, fl | O_NONBLOCK) != 0) return -errno;
        return 0;
    }
    void drain() {
        char buf[4096];
        // At most what a pipe holds, 16 times over: a program that prints
        // without end is stopped by its timeout, not by its output.
        for (int i = 0; i < 256; ++i) {
            const ssize_t n = ::read(fd[0], buf, sizeof(buf));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return;
            const size_t room = max > to->size() ? max - to->size() : 0;
            to->append(buf, std::min(static_cast<size_t>(n), room));
        }
    }
    ~Pipe() {
        if (fd[0] >= 0) ::close(fd[0]);
        if (fd[1] >= 0) ::close(fd[1]);
    }
};

struct Pipes { Pipe out, err; };

void drain_both(void* p) {
    static_cast<Pipes*>(p)->out.drain();
    static_cast<Pipes*>(p)->err.drain();
}

} // namespace

std::string run_program(const char* const argv[], int timeout_s, const std::atomic<bool>& cancel,
                        size_t max_output, ProgramOutput* o) {
    *o = ProgramOutput{};
    Pipes p;
    int prc = p.out.open(&o->out, max_output);
    if (prc == 0) prc = p.err.open(&o->err, kMaxErr);
    if (prc != 0) return std::string("cannot make a pipe for its output: ") + std::strerror(-prc);

    ExecOptions opt;
    opt.stdout_fd           = p.out.fd[1];
    opt.stderr_fd           = p.err.fd[1];
    opt.limit_address_space = false;     // a driver's library maps far more than it uses
    opt.on_wait             = drain_both;
    opt.on_wait_arg         = &p;
    const int rc = exec_command(argv, timeout_s, &o->res, &cancel, &opt);
    drain_both(&p);
    if (rc != 0) return exec_describe(rc) + std::string(": ") + std::strerror(o->res.err);
    if (o->res.cancelled) return "";
    if (o->res.timed_out) return "it did not finish in " + std::to_string(timeout_s) + " s";
    if (o->res.signal != 0) return "it was killed by signal " + std::to_string(o->res.signal);
    return "";
}

std::string program_words(const std::string& line) {
    std::string s;
    for (const char c : line) {
        const auto u = static_cast<unsigned char>(c);
        if (s.size() < kMaxWords) s.push_back(u < 0x20 || u == 0x7F ? ' ' : c);
    }
    const size_t b = s.find_first_not_of(' ');
    s.erase(0, b == std::string::npos ? s.size() : b);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

std::string first_program_words(const std::string& text) {
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string s = program_words(text.substr(at, end - at));
        if (!s.empty()) return s;
        at = end + 1;
    }
    return "";
}

} // namespace budyk
