// SPDX-License-Identifier: BSD-3-Clause
// The Prometheus export: the text format, each group's and list's newest
// reading and its age, the label escapes, the scraper's token.
#include "core/metric_set.h"
#include "web/prometheus.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace budyk;

namespace {

constexpr uint64_t kSec = 1000000000ULL;

bool has(const std::string& text, const std::string& line) {
    return text.find("\n" + line + "\n") != std::string::npos ||
           text.compare(0, line.size() + 1, line + "\n") == 0;
}

bool mentions(const std::string& text, const std::string& what) {
    return text.find(what) != std::string::npos;
}

// The format as Prometheus reads it: each family's HELP and TYPE before
// its samples, its samples together, a name of [a-zA-Z_:][a-zA-Z0-9_:]*,
// labels of `name="value"` with only \\ \" \n escaped, no series twice,
// no byte that is not UTF-8 (checked by the escapes' own test).
void validate(const std::string& text) {
    assert(!text.empty() && text.back() == '\n');
    std::set<std::string> families, series;
    std::string current;
    size_t at = 0;
    while (at < text.size()) {
        const size_t nl = text.find('\n', at);
        assert(nl != std::string::npos);
        const std::string line = text.substr(at, nl - at);
        at = nl + 1;
        assert(!line.empty());
        if (line.compare(0, 7, "# HELP ") == 0) {
            const std::string name = line.substr(7, line.find(' ', 7) - 7);
            assert(families.insert(name).second);   // a family once
            current = name;
            continue;
        }
        if (line.compare(0, 7, "# TYPE ") == 0) {
            const std::string rest = line.substr(7);
            assert(rest == current + " gauge" || rest == current + " counter");
            continue;
        }
        assert(line[0] != '#');
        size_t i = 0;
        const auto name_char = [](char c, bool first) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == ':' ||
                   (!first && c >= '0' && c <= '9');
        };
        while (i < line.size() && name_char(line[i], i == 0)) ++i;
        const std::string name = line.substr(0, i);
        assert(!name.empty() && name == current);   // in its family's run
        std::string labels;
        if (i < line.size() && line[i] == '{') {
            const size_t open = i++;
            for (;;) {
                const size_t k = i;
                while (i < line.size() && name_char(line[i], i == k)) ++i;
                assert(i > k && line[i] == '=' && line[i + 1] == '"');
                i += 2;
                while (line[i] != '"') {
                    assert(line[i] != '\n');
                    if (line[i] == '\\') {
                        assert(line[i + 1] == '\\' || line[i + 1] == '"' || line[i + 1] == 'n');
                        ++i;
                    }
                    ++i;
                }
                ++i;
                if (line[i] == ',') { ++i; continue; }
                assert(line[i] == '}');
                break;
            }
            labels = line.substr(open, i + 1 - open);
            ++i;
        }
        assert(line[i] == ' ');
        const std::string value = line.substr(i + 1);
        assert(!value.empty() && value.find(' ') == std::string::npos);
        if (value != "NaN" && value != "+Inf" && value != "-Inf") {
            char* end = nullptr;
            std::strtod(value.c_str(), &end);
            assert(end != nullptr && *end == '\0');
        }
        assert(series.insert(name + labels).second);   // no series twice
    }
}

// OpenMetrics 1.0.0's own rules, on top of the text format's: each
// family's TYPE, UNIT and HELP before its samples, the unit the end of
// the family's name, no unescaped quote in a HELP, a counter's samples
// named with _total and an info's with _info, `# EOF` last and once.
void validate_openmetrics(const std::string& text) {
    const std::string eof = "# EOF\n";
    assert(text.size() >= eof.size() && text.compare(text.size() - eof.size(), eof.size(), eof) == 0);
    std::set<std::string> families;
    std::string family, type;
    int counters = 0, infos = 0, units = 0;
    size_t at = 0;
    while (at < text.size() - eof.size()) {
        const size_t nl = text.find('\n', at);
        const std::string line = text.substr(at, nl - at);
        at = nl + 1;
        if (line.compare(0, 7, "# TYPE ") == 0) {
            const size_t sp = line.find(' ', 7);
            family = line.substr(7, sp - 7);
            type   = line.substr(sp + 1);
            assert(type == "gauge" || type == "counter" || type == "info");
            assert(families.insert(family).second);
            const bool total = family.size() > 6 && family.compare(family.size() - 6, 6, "_total") == 0;
            assert(type != "counter" || !total);
            assert(type != "info" || family.find("_info") == std::string::npos);
            counters += type == "counter" ? 1 : 0;
            infos    += type == "info" ? 1 : 0;
            continue;
        }
        if (line.compare(0, 7, "# UNIT ") == 0) {
            const size_t sp = line.find(' ', 7);
            assert(line.substr(7, sp - 7) == family && type != "info");
            const std::string tail = "_" + line.substr(sp + 1);
            assert(family.size() > tail.size() &&
                   family.compare(family.size() - tail.size(), tail.size(), tail) == 0);
            ++units;
            continue;
        }
        if (line.compare(0, 7, "# HELP ") == 0) {
            assert(line.compare(7, family.size() + 1, family + " ") == 0);
            assert(line.find('"') == std::string::npos && line.find('\\') == std::string::npos);
            continue;
        }
        assert(line[0] != '#');
        const std::string name = line.substr(0, line.find_first_of("{ "));
        assert(name == family + (type == "counter" ? "_total" : type == "info" ? "_info" : ""));
        if (type == "info") assert(line.compare(line.size() - 2, 2, " 1") == 0);
    }
    assert(infos >= 1);   // budyk_build
    (void)counters; (void)units;
}

