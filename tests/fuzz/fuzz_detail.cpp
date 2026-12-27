// SPDX-License-Identifier: BSD-3-Clause
// The per-entity history's records, as budyk serve, /api/detail and
// budyk fsck read them from a detail ring, whatever a crash or another
// program left there. The first byte picks the way in:
//
//   even  one record: the input, its CRC put right so the rows are
//         parsed, decoded with the kinds and the name the next bytes
//         give; what decodes is encoded again and must decode the same
//   odd   a detail ring (a sparse 1 MiB tier2-detail.ring): a header
//         from the input, then records from it, their CRC put right; fsck
//         reads it, budyk serve's store opens it (the records a crash
//         left counted in), queries it, stores a tick and closes it;
//         suggest-rules reads it (read only) and writes a rule per disk,
//         which must load: a disk's name is anyone's bytes there

#include "ai/baseline.h"
#include "ai/suggest.h"
#include "core/endian.h"
#include "core/metric_set.h"
#include "core/sample.h"
#include "storage/codec.h"
#include "storage/detail_codec.h"
#include "storage/detail_store.h"
#include "storage/ring_check.h"
#include "tmpdir.h"

#include <fcntl.h>
#include <unistd.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace budyk;

namespace {

void fix_crc(uint8_t* r) {
    uint32_t c = crc32c(r, 10);
    c = crc32c(r + kRecordHeaderSize, kDetailRecordSize - kRecordHeaderSize, c);
    le_put_u32(r + 10, c);
}

uint64_t take_u64(const uint8_t*& p, size_t& n) {
    uint64_t v = 0;
    for (int i = 0; i < 8 && n > 0; ++i, ++p, --n) v |= static_cast<uint64_t>(*p) << (8 * i);
    return v;
}

void one_record(const uint8_t* p, size_t n) {
    // 0xFF: every kind, those past the byte's eight bits too.
    const uint32_t kinds = n > 0 && p[0] != 0xFF ? p[0] & kDetailAll : kDetailAll;
    if (n > 0) { ++p; --n; }
    // A name to filter by: a few bytes of the input, or none.
    const size_t name_len = n > 0 ? p[0] % 8 : 0;
    if (n > 0) { ++p; --n; }
    std::string name(reinterpret_cast<const char*>(p), name_len < n ? name_len : n);
    p += name.size();
    n -= name.size();

    std::vector<uint8_t> rec(kDetailRecordSize, 0);
    std::memcpy(rec.data(), p, n < rec.size() ? n : rec.size());
    fix_crc(rec.data());
    DetailTick t;
    (void)detail_record_head(rec.data(), rec.size(), nullptr, nullptr, nullptr);
    if (detail_decode(rec.data(), rec.size(), &t, kinds, name) != 0) return;

    // What decoded, encoded again: whole records that decode to the same
    // rows (a string cut at its field's size reads back as cut).
    std::vector<uint8_t> again;
    size_t records = 0;
    assert(detail_encode(t, &again, &records) == 0);
    assert(again.size() == records * kDetailRecordSize);
    assert((records == 0) == t.empty());
    DetailTick back;
    for (size_t i = 0; i < records; ++i) {
        DetailTick part;
        assert(detail_decode(again.data() + i * kDetailRecordSize, kDetailRecordSize, &part) == 0);
        assert(part.timestamp_nanos == t.timestamp_nanos && part.level == t.level &&
               part.folded == t.folded);
        back.cores.insert(back.cores.end(), part.cores.begin(), part.cores.end());
        back.disks.insert(back.disks.end(), part.disks.begin(), part.disks.end());
        back.ifaces.insert(back.ifaces.end(), part.ifaces.begin(), part.ifaces.end());
        back.mounts.insert(back.mounts.end(), part.mounts.begin(), part.mounts.end());
        back.procs.insert(back.procs.end(), part.procs.begin(), part.procs.end());
        back.pools.insert(back.pools.end(), part.pools.begin(), part.pools.end());
        back.jails.insert(back.jails.end(), part.jails.begin(), part.jails.end());
        back.datasets.insert(back.datasets.end(), part.datasets.begin(), part.datasets.end());
        back.gpus.insert(back.gpus.end(), part.gpus.begin(), part.gpus.end());
        back.zpools.insert(back.zpools.end(), part.zpools.begin(), part.zpools.end());
        back.vdevs.insert(back.vdevs.end(), part.vdevs.begin(), part.vdevs.end());
        back.spaces.insert(back.spaces.end(), part.spaces.begin(), part.spaces.end());
    }
    assert(back.rows() == t.rows());
    for (size_t i = 0; i < t.disks.size(); ++i) {
        assert(std::strcmp(back.disks[i].name, t.disks[i].name) == 0);
        assert(back.disks[i].read_bytes_per_sec == t.disks[i].read_bytes_per_sec);
    }
    for (size_t i = 0; i < t.mounts.size(); ++i) {
        assert(std::strcmp(back.mounts[i].mount, t.mounts[i].mount) == 0);
        assert(back.mounts[i].used_bytes == t.mounts[i].used_bytes);
    }
    for (size_t i = 0; i < t.pools.size(); ++i) {
        assert(std::strcmp(back.pools[i].name, t.pools[i].name) == 0);
        assert(std::strcmp(back.pools[i].state, t.pools[i].state) == 0);
    }
    for (size_t i = 0; i < t.jails.size(); ++i) {
        assert(back.jails[i].jid == t.jails[i].jid && back.jails[i].vnet == t.jails[i].vnet);
        assert(std::strcmp(back.jails[i].name, t.jails[i].name) == 0);
        assert(std::strcmp(back.jails[i].hostname, t.jails[i].hostname) == 0);
        assert(std::strcmp(back.jails[i].path, t.jails[i].path) == 0);
        assert(back.jails[i].processes == t.jails[i].processes);
        assert(back.jails[i].rss_bytes == t.jails[i].rss_bytes);
        assert(back.jails[i].has_racct == t.jails[i].has_racct);
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
            assert(back.jails[i].racct[r] == t.jails[i].racct[r]);
            assert(back.jails[i].racct_limit[r] == t.jails[i].racct_limit[r]);
        }
        assert(back.jails[i].has_net == t.jails[i].has_net);
        assert(back.jails[i].rx_bytes_per_sec == t.jails[i].rx_bytes_per_sec);
        assert(back.jails[i].tx_bytes_per_sec == t.jails[i].tx_bytes_per_sec);
    }
    for (size_t i = 0; i < t.gpus.size(); ++i) {
        assert(back.gpus[i].index == t.gpus[i].index && back.gpus[i].found == t.gpus[i].found);
        assert(std::strcmp(back.gpus[i].name, t.gpus[i].name) == 0);
        assert(std::strcmp(back.gpus[i].uuid, t.gpus[i].uuid) == 0);
        assert(back.gpus[i].memory_total == t.gpus[i].memory_total);
        assert(back.gpus[i].memory_used == t.gpus[i].memory_used);
    }
    for (size_t i = 0; i < t.zpools.size(); ++i) {
        const budyk_zpool_c &x = back.zpools[i], &y = t.zpools[i];
        assert(std::strcmp(x.name, y.name) == 0 && std::strcmp(x.state, y.state) == 0);
        assert(x.found == y.found && x.disks == y.disks && x.disks_unhealthy == y.disks_unhealthy);
        assert(x.size == y.size && x.allocated == y.allocated && x.free == y.free && x.errors == y.errors);
        assert(x.read_bytes_per_sec == y.read_bytes_per_sec && x.write_bytes_per_sec == y.write_bytes_per_sec);
    }
    for (size_t i = 0; i < t.vdevs.size(); ++i) {
        const budyk_vdev_c &x = back.vdevs[i], &y = t.vdevs[i];
        assert(std::strcmp(x.name, y.name) == 0 && std::strcmp(x.state, y.state) == 0);
        assert(x.depth == y.depth && x.leaf == y.leaf && x.size == y.size && x.allocated == y.allocated);
        assert(x.read_bytes_per_sec == y.read_bytes_per_sec && x.write_bytes_per_sec == y.write_bytes_per_sec);
        assert(x.read_errors == y.read_errors && x.write_errors == y.write_errors);
        assert(x.checksum_errors == y.checksum_errors);
    }
    for (size_t i = 0; i < t.spaces.size(); ++i) {
        const budyk_dataset_space_c &x = back.spaces[i], &y = t.spaces[i];
        assert(std::strcmp(x.name, y.name) == 0 && x.volume == y.volume);
        assert(x.used == y.used && x.available == y.available && x.referenced == y.referenced);
        assert(x.used_by_snapshots == y.used_by_snapshots && x.quota == y.quota);
    }
    for (size_t i = 0; i < t.datasets.size(); ++i) {
        assert(std::strcmp(back.datasets[i].name, t.datasets[i].name) == 0);
        assert(back.datasets[i].read_bytes_per_sec == t.datasets[i].read_bytes_per_sec);
        assert(back.datasets[i].write_bytes_per_sec == t.datasets[i].write_bytes_per_sec);
    }
}

