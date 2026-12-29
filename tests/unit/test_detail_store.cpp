// SPDX-License-Identifier: BSD-3-Clause
// The per-entity history: the detail rings' record codec, the folds of
// finer ticks' lists, DetailStore's writes, queries and recovery, and
// fsck's check of a detail ring.

#include "core/endian.h"
#include "core/metric_set.h"
#include "core/sample.h"
#include "core/sample_c.h"
#include "storage/codec.h"
#include "storage/detail_aggregator.h"
#include "storage/detail_codec.h"
#include "storage/detail_store.h"
#include "storage/ring_check.h"
#include "storage/ring_file.h"

#include <cassert>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>

using namespace budyk;

namespace {

constexpr uint64_t kSec = 1000000000ULL;

std::string mkdtmp() {
    char tmpl[] = "/tmp/budyk_detail_XXXXXX";
    const char* d = ::mkdtemp(tmpl);
    assert(d != nullptr);
    return d;
}

void rmrf(const std::string& d) {
    const std::string cmd = "rm -rf " + d;
    if (std::system(cmd.c_str()) != 0) std::fprintf(stderr, "rm -rf %s failed\n", d.c_str());
}

void set_write_idx(const std::string& path, uint64_t v) {
    const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    assert(fd >= 0);
    uint8_t b[8];
    le_put_u64(b, v);
    assert(::pwrite(fd, b, sizeof(b), 28) == static_cast<ssize_t>(sizeof(b)));
    ::close(fd);
}

// Rewrites a record's CRC after a test changed its bytes.
void recrc(uint8_t* r, size_t len) {
    uint32_t c = crc32c(r, 10);
    c = crc32c(r + kRecordHeaderSize, len - kRecordHeaderSize, c);
    le_put_u32(r + 10, c);
}

budyk_core_c core(uint32_t id, double total) {
    budyk_core_c c{};
    c.id = id;
    c.total_percent = total;
    c.user_percent = total / 2;
    c.system_percent = total / 4;
    c.iowait_percent = 1.5;
    c.irq_percent = 0.25;
    c.steal_percent = 0.125;
    c.idle_percent = 100 - total;
    return c;
}

budyk_disk_dev_c disk(const char* name, uint64_t rd, uint64_t wr, double busy) {
    budyk_disk_dev_c x{};
    std::snprintf(x.name, sizeof(x.name), "%s", name);
    x.read_bytes_per_sec = rd;
    x.write_bytes_per_sec = wr;
    x.reads_per_sec = 10.5;
    x.writes_per_sec = 20.25;
    x.busy_percent = busy;
    return x;
}

budyk_iface_c iface(const char* name, uint64_t rx, uint64_t tx, uint8_t up) {
    budyk_iface_c x{};
    std::snprintf(x.name, sizeof(x.name), "%s", name);
    x.rx_bytes_per_sec = rx;
    x.tx_bytes_per_sec = tx;
    x.rx_packets_per_sec = 100;
    x.tx_packets_per_sec = 50;
    x.rx_errors_per_sec = 0.5;
    x.tx_errors_per_sec = 0.25;
    x.rx_drops_per_sec = 1;
    x.up = up;
    return x;
}

budyk_mount_c mount(const char* point, uint64_t used, uint64_t avail, double pct) {
    budyk_mount_c m{};
    std::snprintf(m.mount, sizeof(m.mount), "%s", point);
    std::snprintf(m.type, sizeof(m.type), "ext4");
    std::snprintf(m.device, sizeof(m.device), "/dev/sda1");
    m.total_bytes = 1000000;
    m.used_bytes = used;
    m.avail_bytes = avail;
    m.used_percent = pct;
    m.inodes_total = 5000;
    m.inodes_used = 100;
    m.inodes_used_percent = 2;
    return m;
}

budyk_process_c proc(int32_t pid, const char* name, double cpu, uint64_t rss, char state = 'S') {
    budyk_process_c p{};
    p.pid = pid;
    std::snprintf(p.name, sizeof(p.name), "%s", name);
    p.state = state;
    p.threads = 3;
    p.cpu_percent = cpu;
    p.rss_bytes = rss;
    return p;
}

budyk_pool_c pool(const char* name, const char* state) {
    budyk_pool_c p{};
    std::snprintf(p.name, sizeof(p.name), "%s", name);
    std::snprintf(p.state, sizeof(p.state), "%s", state);
    return p;
}

budyk_jail_c jail(uint32_t jid, const char* name, uint32_t procs, double cpu, uint64_t rss) {
    budyk_jail_c j{};
    j.jid = jid;
    std::snprintf(j.name, sizeof(j.name), "%s", name);
    std::snprintf(j.hostname, sizeof(j.hostname), "%s.example", name);
    std::snprintf(j.path, sizeof(j.path), "/jails/%s", name);
    j.vnet = jid % 2 == 1 ? 1 : 0;
    j.processes = procs;
    j.cpu_percent = cpu;
    j.rss_bytes = rss;
    return j;
}

budyk_dataset_c dataset(const char* name, uint64_t rd, uint64_t wr, double rops, double wops) {
    budyk_dataset_c x{};
    std::snprintf(x.name, sizeof(x.name), "%s", name);
    x.read_bytes_per_sec = rd;
    x.write_bytes_per_sec = wr;
    x.reads_per_sec = rops;
    x.writes_per_sec = wops;
    return x;
}

DetailTick full_tick(uint64_t ts, Level level, double cpu = 30) {
    DetailTick t;
    t.timestamp_nanos = ts;
    t.level = level;
    t.cores  = {core(0, cpu), core(1, cpu + 10)};
    t.disks  = {disk("sda", 4096, 8192, 12.5), disk("nvme0n1", 1, 2, 3)};
    t.ifaces = {iface("eth0", 1000, 2000, 1), iface("wlan0", 3, 4, 0)};
    t.mounts = {mount("/", 400000, 600000, 40), mount("/home", 10, 20, 1)};
    t.procs  = {proc(1, "init", 0.5, 1 << 20), proc(42, "budyk", 2.5, 3 << 20, 'R')};
    return t;
}

bool feq(double a, double b) { return std::fabs(a - b) < 1e-3 * (1 + std::fabs(b)); }

std::vector<DetailTick> decode_all(const std::vector<uint8_t>& recs, size_t n,
                                   uint32_t kinds = kDetailAll, const std::string& name = "") {
    std::vector<DetailTick> out;
    for (size_t i = 0; i < n; ++i) {
        DetailTick t;
        assert(detail_decode(recs.data() + i * kDetailRecordSize, kDetailRecordSize, &t, kinds, name) == 0);
        out.push_back(t);
    }
    return out;
}

void test_codec_roundtrip() {
    DetailTick t = full_tick(123456789ULL, Level::L2);
    t.folded = true;
    std::vector<uint8_t> recs;
    size_t n = 0;
    assert(detail_encode(t, &recs, &n) == 0);
    assert(n == 1 && recs.size() == kDetailRecordSize);

    uint64_t ts = 0;
    uint8_t level = 0;
    bool folded = false;
    assert(detail_record_head(recs.data(), recs.size(), &ts, &level, &folded) == 0);
    assert(ts == 123456789ULL && level == static_cast<uint8_t>(Level::L2) && folded);

    DetailTick d;
    assert(detail_decode(recs.data(), recs.size(), &d) == 0);
    assert(d.timestamp_nanos == t.timestamp_nanos && d.level == Level::L2 && d.folded);
    assert(d.rows() == 10 && !d.empty());
    assert(d.cores[1].id == 1 && feq(d.cores[1].total_percent, 40) && feq(d.cores[1].steal_percent, 0.125));
    assert(feq(d.cores[0].idle_percent, 70) && feq(d.cores[0].iowait_percent, 1.5));
    assert(std::strcmp(d.disks[0].name, "sda") == 0 && d.disks[0].read_bytes_per_sec == 4096 &&
           d.disks[0].write_bytes_per_sec == 8192 && feq(d.disks[0].busy_percent, 12.5) &&
           feq(d.disks[0].writes_per_sec, 20.25));
    assert(std::strcmp(d.ifaces[1].name, "wlan0") == 0 && d.ifaces[1].up == 0 && d.ifaces[0].up == 1 &&
           d.ifaces[0].tx_bytes_per_sec == 2000 && feq(d.ifaces[0].rx_drops_per_sec, 1));
    assert(std::strcmp(d.mounts[0].mount, "/") == 0 && std::strcmp(d.mounts[0].type, "ext4") == 0 &&
           std::strcmp(d.mounts[0].device, "/dev/sda1") == 0 && d.mounts[0].avail_bytes == 600000 &&
           d.mounts[0].inodes_total == 5000 && feq(d.mounts[0].used_percent, 40));
    assert(d.procs[1].pid == 42 && std::strcmp(d.procs[1].name, "budyk") == 0 && d.procs[1].state == 'R' &&
           d.procs[1].threads == 3 && d.procs[1].rss_bytes == (3u << 20) && feq(d.procs[1].cpu_percent, 2.5));

    // An empty tick takes no record.
    DetailTick e;
    recs.clear();
    assert(detail_encode(e, &recs, &n) == 0 && n == 0 && recs.empty());
    assert(e.empty());
    assert(detail_encode(e, nullptr, &n) == -1 && detail_encode(e, &recs, nullptr) == -1);
}

void test_codec_packing_and_strings() {
    // Every core and every filesystem of a large host: many records, each
    // with the tick's timestamp, the rows in order, none split.
    DetailTick t;
    t.timestamp_nanos = 77;
    t.level = Level::L1;
    for (uint32_t i = 0; i < BUDYK_MAX_CORES; ++i) t.cores.push_back(core(i, i % 100));
    std::string longest(255, 'm');
    longest[0] = '/';
    for (int i = 0; i < BUDYK_MAX_ENTITIES; ++i) {
        budyk_mount_c m = mount("/x", static_cast<uint64_t>(i), 1, 1);
        std::snprintf(m.mount, sizeof(m.mount), "%s", longest.c_str());
        std::memset(m.device, 'd', sizeof(m.device) - 1);
        m.device[sizeof(m.device) - 1] = '\0';
        t.mounts.push_back(m);
    }
    std::vector<uint8_t> recs;
    size_t n = 0;
    assert(detail_encode(t, &recs, &n) == 0);
    assert(n > 100 && recs.size() == n * kDetailRecordSize);
    const auto parts = decode_all(recs, n);
    std::vector<budyk_core_c> cores;
    std::vector<budyk_mount_c> mounts;
    for (const auto& p : parts) {
        assert(p.timestamp_nanos == 77 && p.level == Level::L1 && !p.folded && !p.empty());
        cores.insert(cores.end(), p.cores.begin(), p.cores.end());
        mounts.insert(mounts.end(), p.mounts.begin(), p.mounts.end());
    }
    assert(cores.size() == BUDYK_MAX_CORES && mounts.size() == BUDYK_MAX_ENTITIES);
    for (uint32_t i = 0; i < BUDYK_MAX_CORES; ++i) assert(cores[i].id == i);
    for (int i = 0; i < BUDYK_MAX_ENTITIES; ++i) {
        assert(mounts[static_cast<size_t>(i)].used_bytes == static_cast<uint64_t>(i));
        assert(std::strlen(mounts[static_cast<size_t>(i)].mount) == 255);
        assert(std::strlen(mounts[static_cast<size_t>(i)].device) == 127);
    }

    // A C field with no NUL is cut at its size less one.
    DetailTick u;
    u.timestamp_nanos = 1;
    u.level = Level::L2;
    budyk_disk_dev_c x = disk("", 1, 1, 1);
    std::memset(x.name, 'n', sizeof(x.name));
    u.disks.push_back(x);
    recs.clear();
    assert(detail_encode(u, &recs, &n) == 0 && n == 1);
    DetailTick back;
    assert(detail_decode(recs.data(), recs.size(), &back) == 0);
    assert(std::strlen(back.disks[0].name) == sizeof(x.name) - 1);
}

void test_codec_filters() {
    const DetailTick t = full_tick(5, Level::L2);
    std::vector<uint8_t> recs;
    size_t n = 0;
    assert(detail_encode(t, &recs, &n) == 0 && n == 1);
    DetailTick d;
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailDisks) == 0);
    assert(d.disks.size() == 2 && d.cores.empty() && d.ifaces.empty() && d.mounts.empty() && d.procs.empty());
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailDisks | kDetailInterfaces, "sda") == 0);
    assert(d.rows() == 1 && std::strcmp(d.disks[0].name, "sda") == 0);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailAll, "1") == 0);       // a core by id
    assert(d.rows() == 1 && d.cores.size() == 1 && d.cores[0].id == 1);   // not pid 1: by name
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailMounts, "/home") == 0);
    assert(d.rows() == 1 && d.mounts[0].used_bytes == 10);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailProcesses, "budyk") == 0);
    assert(d.rows() == 1 && d.procs[0].pid == 42);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailAll, "none") == 0 && d.empty());
    assert(d.timestamp_nanos == 5);

    // detail_tick_from(): the lists this tick collected, of those asked.
    std::unique_ptr<budyk_detail_c> c(new budyk_detail_c());
    std::memset(c.get(), 0, sizeof(*c));
    c->ncores = 2;  c->cores[0] = core(0, 1); c->cores[1] = core(1, 2);
    c->ndisks = 1;  c->disks[0] = disk("sda", 1, 2, 3);
    c->nprocs = 1;  c->procs[0] = proc(7, "x", 1, 1);
    c->nmounts = 1; c->mounts[0] = mount("/", 1, 1, 1);
    c->collected = kDetailCores | kDetailDisks | kDetailMounts;   // the processes from an earlier tick
    DetailTick f;
    detail_tick_from(*c, kDetailAll, &f);
    assert(f.cores.size() == 2 && f.disks.size() == 1 && f.mounts.size() == 1 && f.procs.empty());
    detail_tick_from(*c, kDetailDisks, &f);
    assert(f.rows() == 1 && f.disks.size() == 1);
    c->collected = kDetailAll;
    c->nprocs = 999;   // never past the list's size
    detail_tick_from(*c, kDetailProcesses, &f);
    assert(f.procs.size() == 2 * BUDYK_TOP_EACH);
}

