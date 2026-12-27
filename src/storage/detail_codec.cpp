// SPDX-License-Identifier: BSD-3-Clause
#include "storage/detail_codec.h"

#include "core/endian.h"
#include "core/metric_set.h"
#include "storage/codec.h"

#include <cstring>

namespace budyk {

namespace {

constexpr size_t kPayloadHead = 3;   // version u8, rows u16
constexpr size_t kRowHead     = 3;   // kind u8, body length u16

uint32_t kind_bit(uint8_t kind) {
    switch (static_cast<DetailKind>(kind)) {
        case DetailKind::Core:      return kDetailCores;
        case DetailKind::Disk:      return kDetailDisks;
        case DetailKind::Interface: return kDetailInterfaces;
        case DetailKind::Mount:     return kDetailMounts;
        case DetailKind::Process:   return kDetailProcesses;
        case DetailKind::Pool:      return kDetailPools;
        case DetailKind::Jail:      return kDetailJails;
        case DetailKind::Dataset:   return kDetailDatasets;
        case DetailKind::Gpu:       return kDetailGpus;
        case DetailKind::Zpool:     return kDetailZpools;
        case DetailKind::Vdev:      return kDetailVdevs;
        case DetailKind::Space:     return kDetailSpaces;
    }
    return 0;
}

// A row's body, built before it is placed.
struct Body {
    uint8_t b[1024];   // a row is at most some 990 bytes (kMaxJailBody)
    size_t  n = 0;
    void u8(uint8_t v)   { b[n++] = v; }
    void u16(uint16_t v) { b[n++] = static_cast<uint8_t>(v & 0xFFu); b[n++] = static_cast<uint8_t>(v >> 8); }
    void u32(uint32_t v) { le_put_u32(b + n, v); n += 4; }
    void u64(uint64_t v) { le_put_u64(b + n, v); n += 8; }
    void f32(double v) {
        const float f = static_cast<float>(v);
        uint32_t u = 0;
        std::memcpy(&u, &f, 4);
        u32(u);
    }
    // At most cap - 1 bytes (the C field's NUL), at most 255.
    void str(const char* s, size_t cap) {
        size_t len = 0;
        while (len + 1 < cap && len < 255 && s[len] != '\0') ++len;
        u8(static_cast<uint8_t>(len));
        std::memcpy(b + n, s, len);
        n += len;
    }
};

// Reads a body; a field past its end clears ok and reads as 0.
struct In {
    const uint8_t* p;
    size_t         n;
    bool           ok = true;
    bool need(size_t k) {
        if (!ok || n < k) { ok = false; return false; }
        return true;
    }
    uint8_t u8() {
        if (!need(1)) return 0;
        const uint8_t v = *p;
        p += 1; n -= 1;
        return v;
    }
    uint32_t u32() {
        if (!need(4)) return 0;
        const uint32_t v = le_get_u32(p);
        p += 4; n -= 4;
        return v;
    }
    uint64_t u64() {
        if (!need(8)) return 0;
        const uint64_t v = le_get_u64(p);
        p += 8; n -= 8;
        return v;
    }
    double f32() {
        const uint32_t u = u32();
        float f = 0;
        std::memcpy(&f, &u, 4);
        return static_cast<double>(f);
    }
    // Into a C field of `cap` bytes, cut to fit and NUL-terminated.
    void str(char* dst, size_t cap) {
        const size_t len = u8();
        if (!need(len)) { dst[0] = '\0'; return; }
        const size_t keep = len < cap ? len : cap - 1;
        std::memcpy(dst, p, keep);
        dst[keep] = '\0';
        p += len; n -= len;
    }
};

void body_of(const budyk_core_c& c, Body* b) {
    b->u32(c.id);
    b->f32(c.total_percent);  b->f32(c.user_percent);   b->f32(c.system_percent);
    b->f32(c.iowait_percent); b->f32(c.irq_percent);    b->f32(c.steal_percent);
    b->f32(c.idle_percent);
}
void body_of(const budyk_disk_dev_c& d, Body* b) {
    b->str(d.name, sizeof(d.name));
    b->u64(d.read_bytes_per_sec); b->u64(d.write_bytes_per_sec);
    b->f32(d.reads_per_sec);      b->f32(d.writes_per_sec);      b->f32(d.busy_percent);
}
void body_of(const budyk_iface_c& x, Body* b) {
    b->str(x.name, sizeof(x.name));
    b->u64(x.rx_bytes_per_sec);   b->u64(x.tx_bytes_per_sec);
    b->f32(x.rx_packets_per_sec); b->f32(x.tx_packets_per_sec);
    b->f32(x.rx_errors_per_sec);  b->f32(x.tx_errors_per_sec);  b->f32(x.rx_drops_per_sec);
    b->u8(x.up != 0 ? 1 : 0);
}
void body_of(const budyk_mount_c& m, Body* b) {
    b->str(m.mount, sizeof(m.mount));
    b->str(m.type, sizeof(m.type));
    b->str(m.device, sizeof(m.device));
    b->u64(m.total_bytes); b->u64(m.used_bytes); b->u64(m.avail_bytes);
    b->f32(m.used_percent);
    b->u64(m.inodes_total); b->u64(m.inodes_used);
    b->f32(m.inodes_used_percent);
}
void body_of(const budyk_process_c& p, Body* b) {
    b->u32(static_cast<uint32_t>(p.pid));
    b->str(p.name, sizeof(p.name));
    b->u8(static_cast<uint8_t>(p.state));
    b->u32(p.threads);
    b->f32(p.cpu_percent);
    b->u64(p.rss_bytes);
}
void body_of(const budyk_pool_c& p, Body* b) {
    b->str(p.name, sizeof(p.name));
    b->str(p.state, sizeof(p.state));
}
void body_of(const budyk_jail_c& j, Body* b) {
    b->u32(j.jid);
    b->str(j.name, sizeof(j.name));
    b->str(j.hostname, sizeof(j.hostname));
    b->str(j.path, sizeof(j.path));
    b->u8(j.vnet != 0 ? 1 : 0);
    b->u32(j.processes);
    b->f32(j.cpu_percent);
    b->u64(j.rss_bytes);
    // Appended since: its RACCT, a flag and, when set, the usage and the
    // limits of each resource.
    b->u8(j.has_racct != 0 ? 1 : 0);
    if (j.has_racct != 0) {
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) b->u64(j.racct[r]);
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) b->u64(j.racct_limit[r]);
    }
    // And since that, its traffic: a flag and, when set, the rates.
    b->u8(j.has_net != 0 ? 1 : 0);
    if (j.has_net != 0) {
        b->u64(j.rx_bytes_per_sec);   b->u64(j.tx_bytes_per_sec);
        b->f32(j.rx_packets_per_sec); b->f32(j.tx_packets_per_sec);
    }
}
// The largest row, a jail's with its RACCT, its traffic and a name,
// hostname and path of 255 bytes each, fits in a record: a row is never
// split.
constexpr size_t kMaxJailBody = 4 + 3 * 256 + 1 + 4 + 4 + 8 + 1 + 2 * 8 * BUDYK_RACCT_COUNT +
                                1 + 2 * 8 + 2 * 4;
