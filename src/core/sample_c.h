// SPDX-License-Identifier: BSD-3-Clause
#ifndef BUDYK_SAMPLE_C_H
#define BUDYK_SAMPLE_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// C-compatible view of budyk::Sample. Lets plain-C collectors
/// (`src/collector/<platform>/*.c`) populate samples without pulling in
/// C++ headers. The C++ side is responsible for converting between
/// budyk_sample_c and budyk::Sample when wiring the MetricSource.
typedef struct {
    double   total_percent;
    uint32_t count;
    /** Where the time went, in percent of all CPU time since the last
     * tick (they add up to 100). user includes nice, irq softirq;
     * iowait and steal are 0 on FreeBSD, which has neither. */
    double   user_percent;
    double   system_percent;
    double   iowait_percent;
    double   irq_percent;
    double   steal_percent;
    double   idle_percent;
} budyk_cpu_c;

typedef struct {
    uint64_t total;
    uint64_t available;
    double   available_percent;
} budyk_mem_c;

typedef struct {
    uint64_t total;
    uint64_t used;
    double   used_percent;
} budyk_swap_c;

typedef struct {
    double avg_1m;
    double avg_5m;
    double avg_15m;
} budyk_load_c;

typedef struct {
    uint64_t read_bytes_per_sec;
    uint64_t write_bytes_per_sec;
    uint32_t device_count;
} budyk_disk_c;

typedef struct {
    uint64_t rx_bytes_per_sec;
    uint64_t tx_bytes_per_sec;
    uint32_t interface_count;
} budyk_net_c;

typedef struct {
    uint32_t total;      /**< processes */
    uint32_t running;
    uint32_t sleeping;
    uint32_t blocked;    /**< uninterruptible wait: Linux D; FreeBSD a sleep a signal
                              cannot end (ps's D) or SLOCK */
    uint32_t stopped;
    uint32_t zombie;
    uint32_t threads;    /**< across all processes */
} budyk_proc_c;

/** TCP and UDP, all address families. Rates are per second since the
 * last tick; established and time_wait are the sockets in that state
 * now. present = 0 when the kernel counters could not be read. */
typedef struct {
    uint32_t established;
    uint32_t time_wait;
    double   active_opens_per_sec;
    double   passive_opens_per_sec;
    double   retransmits_per_sec;
    double   in_segments_per_sec;
    double   out_segments_per_sec;
    double   in_errors_per_sec;
    uint8_t  present;
} budyk_tcp_c;
typedef struct {
    double   in_datagrams_per_sec;
    double   out_datagrams_per_sec;
    double   no_port_per_sec;
    double   in_errors_per_sec;
    uint8_t  present;
} budyk_udp_c;
typedef struct {
    double   in_msgs_per_sec;
    double   out_msgs_per_sec;
    double   in_errors_per_sec;
    double   in_dest_unreachs_per_sec;
    uint8_t  present;
} budyk_icmp_c;

/** Local filesystems (pseudo, read-only and network ones are skipped):
 * how many, and the fullest by space and by inodes. `unreadable` counts
 * the mount points the collector could not reach (EACCES: a mount under
 * a directory budyk, not root, cannot search), for the daemon's log. */
typedef struct {
    uint32_t count;
    double   max_used_percent;
    double   max_inodes_used_percent;
    uint8_t  present;
    uint32_t unreadable;
} budyk_fs_c;

/** The kernel's clock discipline (ntp_adjtime(2)): whether it considers
 * the clock synchronised, its offset and maximum error. */
typedef struct {
    double   offset_ms;
    double   max_error_ms;
    uint8_t  synced;
    uint8_t  present;
} budyk_clock_c;

typedef struct {
    uint32_t available_bits;
    uint8_t  present;       /**< 0 = platform has no entropy_avail surface */
} budyk_entropy_c;

/** The cgroup budyk runs in (budyk::CgroupStats): its memory and CPU
 * limits, the lowest of its own and its parents' and no more than the
 * host has, and what it uses of them. */
typedef struct {
    uint64_t memory_limit;
    uint64_t memory_used;               /**< the inactive page cache left out */
    uint64_t memory_available;
    double   memory_available_percent;
    double   cpu_limit;                 /**< CPUs */
    double   cpu_percent;               /**< of cpu_limit */
    double   cpu_throttled_percent;     /**< of the quota's periods */
    uint32_t oom_kills;                 /**< since the last read */
    uint8_t  memory_limited;
    uint8_t  cpu_limited;
    uint8_t  present;                   /**< 0 = no cgroup to read */
} budyk_cgroup_c;

/** ZFS: the ARC, the L2ARC, the pools' health and the datasets' I/O
 * (budyk::ZfsStats). */
typedef struct {
    uint64_t arc_size;
    uint64_t arc_target;                /**< arcstats' c */
    uint64_t arc_min;
    uint64_t arc_max;
    double   arc_hits_per_sec;
    double   arc_misses_per_sec;
    double   arc_hit_percent;           /**< of the lookups since the last read; 100 with none */
    uint64_t l2_size;
    double   l2_hits_per_sec;
    double   l2_misses_per_sec;
    uint32_t pools;
    uint32_t pools_unhealthy;           /**< state not ONLINE */
    uint32_t datasets;                  /**< those with I/O counters: mounted filesystems, volumes */
    uint64_t read_bytes_per_sec;        /**< the datasets' reads and writes, summed */
    uint64_t write_bytes_per_sec;
    double   reads_per_sec;
    double   writes_per_sec;
    /* What more arcstats says (budyk::ZfsStats). */
    uint64_t arc_data_size;
    uint64_t arc_metadata_size;
    double   arc_compress_ratio;        /**< 1 with nothing compressed or nothing held */
    double   arc_demand_hits_per_sec;
    double   arc_demand_misses_per_sec;
    double   arc_demand_hit_percent;    /**< as arc_hit_percent, prefetches left out */
    double   arc_throttles_per_sec;     /**< memory_throttle_count */
    uint64_t l2_device_size;            /**< l2_asize */
    uint64_t l2_read_bytes_per_sec;
    uint64_t l2_write_bytes_per_sec;
    uint64_t l2_errors;                 /**< since the module was loaded */
    uint8_t  present;                   /**< 0 = ZFS not loaded */
} budyk_zfs_c;

/** FreeBSD's jails and what their processes use (budyk::JailsStats). */
typedef struct {
    double   cpu_percent;               /**< the jails' processes, % of the host's CPUs */
    uint64_t rss_bytes;                 /**< their resident memory, summed */
    uint32_t count;                     /**< jails, a dying one left out */
    uint32_t vnet;                      /**< of them, those with a network stack of their own */
    uint32_t processes;                 /**< processes in a jail */
    uint8_t  present;                   /**< 0 = no jails here (Linux) */
} budyk_jails_c;

/** The NVIDIA GPUs, summed up (budyk::GpuStats). */
typedef struct {
    double   max_util_percent;          /**< the busiest GPU's */
    double   max_memory_percent;        /**< the fullest GPU's memory in use */
    double   max_celsius;               /**< the hottest GPU's */
    double   power_watts;               /**< summed */
    uint64_t memory_total;              /**< bytes, summed */
    uint64_t memory_used;               /**< bytes, summed */
    uint32_t count;
    uint8_t  present;                   /**< 0 = collection.gpu is off */
} budyk_gpus_c;

typedef struct {
    uint64_t rss_bytes;
    uint64_t peak_rss_bytes;
    double   cpu_user_seconds;
    double   cpu_system_seconds;
} budyk_self_c;

typedef struct {
    double   max_celsius;
    uint32_t sensor_count;
    uint8_t  present;       /**< 0 = no sensors exposed on this host */
} budyk_thermal_c;

