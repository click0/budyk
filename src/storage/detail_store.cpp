// SPDX-License-Identifier: BSD-3-Clause
#include "storage/detail_store.h"

#include "core/metric_set.h"
#include "storage/read_gaps.h"
#include "storage/ring_check.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>

namespace budyk {

namespace {

// Time-ordered access to a detail ring by logical index (write order):
// the records of a tick are consecutive and carry its timestamp.
class DetailReader {
public:
    explicit DetailReader(const RingFile* ring)
        : ring_(ring), cap_(ring->capacity()), buf_(kDetailRecordSize) {
        const uint64_t widx  = ring->write_index();
        const uint64_t valid = widx < cap_ ? widx : cap_;
        oldest_ = widx - valid;
        end_    = widx;
    }

    bool     empty()  const { return cap_ == 0 || end_ == oldest_; }
    uint64_t oldest() const { return oldest_; }
    uint64_t end()    const { return end_; }

    // The record's timestamp, its CRC checked.
    bool head(uint64_t logical, uint64_t* ts) {
        return ring_->read_at(logical % cap_, buf_.data(), buf_.size()) == 0 &&
               detail_record_head(buf_.data(), buf_.size(), ts, nullptr, nullptr) == 0;
    }

    // Timestamp at `logical`, stepping forward past records that don't
    // read (a long run of them is read once: ReadGaps). False if none
    // reads up to the end.
    bool ts_from(uint64_t logical, uint64_t* ts) {
        uint64_t k = logical;
        while ((k = gaps_.past(k)) < end_) {
            if (head(k, ts)) { gaps_.add(logical, k); return true; }
            ++k;
        }
        gaps_.add(logical, end_);
        return false;
    }

    // First logical index whose timestamp is >= ts (end() if none): a
    // binary search, the ring being in time order.
    uint64_t lower_bound(uint64_t ts) {
        uint64_t lo = oldest_, hi = end_;
        while (lo < hi) {
            const uint64_t mid = lo + (hi - lo) / 2;
            uint64_t t = 0;
            if (!ts_from(mid, &t) || t >= ts) hi = mid;
            else                              lo = mid + 1;
        }
        return lo;
    }

    // The tick whose record is at `logical`: its records from the first
    // of its run (the same timestamp) on, decoded into *t. *start is
    // where the run begins; the return value one past its end. False in
    // *ok if the record at `logical` does not read.
    uint64_t read_tick(uint64_t logical, uint32_t kinds, const std::string& name,
                       DetailTick* t, uint64_t* start, bool* ok) {
        *ok = false;
        *start = logical;
        uint64_t ts = 0;
        if (!head(logical, &ts)) return logical + 1;
        uint64_t k = logical;
        uint64_t prev = 0;
        while (k > oldest_ && head(k - 1, &prev) && prev == ts) --k;
        *start = k;
        *t = DetailTick{};
        uint64_t at = 0;
        for (; k < end_; ++k) {
            if (ring_->read_at(k % cap_, buf_.data(), buf_.size()) != 0) break;
            DetailTick part;
            if (detail_record_head(buf_.data(), buf_.size(), &at, nullptr, nullptr) != 0 || at != ts) break;
            // A row cut short ends what is read of the record; the rows
            // before it stand.
            (void)detail_decode(buf_.data(), buf_.size(), &part, kinds, name);
            t->timestamp_nanos = part.timestamp_nanos;
            t->level  = part.level;
            t->folded = part.folded;
            t->cores.insert(t->cores.end(), part.cores.begin(), part.cores.end());
            t->disks.insert(t->disks.end(), part.disks.begin(), part.disks.end());
            t->ifaces.insert(t->ifaces.end(), part.ifaces.begin(), part.ifaces.end());
            t->mounts.insert(t->mounts.end(), part.mounts.begin(), part.mounts.end());
            t->procs.insert(t->procs.end(), part.procs.begin(), part.procs.end());
            t->pools.insert(t->pools.end(), part.pools.begin(), part.pools.end());
            t->jails.insert(t->jails.end(), part.jails.begin(), part.jails.end());
            t->datasets.insert(t->datasets.end(), part.datasets.begin(), part.datasets.end());
            t->gpus.insert(t->gpus.end(), part.gpus.begin(), part.gpus.end());
            t->zpools.insert(t->zpools.end(), part.zpools.begin(), part.zpools.end());
            t->vdevs.insert(t->vdevs.end(), part.vdevs.begin(), part.vdevs.end());
            t->spaces.insert(t->spaces.end(), part.spaces.begin(), part.spaces.end());
            *ok = true;
        }
        return k;
    }

private:
    const RingFile*      ring_;
    uint64_t             cap_;
    uint64_t             oldest_ = 0;
    uint64_t             end_    = 0;
    std::vector<uint8_t> buf_;
    ReadGaps             gaps_;
};

bool in_window(uint64_t ts, uint64_t since_ns, uint64_t until_ns) {
    return ts >= since_ns && (until_ns == 0 || ts <= until_ns);
}

} // namespace

uint64_t DetailStore::capacity_for_mb(int mb) {
    if (mb <= 0) return 0;
    const uint64_t cap = static_cast<uint64_t>(mb) * 1024 * 1024 / kDetailRecordSize;
    return cap == 0 ? 1 : cap;
}

bool DetailStore::open_ring(int dirfd, const char* data_dir, const char* leaf, uint8_t tier,
                            int mb, RingFile* ring, bool read_only) {
    char path[1024];
    const char* at = leaf;   // in `dirfd`, without a data_dir
    if (data_dir != nullptr) {
        const int n = std::snprintf(path, sizeof(path), "%s/%s", data_dir, leaf);
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) {
            const std::string why = std::string(leaf) + ": data_dir path too long";
            last_error_ += last_error_.empty() ? why : "; " + why;
            return false;
        }
        at = path;
    }
    const int rc = read_only
        ? ring->open_read_only_at(dirfd, at, tier, kDetailRecordSize, capacity_for_mb(mb))
        : ring->open(at, tier, kDetailRecordSize, capacity_for_mb(mb));
    if (rc != 0) {
        std::string why = std::string(leaf) + ": " + RingFile::describe(rc);
        if (ring->last_errno() != 0) why += std::string(": ") + std::strerror(ring->last_errno());
        if (rc == -6 || rc == -11 || rc == -12) {
            why += " (storage.tier2_detail_max_mb / tier3_detail_max_mb changed? move "
                   "the file aside or restore the old size)";
        }
        last_error_ += last_error_.empty() ? why : "; " + why;
        return false;
    }
    if (read_only) return true;
    const uint64_t back = count_unindexed(*ring);
    if (back > 0 && ring->advance_write_index(back) == 0) recovered_.push_back(Recovered{leaf, back});
    return true;
}