static_assert(kRecordHeaderSize + kPayloadHead + kRowHead + kMaxJailBody <= kDetailRecordSize,
              "a jail's row does not fit in a detail record");
static_assert(kMaxJailBody <= sizeof(Body::b), "a jail's row does not fit in a Body");
void body_of(const budyk_dataset_c& x, Body* b) {
    b->str(x.name, sizeof(x.name));
    b->u64(x.read_bytes_per_sec); b->u64(x.write_bytes_per_sec);
    b->f32(x.reads_per_sec);      b->f32(x.writes_per_sec);
}
void body_of(const budyk_gpu_c& x, Body* b) {
    b->u32(x.index);
    b->str(x.name, sizeof(x.name));
    b->str(x.uuid, sizeof(x.uuid));
    b->u8(static_cast<uint8_t>(x.found & BUDYK_GPU_ALL));
    b->f32(x.util_percent);      b->f32(x.celsius);    b->f32(x.power_watts);
    b->f32(x.power_limit_watts); b->f32(x.fan_percent);
    b->u64(x.memory_total);      b->u64(x.memory_used);
}
void body_of(const budyk_zpool_c& x, Body* b) {
    b->str(x.name, sizeof(x.name));
    b->str(x.state, sizeof(x.state));
    b->u8(static_cast<uint8_t>(x.found & BUDYK_ZPOOL_ALL));
    b->u32(x.disks);              b->u32(x.disks_unhealthy);
    b->u64(x.size);               b->u64(x.allocated); b->u64(x.free);
    b->f32(x.fragmentation_percent);
    b->u64(x.read_bytes_per_sec); b->u64(x.write_bytes_per_sec);
    b->f32(x.reads_per_sec);      b->f32(x.writes_per_sec);
    b->u64(x.errors);
}
void body_of(const budyk_vdev_c& x, Body* b) {
    b->str(x.name, sizeof(x.name));
    b->str(x.state, sizeof(x.state));
    b->u8(static_cast<uint8_t>(x.depth < 255 ? x.depth : 255));
    b->u8(x.leaf != 0 ? 1 : 0);
    b->u64(x.size);               b->u64(x.allocated);
    b->u64(x.read_bytes_per_sec); b->u64(x.write_bytes_per_sec);
    b->f32(x.reads_per_sec);      b->f32(x.writes_per_sec);
    b->u64(x.read_errors);        b->u64(x.write_errors); b->u64(x.checksum_errors);
}
void body_of(const budyk_dataset_space_c& x, Body* b) {
    b->str(x.name, sizeof(x.name));
    b->u8(x.volume != 0 ? 1 : 0);
    b->u64(x.used);       b->u64(x.available);
    b->u64(x.referenced); b->u64(x.used_by_snapshots); b->u64(x.quota);
}