typedef struct {
    uint64_t        timestamp_nanos;
    uint8_t         level;
    budyk_cpu_c     cpu;
    budyk_mem_c     mem;
    budyk_swap_c    swap;
    budyk_load_c    load;
    budyk_disk_c    disk;
    budyk_net_c     net;
    budyk_proc_c    proc;
    budyk_entropy_c entropy;
    budyk_self_c    self_;
    budyk_thermal_c thermal;
    budyk_tcp_c     tcp;
    budyk_udp_c     udp;
    budyk_icmp_c    icmp;
    budyk_fs_c      fs;
    budyk_clock_c   clock;
    budyk_cgroup_c  cgroup;
    budyk_zfs_c     zfs;
    budyk_jails_c   jails;
    budyk_gpus_c    gpu;
    double          uptime_seconds;
} budyk_sample_c;

/// Linux collectors. Return 0 on success, negative errno on failure.
int budyk_collect_memory_linux(budyk_sample_c* s);
int budyk_collect_load_linux  (budyk_sample_c* s);
int budyk_collect_uptime_linux(budyk_sample_c* s);

/// CPU collection requires state across ticks — the ctx carries the
/// previous /proc/stat snapshot for delta computation. Initialise the
/// struct to all zeros before the first call. The first call records
/// a baseline and sets cpu.total_percent to 0.
typedef struct {
    uint64_t busy;      ///< user + nice + system + irq + softirq + steal
    uint64_t total;     ///< busy + idle + iowait
    /// The previous snapshot of each part: user (+ nice), system, iowait,
    /// irq (+ softirq), steal, idle.
    uint64_t part[6];
    int      has_prev;
    /// The numbers of the cores online at the previous read, hashed
    /// (Linux).
    uint64_t online;
    /// This read is a baseline, not a reading: the cores online changed
    /// since the previous one, or idle went back (Linux). The kernel's
    /// aggregate counts an offline core's idle and iowait by another
    /// counter than the one it keeps while the core is up, and the tick
    /// a core came back read iowait 330 %, the parts 387 %.
    int      baseline;
} budyk_cpu_ctx_c;

/// TCP / UDP counters are cumulative; the rates come from the delta
/// since the previous call, like disk and network bytes.
typedef struct {
    uint64_t tcp_active_opens, tcp_passive_opens, tcp_retransmits;
    uint64_t tcp_in_segments, tcp_out_segments, tcp_in_errors;
    uint64_t udp_in, udp_out, udp_no_port, udp_in_errors;
    uint64_t icmp_in, icmp_out, icmp_in_errors, icmp_in_unreach;
    uint64_t prev_ns;
    int      has_prev;
} budyk_netstat_ctx_c;

/// Per-entity detail (spec §2.1): each core, disk, interface and local
/// filesystem, and the top processes. Not stored in the rings; the daemon serves the latest to
/// the dashboard and the rules. One instance lives across ticks: besides
/// the lists it keeps each entity's previous counters for the rates, so
/// zero it once and pass the same one every time.
#define BUDYK_MAX_CORES    1024
#define BUDYK_MAX_ENTITIES 256    /**< disks, interfaces, filesystems each listed */
#define BUDYK_TOP_EACH     10     /**< the top processes by CPU, and by RSS */
#define BUDYK_MAX_TRACKED_PROCS 8192   /**< processes whose CPU time is kept for a rate */

typedef struct {
    double total_percent;
    double user_percent, system_percent, iowait_percent;
    double irq_percent, steal_percent, idle_percent;
    uint32_t id;   /**< the CPU's number (cpuN): with one offline the list skips it */
} budyk_core_c;

typedef struct {
    char     name[32];             /**< sda, nvme0n1, ada0 */
    uint64_t read_bytes_per_sec;
    uint64_t write_bytes_per_sec;
    double   reads_per_sec;
    double   writes_per_sec;
    double   busy_percent;         /**< time the device had I/O in flight */
} budyk_disk_dev_c;

typedef struct {
    char     name[32];             /**< eth0, em0 */
    uint64_t rx_bytes_per_sec;
    uint64_t tx_bytes_per_sec;
    double   rx_packets_per_sec;
    double   tx_packets_per_sec;
    double   rx_errors_per_sec;
    double   tx_errors_per_sec;
    double   rx_drops_per_sec;
    uint8_t  up;
} budyk_iface_c;

typedef struct {
    char     mount[256];
    char     type[32];
    char     device[128];
    uint64_t total_bytes;
    uint64_t used_bytes;
    uint64_t avail_bytes;          /**< to unprivileged users, as df */
    double   used_percent;
    uint64_t inodes_total;
    uint64_t inodes_used;
    double   inodes_used_percent;
} budyk_mount_c;

/** One of the top processes. Kernel threads are left out. */
typedef struct {
    int32_t  pid;
    char     name[32];             /**< comm, as the kernel has it */
    char     state;                /**< as ps(1) shows it: R S D T Z ... */
    uint32_t threads;
    double   cpu_percent;          /**< of one CPU, over the last interval */
    uint64_t rss_bytes;
} budyk_process_c;

/** One process as a collector read it: what the tracker needs. */
typedef struct {
    int32_t  pid;
    uint64_t start;                /**< start time (any unit): tells a reused pid */
    uint64_t cpu;                  /**< cumulative CPU time, in cpu_per_sec units */
    uint64_t rss_bytes;
    uint32_t threads;
    char     state;
    char     name[32];
} budyk_proc_read_c;

/** A process's CPU time at the previous tick, by pid. */
typedef struct {
    int32_t  pid;
    uint64_t start;
    uint64_t cpu;
} budyk_proc_prev_c;

/** A ZFS pool and its state: ONLINE, DEGRADED, FAULTED, OFFLINE,
 * REMOVED, UNAVAIL, SUSPENDED, as the module names it. */
typedef struct {
    char     name[256];            /**< a pool's name is at most 255 bytes */
    char     state[16];
} budyk_pool_c;

/** A ZFS dataset's I/O: what its filesystem or volume was asked to read
 * and write (an ARC hit is a read, a write is counted before it reaches
 * a disk). The module keeps the counters of a mounted filesystem, a
 * volume and a mounted snapshot only. */
typedef struct {
    char     name[256];                 /**< `pool/fs`, `pool/vol`, `pool/fs@snap` */
    uint64_t read_bytes_per_sec;
    uint64_t write_bytes_per_sec;
    double   reads_per_sec;
    double   writes_per_sec;
} budyk_dataset_c;

/** The resources of a jail's RACCT that budyk reads, its usage and its
 * limits, by rctl(8)'s names (budyk_racct_name()). The kernel accounts
 * more (cputime, shmsize, ...): rules on those are not read. */
enum {
    BUDYK_RACCT_MEMORYUSE = 0,          /**< resident memory, bytes */
    BUDYK_RACCT_VMEMORYUSE,             /**< address space, bytes */
    BUDYK_RACCT_SWAPUSE,                /**< swap reserved, bytes */
    BUDYK_RACCT_MAXPROC,                /**< processes */
    BUDYK_RACCT_NTHR,                   /**< threads */
    BUDYK_RACCT_OPENFILES,              /**< file descriptors */
    BUDYK_RACCT_PCPU,                   /**< CPU, % of one CPU */
    BUDYK_RACCT_READBPS,                /**< bytes read a second */
    BUDYK_RACCT_WRITEBPS,               /**< bytes written a second */
    BUDYK_RACCT_READIOPS,               /**< reads a second */
    BUDYK_RACCT_WRITEIOPS,              /**< writes a second */
    BUDYK_RACCT_COUNT
};
/** A resource the jail's rules do not limit. */
#define BUDYK_RACCT_NO_LIMIT UINT64_MAX