void test_codec_damage() {
    const DetailTick t = full_tick(9, Level::L1);
    std::vector<uint8_t> good;
    size_t n = 0;
    assert(detail_encode(t, &good, &n) == 0 && n == 1);
    DetailTick d;
    assert(detail_decode(nullptr, kDetailRecordSize, &d) == -1);
    assert(detail_decode(good.data(), good.size(), nullptr) == -1);
    assert(detail_record_head(nullptr, 1, nullptr, nullptr, nullptr) == -1);
    assert(detail_decode(good.data(), 16, &d) == -2);
    assert(detail_record_head(good.data(), good.size(), nullptr, nullptr, nullptr) == 0);

    std::vector<uint8_t> r = good;
    r[500] ^= 0x40;                                   // a bit flipped: the CRC
    assert(detail_decode(r.data(), r.size(), &d) == -3);

    r = good; r[8] = 0;   recrc(r.data(), r.size());  // no level
    assert(detail_decode(r.data(), r.size(), &d) == -4);
    r = good; r[8] = 200; recrc(r.data(), r.size());
    assert(detail_decode(r.data(), r.size(), &d) == -4);

    r = good; r[kRecordHeaderSize] = 2; recrc(r.data(), r.size());   // a later payload version
    assert(detail_decode(r.data(), r.size(), &d) == -5);
    r = good; r[kRecordHeaderSize + 1] = 0xFF; r[kRecordHeaderSize + 2] = 0xFF; recrc(r.data(), r.size());
    assert(detail_decode(r.data(), r.size(), &d) == -5);              // more rows than fit

    // One row more than the record holds: the zeros after the last row
    // read as a row of kind 0, length 0 (skipped), and so on to the end.
    const size_t rows = 10;
    r = good; r[kRecordHeaderSize + 1] = static_cast<uint8_t>(rows + 1); recrc(r.data(), r.size());
    d = DetailTick{};
    assert(detail_decode(r.data(), r.size(), &d) == 0 && d.rows() == rows);

    // The first row's body runs past the record's end.
    const size_t row0 = kRecordHeaderSize + 3;
    r = good; r[row0 + 1] = 0xFF; r[row0 + 2] = 0x0F; recrc(r.data(), r.size());
    d = DetailTick{};
    assert(detail_decode(r.data(), r.size(), &d) == -6 && d.empty());

    // A core's body shorter than its fields: -6, the rows before it kept.
    r = good;
    const size_t row1 = row0 + 3 + 32;   // the second core
    assert(r[row1] == static_cast<uint8_t>(DetailKind::Core));
    r[row1 + 1] = 4; recrc(r.data(), r.size());
    d = DetailTick{};
    assert(detail_decode(r.data(), r.size(), &d) == -6 && d.cores.size() == 1);

    // A kind of a later version is skipped, and so are the bytes a later
    // version appends to a row this one knows.
    r = good; r[row0] = 200; recrc(r.data(), r.size());
    d = DetailTick{};
    assert(detail_decode(r.data(), r.size(), &d) == 0 && d.cores.size() == 1 && d.cores[0].id == 1);
    {
        DetailTick one;
        one.timestamp_nanos = 3;
        one.level = Level::L2;
        one.cores.push_back(core(5, 50));
        std::vector<uint8_t> rec;
        assert(detail_encode(one, &rec, &n) == 0);
        rec[row0 + 1] = 32 + 6;      // six bytes more in the body: zeros already there
        recrc(rec.data(), rec.size());
        DetailTick b;
        assert(detail_decode(rec.data(), rec.size(), &b) == 0 && b.cores.size() == 1 && b.cores[0].id == 5);
    }
    // A string longer than its row: -6.
    {
        DetailTick one;
        one.timestamp_nanos = 3;
        one.level = Level::L2;
        one.disks.push_back(disk("sda", 1, 1, 1));
        std::vector<uint8_t> rec;
        assert(detail_encode(one, &rec, &n) == 0);
        rec[row0 + 3] = 250;         // the name's length
        recrc(rec.data(), rec.size());
        DetailTick b;
        assert(detail_decode(rec.data(), rec.size(), &b) == -6 && b.empty());
    }
}

void test_aggregator() {
    DetailAggregator agg(Level::L2);
    DetailTick out;
    assert(!agg.fold(&out) && agg.size() == 0 && agg.first_timestamp() == 0);
    agg.add(DetailTick{});                                  // nothing collected
    assert(agg.size() == 0);

    DetailTick a = full_tick(10 * kSec, Level::L3, 20);
    DetailTick b = full_tick(11 * kSec, Level::L3, 40);
    DetailTick c = full_tick(12 * kSec, Level::L3, 60);
    b.cores = {core(2, 90), core(1, 50)};                   // core 0 offline, core 2 back
    b.disks[0] = disk("sda", 4097, 0, 50);                   // (4096 + 4097 + 4096) / 3 = 4096.33
    b.ifaces[0].up = 0;                                      // last wins: c's 1
    c.ifaces.pop_back();                                     // wlan0 gone
    b.mounts[0] = mount("/", 900000, 100000, 90);            // fullest in the middle
    c.mounts[0] = mount("/", 500000, 500000, 50);
    c.mounts[0].total_bytes = 2000000;                       // grew: the last size
    // budyk at 2.5, 2.5, absent (0): a mean of 5/3; a new process at 30 in
    // one tick: 10; init's RSS largest in b.
    c.procs = {proc(1, "init", 0.5, 1 << 20), proc(99, "make", 30, 1 << 10)};
    b.procs[0].rss_bytes = 64u << 20;
    b.procs[0].threads = 9;
    agg.add(a);
    agg.add(b);
    agg.add(c);
    assert(agg.size() == 3 && agg.first_timestamp() == 10 * kSec);
    assert(agg.fold(&out));
    assert(agg.size() == 0);
    assert(out.timestamp_nanos == 12 * kSec && out.level == Level::L2 && out.folded);

    assert(out.cores.size() == 3);
    assert(out.cores[0].id == 0 && feq(out.cores[0].total_percent, 40));     // (20 + 60) / 2
    assert(out.cores[1].id == 1 && feq(out.cores[1].total_percent, (30 + 50 + 70) / 3.0));
    assert(out.cores[2].id == 2 && feq(out.cores[2].total_percent, 90));
    assert(feq(out.cores[0].idle_percent, 60));

    assert(out.disks.size() == 2 && std::strcmp(out.disks[0].name, "sda") == 0);
    assert(out.disks[0].read_bytes_per_sec == 4096);                         // rounded
    assert(out.disks[0].write_bytes_per_sec == 5461);                        // 16384 / 3 = 5461.33
    assert(feq(out.disks[0].busy_percent, (12.5 + 50 + 12.5) / 3));

    assert(out.ifaces.size() == 2);
    assert(out.ifaces[0].up == 1 && out.ifaces[0].rx_bytes_per_sec == 1000);
    assert(std::strcmp(out.ifaces[1].name, "wlan0") == 0 && out.ifaces[1].rx_bytes_per_sec == 3);

    assert(out.mounts.size() == 2);
    assert(out.mounts[0].used_bytes == 900000 && out.mounts[0].avail_bytes == 100000 &&
           feq(out.mounts[0].used_percent, 90) && out.mounts[0].total_bytes == 2000000);

    // By CPU: make (10), budyk (5/3), init (0.5); then by RSS: none left.
    assert(out.procs.size() == 3);
    assert(out.procs[0].pid == 99 && feq(out.procs[0].cpu_percent, 10));
    assert(out.procs[1].pid == 42 && feq(out.procs[1].cpu_percent, 5.0 / 3));
    assert(out.procs[2].pid == 1 && out.procs[2].rss_bytes == (64u << 20) && out.procs[2].threads == 9);

    // The top BUDYK_TOP_EACH by CPU and by RSS, the second without the
    // first's; a process at 0 % only by its RSS.
    DetailTick many;
    many.timestamp_nanos = 1;
    many.level = Level::L3;
    for (int i = 0; i < 30; ++i) {
        many.procs.push_back(proc(100 + i, "p", i < 15 ? 1.0 + i : 0.0,
                                  static_cast<uint64_t>(i < 15 ? 1 : 1000 + i)));
    }
    agg.add(many);
    assert(agg.fold(&out));
    assert(out.procs.size() == 2 * BUDYK_TOP_EACH);
    assert(out.procs[0].pid == 114 && out.procs[9].pid == 105);              // 15 % .. 6 %
    assert(out.procs[10].pid == 129 && out.procs[19].pid == 120);            // RSS 1029 .. 1020

    // A window follows at most kMaxProcesses.
    for (size_t i = 0; i < DetailAggregator::kMaxProcesses + 5; ++i) {
        DetailTick one;
        one.timestamp_nanos = 2 + i;
        one.level = Level::L3;
        one.procs.push_back(proc(static_cast<int32_t>(i), "q", 1, static_cast<uint64_t>(i)));
        agg.add(one);
    }
    assert(agg.fold(&out));
    assert(out.procs.size() == 2 * BUDYK_TOP_EACH);
    for (const auto& p : out.procs) assert(static_cast<size_t>(p.pid) < DetailAggregator::kMaxProcesses);

    // A byte rate past 2^64 in its mean stays at the largest.
    DetailTick big;
    big.timestamp_nanos = 1;
    big.level = Level::L3;
    big.disks.push_back(disk("sdz", UINT64_MAX, 0, 0));
    agg.add(big);
    agg.add(big);
    assert(agg.fold(&out));
    assert(out.disks[0].read_bytes_per_sec == UINT64_MAX && out.disks[0].write_bytes_per_sec == 0);
}

// A tick of one disk whose read rate is `v`.
DetailTick disk_tick(uint64_t ts, Level level, uint64_t v) {
    DetailTick t;
    t.timestamp_nanos = ts;
    t.level = level;
    t.disks.push_back(disk("sda", v, 0, 0));
    t.cores.push_back(core(0, 1));
    return t;
}

