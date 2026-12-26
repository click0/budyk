// SPDX-License-Identifier: BSD-3-Clause
#include "daemon/gpu_reader.h"

#include "core/clock.h"
#include "rules/exec_action.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

namespace budyk {

// Everything the thread touches, held by it too: a reader stopped while
// its run cannot be ended (a driver that hangs) is gone before the thread.
struct GpuReader::State {
    State(std::string p, int interval, int timeout, int retry)
        : program(std::move(p)), interval_s(interval), timeout_s(timeout),
          retry_s(std::max(interval, retry)) {}

    const std::string program;
    const int         interval_s;
    const int         timeout_s;
    const int         retry_s;       // after a run that failed

    std::mutex              mtx;
    std::condition_variable cv;
    std::atomic<bool>       cancel{false};
    bool      started  = false;
    bool      stopping = false;
    bool      ended    = false;      // the thread is about to return
    pthread_t thread{};

    uint64_t  expected_ns = 0;       // the next tick that reads the GPUs, 0: none
    uint64_t  allowed_ns  = 0;       // no run before this
    uint64_t  took_ns     = 2000000000ULL;   // the last run; unknown yet: 2 s
    uint64_t  running_ns  = 0;       // a run under way began then, 0: none
    uint64_t  read_ns     = 0;       // the reading's end, 0: no reading
    bool      failed      = false;   // the last run
    bool      ever_read   = false;
    bool      hang_said   = false;
    std::string              logged;   // the last failure or warning said
    std::vector<budyk_gpu_c> gpus;

    // When the run for a tick at `expected` starts: as long before it as
    // the last run took, half as long again, and a quarter second.
    uint64_t start_at(uint64_t expected) const {
        const uint64_t lead = took_ns + took_ns / 2 + 250000000ULL;
        return std::max(expected > lead ? expected - lead : 0, allowed_ns);
    }
    void     run();
    void     loop();
    static void* enter(void* self);
};

namespace {

constexpr uint64_t kSec = 1000000000ULL;
constexpr size_t   kMaxOutput = 64 * 1024;   // some 400 GPUs; a pipe holds no more
constexpr size_t   kMaxSaid   = 300;

// What a child that has ended left in a pipe: a grandchild may still hold
// the other end, so it is read as far as it goes, not to its end.
std::string drain(int fd) {
    std::string s;
    char buf[4096];
    while (s.size() < kMaxOutput) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        s.append(buf, static_cast<size_t>(n));
    }
    return s;
}

struct Pipe {
    int fd[2] = {-1, -1};
    int open() {
        if (::pipe2(fd, O_CLOEXEC) != 0) return -errno;
        const int fl = ::fcntl(fd[0], F_GETFL);
        if (fl < 0 || ::fcntl(fd[0], F_SETFL, fl | O_NONBLOCK) != 0) return -errno;
        return 0;
    }
    ~Pipe() {
        if (fd[0] >= 0) ::close(fd[0]);
        if (fd[1] >= 0) ::close(fd[1]);
    }
};

} // namespace

uint32_t gpu_parse(const std::string& text, budyk_gpu_c* gpus, uint32_t cap, std::string* other) {
    uint32_t n = 0;
    if (other != nullptr) other->clear();
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        budyk_gpu_c g;
        if (budyk_gpu_line(line.c_str(), &g) != 0) {
            if (n < cap) gpus[n++] = g;
            continue;
        }
        if (other == nullptr || !other->empty()) continue;
        // One line for the log: the program's own words, no control bytes.
        for (const char c : line) {
            const auto u = static_cast<unsigned char>(c);
            if (other->size() < kMaxSaid) other->push_back(u < 0x20 || u == 0x7F ? ' ' : c);
        }
        const size_t b = other->find_first_not_of(' ');
        other->erase(0, b == std::string::npos ? other->size() : b);
        while (!other->empty() && other->back() == ' ') other->pop_back();
    }
    return n;
}

