// SPDX-License-Identifier: BSD-3-Clause
#include "core/codec.h"
#include "core/endian.h"
#include "core/sample.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace budyk;

static Sample make_sample() {
    Sample s{};
    s.timestamp_nanos        = 0x0123456789ABCDEFULL;
    s.level                  = Level::L3;
    s.cpu.total_percent      = 73.125;
    s.cpu.count              = 8;
    s.mem.total              = 16ULL * 1024 * 1024 * 1024;
    s.mem.available          = 4ULL  * 1024 * 1024 * 1024;
    s.mem.available_percent  = 25.0;
    s.swap.total             = 2ULL  * 1024 * 1024 * 1024;
    s.swap.used              = 512ULL * 1024 * 1024;
    s.swap.used_percent      = 25.0;
    s.load.avg_1m            = 0.75;
    s.load.avg_5m            = 1.25;
    s.load.avg_15m           = 2.5;
    s.disk.read_bytes_per_sec  = 123ULL * 1024 * 1024;
    s.disk.write_bytes_per_sec =  45ULL * 1024 * 1024;
    s.disk.device_count        = 3;
    s.net.rx_bytes_per_sec     = 987654321ULL;
    s.net.tx_bytes_per_sec     = 123456789ULL;
    s.net.interface_count      = 2;
    s.proc.total               = 423;
    s.proc.running             = 7;
    s.entropy.available_bits   = 256;
    s.entropy.present          = true;
    s.self_.rss_bytes          = 32ULL * 1024 * 1024;
    s.self_.peak_rss_bytes     = 64ULL * 1024 * 1024;
    s.self_.cpu_user_seconds   = 1.234;
    s.self_.cpu_system_seconds = 0.567;
    s.thermal.max_celsius      = 67.5;
    s.thermal.sensor_count     = 4;
    s.thermal.present          = true;
    s.file_watch.events_this_tick = 2;
    s.file_watch.watched_count    = 5;
    s.file_watch.present          = true;
    s.cpu.user_percent         = 50.5;
    s.cpu.system_percent       = 12.25;
    s.cpu.iowait_percent       = 3.0;
    s.cpu.irq_percent          = 1.5;
    s.cpu.steal_percent        = 0.125;
    s.cpu.idle_percent         = 32.625;
    s.proc.sleeping            = 400;
    s.proc.blocked             = 3;
    s.proc.stopped             = 1;
    s.proc.zombie              = 2;
    s.proc.threads             = 1500;
    s.tcp.established          = 120;
    s.tcp.time_wait            = 33;
    s.tcp.active_opens_per_sec = 1.5;
    s.tcp.passive_opens_per_sec = 2.5;
    s.tcp.retransmits_per_sec  = 0.75;
    s.tcp.in_segments_per_sec  = 1000.5;
    s.tcp.out_segments_per_sec = 900.25;
    s.tcp.in_errors_per_sec    = 0.0625;
    s.tcp.present              = true;
    s.udp.in_datagrams_per_sec  = 40.0;
    s.udp.out_datagrams_per_sec = 41.0;
    s.udp.no_port_per_sec       = 0.5;
    s.udp.in_errors_per_sec     = 0.25;
    s.udp.present               = true;
    s.icmp.in_msgs_per_sec          = 3.5;
    s.icmp.out_msgs_per_sec         = 2.25;
    s.icmp.in_errors_per_sec        = 0.125;
    s.icmp.in_dest_unreachs_per_sec = 1.0;
    s.icmp.present                  = true;
    s.fs.count                  = 4;
    s.fs.max_used_percent       = 88.5;
    s.fs.max_inodes_used_percent = 12.0;
    s.fs.present                = true;
    s.clock.offset_ms           = -1.25;
    s.clock.max_error_ms        = 16.5;
    s.clock.synced              = true;
    s.clock.present             = true;
    s.cgroup.memory_limit             = 512ULL * 1024 * 1024;
    s.cgroup.memory_used              = 384ULL * 1024 * 1024;
    s.cgroup.memory_available         = 128ULL * 1024 * 1024;
    s.cgroup.memory_available_percent = 25.0;
    s.cgroup.cpu_limit                = 1.5;
    s.cgroup.cpu_percent              = 66.5;
    s.cgroup.cpu_throttled_percent    = 12.25;
    s.cgroup.oom_kills                = 3;
    s.cgroup.memory_limited           = true;
    s.cgroup.cpu_limited              = true;
    s.cgroup.present                  = true;
    s.zfs.arc_size           = 6ULL << 30;
    s.zfs.arc_target         = 7ULL << 30;
    s.zfs.arc_min            = 1ULL << 30;
    s.zfs.arc_max            = 12ULL << 30;
    s.zfs.arc_hits_per_sec   = 1234.5;
    s.zfs.arc_misses_per_sec = 56.25;
    s.zfs.arc_hit_percent    = 95.640625;
    s.zfs.l2_size            = 100ULL << 30;
    s.zfs.l2_hits_per_sec    = 12.5;
    s.zfs.l2_misses_per_sec  = 43.75;
    s.zfs.pools              = 3;
    s.zfs.pools_unhealthy    = 1;
    s.zfs.datasets            = 17;
    s.zfs.read_bytes_per_sec  = 123456789;
    s.zfs.write_bytes_per_sec = 987654321ULL << 4;
    s.zfs.reads_per_sec       = 321.5;
    s.zfs.writes_per_sec      = 12.0625;
    s.zfs.arc_data_size             = 4ULL << 30;
    s.zfs.arc_metadata_size         = 1ULL << 30;
    s.zfs.arc_compress_ratio        = 1.875;
    s.zfs.arc_demand_hits_per_sec   = 1000.25;
    s.zfs.arc_demand_misses_per_sec = 50.125;
    s.zfs.arc_demand_hit_percent    = 95.25;
    s.zfs.arc_throttles_per_sec     = 0.375;
    s.zfs.l2_device_size            = 60ULL << 30;
    s.zfs.l2_read_bytes_per_sec     = 7654321;
    s.zfs.l2_write_bytes_per_sec    = 1234567;
    s.zfs.l2_errors                 = 11;
    s.zfs.present            = true;
    s.jails.count            = 5;
    s.jails.vnet             = 2;
    s.jails.processes        = 321;
    s.jails.cpu_percent      = 37.125;
    s.jails.rss_bytes        = 3ULL << 30;
    s.jails.present          = true;
    s.gpu.count              = 8;
    s.gpu.max_util_percent   = 97.5;
    s.gpu.max_memory_percent = 88.0625;
    s.gpu.max_celsius        = 81.0;
    s.gpu.power_watts        = 2345.75;
    s.gpu.memory_total       = 192ULL << 30;
    s.gpu.memory_used        = 150ULL << 30;
    s.gpu.present            = true;
    s.zpool.count                     = 3;
    s.zpool.disks                     = 14;
    s.zpool.disks_unhealthy           = 2;
    s.zpool.max_used_percent          = 81.25;
    s.zpool.max_fragmentation_percent = 37.0;
    s.zpool.size                      = 90ULL << 40;
    s.zpool.allocated                 = 60ULL << 40;
    s.zpool.free                      = 30ULL << 40;
    s.zpool.read_bytes_per_sec        = 123456789;
    s.zpool.write_bytes_per_sec       = 987654321;
    s.zpool.reads_per_sec             = 1500.5;
    s.zpool.writes_per_sec            = 2500.25;
    s.zpool.errors                    = 17;
    s.zpool.dataset_count             = 41;
    s.zpool.max_dataset_used_percent  = 99.5;
    s.zpool.used_by_snapshots         = 7ULL << 40;
    s.zpool.datasets_read             = true;
    s.zpool.present                   = true;
    s.groups                    = kGroupsAll & ~kGroupThermal;
    s.uptime_seconds         = 123456.789;
    return s;
}

