// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "rules/exec_action.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace budyk {

/// A thread that runs a program for a group no collector can read in the
/// process (GpuReader: nvidia-smi(1); ZpoolReader: zpool(8)). A run takes
/// from some 50 ms to seconds, so it is never the tick's: the thread runs
/// it shortly before the tick that reads the group, and the tick takes
/// what the last run read.
///
/// The loop says when that tick is (expect()); between two runs at least
/// the interval passes, a tick in between taking the same reading again. A
/// run that failed has the next one wait longer. Why it failed is logged
/// when it changes.
///
/// A program no signal ends (a driver that hangs, a pool whose disks are
/// gone) leaves the thread waiting for it: the ticks then have no such
/// group (said once), and stop() leaves the thread behind after its
/// grace, so budyk still stops.
class ProgramReader {
public:
    /// What a tick got.
    enum class Result {
        Waiting,   ///< no run has ended in time yet: a baseline, not a reading
        Read,      ///< a reading
        Failed,    ///< the program failed, or does not end
    };
    static constexpr int kTimeoutS       = 20;   ///< a run is killed after
    static constexpr int kRetryFailedS   = 60;   ///< the least between a failed run and the next
    static constexpr int kDefaultGraceMs = 1000;

    /// What a run did.
    struct Outcome {
        std::string why;                ///< not empty: it failed, and there is no reading
        std::string warning;            ///< it read, and complained
        std::string read;               ///< what it read, for the log: "2 GPU(s)"
        bool        cancelled = false;  ///< stopped by stop(): neither
        /// It read counters only the next run can make rates of: the ticks
        /// wait for that one, which comes within 2 s.
        bool        baseline  = false;
    };

    /// The program's own part: what to run, and what to make of it. It
    /// outlives the reader while its run cannot be ended.
    class Job {
    public:
        virtual ~Job() = default;
        /// One run, on the thread, with no lock held. `resumed`: the first
        /// run, or the first after a stretch in which no tick read the
        /// group (expect(0)): what the last run counted is no longer the
        /// previous reading.
        virtual Outcome run(const std::atomic<bool>& cancel, bool resumed) = 0;
        /// The run read: what it read is the reading from now on. Under
        /// the lock take() has.
        virtual void publish() = 0;
    };

    /// How the log speaks of it.
    struct Names {
        std::string program;            ///< "nvidia-smi"
        const char* what;               ///< "the GPUs"
        const char* hung;               ///< "the driver hangs; no GPUs until it does"
    };

    ProgramReader(std::shared_ptr<Job> job, Names names, int interval_s, int timeout_s, int retry_s);
    ~ProgramReader();                                   ///< stop(kDefaultGraceMs)
    ProgramReader(const ProgramReader&)            = delete;
    ProgramReader& operator=(const ProgramReader&) = delete;

    /// Starts the thread (no run yet). 0, or -errno.
    int    start();
    /// The next tick that reads the group is at `mono_ns` of the monotonic
    /// clock; 0: none does. A run starts as long before it as the last one
    /// took, and half as long again.
    void   expect(uint64_t mono_ns);
    /// Whether there is a reading at `now_ns` (the monotonic clock), and
    /// then `copy`, which takes it, under the lock. One over two intervals
    /// old is none.
    Result take(uint64_t now_ns, const std::function<void()>& copy);
    /// Ends the thread and a run under way; waits at most `grace_ms` for
    /// them. Idempotent.
    void   stop(int grace_ms);

    struct State;                                       ///< shared with the thread

private:
    std::shared_ptr<State> st_;
};

/// What a program printed, and how it ended.
struct ProgramOutput {
    std::string out;                    ///< its standard output, up to run_program()'s limit
    std::string err;                    ///< its standard error, the first 64 KiB
    ExecResult  res{};
};

/// Runs `argv` (exec_command()) and waits for it, `timeout_s` at most,
/// taking what it prints as it comes; past `max_output` bytes the rest is
/// read and dropped. Empty when it ended by itself, whatever its status, or
/// was cancelled (`o->res`); else why not: "it did not finish in 20 s".
std::string run_program(const char* const argv[], int timeout_s, const std::atomic<bool>& cancel,
                        size_t max_output, ProgramOutput* o);

/// A line a program printed, fit for one line of the log: no control
/// bytes, no blanks around it, 300 bytes at most.
std::string program_words(const std::string& line);

/// The first line of `text` that has anything on it, as program_words();
/// empty when none has.
std::string first_program_words(const std::string& text);

} // namespace budyk
