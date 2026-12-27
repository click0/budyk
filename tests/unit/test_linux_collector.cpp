// SPDX-License-Identifier: BSD-3-Clause
// Exercises the Linux collector C functions against the running host.
// Only added to the build when BUDYK_PLATFORM == linux (see tests/CMakeLists.txt).

#include "core/sample_c.h"

#include <cassert>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace {

// A fixture tree that stands in for /proc (budyk_linux_set_proc_root),
// and its sys/ for /sys: no interface is a device there unless a test
// says so, whatever this host's own are.
struct Fixture {
    std::string root;
    Fixture() {
        char tmpl[] = "/tmp/budyk_procfx_XXXXXX";
        const char* d = mkdtemp(tmpl);
        assert(d != nullptr);
        root = d;
        budyk_linux_set_sys_root((root + "/sys").c_str());
    }
    ~Fixture() {
        budyk_linux_set_proc_root(nullptr);
        budyk_linux_set_sys_root(nullptr);
        const std::string cmd = "rm -rf " + root;
        if (std::system(cmd.c_str()) != 0) std::fprintf(stderr, "cleanup of %s failed\n", root.c_str());
    }
    void file(const std::string& rel, const std::string& body) const {
        const std::string path = root + "/" + rel;
        for (size_t i = root.size() + 1; i < path.size(); ++i) {
            if (path[i] == '/') ::mkdir(path.substr(0, i).c_str(), 0700);
        }
        FILE* f = std::fopen(path.c_str(), "w");
        assert(f != nullptr);
        std::fputs(body.c_str(), f);
        std::fclose(f);
    }
};

bool near(double a, double b) { return std::fabs(a - b) < 1e-6; }

} // namespace

