// SPDX-License-Identifier: BSD-3-Clause
#include "web/prometheus.h"

#include "core/json_text.h"
#include "core/metric_set.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <utility>

namespace budyk {

namespace {

int bit_index(uint32_t bit) {
    int i = 0;
    while (bit > 1u) { bit >>= 1; ++i; }
    return i;
}

std::string num(double v) {
    if (std::isnan(v)) return "NaN";
    if (std::isinf(v)) return v > 0 ? "+Inf" : "-Inf";
    char b[40];
    std::snprintf(b, sizeof(b), "%.15g", v);
    return b;
}

std::string num(uint64_t v) { return std::to_string(v); }

// Seconds since the epoch, to the millisecond.
std::string seconds(uint64_t ns) {
    char b[48];
    std::snprintf(b, sizeof(b), "%" PRIu64 ".%03" PRIu64, ns / 1000000000u,
                  (ns / 1000000u) % 1000u);
    return b;
}

std::string label(const char* key, const std::string& value) {
    std::string out(key);
    out.append("=\"");
    out.append(prom_label_escape(value));
    out.push_back('"');
    return out;
}

bool ends_with(const std::string& s, const char* tail) {
    const size_t n = std::strlen(tail);
    return s.size() > n && s.compare(s.size() - n, n, tail) == 0;
}

// The unit an OpenMetrics family's name ends in (the format wants the
// two to agree); nullptr for a count, or a rate of one.
const char* unit_of(const std::string& family) {
    static const char* const kUnits[] = {
        "_bytes_per_second", "_bytes", "_seconds", "_percent", "_celsius", "_watts", "_bits", "_ratio",
    };
    for (const char* u : kUnits) {
        if (ends_with(family, u)) return u + 1;
    }
    return nullptr;
}

struct Out {
    MetricsFormat format;
    std::string   s;

    explicit Out(MetricsFormat f) : format(f) {}

