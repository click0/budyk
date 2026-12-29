// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "core/sample.h"
#include "core/sample_c.h"
#include "storage/detail_aggregator.h"
#include "storage/detail_codec.h"
#include "storage/ring_file.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace budyk {

/// The per-entity history: each core, disk, interface, filesystem and
/// the top processes, in two rings of DetailTick records
/// (detail_codec.h) beside tier2.ring and tier3.ring, at their cadence:
///
///   `tier2-detail.ring`  ←  an L2 tick's lists, and one tick per L2
///                           interval folded from L3 / custom-level ticks
///   `tier3-detail.ring`  ←  an L1 tick's lists, and one tick per L1
///                           interval folded from everything finer
///
/// L3 and custom-level ticks are not stored as they are: 1 Hz of every
/// list would take the ring in hours. A level that does not collect a
/// list stores none of it (L1 reads `standard` by default: no lists), so
/// the history has the lists of the stretches when a finer level ran (an
/// anomaly, a dashboard open) or a level that collects them.
///
/// The daemon calls store() once per collecting tick, after
/// TierManager::store(), with the same fold windows. query() and
/// query_all() may run on another thread, as TierManager's do.
class DetailStore {
public:
    static constexpr const char* kL2Ring = "tier2-detail.ring";   ///< L2 cadence
    static constexpr const char* kL1Ring = "tier3-detail.ring";   ///< L1 cadence

    /// Opens (creates) the rings in `data_dir`, `l2_mb` and `l1_mb` MiB
    /// (storage.tier2_detail_max_mb, tier3_detail_max_mb); 0 leaves that
    /// ring out: not opened, nothing stored in it. 0, or negative with
    /// last_error() saying which ring and why.
    int  init(const char* data_dir, int l2_mb, int l1_mb);
    /// The rings a daemon made, for reading only (suggest-rules): nothing
    /// is created, counted in or written; store() fails and close()
    /// writes nothing. A ring that does not open is left out (has()) and
    /// named in last_error(), the other one still read: 0 when each ring
    /// of a size over 0 opened, else -3 (the L2 ring did not), -4 (the
    /// L1 ring did not, the L2 ring did), -1 or -2 as init().
    int  open_read_only(const char* data_dir, int l2_mb, int l1_mb);
    /// open_read_only() of the rings in the directory `dirfd`: what
    /// suggest-rules reads in capability mode, where the data_dir is
    /// reached by its descriptor alone.
    int  open_read_only_at(int dirfd, int l2_mb, int l1_mb);
    const std::string& last_error() const;

    /// Records init() counted in past a ring's write index (a crash
    /// between a record's pwrite and the index update), for the log.
    struct Recovered {
        std::string ring;
        uint64_t    records = 0;
    };
    const std::vector<Recovered>& recovered() const;

    /// As TierManager::set_fold_windows(): the L2 and L1 intervals.
    void set_fold_windows(uint64_t l2_ns, uint64_t l1_ns);

    /// The lists `d` collected on the tick of `s` (its timestamp and
    /// level): stored at L2 or L1, folded at a finer level. 0, or
    /// negative if a write failed (store_error()) or not initialised.
    int  store(const Sample& s, const budyk_detail_c& d);
    /// The same, of a tick already in DetailTick form (its level and
    /// timestamp set, folded false).
    int  store(const DetailTick& t);
    /// The rings whose last write failed, and why; empty when none is
    /// failing (TierManager::store_error()).
    const std::string& store_error() const;

    /// Writes the open fold windows and closes the rings.
    void close();

    /// Whether init() opened the ring of `level` (L2 or L1).
    bool has(Level level) const;

    /// The ticks of one ring (L2: tier2-detail, L1: tier3-detail) in
    /// [since_ns, until_ns] (until 0: now), oldest first, at most
    /// `max_ticks` spread evenly over the window, its newest included
    /// (one is the newest). Each with the rows of the `kinds`
    /// (MetricDetail bits) whose name is `name` when that is not empty
    /// (detail_decode()); a tick with none is left out. The number of
    /// ticks appended, or -1 on bad arguments or a ring init() did not
    /// open.
    int  query(Level level, uint64_t since_ns, uint64_t until_ns, size_t max_ticks,
               uint32_t kinds, const std::string& name, std::vector<DetailTick>* out) const;
    /// Both rings merged by time, as TierManager::query_all(): a folded
    /// L1 tick is left out where tier2-detail reaches back to its
    /// window's start (it holds the finer ticks there); past
    /// `max_ticks`, thinned by time to the newest tick of each of that
    /// many slices of the window.
    int  query_all(uint64_t since_ns, uint64_t until_ns, size_t max_ticks,
                   uint32_t kinds, const std::string& name, std::vector<DetailTick>* out) const;

    /// The capacity (records) a ring of `mb` MiB is opened with (fsck);
    /// 0 for 0 MiB, the ring left out.
    static uint64_t capacity_for_mb(int mb);

    /// Records read from tier2-detail.ring since init(), as
    /// TierManager::tier1_reads().
    uint64_t l2_reads() const;

private:
    int  write(RingFile* ring, const DetailTick& t);
    int  feed(DetailAggregator* agg, RingFile* ring, uint64_t window_ns, const DetailTick& t);
    int  flush(DetailAggregator* agg, RingFile* ring);
    /// Opens the ring `leaf` in `data_dir`, or in the directory `dirfd`
    /// when `data_dir` is null (a read-only open only).
    bool open_ring(int dirfd, const char* data_dir, const char* leaf, uint8_t tier, int mb,
                   RingFile* ring, bool read_only);
    int  open_read_only_impl(int dirfd, const char* data_dir, int l2_mb, int l1_mb);
    int  query_ring(const RingFile* ring, uint64_t since_ns, uint64_t until_ns, size_t max_ticks,
                    uint32_t kinds, const std::string& name, std::vector<DetailTick>* out) const;

    RingFile ring2_, ring1_;
    bool     on2_ = false, on1_ = false;
    bool     ready_ = false;
    bool     read_only_ = false;
    std::string last_error_;
    std::vector<Recovered> recovered_;
    std::vector<std::pair<const RingFile*, std::string>> failing_;
    std::string store_error_;

    uint64_t fold_l2_ns_ = 0;
    uint64_t fold_l1_ns_ = 0;
    DetailAggregator fold_l2_{Level::L2};
    DetailAggregator fold_l1_{Level::L1};
};

} // namespace budyk