void test_pools() {
    // The codec: each pool's name and state, by kind and by name; a
    // reader of the first format, which knew no pools, gets the rest.
    DetailTick t = full_tick(7, Level::L2);
    t.pools = {pool("back.up 2", "DEGRADED"), pool("tank", "ONLINE")};
    std::vector<uint8_t> recs;
    size_t n = 0;
    assert(detail_encode(t, &recs, &n) == 0 && n == 1);
    DetailTick d;
    assert(detail_decode(recs.data(), recs.size(), &d) == 0);
    assert(d.rows() == 12 && d.pools.size() == 2);
    assert(std::strcmp(d.pools[0].name, "back.up 2") == 0 && std::strcmp(d.pools[0].state, "DEGRADED") == 0);
    assert(std::strcmp(d.pools[1].name, "tank") == 0 && std::strcmp(d.pools[1].state, "ONLINE") == 0);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailPools) == 0);
    assert(d.rows() == 2 && d.pools.size() == 2);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailAll, "tank") == 0);
    assert(d.rows() == 1 && std::strcmp(d.pools[0].state, "ONLINE") == 0);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailAll & ~kDetailPools) == 0);
    assert(d.rows() == 10 && d.pools.empty());

    // A name of 255 bytes and a state of 15, whole; a row that ends in
    // the state's length byte is cut short.
    budyk_pool_c big{};
    std::memset(big.name, 'p', sizeof(big.name) - 1);
    std::memcpy(big.state, "ABCDEFGHIJKLMNO", 15);
    DetailTick l;
    l.timestamp_nanos = 1;
    l.level = Level::L1;
    l.pools = {big};
    recs.clear();
    assert(detail_encode(l, &recs, &n) == 0 && n == 1);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d) == 0);
    assert(std::strlen(d.pools[0].name) == 255 && std::strcmp(d.pools[0].state, "ABCDEFGHIJKLMNO") == 0);
    uint8_t* row = recs.data() + kRecordHeaderSize + 3;
    assert(row[0] == static_cast<uint8_t>(DetailKind::Pool) && (row[1] | row[2] << 8) == 1 + 255 + 1 + 15);
    row[1] = 0;                            // 256: the state left out
    row[2] = 1;
    recrc(recs.data(), recs.size());
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d) == -6 && d.pools.empty());

    // detail_tick_from(): the pools when this tick read them.
    std::unique_ptr<budyk_detail_c> c(new budyk_detail_c());
    std::memset(c.get(), 0, sizeof(*c));
    c->npools = 2;
    c->pools[0] = pool("a", "ONLINE");
    c->pools[1] = pool("b", "FAULTED");
    c->collected = kDetailMounts;
    DetailTick f;
    detail_tick_from(*c, kDetailAll, &f);
    assert(f.pools.empty());
    c->collected = kDetailPools;
    detail_tick_from(*c, kDetailAll, &f);
    assert(f.pools.size() == 2 && std::strcmp(f.pools[1].state, "FAULTED") == 0);
    c->npools = 9999;
    detail_tick_from(*c, kDetailPools, &f);
    assert(f.pools.size() == BUDYK_MAX_ENTITIES);

    // The fold: each pool's worst state in the window, the last of
    // those as bad; a pool gone or come in the window is in it; by name.
    DetailAggregator agg(Level::L2);
    DetailTick a, b, e;
    a.level = b.level = e.level = Level::L3;
    a.timestamp_nanos = 1; b.timestamp_nanos = 2; e.timestamp_nanos = 3;
    a.pools = {pool("tank", "ONLINE"), pool("back", "DEGRADED"), pool("gone", "ONLINE")};
    b.pools = {pool("tank", "DEGRADED"), pool("back", "FAULTED"), pool("new", "UNAVAIL")};
    e.pools = {pool("tank", "ONLINE"), pool("back", "DEGRADED"), pool("new", "SUSPENDED")};
    agg.add(a);
    agg.add(b);
    agg.add(e);
    DetailTick out;
    assert(agg.fold(&out) && out.folded && out.timestamp_nanos == 3);
    assert(out.pools.size() == 4);
    assert(std::strcmp(out.pools[0].name, "back") == 0 && std::strcmp(out.pools[0].state, "FAULTED") == 0);
    assert(std::strcmp(out.pools[1].name, "gone") == 0 && std::strcmp(out.pools[1].state, "ONLINE") == 0);
    assert(std::strcmp(out.pools[2].name, "new") == 0 && std::strcmp(out.pools[2].state, "SUSPENDED") == 0);
    assert(std::strcmp(out.pools[3].name, "tank") == 0 && std::strcmp(out.pools[3].state, "DEGRADED") == 0);
    agg.add(a);                            // a new window: the last one's states gone
    assert(agg.fold(&out) && out.pools.size() == 3 && std::strcmp(out.pools[0].state, "DEGRADED") == 0);
}

void test_jails() {
    // The codec: each jail's fields, by kind and by name; a reader of
    // the first format, which knew no jails, gets the rest.
    DetailTick t = full_tick(7, Level::L2);
    t.jails = {jail(1, "db", 4, 12.5, 1u << 20), jail(6, "www 2", 30, 0.25, 3u << 20)};
    std::vector<uint8_t> recs;
    size_t n = 0;
    assert(detail_encode(t, &recs, &n) == 0 && n == 1);
    DetailTick d;
    assert(detail_decode(recs.data(), recs.size(), &d) == 0);
    assert(d.rows() == 12 && d.jails.size() == 2);
    const budyk_jail_c& w = d.jails[1];
    assert(w.jid == 6 && std::strcmp(w.name, "www 2") == 0 && std::strcmp(w.hostname, "www 2.example") == 0);
    assert(std::strcmp(w.path, "/jails/www 2") == 0 && w.vnet == 0 && w.processes == 30);
    assert(w.cpu_percent == 0.25 && w.rss_bytes == (3u << 20));
    assert(d.jails[0].vnet == 1 && d.jails[0].cpu_percent == 12.5);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailJails) == 0);
    assert(d.rows() == 2 && d.jails.size() == 2);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailAll, "db") == 0);
    assert(d.rows() == 1 && d.jails[0].jid == 1);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailAll & ~kDetailJails) == 0);
    assert(d.rows() == 10 && d.jails.empty());

    // The VNET flag is a flag whatever byte is on disk: a 5 reads as 1,
    // as it is written again (fuzz_detail found it read back as 5).
    {
        uint8_t* r = recs.data() + kRecordHeaderSize + 3;
        while (r[0] != static_cast<uint8_t>(DetailKind::Jail)) r += 3 + (r[1] | r[2] << 8);
        const size_t vnet_at = 3 + 4 + (1 + 2) + (1 + 10) + (1 + 9);   // "db", "db.example", "/jails/db"
        assert(r[vnet_at] == 1);
        r[vnet_at] = 5;
        recrc(recs.data(), recs.size());
        d = DetailTick{};
        assert(detail_decode(recs.data(), recs.size(), &d, kDetailJails, "db") == 0);
        assert(d.jails.size() == 1 && d.jails[0].vnet == 1 && d.jails[0].processes == 4);
    }

    // The largest row (a name, hostname and path of 255 each, its RACCT
    // and its traffic), whole, one to a record; a row that ends inside its fields
    // is cut short.
    budyk_jail_c big = jail(0xFFFFFFFFu, "", 0xFFFFFFFFu, 100.0, UINT64_MAX);
    std::memset(big.name, 'n', sizeof(big.name) - 1);
    std::memset(big.hostname, 'h', sizeof(big.hostname) - 1);
    std::memset(big.path, 'p', sizeof(big.path) - 1);
    big.has_racct = 1;
    for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
        big.racct[r]       = UINT64_MAX - static_cast<uint64_t>(r);
        big.racct_limit[r] = static_cast<uint64_t>(r) << 40;
    }
    big.has_net = 1;
    big.rx_bytes_per_sec   = UINT64_MAX;
    big.tx_bytes_per_sec   = UINT64_MAX - 1;
    big.rx_packets_per_sec = 1.5;
    big.tx_packets_per_sec = 1048576.25;
    DetailTick l;
    l.timestamp_nanos = 1;
    l.level = Level::L1;
    l.jails = {big, big, big};
    recs.clear();
    assert(detail_encode(l, &recs, &n) == 0 && n == 3);
    d = DetailTick{};
    assert(detail_decode(recs.data(), kDetailRecordSize, &d) == 0 && d.jails.size() == 1);
    assert(std::strlen(d.jails[0].name) == 255 && std::strlen(d.jails[0].hostname) == 255);
    assert(std::strlen(d.jails[0].path) == 255 && d.jails[0].jid == 0xFFFFFFFFu);
    assert(d.jails[0].rss_bytes == UINT64_MAX && d.jails[0].processes == 0xFFFFFFFFu);
    assert(d.jails[0].has_racct == 1);
    for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
        assert(d.jails[0].racct[r] == UINT64_MAX - static_cast<uint64_t>(r));
        assert(d.jails[0].racct_limit[r] == static_cast<uint64_t>(r) << 40);
    }
    uint8_t* row = recs.data() + kRecordHeaderSize + 3;
    const size_t before_racct = 4 + 3 * (1 + 255) + 1 + 4 + 4 + 8;
    const size_t before_net = before_racct + 1 + 2 * 8 * BUDYK_RACCT_COUNT;
    const size_t body = before_net + 1 + 2 * 8 + 2 * 4;
    assert(d.jails[0].has_net == 1);
    assert(d.jails[0].rx_bytes_per_sec == UINT64_MAX && d.jails[0].tx_bytes_per_sec == UINT64_MAX - 1);
    assert(d.jails[0].rx_packets_per_sec == 1.5 && d.jails[0].tx_packets_per_sec == 1048576.25);
    assert(row[0] == static_cast<uint8_t>(DetailKind::Jail) &&
           static_cast<size_t>(row[1] | row[2] << 8) == body);
    auto cut_to = [&](size_t len) {
        row[1] = static_cast<uint8_t>(len & 0xFF);
        row[2] = static_cast<uint8_t>(len >> 8);
        recrc(recs.data(), kDetailRecordSize);
        d = DetailTick{};
        return detail_decode(recs.data(), kDetailRecordSize, &d);
    };
    assert(cut_to(body - 4) == -6 && d.jails.empty());          // the last rate left out
    assert(cut_to(before_net + 1) == -6 && d.jails.empty());    // the flag, and no traffic after it
    // A row that ends before the traffic, as 0.8.21 wrote: none.
    assert(cut_to(before_net) == 0 && d.jails.size() == 1 && d.jails[0].has_racct == 1);
    assert(d.jails[0].racct[3] == UINT64_MAX - 3 && d.jails[0].has_net == 0);
    assert(d.jails[0].rx_bytes_per_sec == 0 && d.jails[0].tx_packets_per_sec == 0.0);
    assert(cut_to(before_net - 8) == -6 && d.jails.empty());    // the last limit left out
    assert(cut_to(before_racct + 1) == -6 && d.jails.empty());  // the flag, and no RACCT after it
    // A row that ends before the RACCT, as a release before it wrote:
    // none, every limit none.
    assert(cut_to(before_racct) == 0 && d.jails.size() == 1 && d.jails[0].has_racct == 0);
    assert(d.jails[0].rss_bytes == UINT64_MAX);
    for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
        assert(d.jails[0].racct[r] == 0 && d.jails[0].racct_limit[r] == BUDYK_RACCT_NO_LIMIT);
    }
    assert(cut_to(before_racct - 8) == -6 && d.jails.empty());  // the RSS left out

    // detail_tick_from(): the jails when this tick read them.
    std::unique_ptr<budyk_detail_c> c(new budyk_detail_c());
    std::memset(c.get(), 0, sizeof(*c));
    c->njails = 2;
    c->jails[0] = jail(1, "a", 1, 1, 1);
    c->jails[1] = jail(2, "b", 2, 2, 2);
    c->collected = kDetailPools;
    DetailTick f;
    detail_tick_from(*c, kDetailAll, &f);
    assert(f.jails.empty());
    c->collected = kDetailJails;
    detail_tick_from(*c, kDetailAll, &f);
    assert(f.jails.size() == 2 && f.jails[1].processes == 2);
    c->njails = 9999;
    detail_tick_from(*c, kDetailJails, &f);
    assert(f.jails.size() == BUDYK_MAX_ENTITIES);

    // The fold, by name: the CPU % and RSS a mean of the ticks the jail
    // is in, its processes the most, its jid, hostname, path and VNET
    // flag the last (a jail made anew gets a new jid); by jid.
    DetailAggregator agg(Level::L2);
    DetailTick a, b, e;
    a.level = b.level = e.level = Level::L3;
    a.timestamp_nanos = 1; b.timestamp_nanos = 2; e.timestamp_nanos = 3;
    a.jails = {jail(2, "www", 10, 10.0, 1000), jail(4, "gone", 1, 1.0, 10)};
    b.jails = {jail(2, "www", 40, 30.0, 3000), jail(3, "new", 5, 50.0, 500)};
    e.jails = {jail(7, "www", 20, 50.0, 2000), jail(3, "new", 6, 70.0, 700)};
    agg.add(a);
    agg.add(b);
    agg.add(e);
    DetailTick out;
    assert(agg.fold(&out) && out.folded && out.timestamp_nanos == 3);
    assert(out.jails.size() == 3);
    assert(out.jails[0].jid == 3 && std::strcmp(out.jails[0].name, "new") == 0);
    assert(out.jails[0].cpu_percent == 60.0 && out.jails[0].rss_bytes == 600 && out.jails[0].processes == 6);
    assert(out.jails[1].jid == 4 && out.jails[1].cpu_percent == 1.0 && out.jails[1].rss_bytes == 10);
    assert(out.jails[2].jid == 7 && std::strcmp(out.jails[2].name, "www") == 0 && out.jails[2].vnet == 1);
    assert(out.jails[2].cpu_percent == 30.0 && out.jails[2].rss_bytes == 2000);
    assert(out.jails[2].processes == 40);
    agg.add(a);                            // a new window: the last one's gone
    assert(agg.fold(&out) && out.jails.size() == 2 && out.jails[0].processes == 10);
    assert(out.jails[0].jid == 2 && out.jails[1].jid == 4);
}

