// SPDX-License-Identifier: BSD-3-Clause
#pragma once
/// @file
/// The CPU time of a call into Lua, from readings of the thread's clock.

#include <cstdint>

namespace budyk {

/// Adds up what a thread's CPU clock moves on by. FreeBSD's may step back:
/// where the CPU's ticks have no fixed rate, the kernel corrects the rate
/// every 16 seconds or so (`cpu_tick_calibrate()`) and converts all of the
/// thread's ticks by the new one, so a thread with an hour of CPU time
/// loses some ms of it at once. The difference of two readings is then
/// negative, and taken as an unsigned number it was past every limit: a
/// rule that ran for a few ms was stopped for the CPU time limit. A step
/// back counts as nothing.
class CpuMeter {
public:
    /// A new call, `now_ns` on the clock.
    void begin(uint64_t now_ns) {
        last_  = now_ns;
        total_ = 0;
    }
    /// The CPU time since the last reading.
    uint64_t read(uint64_t now_ns) {
        const uint64_t took = now_ns > last_ ? now_ns - last_ : 0;
        last_   = now_ns;
        total_ += took;
        return took;
    }
    uint64_t total_ns() const { return total_; }    ///< since begin()

private:
    uint64_t last_  = 0;
    uint64_t total_ = 0;
};

} // namespace budyk