int DetailStore::init(const char* data_dir, int l2_mb, int l1_mb) {
    last_error_.clear();
    recovered_.clear();
    if (data_dir == nullptr) { last_error_ = "data_dir is null"; return -1; }
    if (ready_)              { last_error_ = "already initialised"; return -2; }
    if (l2_mb > 0) {
        if (!open_ring(AT_FDCWD, data_dir, kL2Ring, kDetailRingTier | 2, l2_mb, &ring2_, false)) {
            return -3;
        }
        on2_ = true;
    }
    if (l1_mb > 0) {
        if (!open_ring(AT_FDCWD, data_dir, kL1Ring, kDetailRingTier | 3, l1_mb, &ring1_, false)) {
            if (on2_) ring2_.close();
            on2_ = false;
            return -4;
        }
        on1_ = true;
    }
    ready_ = true;
    return 0;
}

int DetailStore::open_read_only(const char* data_dir, int l2_mb, int l1_mb) {
    if (data_dir == nullptr) {
        last_error_ = "data_dir is null";
        recovered_.clear();
        return -1;
    }
    return open_read_only_impl(AT_FDCWD, data_dir, l2_mb, l1_mb);
}

int DetailStore::open_read_only_at(int dirfd, int l2_mb, int l1_mb) {
    return open_read_only_impl(dirfd, nullptr, l2_mb, l1_mb);
}

int DetailStore::open_read_only_impl(int dirfd, const char* data_dir, int l2_mb, int l1_mb) {
    last_error_.clear();
    recovered_.clear();
    if (ready_)              { last_error_ = "already initialised"; return -2; }
    int rc = 0;
    if (l2_mb > 0) {
        on2_ = open_ring(dirfd, data_dir, kL2Ring, kDetailRingTier | 2, l2_mb, &ring2_, true);
        if (!on2_) rc = -3;
    }
    if (l1_mb > 0) {
        on1_ = open_ring(dirfd, data_dir, kL1Ring, kDetailRingTier | 3, l1_mb, &ring1_, true);
        if (!on1_ && rc == 0) rc = -4;
    }
    ready_ = read_only_ = true;
    return rc;
}

const std::string& DetailStore::last_error() const { return last_error_; }

const std::vector<DetailStore::Recovered>& DetailStore::recovered() const { return recovered_; }

void DetailStore::set_fold_windows(uint64_t l2_ns, uint64_t l1_ns) {
    fold_l2_ns_ = l2_ns;
    fold_l1_ns_ = l1_ns;
}

bool DetailStore::has(Level level) const {
    return level == Level::L2 ? on2_ : level == Level::L1 ? on1_ : false;
}