/** A jail and what its processes use. */
typedef struct {
    char     name[256];
    char     hostname[256];
    char     path[256];                 /**< cut to 255 bytes */
    double   cpu_percent;               /**< % of the host's CPUs */
    uint64_t rss_bytes;
    uint32_t jid;
    uint32_t processes;
    uint8_t  vnet;                      /**< a network stack of its own */
    /** 1: the kernel's RACCT was read for the jail, and racct and
     * racct_limit hold its usage and limits; 0: neither (RACCT off, or
     * budyk not root). */
    uint8_t  has_racct;
    /** Its usage of each resource (BUDYK_RACCT_*), in rctl(8)'s units;
     * the I/O and pcpu are the kernel's rates. */
    uint64_t racct[BUDYK_RACCT_COUNT];
    /** Each resource's limit: the lowest amount of the jail's own rules
     * on it (`jail:<name>:<resource>:<action>=<amount>`, for the jail
     * as a whole, not per process) whose action enforces it (deny,
     * throttle, a signal; not log or devctl), BUDYK_RACCT_NO_LIMIT for
     * none. */
    uint64_t racct_limit[BUDYK_RACCT_COUNT];
    /** 1: the rates below are its network stack's (VNET), over the
     * interval since the previous read; 0: none (the host's stack,
     * budyk not root, a first read, or an interface that came or went
     * since the last one), and they are 0. */
    uint8_t  has_net;
    uint64_t rx_bytes_per_sec;          /**< into the jail */
    uint64_t tx_bytes_per_sec;          /**< out of it */
    double   rx_packets_per_sec;
    double   tx_packets_per_sec;
} budyk_jail_c;

#define BUDYK_MAX_GPUS 64      /**< GPUs a list holds, and the totals count */

/** A GPU, as nvidia-smi(1) reads it. A value it does not report (`[N/A]`:
 * a passively cooled card has no fan) has no bit in `found` and is 0. */
typedef struct {
    char     name[96];                  /**< `NVIDIA GeForce RTX 4090` */
    char     uuid[64];                  /**< `GPU-` and the card's own; empty if not told */
    uint32_t index;                     /**< from 0; may change across a reboot */
    uint32_t found;                     /**< BUDYK_GPU_* bits */
    double   util_percent;              /**< the time a kernel ran on it, of the driver's last sample period */
    double   celsius;
    double   power_watts;               /**< the board's draw */
    double   power_limit_watts;
    double   fan_percent;               /**< the speed asked for; may pass 100 */
    uint64_t memory_total;              /**< bytes */
    uint64_t memory_used;               /**< bytes */
} budyk_gpu_c;
#define BUDYK_GPU_UTIL        (1u << 0)
#define BUDYK_GPU_CELSIUS     (1u << 1)
#define BUDYK_GPU_POWER       (1u << 2)
#define BUDYK_GPU_POWER_LIMIT (1u << 3)
#define BUDYK_GPU_FAN         (1u << 4)
#define BUDYK_GPU_MEMORY      (1u << 5)  /**< both the total and the used */
#define BUDYK_GPU_ALL         ((1u << 6) - 1)
/** Its memory in use, % of its own; 0 when it does not say. */
double budyk_gpu_memory_percent(const budyk_gpu_c* g);

/** A ZFS pool as zpool(8) reads it (`collection.zpool`): its space, and
 * the I/O and the errors of its vdevs (OpenZFS 2.2 and later). */
typedef struct {
    char     name[256];                 /**< a pool's name is at most 255 bytes */
    char     state[16];                 /**< `ONLINE`, `DEGRADED`, ..., as `zpool list` names it */
    uint32_t found;                     /**< BUDYK_ZPOOL_* bits: the rest is 0 */
    uint32_t disks;                     /**< vdevs with none below: disks, partitions, files */
    uint32_t disks_unhealthy;           /**< of them, those not ONLINE */
    uint64_t size;                      /**< bytes on its disks; a raidz's parity counted, a mirror once */
    uint64_t allocated;
    uint64_t free;
    double   fragmentation_percent;     /**< of the free space */
    uint64_t read_bytes_per_sec;        /**< from its disks, all copies and parity counted */
    uint64_t write_bytes_per_sec;       /**< to them */
    double   reads_per_sec;
    double   writes_per_sec;
    uint64_t errors;                    /**< its vdevs' reads, writes and checksums that failed */
} budyk_zpool_c;
#define BUDYK_ZPOOL_SPACE (1u << 0)     /**< size, allocated, free */
#define BUDYK_ZPOOL_FRAG  (1u << 1)     /**< fragmentation_percent */
#define BUDYK_ZPOOL_VDEVS (1u << 2)     /**< disks, the rates, errors */
#define BUDYK_ZPOOL_ALL   ((1u << 3) - 1)
/** Its space allocated, % of its size; 0 when it does not say. */
double budyk_zpool_used_percent(const budyk_zpool_c* p);

/** A vdev of a ZFS pool: a disk, or a mirror, raidz or draid of them. A
 * cache device and a spare not in use have no such counters (the L2ARC's
 * are in the zfs group). */
typedef struct {
    char     name[256];                 /**< the pool, `/` and the vdev: `tank/mirror-0`, `tank/sda` */
    char     state[16];                 /**< `ONLINE`, `DEGRADED`, `FAULTED`, `OFFLINE`, ... */
    uint32_t depth;                     /**< 0 for one the pool stripes over, 1 for a disk in it, ... */
    uint32_t leaf;                      /**< 1: a disk, a partition or a file */
    uint64_t size;                      /**< bytes: a raidz's with its parity, a mirror's once */
    uint64_t allocated;                 /**< of them; with a depth, 0: its mirror or raidz has it */
    uint64_t read_bytes_per_sec;        /**< a mirror's or raidz's: its disks', summed */
    uint64_t write_bytes_per_sec;
    double   reads_per_sec;
    double   writes_per_sec;
    uint64_t read_errors;               /**< since the pool was imported, or `zpool clear` */
    uint64_t write_errors;
    uint64_t checksum_errors;
} budyk_vdev_c;

/** A ZFS dataset's space as zfs(8) reads it (`collection.zpool`): a
 * filesystem's, mounted or not, or a volume's. */
typedef struct {
    char     name[256];                 /**< `tank/home` */
    uint32_t volume;                    /**< 1: a volume, 0: a filesystem */
    uint64_t used;                      /**< bytes, by it, its snapshots and what is below it */
    uint64_t available;                 /**< to it: the pool's free space, less with a quota */
    uint64_t referenced;                /**< its own data, as it is now */
    uint64_t used_by_snapshots;         /**< of `used`: freed if all its snapshots were destroyed */
    uint64_t quota;                     /**< 0: none of its own; a volume has none */
} budyk_dataset_space_c;
/** Its space used, % of what it may take (used + available). */
double budyk_dataset_used_percent(const budyk_dataset_space_c* d);

/** An entity's cumulative counters at the previous tick, by name. */
typedef struct {
    char     name[32];
    uint64_t c[8];
} budyk_entity_prev_c;

#define BUDYK_MAX_COUNTED 1024  /**< disks or interfaces the total rates follow, each */

/** A device's two byte counters at the previous call, by name: what the
 *  total disk and network rates sum the deltas of. */
typedef struct {
    char     name[32];
    uint64_t a, b;
} budyk_counted_c;

