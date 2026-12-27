// SPDX-License-Identifier: BSD-3-Clause
// Exercises the fork/exec/timeout helper against real /bin programs.

#include "rules/exec_action.h"

#include <atomic>
#include <cassert>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <string>
#include <fcntl.h>
#include <pthread.h>
#include <sys/resource.h>
#include <unistd.h>

using namespace budyk;

static bool exists(const char* path) {
    return access(path, X_OK) == 0;
}

int main() {
    const char* TRUE_BIN  = exists("/bin/true")  ? "/bin/true"
                          : exists("/usr/bin/true") ? "/usr/bin/true" : nullptr;
    const char* FALSE_BIN = exists("/bin/false") ? "/bin/false"
                          : exists("/usr/bin/false") ? "/usr/bin/false" : nullptr;
    const char* SLEEP_BIN = exists("/bin/sleep") ? "/bin/sleep"
                          : exists("/usr/bin/sleep") ? "/usr/bin/sleep" : nullptr;

    // 1. Null / degenerate arguments rejected.
    {
        ExecResult r{};
        assert(exec_command(nullptr, 1, &r)         != 0);
        const char* empty[] = {nullptr};
        assert(exec_command(empty, 1, &r)           != 0);
        const char* ok[] = {"true", nullptr};
        assert(exec_command(ok, 0, &r)              != 0);   // timeout ≤ 0
        assert(exec_command(ok, -1, &r)             != 0);
        assert(exec_command(ok, 1, nullptr)         != 0);
    }

    // 2. /bin/true → exit_status == 0, not signalled, not timed out.
    if (TRUE_BIN) {
        const char* argv[] = {TRUE_BIN, nullptr};
        ExecResult r{};
        int rc = exec_command(argv, 5, &r);
        assert(rc == 0);
        assert(r.exit_status     == 0);
        assert(r.signal          == 0);
        assert(r.timed_out       == false);
        assert(r.elapsed_seconds >= 0.0);
        assert(r.elapsed_seconds <  5.0);
    }

    // 3. /bin/false → exit_status == 1.
    if (FALSE_BIN) {
        const char* argv[] = {FALSE_BIN, nullptr};
        ExecResult r{};
        int rc = exec_command(argv, 5, &r);
        assert(rc == 0);
        assert(r.exit_status == 1);
        assert(r.timed_out   == false);
    }

    // 4. /bin/sleep 10 with timeout=1 → timed_out == true, SIGKILL'd.
    if (SLEEP_BIN) {
        const char* argv[] = {SLEEP_BIN, "10", nullptr};
        ExecResult r{};
        int rc = exec_command(argv, 1, &r);
        assert(rc == 0);
        assert(r.timed_out       == true);
        assert(r.signal          == 9);    // SIGKILL
        assert(r.elapsed_seconds >= 1.0);
        assert(r.elapsed_seconds <  3.0);  // generous upper bound
    }

    // 4b. The cancel flag ends the child at once, before its timeout: a
    //     Worker being stopped uses it so a running exec() cannot hold
    //     the daemon's shutdown.
    if (SLEEP_BIN) {
        const char* argv[] = {SLEEP_BIN, "10", nullptr};
        std::atomic<bool> cancel{false};
        std::thread raiser([&cancel] {
            ::usleep(200000);
            cancel = true;
        });
        ExecResult r{};
        int rc = exec_command(argv, 30, &r, &cancel);
        raiser.join();
        assert(rc == 0);
        assert(r.cancelled       == true);
        assert(r.timed_out       == false);
        assert(r.signal          == 9);    // SIGKILL
        // The raiser's 200 ms start before exec_command() starts its
        // clock, so a loaded VM can measure a little under 0.2 s (seen
        // on FreeBSD 15.0: 0.199). What matters is the upper bound: the
        // cancel, not the 10 s sleep, ended the child.
        assert(r.elapsed_seconds >= 0.1);
        assert(r.elapsed_seconds <  2.0);
    }

    // 5. Non-existent binary → child exits 127 after execvp failure.
    {
        const char* argv[] = {"/nonexistent/path/xyzzy", nullptr};
        ExecResult r{};
        int rc = exec_command(argv, 5, &r);
        assert(rc == 0);
        assert(r.exit_status == 127);
        assert(r.timed_out   == false);
    }

    // 6. The child starts with SIGPIPE at its default and nothing blocked,
    //    whatever the daemon has: it ignores SIGPIPE, an ignored signal
    //    stays ignored across execve, and a rule's `producer | head -1`
    //    got EPIPE instead of ending quietly. A shell that sends itself
    //    SIGPIPE dies of it, and one sent SIGTERM while the parent blocks
    //    it dies of that.
    if (exists("/bin/sh")) {
        ::signal(SIGPIPE, SIG_IGN);
        sigset_t block, old;
        sigemptyset(&block);
        sigaddset(&block, SIGTERM);
        assert(pthread_sigmask(SIG_BLOCK, &block, &old) == 0);
        const char* pipe_argv[] = {"/bin/sh", "-c", "kill -PIPE $$; exit 3", nullptr};
        ExecResult r{};
        assert(exec_command(pipe_argv, 5, &r) == 0);
        assert(r.signal == SIGPIPE && r.exit_status == 0);
        const char* term_argv[] = {"/bin/sh", "-c", "kill -TERM $$; exit 3", nullptr};
        r = ExecResult{};
        assert(exec_command(term_argv, 5, &r) == 0);
        assert(r.signal == SIGTERM);
        // SIGXFSZ, which budyk ignores (main.cpp) to see EFBIG, likewise.
        ::signal(SIGXFSZ, SIG_IGN);
        const char* xfsz_argv[] = {"/bin/sh", "-c", "kill -XFSZ $$; exit 3", nullptr};
        r = ExecResult{};
        assert(exec_command(xfsz_argv, 5, &r) == 0);
        assert(r.signal == SIGXFSZ);
        ::signal(SIGXFSZ, SIG_DFL);
        assert(pthread_sigmask(SIG_SETMASK, &old, nullptr) == 0);
        ::signal(SIGPIPE, SIG_DFL);
    }

    // 7. The child's environment is what a command needs (PATH, the
    //    proxy variables, the locale) and nothing else of the daemon's:
    //    a `budyk serve` from an admin's shell handed every exec() command
    //    and curl the shell's tokens. A command named without a path is
    //    still found on PATH.
    if (exists("/bin/sh")) {
        ::setenv("FOO_SECRET", "hunter2", 1);
        ::setenv("http_proxy", "http://proxy.test:3128", 1);
        ::setenv("LC_ALL", "C", 1);
        const char* env_argv[] = {"/bin/sh", "-c",
            "[ -z \"$FOO_SECRET\" ] && [ -n \"$PATH\" ] && "
            "[ \"$http_proxy\" = http://proxy.test:3128 ] && [ \"$LC_ALL\" = C ]", nullptr};
        ExecResult r{};
        assert(exec_command(env_argv, 5, &r) == 0);
        assert(r.exit_status == 0 && r.signal == 0);
        const char* by_path[] = {"sh", "-c", "exit 0", nullptr};
        r = ExecResult{};
        assert(exec_command(by_path, 5, &r) == 0);
        assert(r.exit_status == 0);
        // Not a leak the other way either: the daemon's own environment
        // is as it was.
        assert(std::getenv("FOO_SECRET") != nullptr);
        ::unsetenv("FOO_SECRET");
        ::unsetenv("http_proxy");
    }

    // 8. A failure has a name and keeps its errno (the log said "rc=-4"):
    //    exec_describe() names the step, ExecResult::err is the errno, 0
    //    on success.
    {
        assert(strcmp(exec_describe(-4), "fork") == 0);
        assert(strcmp(exec_describe(-5), "waitpid") == 0);
        assert(strcmp(exec_describe(-1), "no command") == 0);
        assert(strcmp(exec_describe(0),  "ok") == 0);
        const char* ok[] = {"/bin/true", nullptr};
        ExecResult r{};
        r.err = 42;
        if (exists("/bin/true")) {
            assert(exec_command(ok, 5, &r) == 0);
            assert(r.err == 0);                     // cleared on a run
        }
    }

    // 9. ExecOptions: the output and the errors to the caller's
    //    descriptors (the dashboard's suggest-rules: its JSON and why it
    //    failed), stdin still /dev/null; RLIMIT_AS at 256 MiB unless it is
    //    let off (a year's rings, a sanitizer's shadow memory).
    if (exists("/bin/sh")) {
        auto anon = [] {
            char tmpl[] = "/tmp/budyk_exec_test_XXXXXX";
            const int fd = ::mkostemp(tmpl, O_CLOEXEC);
            assert(fd >= 0);
            ::unlink(tmpl);
            return fd;
        };
        auto slurp = [](int fd) {
            std::string s;
            char buf[256];
            ssize_t n = 0;
            off_t at = 0;
            while ((n = ::pread(fd, buf, sizeof(buf), at)) > 0) {
                s.append(buf, static_cast<size_t>(n));
                at += n;
            }
            return s;
        };
        const int out = anon(), err = anon();
        ExecOptions opt;
        opt.stdout_fd = out;
        opt.stderr_fd = err;
        const char* argv[] = {"/bin/sh", "-c",
            "ulimit -v; echo oops >&2; read x || echo eof; exit 4", nullptr};
        ExecResult r{};
        assert(exec_command(argv, 5, &r, nullptr, &opt) == 0);
        assert(r.exit_status == 4);
        assert(slurp(out) == "262144\neof\n");   // KiB; stdin at its end
        assert(slurp(err) == "oops\n");
        ::close(out);
        ::close(err);

        struct rlimit as{};
        assert(::getrlimit(RLIMIT_AS, &as) == 0);
        if (as.rlim_cur == RLIM_INFINITY) {
            const int out2 = anon();
            ExecOptions free_as;
            free_as.stdout_fd = out2;
            free_as.limit_address_space = false;
            const char* v[] = {"/bin/sh", "-c", "ulimit -v", nullptr};
            r = ExecResult{};
            assert(exec_command(v, 5, &r, nullptr, &free_as) == 0);
            assert(r.exit_status == 0 && slurp(out2) == "unlimited\n");
            ::close(out2);
        }

        // ExecOptions::nice: the child's nice value that much higher, 19
        // at most; the parent's as it was.
        if (exists("/bin/ps") || exists("/usr/bin/ps")) {
            errno = 0;
            const int mine = ::getpriority(PRIO_PROCESS, 0);
            assert(errno == 0);
            for (int add : {5, 40}) {
                const int out3 = anon();
                ExecOptions low;
                low.stdout_fd = out3;
                low.nice = add;
                const char* v[] = {"/bin/sh", "-c", "ps -o nice= -p $$", nullptr};
                r = ExecResult{};
                assert(exec_command(v, 5, &r, nullptr, &low) == 0 && r.exit_status == 0);
                const int want = mine + add < 19 ? mine + add : 19;
                assert(std::strtol(slurp(out3).c_str(), nullptr, 10) == want);
                ::close(out3);
            }
            assert(::getpriority(PRIO_PROCESS, 0) == mine);
        }
    }

    // 10. ExecOptions::on_wait takes the output off a pipe while the child
    //     runs: more than a pipe holds does not leave it waiting.
    if (exists("/bin/sh")) {
        struct Take {
            int fd;
            size_t bytes, calls;
        } take{-1, 0, 0};
        int fds[2];
        assert(::pipe(fds) == 0);
        assert(::fcntl(fds[0], F_SETFL, O_NONBLOCK) == 0 && ::fcntl(fds[0], F_SETFD, FD_CLOEXEC) == 0);
        assert(::fcntl(fds[1], F_SETFD, FD_CLOEXEC) == 0);
        take.fd = fds[0];
        ExecOptions opt;
        opt.stdout_fd   = fds[1];
        opt.on_wait_arg = &take;
        opt.on_wait     = [](void* arg) {
            Take* t = static_cast<Take*>(arg);
            char buf[4096];
            ssize_t n = 0;
            while ((n = ::read(t->fd, buf, sizeof(buf))) > 0) t->bytes += static_cast<size_t>(n);
            ++t->calls;
        };
        const char* v[] = {"/bin/sh", "-c",
                           "i=0; while [ $i -lt 4000 ]; do echo 0123456789012345678901234567890123456789012345678; "
                           "i=$((i + 1)); done; exit 7", nullptr};
        ExecResult r{};
        assert(exec_command(v, 20, &r, nullptr, &opt) == 0);
        assert(r.exit_status == 7 && !r.timed_out && take.calls > 0);
        opt.on_wait(&take);                                  // what was left at its end
        assert(take.bytes == 4000 * 50);
        ::close(fds[0]);
        ::close(fds[1]);
    }

    std::printf("test_exec_action: PASS\n");
    return 0;
}
