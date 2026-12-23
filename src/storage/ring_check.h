// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "storage/ring_file.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace budyk {

/// Records past `ring`'s write_idx that were written but never counted:
/// a crash between a record's pwrite and the write_idx update leaves one
/// (a lost header page, more). They are the consecutive slots after the
/// newest indexed record that decode, carry the ring's level and are
/// newer than the record before (in a detail ring, not older: a tick's
/// records share its timestamp) and not stamped after `now_ns` (0: the
/// realtime clock now); in a wrapped ring the oldest record ends the run,
/// and so does one from before the clock stepped back. TierManager::init()
/// indexes them on start, fsck --repair too.
uint64_t count_unindexed(const RingFile& ring, uint64_t now_ns = 0);

/// Rewrites the ring at `path`, written by an older budyk with smaller
/// records (an older codec version), at `record_size` x `capacity`: the
/// newest records that fit, in order, each decoded with the version it
/// was written in and encoded with this one. Writes `<path>.convert`,
/// syncs it and renames it over `path`, so a crash half-way leaves the
/// old ring. 0 or -errno; *kept / *dropped (oldest beyond the new
/// capacity, or damaged) say what happened to the records. The directory
/// is synced after the rename; that failing is not the conversion's
/// failure (the ring is converted, the rename may not survive a power
/// loss): its errno goes in `*dir_sync_err` (0 when it went through).
int convert_ring(const char* path, uint8_t tier, uint32_t record_size,
                 uint64_t capacity, uint64_t* kept, uint64_t* dropped,
                 int* dir_sync_err = nullptr);

/// The fsync(2) convert_ring() syncs the directory with; a test sets one
/// that fails.
extern int (*g_convert_dir_fsync)(int fd);

/// True if a record of level `level` belongs in a ring with header tier
/// byte `tier`: 1 holds L3, 2 L2, 3 L1, kCustomRingTier a custom level,
/// a detail ring (kDetailRingTier with 2 or 3) L2 or L1.
bool level_fits_ring(uint8_t tier, uint8_t level);

/// True for the header tier byte of a detail ring (DetailStore):
/// `tier2-detail.ring` or `tier3-detail.ring`.
bool is_detail_ring(uint8_t tier);

/// The record size this budyk writes in a ring of header tier `tier`: a
/// detail ring's kDetailRecordSize, else record_size_for_sample().
size_t record_size_for_ring(uint8_t tier);

/// What budyk fsck found in one ring file.
struct RingCheck {
    /// The header (RingFile::read_header): 0, or why it is unusable, in
    /// which case nothing else is filled in.
    int      header_rc    = 0;
    int      header_errno = 0;
    RingFile::Header header;
    bool     unknown_tier  = false;   ///< tier byte not 1, 2, 3, custom or detail
    bool     older_format  = false;   ///< smaller records: an older budyk
                                      ///< wrote it; budyk serve converts it
    bool     newer_format  = false;   ///< larger records: a newer budyk
    int      open_rc       = 0;       ///< RingFile open, after the header

    /// The records write_idx counts.
    uint64_t records      = 0;
    uint64_t valid        = 0;
    uint64_t folded       = 0;
    uint64_t damaged      = 0;        ///< CRC, payload or level byte bad
    uint64_t wrong_level  = 0;        ///< a level that is not this ring's
    uint64_t out_of_order = 0;        ///< older than a record before it
    uint64_t future       = 0;        ///< more than a day ahead of now
    uint64_t read_errors  = 0;        ///< pread failed
    uint64_t first_ts     = 0;        ///< oldest and newest valid record
    uint64_t last_ts      = 0;
    std::vector<uint64_t> damaged_slots;   ///< the first few

    /// Written past write_idx and never counted; indexed with repair.
    uint64_t unindexed    = 0;
    uint64_t recovered    = 0;

    /// Problems that are not repaired by this run (see budyk.8, fsck).
    bool errors() const;
    /// errors() leaving out the unindexed records: a record reaches its
    /// slot before the index moves, so next to a running budyk one past
    /// write_idx may be the one being written now, no problem at all.
    bool errors_but_unindexed() const;
};

/// Checks the ring file at `path` against `now_ns`. With `repair`, the
/// file is opened for writing and the unindexed records are counted in
/// (the only repair: damaged records are already skipped on read, and an
/// out-of-order stretch is real data after a clock step). The caller
/// holds the data_dir lock for a repair. Returns 0 (see *out), or -errno
/// if the file cannot be opened for the repair.
int check_ring(const char* path, bool repair, uint64_t now_ns, RingCheck* out);

/// check_ring() of `name` in the directory `dirfd`: fsck in capability
/// mode reaches the rings through the data_dir's descriptor. A repair
/// opens the ring as it is (RingFile::open_existing_at()), making none.
int check_ring_at(int dirfd, const char* name, bool repair, uint64_t now_ns, RingCheck* out);

} // namespace budyk
