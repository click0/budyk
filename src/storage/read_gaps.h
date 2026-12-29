// SPDX-License-Identifier: BSD-3-Clause
/// @file
/// The stretches of a ring one query has found unreadable, so that it
/// reads each of them once.
#pragma once

#include <cstdint>
#include <iterator>
#include <map>

namespace budyk {

/// A binary search in a ring steps forward past the records that do not
/// read. Past one torn record that is nothing; past a large damaged
/// stretch (a disk's lost blocks) each step of each search read it to its
/// end again, and a query over all levels searches once for every folded
/// record: with 40 % of tier1.ring lost, 45 s of the HTTP thread for a
/// request of 50 records, and the time grew with their number. A reader
/// keeps this for as long as its query lasts: a record that does not read
/// stays so, but for one the writer laps meanwhile, which is newer than
/// what the query looks for.
class ReadGaps {
public:
    /// A stretch shorter than this is not kept: reading it again costs
    /// less than keeping it. It bounds what is kept as well, to one entry
    /// for so many records of the ring.
    static constexpr uint64_t kMinRun = 16;

    /// `k`, or where the kept stretch that holds it ends.
    uint64_t past(uint64_t k) const {
        if (runs_.empty()) return k;
        auto it = runs_.upper_bound(k);
        if (it == runs_.begin()) return k;
        --it;
        return it->second > k ? it->second : k;
    }

    /// None of the records [from, to) reads. Joined with the stretches it
    /// meets.
    void add(uint64_t from, uint64_t to) {
        if (to <= from || to - from < kMinRun) return;
        auto it = runs_.upper_bound(from);
        if (it != runs_.begin()) {
            const auto before = std::prev(it);
            if (before->second >= from) {
                if (before->second >= to) return;
                from = before->first;
                it = runs_.erase(before);
            }
        }
        while (it != runs_.end() && it->first <= to) {
            if (it->second > to) to = it->second;
            it = runs_.erase(it);
        }
        runs_.emplace_hint(it, from, to);
    }

    /// How many stretches are kept.
    uint64_t size() const { return runs_.size(); }

private:
    std::map<uint64_t, uint64_t> runs_;   ///< a stretch's start -> its end, none touching another
};

} // namespace budyk