typedef struct {
    /** The lists this tick has (MetricDetail bits, core/metric_set.h),
     * and those it read for the first time in a row (a rate's baseline,
     * not in `collected` yet); set by the daemon's collect_one(), not by
     * the collectors. */
    uint32_t         collected;
    uint32_t         baseline;
    /** How many of each list this tick has; the 32-bit fields go
     * together, so the struct is not padded between them. */
    uint32_t         ncores, ndisks, nifaces, nmounts, nprocs, npools, njails, ndatasets, ngpus;
    uint32_t         nzpools, nvdevs, nspaces;
    /** For the rates: entries in disk_prev / iface_prev, in each
     * proc_track, and in the candidates. */
    uint32_t         ndisk_prev, niface_prev;
    uint32_t         nproc_track[2];
    uint32_t         ntop_cpu, ntop_rss;

    budyk_core_c     cores[BUDYK_MAX_CORES];
    budyk_disk_dev_c disks[BUDYK_MAX_ENTITIES];
    budyk_iface_c    ifaces[BUDYK_MAX_ENTITIES];
    budyk_mount_c    mounts[BUDYK_MAX_ENTITIES];
    /** The union of the top BUDYK_TOP_EACH by CPU and by RSS, by CPU
     * then RSS, largest first. */
    budyk_process_c  procs[2 * BUDYK_TOP_EACH];
    /** The ZFS pools, by name. */
    budyk_pool_c     pools[BUDYK_MAX_ENTITIES];
    /** The jails, by jid. */
    budyk_jail_c     jails[BUDYK_MAX_ENTITIES];
    /** The ZFS datasets with I/O counters, by name. */
    budyk_dataset_c  datasets[BUDYK_MAX_ENTITIES];
    /** The GPUs, by index. */
    budyk_gpu_c      gpus[BUDYK_MAX_GPUS];
    /** The ZFS pools as zpool(8) reads them, by name, and their vdevs in
     * its order: pool by pool, each followed by those below it. */
    budyk_zpool_c    zpools[BUDYK_MAX_ENTITIES];
    budyk_vdev_c     vdevs[BUDYK_MAX_ENTITIES];
    /** The ZFS datasets' space as zfs(8) reads it, by name. */
    budyk_dataset_space_c spaces[BUDYK_MAX_ENTITIES];

    /** Across ticks, for the rates. */
    uint64_t            core_prev[BUDYK_MAX_CORES][7];   /**< 6 parts, total */
    budyk_entity_prev_c disk_prev[BUDYK_MAX_ENTITIES];
    uint64_t            disk_prev_ns;
    budyk_entity_prev_c iface_prev[BUDYK_MAX_ENTITIES];
    uint64_t            iface_prev_ns;
    /** Processes: the previous read and the one being made, by pid
     * (proc_track[proc_cur] is the previous), and the candidates. */
    budyk_proc_prev_c   proc_track[2][BUDYK_MAX_TRACKED_PROCS];
    uint64_t            proc_prev_ns;
    uint64_t            proc_now_ns;
    budyk_process_c     top_cpu[BUDYK_TOP_EACH];
    budyk_process_c     top_rss[BUDYK_TOP_EACH];
    uint8_t             core_has_prev[BUDYK_MAX_CORES];
    uint8_t             proc_cur;
} budyk_detail_c;

/** The process tracker (src/collector/detail.c), driven by the platform
 * process collectors: begin, add each process read, end. CPU% is the
 * change in a process's CPU time since the previous read (same pid and
 * start time) over the time between the reads; a process seen for the
 * first time, or one past BUDYK_MAX_TRACKED_PROCS, reads 0.
 * `cpu_per_sec` is the unit of budyk_proc_read_c::cpu: clock ticks per
 * second (Linux), 1000000 (FreeBSD, microseconds). */
void budyk_procs_begin(budyk_detail_c* d, uint64_t now_ns);
void budyk_procs_add  (budyk_detail_c* d, const budyk_proc_read_c* p, double cpu_per_sec);
void budyk_procs_end  (budyk_detail_c* d);

/** The previous counters of entity `name` in `prev` (n entries), or NULL
 * if it had none: a device that just appeared gets a baseline, not a
 * rate. src/collector/detail.c. */
const budyk_entity_prev_c* budyk_find_prev(const budyk_entity_prev_c* prev, uint32_t n,
                                           const char* name);
/** What a cumulative counter moved from `prev` to `now` into *out: 1, or
 * 0 when it went back (a device made again: nothing moved). `wrap` is the
 * counter's modulus where it can wrap (a 32-bit kernel's: 2^32), or 0: a
 * counter that went from the upper half below `wrap` to the lower half
 * went round, and moved `wrap - prev + now`. src/collector/detail.c. */
int budyk_counter_moved(uint64_t now, uint64_t prev, uint64_t wrap, uint64_t* out);
/** Per-second rate of a cumulative counter between two reads `dns` apart;
 * 0 when there is no previous read or the counter went backwards. */
double budyk_rate(uint64_t now, const uint64_t* prev, uint64_t dns);
/** The same, a counter that went round `wrap` (budyk_counter_moved())
 * counted. */
double budyk_rate_mod(uint64_t now, const uint64_t* prev, uint64_t dns, uint64_t wrap);
/** The same, whole, for the byte rates: computed in double, since
 * delta x 1e9 overflows 64 bits above 18.4 GB per interval (61 MB/s over
 * an L1 interval of 5 minutes); UINT64_MAX at most. */
uint64_t budyk_rate_u64(uint64_t now, const uint64_t* prev, uint64_t dns);
uint64_t budyk_rate_u64_mod(uint64_t now, const uint64_t* prev, uint64_t dns, uint64_t wrap);
/** Whether a sensor's reading can be a temperature: an input of a
 * Super I/O chip with nothing wired to it reads +127 or -128 °C, an ACPI
 * thermal zone whose _TMP never read sane keeps -1 deci-Kelvin
 * (-273.2 °C, FreeBSD). Neither is a reading. */
int budyk_celsius_plausible(double celsius);
/** The clock synchronised by the kernel's NTP discipline: not
 * TIME_ERROR, STA_UNSYNC not set, and the maximum error under 16 s.
 * FreeBSD's kernel lets the maximum error grow (0.5 ms a second) but
 * never sets STA_UNSYNC itself, so a clock whose ntpd or chronyd died
 * read synchronised for ever; Linux's sets it at the same 16 s. */
int budyk_ntp_synced(int time_error, int sta_unsync, double max_error_ms);
/** Inodes in use (files - ffree) and the percent of the total, guarding an
 * implausible free count above the total: a FUSE or network filesystem can
 * report it, and FreeBSD's signed f_ffree cast here from a negative value
 * lands there too. Such a reading is 0 / 0.0, not a near 2^64 unsigned
 * underflow of files - ffree. */
uint64_t budyk_inodes_used(uint64_t files, uint64_t ffree);
double   budyk_inodes_used_percent(uint64_t files, uint64_t ffree);
/** Add what device `name`'s two counters (a, b) moved since the previous
 * call to *moved_a and *moved_b: its own counters against its own last
 * values in `prev` (nprev entries). A device not there last time, or
 * whose counter went back (re-created), moves nothing this time, so one
 * that comes or goes does not move the total by its whole counter; one
 * that went round `wrap` (budyk_counter_moved(): a 32-bit kernel's) moved
 * the way round. Its
 * counters go into next[*nnext] for the next call (BUDYK_MAX_COUNTED at
 * most; past that a device moves nothing). *pos is where in prev to look
 * first: 0 before the first device of a read, then left as this call
 * sets it (after the entry it found), so a read in the same order as the
 * last one finds each device at once. src/collector/detail.c. */
void budyk_counted_add(const budyk_counted_c* prev, uint32_t nprev, uint32_t* pos,
                       budyk_counted_c* next, uint32_t* nnext, const char* name,
                       uint64_t a, uint64_t b, uint64_t wrap,
                       uint64_t* moved_a, uint64_t* moved_b);

int budyk_collect_cpu_linux(budyk_cpu_ctx_c* ctx, budyk_sample_c* s);
/// The same, filling d->cores too when d is not NULL (the _ex collectors
/// below likewise fill their part of the detail).
int budyk_collect_cpu_linux_ex(budyk_cpu_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d);
/// The deltas of the six parts (user, system, iowait, irq, steal, idle)
/// between two reads, none below 0; iowait that went back (the kernel
/// moves a woken task's wait to idle) is taken off idle.
/// src/collector/linux/cpu.c.
void budyk_cpu_part_deltas(const uint64_t now[6], const uint64_t prev[6], uint64_t out[6]);

