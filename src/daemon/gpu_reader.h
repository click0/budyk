// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "core/sample_c.h"

#include <cstdint>
#include <memory>
#include <string>

namespace budyk {

/// The NVIDIA GPUs, read by running nvidia-smi(1) (`collection.gpu`): a
/// static binary cannot load the driver's library, and the program is the
/// driver's own on Linux and FreeBSD alike. A run takes from some 50 ms to
/// seconds (a driver with no other client starts the card first), so it is
/// never the tick's: a thread runs it shortly before the tick that reads
/// the group, and the tick takes what the last run read.
///
/// The loop says when that tick is (expect()); between two runs at least
/// `interval_s` pass, a tick in between taking the same reading again. A
/// run that failed has the next one wait a minute. What nvidia-smi says
/// when it fails is logged when it changes.
///
/// A driver that hangs leaves a process no signal ends, and the thread
/// waiting for it: the ticks then have no GPUs (said once), and stop()
/// leaves the thread behind after its grace, so budyk still stops.
class GpuReader {
public:
    /// What a tick got.
    enum class Result {
        Waiting,   ///< no run has ended in time yet: a baseline, not a reading
        Read,      ///< a reading
        Failed,    ///< nvidia-smi failed, or does not end
    };
    static constexpr int kTimeoutS      = 20;   ///< a run is killed after
    static constexpr int kRetryFailedS  = 60;   ///< the least between a failed run and the next
    static constexpr int kDefaultGraceMs = 1000;

    /// `program`: a path, or a name looked up in PATH. The last two are
    /// given by the tests only.
    GpuReader(std::string program, int interval_s, int timeout_s = kTimeoutS,
              int retry_s = kRetryFailedS);
    ~GpuReader();                                       ///< stop(kDefaultGraceMs)
    GpuReader(const GpuReader&)            = delete;
    GpuReader& operator=(const GpuReader&) = delete;

    /// Starts the thread (no run yet). 0, or -errno.
    int    start();
    /// The next tick that reads the GPUs is at `mono_ns` of the monotonic
    /// clock; 0: none does. A run starts as long before it as the last one
    /// took, and half as long again.
    void   expect(uint64_t mono_ns);
    /// The last reading into `t` (its totals; count 0 when not Read) and,
    /// when `d` is not null, each GPU into its list. `now_ns`: the
    /// monotonic clock now. A reading over two intervals old is none.
    Result take(uint64_t now_ns, budyk_gpus_c* t, budyk_detail_c* d);
    /// Ends the thread and a run under way; waits at most `grace_ms` for
    /// them. Idempotent.
    void   stop(int grace_ms);

    struct State;                                       ///< shared with the thread

private:
    std::shared_ptr<State> st_;
};

/// The GPUs in nvidia-smi's output `text` into `gpus` (room for `cap`),
/// lines that are not a GPU's skipped; how many (at most `cap`). `other`,
/// when not null, gets the first of those lines: what it said instead.
uint32_t gpu_parse(const std::string& text, budyk_gpu_c* gpus, uint32_t cap, std::string* other);

} // namespace budyk
