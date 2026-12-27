// SPDX-License-Identifier: BSD-3-Clause
#pragma once
/// @file
/// The per-entity detail on disk: a tick's lists (each core, disk,
/// interface, filesystem, ZFS pool, jail, ZFS dataset, GPU, pool and vdev
/// as zpool(8) reads them, and the top processes), as rows packed into
/// fixed-size records of the detail rings (`tier2-detail.ring`,
/// `tier3-detail.ring`; DetailStore). A tick's rows take as many records
/// as they need, each with the tick's timestamp; a row is never split.
///
/// Record (kDetailRecordSize bytes, all fields little-endian):
///
///     u64  timestamp_nanos      the tick's (a fold: its window's end)
///     u8   level                the ring's: L2 or L1
///     u8   flags                bit 0: folded (kRecordFolded)
///     u32  crc32c               everything but these four bytes
///     u8   payload version      kDetailPayloadVersion
///     u16  rows                 in this record
///     rows, then zero bytes to the record's end
///
/// Row: u8 kind (DetailKind), u16 body length, the body. A reader skips
/// a kind it does not know and the bytes past the fields it knows, so a
/// later version may add kinds and append fields. A string is a u8
/// length and its bytes. Bodies:
///
///     core       u32 id; f32 total, user, system, iowait, irq, steal, idle %
///     disk       str name; u64 read, write B/s; f32 reads/s, writes/s, busy %
///     interface  str name; u64 rx, tx B/s; f32 rx, tx packets/s, rx, tx
///                errors/s, rx drops/s; u8 up
///     mount      str mount point, type, device; u64 total, used, avail
///                bytes; f32 used %; u64 inodes total, used; f32 inodes %
///     process    i32 pid; str name; u8 state; u32 threads; f32 CPU %;
///                u64 RSS bytes
///     pool       str name; str state (`ONLINE`, `DEGRADED`, ...)
///     jail       u32 jid; str name, hostname, path; u8 vnet; u32
///                processes; f32 CPU %; u64 RSS bytes; u8 RACCT read
///                and, when 1, u64 each resource's usage and u64 its
///                limit (BUDYK_RACCT_COUNT each, in BUDYK_RACCT_* order;
///                UINT64_MAX no limit); u8 traffic read and, when 1, u64
///                rx, tx B/s; f32 rx, tx packets/s
///     dataset    str name; u64 read, write B/s; f32 reads/s, writes/s
///     gpu        u32 index; str name, uuid; u8 the values it has
///                (BUDYK_GPU_* bits); f32 utilisation %, celsius, watts,
///                watts limit, fan %; u64 memory total, used
///     zpool      str name, state; u8 the values it has (BUDYK_ZPOOL_*
///                bits); u32 disks, those not ONLINE; u64 size,
///                allocated, free; f32 fragmentation %; u64 read, write
///                B/s; f32 reads/s, writes/s; u64 errors
///     vdev       str name (`pool/vdev`), state; u8 depth, leaf; u64
///                size, allocated, read, write B/s; f32 reads/s,
///                writes/s; u64 read, write, checksum errors
///     space      str name (a dataset's); u8 volume; u64 used,
///                available, referenced, used by snapshots, quota
///
/// The rows from the pool's on came after the first release of the
/// format: a reader of an older one skips them, as it would any kind it
/// does not know. A jail's RACCT came after its row, and its traffic
/// after that: a row that ends before one has none, and a reader of
/// before skips it.

#include "core/sample.h"
#include "core/sample_c.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace budyk {

/// Header tier byte of a detail ring: this bit with the tier of the ring
/// whose cadence it keeps (`tier2-detail.ring` 0x42, `tier3-detail.ring`
/// 0x43).
constexpr uint8_t  kDetailRingTier       = 0x40;
/// The size of a detail ring's records; a row is at most some 990 bytes
/// (a jail's name, hostname and path of 255 each, its RACCT and its
/// traffic).
constexpr uint32_t kDetailRecordSize     = 1024;
constexpr uint8_t  kDetailPayloadVersion = 1;

/// A row's kind byte.
enum class DetailKind : uint8_t {
    Core = 1, Disk = 2, Interface = 3, Mount = 4, Process = 5, Pool = 6, Jail = 7,
    Dataset = 8, Gpu = 9, Zpool = 10, Vdev = 11, Space = 12,
};

/// One tick's lists, as stored: those the tick collected (each list in
/// the collector's order) or a fold window's (DetailAggregator).
struct DetailTick {
    uint64_t timestamp_nanos = 0;
    Level    level  = Level::L1;
    bool     folded = false;
    std::vector<budyk_core_c>     cores;
    std::vector<budyk_disk_dev_c> disks;
    std::vector<budyk_iface_c>    ifaces;
    std::vector<budyk_mount_c>    mounts;
    std::vector<budyk_process_c>  procs;
    std::vector<budyk_pool_c>     pools;
    std::vector<budyk_jail_c>     jails;
    std::vector<budyk_dataset_c>  datasets;
    std::vector<budyk_gpu_c>      gpus;
    std::vector<budyk_zpool_c>    zpools;
    std::vector<budyk_vdev_c>     vdevs;
    std::vector<budyk_dataset_space_c> spaces;

    /// No row in any list.
    bool   empty() const;
    /// Rows in all lists.
    size_t rows() const;
};

/// The lists `d` collected this tick (its `collected` bits, of those in
/// `kinds`: MetricDetail bits) into `out`, whose timestamp, level and
/// folded flag the caller sets. A list `d` has from an earlier tick but
/// not this one's (a level that does not collect it) is left out.
void detail_tick_from(const budyk_detail_c& d, uint32_t kinds, DetailTick* out);

/// Encodes `t` into whole records appended to `*out`, `*records` of them
/// (0 for a tick with no rows). 0, or -1 on bad arguments.
int detail_encode(const DetailTick& t, std::vector<uint8_t>* out, size_t* records);

/// The record's framing, its CRC checked: timestamp, level, folded. 0,
/// or -1 bad arguments, -2 too short, -3 CRC, -4 level byte, -5 payload
/// version or row count it cannot hold.
int detail_record_head(const void* buf, size_t len, uint64_t* ts, uint8_t* level, bool* folded);

/// Decodes one record: its framing into `out`'s timestamp, level and
/// folded flag, its rows appended to `out`'s lists. A row of a kind not
/// in `kinds` (MetricDetail bits), or whose name is not `name` when that
/// is not empty (a core's id, a disk's or interface's name, a mount
/// point, a process's, a pool's, a jail's, a dataset's or a vdev's name,
/// a GPU's index), is
/// skipped. 0, a detail_record_head() code,
/// or -6 for a row that runs past the record or is shorter than its
/// kind's fields (the rows before it stay in `out`).
int detail_decode(const void* buf, size_t len, DetailTick* out,
                  uint32_t kinds = 0xFFFFFFFFu, const std::string& name = std::string());

} // namespace budyk