// A jail with RACCT: usage `base` + the resource, a limit on every
// third resource (`base` * 1000 + it), none on the rest.
budyk_jail_c racct_jail(uint32_t jid, const char* name, uint64_t base) {
    budyk_jail_c j = jail(jid, name, 3, 1.0, 100);
    j.has_racct = 1;
    for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
        j.racct[r]       = base + static_cast<uint64_t>(r);
        j.racct_limit[r] = r % 3 == 0 ? base * 1000 + static_cast<uint64_t>(r) : BUDYK_RACCT_NO_LIMIT;
    }
    return j;
}

void test_jails_racct() {
    // The codec: a jail's RACCT and limits, whole; a jail without it a
    // byte, read back as none.
    DetailTick t = full_tick(9, Level::L2);
    budyk_jail_c none = jail(2, "plain", 1, 0.5, 10);
    none.racct_limit[0] = 77;   // not written without RACCT
    t.jails = {racct_jail(1, "db", 5), none};
    std::vector<uint8_t> recs;
    size_t n = 0;
    assert(detail_encode(t, &recs, &n) == 0 && n == 1);
    DetailTick d;
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailJails) == 0 && d.jails.size() == 2);
    assert(d.jails[0].has_racct == 1);
    for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
        assert(d.jails[0].racct[r] == t.jails[0].racct[r]);
        assert(d.jails[0].racct_limit[r] == t.jails[0].racct_limit[r]);
    }
    assert(d.jails[1].has_racct == 0 && d.jails[1].processes == 1 && d.jails[1].rss_bytes == 10);
    for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
        assert(d.jails[1].racct[r] == 0 && d.jails[1].racct_limit[r] == BUDYK_RACCT_NO_LIMIT);
    }
    // The flag is a flag whatever byte is on disk.
    {
        uint8_t* r = recs.data() + kRecordHeaderSize + 3;
        while (r[0] != static_cast<uint8_t>(DetailKind::Jail)) r += 3 + (r[1] | r[2] << 8);
        const size_t flag_at = 3 + 4 + (1 + 2) + (1 + 10) + (1 + 9) + 1 + 4 + 4 + 8;   // "db"
        assert(r[flag_at] == 1);
        r[flag_at] = 9;
        recrc(recs.data(), recs.size());
        d = DetailTick{};
        assert(detail_decode(recs.data(), recs.size(), &d, kDetailJails, "db") == 0);
        assert(d.jails.size() == 1 && d.jails[0].has_racct == 1 && d.jails[0].racct[3] == 8);
    }

    // The fold: the rates (pcpu, the I/O) a mean, the amounts the most,
    // the limits the last tick's that had RACCT; a tick without it does
    // not count; a jail never with it has none.
    DetailAggregator agg(Level::L2);
    DetailTick a, b, e;
    a.level = b.level = e.level = Level::L3;
    a.timestamp_nanos = 1; b.timestamp_nanos = 2; e.timestamp_nanos = 3;
    budyk_jail_c w1 = racct_jail(4, "www", 10), w2 = racct_jail(4, "www", 30);
    w1.racct[BUDYK_RACCT_MEMORYUSE] = 500;              // the most of the window
    w2.racct_limit[BUDYK_RACCT_MEMORYUSE] = 123456;     // the last limit
    w2.racct_limit[BUDYK_RACCT_PCPU] = 50;
    budyk_jail_c w0 = jail(4, "www", 3, 1.0, 100);      // a tick without RACCT
    a.jails = {w1, jail(8, "bare", 1, 1.0, 1)};
    b.jails = {w0, jail(8, "bare", 1, 1.0, 1)};
    e.jails = {w2};
    agg.add(a);
    agg.add(b);
    agg.add(e);
    DetailTick out;
    assert(agg.fold(&out) && out.jails.size() == 2);
    const budyk_jail_c& w = out.jails[0];
    assert(w.jid == 4 && w.has_racct == 1);
    assert(w.racct[BUDYK_RACCT_MEMORYUSE] == 500);                  // max(500, 30)
    assert(w.racct[BUDYK_RACCT_OPENFILES] == 30 + BUDYK_RACCT_OPENFILES);
    assert(w.racct[BUDYK_RACCT_PCPU] == 20 + BUDYK_RACCT_PCPU);     // (16 + 36) / 2
    assert(w.racct[BUDYK_RACCT_WRITEIOPS] == 20 + BUDYK_RACCT_WRITEIOPS);
    assert(w.racct_limit[BUDYK_RACCT_MEMORYUSE] == 123456 && w.racct_limit[BUDYK_RACCT_PCPU] == 50);
    assert(w.racct_limit[BUDYK_RACCT_MAXPROC] == 30000 + BUDYK_RACCT_MAXPROC);
    assert(w.racct_limit[BUDYK_RACCT_NTHR] == BUDYK_RACCT_NO_LIMIT);
    const budyk_jail_c& bare = out.jails[1];
    assert(bare.jid == 8 && bare.has_racct == 0);
    for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
        assert(bare.racct[r] == 0 && bare.racct_limit[r] == BUDYK_RACCT_NO_LIMIT);
    }
}

// A VNET jail with these rates.
budyk_jail_c net_jail(uint32_t jid, const char* name, uint64_t rx, uint64_t tx, double rxp, double txp) {
    budyk_jail_c j = jail(jid, name, 3, 1.0, 100);
    j.vnet = 1;
    j.has_net = 1;
    j.rx_bytes_per_sec   = rx;
    j.tx_bytes_per_sec   = tx;
    j.rx_packets_per_sec = rxp;
    j.tx_packets_per_sec = txp;
    return j;
}

void test_jails_net() {
    // The codec: a jail's traffic, with and without RACCT; a jail
    // without it a byte, its leftovers not written.
    DetailTick t = full_tick(9, Level::L2);
    budyk_jail_c both = racct_jail(1, "db", 5);
    both.has_net = 1;
    both.rx_bytes_per_sec = 123456789012ULL;
    both.tx_packets_per_sec = 0.5;
    budyk_jail_c none = jail(3, "plain", 1, 0.5, 10);
    none.rx_bytes_per_sec = 77;
    t.jails = {both, net_jail(2, "www", 10, 20, 1.5, 2.5), none};
    std::vector<uint8_t> recs;
    size_t n = 0;
    assert(detail_encode(t, &recs, &n) == 0);
    DetailTick d;
    for (size_t i = 0; i < n; ++i) {
        DetailTick part;
        assert(detail_decode(recs.data() + i * kDetailRecordSize, kDetailRecordSize, &part,
                             kDetailJails) == 0);
        d.jails.insert(d.jails.end(), part.jails.begin(), part.jails.end());
    }
    assert(d.jails.size() == 3);
    assert(d.jails[0].has_racct == 1 && d.jails[0].racct[3] == 8 && d.jails[0].has_net == 1);
    assert(d.jails[0].rx_bytes_per_sec == 123456789012ULL && d.jails[0].tx_packets_per_sec == 0.5);
    assert(d.jails[1].has_racct == 0 && d.jails[1].has_net == 1);
    assert(d.jails[1].rx_bytes_per_sec == 10 && d.jails[1].tx_bytes_per_sec == 20);
    assert(d.jails[1].rx_packets_per_sec == 1.5 && d.jails[1].tx_packets_per_sec == 2.5);
    assert(d.jails[2].has_net == 0 && d.jails[2].rx_bytes_per_sec == 0);

    // The fold: the mean over the ticks that read it, not the window's;
    // one never read has none, one read at 0 a reading of 0.
    DetailAggregator agg(Level::L2);
    DetailTick a, b, e;
    a.level = b.level = e.level = Level::L3;
    a.timestamp_nanos = 1; b.timestamp_nanos = 2; e.timestamp_nanos = 3;
    a.jails = {net_jail(2, "www", 100, 1000, 1, 10), jail(8, "bare", 1, 1.0, 1),
               net_jail(9, "idle", 0, 0, 0, 0)};
    b.jails = {jail(2, "www", 3, 1.0, 100), jail(8, "bare", 1, 1.0, 1),
               net_jail(9, "idle", 0, 0, 0, 0)};
    e.jails = {net_jail(2, "www", 300, 2000, 2, 30), jail(8, "bare", 1, 1.0, 1),
               net_jail(9, "idle", 0, 0, 0, 0)};
    agg.add(a);
    agg.add(b);
    agg.add(e);
    DetailTick out;
    assert(agg.fold(&out) && out.jails.size() == 3);
    const budyk_jail_c& w = out.jails[0];
    assert(w.jid == 2 && w.has_net == 1);
    assert(w.rx_bytes_per_sec == 200 && w.tx_bytes_per_sec == 1500);
    assert(w.rx_packets_per_sec == 1.5 && w.tx_packets_per_sec == 20.0);
    assert(out.jails[1].jid == 8 && out.jails[1].has_net == 0);
    assert(out.jails[2].jid == 9 && out.jails[2].has_net == 1 && out.jails[2].rx_bytes_per_sec == 0);
    // A last tick without it: the ones before are still the fold's.
    agg.add(a);
    agg.add(b);
    assert(agg.fold(&out) && out.jails[0].has_net == 1 && out.jails[0].rx_bytes_per_sec == 100);
}

void test_datasets() {
    // The codec: each dataset's rates, by kind and by name (blanks and
    // all); a reader of a format before them gets the rest.
    DetailTick t = full_tick(8, Level::L2);
    t.datasets = {dataset("tank", 1, 2, 0.5, 0.25), dataset("tank/home dir", 4096, 1u << 20, 1.5, 256)};
    std::vector<uint8_t> recs;
    size_t n = 0;
    assert(detail_encode(t, &recs, &n) == 0 && n == 1);
    DetailTick d;
    assert(detail_decode(recs.data(), recs.size(), &d) == 0);
    assert(d.rows() == 12 && d.datasets.size() == 2);
    const budyk_dataset_c& h = d.datasets[1];
    assert(std::strcmp(h.name, "tank/home dir") == 0 && h.read_bytes_per_sec == 4096);
    assert(h.write_bytes_per_sec == (1u << 20) && h.reads_per_sec == 1.5 && h.writes_per_sec == 256);
    assert(d.datasets[0].writes_per_sec == 0.25);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailDatasets) == 0);
    assert(d.rows() == 2 && d.datasets.size() == 2);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailAll, "tank/home dir") == 0);
    assert(d.rows() == 1 && d.datasets[0].read_bytes_per_sec == 4096);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailAll & ~kDetailDatasets) == 0);
    assert(d.rows() == 10 && d.datasets.empty());

    // The largest row (a name of 255, 283 bytes with its kind and
    // length), three to a record; one that ends inside its fields is cut
    // short.
    budyk_dataset_c big = dataset("", UINT64_MAX, UINT64_MAX, 1e30, -1.0);
    std::memset(big.name, 'n', sizeof(big.name) - 1);
    DetailTick l;
    l.timestamp_nanos = 1;
    l.level = Level::L1;
    l.datasets.assign(10, big);
    recs.clear();
    assert(detail_encode(l, &recs, &n) == 0 && n == 4);
    d = DetailTick{};
    assert(detail_decode(recs.data(), kDetailRecordSize, &d) == 0 && d.datasets.size() == 3);
    assert(std::strlen(d.datasets[2].name) == 255 && d.datasets[2].write_bytes_per_sec == UINT64_MAX);
    assert(d.datasets[2].writes_per_sec == -1.0);
    d = DetailTick{};
    for (size_t k = 0; k < n; ++k) {
        assert(detail_decode(recs.data() + k * kDetailRecordSize, kDetailRecordSize, &d) == 0);
    }
    assert(d.datasets.size() == 10);
    uint8_t* row = recs.data() + kRecordHeaderSize + 3;
    const size_t body = (1 + 255) + 8 + 8 + 4 + 4;
    assert(row[0] == static_cast<uint8_t>(DetailKind::Dataset) &&
           static_cast<size_t>(row[1] | row[2] << 8) == body);
    row[1] = static_cast<uint8_t>((body - 4) & 0xFF);   // the writes/s left out
    row[2] = static_cast<uint8_t>((body - 4) >> 8);
    recrc(recs.data(), kDetailRecordSize);
    d = DetailTick{};
    assert(detail_decode(recs.data(), kDetailRecordSize, &d) == -6 && d.datasets.empty());

    // detail_tick_from(): the datasets when this tick read them.
    std::unique_ptr<budyk_detail_c> c(new budyk_detail_c());
    std::memset(c.get(), 0, sizeof(*c));
    c->ndatasets = 2;
    c->datasets[0] = dataset("a", 1, 1, 1, 1);
    c->datasets[1] = dataset("b", 2, 2, 2, 2);
    c->collected = kDetailPools;
    DetailTick f;
    detail_tick_from(*c, kDetailAll, &f);
    assert(f.datasets.empty());
    c->collected = kDetailDatasets;
    detail_tick_from(*c, kDetailAll, &f);
    assert(f.datasets.size() == 2 && f.datasets[1].write_bytes_per_sec == 2);
    detail_tick_from(*c, kDetailAll & ~kDetailDatasets, &f);
    assert(f.datasets.empty());
    c->ndatasets = 9999;
    detail_tick_from(*c, kDetailDatasets, &f);
    assert(f.datasets.size() == BUDYK_MAX_ENTITIES);

    // The fold, by name: each rate a mean of the ticks the dataset is
    // in, sorted by name.
    DetailAggregator agg(Level::L2);
    DetailTick a, b, e;
    a.level = b.level = e.level = Level::L3;
    a.timestamp_nanos = 1; b.timestamp_nanos = 2; e.timestamp_nanos = 3;
    a.datasets = {dataset("tank/www", 1000, 0, 10, 0), dataset("tank/gone", 7, 7, 7, 7)};
    b.datasets = {dataset("tank/www", 3000, 600, 30, 6), dataset("tank/new", 100, 0, 1, 0)};
    e.datasets = {dataset("tank/www", 2000, 0, 20, 0), dataset("tank/new", 201, 0, 2, 0)};
    agg.add(a);
    agg.add(b);
    agg.add(e);
    DetailTick out;
    assert(agg.fold(&out) && out.folded && out.timestamp_nanos == 3);
    assert(out.datasets.size() == 3);
    assert(std::strcmp(out.datasets[0].name, "tank/gone") == 0 && out.datasets[0].reads_per_sec == 7.0);
    assert(std::strcmp(out.datasets[1].name, "tank/new") == 0);
    assert(out.datasets[1].read_bytes_per_sec == 151 && out.datasets[1].reads_per_sec == 1.5);
    assert(std::strcmp(out.datasets[2].name, "tank/www") == 0);
    assert(out.datasets[2].read_bytes_per_sec == 2000 && out.datasets[2].write_bytes_per_sec == 200);
    assert(out.datasets[2].reads_per_sec == 20.0 && out.datasets[2].writes_per_sec == 2.0);
    agg.add(b);                            // a new window: the last one's gone
    assert(agg.fold(&out) && out.datasets.size() == 2 && out.datasets[1].write_bytes_per_sec == 600);

    // The store: an L2 tick's datasets on disk and back, by name.
    const std::string dir = mkdtmp();
    DetailStore ds;
    assert(ds.init(dir.c_str(), 1, 1) == 0);
    assert(ds.store(t) == 0);
    std::vector<DetailTick> got;
    assert(ds.query(Level::L2, 0, 0, 10, kDetailDatasets, "tank/home dir", &got) == 1);
    assert(got.size() == 1 && got[0].datasets.size() == 1 && got[0].rows() == 1);
    assert(got[0].datasets[0].write_bytes_per_sec == (1u << 20));
    ds.close();
    rmrf(dir);
}