int main() {
    // 1. Memory: MemTotal / MemAvailable present and sane.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        int rc = budyk_collect_memory_linux(&s);
        assert(rc == 0);
        assert(s.mem.total     > 0);
        assert(s.mem.available <= s.mem.total);
        assert(s.mem.available_percent >= 0.0);
        assert(s.mem.available_percent <= 100.0);
        // Swap is optional: may be zero on stripped CI containers.
        if (s.swap.total > 0) {
            assert(s.swap.used <= s.swap.total);
            assert(s.swap.used_percent >= 0.0);
            assert(s.swap.used_percent <= 100.0);
        }
    }

    // 2. Uptime: non-zero, positive.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        int rc = budyk_collect_uptime_linux(&s);
        assert(rc == 0);
        assert(s.uptime_seconds > 0.0);
    }

    // 3. Load average: three non-negative numbers.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        int rc = budyk_collect_load_linux(&s);
        assert(rc == 0);
        assert(s.load.avg_1m  >= 0.0);
        assert(s.load.avg_5m  >= 0.0);
        assert(s.load.avg_15m >= 0.0);
    }

    // 4. CPU delta: first call baselines (0%), second call yields a
    //    valid percentage in [0,100] and cpu.count > 0.
    {
        budyk_cpu_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));

        budyk_sample_c s1;
        std::memset(&s1, 0, sizeof(s1));
        assert(budyk_collect_cpu_linux(&ctx, &s1) == 0);
        assert(s1.cpu.count > 0);
        assert(s1.cpu.total_percent == 0.0);   // no baseline yet
        assert(ctx.has_prev == 1);

        // Burn a little CPU to guarantee the second call has a delta.
        volatile uint64_t acc = 0;
        for (uint64_t i = 0; i < 2'000'000ULL; ++i) acc += i;
        (void)acc;

        budyk_sample_c s2;
        std::memset(&s2, 0, sizeof(s2));
        assert(budyk_collect_cpu_linux(&ctx, &s2) == 0);
        assert(s2.cpu.count == s1.cpu.count);
        assert(s2.cpu.total_percent >= 0.0);
        assert(s2.cpu.total_percent <= 100.0);
    }

    // 5. Null-pointer guard.
    {
        assert(budyk_collect_memory_linux(nullptr) != 0);
        assert(budyk_collect_uptime_linux(nullptr) != 0);
        assert(budyk_collect_load_linux  (nullptr) != 0);
        budyk_cpu_ctx_c ctx{};
        budyk_sample_c  s{};
        assert(budyk_collect_cpu_linux(nullptr, &s) != 0);
        assert(budyk_collect_cpu_linux(&ctx, nullptr) != 0);

        budyk_disk_ctx_c dctx{};
        budyk_net_ctx_c  nctx{};
        assert(budyk_collect_disk_linux   (nullptr, &s) != 0);
        assert(budyk_collect_disk_linux   (&dctx, nullptr) != 0);
        assert(budyk_collect_network_linux(nullptr, &s) != 0);
        assert(budyk_collect_network_linux(&nctx, nullptr) != 0);
        assert(budyk_collect_proc_linux   (nullptr) != 0);
        assert(budyk_collect_entropy_linux(nullptr) != 0);
        assert(budyk_collect_self_linux   (nullptr) != 0);
        assert(budyk_collect_thermal_linux(nullptr) != 0);
    }

    // Container / sandbox detection — /proc/diskstats and /proc/net/dev may
    // be absent or empty inside stripped environments (docker-scratch, some
    // CI runners). Skip the disk/net blocks in that case — they're exercised
    // on the real host in production CI and manually.
    const bool has_diskstats = (access("/proc/diskstats", R_OK) == 0);
    bool has_netdev = false;
    if (FILE* f = std::fopen("/proc/net/dev", "r")) {
        char line[8];
        has_netdev = (std::fgets(line, sizeof(line), f) != nullptr);
        std::fclose(f);
    }

    // 6. Disk: first call baselines (0 B/s); second call populates rates
    //    and preserves device_count.
    if (has_diskstats) {
        budyk_disk_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));

        budyk_sample_c s1;
        std::memset(&s1, 0, sizeof(s1));
        s1.timestamp_nanos = 1'000'000'000ULL;           // 1.0 s
        assert(budyk_collect_disk_linux(&ctx, &s1) == 0);
        assert(s1.disk.read_bytes_per_sec  == 0);
        assert(s1.disk.write_bytes_per_sec == 0);
        assert(ctx.has_prev == 1);

        // Stripped CI containers may expose zero whole disks — just assert
        // the field was populated consistently between calls.
        budyk_sample_c s2;
        std::memset(&s2, 0, sizeof(s2));
        s2.timestamp_nanos = 2'000'000'000ULL;           // dt = 1 s
        assert(budyk_collect_disk_linux(&ctx, &s2) == 0);
        assert(s2.disk.device_count == s1.disk.device_count);
        (void)s2.disk.read_bytes_per_sec;
        (void)s2.disk.write_bytes_per_sec;
    } else {
        std::printf("test_linux_collector: skip disk (no /proc/diskstats)\n");
    }

    // 7. Network: first call baselines (0 B/s); second call populates
    //    rates and preserves interface_count.
    if (has_netdev) {
        budyk_net_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));

        budyk_sample_c s1;
        std::memset(&s1, 0, sizeof(s1));
        s1.timestamp_nanos = 1'000'000'000ULL;
        assert(budyk_collect_network_linux(&ctx, &s1) == 0);
        assert(s1.net.rx_bytes_per_sec == 0);
        assert(s1.net.tx_bytes_per_sec == 0);
        assert(ctx.has_prev == 1);

        budyk_sample_c s2;
        std::memset(&s2, 0, sizeof(s2));
        s2.timestamp_nanos = 2'000'000'000ULL;
        assert(budyk_collect_network_linux(&ctx, &s2) == 0);
        assert(s2.net.interface_count == s1.net.interface_count);
        (void)s2.net.rx_bytes_per_sec;
        (void)s2.net.tx_bytes_per_sec;
    } else {
        std::printf("test_linux_collector: skip net  (empty /proc/net/dev)\n");
    }

    // 7b. Processes by state on this host: the states add up to total,
    //     this test process is one of them (running), and every process
    //     has at least one thread.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_proc_linux(&s) == 0);
        assert(s.proc.total > 0 && s.proc.running >= 1);
        assert(s.proc.running + s.proc.sleeping + s.proc.blocked + s.proc.stopped +
               s.proc.zombie == s.proc.total);
        assert(s.proc.threads >= s.proc.total);
    }

    // 7f. The /proc/<pid>/stat parser: comm may hold spaces and ')';
    //     num_threads is field 20. A line cut before it is refused; one
    //     cut after it reads 0 for the rest. The whole line: pid, comm
    //     (at most 31 bytes kept), flags, utime + stime, starttime, rss.
    {
        char st = 0;
        uint32_t th = 0;
        assert(budyk_linux_parse_proc_stat(
            "42 (my (odd) proc) S 1 42 42 0 -1 4194560 100 0 0 0 5 3 0 0 20 0 7 0 123 0\n",
            &st, &th) == 0);
        assert(st == 'S' && th == 7);
        assert(budyk_linux_parse_proc_stat("1 (init) R 0 1 1 0 -1", &st, &th) != 0);
        assert(budyk_linux_parse_proc_stat("no parens here", &st, &th) != 0);

        budyk_proc_read_c r;
        uint32_t flags = 0;
        assert(budyk_linux_parse_proc_stat_ex(
            "4242 (my (odd) proc) R 1 42 42 0 -1 2097216 100 0 0 0 250 70 9 9 20 0 3 0 777 "
            "123456 1500 18446744073709551615 1 1\n", &r, &flags) == 0);
        assert(r.pid == 4242 && std::string(r.name) == "my (odd) proc" && r.state == 'R');
        assert(flags == 2097216 && (flags & 0x00200000u) != 0);
        assert(r.cpu == 320 && r.threads == 3 && r.start == 777);
        assert(r.rss_bytes == 1500ULL * static_cast<uint64_t>(sysconf(_SC_PAGESIZE)));
        assert(budyk_linux_parse_proc_stat_ex(
            "7 (abcdefghijklmnopqrstuvwxyz0123456789) S 1 1 1 0 -1 0 0 0 0 0 1 1 0 0 20 0 1\n",
            &r, &flags) == 0);
        assert(std::string(r.name) == "abcdefghijklmnopqrstuvwxyz01234" && r.start == 0 &&
               r.rss_bytes == 0 && r.cpu == 2);
    }

    // 7g. Processes against a fixture /proc: one of each state (I and P
    //     count as sleeping, t as stopped, K (wakekill, kernels 3.9 to
    //     4.13) as blocked), X and x (dead) not counted, a directory
    //     that is not a pid skipped, threads summed.
    {
        Fixture fx;
        const char* tail = " 1 1 1 0 -1 0 0 0 0 0 0 0 0 0 20 0 %d 0 1 0\n";
        const char states[] = {'R', 'S', 'I', 'D', 'T', 't', 'Z', 'P', 'X', 'K', 'x'};
        for (int i = 0; i < 11; ++i) {
            char line[256];
            std::snprintf(line, sizeof(line), "%d (p%d) %c", 100 + i, i, states[i]);
            char rest[128];
            std::snprintf(rest, sizeof(rest), tail, i + 1);
            fx.file(std::to_string(100 + i) + "/stat", std::string(line) + rest);
        }
        fx.file("self/stat", "1 (self) R 1 1 1 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 1 0\n");
        // A name with a line break (prctl(PR_SET_NAME, "miner\n") is one
        // call for any process): read up to a newline, its line had no
        // ')' and the process hid from the counts and the top list.
        fx.file("120/stat", "120 (miner\n) R 1 1 1 0 -1 0 0 0 0 0 0 0 0 0 20 0 9 0 1 0\n");
        budyk_linux_set_proc_root(fx.root.c_str());
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_proc_linux(&s) == 0);
        assert(s.proc.total == 10 && s.proc.running == 2 && s.proc.sleeping == 3);
        assert(s.proc.blocked == 2 && s.proc.stopped == 2 && s.proc.zombie == 1);
        assert(s.proc.threads == 1 + 2 + 3 + 4 + 5 + 6 + 7 + 8 + 10 + 9);
    }

    // 7g2. The top processes against a fixture /proc: CPU% from the
    //      change in utime + stime over the time between reads (clock
    //      ticks, sysconf(_SC_CLK_TCK)); kernel threads left out; a pid
    //      reused (another starttime) starts from 0; an idle process is
    //      listed for its RSS; largest CPU first.
    {
        Fixture fx;
        const long tck  = sysconf(_SC_CLK_TCK);
        const long page = sysconf(_SC_PAGESIZE);
        // pid, comm, state, flags, utime, starttime, rss pages
        auto proc = [&](int pid, const char* comm, char st, unsigned flags, long utime,
                        long start, long rss) {
            char line[512];
            std::snprintf(line, sizeof(line),
                          "%d (%s) %c 1 1 1 0 -1 %u 0 0 0 0 %ld 0 0 0 20 0 1 0 %ld 1000 %ld\n",
                          pid, comm, st, flags, utime, start, rss);
            fx.file(std::to_string(pid) + "/stat", line);
        };
        proc(10, "busy one", 'R', 0, 100, 5, 10);
        proc(11, "kworker/0:1", 'I', 0x00200000u, 100, 5, 0);
        proc(12, "fat", 'S', 0, 50, 5, 100000);
        proc(13, "reused", 'S', 0, 400, 5, 20);
        budyk_linux_set_proc_root(fx.root.c_str());
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.timestamp_nanos = 1000000000ULL;
        assert(budyk_collect_proc_linux_ex(&s, d.get()) == 0);
        assert(s.proc.total == 4);
        assert(d->nprocs == 3);                       // no kernel thread; nothing busy yet
        for (uint32_t i = 0; i < d->nprocs; ++i) assert(d->procs[i].cpu_percent == 0.0);
        assert(d->procs[0].pid == 12);                // by RSS
        // Two seconds on: 10 used 1 s of CPU (tck ticks), 12 none, 13 is
        // a new process under the old pid.
        proc(10, "busy one", 'R', 0, 100 + tck, 5, 10);
        proc(11, "kworker/0:1", 'I', 0x00200000u, 100 + 10 * tck, 5, 0);
        proc(13, "reused", 'S', 0, 400 + tck, 9, 20);
        s.timestamp_nanos += 2000000000ULL;
        assert(budyk_collect_proc_linux_ex(&s, d.get()) == 0);
        assert(d->nprocs == 3);
        assert(d->procs[0].pid == 10 && std::string(d->procs[0].name) == "busy one");
        assert(near(d->procs[0].cpu_percent, 50.0) && d->procs[0].state == 'R');
        assert(d->procs[0].rss_bytes == 10ULL * static_cast<uint64_t>(page));
        assert(d->procs[1].pid == 12 && d->procs[1].cpu_percent == 0.0);
        assert(d->procs[2].pid == 13 && d->procs[2].cpu_percent == 0.0);   // reused: no rate
        for (uint32_t i = 0; i < d->nprocs; ++i) assert(d->procs[i].pid != 11);
        // Without d: the counts only.
        assert(budyk_collect_proc_linux_ex(&s, nullptr) == 0 && s.proc.total == 4);
    }

    // 7g3. The tracker itself: the top BUDYK_TOP_EACH by CPU and by RSS,
    //      each process once, by CPU then RSS; a process past
    //      BUDYK_MAX_TRACKED_PROCS has no rate; reads in any pid order.
    {
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        auto read = [&](uint64_t ns, int count, uint64_t cpu_step) {
            budyk_procs_begin(d.get(), ns);
            for (int i = count; i >= 1; --i) {              // descending pids
                budyk_proc_read_c r;
                std::memset(&r, 0, sizeof(r));
                r.pid       = i;
                r.start     = 1;
                r.cpu       = static_cast<uint64_t>(i) * cpu_step;   // more CPU for higher pids
                r.rss_bytes = static_cast<uint64_t>(count - i + 1) * 1000; // more RSS for lower pids
                r.state     = 'S';
                std::snprintf(r.name, sizeof(r.name), "p%d", i);
                budyk_procs_add(d.get(), &r, 100.0);
            }
            budyk_procs_end(d.get());
        };
        read(1000000000ULL, 50, 0);
        assert(d->nprocs == BUDYK_TOP_EACH);                // RSS only: none busy
        read(2000000000ULL, 50, 100);                      // pid i used i s in 1 s
        assert(d->nprocs == 2 * BUDYK_TOP_EACH);
        assert(d->procs[0].pid == 50 && near(d->procs[0].cpu_percent, 5000.0));
        assert(d->procs[BUDYK_TOP_EACH - 1].pid == 41);
        assert(d->procs[BUDYK_TOP_EACH].pid == 10 && d->procs[2 * BUDYK_TOP_EACH - 1].pid == 1);
        for (uint32_t i = 1; i < d->nprocs; ++i) {
            assert(d->procs[i - 1].cpu_percent >= d->procs[i].cpu_percent);
        }
        // Both tops at once: the union holds each once.
        budyk_procs_begin(d.get(), 3000000000ULL);
        budyk_proc_read_c big;
        std::memset(&big, 0, sizeof(big));
        big.pid = 7; big.start = 1; big.cpu = 7 * 200; big.rss_bytes = 1ULL << 40;
        budyk_procs_add(d.get(), &big, 100.0);
        budyk_procs_end(d.get());
        assert(d->nprocs == 1 && d->procs[0].pid == 7);

        // More processes than tracked: the ones read past the limit
        // (here the last five, pids 5..1, listed for their RSS) read 0.
        const int many = BUDYK_MAX_TRACKED_PROCS + 5;
        read(4000000000ULL, many, 0);
        read(5000000000ULL, many, 100);
        assert(d->nproc_track[d->proc_cur] == BUDYK_MAX_TRACKED_PROCS);
        assert(d->procs[0].pid == many && d->procs[0].cpu_percent > 0.0);
        int untracked = 0;
        for (uint32_t i = 0; i < d->nprocs; ++i) {
            if (d->procs[i].pid <= 5) {
                assert(d->procs[i].cpu_percent == 0.0);
                ++untracked;
            } else if (d->procs[i].pid <= 10) {
                assert(d->procs[i].cpu_percent > 0.0);
            }
        }
        assert(untracked == 5);
    }

    // 7h. TCP / UDP against a fixture: the snmp columns are looked up by
    //     name (here in an order no kernel uses), the rates come from the
    //     delta over the elapsed time, TIME_WAIT from sockstat.
    {
        Fixture fx;
        auto snmp = [&](unsigned act, unsigned estab, unsigned retr, unsigned udp_in) {
            char buf[1024];
            std::snprintf(buf, sizeof(buf),
                "Ip: Forwarding DefaultTTL\nIp: 1 64\n"
                "Tcp: CurrEstab ActiveOpens PassiveOpens InSegs OutSegs RetransSegs InErrs\n"
                "Tcp: %u %u 5 1000 900 %u 2\n"
                "Udp: InDatagrams NoPorts InErrors OutDatagrams\n"
                "Udp: %u 3 1 40\n", estab, act, retr, udp_in);
            fx.file("net/snmp", buf);
        };
        fx.file("net/sockstat", "sockets: used 100\nTCP: inuse 5 orphan 0 tw 17 alloc 6 mem 1\n");
        budyk_linux_set_proc_root(fx.root.c_str());
        budyk_netstat_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        snmp(10, 4, 50, 100);
        s.timestamp_nanos = 1'000'000'000ULL;
        assert(budyk_collect_netstat_linux(&ctx, &s) == 0);
        assert(s.tcp.present && s.udp.present);
        assert(s.tcp.established == 4 && s.tcp.time_wait == 17);
        assert(s.tcp.active_opens_per_sec == 0.0);         // baseline
        snmp(30, 6, 54, 300);
        s.timestamp_nanos = 3'000'000'000ULL;              // 2 s later
        assert(budyk_collect_netstat_linux(&ctx, &s) == 0);
        assert(s.tcp.established == 6);
        assert(near(s.tcp.active_opens_per_sec, 10.0));     // 20 in 2 s
        assert(near(s.tcp.retransmits_per_sec, 2.0));
        assert(near(s.udp.in_datagrams_per_sec, 100.0));
        assert(near(s.tcp.passive_opens_per_sec, 0.0));
        // UDP over IPv6 is counted apart, in snmp6, and added: 40 more
        // datagrams in and 2 more errors in these 2 s. (IPv6's UDP read 0.)
        fx.file("net/snmp6", "Ip6InReceives 5\nUdp6InDatagrams 1000\nUdp6NoPorts 0\n"
                             "Udp6InErrors 7\nUdp6OutDatagrams 50\nUdpLite6InDatagrams 9\n");
        s.timestamp_nanos = 3'500'000'000ULL;
        assert(budyk_collect_netstat_linux(&ctx, &s) == 0);   // IPv6 appears: a jump, once
        fx.file("net/snmp6", "Ip6InReceives 5\nUdp6InDatagrams 1040\nUdp6NoPorts 0\n"
                             "Udp6InErrors 9\nUdp6OutDatagrams 50\nUdpLite6InDatagrams 9\n");
        snmp(30, 6, 54, 340);                               // and 40 over IPv4
        s.timestamp_nanos = 5'500'000'000ULL;
        assert(budyk_collect_netstat_linux(&ctx, &s) == 0);
        assert(near(s.udp.in_datagrams_per_sec, 40.0));     // (40 + 40) / 2 s
        assert(near(s.udp.in_errors_per_sec, 1.0));
        ::unlink((fx.root + "/net/snmp6").c_str());
        snmp(5, 6, 54, 300);                                // a counter went back
        s.timestamp_nanos = 6'500'000'000ULL;
        assert(budyk_collect_netstat_linux(&ctx, &s) == 0);
        assert(s.tcp.active_opens_per_sec == 0.0);
        // A 32-bit kernel's counter wraps at 2^32: from the upper half to
        // the lower is the count it took to get there and back, not 0 (an
        // interval of ActiveOpens was lost on a Raspberry Pi OS).
        snmp(4294967000u, 6, 54, 300);
        s.timestamp_nanos = 7'500'000'000ULL;
        assert(budyk_collect_netstat_linux(&ctx, &s) == 0);
        snmp(500, 6, 54, 300);
        s.timestamp_nanos = 8'500'000'000ULL;
        assert(budyk_collect_netstat_linux(&ctx, &s) == 0);
        assert(near(s.tcp.active_opens_per_sec, 296.0 + 500.0));

        fx.file("net/snmp", "Ip: Forwarding\nIp: 1\n");   // no Tcp/Udp lines
        assert(budyk_collect_netstat_linux(&ctx, &s) != 0);
        assert(!s.tcp.present && !s.udp.present && !s.icmp.present);
    }

    // 7h2. ICMP from the "Icmp:" pair, not "IcmpMsg:" (whose columns
    //      differ); by name, rates over the elapsed time.
    {
        Fixture fx;
        auto snmp = [&](unsigned in, unsigned out, unsigned err, unsigned unr) {
            char buf[1024];
            std::snprintf(buf, sizeof(buf),
                "Icmp: InMsgs InErrors InCsumErrors InDestUnreachs OutMsgs OutErrors\n"
                "Icmp: %u %u 0 %u %u 0\n"
                "IcmpMsg: InType3 OutType3 InMsgs\n"
                "IcmpMsg: 7 9 999999\n", in, err, unr, out);
            fx.file("net/snmp", buf);
        };
        budyk_linux_set_proc_root(fx.root.c_str());
        budyk_netstat_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        snmp(100, 50, 2, 10);
        s.timestamp_nanos = 1'000'000'000ULL;
        assert(budyk_collect_netstat_linux(&ctx, &s) == 0);   // ICMP alone is enough
        assert(s.icmp.present && !s.tcp.present && s.icmp.in_msgs_per_sec == 0.0);
        snmp(140, 70, 6, 30);
        s.timestamp_nanos = 3'000'000'000ULL;                  // 2 s later
        assert(budyk_collect_netstat_linux(&ctx, &s) == 0);
        assert(near(s.icmp.in_msgs_per_sec, 20.0) && near(s.icmp.out_msgs_per_sec, 10.0));
        assert(near(s.icmp.in_errors_per_sec, 2.0) && near(s.icmp.in_dest_unreachs_per_sec, 10.0));
    }

    // 7i. TCP / UDP and clock sync on this host.
    {
        budyk_netstat_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.timestamp_nanos = 1;
        assert(budyk_collect_netstat_linux(&ctx, &s) == 0);
        assert(s.tcp.present && s.udp.present);
        assert(budyk_collect_clock_linux(&s) == 0);
        assert(s.clock.present && s.clock.max_error_ms >= 0.0);
    }

    // 7j. Filesystems: on this host at least the one holding /tmp is
    //     counted. Against a fixture mounts file whose entries point at
    //     real, distinct filesystems (the one under /tmp, /dev, /dev/shm),
    //     so each rule alone decides the count: pseudo, network, FUSE and
    //     read-only filesystems are skipped (a mount read-only only in
    //     this namespace is not one), a second mount of the same
    //     filesystem counts once, an escaped mount point (\040) is
    //     unescaped, a mount point that is gone is skipped.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_fs_linux(&s) == 0);
        assert(s.fs.present && s.fs.count >= 1);
        assert(s.fs.max_used_percent > 0.0 && s.fs.max_used_percent <= 100.0);

        char m[] = "/a\\040b\\011c\\134d";
        budyk_linux_unescape_mount(m);
        assert(std::strcmp(m, "/a b\tc\\d") == 0);

        Fixture fx;
        const std::string spaced = fx.root + "/with space";
        assert(::mkdir(spaced.c_str(), 0700) == 0);
        const bool shm = ::access("/dev/shm", F_OK) == 0;
        // mountinfo: mount ID, parent, dev, root, mount point, the mount's
        // options, optional fields, "-", type, source, the filesystem's
        // own options.
        fx.file("self/mountinfo",
            "20 1 0:5 / /proc rw - proc proc rw\n"
            "21 1 0:6 / /sys rw - sysfs sysfs rw\n"
            // Read-only only in this mount namespace (systemd's
            // ProtectSystem=strict): the filesystem itself is rw, counted.
            "22 1 8:1 / " + fx.root + "/with\\040space ro,relatime shared:1 - ext4 /dev/sdz1 rw,errors=remount-ro\n"
            "23 1 8:3 / /dev ro - ext4 /dev/sdz3 ro\n"                 // read-only filesystem
            "24 1 8:5 / /dev rw - ext4 /dev/sdz5 ro\n"                 // the same, mounted rw
            "25 1 0:40 / /dev rw - nfs4 server:/x rw\n"               // network
            "26 1 0:41 / /dev rw - fuse.sshfs sshfs#u@h: rw\n"        // FUSE
            "27 1 7:0 / /dev rw - squashfs /dev/loop0 ro\n"           // an image
            "28 1 0:26 / /dev/shm rw,nosuid - tmpfs tmpfs rw\n"       // counted
            "29 1 0:26 / /dev/shm rw - tmpfs tmpfs rw\n"              // the same again
            "30 1 8:9 / /nonexistent-mount rw - ext4 /dev/sdz9 rw\n"); // gone
        budyk_linux_set_proc_root(fx.root.c_str());
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_fs_linux(&s) == 0);
        assert(s.fs.present);
        assert(s.fs.count == (shm ? 2u : 1u));
        // Which ones: the one read-only only in this namespace, not the
        // read-only filesystem mounted rw.
        std::unique_ptr<budyk_detail_c> det(new budyk_detail_c());
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_fs_linux_ex(&s, det.get()) == 0);
        assert(det->nmounts == s.fs.count);
        assert(fx.root + "/with space" == det->mounts[0].mount);
        for (uint32_t i = 0; i < det->nmounts; ++i) assert(std::strcmp(det->mounts[i].mount, "/dev") != 0);
        budyk_linux_set_proc_root(nullptr);
    }

    // 7b'. collection.host_root: in a container with the host's / mounted
    //      (the compose file's /host), the host's mount table,
    //      <host_root>/proc/1/mountinfo, not this process's, and statvfs()
    //      of each point under the root, named as the host names it. The
    //      first point is there only under the root: read without it, it
    //      would be skipped and "/" (this machine's own) counted instead.
    //      A point the container does not have is skipped; a trailing '/'
    //      is the same root; "" and "/" are none.
    {
        Fixture fx;
        const std::string host = fx.root + "/host";
        assert(::mkdir(host.c_str(), 0700) == 0);
        assert(::mkdir((host + "/budyk_fixture_point").c_str(), 0700) == 0);
        fx.file("host/proc/1/mountinfo",
            "2 1 8:2 / /budyk_fixture_point rw,relatime - ext4 /dev/sda2 rw\n"
            "1 0 8:1 / / rw,relatime - ext4 /dev/sda1 rw\n"            // the same filesystem here
            "3 1 8:3 / /budyk_not_in_the_container rw - ext4 /dev/sda3 rw\n"
            "4 1 0:5 / /proc rw - proc proc rw\n");
        // This process's own table: what is read without the root.
        fx.file("self/mountinfo", "9 1 8:9 / " + fx.root + " rw - ext4 /dev/sdz9 rw\n");
        budyk_linux_set_proc_root(fx.root.c_str());
        budyk_linux_set_host_root((host + "/").c_str());
        assert(host == budyk_linux_host_root());
        std::unique_ptr<budyk_detail_c> det(new budyk_detail_c());
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_fs_linux_ex(&s, det.get()) == 0);
        assert(s.fs.present && s.fs.count == 1 && s.fs.unreadable == 0);
        assert(det->nmounts == 1);
        assert(std::strcmp(det->mounts[0].mount, "/budyk_fixture_point") == 0);
        assert(std::strcmp(det->mounts[0].device, "/dev/sda2") == 0);
        assert(det->mounts[0].total_bytes > 0);

        budyk_linux_set_host_root("");
        assert(std::strcmp(budyk_linux_host_root(), "") == 0);
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_fs_linux_ex(&s, det.get()) == 0);
        assert(det->nmounts == 1 && fx.root == det->mounts[0].mount);
        assert(std::strcmp(det->mounts[0].device, "/dev/sdz9") == 0);
        budyk_linux_set_host_root("/");
        assert(std::strcmp(budyk_linux_host_root(), "") == 0);
        budyk_linux_set_host_root(nullptr);
        budyk_linux_set_proc_root(nullptr);
    }

    // 7c. Entropy — /proc/sys/kernel/random/entropy_avail. On real
    //     hosts this is a non-negative integer; on stripped containers
    //     the file may be missing, in which case present=0 and
    //     available_bits=0.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        int rc = budyk_collect_entropy_linux(&s);
        assert(rc == 0);              /* never fails — soft-falls to present=0 */
        if (s.entropy.present) {
            (void)s.entropy.available_bits; /* any non-negative value is OK */
        } else {
            assert(s.entropy.available_bits == 0);
        }
    }

    // 7d. Self-metrics — getrusage on this very test process.
    //     peak_rss_bytes > 0 always (we've been using memory).
    //     CPU times are non-negative; rss_bytes may be 0 on stripped
    //     containers without /proc/self/statm.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        int rc = budyk_collect_self_linux(&s);
        assert(rc == 0);
        assert(s.self_.peak_rss_bytes > 0);
        assert(s.self_.cpu_user_seconds   >= 0.0);
        assert(s.self_.cpu_system_seconds >= 0.0);
    }

    // 7e. Thermal — /sys/class/thermal/thermal_zone*/temp.
    //     rc == 0 always (never fails — soft-falls to present=0).
    //     If sensors are present, sensor_count > 0 and max_celsius is
    //     a finite reading. CI runners typically have at least one
    //     thermal_zone (acpitz) but bare containers may have none.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        int rc = budyk_collect_thermal_linux(&s);
        assert(rc == 0);
        if (s.thermal.present) {
            assert(s.thermal.sensor_count > 0);
        } else {
            assert(s.thermal.sensor_count == 0);
            assert(s.thermal.max_celsius  == 0.0);
        }
    }

    // 8. Disk: same timestamp on two consecutive calls must not divide
    //    by zero — collector yields zero rates instead.
    if (has_diskstats) {
        budyk_disk_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.timestamp_nanos = 5'000'000'000ULL;
        assert(budyk_collect_disk_linux(&ctx, &s) == 0);  // baseline

        budyk_sample_c s2;
        std::memset(&s2, 0, sizeof(s2));
        s2.timestamp_nanos = 5'000'000'000ULL;            // same ns
        assert(budyk_collect_disk_linux(&ctx, &s2) == 0);
        assert(s2.disk.read_bytes_per_sec  == 0);
        assert(s2.disk.write_bytes_per_sec == 0);
    }

    // 8b. CPU against a fixture /proc/stat: the first read is the
    //     baseline, the second gives each part's share of the delta
    //     (nice in user, softirq in irq) and total = all but idle and
    //     iowait; cpuN lines count the cores.
    {
        Fixture fx;
        auto stat = [&](unsigned user, unsigned sys, unsigned idle, unsigned iowait,
                        unsigned irq, unsigned softirq, unsigned steal) {
            char buf[512];
            std::snprintf(buf, sizeof(buf),
                "cpu  %u 10 %u %u %u %u %u %u 0 0\n"
                "cpu0 1 0 1 1 0 0 0 0 0 0\ncpu1 1 0 1 1 0 0 0 0 0 0\n"
                "intr 12345\nctxt 1\n", user, sys, idle, iowait, irq, softirq, steal);
            fx.file("stat", buf);
        };
        budyk_linux_set_proc_root(fx.root.c_str());
        budyk_cpu_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        stat(1000, 500, 3000, 100, 20, 30, 0);
        assert(budyk_collect_cpu_linux(&ctx, &s) == 0);
        assert(s.cpu.count == 2 && s.cpu.total_percent == 0.0);
        // Deltas: user 100, sys 50, idle 300, iowait 40, irq 5 + softirq 5,
        // steal 0 (nice 0): 500 in all.
        stat(1100, 550, 3300, 140, 25, 35, 0);
        assert(budyk_collect_cpu_linux(&ctx, &s) == 0);
        assert(near(s.cpu.user_percent, 20.0) && near(s.cpu.system_percent, 10.0));
        assert(near(s.cpu.iowait_percent, 8.0) && near(s.cpu.irq_percent, 2.0));
        assert(near(s.cpu.steal_percent, 0.0) && near(s.cpu.idle_percent, 60.0));
        assert(near(s.cpu.total_percent, 32.0));
        budyk_linux_set_proc_root(nullptr);
    }

    // 8c. Per-entity detail against fixtures: each core from its cpuN
    //     line; each whole disk from /proc/diskstats (partitions and
    //     loop devices left out) with byte and operation rates and the
    //     busy share from io_ticks; each interface from /proc/net/dev.
    //     A device that appears gets a baseline, not a rate; one that
    //     disappears is gone from the list and from the previous
    //     counters. Without a detail struct nothing is filled.
    {
        Fixture fx;
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_linux_set_proc_root(fx.root.c_str());

        fx.file("stat", "cpu  20 0 20 160 0 0 0 0 0 0\n"
                        "cpu0 10 0 10 80 0 0 0 0 0 0\ncpu1 10 0 10 80 0 0 0 0 0 0\n");
        budyk_cpu_ctx_c cctx;
        std::memset(&cctx, 0, sizeof(cctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_cpu_linux_ex(&cctx, &s, d.get()) == 0);
        assert(d->ncores == 2 && d->cores[0].total_percent == 0.0);   // baseline
        // cpu0: 90 user; cpu1: 60 idle, 30 iowait, 10 system.
        fx.file("stat", "cpu  110 0 30 220 30 0 0 0 0 0\n"
                        "cpu0 100 0 10 80 0 0 0 0 0 0\ncpu1 10 0 20 140 30 0 0 0 0 0\n");
        assert(budyk_collect_cpu_linux_ex(&cctx, &s, d.get()) == 0);
        assert(d->ncores == 2);
        assert(near(d->cores[0].user_percent, 100.0) && near(d->cores[0].total_percent, 100.0));
        assert(near(d->cores[1].idle_percent, 60.0) && near(d->cores[1].iowait_percent, 30.0));
        assert(near(d->cores[1].total_percent, 10.0));            // not idle, not iowait
        assert(d->cores[0].id == 0 && d->cores[1].id == 1);
        // cpu1 offline: the second entry is cpu2, and says so (its place
        // in the list said 1).
        fx.file("stat", "cpu  110 0 30 220 30 0 0 0 0 0\n"
                        "cpu0 100 0 10 80 0 0 0 0 0 0\ncpu2 10 0 20 140 30 0 0 0 0 0\n");
        assert(budyk_collect_cpu_linux_ex(&cctx, &s, d.get()) == 0);
        assert(d->ncores == 2 && d->cores[1].id == 2);
        assert(cctx.baseline == 1);                               // cpu1 went, cpu2 came

        // CPU hotplug: an offline core's idle and iowait are counted by
        // another counter in the aggregate, which moves when it goes or
        // comes back (here idle +825, iowait -654 as cpu3 went). That
        // tick is a baseline; the next one, the same cores, is a reading.
        budyk_cpu_ctx_c hp;
        std::memset(&hp, 0, sizeof(hp));
        auto stat4 = [&](const char* agg, bool cpu3, const char* cpu3_line = "1 0 1 1 0 0 0 0 0 0") {
            std::string t = std::string("cpu  ") + agg + "\n"
                          "cpu0 1 0 1 1 0 0 0 0 0 0\ncpu1 1 0 1 1 0 0 0 0 0 0\n"
                          "cpu2 1 0 1 1 0 0 0 0 0 0\n";
            if (cpu3) t = t + "cpu3 " + cpu3_line + "\n";
            fx.file("stat", t);
        };
        stat4("1000 0 1000 10000 1000 0 0 0 0 0", true);
        assert(budyk_collect_cpu_linux_ex(&hp, &s, d.get()) == 0 && hp.baseline == 0);
        stat4("1100 0 1100 10200 1050 0 0 0 0 0", true);
        assert(budyk_collect_cpu_linux_ex(&hp, &s, d.get()) == 0 && hp.baseline == 0);
        assert(near(s.cpu.iowait_percent, 50.0 * 100.0 / 450.0));
        stat4("1200 0 1200 11225 396 0 0 0 0 0", false);         // cpu3 offline
        assert(budyk_collect_cpu_linux_ex(&hp, &s, d.get()) == 0 && hp.baseline == 1);
        stat4("1300 0 1300 11425 446 0 0 0 0 0", false);
        assert(budyk_collect_cpu_linux_ex(&hp, &s, d.get()) == 0 && hp.baseline == 0);
        assert(near(s.cpu.iowait_percent, 50.0 * 100.0 / 450.0));
        // Back, its counters moved while it was away: anew, not a delta
        // against what it read before it went.
        stat4("1400 0 1400 10600 1100 0 0 0 0 0", true, "5 0 5 5 0 0 0 0 0 0");
        assert(budyk_collect_cpu_linux_ex(&hp, &s, d.get()) == 0 && hp.baseline == 1);
        assert(d->cores[3].id == 3 && d->cores[3].total_percent == 0.0);
        stat4("1500 0 1500 10800 1150 0 0 0 0 0", true, "6 0 6 6 0 0 0 0 0 0");
        assert(budyk_collect_cpu_linux_ex(&hp, &s, d.get()) == 0 && hp.baseline == 0);
        assert(near(d->cores[3].total_percent, 100.0 * 2.0 / 3.0));
        // Gone and back between two reads: the same cores, idle went back.
        stat4("1600 0 1600 10700 1200 0 0 0 0 0", true, "7 0 7 7 0 0 0 0 0 0");
        assert(budyk_collect_cpu_linux_ex(&hp, &s, d.get()) == 0 && hp.baseline == 1);

        auto diskstats = [&](unsigned rs, unsigned ws, unsigned r, unsigned w, unsigned ticks,
                             bool with_sdb) {
            char buf[1024];
            int n = std::snprintf(buf, sizeof(buf),
                "   8       0 sda %u 0 %u 0 %u 0 %u 0 0 %u 0\n"
                "   8       1 sda1 %u 0 %u 0 %u 0 %u 0 0 %u 0\n"
                "   7       0 loop0 5 0 5 0 5 0 5 0 0 5 0\n", r, rs, w, ws, ticks, r, rs, w, ws, ticks);
            if (with_sdb) {
                std::snprintf(buf + n, sizeof(buf) - size_t(n), "   8      16 sdb 1 0 8 0 1 0 8 0 0 1 0\n");
            }
            fx.file("diskstats", buf);
        };
        budyk_disk_ctx_c dctx;
        std::memset(&dctx, 0, sizeof(dctx));
        s.timestamp_nanos = 10'000'000'000ULL;
        diskstats(1000, 2000, 10, 20, 100, false);
        assert(budyk_collect_disk_linux_ex(&dctx, &s, d.get()) == 0);
        assert(d->ndisks == 1 && std::strcmp(d->disks[0].name, "sda") == 0);
        s.timestamp_nanos = 12'000'000'000ULL;                         // 2 s later
        diskstats(3000, 2000, 30, 20, 1100, true);
        assert(budyk_collect_disk_linux_ex(&dctx, &s, d.get()) == 0);
        assert(d->ndisks == 2);
        assert(d->disks[0].read_bytes_per_sec == 2000 * 512 / 2);      // 1000 sectors/s
        assert(d->disks[0].write_bytes_per_sec == 0);
        assert(near(d->disks[0].reads_per_sec, 10.0));
        assert(near(d->disks[0].busy_percent, 50.0));                  // 1000 ms of 2000
        assert(std::strcmp(d->disks[1].name, "sdb") == 0 && d->disks[1].read_bytes_per_sec == 0);
        // The totals are each disk's own delta summed: a disk that
        // appears is a baseline there too. (The delta of the summed
        // counters added all of sdb's 8 sectors at once.)
        assert(s.disk.read_bytes_per_sec == 2000 * 512 / 2);
        s.timestamp_nanos = 13'000'000'000ULL;
        diskstats(4000, 2000, 30, 20, 1100, false);                     // sdb gone, sda reads on
        assert(budyk_collect_disk_linux_ex(&dctx, &s, d.get()) == 0);
        assert(d->ndisks == 1 && d->ndisk_prev == 1);
        assert(s.disk.read_bytes_per_sec == 1000 * 512);               // sda's, not 0

        // The partitions of a disk whose name ends in a digit are
        // <disk>p<N> (zd0p1, a Proxmox VM's zvol partition; rbd0p1;
        // pmem0p1), and a zvol, bcache or drbd device is counted again on
        // the disks under it: each was a disk of its own in the totals.
        // Where sysfs has the device, its `partition` file decides.
        fx.file("sys/class/block/odd7/partition", "1\n");
        fx.file("sys/class/block/sdc/size", "1\n");
        auto many = [&](unsigned sectors) {
            std::string b;
            for (const char* n : {"sda", "zd0", "zd0p1", "rbd0", "rbd0p1", "pmem0", "pmem0p1",
                                  "nvme0n1", "nvme0n1p2", "bcache0", "drbd1", "odd7", "sdc"}) {
                char line[160];
                std::snprintf(line, sizeof(line), "   1 0 %s 0 0 %u 0 0 0 0 0 0 0 0\n", n, sectors);
                b += line;
            }
            fx.file("diskstats", b);
        };
        budyk_disk_ctx_c mctx;
        std::memset(&mctx, 0, sizeof(mctx));
        s.timestamp_nanos = 30'000'000'000ULL;
        many(0);
        assert(budyk_collect_disk_linux_ex(&mctx, &s, d.get()) == 0);
        s.timestamp_nanos = 31'000'000'000ULL;
        many(2048);                                // 1 MiB read on each, in 1 s
        assert(budyk_collect_disk_linux_ex(&mctx, &s, d.get()) == 0);
        std::string names;
        for (uint32_t i = 0; i < d->ndisks; ++i) names += std::string(d->disks[i].name) + " ";
        if (names != "sda rbd0 pmem0 nvme0n1 sdc ") {
            std::fprintf(stderr, "disks: %s\n", names.c_str());
            assert(false);
        }
        assert(s.disk.device_count == 5);
        assert(s.disk.read_bytes_per_sec == 5ULL << 20);

        auto netdev = [&](unsigned rx, unsigned tx, unsigned rxerr) {
            char buf[1024];
            std::snprintf(buf, sizeof(buf),
                "Inter-|   Receive  |  Transmit\n face |bytes packets errs drop fifo frame compressed multicast|bytes packets errs drop fifo colls carrier compressed\n"
                "    lo: 999 9 0 0 0 0 0 0 999 9 0 0 0 0 0 0\n"
                "  eth0: %u 10 %u 1 0 0 0 0 %u 20 0 0 0 0 0 0\n", rx, rxerr, tx);
            fx.file("net/dev", buf);
        };
        budyk_net_ctx_c nctx;
        std::memset(&nctx, 0, sizeof(nctx));
        s.timestamp_nanos = 20'000'000'000ULL;
        netdev(1000, 500, 0);
        assert(budyk_collect_network_linux_ex(&nctx, &s, d.get()) == 0);
        assert(d->nifaces == 1 && std::strcmp(d->ifaces[0].name, "eth0") == 0);
        s.timestamp_nanos = 21'000'000'000ULL;
        netdev(5000, 700, 3);
        assert(budyk_collect_network_linux_ex(&nctx, &s, d.get()) == 0);
        assert(d->ifaces[0].rx_bytes_per_sec == 4000 && d->ifaces[0].tx_bytes_per_sec == 200);
        assert(near(d->ifaces[0].rx_errors_per_sec, 3.0));
        s.timestamp_nanos = 22'000'000'000ULL;
        netdev(100, 900, 3);                    // the interface was reset: rx went back
        assert(budyk_collect_network_linux_ex(&nctx, &s, d.get()) == 0);
        assert(d->ifaces[0].rx_bytes_per_sec == 0 && d->ifaces[0].tx_bytes_per_sec == 200);
        assert(s.net.rx_bytes_per_sec == 0 && s.net.tx_bytes_per_sec == 200);

        // An interface that comes with 40 GB on its counters (a jail's
        // vnet back on the host, a moved netns) is a baseline in the
        // total too; one that goes (a container's veth) takes nothing
        // with it. The delta of the summed counters read 40 GB/s for the
        // first and 0 B/s for the second while eth0 moved 1 MB/s.
        auto netdev2 = [&](unsigned long long eth0_rx, const char* extra) {
            char buf[1024];
            std::snprintf(buf, sizeof(buf),
                "Inter-|   Receive  |  Transmit\n face |bytes packets errs drop fifo frame compressed multicast|bytes packets errs drop fifo colls carrier compressed\n"
                "  eth0: %llu 10 0 0 0 0 0 0 900 20 0 0 0 0 0 0\n%s", eth0_rx, extra);
            fx.file("net/dev", buf);
        };
        const char* veth = "veth9: 40000000000 1 0 0 0 0 0 0 40000000000 1 0 0 0 0 0 0\n";
        s.timestamp_nanos = 23'000'000'000ULL;
        netdev2(1'000'100, veth);               // veth9 appears; eth0 +1 MB
        assert(budyk_collect_network_linux(&nctx, &s) == 0);
        assert(s.net.rx_bytes_per_sec == 1'000'000 && s.net.tx_bytes_per_sec == 0);
        s.timestamp_nanos = 24'000'000'000ULL;
        netdev2(2'000'100, "");                 // veth9 gone; eth0 +1 MB
        assert(budyk_collect_network_linux(&nctx, &s) == 0);
        assert(s.net.rx_bytes_per_sec == 1'000'000);

        budyk_cpu_ctx_c c2;
        std::memset(&c2, 0, sizeof(c2));
        assert(budyk_collect_cpu_linux_ex(&c2, &s, nullptr) == 0);     // no detail: fine
        budyk_linux_set_proc_root(nullptr);
    }

    // 8c2. The totals of a busy host over an L1 interval of 5 minutes:
    //      60 GB written and 30 GB received are 200 MB/s and 100 MB/s
    //      (delta x 1e9 in 64 bits overflowed above 18.4 GB), and the
    //      per-device rates agree.
    {
        Fixture fx;
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_linux_set_proc_root(fx.root.c_str());
        auto files = [&](unsigned long long wsect, unsigned long long rx) {
            char buf[512];
            std::snprintf(buf, sizeof(buf), "   8       0 sda 1 0 8 0 1 0 %llu 0 0 1 0\n", wsect);
            fx.file("diskstats", buf);
            std::snprintf(buf, sizeof(buf),
                "Inter-|   Receive  |  Transmit\n face |bytes packets errs drop fifo frame compressed multicast|bytes packets errs drop fifo colls carrier compressed\n"
                "  eth0: %llu 10 0 0 0 0 0 0 1000 20 0 0 0 0 0 0\n", rx);
            fx.file("net/dev", buf);
        };
        budyk_disk_ctx_c dctx;
        budyk_net_ctx_c nctx;
        std::memset(&dctx, 0, sizeof(dctx));
        std::memset(&nctx, 0, sizeof(nctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.timestamp_nanos = 1'000'000'000ULL;
        files(0, 0);
        assert(budyk_collect_disk_linux_ex(&dctx, &s, d.get()) == 0);
        assert(budyk_collect_network_linux_ex(&nctx, &s, d.get()) == 0);
        s.timestamp_nanos = 301'000'000'000ULL;                        // 300 s later
        files(60000000000ULL / 512, 30000000000ULL);
        assert(budyk_collect_disk_linux_ex(&dctx, &s, d.get()) == 0);
        assert(budyk_collect_network_linux_ex(&nctx, &s, d.get()) == 0);
        assert(s.disk.write_bytes_per_sec == 200000000ULL);
        assert(d->disks[0].write_bytes_per_sec == 200000000ULL);
        assert(s.net.rx_bytes_per_sec == 100000000ULL && s.net.tx_bytes_per_sec == 0);
        assert(d->ifaces[0].rx_bytes_per_sec == 100000000ULL);
        budyk_linux_set_proc_root(nullptr);
    }

    // 8c3. A storage server and a container host: 300 disks and 1000
    //      interfaces. The totals sum every one (they followed 256: the
    //      rest moved nothing), the lists hold 256 of each (64 before),
    //      and a device that joins in the middle of the list is a
    //      baseline while those after it are still found.
    {
        Fixture fx;
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_linux_set_proc_root(fx.root.c_str());
        auto files = [&](unsigned long long step, bool joined) {
            std::string ds, nd =
                "Inter-|   Receive  |  Transmit\n face |bytes packets errs drop fifo frame compressed multicast|bytes packets errs drop fifo colls carrier compressed\n";
            char buf[256];
            for (unsigned i = 0; i < 300; ++i) {
                std::snprintf(buf, sizeof(buf), " 259 %u nvme%un1 1 0 %llu 0 1 0 %llu 0 0 1 0\n",
                              i, i, 2 * step, 4 * step);
                ds += buf;
            }
            for (unsigned i = 0; i < 1000; ++i) {
                if (joined && i == 500) {
                    nd += "  vethnew: 90000000000 1 0 0 0 0 0 0 90000000000 1 0 0 0 0 0 0\n";
                }
                std::snprintf(buf, sizeof(buf), "  veth%u: %llu 1 0 0 0 0 0 0 %llu 1 0 0 0 0 0 0\n",
                              i, 1000 * step, 10 * step);
                nd += buf;
            }
            fx.file("diskstats", ds);
            fx.file("net/dev", nd);
        };
        budyk_disk_ctx_c dctx;
        budyk_net_ctx_c nctx;
        std::memset(&dctx, 0, sizeof(dctx));
        std::memset(&nctx, 0, sizeof(nctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        for (unsigned long long t = 1; t <= 3; ++t) {
            s.timestamp_nanos = t * 1'000'000'000ULL;
            files(t, t == 3);                     // vethnew joins on the third read
            assert(budyk_collect_disk_linux_ex(&dctx, &s, d.get()) == 0);
            assert(budyk_collect_network_linux_ex(&nctx, &s, d.get()) == 0);
        }
        assert(s.disk.device_count == 300 && dctx.ndev == 300);
        assert(s.disk.read_bytes_per_sec == 300ULL * 2 * 512);         // every disk, a second
        assert(s.disk.write_bytes_per_sec == 300ULL * 4 * 512);
        assert(s.net.interface_count == 1001 && nctx.ndev == 1001);
        assert(s.net.rx_bytes_per_sec == 1000ULL * 1000);              // vethnew: a baseline
        assert(s.net.tx_bytes_per_sec == 1000ULL * 10);
        assert(d->ndisks == BUDYK_MAX_ENTITIES && d->ndisks == 256);
        assert(d->nifaces == 256);
        assert(d->disks[255].read_bytes_per_sec == 2 * 512);
        budyk_linux_set_proc_root(nullptr);
    }

    // 8c5. The network totals are the devices' traffic: a container's
    //      packet goes through its veth, docker0 and eth0, and each
    //      counted it. Only an interface with /sys/class/net/<if>/device
    //      counts, and not one enslaved to another device, whose
    //      counters have its traffic (Azure's VF enP7s1 under eth0); a
    //      bond's ports eth1 and eth2 do count. With no device (budyk in
    //      a container: its eth0 is a veth), every one does. The list
    //      has them all.
    {
        Fixture fx;
        budyk_linux_set_proc_root(fx.root.c_str());
        const std::string net = fx.root + "/sys/class/net/";
        for (const char* dev : {"eth0", "enP7s1", "eth1", "eth2"}) {
            fx.file(std::string("sys/class/net/") + dev + "/device/vendor", "0x8086\n");
        }
        assert(::symlink("../eth0", (net + "enP7s1/master").c_str()) == 0);
        assert(::symlink("../../../virtual/net/bond0", (net + "eth1/master").c_str()) == 0);
        assert(::symlink("../bond0", (net + "eth2/master").c_str()) == 0);
        const char* const names[] = {"eth0", "enP7s1", "eth1", "eth2", "bond0",
                                     "docker0", "veth1a2b", "br0"};
        auto netdev = [&](unsigned long long n) {
            std::string nd =
                "Inter-|   Receive  |  Transmit\n face |bytes packets errs drop fifo frame compressed multicast|bytes packets errs drop fifo colls carrier compressed\n";
            char buf[160];
            for (const char* name : names) {
                std::snprintf(buf, sizeof(buf), "  %s: %llu 1 0 0 0 0 0 0 %llu 1 0 0 0 0 0 0\n",
                              name, 1000 * n, 100 * n);
                nd += buf;
            }
            fx.file("net/dev", nd);
        };
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_net_ctx_c nctx;
        std::memset(&nctx, 0, sizeof(nctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        for (unsigned long long t = 1; t <= 2; ++t) {
            s.timestamp_nanos = t * 1'000'000'000ULL;
            netdev(t);
            assert(budyk_collect_network_linux_ex(&nctx, &s, d.get()) == 0);
        }
        // eth0, eth1 and eth2
        assert(s.net.rx_bytes_per_sec == 3 * 1000 && s.net.tx_bytes_per_sec == 3 * 100);
        assert(s.net.interface_count == 8 && d->nifaces == 8);
        assert(std::strcmp(d->ifaces[5].name, "docker0") == 0);
        assert(d->ifaces[5].rx_bytes_per_sec == 1000);                           // listed
        const std::string rm = "rm -rf " + net + "*/device";
        assert(std::system(rm.c_str()) == 0);
        s.timestamp_nanos = 3'000'000'000ULL;
        netdev(3);
        assert(budyk_collect_network_linux_ex(&nctx, &s, d.get()) == 0);
        assert(s.net.rx_bytes_per_sec == 8 * 1000 && s.net.tx_bytes_per_sec == 8 * 100);
        budyk_linux_set_proc_root(nullptr);
    }

    // 8c4. budyk_counted_add() finds each device where the last one was
    //      found: in the same order, a device is the first one it looks
    //      at; after one that joined or left, the next is found again.
    {
        budyk_counted_c prev[3] = {{"a", 1, 1}, {"b", 1, 1}, {"c", 1, 1}};
        budyk_counted_c next[4];
        uint32_t nnext = 0, pos = 0;
        uint64_t ma = 0, mb = 0;
        budyk_counted_add(prev, 3, &pos, next, &nnext, "a", 2, 2, 0, &ma, &mb);
        assert(pos == 1 && ma == 1);
        budyk_counted_add(prev, 3, &pos, next, &nnext, "x", 9, 9, 0, &ma, &mb);   // joined
        assert(pos == 1 && ma == 1 && nnext == 2);
        budyk_counted_add(prev, 3, &pos, next, &nnext, "c", 5, 5, 0, &ma, &mb);   // b left
        assert(pos == 3 && ma == 5 && mb == 5);
        budyk_counted_add(prev, 3, &pos, next, &nnext, "b", 3, 3, 0, &ma, &mb);   // round the list
        assert(pos == 2 && ma == 7 && nnext == 4);
        assert(std::strcmp(next[1].name, "x") == 0 && next[1].a == 9);
    }

    // 8c5. A 32-bit kernel's device counters wrap at 2^32: one that went
    //      from the upper half of 32 bits to the lower moved the way
    //      round (it read 0, a whole interval lost). Anything else that
    //      went back was made again and moved nothing, and with no
    //      modulus (a 64-bit kernel) nothing that went back is a wrap: a
    //      re-created device read as one gave a spike of up to 4 GiB.
    {
        const uint64_t w = 1ULL << 32;
        uint64_t m = 0;
        assert(budyk_counter_moved(10, 4, w, &m) == 1 && m == 6);
        assert(budyk_counter_moved(0x100, 0xFFFFFF00ULL, w, &m) == 1 && m == 0x200);
        assert(budyk_counter_moved(0x100, 0xFFFFFF00ULL, 0, &m) == 0);      // 64-bit: made again
        assert(budyk_counter_moved(5, 1000, w, &m) == 0);                     // lower half: made again
        assert(budyk_counter_moved(5, w + 7, w, &m) == 0);                    // not a 32-bit value
        assert(budyk_counter_moved(w / 2 + 1, w - 1, w, &m) == 0);           // to the upper half
        assert(budyk_rate_mod(0x100, nullptr, 1000000000, w) == 0.0);
        const uint64_t prev = 0xFFFFFF00ULL;
        assert(budyk_rate_mod(0x100, &prev, 2000000000, w) == 256.0);         // 0x200 in 2 s
        assert(budyk_rate(0x100, &prev, 2000000000) == 0.0);
        assert(budyk_rate_u64_mod(0x100, &prev, 2000000000, w) == 256);
        budyk_counted_c before[1] = {{"eth0", 0xFFFFFF00ULL, 10}};
        budyk_counted_c next[1];
        uint32_t nnext = 0, pos = 0;
        uint64_t ma = 0, mb = 0;
        budyk_counted_add(before, 1, &pos, next, &nnext, "eth0", 0x100, 4, w, &ma, &mb);
        assert(ma == 0x200 && mb == 0);                    // b went back from the lower half
        // From uname(2): a 64-bit kernel's machine (x86_64, aarch64, CI's
        // and the release's) has no wrap; a 32-bit one's (i686, armv7l)
        // wraps at 2^32.
        budyk_linux_set_kernel_32bit(-1);
        struct utsname u;
        assert(::uname(&u) == 0);
        const bool k64 = std::strstr(u.machine, "64") != nullptr || std::strcmp(u.machine, "s390x") == 0;
        assert(budyk_linux_counter_wrap() == (k64 ? 0 : (1ULL << 32)));
    }

    // 8c6. The collectors on a 32-bit kernel: /proc/net/dev's bytes and
    //      packets and diskstats' sectors and I/Os count a wrap; a 64-bit
    //      kernel's read the same counters as a device made again.
    for (const int k32 : {1, 0}) {
        Fixture fx;
        budyk_linux_set_proc_root(fx.root.c_str());
        budyk_linux_set_kernel_32bit(k32);
        auto put = [&](unsigned long long rx, unsigned long long sectors) {
            char buf[512];
            std::snprintf(buf, sizeof(buf),
                "Inter-|   Receive  |  Transmit\n face |bytes packets errs drop fifo frame compressed multicast|bytes packets errs drop fifo colls carrier compressed\n"
                "  eth0: %llu %llu 0 0 0 0 0 0 7 1 0 0 0 0 0 0\n", rx, rx);
            fx.file("net/dev", buf);
            std::snprintf(buf, sizeof(buf), "   8       0 sda %llu 0 %llu 0 7 0 7 0 0 0 0\n",
                          sectors, sectors);
            fx.file("diskstats", buf);
        };
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_net_ctx_c nctx;
        std::memset(&nctx, 0, sizeof(nctx));
        budyk_disk_ctx_c dctx;
        std::memset(&dctx, 0, sizeof(dctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.timestamp_nanos = 1'000'000'000ULL;
        put(0xFFFFFF00ULL, 0xFFFFFF00ULL);
        assert(budyk_collect_network_linux_ex(&nctx, &s, d.get()) == 0);
        assert(budyk_collect_disk_linux_ex(&dctx, &s, d.get()) == 0);
        s.timestamp_nanos = 2'000'000'000ULL;
        put(0x100, 0x100);                                   // round 2^32: 0x200 in 1 s
        assert(budyk_collect_network_linux_ex(&nctx, &s, d.get()) == 0);
        assert(budyk_collect_disk_linux_ex(&dctx, &s, d.get()) == 0);
        const uint64_t want = k32 ? 0x200 : 0;
        assert(s.net.rx_bytes_per_sec == want);
        assert(d->nifaces == 1 && d->ifaces[0].rx_bytes_per_sec == want);
        assert(d->ifaces[0].rx_packets_per_sec == static_cast<double>(want));
        assert(s.disk.read_bytes_per_sec == want * 512);
        assert(d->ndisks == 1 && d->disks[0].read_bytes_per_sec == want * 512);
        assert(d->disks[0].reads_per_sec == static_cast<double>(want));
        budyk_linux_set_kernel_32bit(-1);
        budyk_linux_set_proc_root(nullptr);
    }

    // 8d. Filesystems with detail on this host: one entry per counted
    //     filesystem, with sizes that add up.
    {
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_fs_linux_ex(&s, d.get()) == 0);
        assert(d->nmounts == s.fs.count && d->nmounts >= 1);
        for (uint32_t i = 0; i < d->nmounts; ++i) {
            const budyk_mount_c& m = d->mounts[i];
            assert(m.mount[0] == '/' && m.type[0] != '\0');
            assert(m.used_bytes <= m.total_bytes && m.used_percent <= s.fs.max_used_percent + 1e-9);
        }
    }

    // 9. CPU: the parts add up to 100 on the second call, and
    //    total_percent agrees with them.
    {
        budyk_cpu_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_cpu_linux(&ctx, &s) == 0);
        volatile double spin = 0.0;
        for (int i = 0; i < 20000000; ++i) spin = spin + 1.0;
        ::usleep(20000);
        assert(budyk_collect_cpu_linux(&ctx, &s) == 0);
        const double sum = s.cpu.user_percent + s.cpu.system_percent + s.cpu.iowait_percent +
                           s.cpu.irq_percent + s.cpu.steal_percent + s.cpu.idle_percent;
        assert(sum > 99.0 && sum < 101.0);
        // total_percent is everything but idle and iowait.
        assert(near(s.cpu.total_percent, 100.0 - s.cpu.idle_percent - s.cpu.iowait_percent));
    }

    // 10. Memory against a fixture meminfo: no MemAvailable (kernels
    //     before 3.14) is free(1)'s sum, MemFree + Buffers + Cached +
    //     SReclaimable, and swap is read with it (both groups were left
    //     out for the daemon's life); a ZFS ARC above its minimum is
    //     reclaimable, so counted available (a root-on-ZFS host read 40
    //     points low); never above the total.
    {
        Fixture fx;
        fx.file("meminfo", "MemTotal:       8000000 kB\nMemFree:        1000000 kB\n"
                           "Buffers:         200000 kB\nCached:         2000000 kB\n"
                           "SReclaimable:    300000 kB\nSwapTotal:      1000000 kB\n"
                           "SwapFree:        750000 kB\n");
        budyk_linux_set_proc_root(fx.root.c_str());
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_memory_linux(&s) == 0);
        assert(s.mem.total == 8000000ULL * 1024 && s.mem.available == 3500000ULL * 1024);
        assert(near(s.mem.available_percent, 43.75));
        assert(s.swap.total == 1000000ULL * 1024 && s.swap.used == 250000ULL * 1024);
        fx.file("meminfo", "MemTotal:       8000000 kB\nMemFree:        1000000 kB\n"
                           "MemAvailable:   3000000 kB\n");
        fx.file("spl/kstat/zfs/arcstats",
                "12 1 0x01 123 5904 8 9\nname type data\nhits 4 100\n"
                "size 4 2147483648\nc_min 4 1073741824\nc_max 4 4294967296\n");
        assert(budyk_collect_memory_linux(&s) == 0);
        assert(s.mem.available == 3000000ULL * 1024 + 1073741824ULL);   // + (size - c_min)
        fx.file("spl/kstat/zfs/arcstats", "name type data\nsize 4 9000000000000\nc_min 4 0\n");
        assert(budyk_collect_memory_linux(&s) == 0);
        assert(s.mem.available == s.mem.total);
        fx.file("meminfo", "MemTotal:       8000000 kB\nBuffers:         200000 kB\n");
        assert(budyk_collect_memory_linux(&s) == -ENODATA);    // neither key
    }

    // 11. Thermal against a fixture /sys: the ACPI zones and the hwmon
    //     chips' temp*_input (k10temp, nvme, drivetemp: most servers have
    //     these only, and read "no sensor"); the hottest of all, every
    //     reading a sensor; a file that is not a reading skipped.
    {
        Fixture fx;
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_thermal_linux(&s) == 0);
        assert(!s.thermal.present && s.thermal.sensor_count == 0);
        fx.file("sys/class/thermal/thermal_zone0/temp", "45000\n");
        fx.file("sys/class/hwmon/hwmon0/name", "k10temp\n");
        fx.file("sys/class/hwmon/hwmon0/temp1_input", "61250\n");
        fx.file("sys/class/hwmon/hwmon0/temp1_label", "Tctl\n");
        fx.file("sys/class/hwmon/hwmon0/in0_input", "1200\n");
        fx.file("sys/class/hwmon/hwmon1/temp1_input", "50000\n");
        fx.file("sys/class/hwmon/hwmon1/temp2_input", "\n");
        assert(budyk_collect_thermal_linux(&s) == 0);
        assert(s.thermal.present && s.thermal.sensor_count == 3);
        assert(near(s.thermal.max_celsius, 61.25));
    }

    // 12. Filesystems against a fixture mountinfo: a filesystem another is
    //     mounted on at the same point (that one's parent is it) is
    //     hidden, and only the top one is listed (the hidden line took the
    //     top's numbers under its own name and type); a device name's
    //     \040 is a space; a mount point budyk cannot reach is counted as
    //     unreadable, not listed, and does not fail the group.
    {
        Fixture fx;
        const std::string over = fx.root + "/over";
        const std::string locked = fx.root + "/locked";
        assert(::mkdir(over.c_str(), 0700) == 0);
        assert(::mkdir(locked.c_str(), 0700) == 0);
        assert(::mkdir((locked + "/mnt").c_str(), 0700) == 0);
        const bool can_lock = ::getuid() != 0;
        if (can_lock) assert(::chmod(locked.c_str(), 0000) == 0);
        const std::string info =
            "30 25 0:30 / " + over + " rw - hidden_fs /dev/under rw\n"
            "31 30 0:31 / " + over + " rw - topfs /dev/my\\040disk rw\n"
            "32 25 0:32 / " + locked + "/mnt rw - ext4 /dev/sdz1 rw\n";
        fx.file("self/mountinfo", info);
        budyk_linux_set_proc_root(fx.root.c_str());
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_fs_linux_ex(&s, d.get()) == 0);
        assert(s.fs.present && s.fs.count == 1 && d->nmounts == 1);
        assert(std::string(d->mounts[0].type) == "topfs");
        assert(std::string(d->mounts[0].device) == "/dev/my disk");
        assert(std::string(d->mounts[0].mount) == over);
        assert(s.fs.unreadable == (can_lock ? 1u : 0u));
        if (can_lock) ::chmod(locked.c_str(), 0700);
    }

    // 12b. Hidden by the mount tree, not by the order of the lines: after
    //      `mount --move` an older mount (77) moved onto a newer one (78)
    //      is listed first, and the order said the moved one, on top, was
    //      hidden: the point's numbers went out under the lower one's
    //      type and device. A mount under a hidden one (81 under 80) is
    //      reached through the top one too, and left out.
    {
        // The fixture's points are all one filesystem, and a later one
        // counts as a bind mount of the first: one case a read, the type
        // of the first listed tells which line was taken.
        auto first_type = [](const std::string& lines) {
            Fixture fx;
            const std::string p = fx.root + "/p";
            assert(::mkdir(p.c_str(), 0700) == 0);
            assert(::mkdir((p + "/sub").c_str(), 0700) == 0);
            std::string info = lines;
            for (size_t at; (at = info.find("@")) != std::string::npos;) info.replace(at, 1, p);
            fx.file("self/mountinfo", info);
            budyk_linux_set_proc_root(fx.root.c_str());
            std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
            budyk_sample_c s;
            std::memset(&s, 0, sizeof(s));
            assert(budyk_collect_fs_linux_ex(&s, d.get()) == 0);
            budyk_linux_set_proc_root(nullptr);
            return d->nmounts > 0 ? std::string(d->mounts[0].type) : std::string();
        };
        assert(first_type("77 78 0:77 / @ rw - movedfs /dev/olderA rw\n"
                          "78 25 0:78 / @ rw - lowerfs /dev/newerB rw\n") == "movedfs");
        assert(first_type("80 25 0:80 / @ rw - coveredfs /dev/c rw\n"
                          "81 80 0:81 / @/sub rw - underfs /dev/u rw\n"
                          "82 80 0:82 / @ rw - coverfs /dev/t rw\n") == "coverfs");
    }

    // 13. NVMe native multipath: each path of a namespace (nvme0c0n1) is a
    //     hidden disk next to the head (nvme0n1), and both count every
    //     I/O: the totals read twice what moved. A hidden disk is left
    //     out (/sys/class/block/<n>/hidden), a name of the paths' form
    //     too where sysfs does not say.
    {
        Fixture fx;
        budyk_linux_set_proc_root(fx.root.c_str());
        fx.file("sys/class/block/nvme0n1/hidden", "0\n");
        fx.file("sys/class/block/nvme0c0n1/hidden", "1\n");
        fx.file("sys/class/block/sda/size", "100\n");
        auto stats = [&](unsigned long long n) {
            std::string ds;
            char buf[160];
            for (const char* name : {"nvme0n1", "nvme0c0n1", "sda", "nvme1c2n3"}) {
                std::snprintf(buf, sizeof(buf), " 259 0 %s 1 0 %llu 0 1 0 %llu 0 0 0 0\n",
                              name, 2 * n, 4 * n);
                ds += buf;
            }
            fx.file("diskstats", ds);
        };
        budyk_disk_ctx_c dctx;
        std::memset(&dctx, 0, sizeof(dctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        for (unsigned long long t = 1; t <= 2; ++t) {
            s.timestamp_nanos = t * 1'000'000'000ULL;
            stats(t);
            assert(budyk_collect_disk_linux(&dctx, &s) == 0);
        }
        assert(s.disk.device_count == 2);                          // nvme0n1, sda
        assert(s.disk.read_bytes_per_sec == 2 * 2 * 512 && s.disk.write_bytes_per_sec == 2 * 4 * 512);
        budyk_linux_set_proc_root(nullptr);
    }

    // 14. Thermal: an unwired Super I/O input (+127 or -128 °C for ever)
    //     and a sensor that says it is faulty are no readings (a host read
    //     127 °C for its life); drivetemp is not read (its read is a
    //     command to the drive: no spin-down, and a hung disk held the
    //     tick); the thermal core's twin of a zone is not counted again.
    {
        Fixture fx;
        fx.file("sys/class/thermal/thermal_zone0/temp", "40000\n");
        fx.file("sys/class/hwmon/hwmon0/name", "nct6798\n");
        fx.file("sys/class/hwmon/hwmon0/temp1_input", "45000\n");
        fx.file("sys/class/hwmon/hwmon0/temp3_input", "127000\n");
        fx.file("sys/class/hwmon/hwmon0/temp4_input", "-128000\n");
        fx.file("sys/class/hwmon/hwmon0/temp5_input", "99000\n");
        fx.file("sys/class/hwmon/hwmon0/temp5_fault", "1\n");
        fx.file("sys/class/hwmon/hwmon1/name", "drivetemp\n");
        fx.file("sys/class/hwmon/hwmon1/temp1_input", "80000\n");
        fx.file("sys/class/hwmon/hwmon2/name", "acpitz\n");
        fx.file("sys/class/hwmon/hwmon2/temp1_input", "40000\n");
        assert(::symlink("../../thermal/thermal_zone0",
                         (fx.root + "/sys/class/hwmon/hwmon2/device").c_str()) == 0);
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_thermal_linux(&s) == 0);
        assert(s.thermal.present && s.thermal.sensor_count == 2);  // the zone, temp1
        assert(near(s.thermal.max_celsius, 45.0));
    }

    // 15. iowait that went back (the kernel moves a woken task's wait to
    //     idle) is taken off idle: each part was clamped alone, and idle
    //     read 175 % (the parts 180 %), a core's total 0.
    {
        const uint64_t prev[6] = {100, 100, 500, 0, 0, 1000};
        const uint64_t now[6]  = {103, 102, 420, 0, 0, 1175};    // 100 ticks in all
        uint64_t d[6];
        budyk_cpu_part_deltas(now, prev, d);
        assert(d[0] == 3 && d[1] == 2 && d[2] == 0 && d[5] == 95);
        const uint64_t more[6] = {100, 100, 300, 0, 0, 1050};     // more back than idle moved
        budyk_cpu_part_deltas(more, prev, d);
        assert(d[2] == 0 && d[5] == 0);
    }

    // 16. A port of a switch chip (DSA: lan1 on a router board) is a
    //     device whose link is its conduit (iflink, eth0's ifindex): the
    //     traffic crosses both and was counted twice.
    {
        Fixture fx;
        budyk_linux_set_proc_root(fx.root.c_str());
        for (const char* dev : {"eth0", "lan1"}) {
            fx.file(std::string("sys/class/net/") + dev + "/device/vendor", "0x8086\n");
        }
        fx.file("sys/class/net/eth0/ifindex", "2\n");
        fx.file("sys/class/net/eth0/iflink", "2\n");
        fx.file("sys/class/net/lan1/ifindex", "5\n");
        fx.file("sys/class/net/lan1/iflink", "2\n");
        auto netdev = [&](unsigned long long n) {
            std::string nd = "Inter-|\n face |\n";
            char buf[160];
            for (const char* name : {"eth0", "lan1"}) {
                std::snprintf(buf, sizeof(buf), "  %s: %llu 1 0 0 0 0 0 0 %llu 1 0 0 0 0 0 0\n",
                              name, 1000 * n, 100 * n);
                nd += buf;
            }
            fx.file("net/dev", nd);
        };
        budyk_net_ctx_c nctx;
        std::memset(&nctx, 0, sizeof(nctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        for (unsigned long long t = 1; t <= 2; ++t) {
            s.timestamp_nanos = t * 1'000'000'000ULL;
            netdev(t);
            assert(budyk_collect_network_linux(&nctx, &s) == 0);
        }
        assert(s.net.rx_bytes_per_sec == 1000 && s.net.tx_bytes_per_sec == 100);   // eth0's
        budyk_linux_set_proc_root(nullptr);
    }

    // 17. A filesystem automounted on an autofs mount is left out (each
    //     stat() and statvfs() of its point is a use: its idle timer
    //     never ran out), and so is virtiofs, whose statfs() waits on the
    //     host's virtiofsd as NFS's waits on its server.
    {
        Fixture fx;
        const std::string a = fx.root + "/auto", v = fx.root + "/share", e = fx.root + "/data";
        for (const std::string& dir : {a, v, e}) assert(::mkdir(dir.c_str(), 0700) == 0);
        fx.file("self/mountinfo",
                "40 25 0:40 / " + a + " rw - autofs systemd-1 rw,fd=50\n"
                "41 40 8:17 / " + a + " rw - ext4 /dev/sdb1 rw\n"
                "42 25 0:42 / " + v + " rw - virtiofs share rw\n"
                "43 25 8:1 / " + e + " rw - ext4 /dev/sda1 rw\n");
        budyk_linux_set_proc_root(fx.root.c_str());
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_fs_linux_ex(&s, d.get()) == 0);
        assert(s.fs.count == 1 && d->nmounts == 1);
        assert(std::string(d->mounts[0].mount) == e);
        budyk_linux_set_proc_root(nullptr);
    }

    // 18. The cgroup: its parsers.
    {
        assert(budyk_cgroup_cpuset_count("0-3,8,10-11\n") == 7);
        assert(budyk_cgroup_cpuset_count("5") == 1);
        assert(budyk_cgroup_cpuset_count("") == 0 && budyk_cgroup_cpuset_count("\n") == 0);
        assert(budyk_cgroup_cpuset_count("0-") == 0 && budyk_cgroup_cpuset_count("3-1") == 0);
        assert(budyk_cgroup_cpuset_count("a") == 0 && budyk_cgroup_cpuset_count("0;1") == 0);
        uint64_t v = 0;
        assert(budyk_cgroup_parse_limit("max\n", &v) == 0 && v == UINT64_MAX);
        assert(budyk_cgroup_parse_limit("1073741824\n", &v) == 0 && v == 1073741824ULL);
        assert(budyk_cgroup_parse_limit("9223372036854771712\n", &v) == 0 && v == UINT64_MAX);
        assert(budyk_cgroup_parse_limit("-1", &v) == -1 && budyk_cgroup_parse_limit("", &v) == -1);
        assert(near(budyk_cgroup_parse_cpu_max("150000 100000\n"), 1.5));
        assert(budyk_cgroup_parse_cpu_max("max 100000\n") == 0.0);
        assert(budyk_cgroup_parse_cpu_max("100000 0") == 0.0 && budyk_cgroup_parse_cpu_max("") == 0.0);
    }

    // 19. cgroup v2: the limits are the lowest of the cgroup's and its
    //     parents' (a slice's memory.max below the service's), no more
    //     than the host has; the CPU limit the lowest of the quota, the
    //     cpuset and the host's CPUs. The used memory leaves the inactive
    //     page cache out. The first read is a baseline; the second has
    //     CPU% of the limit, the periods throttled and the OOM kills.
    {
        Fixture fx;
        const std::string mnt = fx.root + "/cg2";
        const std::string svc = "cg2/system.slice/app.service/";
        fx.file("self/cgroup", "0::/system.slice/app.service\n");
        fx.file("self/mountinfo",
                "29 25 0:25 / " + fx.root + "/elsewhere rw - tmpfs tmpfs rw\n"
                "30 25 0:26 / " + mnt + " rw,nosuid - cgroup2 cgroup2 rw,nsdelegate\n");
        fx.file(svc + "memory.current", "700000000\n");
        fx.file(svc + "memory.stat", "anon 500000000\nfile 200000000\ninactive_file 150000000\n");
        fx.file(svc + "memory.events", "low 0\nhigh 0\nmax 3\noom 1\noom_kill 1\n");
        fx.file(svc + "memory.max", "1073741824\n");
        fx.file(svc + "cpu.stat", "usage_usec 5000000\nuser_usec 4000000\nsystem_usec 1000000\n"
                                  "nr_periods 100\nnr_throttled 5\nthrottled_usec 1000\n");
        fx.file(svc + "cpu.max", "250000 100000\n");
        fx.file(svc + "cpuset.cpus.effective", "0-3\n");
        fx.file("cg2/system.slice/memory.max", "536870912\n");
        fx.file("cg2/system.slice/cpu.max", "max 100000\n");
        fx.file("cg2/cpu.stat", "usage_usec 999999999999\n");      // the root: the host's
        budyk_linux_set_proc_root(fx.root.c_str());

        budyk_cgroup_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.mem.total       = 8ULL << 30;
        s.cpu.count       = 8;
        s.timestamp_nanos = 1000000000000ULL;
        assert(budyk_collect_cgroup_linux(&ctx, &s) == 0);
        assert(s.cgroup.present && ctx.baseline == 1);
        assert(s.cgroup.memory_limit == 536870912ULL && s.cgroup.memory_limited);
        assert(s.cgroup.memory_used == 550000000ULL);
        assert(s.cgroup.memory_available == 0);                  // over its limit: none left
        assert(s.cgroup.memory_available_percent == 0.0);
        assert(near(s.cgroup.cpu_limit, 2.5) && s.cgroup.cpu_limited);
        assert(s.cgroup.cpu_percent == 0.0 && s.cgroup.oom_kills == 0);

        fx.file(svc + "memory.current", "450000000\n");
        fx.file(svc + "memory.events", "low 0\nhigh 0\nmax 4\noom 2\noom_kill 2\n");
        fx.file(svc + "cpu.stat", "usage_usec 6250000\nnr_periods 110\nnr_throttled 7\n");
        s.timestamp_nanos += 1000000000ULL;
        assert(budyk_collect_cgroup_linux(&ctx, &s) == 0);
        assert(ctx.baseline == 0);
        assert(s.cgroup.memory_used == 300000000ULL);
        assert(s.cgroup.memory_available == 536870912ULL - 300000000ULL);
        assert(near(s.cgroup.memory_available_percent, (536870912.0 - 3e8) * 100.0 / 536870912.0));
        assert(near(s.cgroup.cpu_percent, 50.0));                 // 1.25 s of 2.5 CPUs in 1 s
        assert(near(s.cgroup.cpu_throttled_percent, 20.0));       // 2 of 10 periods
        assert(s.cgroup.oom_kills == 1);

        // No limit anywhere: the host's memory and CPUs, not limited.
        fx.file(svc + "memory.max", "max\n");
        fx.file("cg2/system.slice/memory.max", "max\n");
        fx.file(svc + "cpu.max", "max 100000\n");
        fx.file(svc + "cpuset.cpus.effective", "0-7\n");
        s.timestamp_nanos += 1000000000ULL;
        assert(budyk_collect_cgroup_linux(&ctx, &s) == 0);
        assert(s.cgroup.memory_limit == (8ULL << 30) && !s.cgroup.memory_limited);
        assert(near(s.cgroup.cpu_limit, 8.0) && !s.cgroup.cpu_limited);

        // The cgroup gone (budyk moved, the directory removed): found
        // again in the same read, and a baseline in the new one.
        fx.file("self/cgroup", "0::/other.slice\n");
        fx.file("cg2/other.slice/memory.current", "1000\n");
        fx.file("cg2/other.slice/cpu.stat", "usage_usec 10\n");
        const std::string cmd = "rm -rf " + mnt + "/system.slice";
        assert(std::system(cmd.c_str()) == 0);
        s.timestamp_nanos += 1000000000ULL;
        assert(budyk_collect_cgroup_linux(&ctx, &s) == 0);
        assert(s.cgroup.present && ctx.baseline == 1 && s.cgroup.memory_used == 1000);
        budyk_linux_set_proc_root(nullptr);
    }

    // 20. cgroup v1, as Docker mounts it (the container's cgroup at the
    //     hierarchy's mount point, its root /docker/<id>): the memory
    //     limit is memory.stat's hierarchical one, the CPU quota
    //     cfs_quota_us / cfs_period_us, the usage cpuacct's. A unified
    //     hierarchy mounted beside it (a hybrid host) has none of the
    //     controllers, and its root's cpu.stat is the whole host's: not
    //     read. No cgroup at all is present = 0, not an error.
    {
        Fixture fx;
        fx.file("self/cgroup", "12:memory:/docker/abc\n4:cpu,cpuacct:/docker/abc\n"
                               "3:cpuset:/docker/abc\n1:name=systemd:/docker/abc\n0::/\n");
        fx.file("self/mountinfo",
                "35 30 0:30 /docker/abc " + fx.root + "/v1mem rw - cgroup cgroup rw,memory\n"
                "36 30 0:31 /docker/abc " + fx.root + "/v1cpu rw - cgroup cgroup rw,cpu,cpuacct\n"
                "37 30 0:32 /docker/abc " + fx.root + "/v1set rw - cgroup cgroup rw,cpuset\n"
                "38 30 0:33 / " + fx.root + "/unified rw - cgroup2 cgroup2 rw\n");
        fx.file("v1mem/memory.usage_in_bytes", "200000000\n");
        fx.file("v1mem/memory.stat", "cache 60000000\nhierarchical_memory_limit 268435456\n"
                                     "total_inactive_file 50000000\n");
        fx.file("v1mem/memory.limit_in_bytes", "9223372036854771712\n");
        fx.file("v1mem/memory.oom_control", "oom_kill_disable 0\nunder_oom 0\noom_kill 0\n");
        fx.file("v1cpu/cpu.cfs_quota_us", "50000\n");
        fx.file("v1cpu/cpu.cfs_period_us", "100000\n");
        fx.file("v1cpu/cpu.stat", "nr_periods 0\nnr_throttled 0\nthrottled_time 0\n");
        fx.file("v1cpu/cpuacct.usage", "1000000000\n");
        fx.file("v1set/cpuset.effective_cpus", "0-1\n");
        fx.file("unified/cpu.stat", "usage_usec 999999999999\n");
        fx.file("unified/memory.current", "1\n");
        budyk_linux_set_proc_root(fx.root.c_str());

        budyk_cgroup_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.mem.total       = 4ULL << 30;
        s.cpu.count       = 4;
        s.timestamp_nanos = 2000000000000ULL;
        assert(budyk_collect_cgroup_linux(&ctx, &s) == 0);
        assert(s.cgroup.present && !ctx.mem_v2 && !ctx.cpu_v2);
        assert(s.cgroup.memory_limit == 268435456ULL && s.cgroup.memory_limited);
        assert(s.cgroup.memory_used == 150000000ULL);
        assert(near(s.cgroup.cpu_limit, 0.5) && s.cgroup.cpu_limited);
        fx.file("v1cpu/cpuacct.usage", "1250000000\n");          // 0.25 s
        fx.file("v1cpu/cpu.stat", "nr_periods 10\nnr_throttled 10\n");
        s.timestamp_nanos += 1000000000ULL;
        assert(budyk_collect_cgroup_linux(&ctx, &s) == 0);
        assert(near(s.cgroup.cpu_percent, 50.0));                 // 0.25 s of 0.5 CPU in 1 s
        assert(near(s.cgroup.cpu_throttled_percent, 100.0));

        fx.file("self/cgroup", "");
        budyk_cgroup_ctx_c none;
        std::memset(&none, 0, sizeof(none));
        assert(budyk_collect_cgroup_linux(&none, &s) == 0 && !s.cgroup.present);
        budyk_linux_set_proc_root(nullptr);
    }

    // ZFS: the ARC and the L2ARC from spl/kstat/zfs/arcstats, a pool for
    // each directory with a state beside it, sorted by name, and a
    // dataset for each objset kstat in a pool's directory (not in one
    // without a state), sorted by name; the kstat's header lines and the
    // other fields are not read. No ZFS (no arcstats) is present = 0,
    // not an error; arcstats without its hits or misses is.
    {
        Fixture fx;
        auto arcstats = [&](unsigned long long hits, unsigned long long misses,
                            unsigned long long l2_hits) {
            fx.file("spl/kstat/zfs/arcstats",
                    "13 1 0x01 147 39984 4413183375 1048587063591\n"
                    "name                            type data\n"
                    "hits                            4    " + std::to_string(hits) + "\n"
                    "iohits                          4    999999\n"
                    "misses                          4    " + std::to_string(misses) + "\n"
                    "demand_data_hits                4    " + std::to_string(hits / 2) + "\n"
                    "demand_data_misses              4    " + std::to_string(misses / 2) + "\n"
                    "prefetch_data_hits              4    424242\n"
                    "compressed_size                 4    1000\n"
                    "uncompressed_size               4    3000\n"
                    "metadata_size                   4    555\n"
                    "l2_cksum_bad                    4    2\n"
                    "l2_io_error                     4    1\n"
                    "c                               4    3221225472\n"
                    "c_min                           4    1073741824\n"
                    "c_max                           4    8589934592\n"
                    "size                            4    2147483648\n"
                    "l2_hits                         4    " + std::to_string(l2_hits) + "\n"
                    "l2_misses                       4    300\n"
                    "l2_size                         4    107374182400\n"
                    "arc_meta_used                   4    12345\n");
        };
        arcstats(1000000, 50000, 100);
        fx.file("spl/kstat/zfs/tank/state", "ONLINE\n");
        fx.file("spl/kstat/zfs/tank/iostats", "x\n");
        fx.file("spl/kstat/zfs/back.up 2/state", "DEGRADED\n");
        fx.file("spl/kstat/zfs/alpha/state", "");
        fx.file("spl/kstat/zfs/dbufstats", "x\n");
        fx.file("spl/kstat/zfs/notapool/objset-0x36", "x\n");
        auto objset = [&](const std::string& path, const std::string& name, unsigned long long reads,
                          unsigned long long nread, unsigned long long writes,
                          unsigned long long nwritten) {
            fx.file(path,
                    "31 1 0x01 7 2160 5214600715 5368281209\n"
                    "name                            type data\n"
                    "dataset_name                    7    " + name + "\n"
                    "writes                          4    " + std::to_string(writes) + "\n"
                    "nwritten                        4    " + std::to_string(nwritten) + "\n"
                    "reads                           4    " + std::to_string(reads) + "\n"
                    "nread                           4    " + std::to_string(nread) + "\n"
                    "nunlinks                        4    4\n"
                    "zil_commit_count                4    9\n");
        };
        objset("spl/kstat/zfs/tank/objset-0x36", "tank", 10, 1000, 20, 2000);
        objset("spl/kstat/zfs/tank/objset-0x81", "tank/home dir", 0, 0, 0, 0);
        objset("spl/kstat/zfs/back.up 2/objset-0x36", "back.up 2/vol", 5, 5, 5, 5);
        objset("spl/kstat/zfs/tank/objset-0xzz", "not/one", 1, 1, 1, 1);
        fx.file("spl/kstat/zfs/tank/objset-0x99", "dataset_name 7 tank/no counters\n");
        budyk_linux_set_proc_root(fx.root.c_str());

        std::unique_ptr<budyk_zfs_ctx_c> zctx(new budyk_zfs_ctx_c());
        budyk_zfs_ctx_c& ctx = *zctx;
        std::unique_ptr<budyk_sample_c> s(new budyk_sample_c());
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        s->timestamp_nanos = 5000000000000ULL;
        assert(budyk_collect_zfs_linux(&ctx, s.get(), d.get()) == 0);
        assert(s->zfs.present && ctx.baseline == 1);
        assert(s->zfs.arc_size == 2147483648ULL && s->zfs.arc_target == 3221225472ULL);
        assert(s->zfs.arc_min == 1073741824ULL && s->zfs.arc_max == 8589934592ULL);
        assert(s->zfs.l2_size == 107374182400ULL && s->zfs.arc_hit_percent == 100.0);
        assert(s->zfs.pools == 3 && s->zfs.pools_unhealthy == 2 && d->npools == 3);
        assert(std::strcmp(d->pools[0].name, "alpha") == 0);
        assert(std::strcmp(d->pools[0].state, "UNKNOWN") == 0);
        assert(std::strcmp(d->pools[1].name, "back.up 2") == 0);
        assert(std::strcmp(d->pools[1].state, "DEGRADED") == 0);
        assert(std::strcmp(d->pools[2].name, "tank") == 0);
        assert(std::strcmp(d->pools[2].state, "ONLINE") == 0);
        assert(s->zfs.datasets == 3 && d->ndatasets == 3);
        assert(std::strcmp(d->datasets[0].name, "back.up 2/vol") == 0);
        assert(std::strcmp(d->datasets[1].name, "tank") == 0);
        assert(std::strcmp(d->datasets[2].name, "tank/home dir") == 0);
        assert(d->datasets[1].read_bytes_per_sec == 0 && s->zfs.read_bytes_per_sec == 0);

        arcstats(1008000, 52000, 140);                 // 2 s later
        objset("spl/kstat/zfs/tank/objset-0x36", "tank", 30, 9000, 60, 1050576);
        objset("spl/kstat/zfs/tank/objset-0x81", "tank/home dir", 4, 2000, 0, 0);
        s->timestamp_nanos += 2000000000ULL;
        assert(budyk_collect_zfs_linux(&ctx, s.get(), nullptr) == 0);
        assert(ctx.baseline == 0 && s->zfs.pools == 3 && s->zfs.datasets == 3);
        assert(s->zfs.read_bytes_per_sec == 5000 && s->zfs.write_bytes_per_sec == 524288);
        assert(near(s->zfs.reads_per_sec, 12.0) && near(s->zfs.writes_per_sec, 20.0));
        assert(near(s->zfs.arc_hits_per_sec, 4000.0) && near(s->zfs.arc_misses_per_sec, 1000.0));
        assert(near(s->zfs.arc_hit_percent, 80.0) && near(s->zfs.l2_hits_per_sec, 20.0));
        assert(near(s->zfs.arc_demand_hits_per_sec, 2000.0) && near(s->zfs.arc_demand_hit_percent, 80.0));
        assert(near(s->zfs.arc_compress_ratio, 3.0) && s->zfs.arc_metadata_size == 555);
        assert(s->zfs.l2_errors == 3 && s->zfs.arc_data_size == 0);     // a field not there is 0

        fx.file("spl/kstat/zfs/arcstats", "hits 4 5\nsize 4 1\n");    // no misses
        s->timestamp_nanos += 1000000000ULL;
        assert(budyk_collect_zfs_linux(&ctx, s.get(), d.get()) == -EPROTO);

        const std::string gone = "rm -rf '" + fx.root + "/spl'";
        assert(std::system(gone.c_str()) == 0);
        d->npools = 7;
        d->ndatasets = 7;
        assert(budyk_collect_zfs_linux(&ctx, s.get(), d.get()) == 0);
        assert(!s->zfs.present && s->zfs.pools == 0 && d->npools == 0);
        assert(s->zfs.datasets == 0 && d->ndatasets == 0);
        assert(ctx.has_prev == 0 && ctx.baseline == 0);
        assert(ctx.ds_has_prev == 0 && ctx.nds[0] == 0 && ctx.nds[1] == 0);
        assert(budyk_collect_zfs_linux(nullptr, s.get(), d.get()) == -EINVAL);
        budyk_linux_set_proc_root(nullptr);
    }

    std::printf("test_linux_collector: PASS\n");
    return 0;
}
