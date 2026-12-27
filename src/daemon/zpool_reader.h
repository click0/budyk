// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "core/sample.h"
#include "core/sample_c.h"
#include "daemon/program_reader.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace budyk {

/// The ZFS pools' space and their vdevs' I/O and errors, read by running
/// zpool(8) (`collection.zpool`): the kernel module has them in no kstat
/// and no sysctl, and its ioctls are libzfs's own, changed from release
/// to release. A run is a `zpool list` and, for each pool, a `zpool get`
/// of its vdevs' properties (OpenZFS 2.2 and later: with an older one the
/// pools have their space only, said once), then a `zfs list` for the
/// datasets' space (when it fails they are left out alone, said once; one
/// that takes too long is not tried again for ten minutes). ProgramReader
/// says when it runs and what a tick gets; the rates are the change between two runs,
/// so the first one, and the first after a stretch without ticks that
/// read the group, is a baseline.
class ZpoolReader {
public:
    using Result = ProgramReader::Result;               ///< what a tick got
    static constexpr int kDefaultGraceMs = ProgramReader::kDefaultGraceMs;

    /// `zpool`, `zfs`: a path, or a name looked up in PATH; an empty `zfs`
    /// leaves the datasets out. The last two are given by the tests only.
    ZpoolReader(const std::string& zpool, const std::string& zfs, int interval_s,
                int timeout_s = ProgramReader::kTimeoutS,
                int retry_s = ProgramReader::kRetryFailedS);
    ~ZpoolReader();                                     ///< stop(kDefaultGraceMs)

    int    start()                  { return reader_.start(); }     ///< ProgramReader::start()
    void   expect(uint64_t mono_ns) { reader_.expect(mono_ns); }    ///< ProgramReader::expect()
    void   stop(int grace_ms)       { reader_.stop(grace_ms); }     ///< ProgramReader::stop()
    /// The last reading into `t` (all 0 when not Read) and, when they are
    /// not null, the pools into `pools`' list, the vdevs into `vdevs`' and
    /// the datasets into `spaces`' (the same struct or not); without
    /// `t->datasets_read` there are none. `now_ns`: the monotonic clock now.
    Result take(uint64_t now_ns, ZpoolStats* t, budyk_detail_c* pools, budyk_detail_c* vdevs,
                budyk_detail_c* spaces);

    class Job;                                          ///< zpool's own part

private:
    std::shared_ptr<Job> job_;
    ProgramReader        reader_;
};

/// The pools in what `zpool list -H -p -o ZPOOL_LIST_COLUMNS` printed, a
/// line each and its columns between tabs, sorted by name; other lines are
/// skipped. A value zpool cannot tell (`-`, a pool out of reach) is not in
/// `found`.
std::vector<budyk_zpool_c> zpool_parse_list(const std::string& text);
/// What zpool_parse_list() reads, in its order.
extern const char* const kZpoolListColumns;

/// A vdev and what its rates are made of.
struct ZpoolVdev {
    budyk_vdev_c v{};           ///< its rates 0: zpool_vdev_rates() makes them
    uint64_t     guid = 0;
    /// Since the pool was imported: bytes read, written; reads, writes. A
    /// disk's own; of the others, 0.
    uint64_t     c[4] = {0, 0, 0, 0};
    int          parent = -1;   ///< the index of the one it is in, -1 for none
    /// A dRAID's distributed spare: its I/O is its disks' already.
    bool         virtual_spare = false;
};

/// The vdevs of `pool` in what `zpool get -H -p -o name,property,value
/// kZpoolVdevProperties POOL all-vdevs` printed, in its order: a vdev is
/// followed by those below it. The pool's own row (`root-0`) is left out,
/// a vdev listed twice (by its guid) kept once. A disk's counters are the
/// kernel's as they are; those of a mirror or a raidz the kernel sums up
/// anew at each `zpool` run on the host, so they are not read.
std::vector<ZpoolVdev> zpool_parse_vdevs(const std::string& pool, const std::string& text);
/// What zpool_parse_vdevs() reads.
extern const char* const kZpoolVdevProperties;

/// The rates of `vdevs`, `dt_ns` after `prev` was read (the same pool's,
/// in any order; a disk not in it, or whose counters went back, has none
/// this time), each mirror's and raidz's the sum of its disks', and `p`'s
/// disks, errors and rates from them (BUDYK_ZPOOL_VDEVS).
void zpool_vdev_rates(const std::vector<ZpoolVdev>& prev, uint64_t dt_ns,
                      std::vector<ZpoolVdev>* vdevs, budyk_zpool_c* p);

/// One pool counted into the totals `t`, all 0 before the first.
void zpool_totals_add(ZpoolStats* t, const budyk_zpool_c& p);

/// The datasets in what `zfs list -H -p -t filesystem,volume -o
/// kZfsListColumns` printed, a line each and its columns between tabs,
/// sorted by name; other lines are skipped. What a dataset does not have
/// (`-`: a volume's quota) is 0.
std::vector<budyk_dataset_space_c> zfs_parse_list(const std::string& text);
/// What zfs_parse_list() reads, in its order.
extern const char* const kZfsListColumns;

/// One dataset counted into the totals `t`.
void zfs_totals_add(ZpoolStats* t, const budyk_dataset_space_c& d);

} // namespace budyk
