// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <cstdint>

namespace budyk {

enum class Level : uint8_t { L1 = 1, L2 = 2, L3 = 3 };

/// Built-in levels are 1..3. User-defined levels (collection.levels in the
/// config) get ids kFirstCustomLevel, kFirstCustomLevel + 1, ... in config
/// order. The id is what a stored record's level byte holds.
constexpr uint8_t kFirstCustomLevel = 4;
constexpr uint8_t kMaxCustomLevels  = 16;
constexpr uint8_t kMaxLevelId       = kFirstCustomLevel + kMaxCustomLevels - 1;

/// total_percent is everything but idle (and iowait). The parts add up to
/// 100: user includes nice, irq softirq; iowait and steal stay 0 on
/// FreeBSD, which has neither.
struct CpuStats {
    double   total_percent;
    uint32_t count;
    double   user_percent;
    double   system_percent;
    double   iowait_percent;
    double   irq_percent;
    double   steal_percent;
    double   idle_percent;
};
struct MemStats   { uint64_t total; uint64_t available; double available_percent; };
struct SwapStats  { uint64_t total; uint64_t used; double used_percent; };
struct LoadStats  { double avg_1m, avg_5m, avg_15m; };

/// Aggregate disk I/O across all whole block devices (partitions excluded).
struct DiskStats {
    uint64_t read_bytes_per_sec;
    uint64_t write_bytes_per_sec;
    uint32_t device_count;
};

/// Aggregate network I/O across all non-loopback interfaces.
struct NetStats {
    uint64_t rx_bytes_per_sec;
    uint64_t tx_bytes_per_sec;
    uint32_t interface_count;
};

/// Processes by state — L2 / watchful tier (spec §3.3.2, §2.1). total
/// counts processes (not threads); blocked is an uninterruptible wait
/// (Linux D, FreeBSD SLOCK); threads are summed over every process.
struct ProcessStats {
    uint32_t total;
    uint32_t running;
    uint32_t sleeping;
    uint32_t blocked;
    uint32_t stopped;
    uint32_t zombie;
    uint32_t threads;
};

/// TCP and UDP over all address families (spec §2.1): sockets in two
/// states that matter, and per-second rates of the cumulative counters.
/// present is false when the kernel counters could not be read.
struct TcpStats {
    uint32_t established;
    uint32_t time_wait;
    double   active_opens_per_sec;
    double   passive_opens_per_sec;
    double   retransmits_per_sec;
    double   in_segments_per_sec;
    double   out_segments_per_sec;
    double   in_errors_per_sec;
    bool     present;
};
struct UdpStats {
    double   in_datagrams_per_sec;
    double   out_datagrams_per_sec;
    double   no_port_per_sec;
    double   in_errors_per_sec;
    bool     present;
};

/// ICMP over IPv4 (the kernel's Icmp MIB; ICMPv6 is another protocol and
/// not counted here): messages in and out, errors in (bad checksum, too
/// short, bad code or length), destination unreachable received, per
/// second.
struct IcmpStats {
    double   in_msgs_per_sec;
    double   out_msgs_per_sec;
    double   in_errors_per_sec;
    double   in_dest_unreachs_per_sec;
    bool     present;
};

/// Local filesystems (spec §2.1; pseudo, read-only and network ones are
/// skipped): how many, and the fullest by space and by inodes.
struct FsStats {
    uint32_t count;
    double   max_used_percent;
    double   max_inodes_used_percent;
    bool     present;
};

/// Clock sync (spec §3.4.1 L3, §2.1): the kernel's NTP discipline state
/// from ntp_adjtime(2).
struct ClockStats {
    double   offset_ms;
    double   max_error_ms;
    bool     synced;
    bool     present;
};

/// The cgroup budyk runs in (Linux; in a container, the container's): its
/// memory and CPU limits and what it uses of them. mem.* and cpu.* stay
/// the host's (/proc/meminfo, /proc/stat): in a container run as the
/// host's monitor (pid: host), a limit on budyk's own container is not
/// the host's. Each limit is the lowest of the cgroup's and its parents'
/// that budyk can see, and no more than the host has. present is false
/// where there is no cgroup to read (FreeBSD; no cgroup filesystem).
struct CgroupStats {
    uint64_t memory_limit;              ///< bytes: the limit, the host's memory if none is lower
    uint64_t memory_used;               ///< bytes in use, the inactive page cache left out
    uint64_t memory_available;          ///< memory_limit - memory_used
    double   memory_available_percent;  ///< of memory_limit
    double   cpu_limit;                 ///< CPUs: the quota, the CPUs it may run on, the host's
    double   cpu_percent;               ///< of cpu_limit, since the last tick
    double   cpu_throttled_percent;     ///< of the quota's periods, throttled since the last tick
    uint32_t oom_kills;                 ///< processes the OOM killer ended in it since the last tick
    bool     memory_limited;            ///< a memory limit below the host's memory
    bool     cpu_limited;               ///< a CPU limit below the host's CPUs
    bool     present;
};

/// ZFS (OpenZFS: Linux's module, FreeBSD's): the ARC, the L2ARC, the
/// pools' health and the datasets' I/O, from the module's kstats (Linux
/// `/proc/spl/kstat/zfs`, FreeBSD `kstat.zfs`). present is false where
/// ZFS is not loaded; the rest is then 0.
struct ZfsStats {
    uint64_t arc_size;            ///< bytes the ARC holds
    uint64_t arc_target;          ///< bytes it is aiming at (arcstats' c)
    uint64_t arc_min;             ///< bytes it is not shrunk below (c_min)
    uint64_t arc_max;             ///< bytes it may grow to (c_max)
    double   arc_hits_per_sec;    ///< lookups the ARC answered
    double   arc_misses_per_sec;  ///< lookups that went to the disks
    double   arc_hit_percent;     ///< of the lookups since the last tick; 100 with none
    uint64_t l2_size;             ///< bytes the L2ARC holds; 0 with none
    double   l2_hits_per_sec;
    double   l2_misses_per_sec;
    uint32_t pools;               ///< imported pools
    uint32_t pools_unhealthy;     ///< of them, those whose state is not ONLINE
    /// Datasets with I/O counters: the module keeps them for a mounted
    /// filesystem, a volume and a mounted snapshot.
    uint32_t datasets;
    /// What their filesystems and volumes were asked to read and write
    /// since the last tick, summed: an ARC hit is a read, a write is
    /// counted before it reaches a disk (the disks' own are disk.*).
    uint64_t read_bytes_per_sec;
    uint64_t write_bytes_per_sec;  ///< as read_bytes_per_sec
    double   reads_per_sec;        ///< operations, as read_bytes_per_sec
    double   writes_per_sec;       ///< operations, as read_bytes_per_sec
    uint64_t arc_data_size;        ///< of arc_size, the files' and volumes' blocks
    uint64_t arc_metadata_size;    ///< of arc_size, ZFS's own blocks (dnodes, indirect blocks, ...)
    double   arc_compress_ratio;   ///< the blocks the ARC holds, uncompressed / as held; 1 with none
    /// Lookups something waited for: arc_hits_per_sec and
    /// arc_misses_per_sec without the prefetches.
    double   arc_demand_hits_per_sec;
    double   arc_demand_misses_per_sec;  ///< as arc_demand_hits_per_sec
    double   arc_demand_hit_percent;     ///< as arc_hit_percent, of the demand lookups
    /// Writes held back because memory was short (memory_throttle_count).
    double   arc_throttles_per_sec;
    uint64_t l2_device_size;       ///< bytes l2_size takes on the cache devices, compressed
    uint64_t l2_read_bytes_per_sec;   ///< from the cache devices
    uint64_t l2_write_bytes_per_sec;  ///< to them
    /// Writes, reads and checksums that failed on the cache devices since
    /// ZFS was loaded.
    uint64_t l2_errors;
    bool     present;
};

/// FreeBSD's jails (jail_get(2)) and what the processes in them use
/// (kern.proc.proc, by each process's jail). Linux has none: present is
/// false and the rest 0.
struct JailsStats {
    uint32_t count;               ///< jails, a dying one left out
    uint32_t vnet;                ///< of them, those with a network stack of their own
    uint32_t processes;           ///< processes in a jail
    double   cpu_percent;         ///< theirs, of the host's CPUs (as cpu.total_percent), since the last tick
    uint64_t rss_bytes;           ///< their resident memory, summed (a shared page counted in each)
    bool     present;
};

/// The NVIDIA GPUs, as nvidia-smi(1) reads them (`collection.gpu`; off by
/// default). present is false while it is off, and the rest 0. A value no
/// GPU reports (a card with no power sensor) is 0.
struct GpuStats {
    uint32_t count;               ///< GPUs
    double   max_util_percent;    ///< the busiest GPU's: the time a kernel ran on it
    double   max_memory_percent;  ///< the fullest GPU's memory in use, of its own
    double   max_celsius;         ///< the hottest GPU's
    double   power_watts;         ///< what they draw, summed
    uint64_t memory_total;        ///< bytes, summed
    uint64_t memory_used;         ///< bytes, summed
    bool     present;
};

/// The ZFS pools' space and their disks' I/O, as zpool(8) reads them
/// (`collection.zpool`; off by default). present is false while it is
/// off, and the rest 0. The disks, the rates and the errors need OpenZFS
/// 2.2 or later: 0 with an older one.
struct ZpoolStats {
    uint32_t count;                      ///< imported pools
    uint32_t disks;                      ///< their disks, partitions and files; cache devices and spares left out
    uint32_t disks_unhealthy;            ///< of them, those not ONLINE
    double   max_used_percent;           ///< the fullest pool's
    double   max_fragmentation_percent;  ///< the most fragmented pool's free space
    uint64_t size;                       ///< bytes on the disks, summed; a raidz's parity counted
    uint64_t allocated;                  ///< of them, summed
    uint64_t free;                       ///< summed
    uint64_t read_bytes_per_sec;         ///< from the disks, every copy counted
    uint64_t write_bytes_per_sec;        ///< to them
    double   reads_per_sec;
    double   writes_per_sec;
    /// Reads, writes and checksums that failed on the vdevs, each since
    /// its pool was imported or cleared.
    uint64_t errors;
    /// The datasets, as zfs(8) reads them: 0 with datasets_read false (zfs
    /// failed, or is not asked: `collection.zpool.datasets`).
    uint32_t dataset_count;              ///< filesystems and volumes
    double   max_dataset_used_percent;   ///< the fullest one's, of what its quota or pool leaves it
    uint64_t used_by_snapshots;          ///< bytes, summed
    bool     datasets_read;
    bool     present;
};

/// Which metric groups a sample carries (Sample::groups). Every group is
/// collected today; a record from before codec v8 has the v7 groups.
enum MetricGroup : uint32_t {
    kGroupCpu       = 1u << 0,
    kGroupMem       = 1u << 1,
    kGroupSwap      = 1u << 2,
    kGroupLoad      = 1u << 3,
    kGroupDisk      = 1u << 4,
    kGroupNet       = 1u << 5,
    kGroupProc      = 1u << 6,
    kGroupEntropy   = 1u << 7,
    kGroupSelf      = 1u << 8,
    kGroupThermal   = 1u << 9,
    kGroupFileWatch = 1u << 10,
    kGroupUptime    = 1u << 11,
    kGroupTcp       = 1u << 12,
    kGroupUdp       = 1u << 13,
    kGroupFs        = 1u << 14,
    kGroupClock     = 1u << 15,
    kGroupIcmp      = 1u << 16,
    kGroupCgroup    = 1u << 17,
    kGroupZfs       = 1u << 18,
    kGroupJails     = 1u << 19,
    kGroupGpu       = 1u << 20,
    kGroupZpool     = 1u << 21,
};
constexpr uint32_t kGroupsV7  = (1u << 12) - 1;    ///< cpu .. uptime
constexpr uint32_t kGroupsAll = (1u << 22) - 1;

/// Entropy pool state — L3 / active tier (spec §3.3.3).
/// On platforms without an entropy_avail surface (currently FreeBSD),
/// available_bits stays at 0 and `present` is false.
struct EntropyStats {
    uint32_t available_bits;
    bool     present;
};

/// Self-metrics — the daemon's own RSS / VSZ / CPU consumption
/// (spec §3.3.3). All fields are best-effort; unavailable data
/// is reported as 0 rather than a separate present flag.
struct SelfStats {
    uint64_t rss_bytes;          ///< current resident set; Linux only
    uint64_t peak_rss_bytes;     ///< peak ever, from getrusage(2)
    double   cpu_user_seconds;
    double   cpu_system_seconds;
};

/// Thermal sensors — L3 / active tier (spec §3.3.3).
/// Reports the hottest reading across every sensor we can probe.
///   * Linux:   /sys/class/thermal/thermal_zone*/temp (millidegrees C)
///   * FreeBSD: `dev.cpu.<N>.temperature` sysctl (Kelvin × 10)
/// `present == false` when no sensors are exposed (containers, VMs
/// without ACPI, jails). `max_celsius` and `sensor_count` stay 0 in
/// that case.
struct ThermalStats {
    double   max_celsius;
    uint32_t sensor_count;
    bool     present;
};

/// File-watch summary — populated only when security.file_watch is
/// enabled (otherwise present=false and the SPA hides the row). Reports
/// per-tick activity so the dashboard shows a spiky timeline of *when*
/// watched files changed, rather than a continuous gauge.
struct FileWatchSample {
    uint32_t events_this_tick;   ///< distinct watched paths that fired an
                                 ///< event since the previous tick
    uint32_t watched_count;      ///< configured paths under watch now (a deleted or replaced file
                                 ///< counts again once it is watched anew)
    bool     present;            ///< file_watch enabled this run
};

struct Sample {
    uint64_t timestamp_nanos;
    Level    level;
    CpuStats  cpu;
    MemStats  mem;
    SwapStats swap;
    LoadStats load;
    DiskStats disk;
    NetStats  net;
    ProcessStats proc;
    EntropyStats entropy;
    SelfStats    self_;
    ThermalStats thermal;
    FileWatchSample file_watch;
    TcpStats   tcp;
    UdpStats   udp;
    IcmpStats  icmp;
    FsStats    fs;
    ClockStats clock;
    CgroupStats cgroup;
    ZfsStats   zfs;
    JailsStats jails;
    GpuStats   gpu;
    ZpoolStats zpool;
    uint32_t   groups;        ///< MetricGroup bits
    /// Groups this tick read for the first time in a row: a rate's
    /// baseline, so not in `groups` yet. This tick's only: not stored.
    uint32_t   baseline;
    double    uptime_seconds;
    /// True for a record folded from finer samples by TierAggregator (an
    /// L2 or L1 summary of an L3 or custom-level stretch). Not part of
    /// the sample payload: the ring record carries it in its header
    /// (storage/codec.h), like the timestamp and the level.
    bool      folded;
};

/// Zeroes the groups in `groups` (MetricGroup bits) and drops them from
/// s->groups: what a sample says about a group it did not collect.
void clear_groups(Sample* s, uint32_t groups);

/// Copies the groups in `groups` (MetricGroup bits) from `src` into
/// `*dst` and adds them to dst->groups; the others are left as they are.
/// The timestamp, level and flags are not copied.
void copy_groups(Sample* dst, const Sample& src, uint32_t groups);

} // namespace budyk