static bool bitwise_eq(double a, double b) {
    return std::memcmp(&a, &b, sizeof(double)) == 0;
}

static void assert_samples_equal(const Sample& a, const Sample& b) {
    assert(a.timestamp_nanos == b.timestamp_nanos);
    assert(a.level == b.level);
    assert(bitwise_eq(a.cpu.total_percent, b.cpu.total_percent));
    assert(a.cpu.count == b.cpu.count);
    assert(a.mem.total == b.mem.total);
    assert(a.mem.available == b.mem.available);
    assert(bitwise_eq(a.mem.available_percent, b.mem.available_percent));
    assert(a.swap.total == b.swap.total);
    assert(a.swap.used == b.swap.used);
    assert(bitwise_eq(a.swap.used_percent, b.swap.used_percent));
    assert(bitwise_eq(a.load.avg_1m,  b.load.avg_1m));
    assert(bitwise_eq(a.load.avg_5m,  b.load.avg_5m));
    assert(bitwise_eq(a.load.avg_15m, b.load.avg_15m));
    assert(a.disk.read_bytes_per_sec  == b.disk.read_bytes_per_sec);
    assert(a.disk.write_bytes_per_sec == b.disk.write_bytes_per_sec);
    assert(a.disk.device_count        == b.disk.device_count);
    assert(a.net.rx_bytes_per_sec     == b.net.rx_bytes_per_sec);
    assert(a.net.tx_bytes_per_sec     == b.net.tx_bytes_per_sec);
    assert(a.net.interface_count      == b.net.interface_count);
    assert(a.proc.total               == b.proc.total);
    assert(a.proc.running             == b.proc.running);
    assert(a.entropy.available_bits   == b.entropy.available_bits);
    assert(a.entropy.present          == b.entropy.present);
    assert(a.self_.rss_bytes          == b.self_.rss_bytes);
    assert(a.self_.peak_rss_bytes     == b.self_.peak_rss_bytes);
    assert(bitwise_eq(a.self_.cpu_user_seconds,   b.self_.cpu_user_seconds));
    assert(bitwise_eq(a.self_.cpu_system_seconds, b.self_.cpu_system_seconds));
    assert(bitwise_eq(a.thermal.max_celsius, b.thermal.max_celsius));
    assert(a.thermal.sensor_count == b.thermal.sensor_count);
    assert(a.thermal.present == b.thermal.present);
    assert(a.file_watch.events_this_tick == b.file_watch.events_this_tick);
    assert(a.file_watch.watched_count    == b.file_watch.watched_count);
    assert(a.file_watch.present          == b.file_watch.present);
    assert(bitwise_eq(a.cpu.user_percent,   b.cpu.user_percent));
    assert(bitwise_eq(a.cpu.system_percent, b.cpu.system_percent));
    assert(bitwise_eq(a.cpu.iowait_percent, b.cpu.iowait_percent));
    assert(bitwise_eq(a.cpu.irq_percent,    b.cpu.irq_percent));
    assert(bitwise_eq(a.cpu.steal_percent,  b.cpu.steal_percent));
    assert(bitwise_eq(a.cpu.idle_percent,   b.cpu.idle_percent));
    assert(a.proc.sleeping == b.proc.sleeping && a.proc.blocked == b.proc.blocked);
    assert(a.proc.stopped  == b.proc.stopped  && a.proc.zombie  == b.proc.zombie);
    assert(a.proc.threads  == b.proc.threads);
    assert(a.tcp.established == b.tcp.established && a.tcp.time_wait == b.tcp.time_wait);
    assert(bitwise_eq(a.tcp.active_opens_per_sec,  b.tcp.active_opens_per_sec));
    assert(bitwise_eq(a.tcp.passive_opens_per_sec, b.tcp.passive_opens_per_sec));
    assert(bitwise_eq(a.tcp.retransmits_per_sec,   b.tcp.retransmits_per_sec));
    assert(bitwise_eq(a.tcp.in_segments_per_sec,   b.tcp.in_segments_per_sec));
    assert(bitwise_eq(a.tcp.out_segments_per_sec,  b.tcp.out_segments_per_sec));
    assert(bitwise_eq(a.tcp.in_errors_per_sec,     b.tcp.in_errors_per_sec));
    assert(a.tcp.present == b.tcp.present);
    assert(bitwise_eq(a.udp.in_datagrams_per_sec,  b.udp.in_datagrams_per_sec));
    assert(bitwise_eq(a.udp.out_datagrams_per_sec, b.udp.out_datagrams_per_sec));
    assert(bitwise_eq(a.udp.no_port_per_sec,       b.udp.no_port_per_sec));
    assert(bitwise_eq(a.udp.in_errors_per_sec,     b.udp.in_errors_per_sec));
    assert(a.udp.present == b.udp.present);
    assert(bitwise_eq(a.icmp.in_msgs_per_sec,          b.icmp.in_msgs_per_sec));
    assert(bitwise_eq(a.icmp.out_msgs_per_sec,         b.icmp.out_msgs_per_sec));
    assert(bitwise_eq(a.icmp.in_errors_per_sec,        b.icmp.in_errors_per_sec));
    assert(bitwise_eq(a.icmp.in_dest_unreachs_per_sec, b.icmp.in_dest_unreachs_per_sec));
    assert(a.icmp.present == b.icmp.present);
    assert(a.cgroup.memory_limit     == b.cgroup.memory_limit);
    assert(a.cgroup.memory_used      == b.cgroup.memory_used);
    assert(a.cgroup.memory_available == b.cgroup.memory_available);
    assert(bitwise_eq(a.cgroup.memory_available_percent, b.cgroup.memory_available_percent));
    assert(bitwise_eq(a.cgroup.cpu_limit,             b.cgroup.cpu_limit));
    assert(bitwise_eq(a.cgroup.cpu_percent,           b.cgroup.cpu_percent));
    assert(bitwise_eq(a.cgroup.cpu_throttled_percent, b.cgroup.cpu_throttled_percent));
    assert(a.cgroup.oom_kills      == b.cgroup.oom_kills);
    assert(a.cgroup.memory_limited == b.cgroup.memory_limited);
    assert(a.cgroup.cpu_limited    == b.cgroup.cpu_limited);
    assert(a.cgroup.present        == b.cgroup.present);
    assert(a.zfs.arc_size   == b.zfs.arc_size   && a.zfs.arc_target == b.zfs.arc_target);
    assert(a.zfs.arc_min    == b.zfs.arc_min    && a.zfs.arc_max    == b.zfs.arc_max);
    assert(bitwise_eq(a.zfs.arc_hits_per_sec,   b.zfs.arc_hits_per_sec));
    assert(bitwise_eq(a.zfs.arc_misses_per_sec, b.zfs.arc_misses_per_sec));
    assert(bitwise_eq(a.zfs.arc_hit_percent,    b.zfs.arc_hit_percent));
    assert(a.zfs.l2_size == b.zfs.l2_size);
    assert(bitwise_eq(a.zfs.l2_hits_per_sec,   b.zfs.l2_hits_per_sec));
    assert(bitwise_eq(a.zfs.l2_misses_per_sec, b.zfs.l2_misses_per_sec));
    assert(a.zfs.pools == b.zfs.pools && a.zfs.pools_unhealthy == b.zfs.pools_unhealthy);
    assert(a.zfs.datasets == b.zfs.datasets);
    assert(a.zfs.read_bytes_per_sec  == b.zfs.read_bytes_per_sec);
    assert(a.zfs.write_bytes_per_sec == b.zfs.write_bytes_per_sec);
    assert(bitwise_eq(a.zfs.reads_per_sec,  b.zfs.reads_per_sec));
    assert(bitwise_eq(a.zfs.writes_per_sec, b.zfs.writes_per_sec));
    assert(a.zfs.arc_data_size == b.zfs.arc_data_size);
    assert(a.zfs.arc_metadata_size == b.zfs.arc_metadata_size);
    assert(bitwise_eq(a.zfs.arc_compress_ratio, b.zfs.arc_compress_ratio));
    assert(bitwise_eq(a.zfs.arc_demand_hits_per_sec, b.zfs.arc_demand_hits_per_sec));
    assert(bitwise_eq(a.zfs.arc_demand_misses_per_sec, b.zfs.arc_demand_misses_per_sec));
    assert(bitwise_eq(a.zfs.arc_demand_hit_percent, b.zfs.arc_demand_hit_percent));
    assert(bitwise_eq(a.zfs.arc_throttles_per_sec, b.zfs.arc_throttles_per_sec));
    assert(a.zfs.l2_device_size == b.zfs.l2_device_size);
    assert(a.zfs.l2_read_bytes_per_sec == b.zfs.l2_read_bytes_per_sec);
    assert(a.zfs.l2_write_bytes_per_sec == b.zfs.l2_write_bytes_per_sec);
    assert(a.zfs.l2_errors == b.zfs.l2_errors);
    assert(a.zfs.present == b.zfs.present);
    assert(a.jails.count == b.jails.count && a.jails.vnet == b.jails.vnet);
    assert(a.jails.processes == b.jails.processes && a.jails.rss_bytes == b.jails.rss_bytes);
    assert(bitwise_eq(a.jails.cpu_percent, b.jails.cpu_percent));
    assert(a.jails.present == b.jails.present);
    assert(a.gpu.count == b.gpu.count && a.gpu.present == b.gpu.present);
    assert(bitwise_eq(a.gpu.max_util_percent,   b.gpu.max_util_percent));
    assert(bitwise_eq(a.gpu.max_memory_percent, b.gpu.max_memory_percent));
    assert(bitwise_eq(a.gpu.max_celsius, b.gpu.max_celsius));
    assert(bitwise_eq(a.gpu.power_watts, b.gpu.power_watts));
    assert(a.gpu.memory_total == b.gpu.memory_total && a.gpu.memory_used == b.gpu.memory_used);
    assert(a.zpool.count == b.zpool.count && a.zpool.present == b.zpool.present);
    assert(a.zpool.disks == b.zpool.disks && a.zpool.disks_unhealthy == b.zpool.disks_unhealthy);
    assert(bitwise_eq(a.zpool.max_used_percent, b.zpool.max_used_percent));
    assert(bitwise_eq(a.zpool.max_fragmentation_percent, b.zpool.max_fragmentation_percent));
    assert(a.zpool.size == b.zpool.size && a.zpool.allocated == b.zpool.allocated);
    assert(a.zpool.free == b.zpool.free && a.zpool.errors == b.zpool.errors);
    assert(a.zpool.read_bytes_per_sec == b.zpool.read_bytes_per_sec);
    assert(a.zpool.write_bytes_per_sec == b.zpool.write_bytes_per_sec);
    assert(bitwise_eq(a.zpool.reads_per_sec, b.zpool.reads_per_sec));
    assert(bitwise_eq(a.zpool.writes_per_sec, b.zpool.writes_per_sec));
    assert(a.zpool.dataset_count == b.zpool.dataset_count && a.zpool.datasets_read == b.zpool.datasets_read);
    assert(bitwise_eq(a.zpool.max_dataset_used_percent, b.zpool.max_dataset_used_percent));
    assert(a.zpool.used_by_snapshots == b.zpool.used_by_snapshots);
    assert(a.fs.count == b.fs.count && a.fs.present == b.fs.present);
    assert(bitwise_eq(a.fs.max_used_percent,        b.fs.max_used_percent));
    assert(bitwise_eq(a.fs.max_inodes_used_percent, b.fs.max_inodes_used_percent));
    assert(bitwise_eq(a.clock.offset_ms,    b.clock.offset_ms));
    assert(bitwise_eq(a.clock.max_error_ms, b.clock.max_error_ms));
    assert(a.clock.synced == b.clock.synced && a.clock.present == b.clock.present);
    assert(a.groups == b.groups);
    assert(bitwise_eq(a.uptime_seconds, b.uptime_seconds));
}

