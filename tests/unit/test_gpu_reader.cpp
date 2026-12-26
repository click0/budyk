// SPDX-License-Identifier: BSD-3-Clause
// The thread that runs nvidia-smi (src/daemon/gpu_reader.cpp), against
// scripts that print what the program does: a reading, a failure, a
// warning, a run that does not end, a stop in the middle of one.

#include "core/clock.h"
#include "core/sample.h"
#include "daemon/gpu_reader.h"

#include <cassert>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace budyk;

namespace {

constexpr uint64_t kSec = 1000000000ULL;
constexpr const char* kTwo =
    "echo '0, GPU-a, 97, 16384, 8192, 71, 65.25, 70.00, 30, Tesla T4'\n"
    "echo '1, GPU-b, [N/A], [N/A], [N/A], 40, [N/A], [N/A], [N/A], Old, one'\n";

std::string g_dir;

std::string slurp(const std::string& path) {
    std::ifstream f(path);
    std::ostringstream o;
    o << f.rdbuf();
    return o.str();
}

// The stand-in: a line in `runs` for each run, then `body`. Written
// aside and renamed: a run may be reading the old one.
std::string script(const char* name, const std::string& body) {
    const std::string path = g_dir + "/" + name, tmp = path + ".new";
    {
        std::ofstream f(tmp);
        f << "#!/bin/sh\nprintf '%s\\n' \"$*\" >> " << g_dir << "/runs\n" << body;
    }
    assert(::chmod(tmp.c_str(), 0755) == 0);
    assert(::rename(tmp.c_str(), path.c_str()) == 0);
    return path;
}

size_t runs() {
    const std::string s = slurp(g_dir + "/runs");
    size_t n = 0;
    for (const char c : s) n += c == '\n';
    return n;
}

void clear_runs() { ::unlink((g_dir + "/runs").c_str()); }

int g_stderr = 2;

// A failed assert() while stderr is the log: what it said goes to the
// real one.
void on_abort(int) {
    char buf[4096];
    const int fd = ::open((g_dir + "/log").c_str(), O_RDONLY);
    ssize_t n = 0;
    while (fd >= 0 && (n = ::read(fd, buf, sizeof(buf))) > 0) {
        if (::write(g_stderr, buf, static_cast<size_t>(n)) != n) break;
    }
}

// stderr into a file while it lives.
struct Log {
    int saved;
    Log() : saved(::dup(2)) {
        g_stderr = saved;
        const int fd = ::open((g_dir + "/log").c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_APPEND, 0600);
        assert(saved >= 0 && fd >= 0 && ::dup2(fd, 2) == 2);
        ::close(fd);
    }
    ~Log() { ::dup2(saved, 2); ::close(saved); g_stderr = 2; }
    std::string text() const { std::fflush(stderr); return slurp(g_dir + "/log"); }
    size_t count(const std::string& what) const {
        const std::string t = text();
        size_t n = 0;
        for (size_t p = t.find(what); p != std::string::npos; p = t.find(what, p + 1)) ++n;
        return n;
    }
};

// Ticks until the reader says `want`, 20 s at most.
bool until(GpuReader* r, GpuReader::Result want, budyk_gpus_c* t, budyk_detail_c* d = nullptr) {
    for (int i = 0; i < 2000; ++i) {
        if (r->take(now_monotonic_ns(), t, d) == want) return true;
        ::usleep(10000);
    }
    return false;
}

} // namespace

