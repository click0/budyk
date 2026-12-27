// SPDX-License-Identifier: BSD-3-Clause
#include "core/metric_set.h"
#include "core/sample.h"
#include "web/json.h"

#include <algorithm>
#include <cassert>
#include <memory>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

using namespace budyk;

static bool contains(const std::string& hay, const char* needle) {
    return hay.find(needle) != std::string::npos;
}

int main() {
    // 1. Empty samples list — count=0, samples=[].
    {
        std::string doc = samples_to_json(nullptr, 0);
        assert(contains(doc, "\"count\":0"));
        assert(contains(doc, "\"samples\":[]"));
    }

    // 2. Single populated sample — every section appears with the
    //    expected key:value shape.
    {
        Sample s{};
        s.timestamp_nanos          = 1700000000000000000ULL;
        s.level                    = Level::L3;
        s.cpu.total_percent        = 42.5;
        s.cpu.count                = 4;
        s.mem.total                = 16ULL << 30;
        s.mem.available            = 4ULL << 30;
        s.mem.available_percent    = 25.0;
        s.swap.total               = 1ULL << 30;
        s.swap.used                = 256ULL << 20;
        s.swap.used_percent        = 25.0;
        s.load.avg_1m              = 0.75;
        s.load.avg_5m              = 1.10;
        s.load.avg_15m             = 1.50;
        s.disk.read_bytes_per_sec  = 50ULL * 1024 * 1024;
        s.disk.write_bytes_per_sec = 30ULL * 1024 * 1024;
        s.disk.device_count        = 2;
        s.net.rx_bytes_per_sec     = 5ULL * 1024 * 1024;
        s.net.tx_bytes_per_sec     = 1ULL * 1024 * 1024;
        s.net.interface_count      = 3;
        s.proc.total               = 235;
        s.proc.running             = 4;
        s.entropy.available_bits   = 512;
        s.entropy.present          = true;
        s.self_.rss_bytes          = 16ULL * 1024 * 1024;
        s.self_.peak_rss_bytes     = 32ULL * 1024 * 1024;
        s.self_.cpu_user_seconds   = 2.5;
        s.self_.cpu_system_seconds = 0.5;
        s.thermal.max_celsius      = 67.5;
        s.thermal.sensor_count     = 4;
        s.thermal.present          = true;
        s.cpu.user_percent         = 30.0;
        s.cpu.iowait_percent       = 2.5;
        s.cpu.idle_percent         = 57.5;
        s.proc.zombie              = 1;
        s.proc.threads             = 980;
        s.tcp.established          = 42;
        s.tcp.retransmits_per_sec  = 1.5;
        s.tcp.present              = true;
        s.udp.no_port_per_sec      = 0.25;
        s.udp.present              = true;
        s.icmp.in_msgs_per_sec     = 12.5;
        s.icmp.in_dest_unreachs_per_sec = 0.5;
        s.icmp.present             = true;
        s.fs.count                 = 3;
        s.fs.max_used_percent      = 91.5;
        s.fs.present               = true;
        s.clock.offset_ms          = -0.75;
        s.clock.synced             = true;
        s.clock.present            = true;
        s.cgroup.memory_limit      = 536870912;
        s.cgroup.memory_used       = 134217728;
        s.cgroup.memory_available  = 402653184;
        s.cgroup.memory_available_percent = 75.0;
        s.cgroup.cpu_limit         = 1.5;
        s.cgroup.cpu_percent       = 40.0;
        s.cgroup.oom_kills         = 1;
        s.cgroup.memory_limited    = true;
        s.cgroup.present           = true;
        s.zfs.arc_size             = 4ULL << 30;
        s.zfs.arc_target           = 5ULL << 30;
        s.zfs.arc_max              = 8ULL << 30;
        s.zfs.arc_hits_per_sec     = 950.5;
        s.zfs.arc_misses_per_sec   = 49.5;
        s.zfs.arc_hit_percent      = 95.05;
        s.zfs.arc_data_size             = 3ULL << 30;
        s.zfs.arc_metadata_size         = 5;
        s.zfs.arc_compress_ratio        = 1.5;
        s.zfs.arc_demand_hits_per_sec   = 8.5;
        s.zfs.arc_demand_misses_per_sec = 1.5;
        s.zfs.arc_demand_hit_percent    = 85.0;
        s.zfs.arc_throttles_per_sec     = 0.5;
        s.zfs.l2_device_size            = 6;
        s.zfs.l2_read_bytes_per_sec     = 7;
        s.zfs.l2_write_bytes_per_sec    = 8;
        s.zfs.l2_errors                 = 9;
        s.zfs.pools                = 2;
        s.zfs.pools_unhealthy      = 1;
        s.zfs.datasets             = 4;
        s.zfs.read_bytes_per_sec   = 1048576;
        s.zfs.write_bytes_per_sec  = 2048;
        s.zfs.reads_per_sec        = 12.5;
        s.zfs.writes_per_sec       = 0.25;
        s.zfs.present              = true;
        s.jails.count              = 3;
        s.jails.vnet               = 1;
        s.jails.processes          = 42;
        s.jails.cpu_percent        = 12.5;
        s.jails.rss_bytes          = 1ULL << 30;
        s.jails.present            = true;
        s.gpu.count                = 2;
        s.gpu.max_util_percent     = 97;
        s.gpu.max_memory_percent   = 62.5;
        s.gpu.max_celsius          = 71;
        s.gpu.power_watts          = 512.25;
        s.gpu.memory_total         = 1ULL << 35;
        s.gpu.memory_used          = 1ULL << 34;
        s.gpu.present              = true;
        s.zpool.count              = 2;
        s.zpool.disks              = 5;
        s.zpool.disks_unhealthy    = 1;
        s.zpool.max_used_percent   = 81.5;
        s.zpool.max_fragmentation_percent = 12;
        s.zpool.size               = 1000;
        s.zpool.allocated          = 600;
        s.zpool.free               = 400;
        s.zpool.read_bytes_per_sec = 11;
        s.zpool.write_bytes_per_sec = 12;
        s.zpool.reads_per_sec      = 1.5;
        s.zpool.writes_per_sec     = 2.5;
        s.zpool.errors             = 3;
        s.zpool.datasets_read      = true;
        s.zpool.dataset_count      = 7;
        s.zpool.max_dataset_used_percent = 99.5;
        s.zpool.used_by_snapshots  = 4096;
        s.zpool.present            = true;
        s.uptime_seconds           = 7200.5;

        std::string j = sample_to_json(s);
        assert(j.front() == '{' && j.back() == '}');
        assert(contains(j, "\"ts\":1700000000000000000"));
        assert(contains(j, "\"level\":3"));
        assert(contains(j, "\"cpu\":{\"total_percent\":42.5,\"count\":4,\"user_percent\":30,"));
        assert(contains(j, "\"mem\":{"));
        assert(contains(j, "\"available_percent\":25"));
        assert(contains(j, "\"swap\":{"));
        assert(contains(j, "\"load\":{\"avg_1m\":0.75"));
        assert(contains(j, "\"disk\":{"));
        assert(contains(j, "\"device_count\":2"));
        assert(contains(j, "\"iowait_percent\":2.5,"));
        assert(contains(j, "\"idle_percent\":57.5}"));
        assert(contains(j, "\"zombie\":1,\"threads\":980}"));
        assert(contains(j, "\"tcp\":{\"established\":42,\"time_wait\":0,"));
        assert(contains(j, "\"retransmits_per_sec\":1.5,"));
        assert(contains(j, "\"udp\":{") && contains(j, "\"no_port_per_sec\":0.25,"));
        assert(contains(j, "\"icmp\":{\"in_msgs_per_sec\":12.5,\"out_msgs_per_sec\":0,"
                           "\"in_errors_per_sec\":0,\"in_dest_unreachs_per_sec\":0.5,"
                           "\"present\":true},"));
        assert(contains(j, "\"fs\":{\"count\":3,\"max_used_percent\":91.5,"));
        assert(contains(j, "\"clock\":{\"offset_ms\":-0.75,\"max_error_ms\":0,"
                           "\"synced\":true,\"present\":true}"));
        assert(contains(j, "\"cgroup\":{\"memory_limit\":536870912,\"memory_used\":134217728,"
                           "\"memory_available\":402653184,\"memory_available_percent\":75,"
                           "\"cpu_limit\":1.5,\"cpu_percent\":40,\"cpu_throttled_percent\":0,"
                           "\"oom_kills\":1,\"memory_limited\":true,\"cpu_limited\":false,"
                           "\"present\":true},\"zfs\":{"));
        assert(contains(j, "\"zfs\":{\"arc_size\":4294967296,\"arc_target\":5368709120,"
                           "\"arc_min\":0,\"arc_max\":8589934592,\"arc_hits_per_sec\":950.5,"
                           "\"arc_misses_per_sec\":49.5,\"arc_hit_percent\":95.05,\"l2_size\":0,"
                           "\"l2_hits_per_sec\":0,\"l2_misses_per_sec\":0,\"pools\":2,"
                           "\"pools_unhealthy\":1,\"datasets\":4,\"read_bytes_per_sec\":1048576,"
                           "\"write_bytes_per_sec\":2048,\"reads_per_sec\":12.5,"
                           "\"writes_per_sec\":0.25,\"arc_data_size\":3221225472,\"arc_metadata_size\":5,"
                           "\"arc_compress_ratio\":1.5,\"arc_demand_hits_per_sec\":8.5,"
                           "\"arc_demand_misses_per_sec\":1.5,\"arc_demand_hit_percent\":85,"
                           "\"arc_throttles_per_sec\":0.5,\"l2_device_size\":6,"
                           "\"l2_read_bytes_per_sec\":7,\"l2_write_bytes_per_sec\":8,"
                           "\"l2_errors\":9,\"present\":true},\"jails\":{"));
        assert(contains(j, "\"jails\":{\"count\":3,\"vnet\":1,\"processes\":42,"
                           "\"cpu_percent\":12.5,\"rss_bytes\":1073741824,\"present\":true},"
                           "\"gpu\":{\"count\":2,\"max_util_percent\":97,\"max_memory_percent\":62.5,"
                           "\"max_celsius\":71,\"power_watts\":512.25,\"memory_total\":34359738368,"
                           "\"memory_used\":17179869184,\"present\":true},"
                           "\"zpool\":{\"count\":2,\"disks\":5,\"disks_unhealthy\":1,\"max_used_percent\":81.5,"
                           "\"max_fragmentation_percent\":12,\"size\":1000,\"allocated\":600,\"free\":400,"
                           "\"read_bytes_per_sec\":11,\"write_bytes_per_sec\":12,\"reads_per_sec\":1.5,"
                           "\"writes_per_sec\":2.5,\"errors\":3,\"dataset_count\":7,\"max_dataset_used_percent\":99.5,"
                           "\"used_by_snapshots\":4096,\"present\":true},"
                           "\"uptime_seconds\":7200.5}"));
        assert(contains(j, "\"net\":{"));
        assert(contains(j, "\"interface_count\":3"));
        assert(contains(j, "\"proc\":{"));
        assert(contains(j, "\"total\":235"));
        assert(contains(j, "\"running\":4"));
        assert(contains(j, "\"entropy\":{"));
        assert(contains(j, "\"available_bits\":512"));
        assert(contains(j, "\"present\":true"));
        assert(contains(j, "\"self\":{"));
        assert(contains(j, "\"cpu_user_seconds\":2.5"));
        assert(contains(j, "\"cpu_system_seconds\":0.5"));
        assert(contains(j, "\"thermal\":{"));
        assert(contains(j, "\"max_celsius\":67.5"));
        assert(contains(j, "\"sensor_count\":4"));
        assert(contains(j, "\"uptime_seconds\":7200.5"));
    }

    // 3. Three samples — count and the comma separator land correctly.
    {
        Sample arr[3]{};
        for (int i = 0; i < 3; ++i) {
            arr[i].timestamp_nanos    = static_cast<uint64_t>(1000 + i);
            arr[i].level              = Level::L2;
            arr[i].cpu.total_percent  = 10.0 * (i + 1);
            arr[i].cpu.count          = 1;
        }
        std::string doc = samples_to_json(arr, 3);
        assert(contains(doc, "\"count\":3"));
        assert(contains(doc, "\"ts\":1000"));
        assert(contains(doc, "\"ts\":1001"));
        assert(contains(doc, "\"ts\":1002"));
        assert(contains(doc, "\"total_percent\":10"));
        assert(contains(doc, "\"total_percent\":20"));
        assert(contains(doc, "\"total_percent\":30"));
        // 3 sample objects are joined by exactly 2 commas at the top
        // level — those between '},{', not the inner ones.
        size_t boundary = 0, pos = 0;
        while ((pos = doc.find("},{", pos)) != std::string::npos) {
            ++boundary;
            ++pos;
        }
        assert(boundary == 2);
    }

    // 4. NaN / Inf collapse to 0 — JSON has no spec for them, the
    //    daemon never produces them in well-formed paths, but we
    //    guarantee we don't emit invalid JSON if they sneak in.
    {
        Sample s{};
        s.level                = Level::L1;
        s.cpu.total_percent    = std::nan("");
        s.uptime_seconds       = 1.0 / 0.0;          // +Inf
        std::string j = sample_to_json(s);
        assert(!contains(j, "nan"));
        assert(!contains(j, "inf"));
        assert(contains(j, "\"total_percent\":0"));
        assert(contains(j, "\"uptime_seconds\":0"));
    }

    // 4b. A double from a million up is written whole, or with 15 digits
    //     when it has a fraction: %.6g wrote an uptime of 17280042 s as
    //     1.728e+07, 42 s short, and past 115 days the minute the clients
    //     showed could be off by one. Small values keep their 6 digits.
    {
        Sample s{};
        s.level          = Level::L1;
        s.uptime_seconds = 17280042.0;
        assert(contains(sample_to_json(s), "\"uptime_seconds\":17280042}"));
        s.uptime_seconds = 100000059.5;
        assert(contains(sample_to_json(s), "\"uptime_seconds\":100000059.5}"));
        s.uptime_seconds = 7200.5;
        assert(contains(sample_to_json(s), "\"uptime_seconds\":7200.5}"));
        s.uptime_seconds = 1.0 / 3.0;
        assert(contains(sample_to_json(s), "\"uptime_seconds\":0.333333}"));
    }

    // 5. json_unescape: every escape JSON.stringify can emit, \u in
    //    all three UTF-8 widths, and the lenient cases (unknown escape,
    //    trailing backslash, short \u, bad hex digit).
    {
        assert(json_unescape("plain") == "plain");
        assert(json_unescape("a\\\"b\\\\c\\/d") == "a\"b\\c/d");
        assert(json_unescape("\\b\\f\\n\\r\\t") == "\b\f\n\r\t");
        assert(json_unescape("\\u0041") == "A");
        assert(json_unescape("\\u00e9") == "\xC3\xA9");          // é
        assert(json_unescape("\\u0443") == "\xD1\x83");          // у
        assert(json_unescape("\\u20ac") == "\xE2\x82\xAC");      // €
        // A surrogate pair is one character past U+FFFF, in 4 bytes (it
        // was 6, CESU-8: a password with an emoji, escaped, never
        // matched); a lone surrogate is U+FFFD.
        assert(json_unescape("p\\ud83d\\ude00w") == "p\xF0\x9F\x98\x80w");   // 😀
        assert(json_unescape("\\uD83D\\uDE00") == "\xF0\x9F\x98\x80");
        assert(json_unescape("\\ud83dx") == "\xEF\xBF\xBDx");
        assert(json_unescape("\\ude00") == "\xEF\xBF\xBD");
        assert(json_unescape("\\ud83d\\u0041") == "\xEF\xBF\xBD" "A");
        assert(json_unescape("\\q") == "q");
        assert(json_unescape("end\\") == "end\\");
        assert(json_unescape("\\u12") == "\\u12");
        assert(json_unescape("\\u12G4") == "\xEF\xBF\xBD");      // U+FFFD
    }

    // 5b. json_escape, the one implementation the alert payloads, the
    //     LLM client and the TUI share: the named escapes, other control
    //     characters as \u00xx, UTF-8 untouched, and a round trip.
    {
        assert(json_escape("plain") == "plain");
        assert(json_escape("a\"b\\c") == "a\\\"b\\\\c");
        assert(json_escape("\b\f\n\r\t") == "\\b\\f\\n\\r\\t");
        assert(json_escape(std::string("\x01\x1f", 2)) == "\\u0001\\u001f");
        assert(json_escape("\xD1\x83") == "\xD1\x83");                 // у, as is
        assert(json_escape("/") == "/");
        const std::string all = std::string("q\"b\\\x01\n\xE2\x82\xAC", 9);
        assert(json_unescape(json_escape(all)) == all);
        // Not UTF-8 (a process name or a mount point can be any bytes):
        // each byte that starts no well-formed sequence is \ufffd, so the
        // JSON, and a WebSocket text frame of it, stays valid UTF-8.
        assert(json_escape("a\xFF" "b") == "a\\ufffdb");
        assert(json_escape("\xE2\x82") == "\\ufffd\\ufffd");             // cut short
        assert(json_escape("\xC0\xAF") == "\\ufffd\\ufffd");             // overlong '/'
        assert(json_escape("\xE0\x80\xAF") == "\\ufffd\\ufffd\\ufffd");   // overlong, 3 bytes
        assert(json_escape("\xE2\x82" "A") == "\\ufffd\\ufffdA");         // third byte not a continuation
        assert(json_escape("\xED\xA0\x80") == "\\ufffd\\ufffd\\ufffd");   // a surrogate
        assert(json_escape("\xF4\x90\x80\x80") == "\\ufffd\\ufffd\\ufffd\\ufffd");  // > U+10FFFF
        assert(json_escape("\xF0\x9F\x98\x80\xEF\xBF\xBD") == "\xF0\x9F\x98\x80\xEF\xBF\xBD");
        assert(json_escape("\xE0\xA0\x80\xF0\x90\x80\x80") == "\xE0\xA0\x80\xF0\x90\x80\x80");
        assert(json_escape("\x80") == "\\ufffd");
        assert(json_unescape(json_escape("x\xFE")) == "x\xEF\xBF\xBD");
    }

    // 6. json_get_string: the login body as the SPA and the TUI send
    //    it, with escapes in the password, whitespace around the colon,
    //    a quote inside the value, and the failure cases.
    {
        std::string v;
        assert(json_get_string("{\"password\":\"hunter2\"}", "password", &v));
        assert(v == "hunter2");
        // A password containing " and \ — JSON.stringify output.
        assert(json_get_string("{\"password\":\"pa\\\"ss\\\\w\"}", "password", &v));
        assert(v == "pa\"ss\\w");
        assert(json_get_string("{ \"password\" :\t\"x y\" , \"o\": 1 }", "password", &v));
        assert(v == "x y");
        assert(json_get_string("{\"password\":\"\\u0441\\u043b\\u043e\\u0432\\u043e\"}", "password", &v));
        assert(v == "слово");
        assert(json_get_string("{\"password\":\"\"}", "password", &v) && v.empty());

        assert(!json_get_string("{\"user\":\"x\"}", "password", &v));
        assert(!json_get_string("{\"password\":123}", "password", &v));
        // The key inside an earlier value is a value, not the key: the
        // first match took "y" as the password here.
        assert(json_get_string("{\"user\":\"password\",\"x\":\"y\",\"password\":\"abc\"}", "password", &v));
        assert(v == "abc");
        assert(json_get_string("{\"a\":\"\\\"password\\\":\",\n \"password\" : \"z\"}", "password", &v));
        assert(v == "z");
        assert(!json_get_string("{\"user\":\"password\"}", "password", &v));
        assert(!json_get_string("{\"password\":\"unterminated", "password", &v));
        assert(!json_get_string("{\"password\":\"esc\\\"", "password", &v));
        assert(!json_get_string("{}", nullptr, &v));
        assert(!json_get_string("{}", "password", nullptr));
    }

    // 7. "folded":true marks a record folded from finer samples; a live
    //    sample (and every unfolded record) has no such key.
    {
        Sample s{};
        s.timestamp_nanos = 5;
        s.level = Level::L1;
        assert(sample_to_json(s).find("folded") == std::string::npos);
        s.folded = true;
        const std::string j = sample_to_json(s);
        assert(j.find("\"level\":1,\"folded\":true,\"groups\":[],\"cpu\":{") != std::string::npos);
    }

    // 8. detail_to_json: cores, disks, interfaces, filesystems, names
    //    escaped; samples_to_json adds it as "detail" only when given and
    //    not empty.
    {
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->ncores = 1;
        d->cores[0].user_percent = 12.5;
        d->cores[0].id = 2;                       // cpu2: the one before it offline
        d->ndisks = 1;
        std::snprintf(d->disks[0].name, sizeof(d->disks[0].name), "sda");
        d->disks[0].busy_percent = 40.0;
        d->nifaces = 1;
        std::snprintf(d->ifaces[0].name, sizeof(d->ifaces[0].name), "eth0");
        d->ifaces[0].up = 1;
        d->nmounts = 1;
        std::snprintf(d->mounts[0].mount, sizeof(d->mounts[0].mount), "/mnt/a \"b\"");
        std::snprintf(d->mounts[0].type,  sizeof(d->mounts[0].type),  "ext4");
        d->mounts[0].total_bytes = 1000;
        const std::string j = detail_to_json(*d);
        assert(j.front() == '{' && j.back() == '}');
        assert(contains(j, "\"cores\":[{\"id\":2,\"total_percent\":0,\"user_percent\":12.5,"));
        assert(contains(j, "\"disks\":[{\"name\":\"sda\","));
        assert(contains(j, "\"busy_percent\":40}"));
        assert(contains(j, "\"interfaces\":[{\"name\":\"eth0\",") && contains(j, "\"up\":true}"));
        assert(contains(j, "\"mount\":\"/mnt/a \\\"b\\\"\",\"type\":\"ext4\","));
        assert(contains(j, "\"total_bytes\":1000,"));

        d->ncores = d->ndisks = d->nifaces = d->nmounts = 0;
        assert(detail_to_json(*d) ==
               "{\"collected\":[],\"cores\":[],\"disks\":[],\"interfaces\":[],\"filesystems\":[],"
               "\"processes\":[],\"pools\":[],\"jails\":[],\"datasets\":[],\"gpus\":[],\"zpools\":[],\"vdevs\":[],"
                        "\"dataset_space\":[]}");
        d->collected = kDetailAll;
        assert(contains(detail_to_json(*d), "{\"collected\":[\"cpu.cores\",\"disk.devices\","
                                            "\"net.interfaces\",\"fs.mounts\",\"proc.top\","
                                            "\"zfs.pools\",\"jails.list\",\"zfs.datasets\","
                                            "\"gpu.devices\",\"zpool.pools\",\"zpool.vdevs\",\"zpool.datasets\"],"
                                            "\"cores\":[]"));
        // The processes: names escaped (not UTF-8 included), the state a
        // letter.
        d->nprocs = 2;
        d->procs[0] = budyk_process_c{ 77, "bad\xFF\"name", 'R', 3, 12.5, 4096 };
        d->procs[1] = budyk_process_c{ 1, "init", '\0', 1, 0.0, 0 };
        assert(contains(detail_to_json(*d),
                        "\"processes\":[{\"pid\":77,\"name\":\"bad\\ufffd\\\"name\",\"state\":\"R\","
                        "\"threads\":3,\"cpu_percent\":12.5,\"rss_bytes\":4096},"
                        "{\"pid\":1,\"name\":\"init\",\"state\":\"\",\"threads\":1,"
                        "\"cpu_percent\":0,\"rss_bytes\":0}],\"pools\":[],\"jails\":[],"
                        "\"datasets\":[],\"gpus\":[],\"zpools\":[],\"vdevs\":[],"
                        "\"dataset_space\":[]}"));
        d->nprocs = 0;
        // The pools: a name escaped as the others are (a pool's name is
        // ASCII to ZFS, but the kstat directory's is anyone's bytes).
        d->npools = 2;
        d->pools[0] = budyk_pool_c{ "tank", "ONLINE" };
        d->pools[1] = budyk_pool_c{ "back\"up.1", "DEGRADED" };
        assert(contains(detail_to_json(*d),
                        "\"pools\":[{\"name\":\"tank\",\"state\":\"ONLINE\"},"
                        "{\"name\":\"back\\\"up.1\",\"state\":\"DEGRADED\"}],\"jails\":[],"
                        "\"datasets\":[],\"gpus\":[],\"zpools\":[],\"vdevs\":[],"
                        "\"dataset_space\":[]}"));
        d->npools = 0;
        // The jails: their names, hostnames and paths are anyone's bytes
        // (jail(8) takes them as given), escaped and made valid UTF-8.
        d->njails = 2;
        d->jails[0] = budyk_jail_c{};
        std::snprintf(d->jails[0].name, sizeof(d->jails[0].name), "www");
        std::snprintf(d->jails[0].hostname, sizeof(d->jails[0].hostname), "www.example");
        std::snprintf(d->jails[0].path, sizeof(d->jails[0].path), "/jails/www");
        d->jails[0].jid = 3;
        d->jails[0].vnet = 1;
        d->jails[0].processes = 12;
        d->jails[0].cpu_percent = 2.5;
        d->jails[0].rss_bytes = 1048576;
        d->jails[1] = budyk_jail_c{};
        std::snprintf(d->jails[1].name, sizeof(d->jails[1].name), "b\"ad\xFF");
        d->jails[1].jid = 7;
        // Its RACCT: null without it (the limits are not read then);
        // with it, every resource and the limits it has.
        d->jails[1].racct_limit[0] = 5;
        assert(contains(detail_to_json(*d),
                        "\"jails\":[{\"jid\":3,\"name\":\"www\",\"hostname\":\"www.example\","
                        "\"path\":\"/jails/www\",\"vnet\":true,\"processes\":12,"
                        "\"cpu_percent\":2.5,\"rss_bytes\":1048576,\"racct\":null,\"net\":null},"
                        "{\"jid\":7,\"name\":\"b\\\"ad\\ufffd\",\"hostname\":\"\",\"path\":\"\","
                        "\"vnet\":false,\"processes\":0,\"cpu_percent\":0,\"rss_bytes\":0,"
                        "\"racct\":null,\"net\":null}],"
                        "\"datasets\":[],\"gpus\":[],\"zpools\":[],\"vdevs\":[],"
                        "\"dataset_space\":[]}"));
        d->jails[0].has_racct = 1;
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
            d->jails[0].racct[r]       = static_cast<uint64_t>(r) * 10;
            d->jails[0].racct_limit[r] = BUDYK_RACCT_NO_LIMIT;
        }
        d->jails[0].racct_limit[BUDYK_RACCT_MEMORYUSE] = 268435456;
        d->jails[0].racct_limit[BUDYK_RACCT_PCPU]      = 50;
        assert(contains(detail_to_json(*d),
                        "\"rss_bytes\":1048576,\"racct\":{\"memoryuse\":0,\"vmemoryuse\":10,"
                        "\"swapuse\":20,\"maxproc\":30,\"nthr\":40,\"openfiles\":50,\"pcpu\":60,"
                        "\"readbps\":70,\"writebps\":80,\"readiops\":90,\"writeiops\":100,"
                        "\"limits\":{\"memoryuse\":268435456,\"pcpu\":50}},\"net\":null},"));
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) d->jails[0].racct_limit[r] = BUDYK_RACCT_NO_LIMIT;
        assert(contains(detail_to_json(*d), "\"writeiops\":100,\"limits\":{}},\"net\":null},"));
        // Its traffic: null without (rates left over are not shown).
        d->jails[0].rx_bytes_per_sec   = 1500;
        d->jails[0].tx_bytes_per_sec   = 64;
        d->jails[0].rx_packets_per_sec = 2.5;
        d->jails[0].tx_packets_per_sec = 0;
        assert(contains(detail_to_json(*d), "\"limits\":{}},\"net\":null},"));
        d->jails[0].has_net = 1;
        assert(contains(detail_to_json(*d),
                        "\"limits\":{}},\"net\":{\"rx_bytes_per_sec\":1500,\"tx_bytes_per_sec\":64,"
                        "\"rx_packets_per_sec\":2.5,\"tx_packets_per_sec\":0}},"));
        d->njails = 0;
        // The datasets: a name is the dataset's, blanks and all (ZFS
        // allows them), escaped as the others are.
        d->ndatasets = 2;
        d->datasets[0] = budyk_dataset_c{};
        std::snprintf(d->datasets[0].name, sizeof(d->datasets[0].name), "tank/home dir");
        d->datasets[0].read_bytes_per_sec  = 4096;
        d->datasets[0].write_bytes_per_sec = 1048576;
        d->datasets[0].reads_per_sec       = 1.5;
        d->datasets[0].writes_per_sec      = 256.0;
        d->datasets[1] = budyk_dataset_c{};
        std::snprintf(d->datasets[1].name, sizeof(d->datasets[1].name), "tank/b\"ad\xFF@snap");
        assert(contains(detail_to_json(*d),
                        "\"jails\":[],\"datasets\":[{\"name\":\"tank/home dir\","
                        "\"read_bytes_per_sec\":4096,\"write_bytes_per_sec\":1048576,"
                        "\"reads_per_sec\":1.5,\"writes_per_sec\":256},"
                        "{\"name\":\"tank/b\\\"ad\\ufffd@snap\",\"read_bytes_per_sec\":0,"
                        "\"write_bytes_per_sec\":0,\"reads_per_sec\":0,\"writes_per_sec\":0}],\"gpus\":[],\"zpools\":[],\"vdevs\":[],"
                        "\"dataset_space\":[]}"));
        d->ndatasets = 0;
        // The GPUs: null for a value the card does not report, whatever
        // its field holds.
        d->ngpus = 2;
        d->gpus[0] = budyk_gpu_c{};
        std::snprintf(d->gpus[0].name, sizeof(d->gpus[0].name), "Tesla T4, \"rev\" A");
        std::snprintf(d->gpus[0].uuid, sizeof(d->gpus[0].uuid), "GPU-1");
        d->gpus[0].found = BUDYK_GPU_ALL;
        d->gpus[0].util_percent = 40;      d->gpus[0].celsius = 55;
        d->gpus[0].power_watts = 33.5;     d->gpus[0].power_limit_watts = 70;
        d->gpus[0].fan_percent = 0;        d->gpus[0].memory_total = 4096;
        d->gpus[0].memory_used = 1024;
        d->gpus[1] = budyk_gpu_c{};
        d->gpus[1].index = 3;
        d->gpus[1].found = BUDYK_GPU_CELSIUS;
        d->gpus[1].celsius = 41;
        d->gpus[1].memory_total = 9;
        assert(contains(detail_to_json(*d),
                        "\"datasets\":[],\"gpus\":[{\"index\":0,\"name\":\"Tesla T4, \\\"rev\\\" A\",\"uuid\":\"GPU-1\","
                        "\"util_percent\":40,\"memory_total\":4096,\"memory_used\":1024,"
                        "\"memory_percent\":25,\"celsius\":55,\"power_watts\":33.5,"
                        "\"power_limit_watts\":70,\"fan_percent\":0},"
                        "{\"index\":3,\"name\":\"\",\"uuid\":\"\",\"util_percent\":null,"
                        "\"memory_total\":null,\"memory_used\":null,\"memory_percent\":null,"
                        "\"celsius\":41,\"power_watts\":null,\"power_limit_watts\":null,"
                        "\"fan_percent\":null}],\"zpools\":[]"));
        d->ngpus = 0;
        // The pools of zpool(8)'s: null for what it does not tell, whatever
        // the field holds; a vdev inside another has no space of its own.
        d->nzpools = 2;
        d->zpools[0] = budyk_zpool_c{};
        std::snprintf(d->zpools[0].name, sizeof(d->zpools[0].name), "tank");
        std::snprintf(d->zpools[0].state, sizeof(d->zpools[0].state), "DEGRADED");
        d->zpools[0].found = BUDYK_ZPOOL_ALL;
        d->zpools[0].size = 1000;  d->zpools[0].allocated = 250;  d->zpools[0].free = 750;
        d->zpools[0].fragmentation_percent = 7;
        d->zpools[0].disks = 2;    d->zpools[0].disks_unhealthy = 1;
        d->zpools[0].read_bytes_per_sec = 10; d->zpools[0].write_bytes_per_sec = 20;
        d->zpools[0].reads_per_sec = 0.5;     d->zpools[0].writes_per_sec = 1.5;
        d->zpools[0].errors = 4;
        d->zpools[1] = budyk_zpool_c{};
        std::snprintf(d->zpools[1].name, sizeof(d->zpools[1].name), "x");
        std::snprintf(d->zpools[1].state, sizeof(d->zpools[1].state), "FAULTED");
        d->zpools[1].size = 9; d->zpools[1].disks = 9; d->zpools[1].errors = 9;
        d->nvdevs = 2;
        d->vdevs[0] = budyk_vdev_c{};
        std::snprintf(d->vdevs[0].name, sizeof(d->vdevs[0].name), "tank/mirror-0");
        std::snprintf(d->vdevs[0].state, sizeof(d->vdevs[0].state), "DEGRADED");
        d->vdevs[0].size = 1000; d->vdevs[0].allocated = 250;
        d->vdevs[0].read_bytes_per_sec = 10; d->vdevs[0].write_bytes_per_sec = 20;
        d->vdevs[0].reads_per_sec = 0.5;     d->vdevs[0].writes_per_sec = 1.5;
        d->vdevs[1] = budyk_vdev_c{};
        std::snprintf(d->vdevs[1].name, sizeof(d->vdevs[1].name), "tank/a\"b");
        std::snprintf(d->vdevs[1].state, sizeof(d->vdevs[1].state), "FAULTED");
        d->vdevs[1].depth = 1; d->vdevs[1].leaf = 1; d->vdevs[1].size = 5; d->vdevs[1].allocated = 5;
        d->vdevs[1].read_errors = 1; d->vdevs[1].write_errors = 2; d->vdevs[1].checksum_errors = 1;
        assert(contains(detail_to_json(*d),
                        "\"gpus\":[],\"zpools\":[{\"name\":\"tank\",\"state\":\"DEGRADED\",\"size\":1000,"
                        "\"allocated\":250,\"free\":750,\"used_percent\":25,\"fragmentation_percent\":7,"
                        "\"disks\":2,\"disks_unhealthy\":1,\"read_bytes_per_sec\":10,"
                        "\"write_bytes_per_sec\":20,\"reads_per_sec\":0.5,\"writes_per_sec\":1.5,"
                        "\"errors\":4},{\"name\":\"x\",\"state\":\"FAULTED\",\"size\":null,"
                        "\"allocated\":null,\"free\":null,\"used_percent\":null,"
                        "\"fragmentation_percent\":null,\"disks\":null,\"disks_unhealthy\":null,"
                        "\"read_bytes_per_sec\":null,\"write_bytes_per_sec\":null,\"reads_per_sec\":null,"
                        "\"writes_per_sec\":null,\"errors\":null}],"
                        "\"vdevs\":[{\"name\":\"tank/mirror-0\",\"state\":\"DEGRADED\",\"depth\":0,"
                        "\"leaf\":false,\"size\":1000,\"allocated\":250,\"read_bytes_per_sec\":10,"
                        "\"write_bytes_per_sec\":20,\"reads_per_sec\":0.5,\"writes_per_sec\":1.5,"
                        "\"read_errors\":0,\"write_errors\":0,\"checksum_errors\":0},"
                        "{\"name\":\"tank/a\\\"b\",\"state\":\"FAULTED\",\"depth\":1,\"leaf\":true,"
                        "\"size\":5,\"allocated\":null,\"read_bytes_per_sec\":0,\"write_bytes_per_sec\":0,"
                        "\"reads_per_sec\":0,\"writes_per_sec\":0,\"read_errors\":1,\"write_errors\":2,"
                        "\"checksum_errors\":1}],\"dataset_space\":[]}"));
        d->nzpools = d->nvdevs = 0;

        // The datasets' space: a quota of none is null; not read, the
        // totals are.
        d->nspaces = 2;
        d->spaces[0] = budyk_dataset_space_c{};
        std::snprintf(d->spaces[0].name, sizeof(d->spaces[0].name), "tank/a\"b");
        d->spaces[0].used = 750;       d->spaces[0].available = 250;
        d->spaces[0].referenced = 500; d->spaces[0].used_by_snapshots = 200; d->spaces[0].quota = 1000;
        d->spaces[1] = budyk_dataset_space_c{};
        std::snprintf(d->spaces[1].name, sizeof(d->spaces[1].name), "tank/vol");
        d->spaces[1].volume = 1;
        assert(contains(detail_to_json(*d),
                        "\"vdevs\":[],\"dataset_space\":[{\"name\":\"tank/a\\\"b\",\"volume\":false,"
                        "\"used\":750,\"available\":250,\"used_percent\":75,\"referenced\":500,"
                        "\"used_by_snapshots\":200,\"quota\":1000},{\"name\":\"tank/vol\",\"volume\":true,"
                        "\"used\":0,\"available\":0,\"used_percent\":0,\"referenced\":0,"
                        "\"used_by_snapshots\":0,\"quota\":null}]}"));
        d->nspaces = 0;
        assert(contains(sample_to_json(Sample{}),
                        "\"errors\":0,\"dataset_count\":null,\"max_dataset_used_percent\":null,"
                        "\"used_by_snapshots\":null,\"present\":false}"));
        d->collected = kDetailDisks | kDetailMounts;
        assert(contains(detail_to_json(*d), "{\"collected\":[\"disk.devices\",\"fs.mounts\"],\"cores\""));
        d->baseline = kDetailCores | kDetailInterfaces;
        assert(contains(detail_to_json(*d), "\"fs.mounts\"],\"baseline\":[\"cpu.cores\","
                                            "\"net.interfaces\"],\"cores\":["));
        d->baseline = 0;

        Sample x{};
        x.level = Level::L3;
        const std::string with = samples_to_json(&x, 1, &j);
        assert(contains(with, "}],\"detail\":{\"collected\":[],\"cores\":[") && with.back() == '\n');
        const std::string empty;
        assert(!contains(samples_to_json(&x, 1, &empty), "detail"));
        assert(!contains(samples_to_json(&x, 1), "detail"));
    }

    // 9. "groups" names the groups a sample has, in bit order, file_watch
    //    and the v8 ones included.
    {
        Sample s{};
        s.groups = kGroupsMinimal | kGroupFileWatch | kGroupClock;
        assert(contains(sample_to_json(s),
                        "\"groups\":[\"cpu\",\"mem\",\"swap\",\"load\",\"file_watch\","
                        "\"uptime\",\"clock\"],\"cpu\":{"));
        assert(!contains(sample_to_json(s), "baseline"));
        s.baseline = kGroupDisk | kGroupTcp;
        assert(contains(sample_to_json(s), "\"clock\"],\"baseline\":[\"disk\",\"tcp\"],\"cpu\":{"));
        s.baseline = 0;
        s.groups = kGroupsAll;
        const std::string all = sample_to_json(s);
        for (const char* g : { "\"disk\"", "\"net\"", "\"proc\"", "\"entropy\"", "\"self\"",
                               "\"thermal\"", "\"tcp\"", "\"udp\"", "\"fs\"" }) {
            assert(contains(all.substr(0, all.find("\"cpu\":{")), g));
        }
    }

    // 10. alerts_to_json: oldest first, the strings escaped.
    {
        const AlertEvent a[] = {
            { 5, "critical", "disk \"full\"", "line1\nline2" },
            { 6, "info", "x", "" },
        };
        const std::string j = alerts_to_json(a, 2);
        assert(j == "{\"count\":2,\"alerts\":[{\"ts\":5,\"severity\":\"critical\","
                    "\"rule\":\"disk \\\"full\\\"\",\"message\":\"line1\\nline2\"},"
                    "{\"ts\":6,\"severity\":\"info\",\"rule\":\"x\",\"message\":\"\"}]}\n");
        assert(alerts_to_json(nullptr, 0) == "{\"count\":0,\"alerts\":[]}\n");
    }

    // 10b. alerts_to_json with a byte budget (the WebSocket frame): the
    //      newest that fit, oldest first, and how many were left out. A
    //      tick's 256 alerts of 4 KiB messages of control bytes, each
    //      escaped to six, came to 6 MiB in one frame.
    {
        std::vector<AlertEvent> many;
        for (uint64_t i = 0; i < 256; ++i) {
            many.push_back({i, "warning", "r", std::string(4096, '\x01')});
        }
        const std::string all = alerts_to_json(many.data(), many.size());
        assert(all.size() > 6u * 1024 * 1024);
        const std::string cut = alerts_to_json(many.data(), many.size(), kMaxAlertsFrameBytes);
        assert(cut.size() <= kMaxAlertsFrameBytes);
        assert(cut.find("\"omitted\":") != std::string::npos);
        // The newest kept: ts 255 last, and as many before it as fit.
        assert(cut.find("{\"ts\":255,") != std::string::npos);
        assert(cut.find("{\"ts\":0,") == std::string::npos);
        const size_t kept = static_cast<size_t>(std::count(cut.begin(), cut.end(), '{')) - 1;
        assert(kept >= 9);                     // some 24.6 KB each
        char head[64];
        std::snprintf(head, sizeof(head), "{\"count\":%zu,\"omitted\":%zu,", kept, 256 - kept);
        assert(cut.compare(0, std::strlen(head), head) == 0);
        // Small alerts all fit: no "omitted".
        const AlertEvent a[] = { { 5, "info", "x", "y" }, { 6, "info", "x", "z" } };
        assert(alerts_to_json(a, 2, kMaxAlertsFrameBytes) == alerts_to_json(a, 2));
        // None fits: none, all counted.
        assert(alerts_to_json(a, 2, 10) == "{\"count\":0,\"omitted\":2,\"alerts\":[]}\n");
    }

    // 11. utf8_sanitize: well-formed UTF-8 and ASCII (control characters
    //     too) pass; a stray byte, a truncated sequence, an overlong form
    //     and a surrogate each become U+FFFD, byte by byte.
    {
        assert(utf8_sanitize("") == "");
        assert(utf8_sanitize("plain\n\t text") == "plain\n\t text");
        assert(utf8_sanitize("\xD0\xB1\xD1\x83\xD0\xB4\xD0\xB8\xD0\xBA") ==
               "\xD0\xB1\xD1\x83\xD0\xB4\xD0\xB8\xD0\xBA");           // будик
        assert(utf8_sanitize("\xF0\x9F\x98\x80") == "\xF0\x9F\x98\x80");   // U+1F600
        assert(utf8_sanitize("a\xFFz") == "a\xEF\xBF\xBDz");
        assert(utf8_sanitize("a\xD0") == "a\xEF\xBF\xBD");                // cut short
        assert(utf8_sanitize("\xC0\xAF") == "\xEF\xBF\xBD\xEF\xBF\xBD");  // overlong '/'
        assert(utf8_sanitize("\xED\xA0\x80") == "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD");
    }

    std::printf("test_json: PASS\n");
    return 0;
}