budyk_gpu_c gpu(uint32_t index, uint32_t found, double util, double celsius, double watts,
                uint64_t used) {
    budyk_gpu_c x{};
    x.index = index;
    x.found = found;
    std::snprintf(x.name, sizeof(x.name), "Tesla T4, %u", index);
    std::snprintf(x.uuid, sizeof(x.uuid), "GPU-%u", index);
    x.util_percent = util;
    x.celsius      = celsius;
    x.power_watts  = watts;
    x.power_limit_watts = 70;
    x.fan_percent  = 30;
    x.memory_total = 16ULL << 30;
    x.memory_used  = used;
    return x;
}

void test_gpus() {
    // The codec: every value, by kind and by name (the index).
    DetailTick t = full_tick(8, Level::L2);
    t.gpus = {gpu(0, BUDYK_GPU_ALL, 97.5, 71, 65.25, 5ULL << 30),
              gpu(12, BUDYK_GPU_CELSIUS | BUDYK_GPU_MEMORY, 0, 40, 0, 1)};
    std::vector<uint8_t> recs;
    size_t n = 0;
    assert(detail_encode(t, &recs, &n) == 0 && n == 1);
    DetailTick d;
    assert(detail_decode(recs.data(), recs.size(), &d) == 0);
    assert(d.rows() == 12 && d.gpus.size() == 2);
    const budyk_gpu_c& g = d.gpus[0];
    assert(g.index == 0 && g.found == BUDYK_GPU_ALL && std::strcmp(g.name, "Tesla T4, 0") == 0);
    assert(std::strcmp(g.uuid, "GPU-0") == 0 && g.util_percent == 97.5 && g.celsius == 71);
    assert(g.power_watts == 65.25 && g.power_limit_watts == 70 && g.fan_percent == 30);
    assert(g.memory_total == 16ULL << 30 && g.memory_used == 5ULL << 30);
    assert(d.gpus[1].found == (BUDYK_GPU_CELSIUS | BUDYK_GPU_MEMORY));
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailGpus) == 0 && d.rows() == 2);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailGpus, "12") == 0);
    assert(d.rows() == 1 && d.gpus[0].index == 12);
    d = DetailTick{};
    assert(detail_decode(recs.data(), recs.size(), &d, kDetailAll & ~kDetailGpus) == 0);
    assert(d.rows() == 10 && d.gpus.empty());

    // One that ends inside its fields is cut short; the most of them,
    // with the longest names, take several records.
    budyk_gpu_c big = gpu(0, BUDYK_GPU_ALL, 1, 1, 1, 1);
    std::memset(big.name, 'n', sizeof(big.name) - 1);
    std::memset(big.uuid, 'u', sizeof(big.uuid) - 1);
    DetailTick l;
    l.timestamp_nanos = 1;
    l.level = Level::L1;
    for (uint32_t i = 0; i < BUDYK_MAX_GPUS; ++i) { big.index = i; l.gpus.push_back(big); }
    recs.clear();
    assert(detail_encode(l, &recs, &n) == 0 && n > 1);
    d = DetailTick{};
    for (size_t k = 0; k < n; ++k) {
        assert(detail_decode(recs.data() + k * kDetailRecordSize, kDetailRecordSize, &d) == 0);
    }
    assert(d.gpus.size() == BUDYK_MAX_GPUS && d.gpus.back().index == BUDYK_MAX_GPUS - 1);
    assert(std::strlen(d.gpus.back().name) == sizeof(big.name) - 1);
    assert(std::strlen(d.gpus.back().uuid) == sizeof(big.uuid) - 1);
    uint8_t* row = recs.data() + kRecordHeaderSize + 3;
    const size_t body = 4 + sizeof(big.name) + sizeof(big.uuid) + 1 + 5 * 4 + 2 * 8;
    assert(row[0] == static_cast<uint8_t>(DetailKind::Gpu) &&
           static_cast<size_t>(row[1] | row[2] << 8) == body);
    row[1] = static_cast<uint8_t>((body - 1) & 0xFF);
    row[2] = static_cast<uint8_t>((body - 1) >> 8);
    recrc(recs.data(), kDetailRecordSize);
    d = DetailTick{};
    assert(detail_decode(recs.data(), kDetailRecordSize, &d) == -6 && d.gpus.empty());

    // detail_tick_from(): the GPUs when this tick read them.
    std::unique_ptr<budyk_detail_c> c(new budyk_detail_c());
    std::memset(c.get(), 0, sizeof(*c));
    c->ngpus = 1;
    c->gpus[0] = gpu(3, BUDYK_GPU_UTIL, 5, 0, 0, 0);
    c->collected = kDetailPools;
    DetailTick f;
    detail_tick_from(*c, kDetailAll, &f);
    assert(f.gpus.empty());
    c->collected = kDetailGpus;
    detail_tick_from(*c, kDetailAll, &f);
    assert(f.gpus.size() == 1 && f.gpus[0].index == 3);
    c->ngpus = 9999;
    detail_tick_from(*c, kDetailGpus, &f);
    assert(f.gpus.size() == BUDYK_MAX_GPUS);

    // The fold, by index: utilisation, watts and fan a mean of the ticks
    // that had them, the temperature and the memory used the most, and a
    // value no tick had is still not there.
    DetailAggregator agg(Level::L2);
    DetailTick a, b, e;
    a.level = b.level = e.level = Level::L3;
    a.timestamp_nanos = 1; b.timestamp_nanos = 2; e.timestamp_nanos = 3;
    const uint32_t no_fan = BUDYK_GPU_ALL & ~BUDYK_GPU_FAN;
    a.gpus = {gpu(1, no_fan, 10, 50, 20, 100), gpu(0, BUDYK_GPU_CELSIUS, 99, 30, 99, 99)};
    b.gpus = {gpu(1, no_fan & ~BUDYK_GPU_UTIL, 1000, 80, 40, 900)};
    e.gpus = {gpu(1, no_fan, 30, 60, 60, 300)};
    agg.add(a);
    agg.add(b);
    agg.add(e);
    DetailTick out;
    assert(agg.fold(&out) && out.folded && out.gpus.size() == 2);
    assert(out.gpus[0].index == 0 && out.gpus[0].found == BUDYK_GPU_CELSIUS);
    assert(out.gpus[0].celsius == 30 && out.gpus[0].util_percent == 0 && out.gpus[0].memory_used == 0);
    const budyk_gpu_c& m = out.gpus[1];
    assert(m.index == 1 && m.found == no_fan && std::strcmp(m.uuid, "GPU-1") == 0);
    assert(m.util_percent == 20 && m.power_watts == 40 && m.fan_percent == 0);
    assert(m.celsius == 80 && m.memory_used == 900 && m.memory_total == 16ULL << 30);
    assert(m.power_limit_watts == 70);
    agg.add(e);                            // a new window: the last one's gone
    assert(agg.fold(&out) && out.gpus.size() == 1 && out.gpus[0].celsius == 60);

    // The store: an L2 tick's GPUs on disk and back, by index.
    const std::string dir = mkdtmp();
    DetailStore ds;
    assert(ds.init(dir.c_str(), 1, 1) == 0);
    assert(ds.store(t) == 0);
    std::vector<DetailTick> got;
    assert(ds.query(Level::L2, 0, 0, 10, kDetailGpus, "0", &got) == 1);
    assert(got.size() == 1 && got[0].gpus.size() == 1 && got[0].rows() == 1);
    assert(got[0].gpus[0].util_percent == 97.5);
    // Over two records of one tick: joined.
    got.clear();
    l.timestamp_nanos = 9;
    l.level = Level::L2;
    assert(ds.store(l) == 0);
    assert(ds.query(Level::L2, 9, 9, 10, kDetailGpus, "", &got) == 1);
    assert(got.size() == 1 && got[0].gpus.size() == BUDYK_MAX_GPUS);
    ds.close();
    rmrf(dir);
}

budyk_zpool_c zpool(const char* name, const char* state, uint32_t found, uint64_t allocated,
                    uint64_t write_bps, uint64_t errors) {
    budyk_zpool_c x{};
    std::snprintf(x.name, sizeof(x.name), "%s", name);
    std::snprintf(x.state, sizeof(x.state), "%s", state);
    x.found = found;
    x.size = 1000; x.allocated = allocated; x.free = 1000 - allocated;
    x.fragmentation_percent = static_cast<double>(allocated) / 100;
    x.disks = 4; x.disks_unhealthy = std::strcmp(state, "ONLINE") == 0 ? 0 : 1;
    x.read_bytes_per_sec = 2 * write_bps; x.write_bytes_per_sec = write_bps;
    x.reads_per_sec = 0.5; x.writes_per_sec = static_cast<double>(write_bps) / 4;
    x.errors = errors;
    return x;
}

budyk_vdev_c vdev(const char* name, const char* state, uint32_t depth, uint64_t allocated,
                  uint64_t write_bps, uint64_t errors) {
    budyk_vdev_c x{};
    std::snprintf(x.name, sizeof(x.name), "%s", name);
    std::snprintf(x.state, sizeof(x.state), "%s", state);
    x.depth = depth; x.leaf = depth != 0 ? 1 : 0;
    x.size = 1000; x.allocated = allocated;
    x.read_bytes_per_sec = 2 * write_bps; x.write_bytes_per_sec = write_bps;
    x.reads_per_sec = 0.5; x.writes_per_sec = static_cast<double>(write_bps) / 4;
    x.read_errors = errors; x.write_errors = 2 * errors; x.checksum_errors = 3 * errors;
    return x;
}