int DetailStore::store(const Sample& s, const budyk_detail_c& d) {
    if (!ready_ || read_only_) return -1;
    DetailTick t;
    t.timestamp_nanos = s.timestamp_nanos;
    t.level = s.level;
    detail_tick_from(d, kDetailAll, &t);
    return store(t);
}

int DetailStore::store(const DetailTick& t) {
    if (!ready_ || read_only_) return -1;
    RingFile* r2 = on2_ ? &ring2_ : nullptr;
    RingFile* r1 = on1_ ? &ring1_ : nullptr;
    // As TierManager::store(): the window folding into a ring is written
    // before a tick of the ring's own level, so the ring stays in time
    // order. The first failure wins.
    int rc = 0;
    auto keep = [&rc](int r) { if (rc == 0) rc = r; };
    if (t.level == Level::L1) {
        keep(flush(&fold_l2_, r2));
        keep(flush(&fold_l1_, r1));
        keep(write(r1, t));
    } else if (t.level == Level::L2) {
        keep(flush(&fold_l2_, r2));
        keep(feed(&fold_l1_, r1, fold_l1_ns_, t));
        keep(write(r2, t));
    } else {   // L3 or a custom level
        keep(feed(&fold_l2_, r2, fold_l2_ns_, t));
        keep(feed(&fold_l1_, r1, fold_l1_ns_, t));
    }
    return rc;
}

int DetailStore::write(RingFile* ring, const DetailTick& t) {
    if (ring == nullptr || t.empty()) return 0;
    std::vector<uint8_t> recs;
    size_t n = 0;
    if (detail_encode(t, &recs, &n) != 0) return -3;
    bool failed = false;
    for (size_t i = 0; i < n && !failed; ++i) {
        failed = ring->append(recs.data() + i * kDetailRecordSize, kDetailRecordSize) != 0;
    }
    // Kept for the daemon's log, per ring, as TierManager does.
    auto it = failing_.begin();
    while (it != failing_.end() && it->first != ring) ++it;
    if (failed) {
        const char* leaf = ring == &ring2_ ? kL2Ring : kL1Ring;
        std::string why = std::string(leaf) + ": writing a record failed: " +
                          std::strerror(ring->last_errno() != 0 ? ring->last_errno() : EIO);
        if (it == failing_.end()) failing_.emplace_back(ring, std::move(why));
        else                      it->second = std::move(why);
    } else if (it != failing_.end()) {
        failing_.erase(it);
    } else {
        return 0;
    }
    store_error_.clear();
    for (const auto& f : failing_) {
        if (!store_error_.empty()) store_error_ += "; ";
        store_error_ += f.second;
    }
    return failed ? -4 : 0;
}

const std::string& DetailStore::store_error() const { return store_error_; }

int DetailStore::feed(DetailAggregator* agg, RingFile* ring, uint64_t window_ns,
                      const DetailTick& t) {
    if (window_ns == 0 || ring == nullptr) return 0;
    int rc = 0;
    if (agg->size() > 0) {
        const uint64_t first = agg->first_timestamp();
        if (t.timestamp_nanos < first || t.timestamp_nanos - first >= window_ns) {
            rc = flush(agg, ring);
        }
    }
    agg->add(t);
    return rc;
}

int DetailStore::flush(DetailAggregator* agg, RingFile* ring) {
    DetailTick folded;
    if (!agg->fold(&folded)) return 0;   // an empty window
    return write(ring, folded);
}

void DetailStore::close() {
    if (!ready_) return;
    if (!read_only_) {
        flush(&fold_l2_, on2_ ? &ring2_ : nullptr);
        flush(&fold_l1_, on1_ ? &ring1_ : nullptr);
    }
    if (on2_) ring2_.close();
    if (on1_) ring1_.close();
    on2_ = on1_ = false;
    ready_ = read_only_ = false;
}

uint64_t DetailStore::l2_reads() const { return ring2_.reads(); }

int DetailStore::query(Level level, uint64_t since_ns, uint64_t until_ns, size_t max_ticks,
                       uint32_t kinds, const std::string& name,
                       std::vector<DetailTick>* out) const {
    if (!ready_ || out == nullptr || max_ticks == 0 || !has(level)) return -1;
    return query_ring(level == Level::L2 ? &ring2_ : &ring1_, since_ns, until_ns, max_ticks,
                      kinds, name, out);
}