std::string samples_of(const std::string& text) {
    std::string out;
    size_t at = 0;
    while (at < text.size()) {
        const size_t nl = text.find('\n', at);
        if (text[at] != '#') out.append(text, at, nl + 1 - at);
        at = nl + 1;
    }
    return out;
}

// The text format, returned, with OpenMetrics' held to its own rules and
// to the same samples: a scraper that takes the other format keeps its
// series.
std::string both(const MetricsSnapshot& m, const MetricsInfo& info) {
    const std::string om = prometheus_text(m, info, MetricsFormat::OpenMetrics);
    validate_openmetrics(om);
    std::string text = prometheus_text(m, info);
    assert(text.find("# EOF") == std::string::npos && text.find("# UNIT") == std::string::npos);
    assert(samples_of(text) == samples_of(om));
    return text;
}

std::string write_file(const std::string& content) {
    char path[] = "/tmp/budyk_token_XXXXXX";
    const int fd = mkstemp(path);
    assert(fd >= 0);
    assert(write(fd, content.data(), content.size()) == static_cast<ssize_t>(content.size()));
    close(fd);
    return path;
}

} // namespace

int main() {
    // 1. Label values: valid UTF-8, \ " and a newline escaped, nothing else.
    {
        assert(prom_label_escape("eth0") == "eth0");
        assert(prom_label_escape("a\"b\\c\nd\te") == "a\\\"b\\\\c\\nd\te");
        assert(prom_label_escape("x\xffy") == "x\xef\xbf\xbdy");          // U+FFFD
        assert(prom_label_escape("\xd0\xb1\xd1\x83") == "\xd0\xb1\xd1\x83");   // UTF-8 passes
        assert(prom_label_escape("") == "");
    }

    // 1b. The format a scraper asks for (Accept): OpenMetrics 1.0.0 where
    //     it is named and text/plain is not wanted more.
    {
        const auto om = [](const char* accept) {
            return metrics_format(accept) == MetricsFormat::OpenMetrics;
        };
        // Prometheus 3's and 2.4x's own headers, then an old one's, which
        // names a version this does not write.
        assert(om("application/openmetrics-text;version=1.0.0;escaping=allow-utf-8;q=0.5,"
                  "application/openmetrics-text;version=0.0.1;q=0.4,"
                  "text/plain;version=1.0.0;escaping=allow-utf-8;q=0.3,"
                  "text/plain;version=0.0.4;q=0.2,*/*;q=0.1"));
        assert(om("application/openmetrics-text;version=1.0.0,"
                  "application/openmetrics-text;version=0.0.1;q=0.75,text/plain;version=0.0.4;q=0.5,"
                  "*/*;q=0.1"));
        assert(!om("application/openmetrics-text; version=0.0.1,text/plain;version=0.0.4;q=0.5,*/*;q=0.1"));
        // scrape_protocols with the text format first.
        assert(!om("text/plain;version=0.0.4;q=0.6,application/openmetrics-text;version=1.0.0;q=0.5,*/*;q=0.4"));
        // No header, curl, a browser, and wildcards.
        assert(!om("") && !om("*/*") && !om("text/*") && !om("application/*"));
        assert(!om("text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8"));
        assert(om("application/openmetrics-text"));
        assert(om(" Application/OpenMetrics-Text ; Version=\"1.0.0\" ; charset=utf-8 ; Q=0.7 , */* ; q=0.1 "));
        // A wildcard wants the text at its q, unless text/plain is named.
        assert(!om("application/openmetrics-text;q=0.5,*/*"));
        assert(!om("application/openmetrics-text;q=0.5,text/*;q=0.6,*/*;q=0.1"));
        assert(om("*/*,application/openmetrics-text;q=0.5,text/plain;q=0.1"));
        assert(om("application/openmetrics-text;q=0.5,text/plain;q=0.5"));
        // Refused, or a q that does not read.
        assert(!om("application/openmetrics-text;q=0") && !om("application/openmetrics-text;q=0.000"));
        assert(!om("application/openmetrics-text;q=2") && !om("application/openmetrics-text;q=1.001"));
        assert(!om("application/openmetrics-text;q=x") && !om("application/openmetrics-text;q=0.1234"));
        assert(!om("application/openmetrics-text;q=-1") && !om("application/openmetrics-text;q="));
        assert(om("application/openmetrics-text;q=1.000") && om("application/openmetrics-text;q=0.001"));
        // What is not a list of media ranges.
        assert(!om(",,;;,=") && !om("\"application/openmetrics-text") && !om("\"\\"));
        assert(!om("x;y=\"a,application/openmetrics-text\"") && om("x;y=\"a,b\",application/openmetrics-text"));
        assert(std::string(prometheus_content_type(MetricsFormat::OpenMetrics)) ==
               "application/openmetrics-text; version=1.0.0; charset=utf-8");
        assert(std::string(prometheus_content_type()) == "text/plain; version=0.0.4; charset=utf-8");
    }

    // 2. The token in the Authorization header: Bearer in any case, the
    //    token whole, nothing for an empty token.
    {
        const std::string t = "0123456789abcdef0123";
        assert(bearer_matches("Bearer " + t, t));
        assert(bearer_matches("bearer " + t, t));
        assert(bearer_matches("BEARER   " + t, t));
        assert(!bearer_matches("Bearer " + t + "x", t));
        assert(!bearer_matches("Bearer " + t.substr(0, t.size() - 1), t));
        assert(!bearer_matches("Bearer 1123456789abcdef0123", t));
        assert(!bearer_matches("Basic " + t, t));
        assert(!bearer_matches("Bearer", t));
        assert(!bearer_matches("", t));
        assert(!bearer_matches("Bearer ", ""));
        assert(!bearer_matches("Bearer x", ""));
        assert(!bearer_matches(t, t));
    }

    // 3. The token file: the first line, blanks at its ends gone; 16 bytes
    //    at least, printable ASCII; at most 4 KiB; a regular file.
    {
        std::string tok, why;
        std::string p = write_file("  abcdef0123456789abcdef \r\nsecond line\n");
        assert(load_metrics_token(p.c_str(), &tok, &why) == 0 && tok == "abcdef0123456789abcdef");
        unlink(p.c_str());

        tok = "kept";
        p = write_file("short-token\n");
        assert(load_metrics_token(p.c_str(), &tok, &why) == -EINVAL);
        assert(mentions(why, "11 bytes") && mentions(why, "16 or more") && tok == "kept");
        unlink(p.c_str());

        p = write_file("abcdef0123456789 abcdef\n");
        assert(load_metrics_token(p.c_str(), &tok, &why) == -EINVAL && mentions(why, "printable ASCII"));
        unlink(p.c_str());

        p = write_file("abcdef0123456789\xc3\xa9xyz\n");
        assert(load_metrics_token(p.c_str(), &tok, &why) == -EINVAL);
        unlink(p.c_str());

        p = write_file(std::string(4097, 'a'));
        assert(load_metrics_token(p.c_str(), &tok, &why) == -EFBIG && mentions(why, "4 KiB"));
        unlink(p.c_str());

        p = write_file(std::string(4096, 'a'));
        assert(load_metrics_token(p.c_str(), &tok, &why) == 0 && tok.size() == 4096);
        unlink(p.c_str());

        p = write_file("");
        assert(load_metrics_token(p.c_str(), &tok, &why) == -EINVAL && mentions(why, "0 bytes"));
        unlink(p.c_str());

        assert(load_metrics_token("/nonexistent/budyk.token", &tok, &why) == -ENOENT);
        assert(load_metrics_token("/", &tok, &why) == -EINVAL && why == "not a regular file");
        assert(load_metrics_token(nullptr, &tok, &why) == -EINVAL);
    }

    // 4. A reading is served for twice the slowest level's interval.
    {
        assert(metrics_max_age_ns(300, 30, 1, 0) == 600 * kSec);
        assert(metrics_max_age_ns(300, 30, 1, 1800 * 1000) == 3600 * kSec);
        assert(metrics_max_age_ns(10, 30, 1, 500) == 60 * kSec);
        assert(metrics_max_age_ns(0, 0, 0, 0) == 0);
    }

    // 5. Nothing read yet: the build only, valid.
    {
        MetricsSnapshot m;
        MetricsInfo info;
        info.version = "1.2.3";
        const std::string t = both(m, info);
        validate(t);
        assert(has(t, "budyk_build_info{version=\"1.2.3\"} 1"));
        assert(!mentions(t, "budyk_collection_level") && !mentions(t, "budyk_last_read"));
        assert(!mentions(t, "budyk_cpu"));
    }

    auto d = std::make_unique<budyk_detail_c>();
    MetricsSnapshot m;

    // 6. A tick of cpu, mem, fs, clock, zfs (not on this host) and the
    //    jails, with their lists: each in the text, as read.
    {
        Sample s{};
        s.timestamp_nanos = 100 * kSec + 250 * 1000000ULL;
        s.level = Level::L2;
        s.groups = kGroupCpu | kGroupMem | kGroupFs | kGroupClock | kGroupZfs | kGroupJails;
        s.baseline = kGroupDisk;   // a baseline is not a reading
        s.cpu = CpuStats{12.5, 4, 8, 3, 1, 0.5, 0, 87.5};
        s.mem = MemStats{8589934592ULL, 4294967296ULL, 50};
        s.fs.present = true; s.fs.count = 2; s.fs.max_used_percent = 91;
        s.clock.present = true; s.clock.offset_ms = 1500; s.clock.max_error_ms = 20; s.clock.synced = true;
        s.zfs.present = false;
        s.jails.present = true; s.jails.count = 1; s.jails.cpu_percent = 33.5;
        s.disk.read_bytes_per_sec = 999;

        d->collected = kDetailCores | kDetailMounts | kDetailJails | kDetailPools;
        d->ncores = 2;
        d->cores[0] = budyk_core_c{10, 5, 3, 1, 1, 0, 90, 0};
        d->cores[1] = budyk_core_c{20, 10, 6, 2, 2, 0, 80, 3};   // cpu3: cpu1, cpu2 offline
        d->nmounts = 2;
        d->mounts[0] = budyk_mount_c{};
        std::strcpy(d->mounts[0].mount, "/");
        std::strcpy(d->mounts[0].type, "ext4");
        std::strcpy(d->mounts[0].device, "/dev/sda1");
        d->mounts[0].total_bytes = 1000; d->mounts[0].used_percent = 91;
        d->mounts[1] = budyk_mount_c{};
        std::strcpy(d->mounts[1].mount, "/mnt/a \"b\"\\c");
        std::strcpy(d->mounts[1].type, "nfs");
        std::strcpy(d->mounts[1].device, "srv:/x");
        d->njails = 1;
        d->jails[0] = budyk_jail_c{};
        std::strcpy(d->jails[0].name, "www");
        std::strcpy(d->jails[0].hostname, "www.example");
        std::strcpy(d->jails[0].path, "/jails/www");
        d->jails[0].jid = 7; d->jails[0].vnet = 1; d->jails[0].processes = 12;
        d->jails[0].cpu_percent = 33.5; d->jails[0].rss_bytes = 1048576;
        d->npools = 0;
        // Lists the tick did not collect are not taken, whatever they hold.
        d->ndisks = 1;
        std::strcpy(d->disks[0].name, "sda");
        m.update(s, d.get());

        MetricsInfo info;
        info.version = "1.2.3";
        info.max_age_ns = 600 * kSec;
        info.now_ns = 110 * kSec;
        const std::string t = both(m, info);
        validate(t);
        assert(has(t, "budyk_collection_level 2"));
        assert(has(t, "budyk_last_read_timestamp_seconds{group=\"cpu\"} 100.250"));
        assert(has(t, "budyk_last_read_timestamp_seconds{group=\"cpu.cores\"} 100.250"));
        assert(!mentions(t, "{group=\"disk\"}") && !mentions(t, "{group=\"disk.devices\"}"));
        assert(!mentions(t, "budyk_disk"));
        assert(has(t, "budyk_cpu_usage_percent 12.5"));
        assert(has(t, "budyk_cpu_mode_percent{mode=\"user\"} 8"));
        assert(has(t, "budyk_cpu_mode_percent{mode=\"idle\"} 87.5"));
        assert(has(t, "budyk_cpus 4"));
        assert(has(t, "budyk_cpu_core_usage_percent{cpu=\"0\"} 10"));
        assert(has(t, "budyk_cpu_core_usage_percent{cpu=\"3\"} 20"));
        assert(has(t, "budyk_cpu_core_mode_percent{cpu=\"3\",mode=\"system\"} 6"));
        assert(has(t, "budyk_memory_total_bytes 8589934592"));
        assert(has(t, "budyk_memory_available_percent 50"));
        assert(!mentions(t, "budyk_swap") && !mentions(t, "budyk_load1"));
        assert(has(t, "budyk_filesystems 2"));
        assert(has(t, "budyk_filesystem_size_bytes{mountpoint=\"/\",fstype=\"ext4\",device=\"/dev/sda1\"} 1000"));
        assert(has(t, "budyk_filesystem_used_bytes{mountpoint=\"/mnt/a \\\"b\\\"\\\\c\",fstype=\"nfs\",device=\"srv:/x\"} 0"));
        assert(has(t, "budyk_clock_offset_seconds 1.5"));
        assert(has(t, "budyk_clock_max_error_seconds 0.02"));
        assert(has(t, "budyk_clock_synced 1"));
        // ZFS read, not on this host: said, and nothing else of it.
        assert(has(t, "budyk_group_present{group=\"zfs\"} 0"));
        assert(has(t, "budyk_group_present{group=\"jails\"} 1"));
        assert(!mentions(t, "budyk_zfs_"));
        assert(has(t, "budyk_jails 1"));
        assert(has(t, "budyk_jail_info{jail=\"www\",jid=\"7\",hostname=\"www.example\",path=\"/jails/www\",vnet=\"1\"} 1"));
        assert(has(t, "budyk_jail_cpu_percent{jail=\"www\"} 33.5"));
        assert(has(t, "budyk_jail_resident_bytes{jail=\"www\"} 1048576"));
        assert(has(t, "budyk_jail_processes{jail=\"www\"} 12"));
        assert(!mentions(t, "budyk_jail_racct"));   // no RACCT read: no family
        // The pools list read, empty: no family at all.
        assert(!mentions(t, "budyk_zfs_pool_"));
        // A family's samples follow its HELP and TYPE.
        assert(mentions(t, "# HELP budyk_cpu_usage_percent ") &&
               mentions(t, "# TYPE budyk_cpu_usage_percent gauge\nbudyk_cpu_usage_percent 12.5\n"));
        assert(mentions(t, "# TYPE budyk_self_cpu_seconds_total counter") == false);   // self not read

        // A jail's RACCT: a series for each resource, one for each
        // limit it has; a jail without RACCT none, a jail with no limit
        // no limit family.
        d->njails = 2;
        d->jails[1] = budyk_jail_c{};
        std::strcpy(d->jails[1].name, "plain");
        d->jails[0].has_racct = 1;
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
            d->jails[0].racct[r] = 100 + static_cast<uint64_t>(r);
            d->jails[0].racct_limit[r] = BUDYK_RACCT_NO_LIMIT;
        }
        d->jails[0].racct[BUDYK_RACCT_MEMORYUSE] = 4251648;
        m.update(s, d.get());
        std::string t2 = both(m, info);
        validate(t2);
        assert(has(t2, "budyk_jail_racct{jail=\"www\",resource=\"memoryuse\"} 4251648"));
        assert(has(t2, "budyk_jail_racct{jail=\"www\",resource=\"writeiops\"} 110"));
        assert(!mentions(t2, "jail=\"plain\",resource="));
        assert(!mentions(t2, "budyk_jail_racct_limit"));
        d->jails[0].racct_limit[BUDYK_RACCT_MEMORYUSE] = 268435456;
        d->jails[0].racct_limit[BUDYK_RACCT_PCPU] = 50;
        m.update(s, d.get());
        t2 = both(m, info);
        validate(t2);
        assert(has(t2, "budyk_jail_racct_limit{jail=\"www\",resource=\"memoryuse\"} 268435456"));
        assert(has(t2, "budyk_jail_racct_limit{jail=\"www\",resource=\"pcpu\"} 50"));
        assert(!mentions(t2, "budyk_jail_racct_limit{jail=\"www\",resource=\"nthr\"}"));
        assert(mentions(t2, "# TYPE budyk_jail_racct_limit gauge\nbudyk_jail_racct_limit{"));

        // A VNET jail's traffic: the jails that have it, and no family
        // where none has.
        assert(!mentions(t2, "budyk_jail_network"));
        d->jails[0].has_net = 1;
        d->jails[0].rx_bytes_per_sec = 1500;
        d->jails[0].tx_bytes_per_sec = 64;
        d->jails[0].rx_packets_per_sec = 2.5;
        d->jails[0].tx_packets_per_sec = 1;
        m.update(s, d.get());
        t2 = both(m, info);
        validate(t2);
        assert(has(t2, "budyk_jail_network_receive_bytes_per_second{jail=\"www\"} 1500"));
        assert(has(t2, "budyk_jail_network_transmit_bytes_per_second{jail=\"www\"} 64"));
        assert(has(t2, "budyk_jail_network_receive_packets_per_second{jail=\"www\"} 2.5"));
        assert(has(t2, "budyk_jail_network_transmit_packets_per_second{jail=\"www\"} 1"));
        assert(!mentions(t2, "_per_second{jail=\"plain\"}"));
    }

    // 7. A later tick of mem alone, no lists: cpu and the lists are still
    //    served as they were read, until they are older than the age.
    {
        Sample s{};
        s.timestamp_nanos = 400 * kSec;
        s.level = Level::L1;
        s.groups = kGroupMem | kGroupSelf;
        s.mem = MemStats{8589934592ULL, 1073741824ULL, 12.5};
        s.self_.peak_rss_bytes = 5000000; s.self_.cpu_user_seconds = 1.25; s.self_.cpu_system_seconds = 0.5;
        d->collected = 0;
        m.update(s, d.get());

        MetricsInfo info;
        info.max_age_ns = 600 * kSec;
        info.now_ns = 401 * kSec;
        std::string t = both(m, info);
        validate(t);
        assert(has(t, "budyk_collection_level 1"));
        assert(has(t, "budyk_memory_available_percent 12.5"));
        assert(has(t, "budyk_cpu_usage_percent 12.5"));                       // 301 s old: served
        assert(has(t, "budyk_cpu_core_usage_percent{cpu=\"0\"} 10"));
        assert(has(t, "budyk_last_read_timestamp_seconds{group=\"mem\"} 400.000"));
        assert(has(t, "budyk_last_read_timestamp_seconds{group=\"cpu\"} 100.250"));
        assert(has(t, "budyk_self_peak_resident_bytes 5000000"));
        assert(!mentions(t, "budyk_self_resident_bytes "));                    // 0: not read (FreeBSD)
        assert(has(t, "budyk_self_cpu_seconds_total{mode=\"user\"} 1.25"));
        assert(mentions(t, "# TYPE budyk_self_cpu_seconds_total counter"));

        // 701 s on: cpu (600.75 s old) and its lists are left out, their
        // timestamps kept; mem (301 s) stays.
        info.now_ns = 701 * kSec;
        t = both(m, info);
        validate(t);
        assert(!mentions(t, "budyk_cpu_usage_percent") && !mentions(t, "budyk_cpu_core_"));
        assert(!mentions(t, "budyk_filesystem_size_bytes") && !mentions(t, "budyk_jail_info"));
        assert(!mentions(t, "budyk_group_present{group=\"zfs\"}"));
        assert(has(t, "budyk_last_read_timestamp_seconds{group=\"cpu\"} 100.250"));
        assert(has(t, "budyk_last_read_timestamp_seconds{group=\"jails.list\"} 100.250"));
        assert(has(t, "budyk_memory_available_percent 12.5"));

        // No age: everything ever read is served.
        info.max_age_ns = 0;
        t = both(m, info);
        assert(has(t, "budyk_cpu_usage_percent 12.5"));
        // A clock stepped back (now before the reading): served.
        info.max_age_ns = 600 * kSec;
        info.now_ns = 50 * kSec;
        t = both(m, info);
        assert(has(t, "budyk_cpu_usage_percent 12.5"));
    }

    // 8. A list read again replaces the old one whole; two names that
    //    are one after the UTF-8 repair are one series; a pool's state;
    //    NaN and the infinities as the format writes them.
    {
        Sample s{};
        s.timestamp_nanos = 800 * kSec;
        s.level = static_cast<Level>(kFirstCustomLevel);
        s.groups = kGroupCpu | kGroupZfs | kGroupDisk | kGroupGpu | kGroupZpool;
        s.zpool.present = true; s.zpool.count = 2; s.zpool.disks = 5; s.zpool.disks_unhealthy = 1;
        s.zpool.max_used_percent = 81.5; s.zpool.write_bytes_per_sec = 12; s.zpool.errors = 3;
        s.zpool.datasets_read = true; s.zpool.dataset_count = 7; s.zpool.used_by_snapshots = 4096;
        s.zpool.max_dataset_used_percent = 99.5;
        s.cpu.total_percent = std::numeric_limits<double>::quiet_NaN();
        s.cpu.user_percent = std::numeric_limits<double>::infinity();
        s.cpu.system_percent = -std::numeric_limits<double>::infinity();
        s.zfs.present = true; s.zfs.pools = 2; s.zfs.pools_unhealthy = 1; s.zfs.arc_size = 123;
        s.zfs.arc_metadata_size = 45; s.zfs.arc_demand_hit_percent = 97.5; s.zfs.l2_errors = 6;
        s.zfs.datasets = 2; s.zfs.write_bytes_per_sec = 1048576; s.zfs.reads_per_sec = 2.5;
        s.gpu.present = true; s.gpu.count = 2; s.gpu.max_util_percent = 97; s.gpu.power_watts = 65.5;
        s.gpu.max_celsius = 81; s.gpu.memory_used = 2048;
        d->collected = kDetailCores | kDetailDisks | kDetailPools | kDetailDatasets | kDetailGpus |
                       kDetailZpools | kDetailVdevs | kDetailSpaces;
        d->nspaces = 2;
        d->spaces[0] = budyk_dataset_space_c{};
        std::strcpy(d->spaces[0].name, "tank/my \"fs\"");
        d->spaces[0].used = 900; d->spaces[0].available = 100; d->spaces[0].referenced = 600;
        d->spaces[0].used_by_snapshots = 300; d->spaces[0].quota = 1000;
        d->spaces[1] = budyk_dataset_space_c{};
        std::strcpy(d->spaces[1].name, "tank/vm");
        d->spaces[1].volume = 1; d->spaces[1].used = 5;
        d->nzpools = 2;
        d->zpools[0] = budyk_zpool_c{};
        std::strcpy(d->zpools[0].name, "tank");
        d->zpools[0].found = BUDYK_ZPOOL_ALL;
        d->zpools[0].size = 1000; d->zpools[0].allocated = 250; d->zpools[0].free = 750;
        d->zpools[0].fragmentation_percent = 7; d->zpools[0].errors = 4;
        d->zpools[1] = budyk_zpool_c{};
        std::strcpy(d->zpools[1].name, "gone");
        d->nvdevs = 2;
        d->vdevs[0] = budyk_vdev_c{};
        std::strcpy(d->vdevs[0].name, "tank/mirror-0");
        std::strcpy(d->vdevs[0].state, "ONLINE");
        d->vdevs[0].read_bytes_per_sec = 77;
        d->vdevs[1] = budyk_vdev_c{};
        std::strcpy(d->vdevs[1].name, "tank//var/d \"0\"");
        std::strcpy(d->vdevs[1].state, "FAULTED");
        d->vdevs[1].checksum_errors = 5;
        d->ngpus = 2;
        d->gpus[0] = budyk_gpu_c{};
        std::strcpy(d->gpus[0].name, "Tesla \"T4\"");
        std::strcpy(d->gpus[0].uuid, "GPU-a");
        d->gpus[0].found = BUDYK_GPU_ALL;
        d->gpus[0].util_percent = 97;  d->gpus[0].celsius = 81;      d->gpus[0].power_watts = 65.5;
        d->gpus[0].fan_percent = 0;    d->gpus[0].memory_used = 2048; d->gpus[0].memory_total = 4096;
        d->gpus[0].power_limit_watts = 70;
        d->gpus[1] = budyk_gpu_c{};
        d->gpus[1].index = 5;
        d->gpus[1].found = BUDYK_GPU_CELSIUS;
        d->gpus[1].celsius = 40;
        d->ncores = 1;
        d->cores[0] = budyk_core_c{55, 0, 0, 0, 0, 0, 45, 5};
        d->ndisks = 3;
        d->disks[0] = budyk_disk_dev_c{};
        std::strcpy(d->disks[0].name, "bad\xff");
        d->disks[0].busy_percent = 1;
        d->disks[1] = budyk_disk_dev_c{};
        std::strcpy(d->disks[1].name, "bad\xfe");
        d->disks[1].busy_percent = 2;
        d->disks[2] = budyk_disk_dev_c{};
        std::strcpy(d->disks[2].name, "nvme0n1");
        d->disks[2].read_bytes_per_sec = 4096;
        d->npools = 2;
        std::strcpy(d->pools[0].name, "tank");
        std::strcpy(d->pools[0].state, "DEGRADED");
        std::strcpy(d->pools[1].name, "my.pool");
        std::strcpy(d->pools[1].state, "ONLINE");
        d->ndatasets = 2;
        d->datasets[0] = budyk_dataset_c{};
        std::strcpy(d->datasets[0].name, "tank/home \"dir\"");
        d->datasets[0].write_bytes_per_sec = 1048576;
        d->datasets[0].writes_per_sec = 8;
        d->datasets[1] = budyk_dataset_c{};
        std::strcpy(d->datasets[1].name, "tank/vm@snap");
        d->datasets[1].reads_per_sec = 2.5;
        m.update(s, d.get());

        MetricsInfo info;
        info.max_age_ns = 600 * kSec;
        info.now_ns = 800 * kSec;
        const std::string t = both(m, info);
        validate(t);
        assert(has(t, "budyk_collection_level 4"));
        assert(has(t, "budyk_cpu_usage_percent NaN"));
        assert(has(t, "budyk_cpu_mode_percent{mode=\"user\"} +Inf"));
        assert(has(t, "budyk_cpu_mode_percent{mode=\"system\"} -Inf"));
        assert(has(t, "budyk_cpu_core_usage_percent{cpu=\"5\"} 55"));
        assert(!mentions(t, "{cpu=\"0\"}"));                       // the list replaced whole
        assert(has(t, "budyk_disk_device_busy_percent{device=\"bad\xef\xbf\xbd\"} 1"));
        assert(!mentions(t, "budyk_disk_device_busy_percent{device=\"bad\xef\xbf\xbd\"} 2"));
        assert(has(t, "budyk_disk_device_read_bytes_per_second{device=\"nvme0n1\"} 4096"));
        assert(has(t, "budyk_zfs_arc_size_bytes 123"));
        assert(has(t, "budyk_zfs_arc_metadata_bytes 45"));
        assert(has(t, "budyk_zfs_arc_demand_hit_percent 97.5"));
        assert(has(t, "budyk_zfs_l2arc_errors 6"));
        assert(has(t, "budyk_zfs_pools_unhealthy 1"));
        assert(has(t, "budyk_zfs_pool_state{pool=\"tank\",state=\"DEGRADED\"} 1"));
        assert(has(t, "budyk_zfs_pool_online{pool=\"tank\"} 0"));
        assert(has(t, "budyk_zfs_pool_online{pool=\"my.pool\"} 1"));
        assert(has(t, "budyk_zfs_datasets 2"));
        assert(has(t, "budyk_zfs_write_bytes_per_second 1048576"));
        assert(has(t, "budyk_zfs_reads_per_second 2.5"));
        assert(has(t, "budyk_zfs_read_bytes_per_second 0"));
        assert(has(t, "budyk_zfs_dataset_write_bytes_per_second{dataset=\"tank/home \\\"dir\\\"\"} 1048576"));
        assert(has(t, "budyk_zfs_dataset_writes_per_second{dataset=\"tank/home \\\"dir\\\"\"} 8"));
        assert(has(t, "budyk_zfs_dataset_reads_per_second{dataset=\"tank/vm@snap\"} 2.5"));
        assert(has(t, "budyk_zfs_dataset_read_bytes_per_second{dataset=\"tank/vm@snap\"} 0"));
        assert(has(t, "budyk_last_read_timestamp_seconds{group=\"zfs.datasets\"} 800.000"));
        assert(has(t, "budyk_group_present{group=\"zfs\"} 1"));
        assert(has(t, "budyk_group_present{group=\"gpu\"} 1"));
        assert(has(t, "budyk_group_present{group=\"zpool\"} 1"));
        assert(has(t, "budyk_zpools 2") && has(t, "budyk_zpools_disks_unhealthy 1"));
        assert(has(t, "budyk_zpools_max_used_percent 81.5") && has(t, "budyk_zpools_errors 3"));
        assert(has(t, "budyk_zpool_allocated_bytes{pool=\"tank\"} 250"));
        assert(has(t, "budyk_zpool_fragmentation_percent{pool=\"tank\"} 7"));
        assert(has(t, "budyk_zpool_errors{pool=\"tank\"} 4"));
        assert(!mentions(t, "{pool=\"gone\"}"));                // told nothing: no series
        assert(has(t, "budyk_zpool_vdev_read_bytes_per_second{pool=\"tank\",vdev=\"mirror-0\"} 77"));
        assert(has(t, "budyk_zpool_vdev_state{pool=\"tank\",vdev=\"/var/d \\\"0\\\"\",state=\"FAULTED\"} 1"));
        assert(has(t, "budyk_zpool_vdev_online{pool=\"tank\",vdev=\"mirror-0\"} 1"));
        assert(has(t, "budyk_zpool_vdev_checksum_errors{pool=\"tank\",vdev=\"/var/d \\\"0\\\"\"} 5"));
        assert(has(t, "budyk_zpools_datasets 7") && has(t, "budyk_zpools_used_by_snapshots_bytes 4096"));
        assert(has(t, "budyk_zpools_max_dataset_used_percent 99.5"));
        const std::string fs = "{dataset=\"tank/my \\\"fs\\\"\",type=\"filesystem\"} ";
        const std::string vol = "{dataset=\"tank/vm\",type=\"volume\"} ";
        assert(has(t, "budyk_zpool_dataset_used_bytes" + fs + "900"));
        assert(has(t, "budyk_zpool_dataset_available_bytes" + fs + "100"));
        assert(has(t, "budyk_zpool_dataset_referenced_bytes" + fs + "600"));
        assert(has(t, "budyk_zpool_dataset_used_by_snapshots_bytes" + fs + "300"));
        assert(has(t, "budyk_zpool_dataset_quota_bytes" + fs + "1000"));
        assert(has(t, "budyk_zpool_dataset_used_bytes" + vol + "5"));
        assert(!mentions(t, "budyk_zpool_dataset_quota_bytes" + vol));      // none: no series
        assert(has(t, "budyk_gpus 2") && has(t, "budyk_gpu_max_utilization_percent 97"));
        assert(has(t, "budyk_gpus_power_watts 65.5") && has(t, "budyk_gpus_memory_used_bytes 2048"));
        assert(has(t, "budyk_gpu_info{gpu=\"0\",name=\"Tesla \\\"T4\\\"\",uuid=\"GPU-a\"} 1"));
        assert(has(t, "budyk_gpu_utilization_percent{gpu=\"0\"} 97"));
        assert(has(t, "budyk_gpu_memory_total_bytes{gpu=\"0\"} 4096"));
        assert(has(t, "budyk_gpu_power_limit_watts{gpu=\"0\"} 70"));
        assert(has(t, "budyk_gpu_fan_percent{gpu=\"0\"} 0"));
        assert(has(t, "budyk_gpu_temperature_celsius{gpu=\"5\"} 40"));
        assert(!mentions(t, "budyk_gpu_utilization_percent{gpu=\"5\"}"));   // not reported: no series
        // The disk group's totals, read: none for a disk group whose
        // count is 0 but the gauges.
        assert(has(t, "budyk_disks 0"));
    }

    // 9. Every group and the most of each list: valid, and of a size
    //    the HTTP thread sends in well under its bounds.
    {
        MetricsSnapshot big;
        Sample s{};
        s.timestamp_nanos = 5 * kSec;
        s.groups = kGroupsAll;
        s.entropy.present = s.thermal.present = s.tcp.present = s.udp.present = true;
        s.icmp.present = s.fs.present = s.clock.present = s.cgroup.present = true;
        s.zfs.present = s.jails.present = s.gpu.present = s.zpool.present = true;
        s.self_.rss_bytes = 1;
        d->collected = kDetailAll;
        d->ncores = BUDYK_MAX_CORES;
        for (uint32_t i = 0; i < BUDYK_MAX_CORES; ++i) d->cores[i] = budyk_core_c{1, 1, 1, 1, 1, 1, 1, i};
        d->ndisks = d->nifaces = d->nmounts = d->npools = d->njails = BUDYK_MAX_ENTITIES;
        d->ndatasets = BUDYK_MAX_ENTITIES;
        for (uint32_t i = 0; i < BUDYK_MAX_ENTITIES; ++i) {
            const std::string n = "e" + std::to_string(i);
            d->disks[i] = budyk_disk_dev_c{};
            std::snprintf(d->disks[i].name, sizeof(d->disks[i].name), "%s", n.c_str());
            d->ifaces[i] = budyk_iface_c{};
            std::snprintf(d->ifaces[i].name, sizeof(d->ifaces[i].name), "%s", n.c_str());
            d->mounts[i] = budyk_mount_c{};
            std::memset(d->mounts[i].mount, 'm', 255);
            d->mounts[i].mount[255] = '\0';
            std::snprintf(d->mounts[i].mount + 240, 16, "%s", n.c_str());
            d->pools[i] = budyk_pool_c{};
            std::snprintf(d->pools[i].name, sizeof(d->pools[i].name), "%s", n.c_str());
            std::strcpy(d->pools[i].state, "ONLINE");
            d->jails[i] = budyk_jail_c{};
            std::snprintf(d->jails[i].name, sizeof(d->jails[i].name), "%s", n.c_str());
            d->jails[i].has_net = 1;
            d->jails[i].has_racct = 1;   // with every resource limited
            for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
                d->jails[i].racct[r] = d->jails[i].racct_limit[r] = UINT64_MAX / 2;
            }
            d->datasets[i] = budyk_dataset_c{};
            std::memset(d->datasets[i].name, 'd', 255);
            d->datasets[i].name[255] = '\0';
            std::snprintf(d->datasets[i].name + 240, 16, "%s", n.c_str());
        }
        d->ngpus = BUDYK_MAX_GPUS;
        for (uint32_t i = 0; i < BUDYK_MAX_GPUS; ++i) {
            d->gpus[i] = budyk_gpu_c{};
            d->gpus[i].index = i;
            d->gpus[i].found = BUDYK_GPU_ALL;
        }
        d->nzpools = d->nvdevs = d->nspaces = BUDYK_MAX_ENTITIES;
        for (uint32_t i = 0; i < BUDYK_MAX_ENTITIES; ++i) {
            d->zpools[i] = budyk_zpool_c{};
            d->zpools[i].found = BUDYK_ZPOOL_ALL;
            std::snprintf(d->zpools[i].name, sizeof(d->zpools[i].name), "p%u", i);
            d->vdevs[i] = budyk_vdev_c{};
            std::snprintf(d->vdevs[i].name, sizeof(d->vdevs[i].name), "p/d%u", i);
            d->spaces[i] = budyk_dataset_space_c{};
            std::snprintf(d->spaces[i].name, sizeof(d->spaces[i].name), "p/fs%u", i);
        }
        big.update(s, d.get());
        MetricsInfo info;
        info.now_ns = 5 * kSec;
        const std::string t = both(big, info);
        validate(t);
        assert(has(t, "budyk_cpu_core_usage_percent{cpu=\"1023\"} 1"));
        assert(has(t, "budyk_network_interface_up{interface=\"e255\"} 0"));
        assert(has(t, "budyk_zfs_dataset_writes_per_second{dataset=\"" + std::string(240, 'd') +
                          "e255\"} 0"));
        assert(has(t, "budyk_jail_racct_limit{jail=\"e255\",resource=\"writeiops\"} 9223372036854775807"));
        assert(has(t, "budyk_jail_network_transmit_packets_per_second{jail=\"e255\"} 0"));
        assert(has(t, "budyk_gpu_power_watts{gpu=\"63\"} 0"));
        assert(has(t, "budyk_zpool_dataset_available_bytes{dataset=\"p/fs255\",type=\"filesystem\"} 0"));
        assert(!mentions(t, "budyk_zpools_datasets"));          // not read
        assert(has(t, "budyk_self_resident_bytes 1"));
        assert(has(t, "budyk_entropy_available_bits 0"));
        assert(has(t, "budyk_cgroup_cpu_limited 0"));
        assert(has(t, "budyk_file_watch_paths 0"));
        assert(has(t, "budyk_uptime_seconds 0"));
        assert(has(t, "budyk_tcp_established 0") && has(t, "budyk_udp_no_port_per_second 0"));
        assert(has(t, "budyk_icmp_in_dest_unreachable_per_second 0"));
        assert(has(t, "budyk_temperature_sensors 0") && has(t, "budyk_load15 0"));
        assert(has(t, "budyk_swap_used_percent 0") && has(t, "budyk_processes{state=\"zombie\"} 0"));
        assert(t.size() < 4u * 1024 * 1024);
        std::printf("full exposition: %zu bytes\n", t.size());
    }

    std::printf("test_prometheus: PASS\n");
    return 0;
}