void test_zpools() {
    // The codec: every value, by kind and by name.
    DetailTick t = full_tick(8, Level::L2);
    t.zpools = {zpool("tank", "DEGRADED", BUDYK_ZPOOL_ALL, 250, 40, 6),
                zpool("x y", "ONLINE", BUDYK_ZPOOL_FRAG, 100, 8, 0)};
    t.vdevs  = {vdev("tank/mirror-0", "DEGRADED", 0, 250, 40, 0), vdev("tank/sda", "FAULTED", 1, 0, 12, 1)};
    std::vector<uint8_t> recs;
    size_t n = 0;
    assert(detail_encode(t, &recs, &n) == 0 && n >= 1);
    const auto read = [&recs, &n](uint32_t kinds, const char* name) {
        DetailTick d;
        for (size_t k = 0; k < n; ++k) {
            assert(detail_decode(recs.data() + k * kDetailRecordSize, kDetailRecordSize, &d, kinds, name) == 0);
        }
        return d;
    };
    DetailTick d = read(kDetailAll, "");
    assert(d.rows() == 14 && d.zpools.size() == 2 && d.vdevs.size() == 2);
    const budyk_zpool_c& p = d.zpools[0];
    assert(std::strcmp(p.name, "tank") == 0 && std::strcmp(p.state, "DEGRADED") == 0);
    assert(p.found == BUDYK_ZPOOL_ALL && p.size == 1000 && p.allocated == 250 && p.free == 750);
    assert(p.fragmentation_percent == 2.5 && p.disks == 4 && p.disks_unhealthy == 1 && p.errors == 6);
    assert(p.read_bytes_per_sec == 80 && p.write_bytes_per_sec == 40);
    assert(p.reads_per_sec == 0.5 && p.writes_per_sec == 10);
    assert(d.zpools[1].found == BUDYK_ZPOOL_FRAG && std::strcmp(d.zpools[1].name, "x y") == 0);
    const budyk_vdev_c& v = d.vdevs[1];
    assert(std::strcmp(v.name, "tank/sda") == 0 && std::strcmp(v.state, "FAULTED") == 0);
    assert(v.depth == 1 && v.leaf == 1 && v.size == 1000 && d.vdevs[0].leaf == 0);
    assert(v.read_bytes_per_sec == 24 && v.write_bytes_per_sec == 12);
    assert(v.reads_per_sec == 0.5 && v.writes_per_sec == 3);
    assert(v.read_errors == 1 && v.write_errors == 2 && v.checksum_errors == 3);
    assert(d.vdevs[0].allocated == 250);
    assert(read(kDetailZpools, "").rows() == 2 && read(kDetailVdevs, "").rows() == 2);
    d = read(kDetailZpools | kDetailVdevs, "tank/mirror-0");
    assert(d.rows() == 1 && d.vdevs.size() == 1);
    d = read(kDetailZpools, "x y");
    assert(d.rows() == 1 && d.zpools.size() == 1);

    // The longest names are kept whole, and a row that ends inside its
    // fields is cut short.
    for (const DetailKind kind : {DetailKind::Zpool, DetailKind::Vdev}) {
        DetailTick l;
        l.timestamp_nanos = 1;
        l.level = Level::L1;
        const std::string longest(255, 'n');
        if (kind == DetailKind::Zpool) l.zpools = {zpool(longest.c_str(), "UNAVAIL", 7, 1, 1, 1)};
        else                           l.vdevs  = {vdev(longest.c_str(), "UNAVAIL", 2, 1, 1, 1)};
        recs.clear();
        assert(detail_encode(l, &recs, &n) == 0 && n == 1);
        d = read(kDetailAll, "");
        assert(d.rows() == 1);
        assert(longest == (kind == DetailKind::Zpool ? d.zpools[0].name : d.vdevs[0].name));
        uint8_t* row = recs.data() + kRecordHeaderSize + 3;
        const size_t body = static_cast<size_t>(row[1] | row[2] << 8);
        assert(row[0] == static_cast<uint8_t>(kind));
        row[1] = static_cast<uint8_t>((body - 1) & 0xFF);
        row[2] = static_cast<uint8_t>((body - 1) >> 8);
        recrc(recs.data(), kDetailRecordSize);
        d = DetailTick{};
        assert(detail_decode(recs.data(), kDetailRecordSize, &d) == -6 && d.empty());
    }

    // detail_tick_from(): each list when this tick read it.
    std::unique_ptr<budyk_detail_c> c(new budyk_detail_c());
    c->nzpools = c->nvdevs = 1;
    c->zpools[0] = t.zpools[0];
    c->vdevs[0]  = t.vdevs[0];
    c->collected = kDetailZpools;
    DetailTick f;
    detail_tick_from(*c, kDetailAll, &f);
    assert(f.zpools.size() == 1 && f.vdevs.empty());
    c->collected = kDetailVdevs;
    c->nvdevs = 9999;
    detail_tick_from(*c, kDetailAll, &f);
    assert(f.zpools.empty() && f.vdevs.size() == BUDYK_MAX_ENTITIES);

    // The fold: the rates a mean of the ticks that had them, the space of
    // the fullest tick, the worst state, the most errors.
    DetailAggregator agg(Level::L2);
    DetailTick a, b, e;
    a.level = b.level = e.level = Level::L3;
    a.timestamp_nanos = 1; b.timestamp_nanos = 2; e.timestamp_nanos = 3;
    a.zpools = {zpool("z", "ONLINE", BUDYK_ZPOOL_ALL, 300, 100, 1), zpool("b", "ONLINE", 0, 0, 0, 0)};
    b.zpools = {zpool("z", "DEGRADED", BUDYK_ZPOOL_ALL, 700, 200, 5)};
    e.zpools = {zpool("z", "ONLINE", BUDYK_ZPOOL_SPACE | BUDYK_ZPOOL_FRAG, 500, 9999, 9999)};
    a.vdevs  = {vdev("z/raidz1-0", "ONLINE", 0, 300, 100, 1), vdev("z/a", "ONLINE", 1, 0, 40, 0)};
    b.vdevs  = {vdev("z/raidz1-0", "UNAVAIL", 0, 700, 200, 4), vdev("z/a", "OFFLINE", 1, 0, 80, 0)};
    e.vdevs  = {vdev("z/raidz1-0", "DEGRADED", 0, 500, 300, 2)};
    agg.add(a);
    agg.add(b);
    agg.add(e);
    DetailTick out;
    assert(agg.fold(&out) && out.folded && out.zpools.size() == 2 && out.vdevs.size() == 2);
    assert(std::strcmp(out.zpools[0].name, "b") == 0 && out.zpools[0].found == 0);
    const budyk_zpool_c& z = out.zpools[1];
    assert(z.found == BUDYK_ZPOOL_ALL && std::strcmp(z.state, "DEGRADED") == 0);
    assert(z.allocated == 700 && z.free == 300 && z.fragmentation_percent == 7);
    assert(z.read_bytes_per_sec == 300 && z.write_bytes_per_sec == 150);
    assert(z.reads_per_sec == 0.5 && z.writes_per_sec == 37.5);
    assert(z.errors == 5 && z.disks == 4 && z.disks_unhealthy == 1);
    const budyk_vdev_c& r = out.vdevs[0];
    assert(std::strcmp(r.name, "z/raidz1-0") == 0 && std::strcmp(r.state, "UNAVAIL") == 0);
    assert(r.allocated == 700 && r.write_bytes_per_sec == 200 && r.writes_per_sec == 50);
    assert(r.read_errors == 4 && r.write_errors == 8 && r.checksum_errors == 12);
    assert(std::strcmp(out.vdevs[1].state, "OFFLINE") == 0 && out.vdevs[1].write_bytes_per_sec == 60);
    agg.add(e);                            // a new window: the last one's gone
    assert(agg.fold(&out) && out.zpools.size() == 1 && out.zpools[0].allocated == 500);
    assert(out.zpools[0].write_bytes_per_sec == 0 && out.vdevs[0].read_errors == 2);

    // The store: on disk and back, a pool's vdev by its name.
    const std::string dir = mkdtmp();
    DetailStore ds;
    assert(ds.init(dir.c_str(), 1, 1) == 0);
    assert(ds.store(t) == 0);
    std::vector<DetailTick> got;
    assert(ds.query(Level::L2, 0, 0, 10, kDetailVdevs, "tank/sda", &got) == 1);
    assert(got.size() == 1 && got[0].rows() == 1 && got[0].vdevs[0].write_errors == 2);
    ds.close();
    rmrf(dir);
}

budyk_dataset_space_c space(const char* name, uint64_t used, uint64_t available) {
    budyk_dataset_space_c x{};
    std::snprintf(x.name, sizeof(x.name), "%s", name);
    x.used = used; x.available = available;
    x.referenced = used / 2; x.used_by_snapshots = used / 4; x.quota = used + available;
    return x;
}

void test_spaces() {
    // The codec, with the longest name; a row that ends inside its fields
    // is cut short.
    DetailTick t;
    t.timestamp_nanos = 9;
    t.level = Level::L2;
    const std::string longest(255, 'n');
    t.spaces = {space("tank/my home", 1ULL << 40, 1ULL << 41), space(longest.c_str(), 8, 2)};
    t.spaces[1].volume = 1;
    std::vector<uint8_t> recs;
    size_t n = 0;
    assert(detail_encode(t, &recs, &n) == 0 && n == 1);
    DetailTick d;
    assert(detail_decode(recs.data(), kDetailRecordSize, &d) == 0 && d.rows() == 2);
    const budyk_dataset_space_c& x = d.spaces[0];
    assert(std::strcmp(x.name, "tank/my home") == 0 && x.volume == 0 && x.used == 1ULL << 40);
    assert(x.available == 1ULL << 41 && x.referenced == 1ULL << 39 && x.used_by_snapshots == 1ULL << 38);
    assert(x.quota == 3ULL << 40 && longest == d.spaces[1].name && d.spaces[1].volume == 1);
    d = DetailTick{};
    assert(detail_decode(recs.data(), kDetailRecordSize, &d, kDetailSpaces, "tank/my home") == 0 && d.rows() == 1);
    d = DetailTick{};
    assert(detail_decode(recs.data(), kDetailRecordSize, &d, kDetailDatasets | kDetailZpools, "") == 0 && d.empty());
    uint8_t* row = recs.data() + kRecordHeaderSize + 3;
    const size_t body = static_cast<size_t>(row[1] | row[2] << 8);
    assert(row[0] == static_cast<uint8_t>(DetailKind::Space));
    row[1] = static_cast<uint8_t>((body - 1) & 0xFF);
    row[2] = static_cast<uint8_t>((body - 1) >> 8);
    recrc(recs.data(), kDetailRecordSize);
    assert(detail_decode(recs.data(), kDetailRecordSize, &d) != 0);

    // The fold: a dataset as it was at its fullest, by name.
    DetailAggregator agg(Level::L2);
    DetailTick a, b, e;
    a.level = b.level = e.level = Level::L3;
    a.timestamp_nanos = 1; b.timestamp_nanos = 2; e.timestamp_nanos = 3;
    a.spaces = {space("z", 100, 900)};
    b.spaces = {space("z", 800, 200), space("a", 0, 0)};
    e.spaces = {space("z", 900, 1100)};               // more, but less full: a quota raised
    agg.add(a);
    agg.add(b);
    agg.add(e);
    DetailTick out;
    assert(agg.fold(&out) && out.spaces.size() == 2 && std::strcmp(out.spaces[0].name, "a") == 0);
    assert(out.spaces[1].used == 800 && out.spaces[1].available == 200 && out.spaces[1].quota == 1000);
    agg.add(a);
    assert(agg.fold(&out) && out.spaces.size() == 1 && out.spaces[0].used == 100);

    // detail_tick_from() and the store.
    std::unique_ptr<budyk_detail_c> c(new budyk_detail_c());
    c->nspaces = 9999;
    c->collected = kDetailVdevs;
    detail_tick_from(*c, kDetailAll, &d);
    assert(d.spaces.empty());
    c->collected = kDetailSpaces;
    detail_tick_from(*c, kDetailAll, &d);
    assert(d.spaces.size() == BUDYK_MAX_ENTITIES);
    const std::string dir = mkdtmp();
    DetailStore ds;
    assert(ds.init(dir.c_str(), 1, 1) == 0 && ds.store(t) == 0);
    std::vector<DetailTick> got;
    assert(ds.query(Level::L2, 0, 0, 10, kDetailSpaces, longest, &got) == 1);
    assert(got.size() == 1 && got[0].rows() == 1 && got[0].spaces[0].used == 8);
    ds.close();
    rmrf(dir);
}