/// Disk / network collection also needs across-tick state — both accumulate
/// monotonic byte counters and compute per-second rates from the delta.
/// Caller must set s->timestamp_nanos before the call; collector uses the
/// elapsed wall-clock since the previous call to divide the byte delta.
/// First call records the baseline and sets rates to 0. The total is the
/// sum of each device's own delta (budyk_counted_add()): the delta of
/// the summed counters jumped by a whole counter when an interface or a
/// disk came (a veth, a jail's vnet back on the host) and read 0 when one
/// went.
typedef struct {
    budyk_counted_c dev[BUDYK_MAX_COUNTED];   ///< each whole disk's bytes read, written
    uint32_t        ndev;
    uint64_t        prev_ns;
    int             has_prev;
} budyk_disk_ctx_c;

typedef struct {
    budyk_counted_c dev[BUDYK_MAX_COUNTED];   ///< each non-loopback interface's bytes rx, tx
    uint32_t        ndev;
    uint64_t        prev_ns;
    int             has_prev;
} budyk_net_ctx_c;

int budyk_collect_disk_linux   (budyk_disk_ctx_c* ctx, budyk_sample_c* s);
int budyk_collect_network_linux(budyk_net_ctx_c*  ctx, budyk_sample_c* s);
int budyk_collect_disk_linux_ex   (budyk_disk_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d);
int budyk_collect_network_linux_ex(budyk_net_ctx_c*  ctx, budyk_sample_c* s, budyk_detail_c* d);
int budyk_collect_proc_linux   (budyk_sample_c* s);
/// The same, and the top processes in d (not kernel threads) when d is
/// not NULL.
int budyk_collect_proc_linux_ex(budyk_sample_c* s, budyk_detail_c* d);
/// Parsers behind the collectors, exported for the fixture tests.
/// One `/proc/<pid>/stat` line: its state letter and num_threads; or all
/// the tracker needs, and the process flags (PF_KTHREAD: 0x00200000).
int  budyk_linux_parse_proc_stat(const char* line, char* state, uint32_t* threads);
int  budyk_linux_parse_proc_stat_ex(const char* line, budyk_proc_read_c* out, uint32_t* flags);
/// Undo the octal escapes (\040 ...) of a /proc/self/mounts field, in place.
void budyk_linux_unescape_mount(char* s);
int budyk_collect_entropy_linux(budyk_sample_c* s);
int budyk_collect_self_linux   (budyk_sample_c* s);
int budyk_collect_thermal_linux(budyk_sample_c* s);
int budyk_collect_netstat_linux(budyk_netstat_ctx_c* ctx, budyk_sample_c* s);
/// Where the CPU, disk, network, netstat, process
/// and filesystem collectors read /proc
/// from: tests point them at a fixture tree; NULL restores "/proc".
void        budyk_linux_set_proc_root(const char* root);
const char* budyk_linux_proc_root(void);
/// The same for /sys, where the network collector reads each
/// interface's flags and whether it is a device; NULL restores "/sys".
void        budyk_linux_set_sys_root(const char* root);
const char* budyk_linux_sys_root(void);
/// Where the host's root directory is mounted when budyk runs in a
/// container (`collection.host_root`, `serve --host-root`; the compose
/// file mounts it at /host): the filesystem collector then reads the
/// host's mount table, `<host_root>/proc/1/mountinfo`, and asks statvfs()
/// of each point under it, so the filesystems are the host's, named as
/// the host names them. NULL, "" or "/" is none: budyk's own mounts.
void        budyk_linux_set_host_root(const char* root);
/// The host root set, or "" for none.
const char* budyk_linux_host_root(void);
/// The modulus the kernel's device counters (`/proc/net/dev`, diskstats)
/// wrap at: 2^32 on a 32-bit kernel (uname(2)'s machine: i686, armv7l,
/// ...), whose counters are `unsigned long`; 0 on a 64-bit one, where a
/// counter that went back was made again and is not counted as a wrap.
/// Tests set it: budyk_linux_set_kernel_32bit(1 or 0; -1 asks uname).
uint64_t budyk_linux_counter_wrap(void);
void     budyk_linux_set_kernel_32bit(int on);
int budyk_collect_fs_linux     (budyk_sample_c* s);
int budyk_collect_fs_linux_ex  (budyk_sample_c* s, budyk_detail_c* d);
int budyk_collect_clock_linux  (budyk_sample_c* s);

/** Where the cgroup collector reads, found from `<proc>/self/cgroup` and
 * `<proc>/self/mountinfo` (cgroup v2, or v1's memory, cpu, cpuacct and
 * cpuset hierarchies), and its previous counters for the rates. Zero it
 * once and pass the same one every time. */
typedef struct {
    char     mem_dir[512];      /**< "" = none found */
    char     cpu_dir[512];      /**< cpu.max / cpu.stat (v2), cpu.cfs_* / cpu.stat (v1) */
    char     acct_dir[512];     /**< v1's cpuacct.usage; v2: cpu_dir */
    char     cpuset_dir[512];
    char     mem_top[512];      /**< the mount points: a limit is looked for from */
    char     cpu_top[512];      /**< each dir up to these */
    uint8_t  mem_v2, cpu_v2;    /**< which hierarchy each is in */
    uint8_t  resolved;
    uint64_t usage_ns, periods, throttled, oom_kills;   /**< at the previous read */
    uint64_t prev_ns;
    int      has_prev;
    /** This read is a baseline, not a reading: the first, or the dirs
     * changed since the previous one (budyk moved to another cgroup). */
    int      baseline;
} budyk_cgroup_ctx_c;

/** The cgroup's limits and use into s->cgroup. Reads s->mem.total and
 * s->cpu.count as the host's (collect memory and CPU first) and
 * s->timestamp_nanos for the rates. No cgroup to read is present = 0
 * and 0, not an error. src/collector/linux/cgroup.c. */
int budyk_collect_cgroup_linux(budyk_cgroup_ctx_c* ctx, budyk_sample_c* s);
/** Parsers behind it, exported for the fixture tests: the CPUs of a
 * cpuset list ("0-3,8,10-11": 7), 0 for an empty or malformed one; a
 * limit file's value (memory.max, memory.limit_in_bytes: "max", or a
 * v1 limit of 2^62 or more, is none: UINT64_MAX), -1 when unreadable;
 * the quota of a cpu.max line ("150000 100000": 1.5, "max ...": 0). */
uint32_t budyk_cgroup_cpuset_count(const char* list);
int      budyk_cgroup_parse_limit(const char* text, uint64_t* out);
double   budyk_cgroup_parse_cpu_max(const char* text);

/** A dataset's I/O counters at a read, by key (budyk_zfs_dataset_key():
 * its pool and its objset's number). */
typedef struct {
    uint64_t key;
    uint64_t reads, nread, writes, nwritten;   /**< operations and bytes */
} budyk_dataset_prev_c;

/** The ZFS collector's previous counters, for the rates. Zero it once
 * and pass the same one every time. */
typedef struct {
    uint64_t hits, misses, l2_hits, l2_misses;   /**< at the previous read */
    uint64_t demand_hits, demand_misses, throttles, l2_read_bytes, l2_write_bytes;
    uint64_t prev_ns;
    int      has_prev;
    /** This read is a baseline, not a reading: the first with ZFS
     * loaded, or a counter went back (the module was loaded anew). */
    int      baseline;
    /** The datasets' counters: the previous read's (ds[ds_cur], by key)
     * and the one being made, BUDYK_MAX_COUNTED at most; the sums of what
     * they moved since it, and the interval (0: no rates this read). */
    budyk_dataset_prev_c ds[2][BUDYK_MAX_COUNTED];
    uint32_t nds[2];
    uint32_t ds_cur;
    int      ds_has_prev;
    uint64_t ds_prev_ns, ds_now_ns;
    uint64_t moved_reads, moved_nread, moved_writes, moved_nwritten;
} budyk_zfs_ctx_c;

