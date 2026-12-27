// SPDX-License-Identifier: BSD-3-Clause
// zpool(8)'s pools and vdevs and zfs(8)'s datasets
// (src/daemon/zpool_reader.cpp): what the programs print, the rates
// between two readings, the thread that runs them, here stand-in scripts,
// and the tick that takes its reading. The rows are OpenZFS 2.2's to 2.4's
// (`zpool get -H -p` of all-vdevs); test_gpu_reader has the thread's own
// timing.

#include "core/clock.h"
#include "core/sample.h"
#include "core/metric_set.h"
#include "daemon/collect.h"
#include "daemon/zpool_reader.h"

#include <cassert>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace budyk;

namespace {

constexpr uint64_t kSec = 1000000000ULL;

std::string g_dir;

std::string slurp(const std::string& path) {
    std::ifstream f(path);
    std::ostringstream o;
    o << f.rdbuf();
    return o.str();
}

void spill(const std::string& path, const std::string& text) {
    std::ofstream f(path + ".new");
    f << text;
    f.close();
    assert(::rename((path + ".new").c_str(), path.c_str()) == 0);
}

// The stand-in: a line in `runs` for each time it is run, then `body`.
std::string script(const char* name, const std::string& body) {
    const std::string path = g_dir + "/" + name;
    spill(path, "#!/bin/sh\ndir=" + g_dir + "\nprintf '%s\\n' \"$*\" >> $dir/runs\n" + body);
    assert(::chmod(path.c_str(), 0755) == 0);
    return path;
}

size_t runs() {
    const std::string s = slurp(g_dir + "/runs");
    size_t n = 0;
    for (const char c : s) n += c == '\n';
    return n;
}

void clear_runs() { ::unlink((g_dir + "/runs").c_str()); }

int g_stderr = 2;

void on_abort(int) {
    char buf[4096];
    const int fd = ::open((g_dir + "/log").c_str(), O_RDONLY);
    ssize_t n = 0;
    while (fd >= 0 && (n = ::read(fd, buf, sizeof(buf))) > 0) {
        if (::write(g_stderr, buf, static_cast<size_t>(n)) != n) break;
    }
}

// stderr into a file while it lives.
struct Log {
    int saved;
    Log() : saved(::dup(2)) {
        g_stderr = saved;
        const int fd = ::open((g_dir + "/log").c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_APPEND, 0600);
        assert(saved >= 0 && fd >= 0 && ::dup2(fd, 2) == 2);
        ::close(fd);
    }
    ~Log() { ::dup2(saved, 2); ::close(saved); g_stderr = 2; }
    std::string text() const { std::fflush(stderr); return slurp(g_dir + "/log"); }
    size_t count(const std::string& what) const {
        const std::string t = text();
        size_t n = 0;
        for (size_t p = t.find(what); p != std::string::npos; p = t.find(what, p + 1)) ++n;
        return n;
    }
};

// One vdev's rows as zpool prints them.
struct Rows {
    std::string name, parent;
    uint64_t guid, children = 0, state = 7, size = 0, allocated = 0;
    uint64_t errors[3]   = {0, 0, 0};
    uint64_t counters[4] = {0, 0, 0, 0};
    std::string text() const {
        std::string t;
        const auto add = [&](const char* prop, const std::string& v) { t += name + "\t" + prop + "\t" + v + "\n"; };
        const auto num = [&](const char* prop, uint64_t v) { add(prop, std::to_string(v)); };
        num("state", state);
        num("asize", size);
        num("allocated", allocated);
        num("numchildren", children);
        add("parent", parent);
        num("guid", guid);
        num("read_errors", errors[0]);
        num("write_errors", errors[1]);
        num("checksum_errors", errors[2]);
        num("read_bytes", counters[0]);
        num("write_bytes", counters[1]);
        num("read_ops", counters[2]);
        num("write_ops", counters[3]);
        return t;
    }
};

bool is(const ZpoolVdev& x, const char* name, uint32_t depth, bool leaf, int parent) {
    return std::strcmp(x.v.name, name) == 0 && x.v.depth == depth && (x.v.leaf != 0) == leaf &&
           x.parent == parent;
}

void test_list() {
    const std::string text =
        "tank\t1000\t250\t750\t7\tONLINE\n"
        "a pool-1\t9663676416\t0\t9663676416\t0%\tDEGRADED\n"      // no -p: a % sign
        "gone\t-\t-\t-\t-\tUNAVAIL\n"                              // out of reach
        "tank\t1\t1\t0\t1\tONLINE\n"                               // one name, one pool
        "odd\t10\t11\t0\t101\tSUSPENDED\n"                         // more than there is
        "zero\t0\t0\t0\t-\tONLINE\n"
        "\n"
        "few\t1\t2\n"
        "more\t10\t5\t5\t1\tONLINE\tx\n"
        "lower\t10\t5\t5\t1\tonline\n"
        "\t10\t5\t5\t1\tONLINE\n"
        "cannot open 'x': no such pool\n"
        + std::string(256, 'n') + "\t10\t5\t5\t1\tONLINE\n"
        "last\t99999999999999999999\t5\t5\t1\tONLINE";             // no end of line; past 2^64
    const std::vector<budyk_zpool_c> p = zpool_parse_list(text);
    assert(p.size() == 6);
    assert(std::strcmp(p[0].name, "a pool-1") == 0 && std::strcmp(p[0].state, "DEGRADED") == 0);
    assert(p[0].found == (BUDYK_ZPOOL_SPACE | BUDYK_ZPOOL_FRAG) && p[0].size == 9663676416ULL);
    assert(p[0].allocated == 0 && p[0].free == p[0].size && p[0].fragmentation_percent == 0);
    assert(std::strcmp(p[1].name, "gone") == 0 && p[1].found == 0 && std::strcmp(p[1].state, "UNAVAIL") == 0);
    assert(std::strcmp(p[2].name, "last") == 0 && p[2].found == BUDYK_ZPOOL_FRAG && p[2].size == 0);
    assert(std::strcmp(p[3].name, "odd") == 0 && p[3].found == 0 && p[3].size == 0 && p[3].allocated == 0);
    assert(std::strcmp(p[4].name, "tank") == 0 && p[4].size == 1000 && p[4].fragmentation_percent == 7);
    assert(budyk_zpool_used_percent(&p[4]) == 25.0 && budyk_zpool_used_percent(&p[1]) == 0.0);
    assert(std::strcmp(p[5].name, "zero") == 0 && p[5].found == 0);
    assert(zpool_parse_list("").empty());
}

// Every kind of vdev a pool has, as OpenZFS lists them.
void test_vdevs() {
    std::string t;
    const auto add = [&t](const Rows& r) { t += r.text(); };
    add({"root-0", "-", 1, 4, 6, 9999, 555});
    Rows m{"mirror-0", "tank", 10, 2, 7, 1000, 250};
    m.counters[0] = 1 << 20;                               // the kernel's sum: not read
    m.errors[2] = 1;
    add(m);
    Rows sda{"sda", "mirror-0", 11, 0, 7, 1000, 0};
    sda.counters[0] = 5; sda.counters[1] = 6; sda.counters[2] = 7; sda.counters[3] = 8;
    add(sda);
    // A disk being replaced: replacing-1 has no properties, its disks do.
    add({"sdb", "replacing-1", 12, 0, 2, 1000});
    add({"sdc", "replacing-1", 13, 0, 7, 1000});
    // A raidz is "raidz2-1" here and "raidz-1" to its disks.
    add({"raidz2-1", "tank", 20, 3, 6, 4000, 100});
    add({"/files/a\tb", "raidz-1", 21, 0, 5, 1000});       // a file's path, a tab in it
    add({"/files/c", "raidz-1", 22, 0, 7, 1000});
    add({"/files/c", "raidz-1", 22, 0, 7, 1000});          // twice: one guid
    // Two vdevs of one name one after the other, each a vdev.
    add({"/files/d", "raidz-1", 23, 0, 7, 1000});
    add({"/files/d", "raidz-1", 24, 0, 3, 1000});
    // A dRAID and its distributed spare.
    add({"draid1:2d:4c:1s-2", "tank", 30, 4, 7, 4000, 400});
    add({"sdx", "draid-2", 31, 0, 7, 1000});
    add({"draid1-2-0", "spare-3", 32, 0, 7, 900});
    // A log device: a disk of its own, right under the pool.
    add({"nvme0n1", "tank", 40, 0, 7, 64, 3});
    t += "cannot get vdev properties\n\tstate\t7\nx\n";
    t += "part\tstate\t7\npart\tguid\t99\n";               // cut short: not a vdev
    const std::vector<ZpoolVdev> v = zpool_parse_vdevs("tank", t);
    assert(v.size() == 13);
    assert(is(v[0], "tank/mirror-0", 0, false, -1) && std::strcmp(v[0].v.state, "ONLINE") == 0);
    assert(v[0].v.size == 1000 && v[0].v.allocated == 250 && v[0].v.checksum_errors == 1 && v[0].c[0] == 0);
    assert(is(v[1], "tank/sda", 1, true, 0) && v[1].guid == 11);
    assert(v[1].c[0] == 5 && v[1].c[1] == 6 && v[1].c[2] == 7 && v[1].c[3] == 8);
    assert(is(v[2], "tank/sdb", 1, true, 0) && std::strcmp(v[2].v.state, "OFFLINE") == 0);
    assert(is(v[3], "tank/sdc", 1, true, 0));
    assert(is(v[4], "tank/raidz2-1", 0, false, -1) && std::strcmp(v[4].v.state, "DEGRADED") == 0);
    assert(is(v[5], "tank//files/a\tb", 1, true, 4) && std::strcmp(v[5].v.state, "FAULTED") == 0);
    assert(is(v[6], "tank//files/c", 1, true, 4));
    assert(is(v[7], "tank//files/d", 1, true, 4) && v[7].guid == 23);
    assert(is(v[8], "tank//files/d", 1, true, 4) && v[8].guid == 24 && std::strcmp(v[8].v.state, "REMOVED") == 0);
    assert(is(v[9], "tank/draid1:2d:4c:1s-2", 0, false, -1) && !v[9].virtual_spare);
    assert(is(v[10], "tank/sdx", 1, true, 9) && !v[10].virtual_spare);
    assert(is(v[11], "tank/draid1-2-0", 1, true, 9) && v[11].virtual_spare);
    assert(is(v[12], "tank/nvme0n1", 0, true, -1) && v[12].v.allocated == 3);

    // Deeper: a vdev in a vdev, then one beside the first. The names zpool
    // gives, the states it does not know.
    t.clear();
    add({"mirror-0", "p", 1, 2, 9, 5});
    add({"raidz1-0", "mirror-0", 2, 1, 1, 5});
    add({"a", "raidz-0", 3, 0, 4, 5});
    add({"b", "mirror-0", 4, 0, 0, 5});
    const std::vector<ZpoolVdev> deep = zpool_parse_vdevs("p", t);
    assert(deep.size() == 4 && is(deep[1], "p/raidz1-0", 1, false, 0) && is(deep[2], "p/a", 2, true, 1));
    assert(is(deep[3], "p/b", 1, true, 0) && std::strcmp(deep[0].v.state, "UNKNOWN") == 0);
    assert(std::strcmp(deep[1].v.state, "OFFLINE") == 0 && std::strcmp(deep[2].v.state, "UNAVAIL") == 0);
    assert(std::strcmp(deep[3].v.state, "UNKNOWN") == 0 && deep[1].v.allocated == 0);

    // A pool's name past 63 bytes is cut in `parent`; a path that does not
    // fit keeps its end.
    const std::string pool(100, 'p'), path = "/" + std::string(300, 'd') + "/disk7";
    t.clear();
    add({"mirror-0", pool.substr(0, 63), 1, 1, 7, 5, 4});
    add({path, "mirror-0", 2, 0, 7, 5});
    const std::vector<ZpoolVdev> cut = zpool_parse_vdevs(pool, t);
    assert(cut.size() == 2 && cut[0].v.depth == 0 && cut[0].v.allocated == 4 && cut[1].parent == 0);
    const std::string full = cut[1].v.name;
    assert(full.size() == sizeof(cut[1].v.name) - 1 && full.compare(0, 104, pool + "/...") == 0);
    assert(full.compare(full.size() - 6, 6, "/disk7") == 0);
    assert(zpool_parse_vdevs("p", "").empty() && zpool_parse_vdevs("p", "\t\t\n\t\n\n").empty());
}

bool near(double a, double b) { return std::fabs(a - b) < 1e-6; }

void test_rates() {
    std::string t;
    const auto add = [&t](const Rows& r) { t += r.text(); };
    Rows m{"mirror-0", "tank", 10, 2, 7, 1000, 250}, a{"a", "mirror-0", 11, 0, 7, 1000},
         b{"b", "mirror-0", 12, 0, 5, 1000}, l{"log", "tank", 13, 0, 7, 64},
         d{"draid1:1d:3c:1s-1", "tank", 20, 2, 7, 9}, x{"x", "draid-1", 21, 0, 7, 9},
         s{"draid1-1-0", "spare-0", 22, 0, 7, 9};
    for (int k = 0; k < 4; ++k) { a.counters[k] = 1000; b.counters[k] = 5000; l.counters[k] = 10; }
    b.errors[0] = 3; b.errors[1] = 4; m.errors[2] = 5;
    add(m); add(a); add(b); add(l); add(d); add(x); add(s);
    std::vector<ZpoolVdev> first = zpool_parse_vdevs("tank", t);
    budyk_zpool_c p{};
    zpool_vdev_rates({}, 0, &first, &p);                   // nothing before it: no rates
    assert(p.found == BUDYK_ZPOOL_VDEVS && p.disks == 4 && p.disks_unhealthy == 1 && p.errors == 12);
    assert(p.read_bytes_per_sec == 0 && p.writes_per_sec == 0 && first[1].v.read_bytes_per_sec == 0);

    // Two seconds on: a mirror's is its disks' summed, the pool's its
    // vdevs', a dRAID's spare in neither.
    a.counters[0] += 2048; a.counters[1] += 1; a.counters[2] += 5; a.counters[3] += 3;
    b.counters[0] += 1024; b.counters[1] += 2;
    l.counters[1] += 512;  l.counters[3] += 1;
    x.counters[0] += 100;  s.counters[0] += 100;
    t.clear();
    add(l); add(m); add(b); add(a); add(d); add(x); add(s);        // in another order
    std::vector<ZpoolVdev> v = zpool_parse_vdevs("tank", t);
    zpool_vdev_rates(first, 2 * kSec, &v, &p);
    assert(v[0].v.write_bytes_per_sec == 256 && near(v[0].v.writes_per_sec, 0.5));
    assert(v[1].v.read_bytes_per_sec == 1536 && v[1].v.write_bytes_per_sec == 2);      // 1.5, up
    assert(near(v[1].v.reads_per_sec, 2.5) && near(v[1].v.writes_per_sec, 1.5));
    assert(v[2].v.read_bytes_per_sec == 512 && v[3].v.read_bytes_per_sec == 1024);
    assert(v[4].v.read_bytes_per_sec == 50 && v[6].v.read_bytes_per_sec == 50);
    assert(p.read_bytes_per_sec == 1586 && p.write_bytes_per_sec == 258);
    assert(near(p.reads_per_sec, 2.5) && near(p.writes_per_sec, 2.0));
    assert(p.disks == 4 && p.errors == 12);

    // One counter went back (the pool was imported anew): none of that
    // disk's is a rate; a disk new in the pool has none either.
    std::vector<ZpoolVdev> w = zpool_parse_vdevs("tank", t);
    for (int k = 0; k < 4; ++k) w[3].c[k] += 4096;
    w[3].c[2] = 0;
    w[2].c[0] += 100;
    w[0].guid = 999;
    w[0].c[1] += 5000;
    zpool_vdev_rates(v, kSec, &w, &p);
    assert(w[3].v.read_bytes_per_sec == 0 && w[2].v.read_bytes_per_sec == 100 && w[0].v.write_bytes_per_sec == 0);
    assert(p.read_bytes_per_sec == 100 && p.write_bytes_per_sec == 0);
    // No time between them: none.
    zpool_vdev_rates(first, 0, &v, &p);
    assert(p.read_bytes_per_sec == 0 && v[3].v.read_bytes_per_sec == 0);

    // A pool with no vdev listed, and the totals.
    std::vector<ZpoolVdev> none;
    budyk_zpool_c q{};
    q.size = 100; q.allocated = 90; q.free = 10; q.fragmentation_percent = 3;
    q.found = BUDYK_ZPOOL_SPACE | BUDYK_ZPOOL_FRAG;
    zpool_vdev_rates({}, 0, &none, &q);
    assert(q.disks == 0 && q.errors == 0 && q.read_bytes_per_sec == 0);
    p.size = 1000; p.allocated = 250; p.free = 750; p.fragmentation_percent = 8;
    p.found = BUDYK_ZPOOL_ALL;
    p.read_bytes_per_sec = 7;
    ZpoolStats z{};
    zpool_totals_add(&z, p);
    zpool_totals_add(&z, q);
    assert(z.count == 2 && z.disks == 4 && z.disks_unhealthy == 1 && z.errors == 12);
    assert(z.max_used_percent == 90.0 && z.max_fragmentation_percent == 8.0);
    assert(z.size == 1100 && z.allocated == 340 && z.free == 760 && z.read_bytes_per_sec == 7);
}

void test_datasets() {
    const std::string text =
        "tank\tfilesystem\t900\t100\t24\t0\t0\n"
        "tank/vm\tvolume\t500\t600\t300\t150\t-\n"
        "tank/my home\tfilesystem\t99\t1\t50\t49\t100\n"
        "tank/new\tfilesystem\t0\t100\t0\t-\t0\n"           // before `used` was broken down
        "tank@snap\tsnapshot\t1\t-\t1\t-\t-\n"
        "tank/odd\tfilesystem\t9x\t100\t0\t0\t0\n"
        "tank/short\tfilesystem\t9\t100\t0\t0\n"
        "tank/long\tfilesystem\t9\t100\t0\t0\t0\t0\n"
        "tank/vm\tvolume\t1\t1\t1\t1\t-\n"                   // twice: the first
        "\tfilesystem\t9\t100\t0\t0\t0\n" +
        std::string(256, 'n') + "\tfilesystem\t9\t100\t0\t0\t0\n" +
        std::string(255, 'n') + "\tfilesystem\t18446744073709551615\t18446744073709551615\t0\t0\t0";
    const std::vector<budyk_dataset_space_c> d = zfs_parse_list(text);
    assert(d.size() == 5);
    assert(std::string(d[0].name) == std::string(255, 'n') && budyk_dataset_used_percent(&d[0]) == 50.0);
    assert(std::strcmp(d[1].name, "tank") == 0 && d[1].used == 900 && d[1].available == 100);
    assert(d[1].referenced == 24 && d[1].used_by_snapshots == 0 && d[1].quota == 0 && d[1].volume == 0);
    assert(budyk_dataset_used_percent(&d[1]) == 90.0);
    assert(std::strcmp(d[2].name, "tank/my home") == 0 && d[2].quota == 100 && d[2].used_by_snapshots == 49);
    assert(std::strcmp(d[3].name, "tank/new") == 0 && budyk_dataset_used_percent(&d[3]) == 0.0);
    assert(std::strcmp(d[4].name, "tank/vm") == 0 && d[4].volume == 1 && d[4].used == 500);
    assert(d[4].used_by_snapshots == 150 && d[4].quota == 0);
    ZpoolStats t{};
    for (size_t i = 1; i < d.size(); ++i) zfs_totals_add(&t, d[i]);
    assert(t.dataset_count == 4 && t.used_by_snapshots == 199 && t.max_dataset_used_percent == 99.0);
    assert(zfs_parse_list("").empty() && zfs_parse_list("no datasets available\n").empty());
    // A NUL in a name (a fuzzer's) would cut it short, to "" at its worst.
    const std::string nul(1, '\0');
    assert(zfs_parse_list(nul + "tank\tfilesystem\t9\t1\t0\t0\t0\ntank/" + nul +
                          "a\tfilesystem\t9\t1\t0\t0\t0\n").empty());
    assert(zpool_parse_list(nul + "tank\t100\t50\t50\t1\tONLINE\n").empty());
}

using R = ZpoolReader::Result;

// Ticks until the reader says `want`, 20 s at most.
bool until(ZpoolReader* r, R want, ZpoolStats* t, budyk_detail_c* d = nullptr) {
    for (int i = 0; i < 2000; ++i) {
        r->expect(now_monotonic_ns());
        if (r->take(now_monotonic_ns(), t, d, d, d) == want) return true;
        ::usleep(10000);
    }
    return false;
}

void test_reader() {
    std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
    ZpoolStats t{};

    // 1. The first run is a baseline: the ticks wait for the one after it,
    //    though the interval is an hour. Then the space, the vdevs and
    //    their rates, asked for as they are parsed.
    {
        Log log;
        // Each `get` finds 1 MiB more read by one disk, 2 MiB written by both.
        Rows m{"mirror-0", "tank", 10, 2, 7, 1000, 250}, a{"sda", "mirror-0", 11, 0, 7, 1000},
             b{"sdb", "mirror-0", 12, 0, 6, 1000};
        a.counters[0] = 111; a.counters[1] = b.counters[1] = 222;
        b.errors[2] = 9;
        spill(g_dir + "/vdevs", m.text() + a.text() + b.text());
        script("zpool",
               "if [ \"$1\" = list ]; then printf 'tank\\t1000\\t250\\t750\\t7\\tDEGRADED\\n'; exit; fi\n"
               "n=$(grep -c ^get $dir/runs)\n"
               "sed -e \"s/111$/$((n << 20))/\" -e \"s/222$/$((n << 21))/\" $dir/vdevs\n"
               "echo 'cannot get cache device' >&2; exit 1\n");
        const std::string path = std::string(::getenv("PATH"));
        assert(::setenv("PATH", (g_dir + ":" + path).c_str(), 1) == 0);
        ZpoolReader r("zpool", "", 3600);
        assert(r.start() == 0);
        t.count = 9; d->nzpools = d->nvdevs = 9;
        assert(r.take(now_monotonic_ns(), &t, d.get(), d.get(), d.get()) == R::Waiting);
        assert(t.count == 0 && !t.present && d->nzpools == 0 && d->nvdevs == 0);
        assert(until(&r, R::Read, &t, d.get()));
        assert(runs() == 4);
        assert(slurp(g_dir + "/runs").compare(0, std::string::npos,
                   "list -H -p -o name,size,allocated,free,fragmentation,health\n"
                   "get -H -p -o name,property,value state,asize,allocated,numchildren,parent,guid,"
                   "read_errors,write_errors,checksum_errors,read_bytes,write_bytes,read_ops,write_ops "
                   "tank all-vdevs\n"
                   "list -H -p -o name,size,allocated,free,fragmentation,health\n"
                   "get -H -p -o name,property,value state,asize,allocated,numchildren,parent,guid,"
                   "read_errors,write_errors,checksum_errors,read_bytes,write_bytes,read_ops,write_ops "
                   "tank all-vdevs\n") == 0);
        assert(t.present && t.count == 1 && t.disks == 2 && t.disks_unhealthy == 1 && t.errors == 9);
        assert(t.max_used_percent == 25.0 && t.max_fragmentation_percent == 7.0 && t.free == 750);
        // A second or two apart: 1 MiB read, 4 MiB written.
        assert(t.read_bytes_per_sec > (1u << 20) / 10 && t.read_bytes_per_sec <= 2u << 20);
        const auto ratio = static_cast<double>(t.write_bytes_per_sec) / static_cast<double>(t.read_bytes_per_sec);
        assert(ratio > 3.99 && ratio < 4.01);
        assert(d->nzpools == 1 && std::strcmp(d->zpools[0].state, "DEGRADED") == 0);
        assert(d->zpools[0].found == BUDYK_ZPOOL_ALL && d->zpools[0].write_bytes_per_sec == t.write_bytes_per_sec);
        assert(d->nvdevs == 3 && std::strcmp(d->vdevs[2].name, "tank/sdb") == 0);
        assert(d->vdevs[0].write_bytes_per_sec == t.write_bytes_per_sec && d->vdevs[2].read_bytes_per_sec == 0);
        // Within the interval: the same reading, no run; either list alone.
        r.expect(now_monotonic_ns());
        ::usleep(200000);
        assert(runs() == 4);
        assert(r.take(now_monotonic_ns(), &t, d.get(), nullptr, nullptr) == R::Read && d->nzpools == 1);
        assert(r.take(now_monotonic_ns(), &t, nullptr, d.get(), nullptr) == R::Read && d->nvdevs == 3);
        r.stop(5000);
        assert(log.count("zpool reads 1 ZFS pool(s), 2 disk(s)") == 1);
        // What it says of a cache device and its status 1 are no complaint.
        assert(log.count("cache device") == 0);
        assert(::setenv("PATH", path.c_str(), 1) == 0);
    }

    // 2. A stretch in which no tick read the group: its counters are not
    //    the previous reading, so the next is a baseline again.
    {
        Log log;
        clear_runs();
        ZpoolReader r(g_dir + "/zpool", "", 1);
        assert(r.start() == 0);
        assert(until(&r, R::Read, &t));
        const size_t had = runs();
        assert(had >= 4);
        r.expect(0);
        for (int i = 0; i < 1000 && r.take(now_monotonic_ns(), &t, nullptr, nullptr, nullptr) == R::Read; ++i) ::usleep(10000);
        for (int i = 0; i < 1000 && runs() < had + 2; ++i) { r.expect(now_monotonic_ns()); ::usleep(5000); }
        assert(r.take(now_monotonic_ns(), &t, nullptr, nullptr, nullptr) == R::Waiting);
        assert(until(&r, R::Read, &t) && runs() >= had + 4 && t.read_bytes_per_sec > 0);
    }

    // 3. OpenZFS before 2.2 has no vdev properties: the pools' space at the
    //    first run, what it said once.
    {
        Log log;
        const std::string p = script("old",
            "if [ \"$1\" = list ]; then printf 'b\\t10\\t9\\t1\\t-\\tONLINE\\na\\t1000\\t1\\t999\\t0\\tONLINE\\n'; exit; fi\n"
            "echo 'bad property list: invalid property '\"'state'\" >&2; exit 2\n");
        clear_runs();
        ZpoolReader r(p, "", 1);
        assert(r.start() == 0 && until(&r, R::Read, &t, d.get()));
        assert(t.count == 2 && t.disks == 0 && t.size == 1010 && t.max_used_percent == 90.0);
        assert(d->nzpools == 2 && d->nvdevs == 0 && std::strcmp(d->zpools[0].name, "a") == 0);
        assert(d->zpools[0].found == (BUDYK_ZPOOL_SPACE | BUDYK_ZPOOL_FRAG));
        assert(d->zpools[1].found == BUDYK_ZPOOL_SPACE);
        for (int i = 0; i < 1000 && runs() < 6; ++i) { r.expect(now_monotonic_ns()); ::usleep(10000); }
        assert(runs() >= 6);
        r.stop(5000);
        assert(log.count("read 2 ZFS pool(s), 0 disk(s) and said: no vdevs of a (OpenZFS 2.2 and later "
                         "tell them): bad property list: invalid property 'state' (exit status 2)") == 1);
    }

    // 4. No pool: a reading of none.
    {
        Log log;
        ZpoolReader r(script("none", "exit 0\n"), "", 5);
        assert(r.start() == 0 && until(&r, R::Read, &t, d.get()));
        assert(t.present && t.count == 0 && d->nzpools == 0 && t.max_used_percent == 0);
    }

    // 5. It fails: why, once.
    {
        struct { std::string program, said; } const cases[] = {
            {g_dir + "/none/zpool", "cannot be run (not installed, or not in PATH: collection.zpool.zpool_path"},
            {script("a", "echo 'Failed to initialize the libzfs library.' >&2\nexit 1\n"),
             "Failed to initialize the libzfs library. (exit status 1)"},
            {script("b", "echo 'usage: zpool command args ...'\nexit 0\n"),
             "usage: zpool command args ... (exit status 0)"},
            {script("c", "exit 1\n"), "it said nothing (exit status 1)"},
            {script("e", "kill -11 $$\n"), "killed by signal 11"},
        };
        for (const auto& c : cases) {
            Log log;
            ZpoolReader r(c.program, "", 5);
            assert(r.start() == 0 && until(&r, R::Failed, &t, d.get()));
            assert(!t.present && d->nzpools == 0);
            r.stop(5000);
            assert(log.count(c.said) == 1);
        }
    }

    // 6. The timeout is the whole run's: one that hangs on the second pool.
    {
        Log log;
        ZpoolReader r(script("slow",
            "if [ \"$1\" = list ]; then printf 'a\\t9\\t1\\t8\\t0\\tONLINE\\nb\\t9\\t1\\t8\\t0\\tONLINE\\n'; exit; fi\n"
            "case \"$*\" in *' b '*) exec sleep 60 ;; esac\nsleep 0.5; cat $dir/vdevs\n"), "", 1, 2);
        const uint64_t a = now_monotonic_ns();
        assert(r.start() == 0 && until(&r, R::Failed, &t));
        assert(now_monotonic_ns() - a < 4 * kSec);
        assert(log.count("it did not finish in ") == 1);
    }

    // 7. More than a pipe holds: a pool of 2000 disks, some 500 KiB. All of
    //    them counted, the list the first BUDYK_MAX_ENTITIES.
    {
        Log log;
        std::string many;
        for (uint64_t i = 0; i < 2000; ++i) {
            many += Rows{"disk" + std::to_string(i), "big", 100 + i, 0, 7, 10, 1}.text();
        }
        spill(g_dir + "/many", many);
        ZpoolReader r(script("big",
            "if [ \"$1\" = list ]; then printf 'big\\t9\\t1\\t8\\t0\\tONLINE\\n'; else cat $dir/many; fi\n"), "", 5);
        assert(r.start() == 0 && until(&r, R::Read, &t, d.get()));
        assert(t.disks == 2000 && d->nvdevs == BUDYK_MAX_ENTITIES);
        assert(std::strcmp(d->vdevs[BUDYK_MAX_ENTITIES - 1].name, "big/disk255") == 0);
    }
}

// A tick: the list of the datasets is collected where zfs was read, and
// left out where it was not, the pools' beside it.
void test_collected() {
    const std::string zpool = script("old", "if [ \"$1\" = list ]; then printf 'a\\t10\\t9\\t1\\t-\\tONLINE\\n'; exit; fi\n"
                                            "echo 'bad property list' >&2; exit 2\n");
    constexpr uint32_t kLists = kDetailZpools | kDetailVdevs | kDetailSpaces;
    const std::string zfs = script("zfs", "printf 'a\\tfilesystem\\t1\\t3\\t1\\t0\\t0\\n'\n");
    for (const std::string& program : {zfs, script("a", "exit 1\n"), std::string()}) {
        Log log;
        ZpoolStats t{};
        ZpoolReader r(zpool, program, 3600);
        assert(r.start() == 0 && until(&r, R::Read, &t));
        CollectContext ctx;
        ctx.zpool = &r;
        Sample s{};
        s.timestamp_nanos = now_realtime_ns();
        collect_one(&s, &ctx, metric_set_full());
        assert((s.groups & kGroupZpool) != 0 && s.zpool.count == 1 && ctx.detail->nzpools == 1);
        assert((ctx.detail->collected & kLists) == (program == zfs ? kLists : kLists & ~kDetailSpaces));
        assert(ctx.detail->nspaces == (program == zfs ? 1u : 0u) && s.zpool.datasets_read == (program == zfs));
    }
}

// The datasets, read by zfs in the same run.
void test_reader_datasets() {
    std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
    ZpoolStats t{};
    const std::string zpool = script("old", "if [ \"$1\" = list ]; then printf 'a\\t10\\t9\\t1\\t-\\tONLINE\\n'; exit; fi\n"
                                            "echo 'bad property list' >&2; exit 2\n");

    // 1. The totals of all, the list the first BUDYK_MAX_ENTITIES; asked
    //    for as they are parsed.
    {
        Log log;
        clear_runs();
        std::string many = "a\tfilesystem\t90\t10\t1\t0\t0\n";
        for (int i = 0; i < 300; ++i) {
            many += "a/" + std::to_string(1000 + i) + "\tvolume\t1\t10\t1\t2\t-\n";
        }
        spill(g_dir + "/many", many);
        ZpoolReader r(zpool, script("zfs", "cat $dir/many\n"), 3600);
        assert(r.start() == 0 && until(&r, R::Read, &t, d.get()));
        assert(t.datasets_read && t.dataset_count == 301 && t.used_by_snapshots == 600);
        assert(t.max_dataset_used_percent == 90.0 && t.count == 1);
        assert(d->nspaces == BUDYK_MAX_ENTITIES && std::strcmp(d->spaces[0].name, "a") == 0);
        assert(std::strcmp(d->spaces[255].name, "a/1254") == 0 && d->spaces[255].volume == 1);
        assert(slurp(g_dir + "/runs").find("\nlist -H -p -t filesystem,volume -o name,type,used,available,"
                                           "referenced,usedbysnapshots,quota\n") != std::string::npos);
        assert(r.take(now_monotonic_ns(), &t, nullptr, nullptr, nullptr) == R::Read && t.dataset_count == 301);
        r.stop(5000);
        assert(log.count("read 1 ZFS pool(s), 0 disk(s), 301 dataset(s) and said: no vdevs of a") == 1);
    }

    // 2. It fails: the pools without the datasets, why once a change.
    {
        struct { std::string program, said; } const cases[] = {
            {g_dir + "/none/zfs", "cannot be run (not installed, or not in PATH: collection.zpool.zfs_path"},
            {script("a", "echo 'Permission denied' >&2\nexit 1\n"), "Permission denied (exit status 1)"},
            {script("b", "echo 'usage: zfs command args ...'\n"), "usage: zfs command args ... (exit status 0)"},
            {script("e", "kill -11 $$\n"), "killed by signal 11"},
        };
        for (const auto& c : cases) {
            Log log;
            d->nspaces = 9;
            ZpoolReader r(zpool, c.program, 1);
            assert(r.start() == 0 && until(&r, R::Read, &t, d.get()));
            assert(t.count == 1 && !t.datasets_read && t.dataset_count == 0 && t.max_dataset_used_percent == 0);
            assert(d->nzpools == 1 && d->nspaces == 0);
            r.stop(5000);
            assert(log.count("no datasets' space: " + c.program + ": ") == 1 && log.count(c.said) == 1);
        }
    }

    // 3. A pool it cannot reach: the others' datasets, and what it said.
    {
        Log log;
        ZpoolReader r(zpool, script("c", "printf 'a\\tfilesystem\\t1\\t3\\t1\\t0\\t0\\n'\n"
                                         "echo 'cannot open b: I/O error' >&2; exit 1\n"), 5);
        assert(r.start() == 0 && until(&r, R::Read, &t, d.get()));
        assert(t.datasets_read && t.dataset_count == 1 && t.max_dataset_used_percent == 25.0);
        r.stop(5000);
        assert(log.count("cannot open b: I/O error (exit status 1)") == 1 && log.count("no datasets' space") == 0);
    }

    // 4. No dataset: read, none.
    {
        ZpoolReader r(zpool, script("none", "exit 0\n"), 5);
        assert(r.start() == 0 && until(&r, R::Read, &t, d.get()));
        assert(t.datasets_read && t.dataset_count == 0 && d->nspaces == 0);
    }

    // 5. One that takes too long: the pools are read, and the runs after
    //    leave it alone, what was said of it once.
    {
        Log log;
        const std::string zfs = script("slow", "exec sleep 60\n");
        clear_runs();
        ZpoolReader r(zpool, zfs, 1, 2);
        assert(r.start() == 0 && until(&r, R::Read, &t, d.get()));
        assert(t.count == 1 && !t.datasets_read);
        const size_t had = runs();                    // zpool twice and zfs, or more
        for (int i = 0; i < 1000 && runs() < had + 4; ++i) { r.expect(now_monotonic_ns()); ::usleep(10000); }
        const std::string all = slurp(g_dir + "/runs");
        size_t zfs_runs = 0;
        for (size_t at = 0; (at = all.find("filesystem,volume", at)) != std::string::npos; ++at) ++zfs_runs;
        assert(runs() >= had + 4 && zfs_runs == 1);
        r.stop(5000);
        assert(log.count("it did not finish in ") == 1 && log.count("tried again every 10 min") == 1);
    }
}

} // namespace

int main() {
    char tmpl[] = "/tmp/budyk_zpool_XXXXXX";
    assert(::mkdtemp(tmpl) != nullptr);
    g_dir = tmpl;
    std::signal(SIGABRT, on_abort);
    test_list();
    test_vdevs();
    test_rates();
    test_datasets();
    test_reader();
    test_reader_datasets();
    test_collected();
    for (const char* f : {"zpool", "zfs", "old", "none", "a", "b", "c", "e", "slow", "big", "many", "vdevs", "runs", "log"}) {
        ::unlink((g_dir + "/" + f).c_str());
    }
    assert(::rmdir(g_dir.c_str()) == 0);
    return 0;
}
