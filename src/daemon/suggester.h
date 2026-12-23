// SPDX-License-Identifier: BSD-3-Clause
//
/// @file
/// The dashboard's rule suggestions (spec §3.7.2): Tier A, `budyk
/// suggest-rules --json` run as a child of the daemon, on a thread of
/// its own, one at a time. The child reads the rings as the command
/// does (in capability mode on FreeBSD) and takes its memory with it:
/// the daemon holds only the JSON. Nothing is written to the rules file:
/// the dashboard offers each rule to accept or reject, and the accepted
/// ones to copy or download.
#pragma once
#include "rules/worker.h"

#include <cstdint>
#include <mutex>
#include <string>

namespace budyk {

/// Runs `budyk suggest-rules --json` for the API (at nice 10, no
/// address-space cap) and keeps what the last run gave.
class RuleSuggester {
public:
    /// How long a run may take, in seconds (a year's rings, a slow disk).
    static constexpr int kTimeoutS = 120;
    /// The most of the child's output kept: its JSON (8 MiB), why it
    /// failed (4 KiB, the end of what it said).
    static constexpr size_t kMaxResult = size_t{8} << 20;
    static constexpr size_t kMaxError  = 4096;

    /// `exe`: budyk's own path (self_exe_path()); `config`: the config
    /// `budyk serve` loaded, by a path the child can open as it is.
    RuleSuggester(std::string exe, std::string config, int timeout_s = kTimeoutS);
    ~RuleSuggester();                                   ///< stop()
    RuleSuggester(const RuleSuggester&)            = delete;
    RuleSuggester& operator=(const RuleSuggester&) = delete;

    /// Where a run is.
    enum class State { kNone, kRunning, kDone, kFailed };

    /// The last run, or the one under way.
    struct Status {
        State       state = State::kNone;
        std::string window;           ///< as asked: `7d`
        uint64_t    started_ns  = 0;  ///< realtime
        uint64_t    finished_ns = 0;  ///< realtime; 0 while it runs
        std::string result;           ///< kDone: the child's JSON (suggestions_json())
        std::string error;            ///< kFailed: why
    };

    /// Starts a run over `window` (suggest_window_ns(): `<N>{s,m,h,d}`, up
    /// to a year) unless one is under way. 0; -EBUSY: one is; -EINVAL:
    /// not a window; -EAGAIN: its thread could not take it (not started,
    /// or stopped).
    int    start(const std::string& window);
    Status status() const;
    /// The status as `/api/suggest` sends it: `{"state":` none, running,
    /// done or failed, `"window"`, `"started"`, `"finished"` (ns), and
    /// `"result"` (the child's JSON) or `"error"`.
    std::string status_json() const;
    /// Kills a run under way (its child) and ends the thread. Idempotent.
    void   stop();

private:
    void run(const std::string& window, const std::atomic<bool>& cancel);

    const std::string exe_;
    const std::string config_;
    const int         timeout_s_;
    mutable std::mutex mtx_;
    Status            st_;
    Worker            worker_{"suggest", 1};
};

} // namespace budyk