void ring(const uint8_t* p, size_t n) {
    static const std::string dir = budyk_fuzz::tmpdir("detail");
    const std::string path = dir + "/" + DetailStore::kL2Ring;
    ::unlink(path.c_str());
    const uint64_t cap = DetailStore::capacity_for_mb(1);
    const uint8_t  tier = n > 0 && (p[0] & 1) != 0 ? (kDetailRingTier | 3) : (kDetailRingTier | 2);
    if (n > 0) { ++p; --n; }
    const uint64_t widx = take_u64(p, n) % (3 * cap);
    const uint64_t back = take_u64(p, n) % (cap + 2);

    uint8_t h[64] = {0};
    std::memcpy(h, "BDYKRB\0\x01", 8);
    le_put_u32(h + 8, 1);
    h[12] = tier;
    le_put_u32(h + 16, kDetailRecordSize);
    le_put_u64(h + 20, cap);
    le_put_u64(h + 28, widx);
    le_put_u64(h + 36, back);
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    assert(fd >= 0);
    assert(::pwrite(fd, h, sizeof h, 0) == static_cast<ssize_t>(sizeof h));
    assert(::ftruncate(fd, static_cast<off_t>(64 + cap * kDetailRecordSize)) == 0);
    // The records around the write index: the newest indexed ones and
    // those a crash left past it, each a slot and a part of the input.
    std::vector<uint8_t> rec(kDetailRecordSize);
    uint64_t slot = (widx + cap - 4) % cap;
    while (n > 0) {
        const size_t len = n > 0 ? 1 + p[0] % 255 : 0;
        ++p; --n;
        const size_t take = len < n ? len : n;
        std::fill(rec.begin(), rec.end(), 0);
        // The header from the input; the rows' bytes as they came.
        std::memcpy(rec.data(), p, take < kRecordHeaderSize ? take : kRecordHeaderSize);
        rec[kRecordHeaderSize] = kDetailPayloadVersion;
        if (take > kRecordHeaderSize) {
            std::memcpy(rec.data() + kRecordHeaderSize + 1, p + kRecordHeaderSize, take - kRecordHeaderSize);
        }
        p += take;
        n -= take;
        fix_crc(rec.data());
        assert(::pwrite(fd, rec.data(), rec.size(), static_cast<off_t>(64 + slot * kDetailRecordSize)) ==
               static_cast<ssize_t>(rec.size()));
        slot = (slot + 1) % cap;
    }
    ::close(fd);

    const uint64_t now = 2000000000ULL * 1000000000ULL;
    RingCheck c;
    assert(check_ring(path.c_str(), false, now, &c) == 0);

    // suggest-rules: the ring read only, each disk's busy stretches, a
    // rule for each; the file must load as budyk serve loads it.
    {
        DetailStore ro;
        (void)ro.open_read_only(dir.c_str(), 1, 0);
        ro.set_fold_windows(30ULL * 1000000000ULL, 300ULL * 1000000000ULL);
        std::vector<DetailTick> got;
        (void)ro.query_all(0, 0, SIZE_MAX, kDetailDisks, "", &got);
        ro.close();
        const std::vector<DiskBusy> disks =
            compute_disk_busy(got, kDiskBusyThreshold, 30ULL * 1000000000ULL, 300ULL * 1000000000ULL);
        if (!disks.empty()) {
            const std::string doc = suggest_rules_for_disks(disks, got.size(), 30.0);
            std::string why;
            if (check_suggested_rules(doc, &why) < 0) {
                std::fprintf(stderr, "%s\n%s\n", why.c_str(), doc.c_str());
                assert(false && "the per-disk rules do not load");
            }
        }
    }

    DetailStore ds;
    if (ds.init(dir.c_str(), 1, 0) != 0) return;
    ds.set_fold_windows(30ULL * 1000000000ULL, 300ULL * 1000000000ULL);
    std::vector<DetailTick> out;
    (void)ds.query(Level::L2, 0, 0, 50, kDetailAll, "", &out);
    (void)ds.query(Level::L2, 1000, now, 3, kDetailDisks | kDetailMounts, "sda", &out);
    (void)ds.query_all(0, 0, 7, kDetailAll, "", &out);
    DetailTick t;
    t.timestamp_nanos = now;
    t.level = Level::L2;
    budyk_core_c core{};
    core.id = 1;
    t.cores.push_back(core);
    (void)ds.store(t);
    out.clear();
    (void)ds.query(Level::L2, now, 0, 1, kDetailAll, "", &out);
    ds.close();
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1) return 0;
    if ((data[0] & 1) == 0) one_record(data + 1, size - 1);
    else                    ring(data + 1, size - 1);
    return 0;
}