// Records of one tick, built one after another in *out.
class Packer {
public:
    Packer(const DetailTick& t, std::vector<uint8_t>* out) : t_(t), out_(out) {}

    template <typename T>
    void add(DetailKind kind, const std::vector<T>& rows) {
        for (const T& r : rows) {
            Body b;
            body_of(r, &b);
            const size_t need = kRowHead + b.n;
            if (open_ && at_ + need > kDetailRecordSize) finish();
            if (!open_) start();
            uint8_t* p = out_->data() + base_ + at_;
            p[0] = static_cast<uint8_t>(kind);
            p[1] = static_cast<uint8_t>(b.n & 0xFFu);
            p[2] = static_cast<uint8_t>(b.n >> 8);
            std::memcpy(p + kRowHead, b.b, b.n);
            at_ += need;
            ++rows_;
        }
    }
    size_t finish_all() {
        if (open_) finish();
        return records_;
    }

private:
    void start() {
        base_ = out_->size();
        out_->resize(base_ + kDetailRecordSize, 0);
        at_   = kRecordHeaderSize + kPayloadHead;
        rows_ = 0;
        open_ = true;
    }
    void finish() {
        uint8_t* r = out_->data() + base_;
        le_put_u64(r, t_.timestamp_nanos);
        r[8] = static_cast<uint8_t>(t_.level);
        r[9] = t_.folded ? kRecordFolded : 0;
        r[kRecordHeaderSize]     = kDetailPayloadVersion;
        r[kRecordHeaderSize + 1] = static_cast<uint8_t>(rows_ & 0xFFu);
        r[kRecordHeaderSize + 2] = static_cast<uint8_t>(rows_ >> 8);
        uint32_t c = crc32c(r, 10);
        c          = crc32c(r + kRecordHeaderSize, kDetailRecordSize - kRecordHeaderSize, c);
        le_put_u32(r + 10, c);
        open_ = false;
        ++records_;
    }

    const DetailTick&     t_;
    std::vector<uint8_t>* out_;
    size_t   base_    = 0;
    size_t   at_      = 0;
    uint16_t rows_    = 0;
    bool     open_    = false;
    size_t   records_ = 0;
};

} // namespace

bool DetailTick::empty() const { return rows() == 0; }

size_t DetailTick::rows() const {
    return cores.size() + disks.size() + ifaces.size() + mounts.size() + procs.size() +
           pools.size() + jails.size() + datasets.size() + gpus.size() + zpools.size() +
           vdevs.size() + spaces.size();
}

