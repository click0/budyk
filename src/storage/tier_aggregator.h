// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "core/sample.h"

#include <cstddef>
#include <cstdint>

namespace budyk {

/// Folds a window of finer samples (L3, a custom level, or L2) into one
/// L2- or L1-level record (spec §3.4.1: "the aggregator periodically
/// folds L3 samples into records for the L2 ring ... and L1 ring").
/// TierManager drives it; see TierManager::set_fold_windows().
///
/// Per field (spec §1 leaves the choice open):
///   mean      cpu.*_percent, mem.available(+_percent),
///             swap.used(+_percent), load.*, disk.*_bytes_per_sec,
///             net.*_bytes_per_sec, tcp / udp / icmp.*_per_sec,
///             cgroup.memory_used, memory_available(+_percent),
///             cpu_percent, cpu_throttled_percent, zfs.arc_size,
///             arc_target, arc_data_size, arc_metadata_size,
///             arc_compress_ratio, l2_size, l2_device_size, the
///             ARC's and L2ARC's rates and the
///             datasets' I/O (zfs.read_bytes_per_sec ... writes_per_sec),
///             jails.cpu_percent, jails.rss_bytes, gpu.max_util_percent,
///             gpu.power_watts, gpu.memory_used, the pools' I/O
///             (zpool.read_bytes_per_sec ... writes_per_sec) —
///             what the window looked like on average; byte counts are
///             rounded; zfs.arc_hit_percent and
///             arc_demand_hit_percent are of the mean rates (100
///             with no lookup)
///   max       proc.* (every state, threads), tcp.established,
///             tcp.time_wait, thermal.max_celsius, self_.rss_bytes,
///             fs.max_used_percent, fs.max_inodes_used_percent,
///             clock.max_error_ms, zfs.pools_unhealthy,
///             jails.processes, gpu.max_memory_percent,
///             gpu.max_celsius, zpool.disks_unhealthy,
///             zpool.max_used_percent, max_fragmentation_percent,
///             max_dataset_used_percent and errors — a spike inside the
///             window stays visible; clock.offset_ms keeps the largest
///             |offset|
///   min       entropy.available_bits — so does a drained pool
///   sum       file_watch.events_this_tick, cgroup.oom_kills — events in
///             the whole window
///   any       the present flags
///   all       clock.synced (of the samples that read the clock)
///   last      timestamp_nanos (the window's end), the counts and totals
///             (cpu.count, mem.total, swap.total, disk.device_count,
///             net.interface_count, thermal.sensor_count, fs.count,
///             file_watch.watched_count), uptime_seconds, the
///             cumulative self_ fields (peak_rss_bytes, cpu_*_seconds)
///             the cgroup's limits (memory_limit, cpu_limit and
///             their limited flags), the ARC's limits (zfs.arc_min,
///             arc_max), zfs.pools, zfs.datasets, zfs.l2_errors
///             (a count since ZFS was loaded), jails.count,
///             jails.vnet, gpu.count and gpu.memory_total,
///             zpool.count, disks, size, allocated and free,
///             zpool.dataset_count and used_by_snapshots (of the last
///             sample whose datasets were read)
/// Each group comes from the samples that have it (Sample::groups): its
/// means divide by their number, its last fields are the last of them,
/// and the result has every group some sample had. A group no sample had
/// stays zero.
/// The result has level `out_level` and folded = true.
///
/// Single-threaded; fold() returns the summary and starts a new window.
class TierAggregator {
public:
    explicit TierAggregator(Level out_level);

    void   add(const Sample& s);
    size_t size() const;
    /// Timestamp of the first sample in the current window (0 if empty).
    uint64_t first_timestamp() const;

    /// Produces one aggregated sample; returns false if no samples.
    /// Always resets the accumulator, even on a no-op call.
    bool   fold(Sample* out);

    void   reset();

private:
    static constexpr unsigned kGroupCount = 22;   ///< MetricGroup bits
    static_assert(kGroupsAll == (1u << kGroupCount) - 1,
                  "a group added to MetricGroup is counted in kGroupCount too");

    Level    out_level_;
    size_t   n_;
    uint64_t first_ts_;
    uint32_t group_n_[kGroupCount];   ///< samples that had each group

    /// Means.
    double   cpu_total_percent_sum_;
    double   mem_available_sum_;
    double   mem_available_percent_sum_;
    double   swap_used_sum_;
    double   swap_used_percent_sum_;
    double   load_1m_sum_;
    double   load_5m_sum_;
    double   load_15m_sum_;
    double   disk_read_sum_;
    double   disk_write_sum_;
    double   net_rx_sum_;
    double   net_tx_sum_;
    double   cpu_part_sum_[6];      ///< user, system, iowait, irq, steal, idle
    double   tcp_rate_sum_[6];      ///< active, passive, retransmits, in, out, errors
    double   udp_rate_sum_[4];      ///< in, out, no port, errors
    double   icmp_rate_sum_[4];     ///< in, out, errors in, unreachable in
    double   cgroup_sum_[5];        ///< memory used, available, available %, CPU %, throttled %
    /// ARC size, target, L2 size; ARC hits, misses, L2 hits, misses /s;
    /// the datasets' bytes read, written /s, reads, writes /s; the ARC's
    /// data, metadata, compression ratio, demand hits, misses,
    /// throttles /s; the L2ARC's bytes on its devices, read, written /s.
    double   zfs_sum_[20];
    double   jails_sum_[2];         ///< CPU %, RSS
    double   gpu_sum_[3];           ///< the busiest's utilisation %, watts, memory used
    double   zpool_sum_[4];         ///< read, write bytes/s; reads, writes/s

    /// Extremes, sums, flags.
    uint32_t proc_total_max_;
    uint32_t proc_running_max_;
    double   thermal_max_;
    uint64_t rss_max_;
    uint32_t entropy_min_;
    uint32_t zfs_unhealthy_max_;
    uint32_t jails_processes_max_;
    double   gpu_memory_max_;       ///< the fullest's %
    double   gpu_celsius_max_;
    double   zpool_used_max_;       ///< the fullest's %
    double   zpool_frag_max_;
    double   zpool_dataset_max_;    ///< the fullest dataset's %
    uint64_t zpool_errors_max_;
    uint64_t zpool_snapshots_;      ///< of the last sample with datasets_read
    uint32_t zpool_unhealthy_max_;
    uint32_t zpool_datasets_;       ///< of the last sample with datasets_read
    uint64_t file_events_sum_;
    bool     entropy_present_;
    bool     thermal_present_;
    bool     file_watch_present_;
    ProcessStats proc_max_;
    TcpStats     tcp_;        ///< established / time_wait max, present
    bool         udp_present_;
    bool         icmp_present_;
    uint64_t     cgroup_oom_sum_;
    bool         cgroup_present_;
    bool         zfs_present_;
    bool         jails_present_;
    bool         gpu_present_;
    bool         zpool_present_;
    bool         zpool_datasets_read_;
    FsStats      fs_max_;     ///< the two percentages max, present
    ClockStats   clock_;      ///< offset (largest |x|), max error, synced, present

    Sample   last_;
};

} // namespace budyk
