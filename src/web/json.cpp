// SPDX-License-Identifier: BSD-3-Clause
#include "web/json.h"

#include "core/json_text.h"
#include "core/metric_set.h"

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

namespace budyk {

namespace {

// Append a number to `out`. Doubles are formatted with %.6g (round-trip
// for the precision metrics carry) up to a million; from there a whole
// number is written whole and the rest with 15 digits: %.6g wrote an
// uptime of 17280042 s as 1.728e+07, 42 s short, and past 115 days the
// minute the clients showed could be off by one. NaN / Inf collapse to
// 0 because JSON has no representation for them and the daemon never
// produces them in well-formed metric paths anyway.
void append_uint(std::string* out, uint64_t v) {
    char buf[32];
    int n = std::snprintf(buf, sizeof(buf), "%llu",
                          static_cast<unsigned long long>(v));
    if (n > 0) out->append(buf, static_cast<size_t>(n));
}
void append_int(std::string* out, int64_t v) {
    char buf[32];
    int n = std::snprintf(buf, sizeof(buf), "%lld",
                          static_cast<long long>(v));
    if (n > 0) out->append(buf, static_cast<size_t>(n));
}
void append_double(std::string* out, double v) {
    if (!std::isfinite(v)) v = 0.0;
    char buf[40];
    int n;
    if (std::fabs(v) < 1e6) {
        n = std::snprintf(buf, sizeof(buf), "%.6g", v);
    } else if (v == std::floor(v) && std::fabs(v) < 1e15) {
        n = std::snprintf(buf, sizeof(buf), "%.0f", v);
    } else {
        n = std::snprintf(buf, sizeof(buf), "%.15g", v);
    }
    if (n > 0) out->append(buf, static_cast<size_t>(n));
}

void append_kv_double(std::string* out, const char* key, double v) {
    out->push_back('"'); out->append(key); out->append("\":");
    append_double(out, v);
}
void append_kv_uint(std::string* out, const char* key, uint64_t v) {
    out->push_back('"'); out->append(key); out->append("\":");
    append_uint(out, v);
}
void append_kv_int(std::string* out, const char* key, int64_t v) {
    out->push_back('"'); out->append(key); out->append("\":");
    append_int(out, v);
}
void append_kv_str(std::string* out, const char* key, const char* v) {
    out->push_back('"'); out->append(key); out->append("\":\"");
    out->append(json_escape(v));
    out->push_back('"');
}

// "racct":null, or "racct":{"memoryuse":N,...,"limits":{"memoryuse":N,...}}:
// a jail's usage of each resource, and the limits it has.
void append_racct(std::string* out, const budyk_jail_c& x) {
    if (x.has_racct == 0) {
        out->append("\"racct\":null");
        return;
    }
    out->append("\"racct\":{");
    for (int i = 0; i < BUDYK_RACCT_COUNT; ++i) {
        append_kv_uint(out, budyk_racct_name(i), x.racct[i]);
        out->push_back(',');
    }
    out->append("\"limits\":{");
    bool first = true;
    for (int i = 0; i < BUDYK_RACCT_COUNT; ++i) {
        if (x.racct_limit[i] == BUDYK_RACCT_NO_LIMIT) continue;
        if (!first) out->push_back(',');
        first = false;
        append_kv_uint(out, budyk_racct_name(i), x.racct_limit[i]);
    }
    out->append("}}");
}

// "net":null, or the rates of a VNET jail's network stack.
void append_jail_net(std::string* out, const budyk_jail_c& x) {
    if (x.has_net == 0) {
        out->append("\"net\":null");
        return;
    }
    out->append("\"net\":{");
    append_kv_uint  (out, "rx_bytes_per_sec",   x.rx_bytes_per_sec);   out->push_back(',');
    append_kv_uint  (out, "tx_bytes_per_sec",   x.tx_bytes_per_sec);   out->push_back(',');
    append_kv_double(out, "rx_packets_per_sec", x.rx_packets_per_sec); out->push_back(',');
    append_kv_double(out, "tx_packets_per_sec", x.tx_packets_per_sec);
    out->push_back('}');
}

// "key":["name",...], — the name of each bit of `bits` up to `last`.
void append_names(std::string* out, const char* key, uint32_t bits,
                  const char* (*name_of)(uint32_t), uint32_t last) {
    out->push_back('"'); out->append(key); out->append("\":[");
    bool first = true;
    for (uint32_t bit = 1; bit <= last; bit <<= 1) {
        const char* name = (bits & bit) != 0 ? name_of(bit) : nullptr;
        if (name == nullptr) continue;
        if (!first) out->push_back(',');
        first = false;
        out->push_back('"'); out->append(name); out->push_back('"');
    }
    out->append("],");
}

} // namespace

std::string sample_to_json(const Sample& s) {
    std::string out;
    out.reserve(1024);
    out.push_back('{');

    append_kv_uint(&out, "ts",    s.timestamp_nanos);                 out.push_back(',');
    append_kv_int (&out, "level", static_cast<int64_t>(s.level));     out.push_back(',');
    // Only on a record folded from finer samples (/api/range); live
    // samples never carry it.
    if (s.folded) out.append("\"folded\":true,");
    // The groups this sample has; the others are zeros, not readings.
    // "baseline" (live samples only, when there is one): those read for
    // the first time in a row, a rate from the next tick.
    append_names(&out, "groups", s.groups, metric_group_name, kGroupsAll);
    if (s.baseline != 0) append_names(&out, "baseline", s.baseline, metric_group_name, kGroupsAll);

    out.append("\"cpu\":{");
    append_kv_double(&out, "total_percent",  s.cpu.total_percent);    out.push_back(',');
    append_kv_uint  (&out, "count",          s.cpu.count);            out.push_back(',');
    append_kv_double(&out, "user_percent",   s.cpu.user_percent);     out.push_back(',');
    append_kv_double(&out, "system_percent", s.cpu.system_percent);   out.push_back(',');
    append_kv_double(&out, "iowait_percent", s.cpu.iowait_percent);   out.push_back(',');
    append_kv_double(&out, "irq_percent",    s.cpu.irq_percent);      out.push_back(',');
    append_kv_double(&out, "steal_percent",  s.cpu.steal_percent);    out.push_back(',');
    append_kv_double(&out, "idle_percent",   s.cpu.idle_percent);
    out.append("},");

    out.append("\"mem\":{");
    append_kv_uint  (&out, "total",             s.mem.total);             out.push_back(',');
    append_kv_uint  (&out, "available",         s.mem.available);         out.push_back(',');
    append_kv_double(&out, "available_percent", s.mem.available_percent);
    out.append("},");

    out.append("\"swap\":{");
    append_kv_uint  (&out, "total",        s.swap.total);             out.push_back(',');
    append_kv_uint  (&out, "used",         s.swap.used);              out.push_back(',');
    append_kv_double(&out, "used_percent", s.swap.used_percent);
    out.append("},");

    out.append("\"load\":{");
    append_kv_double(&out, "avg_1m",  s.load.avg_1m);                 out.push_back(',');
    append_kv_double(&out, "avg_5m",  s.load.avg_5m);                 out.push_back(',');
    append_kv_double(&out, "avg_15m", s.load.avg_15m);
    out.append("},");

    out.append("\"disk\":{");
    append_kv_uint(&out, "read_bytes_per_sec",  s.disk.read_bytes_per_sec);  out.push_back(',');
    append_kv_uint(&out, "write_bytes_per_sec", s.disk.write_bytes_per_sec); out.push_back(',');
    append_kv_uint(&out, "device_count",        s.disk.device_count);
    out.append("},");

    out.append("\"net\":{");
    append_kv_uint(&out, "rx_bytes_per_sec", s.net.rx_bytes_per_sec); out.push_back(',');
    append_kv_uint(&out, "tx_bytes_per_sec", s.net.tx_bytes_per_sec); out.push_back(',');
    append_kv_uint(&out, "interface_count",  s.net.interface_count);
    out.append("},");

    out.append("\"proc\":{");
    append_kv_uint(&out, "total",    s.proc.total);    out.push_back(',');
    append_kv_uint(&out, "running",  s.proc.running);  out.push_back(',');
    append_kv_uint(&out, "sleeping", s.proc.sleeping); out.push_back(',');
    append_kv_uint(&out, "blocked",  s.proc.blocked);  out.push_back(',');
    append_kv_uint(&out, "stopped",  s.proc.stopped);  out.push_back(',');
    append_kv_uint(&out, "zombie",   s.proc.zombie);   out.push_back(',');
    append_kv_uint(&out, "threads",  s.proc.threads);
    out.append("},");

    out.append("\"entropy\":{");
    append_kv_uint(&out, "available_bits", s.entropy.available_bits);
    out.push_back(',');
    out.append("\"present\":");
    out.append(s.entropy.present ? "true" : "false");
    out.append("},");

    out.append("\"self\":{");
    append_kv_uint  (&out, "rss_bytes",          s.self_.rss_bytes);          out.push_back(',');
    append_kv_uint  (&out, "peak_rss_bytes",     s.self_.peak_rss_bytes);     out.push_back(',');
    append_kv_double(&out, "cpu_user_seconds",   s.self_.cpu_user_seconds);   out.push_back(',');
    append_kv_double(&out, "cpu_system_seconds", s.self_.cpu_system_seconds);
    out.append("},");

    out.append("\"thermal\":{");
    append_kv_double(&out, "max_celsius",  s.thermal.max_celsius); out.push_back(',');
    append_kv_uint  (&out, "sensor_count", s.thermal.sensor_count); out.push_back(',');
    out.append("\"present\":");
    out.append(s.thermal.present ? "true" : "false");
    out.append("},");

    out.append("\"file_watch\":{");
    append_kv_uint(&out, "events_this_tick", s.file_watch.events_this_tick);
    out.push_back(',');
    append_kv_uint(&out, "watched_count",    s.file_watch.watched_count);
    out.push_back(',');
    out.append("\"present\":");
    out.append(s.file_watch.present ? "true" : "false");
    out.append("},");

    out.append("\"tcp\":{");
    append_kv_uint  (&out, "established",           s.tcp.established);           out.push_back(',');
    append_kv_uint  (&out, "time_wait",             s.tcp.time_wait);             out.push_back(',');
    append_kv_double(&out, "active_opens_per_sec",  s.tcp.active_opens_per_sec);  out.push_back(',');
    append_kv_double(&out, "passive_opens_per_sec", s.tcp.passive_opens_per_sec); out.push_back(',');
    append_kv_double(&out, "retransmits_per_sec",   s.tcp.retransmits_per_sec);   out.push_back(',');
    append_kv_double(&out, "in_segments_per_sec",   s.tcp.in_segments_per_sec);   out.push_back(',');
    append_kv_double(&out, "out_segments_per_sec",  s.tcp.out_segments_per_sec);  out.push_back(',');
    append_kv_double(&out, "in_errors_per_sec",     s.tcp.in_errors_per_sec);     out.push_back(',');
    out.append("\"present\":");
    out.append(s.tcp.present ? "true" : "false");
    out.append("},");

    out.append("\"udp\":{");
    append_kv_double(&out, "in_datagrams_per_sec",  s.udp.in_datagrams_per_sec);  out.push_back(',');
    append_kv_double(&out, "out_datagrams_per_sec", s.udp.out_datagrams_per_sec); out.push_back(',');
    append_kv_double(&out, "no_port_per_sec",       s.udp.no_port_per_sec);       out.push_back(',');
    append_kv_double(&out, "in_errors_per_sec",     s.udp.in_errors_per_sec);     out.push_back(',');
    out.append("\"present\":");
    out.append(s.udp.present ? "true" : "false");
    out.append("},");

    out.append("\"icmp\":{");
    append_kv_double(&out, "in_msgs_per_sec",          s.icmp.in_msgs_per_sec);          out.push_back(',');
    append_kv_double(&out, "out_msgs_per_sec",         s.icmp.out_msgs_per_sec);         out.push_back(',');
    append_kv_double(&out, "in_errors_per_sec",        s.icmp.in_errors_per_sec);        out.push_back(',');
    append_kv_double(&out, "in_dest_unreachs_per_sec", s.icmp.in_dest_unreachs_per_sec); out.push_back(',');
    out.append("\"present\":");
    out.append(s.icmp.present ? "true" : "false");
    out.append("},");

    out.append("\"fs\":{");
    append_kv_uint  (&out, "count",                   s.fs.count);                   out.push_back(',');
    append_kv_double(&out, "max_used_percent",        s.fs.max_used_percent);        out.push_back(',');
    append_kv_double(&out, "max_inodes_used_percent", s.fs.max_inodes_used_percent); out.push_back(',');
    out.append("\"present\":");
    out.append(s.fs.present ? "true" : "false");
    out.append("},");

    out.append("\"clock\":{");
    append_kv_double(&out, "offset_ms",    s.clock.offset_ms);    out.push_back(',');
    append_kv_double(&out, "max_error_ms", s.clock.max_error_ms); out.push_back(',');
    out.append("\"synced\":");
    out.append(s.clock.synced ? "true" : "false");
    out.append(",\"present\":");
    out.append(s.clock.present ? "true" : "false");
    out.append("},");

    out.append("\"cgroup\":{");
    append_kv_uint  (&out, "memory_limit",             s.cgroup.memory_limit);             out.push_back(',');
    append_kv_uint  (&out, "memory_used",              s.cgroup.memory_used);              out.push_back(',');
    append_kv_uint  (&out, "memory_available",         s.cgroup.memory_available);         out.push_back(',');
    append_kv_double(&out, "memory_available_percent", s.cgroup.memory_available_percent); out.push_back(',');
    append_kv_double(&out, "cpu_limit",                s.cgroup.cpu_limit);                out.push_back(',');
    append_kv_double(&out, "cpu_percent",              s.cgroup.cpu_percent);              out.push_back(',');
    append_kv_double(&out, "cpu_throttled_percent",    s.cgroup.cpu_throttled_percent);    out.push_back(',');
    append_kv_uint  (&out, "oom_kills",                s.cgroup.oom_kills);                out.push_back(',');
    out.append("\"memory_limited\":");
    out.append(s.cgroup.memory_limited ? "true" : "false");
    out.append(",\"cpu_limited\":");
    out.append(s.cgroup.cpu_limited ? "true" : "false");
    out.append(",\"present\":");
    out.append(s.cgroup.present ? "true" : "false");
    out.append("},");

    out.append("\"zfs\":{");
    append_kv_uint  (&out, "arc_size",           s.zfs.arc_size);           out.push_back(',');
    append_kv_uint  (&out, "arc_target",         s.zfs.arc_target);         out.push_back(',');
    append_kv_uint  (&out, "arc_min",            s.zfs.arc_min);            out.push_back(',');
    append_kv_uint  (&out, "arc_max",            s.zfs.arc_max);            out.push_back(',');
    append_kv_double(&out, "arc_hits_per_sec",   s.zfs.arc_hits_per_sec);   out.push_back(',');
    append_kv_double(&out, "arc_misses_per_sec", s.zfs.arc_misses_per_sec); out.push_back(',');
    append_kv_double(&out, "arc_hit_percent",    s.zfs.arc_hit_percent);    out.push_back(',');
    append_kv_uint  (&out, "l2_size",            s.zfs.l2_size);            out.push_back(',');
    append_kv_double(&out, "l2_hits_per_sec",    s.zfs.l2_hits_per_sec);    out.push_back(',');
    append_kv_double(&out, "l2_misses_per_sec",  s.zfs.l2_misses_per_sec);  out.push_back(',');
    append_kv_uint  (&out, "pools",              s.zfs.pools);              out.push_back(',');
    append_kv_uint  (&out, "pools_unhealthy",    s.zfs.pools_unhealthy);    out.push_back(',');
    append_kv_uint  (&out, "datasets",           s.zfs.datasets);           out.push_back(',');
    append_kv_uint  (&out, "read_bytes_per_sec", s.zfs.read_bytes_per_sec); out.push_back(',');
    append_kv_uint  (&out, "write_bytes_per_sec", s.zfs.write_bytes_per_sec); out.push_back(',');
    append_kv_double(&out, "reads_per_sec",      s.zfs.reads_per_sec);      out.push_back(',');
    append_kv_double(&out, "writes_per_sec",     s.zfs.writes_per_sec);     out.push_back(',');
    append_kv_uint  (&out, "arc_data_size", s.zfs.arc_data_size);
    out.push_back(',');
    append_kv_uint  (&out, "arc_metadata_size", s.zfs.arc_metadata_size);
    out.push_back(',');
    append_kv_double(&out, "arc_compress_ratio", s.zfs.arc_compress_ratio);
    out.push_back(',');
    append_kv_double(&out, "arc_demand_hits_per_sec", s.zfs.arc_demand_hits_per_sec);
    out.push_back(',');
    append_kv_double(&out, "arc_demand_misses_per_sec", s.zfs.arc_demand_misses_per_sec);
    out.push_back(',');
    append_kv_double(&out, "arc_demand_hit_percent", s.zfs.arc_demand_hit_percent);
    out.push_back(',');
    append_kv_double(&out, "arc_throttles_per_sec", s.zfs.arc_throttles_per_sec);
    out.push_back(',');
    append_kv_uint  (&out, "l2_device_size", s.zfs.l2_device_size);
    out.push_back(',');
    append_kv_uint  (&out, "l2_read_bytes_per_sec", s.zfs.l2_read_bytes_per_sec);
    out.push_back(',');
    append_kv_uint  (&out, "l2_write_bytes_per_sec", s.zfs.l2_write_bytes_per_sec);
    out.push_back(',');
    append_kv_uint  (&out, "l2_errors", s.zfs.l2_errors);
    out.append(",\"present\":");
    out.append(s.zfs.present ? "true" : "false");
    out.append("},");

    out.append("\"jails\":{");
    append_kv_uint  (&out, "count",       s.jails.count);       out.push_back(',');
    append_kv_uint  (&out, "vnet",        s.jails.vnet);        out.push_back(',');
    append_kv_uint  (&out, "processes",   s.jails.processes);   out.push_back(',');
    append_kv_double(&out, "cpu_percent", s.jails.cpu_percent); out.push_back(',');
    append_kv_uint  (&out, "rss_bytes",   s.jails.rss_bytes);
    out.append(",\"present\":");
    out.append(s.jails.present ? "true" : "false");
    out.append("},");

    out.append("\"gpu\":{");
    append_kv_uint  (&out, "count",              s.gpu.count);              out.push_back(',');
    append_kv_double(&out, "max_util_percent",   s.gpu.max_util_percent);   out.push_back(',');
    append_kv_double(&out, "max_memory_percent", s.gpu.max_memory_percent); out.push_back(',');
    append_kv_double(&out, "max_celsius",        s.gpu.max_celsius);        out.push_back(',');
    append_kv_double(&out, "power_watts",        s.gpu.power_watts);        out.push_back(',');
    append_kv_uint  (&out, "memory_total",       s.gpu.memory_total);       out.push_back(',');
    append_kv_uint  (&out, "memory_used",        s.gpu.memory_used);
    out.append(",\"present\":");
    out.append(s.gpu.present ? "true" : "false");
    out.append("},");

    out.append("\"zpool\":{");
    append_kv_uint  (&out, "count",                     s.zpool.count);                     out.push_back(',');
    append_kv_uint  (&out, "disks",                     s.zpool.disks);                     out.push_back(',');
    append_kv_uint  (&out, "disks_unhealthy",           s.zpool.disks_unhealthy);           out.push_back(',');
    append_kv_double(&out, "max_used_percent",          s.zpool.max_used_percent);          out.push_back(',');
    append_kv_double(&out, "max_fragmentation_percent", s.zpool.max_fragmentation_percent); out.push_back(',');
    append_kv_uint  (&out, "size",                      s.zpool.size);                      out.push_back(',');
    append_kv_uint  (&out, "allocated",                 s.zpool.allocated);                 out.push_back(',');
    append_kv_uint  (&out, "free",                      s.zpool.free);                      out.push_back(',');
    append_kv_uint  (&out, "read_bytes_per_sec",        s.zpool.read_bytes_per_sec);        out.push_back(',');
    append_kv_uint  (&out, "write_bytes_per_sec",       s.zpool.write_bytes_per_sec);       out.push_back(',');
    append_kv_double(&out, "reads_per_sec",             s.zpool.reads_per_sec);             out.push_back(',');
    append_kv_double(&out, "writes_per_sec",            s.zpool.writes_per_sec);            out.push_back(',');
    append_kv_uint  (&out, "errors",                    s.zpool.errors);                    out.push_back(',');
    if (s.zpool.datasets_read) {
        append_kv_uint  (&out, "dataset_count",            s.zpool.dataset_count);            out.push_back(',');
        append_kv_double(&out, "max_dataset_used_percent", s.zpool.max_dataset_used_percent); out.push_back(',');
        append_kv_uint  (&out, "used_by_snapshots",        s.zpool.used_by_snapshots);
    } else {
        out.append("\"dataset_count\":null,\"max_dataset_used_percent\":null,\"used_by_snapshots\":null");
    }
    out.append(",\"present\":");
    out.append(s.zpool.present ? "true" : "false");
    out.append("},");

    append_kv_double(&out, "uptime_seconds", s.uptime_seconds);
    out.push_back('}');
    return out;
}

namespace {

void append_null(std::string* out, const char* key) {
    out->append("\"").append(key).append("\":null");
}

// A dataset's space; "quota" null for none.
void append_space(std::string* out, const budyk_dataset_space_c& x) {
    out->push_back('{');
    append_kv_str   (out, "name", x.name);
    out->append(x.volume != 0 ? ",\"volume\":true," : ",\"volume\":false,");
    append_kv_uint  (out, "used",              x.used);                         out->push_back(',');
    append_kv_uint  (out, "available",         x.available);                    out->push_back(',');
    append_kv_double(out, "used_percent",      budyk_dataset_used_percent(&x)); out->push_back(',');
    append_kv_uint  (out, "referenced",        x.referenced);                   out->push_back(',');
    append_kv_uint  (out, "used_by_snapshots", x.used_by_snapshots);            out->push_back(',');
    if (x.quota != 0) append_kv_uint(out, "quota", x.quota); else append_null(out, "quota");
    out->push_back('}');
}

// A pool as zpool(8) reads it; null for what it does not tell.
void append_zpool(std::string* out, const budyk_zpool_c& x) {
    const bool space = (x.found & BUDYK_ZPOOL_SPACE) != 0, vdevs = (x.found & BUDYK_ZPOOL_VDEVS) != 0;
    const auto uint = [&](const char* key, bool has, uint64_t v) {
        out->push_back(',');
        if (has) append_kv_uint(out, key, v); else append_null(out, key);
    };
    const auto real = [&](const char* key, bool has, double v) {
        out->push_back(',');
        if (has) append_kv_double(out, key, v); else append_null(out, key);
    };
    out->push_back('{');
    append_kv_str(out, "name", x.name); out->push_back(',');
    append_kv_str(out, "state", x.state);
    uint("size",                  space, x.size);
    uint("allocated",             space, x.allocated);
    uint("free",                  space, x.free);
    real("used_percent",          space, budyk_zpool_used_percent(&x));
    real("fragmentation_percent", (x.found & BUDYK_ZPOOL_FRAG) != 0, x.fragmentation_percent);
    uint("disks",                 vdevs, x.disks);
    uint("disks_unhealthy",       vdevs, x.disks_unhealthy);
    uint("read_bytes_per_sec",    vdevs, x.read_bytes_per_sec);
    uint("write_bytes_per_sec",   vdevs, x.write_bytes_per_sec);
    real("reads_per_sec",         vdevs, x.reads_per_sec);
    real("writes_per_sec",        vdevs, x.writes_per_sec);
    uint("errors",                vdevs, x.errors);
    out->push_back('}');
}

// A vdev; "allocated" null for one inside another.
void append_vdev(std::string* out, const budyk_vdev_c& x) {
    out->push_back('{');
    append_kv_str (out, "name",  x.name);  out->push_back(',');
    append_kv_str (out, "state", x.state); out->push_back(',');
    append_kv_uint(out, "depth", x.depth);
    out->append(x.leaf != 0 ? ",\"leaf\":true," : ",\"leaf\":false,");
    append_kv_uint(out, "size",  x.size);  out->push_back(',');
    if (x.depth == 0) append_kv_uint(out, "allocated", x.allocated); else append_null(out, "allocated");
    out->push_back(',');
    append_kv_uint  (out, "read_bytes_per_sec",  x.read_bytes_per_sec);  out->push_back(',');
    append_kv_uint  (out, "write_bytes_per_sec", x.write_bytes_per_sec); out->push_back(',');
    append_kv_double(out, "reads_per_sec",       x.reads_per_sec);       out->push_back(',');
    append_kv_double(out, "writes_per_sec",      x.writes_per_sec);      out->push_back(',');
    append_kv_uint  (out, "read_errors",         x.read_errors);         out->push_back(',');
    append_kv_uint  (out, "write_errors",        x.write_errors);        out->push_back(',');
    append_kv_uint  (out, "checksum_errors",     x.checksum_errors);
    out->push_back('}');
}

// A GPU; null for a value it does not report.
void append_gpu(std::string* out, const budyk_gpu_c& x) {
    const auto value = [&](const char* key, uint32_t bit, double v) {
        out->push_back(',');
        if ((x.found & bit) != 0) append_kv_double(out, key, v);
        else out->append("\"").append(key).append("\":null");
    };
    const auto bytes = [&](const char* key, uint64_t v) {
        out->push_back(',');
        if ((x.found & BUDYK_GPU_MEMORY) != 0) append_kv_uint(out, key, v);
        else out->append("\"").append(key).append("\":null");
    };
    out->push_back('{');
    append_kv_uint(out, "index", x.index); out->push_back(',');
    append_kv_str (out, "name",  x.name);  out->push_back(',');
    append_kv_str (out, "uuid",  x.uuid);
    value("util_percent",      BUDYK_GPU_UTIL,        x.util_percent);
    bytes("memory_total",      x.memory_total);
    bytes("memory_used",       x.memory_used);
    value("memory_percent",    BUDYK_GPU_MEMORY,      budyk_gpu_memory_percent(&x));
    value("celsius",           BUDYK_GPU_CELSIUS,     x.celsius);
    value("power_watts",       BUDYK_GPU_POWER,       x.power_watts);
    value("power_limit_watts", BUDYK_GPU_POWER_LIMIT, x.power_limit_watts);
    value("fan_percent",       BUDYK_GPU_FAN,         x.fan_percent);
    out->push_back('}');
}

} // namespace

void append_detail_lists(std::string* out_p, const DetailLists& l) {
    std::string& out = *out_p;
    out.append("\"cores\":[");
    for (size_t i = 0; i < l.ncores; ++i) {
        const budyk_core_c& c = l.cores[i];
        if (i > 0) out.push_back(',');
        out.push_back('{');
        append_kv_uint  (&out, "id",             c.id);             out.push_back(',');
        append_kv_double(&out, "total_percent",  c.total_percent);  out.push_back(',');
        append_kv_double(&out, "user_percent",   c.user_percent);   out.push_back(',');
        append_kv_double(&out, "system_percent", c.system_percent); out.push_back(',');
        append_kv_double(&out, "iowait_percent", c.iowait_percent); out.push_back(',');
        append_kv_double(&out, "irq_percent",    c.irq_percent);    out.push_back(',');
        append_kv_double(&out, "steal_percent",  c.steal_percent);  out.push_back(',');
        append_kv_double(&out, "idle_percent",   c.idle_percent);
        out.push_back('}');
    }
    out.append("],\"disks\":[");
    for (size_t i = 0; i < l.ndisks; ++i) {
        const budyk_disk_dev_c& x = l.disks[i];
        if (i > 0) out.push_back(',');
        out.push_back('{');
        append_kv_str   (&out, "name",                x.name);                out.push_back(',');
        append_kv_uint  (&out, "read_bytes_per_sec",  x.read_bytes_per_sec);  out.push_back(',');
        append_kv_uint  (&out, "write_bytes_per_sec", x.write_bytes_per_sec); out.push_back(',');
        append_kv_double(&out, "reads_per_sec",       x.reads_per_sec);       out.push_back(',');
        append_kv_double(&out, "writes_per_sec",      x.writes_per_sec);      out.push_back(',');
        append_kv_double(&out, "busy_percent",        x.busy_percent);
        out.push_back('}');
    }
    out.append("],\"interfaces\":[");
    for (size_t i = 0; i < l.nifaces; ++i) {
        const budyk_iface_c& x = l.ifaces[i];
        if (i > 0) out.push_back(',');
        out.push_back('{');
        append_kv_str   (&out, "name",               x.name);               out.push_back(',');
        append_kv_uint  (&out, "rx_bytes_per_sec",   x.rx_bytes_per_sec);   out.push_back(',');
        append_kv_uint  (&out, "tx_bytes_per_sec",   x.tx_bytes_per_sec);   out.push_back(',');
        append_kv_double(&out, "rx_packets_per_sec", x.rx_packets_per_sec); out.push_back(',');
        append_kv_double(&out, "tx_packets_per_sec", x.tx_packets_per_sec); out.push_back(',');
        append_kv_double(&out, "rx_errors_per_sec",  x.rx_errors_per_sec);  out.push_back(',');
        append_kv_double(&out, "tx_errors_per_sec",  x.tx_errors_per_sec);  out.push_back(',');
        append_kv_double(&out, "rx_drops_per_sec",   x.rx_drops_per_sec);   out.push_back(',');
        out.append(x.up != 0 ? "\"up\":true" : "\"up\":false");
        out.push_back('}');
    }
    out.append("],\"filesystems\":[");
    for (size_t i = 0; i < l.nmounts; ++i) {
        const budyk_mount_c& x = l.mounts[i];
        if (i > 0) out.push_back(',');
        out.push_back('{');
        append_kv_str   (&out, "mount",               x.mount);               out.push_back(',');
        append_kv_str   (&out, "type",                x.type);                out.push_back(',');
        append_kv_str   (&out, "device",              x.device);              out.push_back(',');
        append_kv_uint  (&out, "total_bytes",         x.total_bytes);         out.push_back(',');
        append_kv_uint  (&out, "used_bytes",          x.used_bytes);          out.push_back(',');
        append_kv_uint  (&out, "avail_bytes",         x.avail_bytes);         out.push_back(',');
        append_kv_double(&out, "used_percent",        x.used_percent);        out.push_back(',');
        append_kv_uint  (&out, "inodes_total",        x.inodes_total);        out.push_back(',');
        append_kv_uint  (&out, "inodes_used",         x.inodes_used);         out.push_back(',');
        append_kv_double(&out, "inodes_used_percent", x.inodes_used_percent);
        out.push_back('}');
    }
    out.append("],\"processes\":[");
    for (size_t i = 0; i < l.nprocs; ++i) {
        const budyk_process_c& p = l.procs[i];
        const char state[2] = { p.state, '\0' };
        if (i > 0) out.push_back(',');
        out.push_back('{');
        append_kv_int   (&out, "pid",         p.pid);          out.push_back(',');
        append_kv_str   (&out, "name",        p.name);         out.push_back(',');
        append_kv_str   (&out, "state",       state);          out.push_back(',');
        append_kv_uint  (&out, "threads",     p.threads);      out.push_back(',');
        append_kv_double(&out, "cpu_percent", p.cpu_percent);  out.push_back(',');
        append_kv_uint  (&out, "rss_bytes",   p.rss_bytes);
        out.push_back('}');
    }
    out.append("],\"pools\":[");
    for (size_t i = 0; i < l.npools; ++i) {
        const budyk_pool_c& x = l.pools[i];
        if (i > 0) out.push_back(',');
        out.push_back('{');
        append_kv_str(&out, "name",  x.name);  out.push_back(',');
        append_kv_str(&out, "state", x.state);
        out.push_back('}');
    }
    out.append("],\"jails\":[");
    for (size_t i = 0; i < l.njails; ++i) {
        const budyk_jail_c& x = l.jails[i];
        if (i > 0) out.push_back(',');
        out.push_back('{');
        append_kv_uint  (&out, "jid",         x.jid);         out.push_back(',');
        append_kv_str   (&out, "name",        x.name);        out.push_back(',');
        append_kv_str   (&out, "hostname",    x.hostname);    out.push_back(',');
        append_kv_str   (&out, "path",        x.path);        out.push_back(',');
        out.append(x.vnet != 0 ? "\"vnet\":true," : "\"vnet\":false,");
        append_kv_uint  (&out, "processes",   x.processes);   out.push_back(',');
        append_kv_double(&out, "cpu_percent", x.cpu_percent); out.push_back(',');
        append_kv_uint  (&out, "rss_bytes",   x.rss_bytes);   out.push_back(',');
        append_racct    (&out, x);                            out.push_back(',');
        append_jail_net (&out, x);
        out.push_back('}');
    }
    out.append("],\"datasets\":[");
    for (size_t i = 0; i < l.ndatasets; ++i) {
        const budyk_dataset_c& x = l.datasets[i];
        if (i > 0) out.push_back(',');
        out.push_back('{');
        append_kv_str   (&out, "name",                x.name);                out.push_back(',');
        append_kv_uint  (&out, "read_bytes_per_sec",  x.read_bytes_per_sec);  out.push_back(',');
        append_kv_uint  (&out, "write_bytes_per_sec", x.write_bytes_per_sec); out.push_back(',');
        append_kv_double(&out, "reads_per_sec",       x.reads_per_sec);       out.push_back(',');
        append_kv_double(&out, "writes_per_sec",      x.writes_per_sec);
        out.push_back('}');
    }
    out.append("],\"gpus\":[");
    for (size_t i = 0; i < l.ngpus; ++i) {
        if (i > 0) out.push_back(',');
        append_gpu(&out, l.gpus[i]);
    }
    out.append("],\"zpools\":[");
    for (size_t i = 0; i < l.nzpools; ++i) {
        if (i > 0) out.push_back(',');
        append_zpool(&out, l.zpools[i]);
    }
    out.append("],\"vdevs\":[");
    for (size_t i = 0; i < l.nvdevs; ++i) {
        if (i > 0) out.push_back(',');
        append_vdev(&out, l.vdevs[i]);
    }
    out.append("],\"dataset_space\":[");
    for (size_t i = 0; i < l.nspaces; ++i) {
        if (i > 0) out.push_back(',');
        append_space(&out, l.spaces[i]);
    }
    out.push_back(']');
}

std::string detail_to_json(const budyk_detail_c& d) {
    std::string out;
    out.reserve(256 + d.ncores * 160 + (d.ndisks + d.nifaces) * 200 + d.nmounts * 320 +
                d.nprocs * 160 + d.npools * 80 + d.njails * 400 + d.ndatasets * 200 +
                d.ngpus * 300 + d.nzpools * 400 + d.nvdevs * 320 + d.nspaces * 260);
    out.push_back('{');
    append_names(&out, "collected", d.collected, metric_detail_name, kDetailAll);
    if (d.baseline != 0) append_names(&out, "baseline", d.baseline, metric_detail_name, kDetailAll);
    DetailLists l;
    l.cores  = d.cores;  l.ncores  = d.ncores;
    l.disks  = d.disks;  l.ndisks  = d.ndisks;
    l.ifaces = d.ifaces; l.nifaces = d.nifaces;
    l.mounts = d.mounts; l.nmounts = d.nmounts;
    l.procs  = d.procs;  l.nprocs  = d.nprocs;
    l.pools  = d.pools;  l.npools  = d.npools;
    l.jails  = d.jails;  l.njails  = d.njails;
    l.datasets = d.datasets; l.ndatasets = d.ndatasets;
    l.gpus   = d.gpus;   l.ngpus   = d.ngpus;
    l.zpools = d.zpools; l.nzpools = d.nzpools;
    l.vdevs  = d.vdevs;  l.nvdevs  = d.nvdevs;
    l.spaces = d.spaces; l.nspaces = d.nspaces;
    append_detail_lists(&out, l);
    out.push_back('}');
    return out;
}

std::string samples_to_json(const Sample* samples, size_t n, const std::string* detail_json) {
    std::string out;
    out.reserve((n > 0 ? n * 1024 : 64) + (detail_json != nullptr ? detail_json->size() + 16 : 0));
    out.append("{\"count\":");
    append_uint(&out, static_cast<uint64_t>(n));
    out.append(",\"samples\":[");
    for (size_t i = 0; i < n; ++i) {
        if (i > 0) out.push_back(',');
        if (samples == nullptr) break;
        out.append(sample_to_json(samples[i]));
    }
    out.push_back(']');
    if (detail_json != nullptr && !detail_json->empty()) {
        out.append(",\"detail\":");
        out.append(*detail_json);
    }
    out.append("}\n");
    return out;
}

std::string alerts_to_json(const AlertEvent* alerts, size_t n, size_t max_bytes) {
    if (alerts == nullptr) n = 0;
    std::vector<std::string> items(n);
    for (size_t i = 0; i < n; ++i) {
        const AlertEvent& a = alerts[i];
        std::string& one = items[i];
        one.push_back('{');
        append_kv_uint(&one, "ts", a.ts_ns);                        one.push_back(',');
        append_kv_str (&one, "severity", a.severity.c_str());       one.push_back(',');
        append_kv_str (&one, "rule",     a.rule.c_str());           one.push_back(',');
        append_kv_str (&one, "message",  a.message.c_str());
        one.push_back('}');
    }
    // The newest that fit, with room for the rest of the document.
    constexpr size_t kFrame = 64;
    size_t first = n;
    size_t bytes = kFrame;
    while (first > 0 && bytes + items[first - 1].size() + 1 <= max_bytes) {
        bytes += items[first - 1].size() + 1;
        --first;
    }
    std::string out;
    out.reserve(bytes);
    out.append("{\"count\":");
    append_uint(&out, static_cast<uint64_t>(n - first));
    if (first > 0) {
        out.append(",\"omitted\":");
        append_uint(&out, static_cast<uint64_t>(first));
    }
    out.append(",\"alerts\":[");
    for (size_t i = first; i < n; ++i) {
        if (i > first) out.push_back(',');
        out.append(items[i]);
    }
    out.append("]}\n");
    return out;
}

bool json_get_string(const std::string& body, const char* key, std::string* out) {
    if (key == nullptr || out == nullptr) return false;
    std::string needle = "\"";
    needle.append(key);
    needle.append("\"");
    // The key where a key stands: after `{` or `,` and before `:`. The
    // first match anywhere took `{"user":"password","x":"y","password":
    // "abc"}` as password "y" (the key inside the earlier value).
    auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    size_t kpos  = 0;
    size_t colon = std::string::npos;
    while (colon == std::string::npos) {
        kpos = body.find(needle, kpos);
        if (kpos == std::string::npos) return false;
        size_t before = kpos;
        while (before > 0 && blank(body[before - 1])) --before;
        size_t after = kpos + needle.size();
        while (after < body.size() && blank(body[after])) ++after;
        if ((before == 0 || body[before - 1] == '{' || body[before - 1] == ',') &&
            after < body.size() && body[after] == ':') {
            colon = after;
        }
        ++kpos;
    }
    // Only whitespace may sit between the colon and the opening quote;
    // anything else means the value isn't a string.
    size_t open = colon + 1;
    while (open < body.size() &&
           (body[open] == ' ' || body[open] == '\t' ||
            body[open] == '\n' || body[open] == '\r')) {
        ++open;
    }
    if (open >= body.size() || body[open] != '"') return false;
    // The closing quote is the first `"` not preceded by an odd run of
    // backslashes.
    size_t close = open + 1;
    while (close < body.size()) {
        if (body[close] == '\\') { close += 2; continue; }
        if (body[close] == '"')  break;
        ++close;
    }
    if (close >= body.size()) return false;
    *out = json_unescape(body.substr(open + 1, close - open - 1));
    return true;
}

} // namespace budyk