void detail_tick_from(const budyk_detail_c& d, uint32_t kinds, DetailTick* out) {
    const uint32_t have = d.collected & kinds;
    auto take = [](auto* dst, const auto* src, uint32_t n, uint32_t cap) {
        dst->assign(src, src + (n < cap ? n : cap));
    };
    out->cores.clear(); out->disks.clear(); out->ifaces.clear();
    out->mounts.clear(); out->procs.clear(); out->pools.clear(); out->jails.clear();
    out->datasets.clear(); out->gpus.clear(); out->zpools.clear(); out->vdevs.clear();
    out->spaces.clear();
    if ((have & kDetailCores) != 0)      take(&out->cores,  d.cores,  d.ncores,  BUDYK_MAX_CORES);
    if ((have & kDetailDisks) != 0)      take(&out->disks,  d.disks,  d.ndisks,  BUDYK_MAX_ENTITIES);
    if ((have & kDetailInterfaces) != 0) take(&out->ifaces, d.ifaces, d.nifaces, BUDYK_MAX_ENTITIES);
    if ((have & kDetailMounts) != 0)     take(&out->mounts, d.mounts, d.nmounts, BUDYK_MAX_ENTITIES);
    if ((have & kDetailProcesses) != 0) {
        take(&out->procs, d.procs, d.nprocs, 2 * BUDYK_TOP_EACH);
    }
    if ((have & kDetailPools) != 0)      take(&out->pools,  d.pools,  d.npools,  BUDYK_MAX_ENTITIES);
    if ((have & kDetailJails) != 0)      take(&out->jails,  d.jails,  d.njails,  BUDYK_MAX_ENTITIES);
    if ((have & kDetailDatasets) != 0) {
        take(&out->datasets, d.datasets, d.ndatasets, BUDYK_MAX_ENTITIES);
    }
    if ((have & kDetailGpus) != 0)       take(&out->gpus,   d.gpus,   d.ngpus,   BUDYK_MAX_GPUS);
    if ((have & kDetailZpools) != 0)     take(&out->zpools, d.zpools, d.nzpools, BUDYK_MAX_ENTITIES);
    if ((have & kDetailVdevs) != 0)      take(&out->vdevs,  d.vdevs,  d.nvdevs,  BUDYK_MAX_ENTITIES);
    if ((have & kDetailSpaces) != 0)     take(&out->spaces, d.spaces, d.nspaces, BUDYK_MAX_ENTITIES);
}

int detail_encode(const DetailTick& t, std::vector<uint8_t>* out, size_t* records) {
    if (out == nullptr || records == nullptr) return -1;
    Packer pk(t, out);
    pk.add(DetailKind::Core,      t.cores);
    pk.add(DetailKind::Disk,      t.disks);
    pk.add(DetailKind::Interface, t.ifaces);
    pk.add(DetailKind::Mount,     t.mounts);
    pk.add(DetailKind::Process,   t.procs);
    pk.add(DetailKind::Pool,      t.pools);
    pk.add(DetailKind::Jail,      t.jails);
    pk.add(DetailKind::Dataset,   t.datasets);
    pk.add(DetailKind::Gpu,       t.gpus);
    pk.add(DetailKind::Zpool,     t.zpools);
    pk.add(DetailKind::Vdev,      t.vdevs);
    pk.add(DetailKind::Space,     t.spaces);
    *records = pk.finish_all();
    return 0;
}

int detail_record_head(const void* buf, size_t len, uint64_t* ts, uint8_t* level, bool* folded) {
    if (buf == nullptr) return -1;
    if (len < kRecordHeaderSize + kPayloadHead) return -2;
    const auto* r = static_cast<const uint8_t*>(buf);
    uint32_t c = crc32c(r, 10);
    c          = crc32c(r + kRecordHeaderSize, len - kRecordHeaderSize, c);
    if (c != le_get_u32(r + 10)) return -3;
    if (r[8] < 1 || r[8] > kMaxLevelId) return -4;
    const size_t rows = static_cast<size_t>(r[kRecordHeaderSize + 1]) |
                        static_cast<size_t>(r[kRecordHeaderSize + 2]) << 8;
    if (r[kRecordHeaderSize] != kDetailPayloadVersion ||
        rows * kRowHead > len - kRecordHeaderSize - kPayloadHead) {
        return -5;
    }
    if (ts != nullptr)     *ts     = le_get_u64(r);
    if (level != nullptr)  *level  = r[8];
    if (folded != nullptr) *folded = (r[9] & kRecordFolded) != 0;
    return 0;
}