int DetailStore::query_ring(const RingFile* ring, uint64_t since_ns, uint64_t until_ns,
                            size_t max_ticks, uint32_t kinds, const std::string& name,
                            std::vector<DetailTick>* out) const {
    if (until_ns != 0 && since_ns > until_ns) return 0;
    DetailReader r(ring);
    if (r.empty()) return 0;
    int added = 0;

    if (ring->step_back_index() > r.oldest()) {
        // Out of time order (a clock step back is in the ring): no binary
        // search; walk from the newest record, past a stretch of older
        // ones, as TierManager::query_ring() does, keeping the newest
        // max_ticks ticks.
        constexpr uint64_t kDisorderLookback = 1024;
        std::vector<DetailTick> newest_first;
        uint64_t k = r.end(), older_run = 0;
        while (k > r.oldest() && newest_first.size() < max_ticks) {
            const uint64_t idx = k - 1;
            uint64_t ts = 0;
            if (!r.head(idx, &ts)) { k = idx; continue; }
            if (ts < since_ns) {
                if (++older_run > kDisorderLookback) break;
                k = idx;
                continue;
            }
            older_run = 0;
            if (!in_window(ts, since_ns, until_ns)) { k = idx; continue; }
            DetailTick t;
            uint64_t start = idx;
            bool ok = false;
            r.read_tick(idx, kinds, name, &t, &start, &ok);
            k = start < idx ? start : idx;
            if (ok && !t.empty()) newest_first.push_back(std::move(t));
        }
        for (auto it = newest_first.rbegin(); it != newest_first.rend(); ++it) {
            out->push_back(std::move(*it));
            ++added;
        }
        return added;
    }

    // [first, end): the records with since_ns <= ts <= until_ns.
    const uint64_t first = r.lower_bound(since_ns);
    const uint64_t end   = until_ns != 0 && until_ns != UINT64_MAX ? r.lower_bound(until_ns + 1) : r.end();
    if (first >= end) return 0;
    const uint64_t count = end - first;
    const uint64_t take  = count < max_ticks ? count : max_ticks;
    uint64_t next_free = 0;   // records before it are a tick already read
    for (uint64_t k = 0; k < take; ++k) {
        // Evenly spread over the window's records, both ends included;
        // one means the newest.
        const uint64_t idx = take == 1 ? end - 1 : first + (k * (count - 1)) / (take - 1);
        if (idx < next_free) continue;
        DetailTick t;
        uint64_t start = idx;
        bool ok = false;
        next_free = r.read_tick(idx, kinds, name, &t, &start, &ok);
        if (!ok || t.empty() || !in_window(t.timestamp_nanos, since_ns, until_ns)) continue;
        out->push_back(std::move(t));
        ++added;
    }
    return added;
}

int DetailStore::query_all(uint64_t since_ns, uint64_t until_ns, size_t max_ticks,
                           uint32_t kinds, const std::string& name,
                           std::vector<DetailTick>* out) const {
    if (!ready_ || out == nullptr || max_ticks == 0) return -1;
    std::vector<DetailTick> t2, t1;
    if (on2_) query_ring(&ring2_, since_ns, until_ns, max_ticks, kinds, name, &t2);
    if (on1_) query_ring(&ring1_, since_ns, until_ns, max_ticks, kinds, name, &t1);

    // A folded L1 tick repeats what tier2-detail holds wherever that ring
    // reaches back to the start of its window: every finer tick folded
    // into it went into tier2-detail too (stored at L2, or folded there).
    if (on2_ && fold_l1_ns_ > 0) {
        DetailReader r2(&ring2_);
        uint64_t from2 = 0;
        if (!r2.empty() && r2.ts_from(r2.oldest(), &from2)) {
            t1.erase(std::remove_if(t1.begin(), t1.end(), [&](const DetailTick& t) {
                if (!t.folded) return false;
                const uint64_t lo = t.timestamp_nanos > fold_l1_ns_ ? t.timestamp_nanos - fold_l1_ns_ : 0;
                return lo >= from2;
            }), t1.end());
        }
    }

    std::vector<DetailTick> merged;
    merged.reserve(t2.size() + t1.size());
    for (auto& t : t2) merged.push_back(std::move(t));
    for (auto& t : t1) merged.push_back(std::move(t));
    std::stable_sort(merged.begin(), merged.end(), [](const DetailTick& a, const DetailTick& b) {
        return a.timestamp_nanos < b.timestamp_nanos;
    });
    if (merged.size() > max_ticks) {
        // Thin by time: the newest tick of each slice of the window.
        const uint64_t lo   = merged.front().timestamp_nanos;
        const uint64_t span = merged.back().timestamp_nanos - lo + 1;
        std::vector<DetailTick> thinned;
        thinned.reserve(max_ticks);
        uint64_t last_slice = UINT64_MAX;
        for (auto& t : merged) {
            const uint64_t slice = static_cast<uint64_t>(
                (static_cast<long double>(t.timestamp_nanos - lo) * static_cast<long double>(max_ticks)) /
                static_cast<long double>(span));
            if (slice == last_slice) thinned.back() = std::move(t);
            else { thinned.push_back(std::move(t)); last_slice = slice; }
        }
        merged.swap(thinned);
    }
    const int n = static_cast<int>(merged.size());
    for (auto& t : merged) out->push_back(std::move(t));
    return n;
}

} // namespace budyk
