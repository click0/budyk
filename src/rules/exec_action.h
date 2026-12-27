// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <atomic>

namespace budyk {

/// Outcome of a completed or killed child process.
struct ExecResult {
    int    exit_status;       ///< WEXITSTATUS value if the child exited normally
    int    signal;            ///< WTERMSIG value if the child was signalled
    bool   timed_out;         ///< true → we SIGKILL'd on timeout expiry
    bool   cancelled;         ///< true → we SIGKILL'd because *cancel was raised
    double elapsed_seconds;
    int    err;               ///< errno of a failure exec_command() returns (0 otherwise)
};

/// What exec_command() can give a child of budyk's own (the dashboard's
/// `budyk suggest-rules`) besides its sandbox: its standard output
/// and error to descriptors the caller holds, no address-space cap (a
/// year's rings are read whole, and a sanitizer's shadow memory alone
/// is past 256 MiB), and a lower priority (work in the background of a
/// monitor must not weigh on the host it watches).
struct ExecOptions {
    int  stdout_fd = -1;                ///< the child's standard output; -1: /dev/null
    int  stderr_fd = -1;                ///< its standard error; -1: /dev/null
    bool limit_address_space = true;    ///< RLIMIT_AS at 256 MiB
    int  nice = 0;                      ///< added to its nice value (19 at most)
    /// Called with `on_wait_arg` about every 10 ms while the child runs:
    /// to take its output off a pipe before the pipe is full.
    void (*on_wait)(void*) = nullptr;
    void* on_wait_arg      = nullptr;   ///< on_wait()'s argument
};

/// What a code exec_command() returns means ("fork"); the errno is in
/// ExecResult::err, so a log line says "fork: Resource temporarily
/// unavailable", not "rc=-4".
const char* exec_describe(int rc);

/// Spawn argv[0] with argv as arguments under a sandbox:
///   * new process group (kill -pgid on timeout),
///   * stdin / stdout / stderr redirected to /dev/null (stdout and stderr
///     to `opt`'s descriptors when it gives them),
///   * RLIMIT_CPU  = timeout_seconds + 5 / RLIMIT_AS = 256 MiB (none when
///     `opt` says so).
///
/// Parent polls waitpid(WNOHANG) every 10 ms; if the deadline passes, or
/// `cancel` (optional) becomes true, the child (and its pgid) is
/// SIGKILL'd and reaped. cancel is how a Worker being stopped ends a
/// child without waiting for its timeout.
///
/// Returns 0 on success (the child was spawned and eventually terminated —
/// check `out` for its fate). Negative on setup failure before fork/exec.
///
/// argv must be NULL-terminated; argv[0] is the program (execvp-style —
/// resolved via PATH unless it contains a slash).
int exec_command(const char* const argv[],
                 int timeout_seconds,
                 ExecResult* out,
                 const std::atomic<bool>* cancel = nullptr,
                 const ExecOptions* opt = nullptr);

} // namespace budyk