void test_store_off_and_args() {
    assert(DetailStore::capacity_for_mb(0) == 0);
    assert(DetailStore::capacity_for_mb(-1) == 0);
    assert(DetailStore::capacity_for_mb(1) == 1024);
    assert(DetailStore::capacity_for_mb(100) == 102400);

    const std::string d = mkdtmp();
    DetailStore ds;
    std::vector<DetailTick> out;
    assert(ds.store(disk_tick(1, Level::L1, 1)) == -1);             // not initialised
    assert(ds.query(Level::L2, 0, 0, 10, kDetailAll, "", &out) == -1);
    assert(ds.query_all(0, 0, 10, kDetailAll, "", &out) == -1);
    assert(ds.init(nullptr, 1, 1) == -1);
    // Both off: nothing opened, nothing stored, every query refused.
    assert(ds.init(d.c_str(), 0, 0) == 0);
    assert(ds.init(d.c_str(), 0, 0) == -2);
    assert(!ds.has(Level::L2) && !ds.has(Level::L1) && !ds.has(Level::L3));
    assert(ds.store(disk_tick(1, Level::L1, 1)) == 0);
    assert(ds.query(Level::L1, 0, 0, 10, kDetailAll, "", &out) == -1);
    assert(ds.query_all(0, 0, 10, kDetailAll, "", &out) == 0 && out.empty());
    ds.close();
    assert(::access((d + "/tier2-detail.ring").c_str(), F_OK) != 0);
    assert(::access((d + "/tier3-detail.ring").c_str(), F_OK) != 0);

    // A ring of another size: init names it, and the setting.
    {
        DetailStore a;
        assert(a.init(d.c_str(), 1, 1) == 0);
        a.close();
        DetailStore b;
        assert(b.init(d.c_str(), 2, 1) == -3);
        assert(b.last_error().find("tier2-detail.ring") == 0);
        assert(b.last_error().find("tier2_detail_max_mb") != std::string::npos);
        DetailStore c2;
        assert(c2.init(d.c_str(), 1, 3) == -4);
        assert(c2.last_error().find("tier3-detail.ring") == 0);
        assert(!c2.has(Level::L2));
    }
    // A data_dir that is not there.
    {
        DetailStore e;
        assert(e.init((d + "/missing").c_str(), 1, 0) == -3);
        assert(e.last_error().find("tier2-detail.ring: ") == 0);
        const std::string longdir(1100, 'x');
        assert(e.init(longdir.c_str(), 1, 0) == -3);
        assert(e.last_error().find("too long") != std::string::npos);
    }
    rmrf(d);
}

void test_store_and_query() {
    const std::string d = mkdtmp();
    DetailStore ds;
    assert(ds.init(d.c_str(), 1, 1) == 0);
    assert(ds.has(Level::L2) && ds.has(Level::L1));
    ds.set_fold_windows(10 * kSec, 60 * kSec);

    // 0..19 s at L3: two L2 windows; then L2 every 10 s to 100 s, an L1
    // tick with no lists at 110 s, one with lists at 170 s.
    const uint64_t base = 1000 * kSec;
    for (uint64_t s = 0; s < 20; ++s) {
        assert(ds.store(disk_tick(base + s * kSec, Level::L3, 100 + s)) == 0);
    }
    for (uint64_t s = 20; s <= 100; s += 10) {
        assert(ds.store(disk_tick(base + s * kSec, Level::L2, 1000 + s)) == 0);
    }
    DetailTick none;
    none.timestamp_nanos = base + 110 * kSec;
    none.level = Level::L1;
    assert(ds.store(none) == 0);
    assert(ds.store(disk_tick(base + 170 * kSec, Level::L1, 7)) == 0);
    assert(ds.store_error().empty());

    // tier2-detail: the folds of 0..9 and 10..19 (at 9 s and 19 s), then
    // the L2 ticks 20..100: 11 ticks.
    std::vector<DetailTick> t2;
    assert(ds.query(Level::L2, 0, 0, 1000, kDetailAll, "", &t2) == 11);
    assert(t2[0].folded && t2[0].timestamp_nanos == base + 9 * kSec && t2[0].level == Level::L2);
    assert(t2[0].disks[0].read_bytes_per_sec == 105);       // mean of 100..109 = 104.5, rounded
    assert(t2[1].folded && t2[1].timestamp_nanos == base + 19 * kSec);
    assert(!t2[2].folded && t2[2].timestamp_nanos == base + 20 * kSec && t2[2].disks[0].read_bytes_per_sec == 1020);
    assert(t2[10].timestamp_nanos == base + 100 * kSec);

    // tier3-detail: the fold of 0..59 (L3 and L2 ticks), the fold of
    // 60..100 (written by the L1 tick at 110), the L1 tick at 170.
    std::vector<DetailTick> t1;
    assert(ds.query(Level::L1, 0, 0, 1000, kDetailAll, "", &t1) == 3);
    assert(t1[0].folded && t1[0].level == Level::L1 && t1[0].timestamp_nanos == base + 50 * kSec);
    assert(t1[1].folded && t1[1].timestamp_nanos == base + 100 * kSec);
    // (1060 + 1070 + 1080 + 1090 + 1100) / 5
    assert(t1[1].disks[0].read_bytes_per_sec == 1080);
    assert(!t1[2].folded && t1[2].timestamp_nanos == base + 170 * kSec);

    // A window, a limit spread over it with the newest in, a filter.
    std::vector<DetailTick> w;
    assert(ds.query(Level::L2, base + 20 * kSec, base + 60 * kSec, 1000, kDetailAll, "", &w) == 5);
    assert(w.front().timestamp_nanos == base + 20 * kSec && w.back().timestamp_nanos == base + 60 * kSec);
    w.clear();
    assert(ds.query(Level::L2, 0, 0, 1, kDetailAll, "", &w) == 1 && w[0].timestamp_nanos == base + 100 * kSec);
    w.clear();
    assert(ds.query(Level::L2, 0, 0, 3, kDetailAll, "", &w) == 3);
    assert(w[0].timestamp_nanos == base + 9 * kSec && w[2].timestamp_nanos == base + 100 * kSec);
    w.clear();
    assert(ds.query(Level::L2, 0, 0, 1000, kDetailCores, "", &w) == 11 && w[0].disks.empty() && w[0].cores.size() == 1);
    w.clear();
    assert(ds.query(Level::L2, 0, 0, 1000, kDetailDisks, "sdb", &w) == 0);       // no tick has it
    assert(ds.query(Level::L2, base + 200 * kSec, 0, 10, kDetailAll, "", &w) == 0);
    assert(ds.query(Level::L2, base + 50 * kSec, base + 40 * kSec, 10, kDetailAll, "", &w) == 0);
    assert(ds.query(Level::L2, 0, 0, 0, kDetailAll, "", &w) == -1);
    assert(ds.query(Level::L3, 0, 0, 10, kDetailAll, "", &w) == -1);
    assert(ds.query(Level::L2, 0, 0, 10, kDetailAll, "", nullptr) == -1);

    // level=all: tier2-detail reaches back to 9 s, so the L1 folds of
    // 0..59 (from 50 - 60 < 9) stays, the fold of 60..100 goes; the L1
    // tick stays.
    std::vector<DetailTick> all;
    assert(ds.query_all(0, 0, 1000, kDetailAll, "", &all) == 13);
    assert(all[0].level == Level::L2 && all[0].timestamp_nanos == base + 9 * kSec);
    size_t l1 = 0;
    for (size_t i = 0; i < all.size(); ++i) {
        if (i > 0) assert(all[i - 1].timestamp_nanos <= all[i].timestamp_nanos);
        if (all[i].level == Level::L1) {
            ++l1;
            assert(all[i].timestamp_nanos != base + 100 * kSec);
        }
    }
    assert(l1 == 2);
    // Thinned by time to some 4 slices of 9..170 s.
    all.clear();
    const int thinned = ds.query_all(0, 0, 4, kDetailAll, "", &all);
    assert(thinned >= 2 && thinned <= 4);
    assert(all.back().timestamp_nanos == base + 170 * kSec);
    assert(ds.query_all(0, 0, 0, kDetailAll, "", &all) == -1);

    // A rate's window open at close() is written by it: 2 L3 ticks.
    assert(ds.store(disk_tick(base + 180 * kSec, Level::L3, 1)) == 0);
    assert(ds.store(disk_tick(base + 181 * kSec, Level::L3, 3)) == 0);
    ds.close();
    ds.close();                                     // twice: nothing more

    DetailStore again;
    assert(again.init(d.c_str(), 1, 1) == 0);
    assert(again.recovered().empty());
    t2.clear();
    assert(again.query(Level::L2, base + 150 * kSec, 0, 10, kDetailAll, "", &t2) == 1);
    assert(t2[0].folded && t2[0].timestamp_nanos == base + 181 * kSec && t2[0].disks[0].read_bytes_per_sec == 2);
    t1.clear();
    assert(again.query(Level::L1, base + 175 * kSec, 0, 10, kDetailAll, "", &t1) == 1 && t1[0].folded);
    again.close();
    rmrf(d);
}

// A tick with enough cores to take several records.
DetailTick wide_tick(uint64_t ts, Level level, uint32_t ncores) {
    DetailTick t;
    t.timestamp_nanos = ts;
    t.level = level;
    for (uint32_t i = 0; i < ncores; ++i) t.cores.push_back(core(i, 1));
    return t;
}

void test_store_multi_record_ticks() {
    const std::string d = mkdtmp();
    DetailStore ds;
    assert(ds.init(d.c_str(), 1, 0) == 0);
    ds.set_fold_windows(10 * kSec, 60 * kSec);
    for (uint64_t i = 0; i < 50; ++i) {
        assert(ds.store(wide_tick((100 + i) * kSec, Level::L2, 100)) == 0);   // 4 records each
    }
    std::vector<DetailTick> out;
    assert(ds.query(Level::L2, 0, 0, 1000, kDetailAll, "", &out) == 50);
    for (size_t i = 0; i < out.size(); ++i) {
        assert(out[i].cores.size() == 100);
        assert(out[i].timestamp_nanos == (100 + i) * kSec);
        for (uint32_t k = 0; k < 100; ++k) assert(out[i].cores[k].id == k);
    }
    // Spread: each tick read whole, wherever the spread landed in it.
    out.clear();
    assert(ds.query(Level::L2, 0, 0, 7, kDetailAll, "", &out) == 7);
    for (const auto& t : out) assert(t.cores.size() == 100);
    assert(out.back().timestamp_nanos == 149 * kSec);
    out.clear();
    assert(ds.query(Level::L2, 0, 0, 1000, kDetailCores, "99", &out) == 50);
    assert(out[0].cores.size() == 1 && out[0].cores[0].id == 99);

    // A crash: the last tick's records are in their slots, the index
    // short of them. The next init counts them in.
    ds.close();
    const std::string p = d + "/tier2-detail.ring";
    RingFile::Header h;
    int err = 0;
    assert(RingFile::read_header(p.c_str(), &h, &err) == 0);
    assert(h.write_idx == 200 && h.tier == 0x42 && h.record_size == kDetailRecordSize);
    set_write_idx(p, 197);
    RingCheck c;
    assert(check_ring(p.c_str(), false, 0, &c) == 0);
    assert(c.records == 197 && c.valid == 197 && c.unindexed == 3 && c.errors());
    DetailStore again;
    assert(again.init(d.c_str(), 1, 0) == 0);
    assert(again.recovered().size() == 1 && again.recovered()[0].ring == "tier2-detail.ring" &&
           again.recovered()[0].records == 3);
    out.clear();
    assert(again.query(Level::L2, 149 * kSec, 0, 10, kDetailAll, "", &out) == 1);
    assert(out[0].cores.size() == 100);
    again.close();
    rmrf(d);
}

void test_store_step_back() {
    // A clock step back in the ring: no binary search; the newest ticks
    // in the window, found by a walk from the newest record.
    const std::string d = mkdtmp();
    DetailStore ds;
    assert(ds.init(d.c_str(), 0, 1) == 0);
    for (uint64_t i = 0; i < 20; ++i) assert(ds.store(disk_tick((500 + i) * kSec, Level::L1, i)) == 0);
    for (uint64_t i = 0; i < 10; ++i) assert(ds.store(wide_tick((300 + i) * kSec, Level::L1, 60)) == 0);
    std::vector<DetailTick> out;
    assert(ds.query(Level::L1, 0, 0, 1000, kDetailAll, "", &out) == 30);
    // Write order, the step included: 500..519, then 300..309.
    assert(out[0].timestamp_nanos == 500 * kSec && out[19].timestamp_nanos == 519 * kSec);
    assert(out[20].timestamp_nanos == 300 * kSec && out[29].timestamp_nanos == 309 * kSec);
    assert(out[29].cores.size() == 60);
    out.clear();
    assert(ds.query(Level::L1, 505 * kSec, 510 * kSec, 1000, kDetailAll, "", &out) == 6);
    assert(out[0].timestamp_nanos == 505 * kSec && out[5].timestamp_nanos == 510 * kSec);
    out.clear();
    assert(ds.query(Level::L1, 0, 0, 3, kDetailAll, "", &out) == 3);
    assert(out[2].timestamp_nanos == 309 * kSec && out[0].timestamp_nanos == 307 * kSec);
    out.clear();
    assert(ds.query(Level::L1, 0, 0, 1000, kDetailDisks, "", &out) == 20);   // the wide ticks have none

    // fsck: the step back is out of order, no error.
    ds.close();
    RingCheck c;
    assert(check_ring((d + "/tier3-detail.ring").c_str(), false, 0, &c) == 0);
    assert(c.out_of_order > 0 && !c.errors() && c.valid == c.records);
    rmrf(d);
}

