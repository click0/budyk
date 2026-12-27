// SPDX-License-Identifier: BSD-3-Clause
// The Linux collectors' parsers on anything the kernel (or a container's
// /proc) could hand them. The first byte picks one; the rest is its
// input: a /proc/<pid>/stat line, a mountinfo field, a cgroup file, a
// ZFS arcstats or objset kstat line or pool state, or a whole /proc file
// (stat, meminfo, diskstats, net/dev, net/snmp, ZFS's arcstats, a pool's
// state and a dataset's objset kstat) the collector then reads twice
// from a fixture tree, for its rates.

#include "core/sample_c.h"
#include "tmpdir.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

namespace {

// One fixture tree for the run: <root>/proc as /proc, <root>/sys as /sys
// (empty: no interface is a device's).
const std::string& root() {
    static const std::string r = [] {
        const std::string dir = budyk_fuzz::tmpdir("proc");
        for (const char* sub : {"/proc", "/proc/net", "/proc/spl", "/proc/spl/kstat",
                                "/proc/spl/kstat/zfs", "/proc/spl/kstat/zfs/p", "/sys"}) {
            ::mkdir((dir + sub).c_str(), 0700);
        }
        budyk_linux_set_proc_root((dir + "/proc").c_str());
        budyk_linux_set_sys_root((dir + "/sys").c_str());
        return dir;
    }();
    return r;
}

void put(const char* rel, const uint8_t* data, size_t size) {
    const std::string path = root() + "/proc/" + rel;
    FILE* f = std::fopen(path.c_str(), "we");
    assert(f != nullptr);
    if (size > 0) assert(std::fwrite(data, 1, size, f) == size);
    std::fclose(f);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1) return 0;
    const uint8_t which = data[0];
    ++data;
    --size;
    std::string text(reinterpret_cast<const char*>(data), size);   // NUL-terminated by c_str()

    static std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
    budyk_sample_c s;
    std::memset(&s, 0, sizeof(s));

    switch (which % 11) {
        case 0: {
            char state = 0;
            uint32_t threads = 0;
            (void)budyk_linux_parse_proc_stat(text.c_str(), &state, &threads);
            break;
        }
        case 1: {
            budyk_proc_read_c p;
            std::memset(&p, 0, sizeof(p));
            uint32_t flags = 0;
            if (budyk_linux_parse_proc_stat_ex(text.c_str(), &p, &flags) == 0) {
                assert(std::memchr(p.name, '\0', sizeof(p.name)) != nullptr);
            }
            break;
        }
        case 2: {
            const size_t before = std::strlen(text.c_str());
            budyk_linux_unescape_mount(&text[0]);
            assert(std::strlen(text.c_str()) <= before);           // it only shortens
            break;
        }
        case 3: {
            uint64_t v = 0;
            (void)budyk_cgroup_cpuset_count(text.c_str());
            (void)budyk_cgroup_parse_limit(text.c_str(), &v);
            const double q = budyk_cgroup_parse_cpu_max(text.c_str());
            assert(q >= 0.0);
            break;
        }
        case 9: {
            // Each line as one of arcstats' and of an objset kstat's, and
            // the whole as a state.
            budyk_arcstats_c a;
            std::memset(&a, 0, sizeof(a));
            budyk_objset_c o;
            std::memset(&o, 0, sizeof(o));
            size_t at = 0;
            while (at <= text.size()) {
                size_t nl = text.find('\n', at);
                if (nl == std::string::npos) nl = text.size();
                const std::string line = text.substr(at, nl - at);
                (void)budyk_zfs_arcstats_line(line.c_str(), &a);
                if (budyk_zfs_objset_line(line.c_str(), &o) == 1 && (o.found & BUDYK_OBJSET_NAME) != 0) {
                    assert(std::memchr(o.name, '\0', sizeof(o.name)) != nullptr && o.name[0] != '\0');
                }
                at = nl + 1;
            }
            uint64_t id = 0;
            (void)budyk_zfs_objset_id(text.c_str(), &id);
            char state[16];
            budyk_zfs_pool_state(text.c_str(), state);
            assert(std::memchr(state, '\0', sizeof(state)) != nullptr && state[0] != '\0');
            break;
        }
        case 10: {
            // The input as arcstats, as pool p's state and as its
            // dataset's objset kstat, read twice.
            put("spl/kstat/zfs/arcstats", data, size);
            put("spl/kstat/zfs/p/state", data, size);
            put("spl/kstat/zfs/p/objset-0x36", data, size);
            static std::unique_ptr<budyk_zfs_ctx_c> zc(new budyk_zfs_ctx_c());
            std::memset(zc.get(), 0, sizeof(*zc));
            std::memset(d.get(), 0, sizeof(*d));
            for (uint64_t t = 1; t <= 2; ++t) {
                s.timestamp_nanos = t * 1000000000ULL;
                if (budyk_collect_zfs_linux(zc.get(), &s, d.get()) == 0 && s.zfs.present) {
                    assert(s.zfs.arc_hit_percent >= 0.0 && s.zfs.arc_hit_percent <= 100.0);
                    assert(s.zfs.arc_demand_hit_percent >= 0.0 && s.zfs.arc_demand_hit_percent <= 100.0);
                    assert(s.zfs.arc_compress_ratio > 0.0);
                    assert(s.zfs.pools == 1 && d->npools == 1);
                    assert(s.zfs.pools_unhealthy <= s.zfs.pools);
                    assert(s.zfs.datasets <= 1 && d->ndatasets <= s.zfs.datasets);
                    if (d->ndatasets == 1) {
                        assert(std::memchr(d->datasets[0].name, '\0', 256) != nullptr);
                        assert(d->datasets[0].reads_per_sec >= 0.0);
                        assert(d->datasets[0].writes_per_sec >= 0.0);
                    }
                }
            }
            break;
        }
        default: {
            static const char* const kFile[] = {"stat", "meminfo", "diskstats", "net/dev", "net/snmp"};
            const unsigned f = (which % 11) - 4u;
            put(kFile[f], data, size);
            budyk_cpu_ctx_c     cpu;  std::memset(&cpu, 0, sizeof(cpu));
            static budyk_disk_ctx_c    disk;  std::memset(&disk, 0, sizeof(disk));
            static budyk_net_ctx_c     net;   std::memset(&net, 0, sizeof(net));
            budyk_netstat_ctx_c ns;   std::memset(&ns, 0, sizeof(ns));
            std::memset(d.get(), 0, sizeof(*d));
            for (uint64_t t = 1; t <= 2; ++t) {
                s.timestamp_nanos = t * 1000000000ULL;
                switch (f) {
                    case 0: (void)budyk_collect_cpu_linux_ex(&cpu, &s, d.get()); break;
                    case 1: (void)budyk_collect_memory_linux(&s); break;
                    case 2: (void)budyk_collect_disk_linux_ex(&disk, &s, d.get()); break;
                    case 3: (void)budyk_collect_network_linux_ex(&net, &s, d.get()); break;
                    default: (void)budyk_collect_netstat_linux(&ns, &s); break;
                }
            }
            assert(s.mem.available_percent >= 0.0 && s.mem.available_percent <= 100.0);
            assert(s.cpu.total_percent >= 0.0);
            break;
        }
    }
    return 0;
}