// One run, on the thread, the lock not held.
void GpuReader::State::run() {
    static const char* const kQuery = "--query-gpu=" BUDYK_GPU_QUERY;
    std::string why;                 // it failed
    std::string warning;             // it read, and complained
    std::vector<budyk_gpu_c> read;
    const uint64_t begun = now_monotonic_ns();

    Pipe out, err;
    int prc = out.open();
    if (prc == 0) prc = err.open();
    if (prc != 0) {
        why = std::string("cannot make a pipe for its output: ") + std::strerror(-prc);
    } else {
        const char* const argv[] = {program.c_str(), kQuery, "--format=csv,noheader,nounits", nullptr};
        ExecOptions opt;
        opt.stdout_fd           = out.fd[1];
        opt.stderr_fd           = err.fd[1];
        opt.limit_address_space = false;     // the driver's library maps far more than it uses
        ExecResult res{};
        const int rc = exec_command(argv, timeout_s, &res, &cancel, &opt);
        std::string said, said_err;
        read.resize(BUDYK_MAX_GPUS);
        read.resize(gpu_parse(drain(out.fd[0]), read.data(), BUDYK_MAX_GPUS, &said));
        if (said.empty()) {
            budyk_gpu_c none[1];
            gpu_parse(drain(err.fd[0]), none, 0, &said_err);
            said = said_err;
        }
        if (rc != 0) {
            why = exec_describe(rc) + std::string(": ") + std::strerror(res.err);
        } else if (res.cancelled) {
            return;
        } else if (res.timed_out) {
            why = "it did not finish in " + std::to_string(timeout_s) + " s";
        } else if (res.signal != 0) {
            why = "it was killed by signal " + std::to_string(res.signal);
        } else if (res.exit_status == 127 && read.empty() && said.empty()) {
            why = "it cannot be run (not installed, or not in PATH: collection.gpu.nvidia_smi "
                  "takes its full path)";
        } else if (read.empty()) {
            why = !said.empty() ? said : "it listed no GPU";
            if (res.exit_status != 0) why += " (exit status " + std::to_string(res.exit_status) + ")";
        } else if (res.exit_status != 0) {
            // It read a GPU and complained of another, or of its infoROM.
            warning = (said.empty() ? std::string("no reason given") : said) + " (exit status " +
                      std::to_string(res.exit_status) + ")";
        }
    }
    const uint64_t done = now_monotonic_ns();

    std::lock_guard<std::mutex> g(mtx);
    took_ns = done - begun;
    failed  = !why.empty();
    if (failed) {
        read_ns    = 0;
        allowed_ns = begun + static_cast<uint64_t>(retry_s) * kSec;
        if (why != logged) {
            std::fprintf(stderr, "budyk: reading the GPUs failed: %s: %s; left out until it reads, "
                                 "tried again every %d s\n",
                         program.c_str(), why.c_str(), retry_s);
        }
        logged = why;
        return;
    }
    gpus       = std::move(read);
    read_ns    = done;
    allowed_ns = begun + static_cast<uint64_t>(interval_s) * kSec;
    if (!warning.empty()) {
        if (warning != logged) {
            std::fprintf(stderr, "budyk: %s read %zu GPU(s) and said: %s\n", program.c_str(),
                         gpus.size(), warning.c_str());
        }
    } else if (!ever_read || !logged.empty()) {
        std::fprintf(stderr, "budyk: %s reads %zu GPU(s)\n", program.c_str(), gpus.size());
    }
    ever_read = true;
    logged    = warning;
}

void GpuReader::State::loop() {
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
        lk.unlock();
        run();
        lk.lock();
        running_ns = 0;
    }
    ended = true;
    cv.notify_all();
}

void* GpuReader::State::enter(void* self) {
    std::unique_ptr<std::shared_ptr<State>> held(static_cast<std::shared_ptr<State>*>(self));
    (*held)->loop();
    return nullptr;
}

GpuReader::GpuReader(std::string program, int interval_s, int timeout_s, int retry_s)
    : st_(new State(std::move(program), interval_s > 0 ? interval_s : 1,
                    timeout_s > 0 ? timeout_s : 1, retry_s)) {}

GpuReader::~GpuReader() { stop(kDefaultGraceMs); }

int GpuReader::start() {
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

void GpuReader::expect(uint64_t mono_ns) {
    State& s = *st_;
    bool wake = false;
    {
        std::lock_guard<std::mutex> g(s.mtx);
        // A thread that waits for a later start, or for none, is woken; one
        // that starts sooner looks again by itself (at L3 every tick moves
        // the time on, and most start no run).
        wake = mono_ns != 0 && (s.expected_ns == 0 || s.start_at(mono_ns) < s.start_at(s.expected_ns));
        s.expected_ns = mono_ns;
    }
    if (wake) s.cv.notify_all();
}

GpuReader::Result GpuReader::take(uint64_t now_ns, budyk_gpus_c* t, budyk_detail_c* d) {
    *t = budyk_gpus_c{};
    if (d != nullptr) d->ngpus = 0;
    State& s = *st_;
    std::lock_guard<std::mutex> g(s.mtx);
    const uint64_t good_for = static_cast<uint64_t>(s.interval_s) * 2 * kSec + s.took_ns + 2 * kSec;
    if (s.read_ns != 0 && (now_ns <= s.read_ns || now_ns - s.read_ns <= good_for)) {
        for (const budyk_gpu_c& x : s.gpus) {
            budyk_gpus_add(t, &x);
            if (d != nullptr && d->ngpus < BUDYK_MAX_GPUS) d->gpus[d->ngpus++] = x;
        }
        t->present  = 1;
        s.hang_said = false;
        return Result::Read;
    }
    if (s.running_ns != 0 && now_ns > s.running_ns &&
        now_ns - s.running_ns > static_cast<uint64_t>(s.timeout_s + 5) * kSec) {
        if (!s.hang_said) {
            std::fprintf(stderr, "budyk: %s does not end, killed %d s after it started: the driver "
                                 "hangs; no GPUs until it does\n", s.program.c_str(), s.timeout_s);
        }
        s.hang_said = true;
        return Result::Failed;
    }
    return s.failed ? Result::Failed : Result::Waiting;
}

void GpuReader::stop(int grace_ms) {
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
    std::fprintf(stderr, "budyk: %s does not end: left behind\n", s.program.c_str());
    ::pthread_detach(s.thread);
}

} // namespace budyk
