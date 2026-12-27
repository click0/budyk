// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "core/sample_c.h"
#include "daemon/program_reader.h"

#include <cstdint>
#include <memory>
#include <string>

namespace budyk {

/// The NVIDIA GPUs, read by running nvidia-smi(1) (`collection.gpu`): a
/// static binary cannot load the driver's library, and the program is the
/// driver's own on Linux and FreeBSD alike. A run takes from some 50 ms to
/// seconds (a driver with no other client starts the card first):
/// ProgramReader says when it runs and what a tick gets.
class GpuReader {
public:
    using Result = ProgramReader::Result;               ///< what a tick got
    static constexpr int kDefaultGraceMs = ProgramReader::kDefaultGraceMs;

    /// `program`: a path, or a name looked up in PATH. The last two are
    /// given by the tests only.
    GpuReader(const std::string& program, int interval_s, int timeout_s = ProgramReader::kTimeoutS,
              int retry_s = ProgramReader::kRetryFailedS);
    ~GpuReader();                                       ///< stop(kDefaultGraceMs)

    int    start()                  { return reader_.start(); }     ///< ProgramReader::start()
    void   expect(uint64_t mono_ns) { reader_.expect(mono_ns); }    ///< ProgramReader::expect()
    void   stop(int grace_ms)       { reader_.stop(grace_ms); }     ///< ProgramReader::stop()
    /// The last reading into `t` (its totals; count 0 when not Read) and,
    /// when `d` is not null, each GPU into its list. `now_ns`: the
    /// monotonic clock now. A reading over two intervals old is none.
    Result take(uint64_t now_ns, budyk_gpus_c* t, budyk_detail_c* d);

    class Job;                                          ///< nvidia-smi's own part

private:
    std::shared_ptr<Job> job_;
    ProgramReader        reader_;
};

/// The GPUs in nvidia-smi's output `text` into `gpus` (room for `cap`),
/// lines that are not a GPU's skipped; how many (at most `cap`). `other`,
/// when not null, gets the first of those lines: what it said instead.
uint32_t gpu_parse(const std::string& text, budyk_gpu_c* gpus, uint32_t cap, std::string* other);

} // namespace budyk