/** The arcstats fields the zfs group reads, and which of them were. */
typedef struct {
    uint64_t size, c, c_min, c_max, hits, misses, l2_size, l2_hits, l2_misses;
    uint64_t data_size, metadata_size;
    uint64_t compressed_size, uncompressed_size;   /**< of the blocks held, as held and as read */
    /** Lookups a reader waits for, not a prefetch's. */
    uint64_t demand_data_hits, demand_data_misses, demand_metadata_hits, demand_metadata_misses;
    uint64_t throttles;                 /**< memory_throttle_count */
    uint64_t l2_asize, l2_read_bytes, l2_write_bytes;
    uint64_t l2_writes_error, l2_cksum_bad, l2_io_error;
    uint32_t found;                     /**< BUDYK_ARC_* bits */
} budyk_arcstats_c;
#define BUDYK_ARC_SIZE      (1u << 0)
#define BUDYK_ARC_C         (1u << 1)
#define BUDYK_ARC_C_MIN     (1u << 2)
#define BUDYK_ARC_C_MAX     (1u << 3)
#define BUDYK_ARC_HITS      (1u << 4)
#define BUDYK_ARC_MISSES    (1u << 5)
#define BUDYK_ARC_L2_SIZE   (1u << 6)
#define BUDYK_ARC_L2_HITS   (1u << 7)
#define BUDYK_ARC_L2_MISSES (1u << 8)
/** One bit for all the others: a field that is not there is 0. */
#define BUDYK_ARC_OTHER     (1u << 9)
/** The fields without which there is no reading. */
#define BUDYK_ARC_NEEDED    (BUDYK_ARC_SIZE | BUDYK_ARC_HITS | BUDYK_ARC_MISSES)
/** An arcstats field by its name: its bit, and where in budyk_arcstats_c
 * its value goes. */
typedef struct {
    const char* name;
    uint32_t    bit;
    size_t      off;
} budyk_arc_field_c;

/** One dataset's counters as a collector read them, from its objset
 * kstat (Linux: `/proc/spl/kstat/zfs/<pool>/objset-0x<id>`, FreeBSD:
 * `kstat.zfs.<pool>.dataset.objset-0x<id>.*`), and which of them were. */
typedef struct {
    char     name[256];                 /**< dataset_name */
    uint64_t reads, nread, writes, nwritten;
    uint32_t found;                     /**< BUDYK_OBJSET_* bits */
} budyk_objset_c;
#define BUDYK_OBJSET_NAME     (1u << 0)
#define BUDYK_OBJSET_READS    (1u << 1)
#define BUDYK_OBJSET_NREAD    (1u << 2)
#define BUDYK_OBJSET_WRITES   (1u << 3)
#define BUDYK_OBJSET_NWRITTEN (1u << 4)
/** The counters, without which a dataset is left out. */
#define BUDYK_OBJSET_COUNTERS (BUDYK_OBJSET_READS | BUDYK_OBJSET_NREAD | \
                               BUDYK_OBJSET_WRITES | BUDYK_OBJSET_NWRITTEN)

/** The ARC, the L2ARC, the pools and the datasets' I/O into s->zfs, and
 * each pool and each dataset into d when d is not NULL (by name, at most
 * BUDYK_MAX_ENTITIES of each; s->zfs.pools and datasets count them all,
 * the I/O totals follow BUDYK_MAX_COUNTED datasets). Reads
 * s->timestamp_nanos for the rates. ZFS not loaded is present = 0 and 0,
 * not an error. src/collector/linux/zfs.c, src/collector/freebsd/zfs.c. */
int budyk_collect_zfs_linux  (budyk_zfs_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d);
int budyk_collect_zfs_freebsd(budyk_zfs_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d);
/** What both platforms share (src/collector/zfs_common.c), exported for
 * the fixture tests and the fuzz target:
 * - the arcstats fields it reads, *n of them;
 * - one line of Linux's arcstats ("name type value") into a: 1 if it
 *   was one of the fields, 0 if not or malformed;
 * - a pool's state kstat (`ONLINE\n`) into out: its first word, at
 *   most 15 bytes of A-Z, a-z, 0-9 and _, "UNKNOWN" if there is none;
 * - the ARC's totals from this read's counters and the previous read's
 *   (ctx), which it then holds: rates over the interval, the hit
 *   percentage, ctx->baseline when there was no previous read or a
 *   counter went back;
 * - one pool counted into z (pools, and pools_unhealthy when its state
 *   is not ONLINE) and listed in d when d is not NULL and has room;
 * - d's pools sorted by name;
 * - a sysctl node's name as the pool's (FreeBSD): the kernel writes each
 *   '.' of a node's name as "%25" (kern_sysctl.c, sysctl_escape_name()),
 *   turned back here into out (cap bytes, cut to fit); a pool's name has
 *   no '%' of its own. */
const budyk_arc_field_c* budyk_zfs_arc_fields(size_t* n);
int  budyk_zfs_arcstats_line(const char* line, budyk_arcstats_c* a);
void budyk_zfs_pool_state(const char* text, char out[16]);
void budyk_zfs_arc_totals(budyk_zfs_ctx_c* ctx, const budyk_arcstats_c* a,
                          uint64_t now_ns, budyk_zfs_c* z);
void budyk_zfs_add_pool(budyk_zfs_c* z, budyk_detail_c* d, const char* name, const char* state);
void budyk_zfs_sort_pools(budyk_detail_c* d);
void budyk_zfs_sysctl_unescape(const char* in, char* out, size_t cap);
/** The datasets' part (src/collector/zfs_common.c), exported likewise:
 * - one line of Linux's objset kstat ("name type value") into o: 1 if it
 *   was dataset_name, reads, nread, writes or nwritten, 0 if not or
 *   malformed; the name is the rest of its line, blanks included (a
 *   dataset's name may have them), at most 255 bytes;
 * - an objset kstat's name ("objset-0x36") into *id: 1, or 0 if it is
 *   not one;
 * - the key a dataset's counters are kept by: its pool's name and its
 *   objset's number (unique in its pool, kept by a rename), hashed;
 * - a read of the datasets: begin it (now_ns, the read's time), add each
 *   dataset (counted in z->datasets; with every counter, its rates since
 *   the previous read of the same key, listed in d when d is not NULL
 *   and has room and o has its name; a dataset not there last time, or
 *   whose counter went back, moved nothing), end it (z's I/O totals: what
 *   each dataset moved, summed; d's datasets sorted by name), which
 *   makes this read the previous one; a read not ended is not one;
 * - forget the datasets' counters (ZFS unloaded): the next read is a
 *   first one. */
int      budyk_zfs_objset_line(const char* line, budyk_objset_c* o);
int      budyk_zfs_objset_id(const char* name, uint64_t* id);
uint64_t budyk_zfs_dataset_key(const char* pool, uint64_t objset);
void     budyk_zfs_datasets_begin(budyk_zfs_ctx_c* ctx, uint64_t now_ns);
void     budyk_zfs_add_dataset(budyk_zfs_ctx_c* ctx, budyk_zfs_c* z, budyk_detail_c* d,
                               uint64_t key, const budyk_objset_c* o);
void     budyk_zfs_datasets_end(budyk_zfs_ctx_c* ctx, budyk_zfs_c* z, budyk_detail_c* d);
void     budyk_zfs_datasets_forget(budyk_zfs_ctx_c* ctx);

/** A jailed process at a read: its CPU time, for the next read's rate. */
typedef struct {
    int32_t  pid;
    uint32_t jid;
    uint64_t start;                     /**< µs since boot: a reused pid is another process */
    uint64_t cpu;                       /**< µs */
} budyk_jail_proc_c;

/** One read of a VNET jail's network stack: its interfaces' counters
 * summed (budyk_freebsd_net_sum()), or why there are none. The traffic
 * helper sends them as they are, over its socket: no pointer in it. */
typedef struct {
    uint64_t at_ns;                     /**< CLOCK_MONOTONIC when read */
    /** Which interfaces were summed (their indexes and epochs, hashed):
     * another value, and the sums are not the last read's to compare. */
    uint64_t ifaces_id;
    uint64_t rx_bytes, tx_bytes, rx_packets, tx_packets;
    uint32_t jid;
    int32_t  err;                       /**< an errno, or 0 */
} budyk_jail_net_c;

