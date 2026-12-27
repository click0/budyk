// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "core/sample.h"
#include "storage/detail_codec.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace budyk {

/// Folds a window of finer ticks' lists (L3, a custom level, or L2) into
/// one L2- or L1-level tick for a detail ring, as TierAggregator does the
/// totals (DetailStore drives it). Per entity (a core by its id, a GPU
/// by its index, a disk,
/// interface, filesystem, ZFS pool, jail or ZFS dataset by its name, a
/// process by its pid and name), of the ticks it is in:
///
///   mean   a core's percentages, a disk's, an interface's and a
///          dataset's rates and busy %, a jail's CPU % and RSS, its
///          RACCT rates (pcpu, readbps, writebps, readiops, writeiops)
///          and a VNET jail's traffic (each over the ticks that read
///          it), a GPU's utilisation, watts and fan %, a zpool's and a
///          vdev's rates: what the window looked like on average
///   max    a filesystem's used bytes, used %, inodes used and inodes %
///          (the fullest it was), a process's RSS and threads, a jail's
///          processes and its RACCT amounts (memoryuse, vmemoryuse,
///          swapuse, maxproc, nthr, openfiles: the nearest it came to a
///          limit), a GPU's temperature and memory used, a zpool's
///          fragmentation, unhealthy disks and errors, a vdev's errors;
///          a zpool's and a vdev's size, allocated and free, and all of
///          a dataset's space, are those of the tick it was fullest in
///   min    a filesystem's available bytes
///   last   a filesystem's size, inodes, type and device, an interface's
///          up flag, a process's state, a jail's jid, hostname, path,
///          VNET flag and RACCT limits (of the last tick that read RACCT),
///          a GPU's name, uuid, memory total and watts limit, a zpool's
///          disks, a vdev's place in its pool
///   worst  a pool's, a zpool's and a vdev's state: one not ONLINE at any tick of the window is
///          so in the fold, DEGRADED giving way to any other (FAULTED,
///          UNAVAIL, ...), the last of those as bad
///
/// A process's CPU % is its mean over the window's ticks that had the
/// list, one it was not in counting 0 (it was below the top). The tick
/// keeps the top BUDYK_TOP_EACH by that mean and by RSS, as the live list
/// does, CPU first; a window follows at most kMaxProcesses of them. The
/// lists keep the order their entities came in, cores, jails and GPUs by
/// id and pools, datasets (their I/O and their space) and zpools by name, as the live lists have them. The result
/// has the window's last timestamp, `out_level` and folded = true.
///
/// Single-threaded; fold() returns the window and starts a new one.
class DetailAggregator {
public:
    /// The processes a window follows; past them a new one is left out.
    static constexpr size_t kMaxProcesses = 4096;

    explicit DetailAggregator(Level out_level);

    /// Adds a tick's lists (an empty tick adds nothing).
    void     add(const DetailTick& t);
    /// Ticks added since the window began.
    size_t   size() const;
    /// The first added tick's timestamp (0 if none).
    uint64_t first_timestamp() const;
    /// The window as one tick; false if nothing was added. Resets.
    bool     fold(DetailTick* out);
    void     reset();

private:
    struct CoreAcc  { budyk_core_c last{};     double sum[7] = {0, 0, 0, 0, 0, 0, 0}; uint32_t n = 0; };
    struct DiskAcc  { budyk_disk_dev_c last{}; double sum[5] = {0, 0, 0, 0, 0};       uint32_t n = 0; };
    struct IfaceAcc { budyk_iface_c last{};    double sum[7] = {0, 0, 0, 0, 0, 0, 0}; uint32_t n = 0; };
    struct MountAcc { budyk_mount_c m{}; };
    struct ProcAcc  { budyk_process_c last{};  double cpu_sum = 0; uint64_t rss_max = 0; uint32_t threads_max = 0; };
    struct PoolAcc  { budyk_pool_c p{}; int rank = 0; };
    struct JailAcc  {
        budyk_jail_c last{};
        double   sum[2] = {0, 0};
        uint32_t procs_max = 0;
        uint32_t n = 0;
        /// The ticks that read its RACCT, and their sums (a rate) or the
        /// most (an amount) of each resource, and the last one's limits.
        uint32_t racct_n = 0;
        double   racct[BUDYK_RACCT_COUNT] = {};
        uint64_t racct_limit[BUDYK_RACCT_COUNT] = {};
        /// The ticks that read its traffic, and the sums of the rates:
        /// rx and tx bytes, rx and tx packets.
        uint32_t net_n = 0;
        double   net[4] = {0, 0, 0, 0};
    };
    struct DatasetAcc { budyk_dataset_c last{}; double sum[4] = {0, 0, 0, 0}; uint32_t n = 0; };
    /// Each value of the ticks that had it: the sums and counts of the
    /// means (utilisation, watts, fan), the largest of the others.
    struct GpuAcc {
        budyk_gpu_c g{};
        double      sum[3] = {0, 0, 0};
        uint32_t    n[3]   = {0, 0, 0};
    };
    /// `z` and `v` as they are in the fold but for the means: the sums of
    /// read and write B/s, reads/s and writes/s.
    struct ZpoolAcc { budyk_zpool_c z{}; double sum[4] = {0, 0, 0, 0}; uint32_t n = 0; };
    struct VdevAcc  { budyk_vdev_c v{};  double sum[4] = {0, 0, 0, 0}; uint32_t n = 0; };

    Level    out_level_;
    size_t   n_        = 0;
    uint64_t first_ts_ = 0;
    uint64_t last_ts_  = 0;
    uint32_t proc_ticks_ = 0;   ///< ticks that had the process list

    std::vector<CoreAcc>  cores_;
    std::vector<DiskAcc>  disks_;
    std::vector<IfaceAcc> ifaces_;
    std::vector<MountAcc> mounts_;
    std::vector<ProcAcc>  procs_;
    std::vector<PoolAcc>  pools_;
    std::vector<JailAcc>  jails_;
    std::vector<DatasetAcc> datasets_;
    std::vector<GpuAcc>     gpus_;
    std::vector<ZpoolAcc>   zpools_;
    std::vector<VdevAcc>    vdevs_;
    std::vector<budyk_dataset_space_c> spaces_;   ///< as they are in the fold
    std::unordered_map<uint32_t, size_t>    core_at_, gpu_at_;
    std::unordered_map<std::string, size_t> disk_at_, iface_at_, mount_at_, proc_at_, pool_at_,
                                            jail_at_, dataset_at_, zpool_at_, vdev_at_, space_at_;
};

} // namespace budyk