int main() {
    char tmpl[] = "/tmp/budyk_gpu_XXXXXX";
    assert(::mkdtemp(tmpl) != nullptr);
    g_dir = tmpl;
    std::signal(SIGABRT, on_abort);
    std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
    budyk_gpus_c t{};
    using R = GpuReader::Result;

    // 1. No run until a tick is said to read the GPUs; then one reading,
    //    the totals and the list, found by a name in PATH, asked for as
    //    the collector parses it. Ticks within the interval take it again
    //    with no run; one long after it has none.
    {
        Log log;
        script("nvidia-smi", kTwo);
        const std::string path = std::string(::getenv("PATH"));
        assert(::setenv("PATH", (g_dir + ":" + path).c_str(), 1) == 0);
        GpuReader r("nvidia-smi", 3600);
        assert(r.start() == 0 && r.start() == -EALREADY);
        t.count = 9; t.present = 1; d->ngpus = 9;
        assert(r.take(now_monotonic_ns(), &t, d.get()) == R::Waiting);
        assert(t.count == 0 && t.present == 0 && d->ngpus == 0);
        r.expect(0);
        r.expect(now_monotonic_ns() + 3600 * kSec);      // an hour ahead: not yet
        ::usleep(200000);
        assert(runs() == 0);
        r.expect(now_monotonic_ns() + kSec);
        assert(until(&r, R::Read, &t, d.get()));
        assert(t.present == 1 && t.count == 2 && t.max_util_percent == 97.0 && t.max_celsius == 71.0);
        assert(t.memory_used == 8192ULL << 20 && t.power_watts == 65.25);
        assert(d->ngpus == 2 && std::strcmp(d->gpus[0].name, "Tesla T4") == 0);
        assert(std::strcmp(d->gpus[1].name, "Old, one") == 0 && d->gpus[1].found == BUDYK_GPU_CELSIUS);
        assert(slurp(g_dir + "/runs") == "--query-gpu=" BUDYK_GPU_QUERY " --format=csv,noheader,nounits\n");
        r.expect(now_monotonic_ns());
        ::usleep(300000);
        assert(runs() == 1);
        assert(r.take(now_monotonic_ns() + 3600 * kSec, &t, nullptr) == R::Read && t.count == 2);
        assert(r.take(now_monotonic_ns() + 7300 * kSec, &t, d.get()) == R::Waiting);
        assert(t.count == 0 && d->ngpus == 0);
        r.stop(5000);
        r.stop(5000);
        r.expect(now_monotonic_ns());                    // harmless after it
        assert(r.start() == -EALREADY);
        assert(log.count("nvidia-smi reads 2 GPU(s)") == 1);
        assert(::setenv("PATH", path.c_str(), 1) == 0);
    }

    // 2. The interval passed, a tick has a run of its own.
    {
        Log log;
        clear_runs();
        GpuReader r(script("smi", kTwo), 1);
        assert(r.start() == 0);
        const uint64_t begun = now_monotonic_ns();
        while (runs() < 3 && now_monotonic_ns() - begun < 20 * kSec) {
            r.expect(now_monotonic_ns());
            ::usleep(20000);
        }
        const uint64_t took = now_monotonic_ns() - begun;
        assert(runs() >= 3 && took >= 2 * kSec);         // three runs, a second apart each
        assert(log.count("reads 2 GPU(s)") == 1);        // said once
    }

    // 3. The driver is not loaded: what nvidia-smi says and its status,
    //    said once however often it is tried, and no run before the wait
    //    is over. It is back: a reading, and said.
    {
        Log log;
        clear_runs();
        const std::string p = script("smi", "echo \"NVIDIA-SMI has failed because it couldn't "
                                            "communicate with the NVIDIA driver.\"\nexit 9\n");
        GpuReader r(p, 1, 20, 2);
        assert(r.start() == 0);
        const uint64_t begun = now_monotonic_ns();
        r.expect(begun);
        assert(until(&r, R::Failed, &t, d.get()) && t.present == 0 && d->ngpus == 0);
        while (runs() < 2 && now_monotonic_ns() - begun < 20 * kSec) {
            r.expect(now_monotonic_ns());
            ::usleep(20000);
        }
        assert(runs() >= 2 && now_monotonic_ns() - begun >= 2 * kSec);
        script("smi", kTwo);
        for (int i = 0; i < 1000 && r.take(now_monotonic_ns(), &t, nullptr) != R::Read; ++i) {
            r.expect(now_monotonic_ns());
            ::usleep(20000);
        }
        assert(t.count == 2);
        r.stop(5000);
        assert(log.count("communicate with the NVIDIA driver. (exit status 9)") == 1);
        assert(log.count("tried again every 2 s") == 1 && log.count("reads 2 GPU(s)") == 1);
    }

    // 4. Not installed; no GPU; nothing said at all; a reason on stderr
    //    only, control bytes left out of the log.
    {
        struct { std::string program, said; } const cases[] = {
            {g_dir + "/none/nvidia-smi", "cannot be run (not installed, or not in PATH"},
            {script("a", "echo 'No devices were found'\nexit 6\n"), "No devices were found (exit status 6)"},
            {script("b", "exit 0\n"), "it listed no GPU;"},
            {script("c", "printf 'bad \\033[31mthing\\n' >&2\nexit 255\n"), "bad  [31mthing (exit status 255)"},
            {script("e", "kill -11 $$\n"), "killed by signal 11"},
        };
        for (const auto& c : cases) {
            Log log;
            GpuReader r(c.program, 5);
            assert(r.start() == 0);
            r.expect(now_monotonic_ns());
            assert(until(&r, R::Failed, &t));
            r.stop(5000);
            assert(log.count(c.said) == 1);
        }
    }

    // 5. A reading with a complaint (an infoROM, another card gone): both
    //    kept, the complaint said once.
    {
        Log log;
        clear_runs();
        GpuReader r(script("smi", std::string(kTwo) + "echo 'WARNING: infoROM is corrupted' >&2\nexit 14\n"), 1);
        assert(r.start() == 0);
        const uint64_t begun = now_monotonic_ns();
        while (runs() < 2 && now_monotonic_ns() - begun < 20 * kSec) {
            r.expect(now_monotonic_ns());
            ::usleep(20000);
        }
        assert(until(&r, R::Read, &t) && t.count == 2);
        r.stop(5000);
        assert(log.count("read 2 GPU(s) and said: WARNING: infoROM is corrupted (exit status 14)") == 1);
    }

    // 6. A run that does not end is killed and has failed; the ticks never
    //    waited for it.
    {
        Log log;
        GpuReader r(script("smi", "exec sleep 60\n"), 1, 1);
        assert(r.start() == 0);
        r.expect(now_monotonic_ns());
        const uint64_t a = now_monotonic_ns();
        assert(r.take(a, &t, nullptr) == R::Waiting);
        assert(now_monotonic_ns() - a < kSec / 2);
        assert(until(&r, R::Failed, &t));
        assert(log.count("it did not finish in 1 s") == 1);
    }

    // 7. A driver that hangs: past the timeout and 5 s the ticks say so,
    //    once, and are told it failed (`now` given, the run still going).
    //    A stop in the middle of a run ends the run; one with no grace
    //    leaves the thread, which ends by itself later.
    {
        Log log;
        clear_runs();
        const std::string p = script("smi", "exec sleep 60\n");
        GpuReader r(p, 1, 20);
        assert(r.start() == 0);
        r.expect(now_monotonic_ns());
        for (int i = 0; i < 1000 && runs() == 0; ++i) ::usleep(10000);
        assert(runs() == 1);
        assert(r.take(now_monotonic_ns() + 24 * kSec, &t, nullptr) == R::Waiting);
        assert(r.take(now_monotonic_ns() + 26 * kSec, &t, nullptr) == R::Failed);
        assert(r.take(now_monotonic_ns() + 27 * kSec, &t, nullptr) == R::Failed);
        assert(log.count("the driver hangs") == 1);
        const uint64_t a = now_monotonic_ns();
        r.stop(10000);
        assert(now_monotonic_ns() - a < 8 * kSec);
        assert(log.count("left behind") == 0 && log.count("reading the GPUs failed") == 0);

        clear_runs();
        {
            GpuReader q(p, 1, 20);
            assert(q.start() == 0);
            q.expect(now_monotonic_ns());
            for (int i = 0; i < 1000 && runs() == 0; ++i) ::usleep(10000);
            q.stop(0);
            assert(log.count("left behind") == 1);
        }
        ::sleep(2);   // the reader is gone, its thread with the state ends
    }

    // 8. Never started: nothing to stop.
    {
        GpuReader r("nvidia-smi", 5);
        assert(r.take(now_monotonic_ns(), &t, nullptr) == R::Waiting);
    }

    // 9. gpu_parse(): at most `cap`, the first line that is not a GPU's.
    {
        budyk_gpu_c g[2];
        std::string other = "x";
        const std::string row = "0, G, 1, 10, 5, 50, 1, 1, 1, x\n";
        assert(gpu_parse(row + row + row, g, 2, &other) == 2 && other.empty());
        assert(gpu_parse("\n\n  one\t \nmore\n" + row, g, 2, &other) == 1 && other == "one");
        assert(gpu_parse("", g, 2, nullptr) == 0);
        assert(gpu_parse(std::string(5000, 'w'), g, 2, &other) == 0 && other.size() == 300);
    }

    for (const char* f : {"nvidia-smi", "smi", "a", "b", "c", "e", "runs", "log"}) {
        ::unlink((g_dir + "/" + f).c_str());
    }
    assert(::rmdir(g_dir.c_str()) == 0);
    return 0;
}