    // A family's header: the samples of one name go together, after it.
    // `name` is the samples'. `type` is gauge, counter (a name that ends
    // in _total) or info (one that ends in _info): OpenMetrics names
    // those two families without the ending; the text format has no
    // info, a gauge there. `help` has no `\`, `"` or newline.
    void family(const char* name, const char* type, const char* help) {
        if (format == MetricsFormat::Text) {
            s.append("# HELP ").append(name).append(" ").append(help).append("\n");
            s.append("# TYPE ").append(name).append(" ");
            s.append(std::strcmp(type, "info") == 0 ? "gauge" : type).append("\n");
            return;
        }
        std::string family(name);
        const bool  info = std::strcmp(type, "info") == 0;
        if (info || std::strcmp(type, "counter") == 0) {
            const char* const tail = info ? "_info" : "_total";
            if (ends_with(family, tail)) family.resize(family.size() - std::strlen(tail));
        }
        s.append("# TYPE ").append(family).append(" ").append(type).append("\n");
        const char* const unit = info ? nullptr : unit_of(family);
        if (unit != nullptr) s.append("# UNIT ").append(family).append(" ").append(unit).append("\n");
        s.append("# HELP ").append(family).append(" ").append(help).append("\n");
    }
    void sample(const char* name, const std::string& labels, const std::string& value) {
        s.append(name);
        if (!labels.empty()) s.append("{").append(labels).append("}");
        s.append(" ").append(value).append("\n");
    }
    // A family of one unlabelled sample.
    void gauge(const char* name, const char* help, const std::string& value) {
        family(name, "gauge", help);
        sample(name, "", value);
    }
};

// The entities of a list, each with its labels, a name met twice (two
// names that differ only in bytes that are not UTF-8) once: Prometheus
// refuses a whole scrape with a repeated series.
template <class T, class L>
std::vector<std::pair<std::string, const T*>> rows_of(const std::vector<T>& v, L labels_of) {
    std::vector<std::pair<std::string, const T*>> rows;
    std::set<std::string> seen;
    rows.reserve(v.size());
    for (const T& x : v) {
        std::string l = labels_of(x);
        if (!seen.insert(l).second) continue;
        rows.emplace_back(std::move(l), &x);
    }
    return rows;
}

// The part of `s` from `*at` up to the next `sep` outside a quoted
// string; `*at` moves past it, to s.size() after the last.
std::string next_part(const std::string& s, char sep, size_t* at) {
    const size_t from = *at;
    bool quoted = false;
    size_t i = from;
    for (; i < s.size(); ++i) {
        if (quoted && s[i] == '\\') { ++i; continue; }
        if (s[i] == '"') quoted = !quoted;
        else if (s[i] == sep && !quoted) break;
    }
    if (i > s.size()) i = s.size();   // a backslash at the end
    *at = i < s.size() ? i + 1 : i;
    return s.substr(from, i - from);
}

std::string lower_trimmed(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t");
    if (a == std::string::npos) return "";
    std::string out = s.substr(a, s.find_last_not_of(" \t") + 1 - a);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

// A q value (RFC 9110 12.4.2: 0 to 1, up to three decimals) in
// thousandths; 0, not wanted, for anything else.
int quality(const std::string& v) {
    if (v.empty() || v.size() > 5 || (v[0] != '0' && v[0] != '1')) return 0;
    if (v.size() > 1 && v[1] != '.') return 0;
    int out = v[0] == '1' ? 1000 : 0, unit = 100;
    for (size_t i = 2; i < v.size(); ++i, unit /= 10) {
        if (v[i] < '0' || v[i] > '9') return 0;
        out += (v[i] - '0') * unit;
    }
    return out <= 1000 ? out : 0;
}

// One family over a list's rows.
template <class T, class V>
void per_row(Out& o, const char* name, const char* help,
             const std::vector<std::pair<std::string, const T*>>& rows, V value_of) {
    if (rows.empty()) return;
    o.family(name, "gauge", help);
    for (const auto& r : rows) o.sample(name, r.first, value_of(*r.second));
}

} // namespace

void MetricsSnapshot::update(const Sample& s, const budyk_detail_c* d) {
    const uint32_t groups = s.groups & kGroupsAll;
    copy_groups(&latest, s, groups);
    for (uint32_t bit = 1; bit <= kGroupsAll; bit <<= 1) {
        if ((groups & bit) != 0) group_ns[bit_index(bit)] = s.timestamp_nanos;
    }
    level    = static_cast<uint8_t>(s.level);
    level_ns = s.timestamp_nanos;
    if (d == nullptr) return;
    const auto take = [&](uint32_t bit, auto& dst, const auto* src, uint32_t n) {
        if ((d->collected & bit) == 0) return;
        dst.assign(src, src + n);
        list_ns[bit_index(bit)] = s.timestamp_nanos;
    };
    take(kDetailCores,      cores,  d->cores,  d->ncores);
    take(kDetailDisks,      disks,  d->disks,  d->ndisks);
    take(kDetailInterfaces, ifaces, d->ifaces, d->nifaces);
    take(kDetailMounts,     mounts, d->mounts, d->nmounts);
    take(kDetailPools,      pools,  d->pools,  d->npools);
    take(kDetailJails,      jails,  d->jails,  d->njails);
    take(kDetailDatasets,   datasets, d->datasets, d->ndatasets);
    take(kDetailGpus,       gpus,   d->gpus,   d->ngpus);
    take(kDetailZpools,     zpools, d->zpools, d->nzpools);
    take(kDetailVdevs,      vdevs,  d->vdevs,  d->nvdevs);
    take(kDetailSpaces,     spaces, d->spaces, d->nspaces);
}

const char* prometheus_content_type(MetricsFormat format) {
    return format == MetricsFormat::OpenMetrics
               ? "application/openmetrics-text; version=1.0.0; charset=utf-8"
               : "text/plain; version=0.0.4; charset=utf-8";
}

MetricsFormat metrics_format(const std::string& accept) {
    int om = 0;                    // q, in thousandths
    int text = 0, text_rank = 0;   // of the range that names text/plain best
    size_t at = 0;
    while (at < accept.size()) {
        const std::string range = next_part(accept, ',', &at);
        size_t p = 0;
        const std::string type = lower_trimmed(next_part(range, ';', &p));
        std::string version;
        int q = 1000;
        while (p < range.size()) {
            const std::string param = next_part(range, ';', &p);
            const size_t eq = param.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = lower_trimmed(param.substr(0, eq));
            std::string value = lower_trimmed(param.substr(eq + 1));
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
                value = value.substr(1, value.size() - 2);
            }
            if (key == "version") version = value;
            if (key == "q")       q = quality(value);
        }
        if (type == "application/openmetrics-text") {
            if ((version.empty() || version == "1.0.0") && q > om) om = q;
            continue;
        }
        const int rank = type == "text/plain" && (version.empty() || version == "0.0.4") ? 3
                         : type == "text/*" ? 2 : type == "*/*" ? 1 : 0;
        if (rank == 0 || rank < text_rank) continue;
        if (rank > text_rank || q > text) text = q;
        text_rank = rank;
    }
    return om > 0 && om >= text ? MetricsFormat::OpenMetrics : MetricsFormat::Text;
}

std::string prom_label_escape(const std::string& s) {
    const std::string u = utf8_sanitize(s);
    std::string out;
    out.reserve(u.size() + 8);
    for (const char c : u) {
        if (c == '\\')      out.append("\\\\");
        else if (c == '"')  out.append("\\\"");
        else if (c == '\n') out.append("\\n");
        else                out.push_back(c);
    }
    return out;
}

uint64_t metrics_max_age_ns(int l1_sec, int l2_sec, int l3_sec, int max_custom_ms) {
    uint64_t ms = 0;
    for (const int sec : {l1_sec, l2_sec, l3_sec}) {
        if (sec > 0 && static_cast<uint64_t>(sec) * 1000u > ms) ms = static_cast<uint64_t>(sec) * 1000u;
    }
    if (max_custom_ms > 0 && static_cast<uint64_t>(max_custom_ms) > ms) {
        ms = static_cast<uint64_t>(max_custom_ms);
    }
    return 2u * ms * 1000000u;
}

std::string prometheus_text(const MetricsSnapshot& m, const MetricsInfo& info, MetricsFormat format) {
    Out o(format);
    o.s.reserve(16384 + m.cores.size() * 900 + (m.disks.size() + m.ifaces.size()) * 600 +
                m.mounts.size() * 1500 + m.pools.size() * 300 + m.jails.size() * 1200 +
                m.gpus.size() * 900 + m.zpools.size() * 1600 + m.vdevs.size() * 1000 +
                m.spaces.size() * 700);
    const auto fresh = [&](uint64_t ts) {
        return ts != 0 && (info.max_age_ns == 0 || info.now_ns <= ts ||
                           info.now_ns - ts <= info.max_age_ns);
    };
    const Sample& s = m.latest;
    const auto has = [&](uint32_t bit) {
        return (s.groups & bit) != 0 && fresh(m.group_ns[bit_index(bit)]);
    };
    const auto list = [&](uint32_t bit) { return fresh(m.list_ns[bit_index(bit)]); };

    o.family("budyk_build_info", "info", "The budyk that serves these metrics.");
    o.sample("budyk_build_info", label("version", info.version != nullptr ? info.version : ""), "1");
    if (m.level_ns != 0) {
        o.gauge("budyk_collection_level",
                "The newest tick's level: 1 L1, 2 L2, 3 L3, 4 and up a custom level (/api/levels).",
                num(static_cast<uint64_t>(m.level)));
    }

    // When each group and list was last read, those left out included:
    // time() minus it is a reading's age.
    bool any = false;
    for (uint32_t bit = 1; bit <= kGroupsAll; bit <<= 1) any = any || m.group_ns[bit_index(bit)] != 0;
    for (uint32_t bit = 1; bit <= kDetailAll; bit <<= 1) any = any || m.list_ns[bit_index(bit)] != 0;
    if (any) {
        o.family("budyk_last_read_timestamp_seconds", "gauge",
                 "When budyk last read a group or a list (a scrape reads nothing). One not "
                 "read for twice the slowest level's interval is left out of this scrape.");
        for (uint32_t bit = 1; bit <= kGroupsAll; bit <<= 1) {
            const uint64_t ts = m.group_ns[bit_index(bit)];
            if (ts != 0) o.sample("budyk_last_read_timestamp_seconds",
                                  label("group", metric_group_name(bit)), seconds(ts));
        }
        for (uint32_t bit = 1; bit <= kDetailAll; bit <<= 1) {
            const uint64_t ts = m.list_ns[bit_index(bit)];
            if (ts != 0) o.sample("budyk_last_read_timestamp_seconds",
                                  label("group", metric_detail_name(bit)), seconds(ts));
        }
    }

    // Whether the host has the thing a group reads (a filesystem, ZFS,
    // jails, ...): 0 is a reading too, not a failure.
    {
        const std::pair<uint32_t, bool> present[] = {
            {kGroupEntropy, s.entropy.present}, {kGroupThermal, s.thermal.present},
            {kGroupTcp, s.tcp.present},         {kGroupUdp, s.udp.present},
            {kGroupIcmp, s.icmp.present},       {kGroupFs, s.fs.present},
            {kGroupClock, s.clock.present},     {kGroupCgroup, s.cgroup.present},
            {kGroupZfs, s.zfs.present},         {kGroupJails, s.jails.present},
            {kGroupGpu, s.gpu.present},         {kGroupZpool, s.zpool.present},
        };
        bool head = false;
        for (const auto& p : present) {
            if (!has(p.first)) continue;
            if (!head) {
                o.family("budyk_group_present", "gauge",
                         "1 if the host has what the group reads (ZFS, jails, a cgroup, ...).");
                head = true;
            }
            o.sample("budyk_group_present", label("group", metric_group_name(p.first)),
                     p.second ? "1" : "0");
        }
    }

    if (has(kGroupCpu)) {
        o.gauge("budyk_cpu_usage_percent", "CPU time busy, of all CPUs, over the last interval.",
                num(s.cpu.total_percent));
        o.family("budyk_cpu_mode_percent", "gauge",
                 "CPU time in each mode, of all CPUs, over the last interval.");
        const std::pair<const char*, double> modes[] = {
            {"user", s.cpu.user_percent},     {"system", s.cpu.system_percent},
            {"iowait", s.cpu.iowait_percent}, {"irq", s.cpu.irq_percent},
            {"steal", s.cpu.steal_percent},   {"idle", s.cpu.idle_percent},
        };
        for (const auto& md : modes) o.sample("budyk_cpu_mode_percent", label("mode", md.first), num(md.second));
        o.gauge("budyk_cpus", "CPUs online.", num(static_cast<uint64_t>(s.cpu.count)));
    }
    if (list(kDetailCores)) {
        const auto rows = rows_of(m.cores, [](const budyk_core_c& c) {
            return label("cpu", std::to_string(c.id));
        });
        per_row(o, "budyk_cpu_core_usage_percent", "A CPU's time busy over the last interval.", rows,
                [](const budyk_core_c& c) { return num(c.total_percent); });
        if (!rows.empty()) {
            o.family("budyk_cpu_core_mode_percent", "gauge",
                     "A CPU's time in each mode over the last interval.");
            for (const auto& r : rows) {
                const budyk_core_c& c = *r.second;
                const std::pair<const char*, double> modes[] = {
                    {"user", c.user_percent},     {"system", c.system_percent},
                    {"iowait", c.iowait_percent}, {"irq", c.irq_percent},
                    {"steal", c.steal_percent},   {"idle", c.idle_percent},
                };
                for (const auto& md : modes) {
                    o.sample("budyk_cpu_core_mode_percent", r.first + "," + label("mode", md.first),
                             num(md.second));
                }
            }
        }
    }

    if (has(kGroupMem)) {
        o.gauge("budyk_memory_total_bytes", "Physical memory.", num(s.mem.total));
        o.gauge("budyk_memory_available_bytes",
                "Memory available to new work without swapping.", num(s.mem.available));
        o.gauge("budyk_memory_available_percent", "Of the total.", num(s.mem.available_percent));
    }
    if (has(kGroupSwap)) {
        o.gauge("budyk_swap_total_bytes", "Swap space.", num(s.swap.total));
        o.gauge("budyk_swap_used_bytes", "Swap in use.", num(s.swap.used));
        o.gauge("budyk_swap_used_percent", "Of the total.", num(s.swap.used_percent));
    }
    if (has(kGroupLoad)) {
        o.gauge("budyk_load1", "Load average over 1 minute.", num(s.load.avg_1m));
        o.gauge("budyk_load5", "Load average over 5 minutes.", num(s.load.avg_5m));
        o.gauge("budyk_load15", "Load average over 15 minutes.", num(s.load.avg_15m));
    }
    if (has(kGroupUptime)) {
        o.gauge("budyk_uptime_seconds", "Time since the host booted.", num(s.uptime_seconds));
    }

    if (has(kGroupDisk)) {
        o.gauge("budyk_disk_read_bytes_per_second", "Bytes read from the disks, all together.",
                num(s.disk.read_bytes_per_sec));
        o.gauge("budyk_disk_write_bytes_per_second", "Bytes written to the disks, all together.",
                num(s.disk.write_bytes_per_sec));
        o.gauge("budyk_disks", "Whole disks counted.", num(static_cast<uint64_t>(s.disk.device_count)));
    }
    if (list(kDetailDisks)) {
        const auto rows = rows_of(m.disks, [](const budyk_disk_dev_c& x) {
            return label("device", x.name);
        });
        per_row(o, "budyk_disk_device_read_bytes_per_second", "Bytes read from the disk.", rows,
                [](const budyk_disk_dev_c& x) { return num(x.read_bytes_per_sec); });
        per_row(o, "budyk_disk_device_write_bytes_per_second", "Bytes written to the disk.", rows,
                [](const budyk_disk_dev_c& x) { return num(x.write_bytes_per_sec); });
        per_row(o, "budyk_disk_device_reads_per_second", "Reads the disk completed.", rows,
                [](const budyk_disk_dev_c& x) { return num(x.reads_per_sec); });
        per_row(o, "budyk_disk_device_writes_per_second", "Writes the disk completed.", rows,
                [](const budyk_disk_dev_c& x) { return num(x.writes_per_sec); });
        per_row(o, "budyk_disk_device_busy_percent", "Time the disk had I/O in flight.", rows,
                [](const budyk_disk_dev_c& x) { return num(x.busy_percent); });
    }

    if (has(kGroupNet)) {
        o.gauge("budyk_network_receive_bytes_per_second",
                "Bytes received by the devices' interfaces, all together.", num(s.net.rx_bytes_per_sec));
        o.gauge("budyk_network_transmit_bytes_per_second",
                "Bytes sent by the devices' interfaces, all together.", num(s.net.tx_bytes_per_sec));
        o.gauge("budyk_network_interfaces", "Interfaces counted.",
                num(static_cast<uint64_t>(s.net.interface_count)));
    }
    if (list(kDetailInterfaces)) {
        const auto rows = rows_of(m.ifaces, [](const budyk_iface_c& x) {
            return label("interface", x.name);
        });
        per_row(o, "budyk_network_interface_receive_bytes_per_second", "Bytes received.", rows,
                [](const budyk_iface_c& x) { return num(x.rx_bytes_per_sec); });
        per_row(o, "budyk_network_interface_transmit_bytes_per_second", "Bytes sent.", rows,
                [](const budyk_iface_c& x) { return num(x.tx_bytes_per_sec); });
        per_row(o, "budyk_network_interface_receive_packets_per_second", "Packets received.", rows,
                [](const budyk_iface_c& x) { return num(x.rx_packets_per_sec); });
        per_row(o, "budyk_network_interface_transmit_packets_per_second", "Packets sent.", rows,
                [](const budyk_iface_c& x) { return num(x.tx_packets_per_sec); });
        per_row(o, "budyk_network_interface_receive_errors_per_second", "Receive errors.", rows,
                [](const budyk_iface_c& x) { return num(x.rx_errors_per_sec); });
        per_row(o, "budyk_network_interface_transmit_errors_per_second", "Send errors.", rows,
                [](const budyk_iface_c& x) { return num(x.tx_errors_per_sec); });
        per_row(o, "budyk_network_interface_receive_drops_per_second", "Packets dropped on receipt.",
                rows, [](const budyk_iface_c& x) { return num(x.rx_drops_per_sec); });
        per_row(o, "budyk_network_interface_up", "1 if the interface is up.", rows,
                [](const budyk_iface_c& x) { return std::string(x.up != 0 ? "1" : "0"); });
    }

    if (has(kGroupProc)) {
        o.family("budyk_processes", "gauge", "Processes in each state (kernel threads as sleeping).");
        const std::pair<const char*, uint32_t> states[] = {
            {"running", s.proc.running}, {"sleeping", s.proc.sleeping}, {"blocked", s.proc.blocked},
            {"stopped", s.proc.stopped}, {"zombie", s.proc.zombie},
        };
        for (const auto& st : states) {
            o.sample("budyk_processes", label("state", st.first), num(static_cast<uint64_t>(st.second)));
        }
        o.gauge("budyk_processes_total", "Processes.", num(static_cast<uint64_t>(s.proc.total)));
        o.gauge("budyk_threads", "Threads.", num(static_cast<uint64_t>(s.proc.threads)));
    }

    if (has(kGroupEntropy) && s.entropy.present) {
        o.gauge("budyk_entropy_available_bits", "The kernel's entropy pool.",
                num(static_cast<uint64_t>(s.entropy.available_bits)));
    }
    if (has(kGroupSelf)) {
        if (s.self_.rss_bytes != 0) {
            o.gauge("budyk_self_resident_bytes", "budyk's own resident memory.", num(s.self_.rss_bytes));
        }
        o.gauge("budyk_self_peak_resident_bytes", "budyk's own resident memory at its largest.",
                num(s.self_.peak_rss_bytes));
        o.family("budyk_self_cpu_seconds_total", "counter", "budyk's own CPU time.");
        o.sample("budyk_self_cpu_seconds_total", label("mode", "user"), num(s.self_.cpu_user_seconds));
        o.sample("budyk_self_cpu_seconds_total", label("mode", "system"), num(s.self_.cpu_system_seconds));
    }
    if (has(kGroupThermal) && s.thermal.present) {
        o.gauge("budyk_temperature_max_celsius", "The hottest sensor.", num(s.thermal.max_celsius));
        o.gauge("budyk_temperature_sensors", "Sensors read.",
                num(static_cast<uint64_t>(s.thermal.sensor_count)));
    }
    if (has(kGroupFileWatch)) {
        o.gauge("budyk_file_watch_paths", "Paths under watch.",
                num(static_cast<uint64_t>(s.file_watch.watched_count)));
        o.gauge("budyk_file_watch_changed_paths", "Watched paths that changed in the last tick.",
                num(static_cast<uint64_t>(s.file_watch.events_this_tick)));
    }

    if (has(kGroupTcp) && s.tcp.present) {
        o.gauge("budyk_tcp_established", "TCP connections established.",
                num(static_cast<uint64_t>(s.tcp.established)));
        o.gauge("budyk_tcp_time_wait", "TCP connections in TIME_WAIT.",
                num(static_cast<uint64_t>(s.tcp.time_wait)));
        o.gauge("budyk_tcp_active_opens_per_second", "Connections opened from here.",
                num(s.tcp.active_opens_per_sec));
        o.gauge("budyk_tcp_passive_opens_per_second", "Connections accepted.",
                num(s.tcp.passive_opens_per_sec));
        o.gauge("budyk_tcp_retransmits_per_second", "Segments retransmitted.",
                num(s.tcp.retransmits_per_sec));
        o.gauge("budyk_tcp_in_segments_per_second", "Segments received.", num(s.tcp.in_segments_per_sec));
        o.gauge("budyk_tcp_out_segments_per_second", "Segments sent.", num(s.tcp.out_segments_per_sec));
        o.gauge("budyk_tcp_in_errors_per_second", "Segments received in error.",
                num(s.tcp.in_errors_per_sec));
    }
    if (has(kGroupUdp) && s.udp.present) {
        o.gauge("budyk_udp_in_datagrams_per_second", "Datagrams delivered.", num(s.udp.in_datagrams_per_sec));
        o.gauge("budyk_udp_out_datagrams_per_second", "Datagrams sent.", num(s.udp.out_datagrams_per_sec));
        o.gauge("budyk_udp_no_port_per_second", "Datagrams to a port nobody listens on.",
                num(s.udp.no_port_per_sec));
        o.gauge("budyk_udp_in_errors_per_second", "Datagrams received in error.", num(s.udp.in_errors_per_sec));
    }
    if (has(kGroupIcmp) && s.icmp.present) {
        o.gauge("budyk_icmp_in_messages_per_second", "ICMP messages received.", num(s.icmp.in_msgs_per_sec));
        o.gauge("budyk_icmp_out_messages_per_second", "ICMP messages sent.", num(s.icmp.out_msgs_per_sec));
        o.gauge("budyk_icmp_in_errors_per_second", "ICMP messages received malformed.",
                num(s.icmp.in_errors_per_sec));
        o.gauge("budyk_icmp_in_dest_unreachable_per_second", "Destination unreachable received.",
                num(s.icmp.in_dest_unreachs_per_sec));
    }

    if (has(kGroupFs) && s.fs.present) {
        o.gauge("budyk_filesystems", "Filesystems counted.", num(static_cast<uint64_t>(s.fs.count)));
        o.gauge("budyk_filesystem_max_used_percent", "The fullest filesystem's space used.",
                num(s.fs.max_used_percent));
        o.gauge("budyk_filesystem_max_inodes_used_percent", "The fullest filesystem's inodes used.",
                num(s.fs.max_inodes_used_percent));
    }
    if (list(kDetailMounts)) {
        const auto rows = rows_of(m.mounts, [](const budyk_mount_c& x) {
            return label("mountpoint", x.mount) + "," + label("fstype", x.type) + "," +
                   label("device", x.device);
        });
        per_row(o, "budyk_filesystem_size_bytes", "The filesystem's size.", rows,
                [](const budyk_mount_c& x) { return num(x.total_bytes); });
        per_row(o, "budyk_filesystem_used_bytes", "Space in use.", rows,
                [](const budyk_mount_c& x) { return num(x.used_bytes); });
        per_row(o, "budyk_filesystem_avail_bytes", "Space free to unprivileged users, as df.", rows,
                [](const budyk_mount_c& x) { return num(x.avail_bytes); });
        per_row(o, "budyk_filesystem_used_percent", "Space used, as df.", rows,
                [](const budyk_mount_c& x) { return num(x.used_percent); });
        per_row(o, "budyk_filesystem_inodes", "Inodes.", rows,
                [](const budyk_mount_c& x) { return num(x.inodes_total); });
        per_row(o, "budyk_filesystem_inodes_used", "Inodes in use.", rows,
                [](const budyk_mount_c& x) { return num(x.inodes_used); });
        per_row(o, "budyk_filesystem_inodes_used_percent", "Inodes used.", rows,
                [](const budyk_mount_c& x) { return num(x.inodes_used_percent); });
    }

    if (has(kGroupClock) && s.clock.present) {
        o.gauge("budyk_clock_offset_seconds", "The clock's offset the kernel estimates.",
                num(s.clock.offset_ms / 1000.0));
        o.gauge("budyk_clock_max_error_seconds", "The kernel's maximum error of the clock.",
                num(s.clock.max_error_ms / 1000.0));
        o.gauge("budyk_clock_synced", "1 if the clock is synchronised (maximum error under 16 s).",
                s.clock.synced ? "1" : "0");
    }

    if (has(kGroupCgroup) && s.cgroup.present) {
        const CgroupStats& c = s.cgroup;
        o.gauge("budyk_cgroup_memory_limit_bytes", "budyk's cgroup's memory limit (the host's if none is lower).",
                num(c.memory_limit));
        o.gauge("budyk_cgroup_memory_used_bytes", "Memory the cgroup uses, inactive page cache left out.",
                num(c.memory_used));
        o.gauge("budyk_cgroup_memory_available_bytes", "The limit less what is used.",
                num(c.memory_available));
        o.gauge("budyk_cgroup_memory_available_percent", "Of the limit.", num(c.memory_available_percent));
        o.gauge("budyk_cgroup_cpu_limit_cpus", "The cgroup's CPU limit (the host's CPUs if none is lower).",
                num(c.cpu_limit));
        o.gauge("budyk_cgroup_cpu_percent", "The cgroup's CPU time, of its limit, over the last interval.",
                num(c.cpu_percent));
        o.gauge("budyk_cgroup_cpu_throttled_percent", "Of the quota's periods, those throttled.",
                num(c.cpu_throttled_percent));
        o.gauge("budyk_cgroup_oom_kills", "Processes the OOM killer ended in the cgroup over the last interval.",
                num(static_cast<uint64_t>(c.oom_kills)));
        o.gauge("budyk_cgroup_memory_limited", "1 if a memory limit is below the host's memory.",
                c.memory_limited ? "1" : "0");
        o.gauge("budyk_cgroup_cpu_limited", "1 if a CPU limit is below the host's CPUs.",
                c.cpu_limited ? "1" : "0");
    }

    if (has(kGroupZfs) && s.zfs.present) {
        const ZfsStats& z = s.zfs;
        o.gauge("budyk_zfs_arc_size_bytes", "Bytes the ARC holds.", num(z.arc_size));
        o.gauge("budyk_zfs_arc_target_bytes", "Bytes the ARC is aiming at.", num(z.arc_target));
        o.gauge("budyk_zfs_arc_min_bytes", "Bytes the ARC is not shrunk below.", num(z.arc_min));
        o.gauge("budyk_zfs_arc_max_bytes", "Bytes the ARC may grow to.", num(z.arc_max));
        o.gauge("budyk_zfs_arc_hits_per_second", "Lookups the ARC answered.", num(z.arc_hits_per_sec));
        o.gauge("budyk_zfs_arc_misses_per_second", "Lookups that went to the disks.",
                num(z.arc_misses_per_sec));
        o.gauge("budyk_zfs_arc_hit_percent", "Of the lookups over the last interval (100 with none).",
                num(z.arc_hit_percent));
        o.gauge("budyk_zfs_l2arc_size_bytes", "Bytes the L2ARC holds.", num(z.l2_size));
        o.gauge("budyk_zfs_l2arc_hits_per_second", "Lookups the L2ARC answered.", num(z.l2_hits_per_sec));
        o.gauge("budyk_zfs_l2arc_misses_per_second", "Lookups the L2ARC missed.", num(z.l2_misses_per_sec));
        o.gauge("budyk_zfs_arc_data_bytes", "Of the ARC, the files' and volumes' blocks.", num(z.arc_data_size));
        o.gauge("budyk_zfs_arc_metadata_bytes", "Of the ARC, ZFS's own blocks.", num(z.arc_metadata_size));
        o.gauge("budyk_zfs_arc_compress_ratio",
                "The blocks the ARC holds, uncompressed over as held (1 with none).",
                num(z.arc_compress_ratio));
        o.gauge("budyk_zfs_arc_demand_hits_per_second",
                "Lookups the ARC answered that something waited for: no prefetches.",
                num(z.arc_demand_hits_per_sec));
        o.gauge("budyk_zfs_arc_demand_misses_per_second",
                "Lookups that went to the disks and something waited for.",
                num(z.arc_demand_misses_per_sec));
        o.gauge("budyk_zfs_arc_demand_hit_percent",
                "Of the demand lookups over the last interval (100 with none).",
                num(z.arc_demand_hit_percent));
        o.gauge("budyk_zfs_arc_throttles_per_second", "Writes held back because memory was short.",
                num(z.arc_throttles_per_sec));
        o.gauge("budyk_zfs_l2arc_device_bytes", "Bytes the L2ARC takes on its devices.",
                num(z.l2_device_size));
        o.gauge("budyk_zfs_l2arc_read_bytes_per_second", "Read from the L2ARC's devices.",
                num(z.l2_read_bytes_per_sec));
        o.gauge("budyk_zfs_l2arc_write_bytes_per_second", "Written to the L2ARC's devices.",
                num(z.l2_write_bytes_per_sec));
        o.gauge("budyk_zfs_l2arc_errors",
                "Reads, writes and checksums that failed on the L2ARC's devices since ZFS was loaded.",
                num(z.l2_errors));
        o.gauge("budyk_zfs_pools", "Imported pools.", num(static_cast<uint64_t>(z.pools)));
        o.gauge("budyk_zfs_pools_unhealthy", "Pools whose state is not ONLINE.",
                num(static_cast<uint64_t>(z.pools_unhealthy)));
        o.gauge("budyk_zfs_datasets", "Datasets with I/O counters: mounted filesystems and volumes.",
                num(static_cast<uint64_t>(z.datasets)));
        o.gauge("budyk_zfs_read_bytes_per_second",
                "Bytes the datasets were asked to read, all together (ARC hits included).",
                num(z.read_bytes_per_sec));
        o.gauge("budyk_zfs_write_bytes_per_second", "Bytes the datasets were asked to write, all together.",
                num(z.write_bytes_per_sec));
        o.gauge("budyk_zfs_reads_per_second", "Reads the datasets were asked for, all together.",
                num(z.reads_per_sec));
        o.gauge("budyk_zfs_writes_per_second", "Writes the datasets were asked for, all together.",
                num(z.writes_per_sec));
    }
    if (list(kDetailPools)) {
        const auto rows = rows_of(m.pools, [](const budyk_pool_c& x) { return label("pool", x.name); });
        if (!rows.empty()) {
            o.family("budyk_zfs_pool_state", "gauge", "A pool's state, in the label: always 1.");
            for (const auto& r : rows) {
                o.sample("budyk_zfs_pool_state", r.first + "," + label("state", r.second->state), "1");
            }
        }
        per_row(o, "budyk_zfs_pool_online", "1 if the pool is ONLINE.", rows, [](const budyk_pool_c& x) {
            return std::string(std::strcmp(x.state, "ONLINE") == 0 ? "1" : "0");
        });
    }

    if (list(kDetailDatasets)) {
        const auto rows = rows_of(m.datasets, [](const budyk_dataset_c& x) {
            return label("dataset", x.name);
        });
        per_row(o, "budyk_zfs_dataset_read_bytes_per_second",
                "Bytes the dataset was asked to read (ARC hits included).", rows,
                [](const budyk_dataset_c& x) { return num(x.read_bytes_per_sec); });
        per_row(o, "budyk_zfs_dataset_write_bytes_per_second", "Bytes the dataset was asked to write.", rows,
                [](const budyk_dataset_c& x) { return num(x.write_bytes_per_sec); });
        per_row(o, "budyk_zfs_dataset_reads_per_second", "Reads the dataset was asked for.", rows,
                [](const budyk_dataset_c& x) { return num(x.reads_per_sec); });
        per_row(o, "budyk_zfs_dataset_writes_per_second", "Writes the dataset was asked for.", rows,
                [](const budyk_dataset_c& x) { return num(x.writes_per_sec); });
    }

    if (has(kGroupGpu) && s.gpu.present) {
        const GpuStats& g = s.gpu;
        o.gauge("budyk_gpus", "GPUs nvidia-smi reads.", num(static_cast<uint64_t>(g.count)));
        o.gauge("budyk_gpu_max_utilization_percent", "The busiest GPU's utilisation.",
                num(g.max_util_percent));
        o.gauge("budyk_gpu_max_memory_used_percent", "The fullest GPU's memory in use, of its own.",
                num(g.max_memory_percent));
        o.gauge("budyk_gpu_max_temperature_celsius", "The hottest GPU's temperature.", num(g.max_celsius));
        o.gauge("budyk_gpus_power_watts", "What the GPUs draw, summed.", num(g.power_watts));
        o.gauge("budyk_gpus_memory_total_bytes", "The GPUs' memory, summed.", num(g.memory_total));
        o.gauge("budyk_gpus_memory_used_bytes", "The GPUs' memory in use, summed.", num(g.memory_used));
    }
    if (list(kDetailGpus)) {
        // A family has the GPUs that report the value.
        const auto with = [&m](uint32_t bit) {
            std::vector<std::pair<std::string, const budyk_gpu_c*>> rows;
            for (const auto& r : rows_of(m.gpus, [](const budyk_gpu_c& x) {
                     return label("gpu", std::to_string(x.index));
                 })) {
                if (bit == 0 || (r.second->found & bit) != 0) rows.push_back(r);
            }
            return rows;
        };
        const auto rows = with(0);
        if (!rows.empty()) {
            o.family("budyk_gpu_info", "info", "A GPU's name and uuid: always 1.");
            for (const auto& r : rows) {
                o.sample("budyk_gpu_info",
                         r.first + "," + label("name", r.second->name) + "," + label("uuid", r.second->uuid),
                         "1");
            }
        }
        per_row(o, "budyk_gpu_utilization_percent",
                "Time a kernel ran on the GPU, of the driver's last sample period.", with(BUDYK_GPU_UTIL),
                [](const budyk_gpu_c& x) { return num(x.util_percent); });
        per_row(o, "budyk_gpu_memory_total_bytes", "The GPU's memory.", with(BUDYK_GPU_MEMORY),
                [](const budyk_gpu_c& x) { return num(x.memory_total); });
        per_row(o, "budyk_gpu_memory_used_bytes", "The GPU's memory in use.", with(BUDYK_GPU_MEMORY),
                [](const budyk_gpu_c& x) { return num(x.memory_used); });
        per_row(o, "budyk_gpu_temperature_celsius", "The GPU's temperature.", with(BUDYK_GPU_CELSIUS),
                [](const budyk_gpu_c& x) { return num(x.celsius); });
        per_row(o, "budyk_gpu_power_watts", "What the board draws.", with(BUDYK_GPU_POWER),
                [](const budyk_gpu_c& x) { return num(x.power_watts); });
        per_row(o, "budyk_gpu_power_limit_watts", "What the driver lets the board draw.",
                with(BUDYK_GPU_POWER_LIMIT), [](const budyk_gpu_c& x) { return num(x.power_limit_watts); });
        per_row(o, "budyk_gpu_fan_percent", "The fan speed asked for; may pass 100.", with(BUDYK_GPU_FAN),
                [](const budyk_gpu_c& x) { return num(x.fan_percent); });
    }

    if (has(kGroupZpool) && s.zpool.present) {
        const ZpoolStats& z = s.zpool;
        o.gauge("budyk_zpools", "Pools zpool(8) lists.", num(static_cast<uint64_t>(z.count)));
        o.gauge("budyk_zpools_disks", "The pools' disks, partitions and files.",
                num(static_cast<uint64_t>(z.disks)));
        o.gauge("budyk_zpools_disks_unhealthy", "Of them, those not ONLINE.",
                num(static_cast<uint64_t>(z.disks_unhealthy)));
        o.gauge("budyk_zpools_max_used_percent", "The fullest pool's space allocated.",
                num(z.max_used_percent));
        o.gauge("budyk_zpools_max_fragmentation_percent", "The most fragmented pool's free space.",
                num(z.max_fragmentation_percent));
        o.gauge("budyk_zpools_read_bytes_per_second", "Read from the pools' disks, every copy counted.",
                num(z.read_bytes_per_sec));
        o.gauge("budyk_zpools_write_bytes_per_second", "Written to the pools' disks.",
                num(z.write_bytes_per_sec));
        o.gauge("budyk_zpools_errors",
                "Reads, writes and checksums that failed on the pools' vdevs, each since its pool was "
                "imported or cleared.", num(z.errors));
        if (z.datasets_read) {
            o.gauge("budyk_zpools_datasets", "The pools' filesystems, mounted or not, and volumes.",
                    num(static_cast<uint64_t>(z.dataset_count)));
            o.gauge("budyk_zpools_max_dataset_used_percent",
                    "The fullest dataset's space used, of what its quota or its pool leaves it.",
                    num(z.max_dataset_used_percent));
            o.gauge("budyk_zpools_used_by_snapshots_bytes", "Held by the datasets' snapshots alone.",
                    num(z.used_by_snapshots));
        }
    }
    if (list(kDetailZpools)) {
        // A family has the pools that tell the value.
        const auto with = [&m](uint32_t bit) {
            std::vector<std::pair<std::string, const budyk_zpool_c*>> rows;
            for (const auto& r : rows_of(m.zpools, [](const budyk_zpool_c& x) {
                     return label("pool", x.name);
                 })) {
                if ((r.second->found & bit) != 0) rows.push_back(r);
            }
            return rows;
        };
        const auto space = with(BUDYK_ZPOOL_SPACE), vdevs = with(BUDYK_ZPOOL_VDEVS);
        per_row(o, "budyk_zpool_size_bytes", "The pool's space on its disks; a raidz's parity counted.", space,
                [](const budyk_zpool_c& x) { return num(x.size); });
        per_row(o, "budyk_zpool_allocated_bytes", "Of it, allocated.", space,
                [](const budyk_zpool_c& x) { return num(x.allocated); });
        per_row(o, "budyk_zpool_free_bytes", "Of it, free.", space,
                [](const budyk_zpool_c& x) { return num(x.free); });
        per_row(o, "budyk_zpool_fragmentation_percent", "Of the pool's free space.", with(BUDYK_ZPOOL_FRAG),
                [](const budyk_zpool_c& x) { return num(x.fragmentation_percent); });
        per_row(o, "budyk_zpool_disks", "The pool's disks, partitions and files.", vdevs,
                [](const budyk_zpool_c& x) { return num(static_cast<uint64_t>(x.disks)); });
        per_row(o, "budyk_zpool_disks_unhealthy", "Of them, those not ONLINE.", vdevs,
                [](const budyk_zpool_c& x) { return num(static_cast<uint64_t>(x.disks_unhealthy)); });
        per_row(o, "budyk_zpool_read_bytes_per_second", "Read from the pool's disks, every copy counted.", vdevs,
                [](const budyk_zpool_c& x) { return num(x.read_bytes_per_sec); });
        per_row(o, "budyk_zpool_write_bytes_per_second", "Written to the pool's disks.", vdevs,
                [](const budyk_zpool_c& x) { return num(x.write_bytes_per_sec); });
        per_row(o, "budyk_zpool_reads_per_second", "Reads from the pool's disks.", vdevs,
                [](const budyk_zpool_c& x) { return num(x.reads_per_sec); });
        per_row(o, "budyk_zpool_writes_per_second", "Writes to the pool's disks.", vdevs,
                [](const budyk_zpool_c& x) { return num(x.writes_per_sec); });
        per_row(o, "budyk_zpool_errors", "Its vdevs' errors since the pool was imported or cleared.", vdevs,
                [](const budyk_zpool_c& x) { return num(x.errors); });
    }
    if (list(kDetailVdevs)) {
        // "tank/mirror-0": a pool's name has no slash.
        const auto rows = rows_of(m.vdevs, [](const budyk_vdev_c& x) {
            const std::string full = x.name;
            const size_t slash = full.find('/');
            return label("pool", full.substr(0, slash)) + "," +
                   label("vdev", slash == std::string::npos ? "" : full.substr(slash + 1));
        });
        if (!rows.empty()) {
            o.family("budyk_zpool_vdev_state", "gauge", "A vdev's state, in the label: always 1.");
            for (const auto& r : rows) {
                o.sample("budyk_zpool_vdev_state", r.first + "," + label("state", r.second->state), "1");
            }
        }
        per_row(o, "budyk_zpool_vdev_online", "1 if the vdev is ONLINE.", rows, [](const budyk_vdev_c& x) {
            return std::string(std::strcmp(x.state, "ONLINE") == 0 ? "1" : "0");
        });
        per_row(o, "budyk_zpool_vdev_read_bytes_per_second",
                "Read from the vdev; from a mirror or a raidz, its disks' summed.", rows,
                [](const budyk_vdev_c& x) { return num(x.read_bytes_per_sec); });
        per_row(o, "budyk_zpool_vdev_write_bytes_per_second", "Written to the vdev.", rows,
                [](const budyk_vdev_c& x) { return num(x.write_bytes_per_sec); });
        per_row(o, "budyk_zpool_vdev_reads_per_second", "Reads from the vdev.", rows,
                [](const budyk_vdev_c& x) { return num(x.reads_per_sec); });
        per_row(o, "budyk_zpool_vdev_writes_per_second", "Writes to the vdev.", rows,
                [](const budyk_vdev_c& x) { return num(x.writes_per_sec); });
        per_row(o, "budyk_zpool_vdev_read_errors", "Reads that failed since the pool was imported or cleared.",
                rows, [](const budyk_vdev_c& x) { return num(x.read_errors); });
        per_row(o, "budyk_zpool_vdev_write_errors", "Writes that failed since then.", rows,
                [](const budyk_vdev_c& x) { return num(x.write_errors); });
        per_row(o, "budyk_zpool_vdev_checksum_errors", "Reads whose checksum was wrong since then.", rows,
                [](const budyk_vdev_c& x) { return num(x.checksum_errors); });
    }
    if (list(kDetailSpaces)) {
        const auto rows = rows_of(m.spaces, [](const budyk_dataset_space_c& x) {
            return label("dataset", x.name) + "," + label("type", x.volume != 0 ? "volume" : "filesystem");
        });
        per_row(o, "budyk_zpool_dataset_used_bytes",
                "Used by the dataset, its snapshots and those below it.", rows,
                [](const budyk_dataset_space_c& x) { return num(x.used); });
        per_row(o, "budyk_zpool_dataset_available_bytes",
                "Left to the dataset: the pool's free space, less with a quota.", rows,
                [](const budyk_dataset_space_c& x) { return num(x.available); });
        per_row(o, "budyk_zpool_dataset_referenced_bytes", "The dataset's own data, as it is now.", rows,
                [](const budyk_dataset_space_c& x) { return num(x.referenced); });
        per_row(o, "budyk_zpool_dataset_used_by_snapshots_bytes", "Held by the dataset's snapshots alone.",
                rows, [](const budyk_dataset_space_c& x) { return num(x.used_by_snapshots); });
        std::vector<std::pair<std::string, const budyk_dataset_space_c*>> quota;
        for (const auto& r : rows) if (r.second->quota != 0) quota.push_back(r);
        per_row(o, "budyk_zpool_dataset_quota_bytes", "The dataset's quota, of those with one.", quota,
                [](const budyk_dataset_space_c& x) { return num(x.quota); });
    }

    if (has(kGroupJails) && s.jails.present) {
        const JailsStats& j = s.jails;
        o.gauge("budyk_jails", "Jails, a dying one left out.", num(static_cast<uint64_t>(j.count)));
        o.gauge("budyk_jails_vnet", "Jails with a network stack of their own.",
                num(static_cast<uint64_t>(j.vnet)));
        o.gauge("budyk_jails_processes", "Processes in a jail.", num(static_cast<uint64_t>(j.processes)));
        o.gauge("budyk_jails_cpu_percent", "The jails' CPU time, of the host's CPUs, over the last interval.",
                num(j.cpu_percent));
        o.gauge("budyk_jails_resident_bytes", "The jails' resident memory, summed.", num(j.rss_bytes));
    }
    if (list(kDetailJails)) {
        const auto rows = rows_of(m.jails, [](const budyk_jail_c& x) { return label("jail", x.name); });
        if (!rows.empty()) {
            o.family("budyk_jail_info", "info", "A jail's jid, hostname, path and VNET: always 1.");
            for (const auto& r : rows) {
                const budyk_jail_c& x = *r.second;
                o.sample("budyk_jail_info",
                         r.first + "," + label("jid", std::to_string(x.jid)) + "," +
                             label("hostname", x.hostname) + "," + label("path", x.path) + "," +
                             label("vnet", x.vnet != 0 ? "1" : "0"),
                         "1");
            }
        }
        per_row(o, "budyk_jail_cpu_percent", "A jail's CPU time, of the host's CPUs, over the last interval.",
                rows, [](const budyk_jail_c& x) { return num(x.cpu_percent); });
        per_row(o, "budyk_jail_resident_bytes", "A jail's resident memory.", rows,
                [](const budyk_jail_c& x) { return num(x.rss_bytes); });
        per_row(o, "budyk_jail_processes", "A jail's processes.", rows,
                [](const budyk_jail_c& x) { return num(static_cast<uint64_t>(x.processes)); });
        // RACCT, where budyk read it: a series for each resource, by
        // rctl(8)'s name, and one for each limit the jail has.
        bool usage = false, limits = false;
        for (const auto& r : rows) {
            if (r.second->has_racct == 0) continue;
            usage = true;
            for (int i = 0; i < BUDYK_RACCT_COUNT; ++i) {
                limits = limits || r.second->racct_limit[i] != BUDYK_RACCT_NO_LIMIT;
            }
        }
        if (usage) {
            o.family("budyk_jail_racct", "gauge",
                     "A jail's usage of a resource, as RACCT accounts it: memoryuse, vmemoryuse and "
                     "swapuse in bytes, maxproc, nthr and openfiles counted, pcpu in % of one CPU, "
                     "readbps and writebps in bytes/s, readiops and writeiops in operations/s.");
            for (const auto& r : rows) {
                if (r.second->has_racct == 0) continue;
                for (int i = 0; i < BUDYK_RACCT_COUNT; ++i) {
                    o.sample("budyk_jail_racct", r.first + "," + label("resource", budyk_racct_name(i)),
                             num(r.second->racct[i]));
                }
            }
        }
        if (limits) {
            o.family("budyk_jail_racct_limit", "gauge",
                     "A jail's limit of a resource: the lowest amount of the jail's own rctl rules on it "
                     "that enforce (deny, throttle, a signal), in budyk_jail_racct's units.");
            for (const auto& r : rows) {
                if (r.second->has_racct == 0) continue;
                for (int i = 0; i < BUDYK_RACCT_COUNT; ++i) {
                    if (r.second->racct_limit[i] == BUDYK_RACCT_NO_LIMIT) continue;
                    o.sample("budyk_jail_racct_limit",
                             r.first + "," + label("resource", budyk_racct_name(i)),
                             num(r.second->racct_limit[i]));
                }
            }
        }
        // The VNET jails' traffic, where budyk read it.
        std::vector<std::pair<std::string, const budyk_jail_c*>> net;
        for (const auto& r : rows) {
            if (r.second->has_net != 0) net.push_back(r);
        }
        per_row(o, "budyk_jail_network_receive_bytes_per_second",
                "Bytes a VNET jail's interfaces received.", net,
                [](const budyk_jail_c& x) { return num(x.rx_bytes_per_sec); });
        per_row(o, "budyk_jail_network_transmit_bytes_per_second",
                "Bytes a VNET jail's interfaces sent.", net,
                [](const budyk_jail_c& x) { return num(x.tx_bytes_per_sec); });
        per_row(o, "budyk_jail_network_receive_packets_per_second",
                "Packets a VNET jail's interfaces received.", net,
                [](const budyk_jail_c& x) { return num(x.rx_packets_per_sec); });
        per_row(o, "budyk_jail_network_transmit_packets_per_second",
                "Packets a VNET jail's interfaces sent.", net,
                [](const budyk_jail_c& x) { return num(x.tx_packets_per_sec); });
    }
    if (format == MetricsFormat::OpenMetrics) o.s.append("# EOF\n");
    return o.s;
}

int load_metrics_token(const char* path, std::string* token, std::string* why) {
    if (path == nullptr || token == nullptr) return -EINVAL;
    const auto fail = [why](int rc, const std::string& w) {
        if (why != nullptr) *why = w;
        return rc;
    };
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        const int e = errno;
        return fail(-e, std::strerror(e));
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0) {
        const int e = errno;
        ::close(fd);
        return fail(-e, std::strerror(e));
    }
    if (!S_ISREG(st.st_mode)) {
        ::close(fd);
        return fail(-EINVAL, "not a regular file");
    }
    char buf[4097];
    size_t got = 0;
    while (got < sizeof(buf)) {
        const ssize_t n = ::read(fd, buf + got, sizeof(buf) - got);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            const int e = errno;
            ::close(fd);
            return fail(-e, std::strerror(e));
        }
        if (n == 0) break;
        got += static_cast<size_t>(n);
    }
    ::close(fd);
    if (got > 4096) return fail(-EFBIG, "over 4 KiB: a token is one line");
    std::string t(buf, got);
    const size_t nl = t.find('\n');
    if (nl != std::string::npos) t.resize(nl);
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (!t.empty() && blank(t.back())) t.pop_back();
    size_t start = 0;
    while (start < t.size() && blank(t[start])) ++start;
    t.erase(0, start);
    for (const char c : t) {
        if (c < 0x21 || c > 0x7e) {
            return fail(-EINVAL, "a byte outside printable ASCII, or a blank inside the token");
        }
    }
    if (t.size() < 16) {
        return fail(-EINVAL, "the token is " + std::to_string(t.size()) +
                                 " bytes; it takes 16 or more (openssl rand -hex 32)");
    }
    *token = t;
    return 0;
}

bool bearer_matches(const std::string& authorization, const std::string& token) {
    if (token.empty() || authorization.size() < 7) return false;
    static const char kScheme[] = "bearer ";
    for (size_t i = 0; i < 7; ++i) {
        char c = authorization[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != kScheme[i]) return false;
    }
    size_t at = 7;
    while (at < authorization.size() && authorization[at] == ' ') ++at;
    const size_t n = authorization.size() - at;
    // The length is no secret; the bytes are compared all the way.
    unsigned char diff = n == token.size() ? 0 : 1;
    for (size_t i = 0; i < token.size(); ++i) {
        const unsigned char a = i < n ? static_cast<unsigned char>(authorization[at + i]) : 0;
        diff = static_cast<unsigned char>(diff | (a ^ static_cast<unsigned char>(token[i])));
    }
    return diff == 0;
}

} // namespace budyk