/** The jails collector's reads of the jailed processes, for the CPU %.
 * Zero it once, pass the same one every time, and release it with
 * budyk_jails_ctx_free(): the reads are allocated as jailed processes
 * come (none on a host without jails), up to BUDYK_MAX_TRACKED_PROCS. */
typedef struct {
    /** The previous read (procs[cur], by pid) and the one being made,
     * `cap` entries each. */
    budyk_jail_proc_c* procs[2];
    uint32_t nprocs[2];
    uint32_t cap;
    uint64_t prev_ns, now_ns;           /**< the reads' sample times */
    uint64_t prev_up_us, now_up_us;     /**< and their time since boot */
    uint64_t cpu_us;                    /**< this read's CPU time of the jails, so far */
    int      cur;
    int      has_prev;
    /** This read is a baseline, not a reading: the first one. */
    int      baseline;
    /** Why the last read of the jails' list has no RACCT (an errno:
     * ENOSYS, RACCT off; EPERM, budyk not root), 0 when it read it or
     * had no jail to read it for. FreeBSD's collector sets it. */
    int      racct_errno;
    /** The rules' text, kept for the next read (rctl_get_rules(2)
     * fills it: grown on ERANGE, at most 1 MiB), `racct_cap` bytes. */
    char*    racct_rules;
    uint32_t racct_cap;
    /** Each VNET jail's previous network read, by jid
     * (BUDYK_MAX_ENTITIES of them, allocated with the first). */
    budyk_jail_net_c* net_prev;
    uint32_t nnet_prev;
    /** The traffic helper (budyk_jail_net_start()): FreeBSD's process
     * descriptor, its pid and the socket to it, while net_on is set. */
    int      net_on;
    int      net_pd;
    int      net_pid;                   /**< to reap it by */
    int      net_sock;
    /** Its reply, being read: `net_seq` the request it answers,
     * `net_got` bytes so far in net_buf, while net_owed is set. */
    int      net_owed;
    /** The reply owed is of before budyk_jails_net_forget(): not used. */
    int      net_drop;
    uint32_t net_seq;
    uint32_t net_got;
    char*    net_buf;
    /** Why the last read of the jails' list has no traffic of its VNET
     * jails (an errno: EPERM, budyk not root), 0 when it read it or had
     * no VNET jail. FreeBSD's collector sets it. */
    int      net_errno;
    /** The first jail whose own traffic did not read last time, and why
     * (an errno), 0 for none. */
    int      net_jail_errno;
    uint32_t net_jail;
} budyk_jails_ctx_c;

/** The jails into s->jails, and each jail into d when d is not NULL (by
 * jid, at most BUDYK_MAX_ENTITIES; s->jails.count counts them all).
 * Reads s->timestamp_nanos for the CPU %. Linux has none: present = 0.
 * src/collector/linux/jails.c, src/collector/freebsd/jails.c. */
int budyk_collect_jails_linux  (budyk_jails_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d);
int budyk_collect_jails_freebsd(budyk_jails_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d);
/** The sums (src/collector/jails_common.c), driven by the platform's
 * collector, exported for the tests: begin (the sample's time and the
 * time since boot), each jail, each process in a jail, end (the host's
 * CPUs). A process's CPU % is the change in its CPU time since the
 * previous read (same pid and start), or all of it for one started
 * since; a process that ended between the reads is not counted. The
 * jails' CPU % is of the host's CPUs, as cpu.total_percent, at most
 * 100; the first read is a baseline (0). A process of a jail not in d's
 * list (past BUDYK_MAX_ENTITIES) counts in the totals only. */
void budyk_jails_begin(budyk_jails_ctx_c* ctx, budyk_jails_c* j, budyk_detail_c* d,
                       uint64_t now_ns, uint64_t up_us);
void budyk_jails_add_jail(budyk_jails_c* j, budyk_detail_c* d, uint32_t jid, const char* name,
                          const char* hostname, const char* path, int vnet);
void budyk_jails_add_proc(budyk_jails_ctx_c* ctx, budyk_jails_c* j, budyk_detail_c* d, uint32_t jid,
                          int32_t pid, uint64_t start_us, uint64_t cpu_us, uint64_t rss_bytes);
void budyk_jails_end(budyk_jails_ctx_c* ctx, budyk_jails_c* j, budyk_detail_c* d, uint32_t ncpu);
/** The VNET jails' network reads into d's jails, each one's rates since
 * its previous read in ctx, which `v` then replaces: `n` reads, by jid.
 * A jail read for the first time, with other interfaces than last time
 * or a counter that went back (made anew), has none this time
 * (has_net 0), as one whose read failed; so has a jail not in `v`, and
 * its previous read is forgotten. */
void budyk_jails_net_apply(budyk_jails_ctx_c* ctx, budyk_detail_c* d,
                           const budyk_jail_net_c* v, uint32_t n);
/** Forgets the network reads: jails.list was not read last tick, and a
 * rate since the read before that would be over all the time between.
 * The next read is then a first one. */
void budyk_jails_net_forget(budyk_jails_ctx_c* ctx);
/** Releases ctx's reads (and on FreeBSD ends the traffic helper); it is
 * then as zeroed, ready for a first read. */
void budyk_jails_ctx_free(budyk_jails_ctx_c* ctx);

/** What nvidia-smi(1) is asked of each GPU (`--query-gpu=`), in the
 * order budyk_gpu_line() reads: the name last, as it may hold a comma. */
#define BUDYK_GPU_QUERY \
    "index,uuid,utilization.gpu,memory.total,memory.used,temperature.gpu," \
    "power.draw,power.limit,fan.speed,name"
/** One line of its answer (`--format=csv,noheader,nounits`) into *g: 1,
 * or 0 for a line that is not a GPU's (it does not begin with an index,
 * or ends before the name). A value that is not a number (`[N/A]`), or
 * not one it can be (a utilisation over 100, a temperature no sensor
 * reads), is not found. src/collector/gpu.c. */
int  budyk_gpu_line(const char* line, budyk_gpu_c* g);
/** One GPU counted into the totals `t`, zeroed before the first. */
void budyk_gpus_add(budyk_gpus_c* t, const budyk_gpu_c* g);

/** RACCT resource `i`'s name, as rctl(8) writes it (`memoryuse`), and
 * the name of its limit (`memoryuse_limit`); NULL past
 * BUDYK_RACCT_COUNT. */
const char* budyk_racct_name(int i);
const char* budyk_racct_limit_name(int i);
/** A jail's usage, as rctl_get_racct(2) writes it
 * (`cputime=0,datasize=8192,...,writeiops=0`), into usage[]: each
 * resource it names, a resource budyk does not read skipped, a
 * negative amount 0. Returns how many of BUDYK_RACCT_COUNT it found,
 * or -EINVAL for text not of that form (usage then as it was). */
int budyk_racct_parse_usage(const char* text, uint64_t usage[BUDYK_RACCT_COUNT]);
/** Every jail's limits in d from the rules rctl_get_rules(2) writes for
 * the filter `jail:` (`jail:<name>:<resource>:<action>=<amount>[/<per>]`,
 * comma-separated): each listed jail's racct_limit[] set to
 * BUDYK_RACCT_NO_LIMIT, then lowered by each of its own rules that
 * limits it (budyk_jail_c::racct_limit). A rule not of that form, of a
 * jail not in d, per process or user, or on a resource budyk does not
 * read is skipped; so is one of a jail whose name has a comma (the
 * kernel's list cannot tell it apart). Returns the rules that applied. */
int budyk_racct_apply_rules(budyk_detail_c* d, const char* text);