int main() {
    const size_t enc_size = sample_max_encoded_size();

    // 1. Roundtrip — populated struct
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t  len = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &len) == 0);
        assert(len == enc_size);

        Sample out{};
        assert(sample_decode(buf, len, &out) == 0);
        assert_samples_equal(in, out);
    }

    // 2. Roundtrip — zero-initialised (except level, which must be 1..3)
    {
        Sample in{};
        in.level = Level::L1;
        uint8_t buf[2048] = {0};
        size_t  len = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &len) == 0);
        Sample out{};
        assert(sample_decode(buf, len, &out) == 0);
        assert_samples_equal(in, out);
    }

    // 3. Roundtrip — extreme values
    {
        Sample in{};
        in.level             = Level::L2;
        in.timestamp_nanos   = UINT64_MAX;
        in.cpu.count         = UINT32_MAX;
        in.cpu.total_percent = 99.9999;
        in.mem.total         = UINT64_MAX;
        in.load.avg_1m       = 1e300;
        in.load.avg_5m       = -1e-300;
        in.uptime_seconds    = 0.0;
        uint8_t buf[2048] = {0};
        size_t  len = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &len) == 0);
        Sample out{};
        assert(sample_decode(buf, len, &out) == 0);
        assert_samples_equal(in, out);
    }

    // 4. Buffer too small
    {
        Sample in = make_sample();
        uint8_t tiny[8] = {0};
        size_t len = 0;
        assert(sample_encode(&in, tiny, sizeof(tiny), &len) != 0);
    }

    // 5. Corrupt magic — rejected
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t len = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &len) == 0);
        buf[0] ^= 0xFF;
        Sample out{};
        assert(sample_decode(buf, len, &out) != 0);
    }

    // 6. Unsupported version — rejected
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t len = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &len) == 0);
        buf[8] = 0xEE; // version byte
        Sample out{};
        assert(sample_decode(buf, len, &out) != 0);
    }

    // 7. Level range. Level is at offset 8+4+4+8 = 24. Custom-level ids
    //    (kFirstCustomLevel..kMaxLevelId) decode; 0 and above-max don't.
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t len = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &len) == 0);
        Sample out{};
        buf[24] = kFirstCustomLevel;
        assert(sample_decode(buf, len, &out) == 0);
        assert(static_cast<uint8_t>(out.level) == kFirstCustomLevel);
        buf[24] = kMaxLevelId;
        assert(sample_decode(buf, len, &out) == 0);
        assert(static_cast<uint8_t>(out.level) == kMaxLevelId);
        buf[24] = kMaxLevelId + 1;
        assert(sample_decode(buf, len, &out) != 0);
        buf[24] = 0;
        assert(sample_decode(buf, len, &out) != 0);
    }

    // 8. Null arguments — all rejected cleanly
    {
        Sample in{};
        in.level = Level::L1;
        uint8_t buf[2048] = {0};
        size_t  len = 0;
        assert(sample_encode(nullptr, buf, sizeof(buf), &len) != 0);
        assert(sample_encode(&in, nullptr, sizeof(buf), &len) != 0);
        assert(sample_encode(&in, buf, sizeof(buf), nullptr) != 0);
        Sample out{};
        assert(sample_decode(nullptr, 10, &out) != 0);
        assert(sample_decode(buf, 0, &out)      != 0);
        assert(sample_decode(buf, 10, nullptr)  != 0);
    }

    // 9. Short buffer on decode — rejected
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t  len = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &len) == 0);
        Sample out{};
        assert(sample_decode(buf, len - 1, &out) != 0);
    }

    // 10. Encoding is deterministic — same input ⇒ identical bytes
    {
        Sample in = make_sample();
        uint8_t a[2048] = {0}, b[2048] = {0};
        size_t la = 0, lb = 0;
        assert(sample_encode(&in, a, sizeof(a), &la) == 0);
        assert(sample_encode(&in, b, sizeof(b), &lb) == 0);
        assert(la == lb);
        assert(std::memcmp(a, b, la) == 0);
    }

    // 11. v1 backward compat — a hand-rolled v1 record (128 bytes, version=1)
    //     decodes successfully, with disk/net fields zeroed out.
    {
        constexpr size_t kV1Size = 128;
        uint8_t buf[kV1Size] = {0};
        uint8_t* p = buf;
        const uint8_t magic[8] = {'B','D','Y','K','S','M','P','L'};
        std::memcpy(p, magic, 8); p += 8;
        uint32_t ver = 1; std::memcpy(p, &ver, 4); p += 4;     // version = 1
        p += 4;                                                 // flags
        uint64_t ts = 0x0102030405060708ULL; std::memcpy(p, &ts, 8); p += 8;
        *p++ = 2;                                               // level = L2
        p += 7;                                                 // pad
        double cpu_pct = 55.5; std::memcpy(p, &cpu_pct, 8); p += 8;
        uint32_t cpu_ct = 4; std::memcpy(p, &cpu_ct, 4); p += 4;
        p += 4;                                                 // pad
        uint64_t mt = 1ULL << 30; std::memcpy(p, &mt, 8); p += 8;
        uint64_t ma = 1ULL << 29; std::memcpy(p, &ma, 8); p += 8;
        double mp = 50.0; std::memcpy(p, &mp, 8); p += 8;
        // Swap + load + uptime — leave zeros, they're valid.
        (void)p;

        Sample out{};
        int rc = sample_decode(buf, kV1Size, &out);
        assert(rc == 0);
        assert(out.timestamp_nanos == 0x0102030405060708ULL);
        assert(out.level == Level::L2);
        assert(out.cpu.count == 4);
        assert(bitwise_eq(out.cpu.total_percent, 55.5));
        assert(out.mem.total     == (1ULL << 30));
        assert(out.mem.available == (1ULL << 29));
        // Disk + net must be zeroed — v1 carried no such data.
        assert(out.disk.read_bytes_per_sec  == 0);
        assert(out.disk.write_bytes_per_sec == 0);
        assert(out.disk.device_count        == 0);
        assert(out.net.rx_bytes_per_sec     == 0);
        assert(out.net.tx_bytes_per_sec     == 0);
        assert(out.net.interface_count      == 0);
        assert(out.proc.total               == 0);
        assert(out.entropy.available_bits   == 0);
        assert(out.entropy.present          == false);
        assert(out.groups == (kGroupCpu | kGroupMem | kGroupSwap | kGroupLoad | kGroupUptime));
    }

    // 11b. v2 backward compat — a hand-rolled v2 record (176 bytes,
    //      version=2) decodes successfully; proc + entropy zeroed.
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 2;                            // version 4 → 2
        constexpr size_t kV2Size = 176;
        Sample out{};
        assert(sample_decode(buf, kV2Size, &out) == 0);
        assert(out.proc.total           == 0);
        assert(out.proc.running         == 0);
        assert(out.entropy.available_bits == 0);
        assert(out.entropy.present      == false);
        assert(out.disk.device_count    == in.disk.device_count);
        assert(out.net.interface_count  == in.net.interface_count);
        // groups says what a v2 record held: proc, entropy and the rest
        // were claimed, and their zeros read as readings.
        assert(out.groups == (kGroupCpu | kGroupMem | kGroupSwap | kGroupLoad | kGroupUptime |
                              kGroupDisk | kGroupNet));
    }

    // 11c. v3 backward compat — version=3, length 184. Proc parsed,
    //      entropy + self zeroed.
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 3;                            // version 5 → 3
        constexpr size_t kV3Size = 184;
        Sample out{};
        assert(sample_decode(buf, kV3Size, &out) == 0);
        assert(out.proc.total             == in.proc.total);
        assert(out.proc.running           == in.proc.running);
        assert(out.entropy.available_bits == 0);
        assert(out.entropy.present        == false);
        assert(out.self_.rss_bytes        == 0);
        assert(out.self_.peak_rss_bytes   == 0);
    }

    // 11d. v4 backward compat — version=4, length 192. Entropy parsed,
    //      self + thermal zeroed.
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 4;                            // version 6 → 4
        constexpr size_t kV4Size = 192;
        Sample out{};
        assert(sample_decode(buf, kV4Size, &out) == 0);
        assert(out.entropy.available_bits == in.entropy.available_bits);
        assert(out.entropy.present        == in.entropy.present);
        assert(out.self_.rss_bytes        == 0);
        assert(out.self_.peak_rss_bytes   == 0);
        assert(out.thermal.sensor_count   == 0);
        assert(out.thermal.present        == false);
    }

    // 11e. v5 backward compat — version=5, length 224. Self parsed,
    //      thermal zeroed.
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 5;                            // version 7 → 5
        constexpr size_t kV5Size = 224;
        Sample out{};
        assert(sample_decode(buf, kV5Size, &out) == 0);
        assert(out.self_.rss_bytes        == in.self_.rss_bytes);
        assert(out.self_.peak_rss_bytes   == in.self_.peak_rss_bytes);
        assert(out.thermal.sensor_count   == 0);
        assert(out.thermal.present        == false);
    }

    // 11f. v6 backward compat — version=6, length 240. Thermal parsed,
    //      file_watch zeroed.
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 6;                            // version 8 → 6
        constexpr size_t kV6Size = 240;
        Sample out{};
        assert(sample_decode(buf, kV6Size, &out) == 0);
        assert(out.thermal.sensor_count        == in.thermal.sensor_count);
        assert(out.thermal.present             == in.thermal.present);
        assert(out.file_watch.events_this_tick == 0);
        assert(out.file_watch.watched_count    == 0);
        assert(out.file_watch.present          == false);
        assert(out.groups == (kGroupsV7 & ~uint32_t(kGroupFileWatch)));
    }

    // 11g. v7 backward compat (budyk 0.6) — version=7, length 256. The
    //      v7 fields parsed; what v8 adds is zero, with no present flag,
    //      and groups says what a v7 record carried. One byte short of
    //      v17 is rejected.
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        assert(full == 1024 && buf[8] == 17);
        Sample out{};
        assert(sample_decode(buf, full - 1, &out) != 0);
        buf[8] = 7;                            // version 17 → 7
        constexpr size_t kV7Size = 256;
        out.tcp.present = true;
        out.proc.zombie = 99;
        assert(sample_decode(buf, kV7Size, &out) == 0);
        assert(out.file_watch.watched_count == in.file_watch.watched_count);
        assert(out.proc.total == in.proc.total && out.proc.zombie == 0 && out.proc.threads == 0);
        assert(out.cpu.user_percent == 0.0 && out.cpu.idle_percent == 0.0);
        assert(!out.tcp.present && !out.udp.present && !out.fs.present && !out.clock.present);
        assert(out.tcp.established == 0 && out.fs.max_used_percent == 0.0);
        assert(out.groups == kGroupsV7);
        assert(!out.icmp.present && out.icmp.in_msgs_per_sec == 0.0);
        buf[8] = 18;                           // a version from the future
        assert(sample_decode(buf, full, &out) != 0);
    }

    // 11h. v8 backward compat (budyk 0.7) — version=8, length 488: all of
    //      v8 parsed, the groups as stored; ICMP, which v9 adds, zero
    //      (and not in groups: v8 never set that bit). One byte short of
    //      v8 is rejected.
    {
        Sample in = make_sample();
        in.groups = kGroupsAll & ~uint32_t(kGroupIcmp) & ~uint32_t(kGroupThermal);
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 8;                            // version 17 → 8
        constexpr size_t kV8Size = 488;
        Sample out{};
        out.icmp.present = true;
        out.icmp.in_msgs_per_sec = 7.0;
        assert(sample_decode(buf, kV8Size - 1, &out) != 0);
        assert(sample_decode(buf, kV8Size, &out) == 0);
        assert(out.groups == in.groups && out.clock.present && out.udp.present);
        assert(bitwise_eq(out.clock.offset_ms, in.clock.offset_ms));
        assert(!out.icmp.present && out.icmp.in_msgs_per_sec == 0.0);
    }

    // 11i. v9 backward compat (budyk 0.8.6 to 0.8.12) — version=9, length
    //      528: all of v9 parsed, ICMP included, the groups as stored; the
    //      cgroup, which v10 adds, zero (and not in groups: v9 never set
    //      that bit). One byte short of v9 is rejected.
    {
        Sample in = make_sample();
        in.groups = kGroupsAll & ~uint32_t(kGroupCgroup) & ~uint32_t(kGroupZfs);
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 9;                            // version 17 → 9
        constexpr size_t kV9Size = 528;
        Sample out{};
        out.cgroup.present      = true;
        out.cgroup.memory_limit = 7;
        assert(sample_decode(buf, kV9Size - 1, &out) != 0);
        assert(sample_decode(buf, kV9Size, &out) == 0);
        assert(out.groups == in.groups && out.icmp.present);
        assert(bitwise_eq(out.icmp.in_msgs_per_sec, in.icmp.in_msgs_per_sec));
        assert(!out.cgroup.present && out.cgroup.memory_limit == 0 && out.cgroup.cpu_limit == 0.0);
    }

    // 11j. v10 backward compat (budyk 0.8.13 to 0.8.17) — version=10,
    //      length 592: all of v10 parsed, the cgroup included, the groups
    //      as stored; ZFS, which v11 adds, zero (and not in groups: v10
    //      never set that bit). One byte short of v10 is rejected.
    {
        Sample in = make_sample();
        in.groups = kGroupsAll & ~uint32_t(kGroupZfs);
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 10;                           // version 17 → 10
        constexpr size_t kV10Size = 592;
        Sample out{};
        out.zfs.present  = true;
        out.zfs.arc_size = 7;
        out.zfs.pools    = 7;
        assert(sample_decode(buf, kV10Size - 1, &out) != 0);
        assert(sample_decode(buf, kV10Size, &out) == 0);
        assert(out.groups == in.groups && out.cgroup.present);
        assert(out.cgroup.memory_limit == in.cgroup.memory_limit);
        assert(bitwise_eq(out.cgroup.cpu_throttled_percent, in.cgroup.cpu_throttled_percent));
        assert(!out.zfs.present && out.zfs.arc_size == 0 && out.zfs.pools == 0);
        assert(out.zfs.arc_hit_percent == 0.0);
    }

    // 11k. v11 backward compat (budyk 0.8.18) — version=11, length 688:
    //      all of v11 parsed, the zfs group included, the groups as
    //      stored; the jails, which v12 adds, zero (and not in groups:
    //      v11 never set that bit). One byte short of v11 is rejected.
    {
        Sample in = make_sample();
        in.groups = kGroupsAll & ~uint32_t(kGroupJails);
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 11;                           // version 17 → 11
        constexpr size_t kV11Size = 688;
        Sample out{};
        out.jails.present     = true;
        out.jails.count       = 7;
        out.jails.cpu_percent = 7.0;
        assert(sample_decode(buf, kV11Size - 1, &out) != 0);
        assert(sample_decode(buf, kV11Size, &out) == 0);
        assert(out.groups == in.groups && out.zfs.present);
        assert(out.zfs.arc_size == in.zfs.arc_size && out.zfs.pools == in.zfs.pools);
        assert(!out.jails.present && out.jails.count == 0 && out.jails.processes == 0);
        assert(out.jails.cpu_percent == 0.0 && out.jails.rss_bytes == 0);
    }

    // 11l. v12 backward compat (budyk 0.8.19 and 0.8.20) — version=12,
    //      length 720: all of v12 parsed, the jails included, the groups
    //      as stored; the datasets' I/O, which v13 appends to the zfs
    //      group, zero. One byte short of v12 is rejected.
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 12;                           // version 17 → 12
        constexpr size_t kV12Size = 720;
        Sample out{};
        out.zfs.datasets           = 7;
        out.zfs.read_bytes_per_sec = 7;
        out.zfs.writes_per_sec     = 7.0;
        assert(sample_decode(buf, kV12Size - 1, &out) != 0);
        assert(sample_decode(buf, kV12Size, &out) == 0);
        assert(out.groups == in.groups && out.zfs.present && out.jails.present);
        assert(out.zfs.pools == in.zfs.pools && out.jails.count == in.jails.count);
        assert(out.jails.rss_bytes == in.jails.rss_bytes);
        assert(out.zfs.datasets == 0 && out.zfs.read_bytes_per_sec == 0);
        assert(out.zfs.write_bytes_per_sec == 0);
        assert(out.zfs.reads_per_sec == 0.0 && out.zfs.writes_per_sec == 0.0);
    }

    // 11m. v13 backward compat (budyk 0.8.21 and 0.8.22) — version=13,
    //      length 760: all of v13 parsed, the datasets' I/O included, the
    //      groups as stored; the GPUs, which v14 adds, zero (and not in
    //      groups: v13 never set that bit). One byte short of v13 is
    //      rejected.
    {
        Sample in = make_sample();
        in.groups = kGroupsAll & ~uint32_t(kGroupGpu);
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 13;                           // version 17 → 13
        constexpr size_t kV13Size = 760;
        Sample out{};
        out.gpu.present     = true;
        out.gpu.count       = 7;
        out.gpu.max_celsius = 7.0;
        out.gpu.memory_used = 7;
        assert(sample_decode(buf, kV13Size - 1, &out) != 0);
        assert(sample_decode(buf, kV13Size, &out) == 0);
        assert(out.groups == in.groups && out.zfs.present && out.jails.present);
        assert(out.zfs.datasets == in.zfs.datasets && out.zfs.write_bytes_per_sec == in.zfs.write_bytes_per_sec);
        assert(bitwise_eq(out.zfs.writes_per_sec, in.zfs.writes_per_sec));
        assert(!out.gpu.present && out.gpu.count == 0 && out.gpu.max_util_percent == 0.0);
        assert(out.gpu.max_celsius == 0.0 && out.gpu.memory_total == 0 && out.gpu.memory_used == 0);
    }

    // 11n. v14 backward compat (budyk 0.8.23) — version=14, length 816:
    //      all of v14 parsed, the GPUs included, the groups as stored;
    //      what v15 adds to the zfs group is zero. One byte short of v14
    //      is rejected.
    {
        Sample in = make_sample();
        in.groups = kGroupsAll;
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 14;                           // version 17 → 14
        constexpr size_t kV14Size = 816;
        Sample out = in;
        assert(sample_decode(buf, kV14Size - 1, &out) != 0);
        assert(sample_decode(buf, kV14Size, &out) == 0);
        assert(out.groups == in.groups && out.zfs.present && out.gpu.present == in.gpu.present);
        assert(out.gpu.memory_used == in.gpu.memory_used && out.zfs.datasets == in.zfs.datasets);
        assert(out.zfs.arc_data_size == 0 && out.zfs.arc_metadata_size == 0);
        assert(out.zfs.arc_compress_ratio == 0.0 && out.zfs.arc_demand_hits_per_sec == 0.0);
        assert(out.zfs.arc_demand_misses_per_sec == 0.0 && out.zfs.arc_demand_hit_percent == 0.0);
        assert(out.zfs.arc_throttles_per_sec == 0.0 && out.zfs.l2_device_size == 0);
        assert(out.zfs.l2_read_bytes_per_sec == 0 && out.zfs.l2_write_bytes_per_sec == 0);
        assert(out.zfs.l2_errors == 0);
    }

    // 11o. v15 backward compat — version=15, length 904: all of v15
    //      parsed, what it added to the zfs group included, the groups as
    //      stored; the pools of zpool(8)'s, which v16 adds, zero. One byte
    //      short of v15 is rejected.
    {
        Sample in = make_sample();
        in.groups = kGroupsAll & ~uint32_t(kGroupZpool);
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 15;                           // version 17 → 15
        constexpr size_t kV15Size = 904;
        Sample out = in;
        assert(sample_decode(buf, kV15Size - 1, &out) != 0);
        assert(sample_decode(buf, kV15Size, &out) == 0);
        assert(out.groups == in.groups && out.gpu.present && out.gpu.count == in.gpu.count);
        assert(out.zfs.l2_errors == in.zfs.l2_errors && out.zfs.arc_data_size == in.zfs.arc_data_size);
        assert(!out.zpool.present && out.zpool.count == 0 && out.zpool.disks == 0);
        assert(out.zpool.max_used_percent == 0.0 && out.zpool.size == 0 && out.zpool.free == 0);
        assert(out.zpool.write_bytes_per_sec == 0 && out.zpool.writes_per_sec == 0.0);
        assert(out.zpool.errors == 0 && out.zpool.disks_unhealthy == 0);
    }

    // 11p. v16 backward compat — version=16, length 1000: all of v16
    //      parsed; the datasets' space, which v17 adds, not read. One byte
    //      short of v16 is rejected.
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t  full = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &full) == 0);
        buf[8] = 16;                           // version 17 → 16
        constexpr size_t kV16Size = 1000;
        Sample out = in;
        assert(sample_decode(buf, kV16Size - 1, &out) != 0);
        assert(sample_decode(buf, kV16Size, &out) == 0);
        assert(out.zpool.present && out.zpool.count == in.zpool.count && out.zpool.errors == in.zpool.errors);
        assert(!out.zpool.datasets_read && out.zpool.dataset_count == 0);
        assert(out.zpool.max_dataset_used_percent == 0.0 && out.zpool.used_by_snapshots == 0);
    }

    // 12. v3 with length that truncates the proc tail — rejected.
    {
        Sample in = make_sample();
        uint8_t buf[2048] = {0};
        size_t  len = 0;
        assert(sample_encode(&in, buf, sizeof(buf), &len) == 0);
        // Feed decode a length that's smaller than the v2 encoded size
        // but bigger than the v1 floor — the version byte says v2, so
        // the tail must be present.
        Sample out{};
        assert(sample_decode(buf, len - 1, &out) != 0);
    }

    // Z. core/endian.h, shared by this codec, the record framing and the
    //    ring header: fixed little-endian byte layout, unaligned access,
    //    round trip.
    {
        uint8_t buf[13] = {0};
        le_put_u32(buf + 1, 0x11223344u);
        assert(buf[1] == 0x44 && buf[2] == 0x33 && buf[3] == 0x22 && buf[4] == 0x11);
        assert(le_get_u32(buf + 1) == 0x11223344u);
        le_put_u64(buf + 5, 0x0102030405060708ull);
        assert(buf[5] == 0x08 && buf[12] == 0x01);
        assert(le_get_u64(buf + 5) == 0x0102030405060708ull);
        assert(buf[0] == 0);                       // neighbours untouched
    }

    std::printf("test_codec: PASS (%zu bytes/record)\n", enc_size);
    return 0;
}
