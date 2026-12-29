// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <cstdint>
#include <ctime>

namespace budyk {

/// Wall-clock time in nanoseconds since the epoch: the timestamp every
/// sample carries and that the HTTP range queries are expressed in.
inline uint64_t now_realtime_ns() {
    struct timespec ts{};
    ::clock_gettime(CLOCK_REALTIME, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<uint64_t>(ts.tv_nsec);
}

/// A clock that a step of the wall clock does not move, in nanoseconds
/// from an arbitrary point: for windows and timeouts measured from now
/// (the login throttle's), not for timestamps.
inline uint64_t now_monotonic_ns() {
    struct timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<uint64_t>(ts.tv_nsec);
}

/// The sleep that ends `interval_ms` after a tick that started
/// `elapsed_ns` ago: the interval less the tick's own length, never
/// below 0. Sleeping the whole interval after the tick put the tick's
/// length on every period (a 50 ms tick made L3 0.95 Hz, a 100 ms
/// level 6.7 Hz, and the rates were over a period that much longer).
inline int sleep_left_ms(int interval_ms, uint64_t elapsed_ns) {
    if (interval_ms <= 0) return 0;
    const uint64_t elapsed_ms = elapsed_ns / 1000000ULL;
    if (elapsed_ms >= static_cast<uint64_t>(interval_ms)) return 0;
    return interval_ms - static_cast<int>(elapsed_ms);
}

/// Whether a poller is there at `now_ns` (the tick's start): its last
/// poll, 0 for none yet, is less than `window_ns` away, on either side.
/// Another thread stamps the polls: one that came in just after the tick
/// took its time is stamped later than it, and read as no poller at all,
/// L3 fell to L1 with the client still polling (grace_period no longer
/// than the L3 interval), and stayed there for the L1 interval, as a
/// poll that follows another wakes nothing. After a clock step back past
/// the window the old stamp counts for nothing until the next poll.
inline bool polled_within(uint64_t last_poll_ns, uint64_t now_ns, uint64_t window_ns) {
    if (last_poll_ns == 0) return false;
    const uint64_t apart = last_poll_ns > now_ns ? last_poll_ns - now_ns : now_ns - last_poll_ns;
    return apart < window_ns;
}

} // namespace budyk