/// FreeBSD collectors. Same shape as Linux ones; built only when
/// BUDYK_PLATFORM=freebsd. Returns 0 on success, negative errno on failure.
int budyk_collect_memory_freebsd (budyk_sample_c* s);
int budyk_collect_load_freebsd   (budyk_sample_c* s);
int budyk_collect_uptime_freebsd (budyk_sample_c* s);
int budyk_collect_cpu_freebsd    (budyk_cpu_ctx_c*  ctx, budyk_sample_c* s);
int budyk_collect_disk_freebsd   (budyk_disk_ctx_c* ctx, budyk_sample_c* s);
int budyk_collect_network_freebsd(budyk_net_ctx_c*  ctx, budyk_sample_c* s);
int budyk_collect_cpu_freebsd_ex    (budyk_cpu_ctx_c*  ctx, budyk_sample_c* s, budyk_detail_c* d);
int budyk_collect_disk_freebsd_ex   (budyk_disk_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d);
int budyk_collect_network_freebsd_ex(budyk_net_ctx_c*  ctx, budyk_sample_c* s, budyk_detail_c* d);
/** Whether an interface of if_data type `type` whose driver and unit are
 *  `driver` (IFDATA_DRIVERNAME, "epair3" for one renamed e0a_web) is a
 *  device's, whose traffic the network totals count: Ethernet or 802.11,
 *  and the driver (the letters before the unit) none of `cloners`
 *  (`ncloners` names of IFNAMSIZ bytes each, as SIOCIFGCLONERS gives
 *  them) but wlan, and not netgraph's ngeth. */
int budyk_freebsd_iface_physical(const char* driver, unsigned int type,
                                 const char* cloners, uint32_t ncloners);
/** Whether such an interface is one a VNET jail's traffic goes through:
 *  a device's, or the jail's end of an epair or a netgraph ngeth, which
 *  is what connects it. A bridge, vlan or tunnel in the jail is not:
 *  its packets cross one of these too. */
int budyk_freebsd_iface_jail_link(const char* driver, unsigned int type,
                                  const char* cloners, uint32_t ncloners);
/** The interfaces of the network stack the caller is in, summed: those
 *  budyk_freebsd_iface_jail_link() names or, without one, every one but
 *  the loopback (a jail given a vlan of the host's). 0, or -errno; sets
 *  every field of *out but jid and err. */
int budyk_freebsd_net_sum(budyk_jail_net_c* out);
/** The VNET jails' network counters are in their own stacks, which only
 *  a process attached to the jail (jail_attach(2), root's) can ask, and
 *  an attached process stays so. Hence a helper process: it forks a
 *  child for each jail at each read, which attaches, sums the jail's
 *  interfaces, writes them down a pipe and ends.
 *  src/collector/freebsd/jail_net.c.
 *
 *  budyk_jail_net_start() forks the helper into ctx, before the caller
 *  has threads or a secret in its memory: 0, or -errno (-EPERM: not
 *  root; -ENOTSUP: a kernel without VIMAGE), and ctx without one. It
 *  ends with the caller, whatever ends that. budyk_jail_net_stop() ends
 *  it. budyk_jail_net_read() asks it for d's VNET jails and applies its
 *  reply, waiting at most `timeout_ms` for it: a later one is taken at
 *  the next call. 0 (or no VNET jail in d), -EPERM or -ENOTSUP without
 *  a helper, -ETIMEDOUT, or another -errno once the helper is gone. */
int  budyk_jail_net_start(budyk_jails_ctx_c* ctx);
void budyk_jail_net_stop(budyk_jails_ctx_c* ctx);
int  budyk_jail_net_read(budyk_jails_ctx_c* ctx, budyk_detail_c* d, int timeout_ms);
/** Whether a devstat entry of type DIRECT named `device_name` (without
 *  the unit: "ada", "md") is a disk whose I/O the totals count: not an
 *  md(4) memory disk nor a CTL block-backend LUN (cbb), whose I/O is a
 *  disk's under them or no disk's at all. */
int budyk_freebsd_disk_counted(const char* device_name);
/** A process's state letter as ps(1) prints it from `ki_stat` and
 *  `ki_tdflags` (a long): R, S, D (a sleep a signal cannot end: TDF_SINTR clear),
 *  W, L, T, Z. D and L count as blocked. */
char budyk_freebsd_proc_state(int stat, long tdflags);
/** The state proc.* counts a process under: budyk_freebsd_proc_state(),
 *  except that a kernel process (`p_system`: P_SYSTEM) in D, L or R is
 *  sleeping. Kernel processes sleep without PCATCH (TDF_SINTR never
 *  set), so their idle sleeps read as D and some 20 of them ([kernel],
 *  [cam], [pagedaemon], [syncer], [zfskern]) were "blocked" on an idle
 *  host, for its whole life, as the idle process was "running"; Linux's
 *  kernel threads (state I) count as sleeping. */
char budyk_freebsd_proc_counted_state(int stat, long tdflags, int p_system);
/** Whether mount list entry `i` of `n` is hidden under a later mount on
 *  the same point (getmntinfo() lists mounts in mount order, covered
 *  ones included): statfs() of its point reaches the covering filesystem,
 *  so a ZFS dataset under an NFS mount on /home had the NFS server asked
 *  on every tick (the main thread blocked on a hard mount with the server
 *  down), and listed the export as local. */
struct statfs;
int budyk_freebsd_mount_hidden(const struct statfs* list, int n, int i);
/** The counters of `name` (net.inet.tcp.stats, net.inet.udp.stats) into
 *  `out`, `size` bytes, the struct of the headers budyk was built with.
 *  The running kernel's may be longer: struct tcpstat has 984 bytes on
 *  FreeBSD 14.5 and 1000 on 15.1 and 15.2, and a read into the shorter
 *  one fails (ENOMEM), so a budyk built on 14.5 had no TCP group on 15.x.
 *  What both have is taken; the fields budyk reads, in the first `need`
 *  bytes, have the same places on all three. 0; -EPROTO when the kernel
 *  has less than `need` bytes; -EINVAL for a null pointer; -errno. */
int budyk_freebsd_read_stats(const char* name, void* out, size_t size, size_t need);
/** The ICMP group's counts, cumulative, as budyk_freebsd_icmp_totals()
 *  reads them. */
typedef struct budyk_icmp_totals_c {
    uint64_t in;          /**< messages received: taken by type, and the malformed */
    uint64_t out;         /**< messages the kernel sent */
    uint64_t in_errors;   /**< received and dropped as malformed */
    uint64_t in_unreach;  /**< destination unreachable received */
} budyk_icmp_totals_c;
/** The ICMP counts of net.inet.icmp.stats from the `n` uint64_t counters
 *  the kernel copied out: one for each u_long of struct icmpstat on a
 *  64-bit kernel (a 32-bit process on one too), every count exact; one
 *  for each pair of them on a 32-bit kernel (i386, armv7: the kernel's
 *  counters are a struct icmpstat's 8-byte slots, its u_long 4 bytes),
 *  the errors and destination unreachable exact (source quench, which
 *  no one sends, in with it), the messages in and out off by the errors
 *  the kernel did not send about an ICMP error (icps_oldicmp). 0;
 *  -EPROTO for a count that is neither, or a struct icmpstat this does
 *  not know the pairs of; -EINVAL for a null pointer. */
int budyk_freebsd_icmp_totals(const uint64_t* counters, size_t n, budyk_icmp_totals_c* out);
int budyk_collect_proc_freebsd   (budyk_sample_c* s);
int budyk_collect_proc_freebsd_ex(budyk_sample_c* s, budyk_detail_c* d);
int budyk_collect_entropy_freebsd(budyk_sample_c* s);
int budyk_collect_self_freebsd   (budyk_sample_c* s);
int budyk_collect_thermal_freebsd(budyk_sample_c* s);
int budyk_collect_netstat_freebsd(budyk_netstat_ctx_c* ctx, budyk_sample_c* s);
int budyk_collect_fs_freebsd     (budyk_sample_c* s);
int budyk_collect_fs_freebsd_ex  (budyk_sample_c* s, budyk_detail_c* d);
int budyk_collect_clock_freebsd  (budyk_sample_c* s);

#ifdef __cplusplus
}
#endif
#endif // BUDYK_SAMPLE_C_H