int detail_decode(const void* buf, size_t len, DetailTick* out, uint32_t kinds,
                  const std::string& name) {
    if (out == nullptr) return -1;
    uint8_t level = 0;
    const int rc = detail_record_head(buf, len, &out->timestamp_nanos, &level, &out->folded);
    if (rc != 0) return rc;
    out->level = static_cast<Level>(level);

    const auto* r    = static_cast<const uint8_t*>(buf);
    const size_t rows = static_cast<size_t>(r[kRecordHeaderSize + 1]) |
                        static_cast<size_t>(r[kRecordHeaderSize + 2]) << 8;
    const uint8_t* p   = r + kRecordHeaderSize + kPayloadHead;
    const uint8_t* end = r + len;
    for (size_t i = 0; i < rows; ++i) {
        if (end - p < static_cast<std::ptrdiff_t>(kRowHead)) return -6;
        const uint8_t kind = p[0];
        const size_t  blen = static_cast<size_t>(p[1]) | static_cast<size_t>(p[2]) << 8;
        p += kRowHead;
        if (static_cast<size_t>(end - p) < blen) return -6;
        In in{p, blen};
        p += blen;
        if ((kind_bit(kind) & kinds) == 0) continue;   // not asked for, or a kind of a later version
        switch (static_cast<DetailKind>(kind)) {
            case DetailKind::Core: {
                budyk_core_c c{};
                c.id = in.u32();
                c.total_percent  = in.f32(); c.user_percent  = in.f32(); c.system_percent = in.f32();
                c.iowait_percent = in.f32(); c.irq_percent   = in.f32(); c.steal_percent  = in.f32();
                c.idle_percent   = in.f32();
                if (!in.ok) return -6;
                if (name.empty() || name == std::to_string(c.id)) out->cores.push_back(c);
                break;
            }
            case DetailKind::Disk: {
                budyk_disk_dev_c x{};
                in.str(x.name, sizeof(x.name));
                x.read_bytes_per_sec = in.u64(); x.write_bytes_per_sec = in.u64();
                x.reads_per_sec = in.f32(); x.writes_per_sec = in.f32(); x.busy_percent = in.f32();
                if (!in.ok) return -6;
                if (name.empty() || name == x.name) out->disks.push_back(x);
                break;
            }
            case DetailKind::Interface: {
                budyk_iface_c x{};
                in.str(x.name, sizeof(x.name));
                x.rx_bytes_per_sec = in.u64(); x.tx_bytes_per_sec = in.u64();
                x.rx_packets_per_sec = in.f32(); x.tx_packets_per_sec = in.f32();
                x.rx_errors_per_sec  = in.f32(); x.tx_errors_per_sec  = in.f32();
                x.rx_drops_per_sec   = in.f32();
                x.up = in.u8();
                if (!in.ok) return -6;
                if (name.empty() || name == x.name) out->ifaces.push_back(x);
                break;
            }
            case DetailKind::Mount: {
                budyk_mount_c m{};
                in.str(m.mount, sizeof(m.mount));
                in.str(m.type, sizeof(m.type));
                in.str(m.device, sizeof(m.device));
                m.total_bytes = in.u64(); m.used_bytes = in.u64(); m.avail_bytes = in.u64();
                m.used_percent = in.f32();
                m.inodes_total = in.u64(); m.inodes_used = in.u64();
                m.inodes_used_percent = in.f32();
                if (!in.ok) return -6;
                if (name.empty() || name == m.mount) out->mounts.push_back(m);
                break;
            }
            case DetailKind::Process: {
                budyk_process_c x{};
                x.pid = static_cast<int32_t>(in.u32());
                in.str(x.name, sizeof(x.name));
                x.state   = static_cast<char>(in.u8());
                x.threads = in.u32();
                x.cpu_percent = in.f32();
                x.rss_bytes   = in.u64();
                if (!in.ok) return -6;
                if (name.empty() || name == x.name) out->procs.push_back(x);
                break;
            }
            case DetailKind::Pool: {
                budyk_pool_c x{};
                in.str(x.name, sizeof(x.name));
                in.str(x.state, sizeof(x.state));
                if (!in.ok) return -6;
                if (name.empty() || name == x.name) out->pools.push_back(x);
                break;
            }
            case DetailKind::Jail: {
                budyk_jail_c x{};
                x.jid = in.u32();
                in.str(x.name, sizeof(x.name));
                in.str(x.hostname, sizeof(x.hostname));
                in.str(x.path, sizeof(x.path));
                x.vnet        = in.u8() != 0 ? 1 : 0;   // a flag, whatever the byte
                x.processes   = in.u32();
                x.cpu_percent = in.f32();
                x.rss_bytes   = in.u64();
                // A row of before RACCT ends here: none.
                x.has_racct   = in.ok && in.n > 0 && in.u8() != 0 ? 1 : 0;
                for (int k = 0; k < BUDYK_RACCT_COUNT; ++k) x.racct[k] = x.has_racct != 0 ? in.u64() : 0;
                for (int k = 0; k < BUDYK_RACCT_COUNT; ++k) {
                    x.racct_limit[k] = x.has_racct != 0 ? in.u64() : BUDYK_RACCT_NO_LIMIT;
                }
                // One of before the traffic ends here.
                x.has_net = in.ok && in.n > 0 && in.u8() != 0 ? 1 : 0;
                if (x.has_net != 0) {
                    x.rx_bytes_per_sec   = in.u64();
                    x.tx_bytes_per_sec   = in.u64();
                    x.rx_packets_per_sec = in.f32();
                    x.tx_packets_per_sec = in.f32();
                }
                if (!in.ok) return -6;
                if (name.empty() || name == x.name) out->jails.push_back(x);
                break;
            }
            case DetailKind::Dataset: {
                budyk_dataset_c x{};
                in.str(x.name, sizeof(x.name));
                x.read_bytes_per_sec = in.u64(); x.write_bytes_per_sec = in.u64();
                x.reads_per_sec = in.f32(); x.writes_per_sec = in.f32();
                if (!in.ok) return -6;
                if (name.empty() || name == x.name) out->datasets.push_back(x);
                break;
            }
            case DetailKind::Gpu: {
                budyk_gpu_c x{};
                x.index = in.u32();
                in.str(x.name, sizeof(x.name));
                in.str(x.uuid, sizeof(x.uuid));
                x.found = in.u8() & BUDYK_GPU_ALL;
                x.util_percent      = in.f32(); x.celsius     = in.f32(); x.power_watts = in.f32();
                x.power_limit_watts = in.f32(); x.fan_percent = in.f32();
                x.memory_total      = in.u64(); x.memory_used = in.u64();
                if (!in.ok) return -6;
                if (name.empty() || name == std::to_string(x.index)) out->gpus.push_back(x);
                break;
            }
            case DetailKind::Zpool: {
                budyk_zpool_c x{};
                in.str(x.name, sizeof(x.name));
                in.str(x.state, sizeof(x.state));
                x.found = in.u8() & BUDYK_ZPOOL_ALL;
                x.disks = in.u32(); x.disks_unhealthy = in.u32();
                x.size  = in.u64(); x.allocated = in.u64(); x.free = in.u64();
                x.fragmentation_percent = in.f32();
                x.read_bytes_per_sec    = in.u64(); x.write_bytes_per_sec = in.u64();
                x.reads_per_sec         = in.f32(); x.writes_per_sec      = in.f32();
                x.errors                = in.u64();
                if (!in.ok) return -6;
                if (name.empty() || name == x.name) out->zpools.push_back(x);
                break;
            }
            case DetailKind::Vdev: {
                budyk_vdev_c x{};
                in.str(x.name, sizeof(x.name));
                in.str(x.state, sizeof(x.state));
                x.depth = in.u8();
                x.leaf  = in.u8() != 0 ? 1 : 0;
                x.size  = in.u64(); x.allocated = in.u64();
                x.read_bytes_per_sec = in.u64(); x.write_bytes_per_sec = in.u64();
                x.reads_per_sec      = in.f32(); x.writes_per_sec      = in.f32();
                x.read_errors = in.u64(); x.write_errors = in.u64(); x.checksum_errors = in.u64();
                if (!in.ok) return -6;
                if (name.empty() || name == x.name) out->vdevs.push_back(x);
                break;
            }
            case DetailKind::Space: {
                budyk_dataset_space_c x{};
                in.str(x.name, sizeof(x.name));
                x.volume     = in.u8() != 0 ? 1 : 0;
                x.used       = in.u64(); x.available         = in.u64();
                x.referenced = in.u64(); x.used_by_snapshots = in.u64(); x.quota = in.u64();
                if (!in.ok) return -6;
                if (name.empty() || name == x.name) out->spaces.push_back(x);
                break;
            }
        }
    }
    return 0;
}

} // namespace budyk