void test_store_damaged_stretch() {
    // A large stretch that does not read (a disk's lost blocks): each step
    // of a binary search read it to its end again, seconds of the HTTP
    // thread on a ring of the default size. It is read once a query, and
    // the ticks on both sides of it are found as before.
    // (The ring is damaged while it is open: among the newest 1024
    // records, an open would take the zeroed ones for a clock step back
    // and walk the ring instead.)
    const std::string d = mkdtmp();
    DetailStore ds;
    assert(ds.init(d.c_str(), 1, 0) == 0);
    for (uint64_t i = 0; i < 1000; ++i) {
        assert(ds.store(disk_tick((1000 + i) * kSec, Level::L2, i)) == 0);
    }
    const int fd = ::open((d + "/tier2-detail.ring").c_str(), O_RDWR | O_CLOEXEC);
    assert(fd >= 0);
    const std::vector<uint8_t> zero(800 * kDetailRecordSize, 0);   // records 100..899
    assert(::pwrite(fd, zero.data(), zero.size(), static_cast<off_t>(64 + 100 * kDetailRecordSize)) ==
           static_cast<ssize_t>(zero.size()));
    ::close(fd);

    // since, until (seconds) -> the first tick, the last, how many.
    const uint64_t want[][5] = {
        {1950, 1960, 1950, 1960, 11},   // after it
        {1010, 1020, 1010, 1020, 11},   // before it
        {1500, 1905, 1900, 1905, 6},    // from inside it
        {1090, 1500, 1090, 1099, 10},   // into it
        {1090, 1905, 1090, 1905, 16},   // across it
        {1300, 1600, 0, 0, 0},          // inside it
        {1500, 1900, 1900, 1900, 1},    // to the first record after it
        {1099, 1500, 1099, 1099, 1},    // from the last before it
    };
    for (const auto& w : want) {
        const uint64_t before = ds.l2_reads();
        std::vector<DetailTick> out;
        assert(ds.query(Level::L2, w[0] * kSec, w[1] * kSec, 1000, kDetailAll, "", &out) ==
               static_cast<int>(w[4]));
        if (w[4] > 0) {
            assert(out.front().timestamp_nanos == w[2] * kSec);
            assert(out.back().timestamp_nanos == w[3] * kSec);
        }
        // Once for the search, once for the ticks of a window that has
        // the stretch in it; some 100 more for the rest.
        assert(ds.l2_reads() - before < 2 * 800 + 100);
        if (w[0] >= 1900 || w[1] < 1100) assert(ds.l2_reads() - before < 800 + 100);
    }
    ds.close();
    rmrf(d);
}

void test_store_error() {
    // A write that fails names the ring and the reason; the ring is
    // failing until a write to it succeeds.
    const std::string d = mkdtmp();
    DetailStore ds;
    assert(ds.init(d.c_str(), 1, 1) == 0);
    ds.set_fold_windows(10 * kSec, 60 * kSec);
    struct sigaction ign{}, old{};
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    assert(::sigaction(SIGXFSZ, &ign, &old) == 0);
    struct rlimit lim{}, old_lim{};
    assert(::getrlimit(RLIMIT_FSIZE, &old_lim) == 0);
    lim = old_lim;
    lim.rlim_cur = 64;
    assert(::setrlimit(RLIMIT_FSIZE, &lim) == 0);
    const int rc = ds.store(disk_tick(10 * kSec, Level::L2, 1));
    assert(::setrlimit(RLIMIT_FSIZE, &old_lim) == 0);
    ::sigaction(SIGXFSZ, &old, nullptr);
    assert(rc == -4);
    assert(ds.store_error() == std::string("tier2-detail.ring: writing a record failed: ") +
                               std::strerror(EFBIG));
    assert(ds.store(disk_tick(11 * kSec, Level::L1, 1)) == 0);          // tier3 writes
    assert(ds.store_error().compare(0, 17, "tier2-detail.ring") == 0);
    assert(ds.store(disk_tick(12 * kSec, Level::L2, 1)) == 0);
    assert(ds.store_error().empty());
    ds.close();
    rmrf(d);
}

void test_store_from_detail() {
    // The daemon's call: a Sample's timestamp and level, the lists the
    // tick collected.
    const std::string d = mkdtmp();
    DetailStore ds;
    assert(ds.init(d.c_str(), 1, 1) == 0);
    std::unique_ptr<budyk_detail_c> c(new budyk_detail_c());
    std::memset(c.get(), 0, sizeof(*c));
    c->ncores = 1;
    c->cores[0] = core(3, 33);
    c->nifaces = 1;
    c->ifaces[0] = iface("em0", 5, 6, 1);
    c->collected = kDetailCores | kDetailInterfaces;
    Sample s{};
    s.timestamp_nanos = 42 * kSec;
    s.level = Level::L2;
    assert(ds.store(s, *c) == 0);
    std::vector<DetailTick> out;
    assert(ds.query(Level::L2, 0, 0, 10, kDetailAll, "", &out) == 1);
    assert(out[0].cores.size() == 1 && out[0].cores[0].id == 3 && out[0].ifaces.size() == 1 && !out[0].folded);
    ds.close();
    DetailStore off;
    assert(off.store(s, *c) == -1);
    rmrf(d);
}

void test_ring_check_detail() {
    assert(is_detail_ring(0x42) && is_detail_ring(0x43) && !is_detail_ring(0x41) && !is_detail_ring(2));
    assert(record_size_for_ring(0x43) == kDetailRecordSize && record_size_for_ring(1) == record_size_for_sample());
    assert(level_fits_ring(0x42, static_cast<uint8_t>(Level::L2)));
    assert(!level_fits_ring(0x42, static_cast<uint8_t>(Level::L1)));
    assert(level_fits_ring(0x43, static_cast<uint8_t>(Level::L1)));
    assert(!level_fits_ring(0x43, static_cast<uint8_t>(Level::L3)));

    const std::string d = mkdtmp();
    const std::string p = d + "/tier3-detail.ring";
    {
        RingFile r;
        assert(r.open(p.c_str(), 0x43, kDetailRecordSize, 64) == 0);
        std::vector<uint8_t> recs;
        size_t n = 0;
        DetailTick a = wide_tick(10 * kSec, Level::L1, 100);
        a.folded = true;
        assert(detail_encode(a, &recs, &n) == 0 && n == 4);
        DetailTick b = disk_tick(11 * kSec, Level::L3, 1);   // a level not this ring's
        assert(detail_encode(b, &recs, &n) == 0 && n == 1);
        DetailTick c = disk_tick(12 * kSec, Level::L1, 1);
        assert(detail_encode(c, &recs, &n) == 0 && n == 1);
        for (size_t i = 0; i < recs.size() / kDetailRecordSize; ++i) {
            if (i == 5) recs[i * kDetailRecordSize + 300] ^= 1;   // c: damaged
            assert(r.append(recs.data() + i * kDetailRecordSize, kDetailRecordSize) == 0);
        }
        r.close();
    }
    RingCheck c;
    assert(check_ring(p.c_str(), false, 0, &c) == 0);
    assert(c.records == 6 && c.valid == 5 && c.folded == 4 && c.wrong_level == 1 && c.damaged == 1);
    assert(c.damaged_slots.size() == 1 && c.damaged_slots[0] == 5);
    assert(c.out_of_order == 0 && c.errors());

    // A detail ring of other records: an older or a newer budyk's.
    const std::string q = d + "/tier2-detail.ring";
    {
        RingFile r;
        assert(r.open(q.c_str(), 0x42, 512, 4) == 0);
        r.close();
    }
    assert(check_ring(q.c_str(), false, 0, &c) == 0 && c.older_format && !c.newer_format);
    ::unlink(q.c_str());
    {
        RingFile r;
        assert(r.open(q.c_str(), 0x42, 2048, 4) == 0);
        r.close();
    }
    assert(check_ring(q.c_str(), false, 0, &c) == 0 && c.newer_format);
    rmrf(d);
}

} // namespace

// open_read_only() (suggest-rules): the rings a daemon made, read; none
// created, none written; a ring that does not open named, the other read.
void test_read_only() {
    const std::string d = mkdtmp();
    {
        // Nothing there yet: both named, neither made.
        DetailStore r;
        assert(r.open_read_only(d.c_str(), 1, 1) == -3);
        assert(!r.has(Level::L2) && !r.has(Level::L1));
        assert(r.last_error().find("tier2-detail.ring: ") == 0);
        assert(r.last_error().find("; tier3-detail.ring: ") != std::string::npos);
        assert(r.last_error().find("No such file") != std::string::npos);
        std::vector<DetailTick> out;
        assert(r.query_all(0, 0, 10, kDetailAll, "", &out) == 0 && out.empty());
        r.close();
        assert(::access((d + "/tier2-detail.ring").c_str(), F_OK) != 0);
        assert(::access((d + "/tier3-detail.ring").c_str(), F_OK) != 0);
        assert(r.open_read_only(nullptr, 1, 1) == -1);
        DetailStore off;
        assert(off.open_read_only(d.c_str(), 0, 0) == 0);           // both off: nothing to open
        assert(!off.has(Level::L2) && !off.has(Level::L1));
        assert(off.open_read_only(d.c_str(), 0, 0) == -2);
    }
    {
        DetailStore w;
        assert(w.init(d.c_str(), 1, 1) == 0);
        w.set_fold_windows(10 * kSec, 60 * kSec);
        for (uint64_t s = 0; s < 5; ++s) assert(w.store(disk_tick((100 + s * 10) * kSec, Level::L2, s)) == 0);
        assert(w.store(disk_tick(200 * kSec, Level::L1, 9)) == 0);
        w.close();
    }
    {
        DetailStore r;
        assert(r.open_read_only(d.c_str(), 1, 1) == 0);
        assert(r.has(Level::L2) && r.has(Level::L1) && r.last_error().empty());
        r.set_fold_windows(10 * kSec, 60 * kSec);
        std::vector<DetailTick> out;
        // The five L2 ticks, their fold in the L1 ring (its window starts
        // before the L2 ring's oldest tick: kept), the L1 tick.
        assert(r.query_all(0, 0, SIZE_MAX, kDetailDisks, "", &out) == 7);
        assert(out[5].folded && out[5].level == Level::L1);
        assert(out.front().disks.size() == 1 && out.front().cores.empty());   // the kind asked for
        assert(out.back().level == Level::L1 && out.back().disks[0].read_bytes_per_sec == 9);
        // Nothing stored, nothing flushed.
        assert(r.store(disk_tick(300 * kSec, Level::L2, 1)) == -1);
        r.close();
        // Through the data_dir's descriptor (suggest-rules in capability
        // mode): the same ticks.
        const int dfd = ::open(d.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        assert(dfd >= 0);
        DetailStore at;
        assert(at.open_read_only_at(dfd, 1, 1) == 0);
        assert(at.has(Level::L2) && at.has(Level::L1) && at.last_error().empty());
        at.set_fold_windows(10 * kSec, 60 * kSec);
        std::vector<DetailTick> same;
        assert(at.query_all(0, 0, SIZE_MAX, kDetailDisks, "", &same) == 7);
        assert(same.back().disks[0].read_bytes_per_sec == 9);
        at.close();
        DetailStore at_off;
        assert(at_off.open_read_only_at(dfd, 1, 0) == 0 && !at_off.has(Level::L1));
        at_off.close();
        ::close(dfd);
        DetailStore again;
        assert(again.init(d.c_str(), 1, 1) == 0);
        std::vector<DetailTick> all;
        assert(again.query(Level::L2, 0, 0, SIZE_MAX, kDetailAll, "", &all) == 5);
        again.close();
    }
    {
        // The L1 ring gone: the L2 ring still read, the L1 one named.
        assert(::unlink((d + "/tier3-detail.ring").c_str()) == 0);
        DetailStore r;
        assert(r.open_read_only(d.c_str(), 1, 1) == -4);
        assert(r.has(Level::L2) && !r.has(Level::L1));
        assert(r.last_error().find("tier3-detail.ring: ") == 0);
        std::vector<DetailTick> out;
        assert(r.query_all(0, 0, SIZE_MAX, kDetailDisks, "", &out) == 5);
        r.close();
        assert(::access((d + "/tier3-detail.ring").c_str(), F_OK) != 0);   // not made again
        // A size the config no longer has: named, with the setting.
        DetailStore s2;
        assert(s2.open_read_only(d.c_str(), 2, 0) == -3);
        assert(s2.last_error().find("tier2_detail_max_mb") != std::string::npos);
        s2.close();
    }
    rmrf(d);
}

int main() {
    test_codec_roundtrip();
    test_codec_packing_and_strings();
    test_codec_filters();
    test_codec_damage();
    test_aggregator();
    test_pools();
    test_jails();
    test_jails_racct();
    test_jails_net();
    test_datasets();
    test_gpus();
    test_zpools();
    test_spaces();
    test_store_off_and_args();
    test_store_and_query();
    test_store_multi_record_ticks();
    test_store_step_back();
    test_store_damaged_stretch();
    test_store_error();
    test_store_from_detail();
    test_ring_check_detail();
    test_read_only();
    std::printf("test_detail_store: OK\n");
    return 0;
}
