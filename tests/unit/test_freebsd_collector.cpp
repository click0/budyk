// SPDX-License-Identifier: BSD-3-Clause
// Exercises the FreeBSD collector C functions against the running host.
// Only added to the build when BUDYK_PLATFORM == freebsd (see tests/CMakeLists.txt).
//
// Implemented so far: CPU (kern.cp_time), memory (vm.stats.vm.* + kvm),
// uptime (kern.boottime), load (getloadavg), network (getifaddrs).
// disk is still a stub and will be added as it lands.

#include "core/sample_c.h"

#include <cassert>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <ctime>
#include <memory>
#include <vector>

#include <sys/types.h>
#include <sys/param.h>
#include <sys/mount.h>      // struct statfs
#include <sys/procdesc.h>   // pdgetpid
#include <sys/proc.h>       // SSLEEP, TDF_SINTR
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <net/if.h>
#include <net/if_types.h>
#include <netinet/in.h>
#include <netinet/in_systm.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>
#include <netinet/icmp_var.h>
#include <signal.h>
#include <unistd.h>

namespace {

uint64_t now_ns() {
    struct timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

// The processes whose parent is `parent`, the ended ones not reaped too.
int children_of(pid_t parent) {
    std::vector<struct kinfo_proc> procs;
    size_t bytes = 0;
    do {
        assert(sysctlbyname("kern.proc.proc", nullptr, &bytes, nullptr, 0) == 0);
        procs.resize(bytes / sizeof(struct kinfo_proc) + 64);
        bytes = procs.size() * sizeof(struct kinfo_proc);
        errno = 0;
    } while (sysctlbyname("kern.proc.proc", procs.data(), &bytes, nullptr, 0) != 0 &&
             errno == ENOMEM);
    assert(errno == 0);
    int n = 0;
    for (size_t i = 0; i < bytes / sizeof(struct kinfo_proc); ++i) {
        if (procs[i].ki_ppid == parent) ++n;
    }
    return n;
}

} // namespace

int main() {
    // 1. CPU delta — first call baselines (0%), second call yields a
    //    valid percentage in [0,100], cpu.count > 0, ctx remembers state.
    {
        budyk_cpu_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));

        budyk_sample_c s1;
        std::memset(&s1, 0, sizeof(s1));
        assert(budyk_collect_cpu_freebsd(&ctx, &s1) == 0);
        assert(s1.cpu.count > 0);
        assert(s1.cpu.total_percent == 0.0);  // no baseline yet
        assert(ctx.has_prev == 1);

        // Burn a little CPU so the second snapshot has real work to
        // attribute, then re-sample.
        volatile uint64_t acc = 0;
        for (uint64_t i = 0; i < 2'000'000ULL; ++i) acc += i;
        (void)acc;

        budyk_sample_c s2;
        std::memset(&s2, 0, sizeof(s2));
        assert(budyk_collect_cpu_freebsd(&ctx, &s2) == 0);
        assert(s2.cpu.count == s1.cpu.count);
        assert(s2.cpu.total_percent >= 0.0);
        assert(s2.cpu.total_percent <= 100.0);
    }

    // 2. Memory — total > 0, available <= total, percent in [0, 100].
    //    Swap is optional (containers / jails may have it disabled).
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        int rc = budyk_collect_memory_freebsd(&s);
        assert(rc == 0);
        assert(s.mem.total     > 0);
        assert(s.mem.available <= s.mem.total);
        assert(s.mem.available_percent >= 0.0);
        assert(s.mem.available_percent <= 100.0);
        if (s.swap.total > 0) {
            assert(s.swap.used <= s.swap.total);
            assert(s.swap.used_percent >= 0.0);
            assert(s.swap.used_percent <= 100.0);
        }
    }

    // 3. Uptime — must be a positive number; modulo wall-clock skew, it
    //    should be at least a fraction of a second on a running system.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        int rc = budyk_collect_uptime_freebsd(&s);
        assert(rc == 0);
        assert(s.uptime_seconds > 0.0);
    }

    // 4. Load — three non-negative averages.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        int rc = budyk_collect_load_freebsd(&s);
        assert(rc == 0);
        assert(s.load.avg_1m  >= 0.0);
        assert(s.load.avg_5m  >= 0.0);
        assert(s.load.avg_15m >= 0.0);
    }

    // 5. Network — baseline (0 B/s) on first call, delta computed
    //    from caller-supplied timestamps on subsequent calls.
    //    interface_count must be consistent across calls.
    {
        budyk_net_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));

        budyk_sample_c s1;
        std::memset(&s1, 0, sizeof(s1));
        s1.timestamp_nanos = 1'000'000'000ULL;
        assert(budyk_collect_network_freebsd(&ctx, &s1) == 0);
        assert(s1.net.rx_bytes_per_sec == 0);
        assert(s1.net.tx_bytes_per_sec == 0);
        assert(ctx.has_prev == 1);

        budyk_sample_c s2;
        std::memset(&s2, 0, sizeof(s2));
        s2.timestamp_nanos = 2'000'000'000ULL;       // dt = 1 s
        assert(budyk_collect_network_freebsd(&ctx, &s2) == 0);
        assert(s2.net.interface_count == s1.net.interface_count);
        // Containers / fresh VMs may have zero byte traffic — just
        // assert the field was populated, not strictly > 0.
        (void)s2.net.rx_bytes_per_sec;
        (void)s2.net.tx_bytes_per_sec;
    }

    // 5b. Which interfaces the network totals count, by driver name: a
    //     device's (em0, vtnet0, mlx5en0, the radio's wlan0), not a
    //     cloner's (a jail's epair, a VM's tap, vxlan) nor a bridge,
    //     lagg, vlan, tun or gif, nor netgraph's ngeth: those carry
    //     traffic a device carries too. The cloners as SIOCIFGCLONERS
    //     gives them, IFNAMSIZ each.
    {
        char cl[8 * IFNAMSIZ] = {};
        const char* names[] = {"epair", "tap", "vxlan", "bridge", "lagg", "vlan", "wlan", "lo"};
        for (size_t i = 0; i < 8; ++i) std::snprintf(cl + i * IFNAMSIZ, IFNAMSIZ, "%s", names[i]);
        auto phys = [&](const char* name, unsigned type) {
            return budyk_freebsd_iface_physical(name, type, cl, 8) != 0;
        };
        assert(phys("em0", IFT_ETHER) && phys("vtnet0", IFT_ETHER) && phys("mlx5en0", IFT_ETHER));
        assert(phys("wlan0", IFT_ETHER) && phys("wlan1", IFT_IEEE80211));
        assert(!phys("epair0", IFT_ETHER) && !phys("tap3", IFT_ETHER) && !phys("vxlan0", IFT_ETHER));
        assert(!phys("ngeth0", IFT_ETHER));
        assert(!phys("bridge0", IFT_BRIDGE) && !phys("lagg0", IFT_IEEE8023ADLAG));
        assert(!phys("em0.100", IFT_L2VLAN) && !phys("tun0", IFT_PROPVIRTUAL) && !phys("gif0", IFT_GIF));
        assert(phys("epairx0", IFT_ETHER));                   // not "epair": another driver
        assert(budyk_freebsd_iface_physical("epair0a", IFT_ETHER, cl, 0) == 1);   // no cloners read
        // An IPoIB interface is a device's: ib0 was left out of the
        // totals whenever an Ethernet interface existed.
        assert(phys("ib0", IFT_INFINIBAND) && !phys("ib0", IFT_PROPVIRTUAL));
    }

    // 5c. Which a VNET jail's traffic counts: a device's, and the epair
    //     or ngeth that connects the jail, not what runs over them.
    {
        char cl[4 * IFNAMSIZ] = {};
        const char* names[] = {"epair", "bridge", "vlan", "wlan"};
        for (size_t i = 0; i < 4; ++i) std::snprintf(cl + i * IFNAMSIZ, IFNAMSIZ, "%s", names[i]);
        auto link = [&](const char* name, unsigned type) {
            return budyk_freebsd_iface_jail_link(name, type, cl, 4) != 0;
        };
        assert(link("em0", IFT_ETHER) && link("epair0", IFT_ETHER) && link("epair12", IFT_ETHER));
        assert(link("ngeth0", IFT_ETHER) && link("ib0", IFT_INFINIBAND));
        assert(!link("bridge0", IFT_BRIDGE) && !link("em0.100", IFT_L2VLAN));
        assert(!link("wg0", IFT_WIREGUARD) && !link("tun0", IFT_PROPVIRTUAL));
        assert(!link("vlan1", IFT_ETHER) && !link("epair0", IFT_BRIDGE));

        // This network stack's sum: the same interfaces read twice, no
        // counter going back.
        budyk_jail_net_c a, b;
        std::memset(&a, 0xAB, sizeof(a));
        std::memset(&b, 0, sizeof(b));
        assert(budyk_freebsd_net_sum(&a) == 0 && budyk_freebsd_net_sum(&b) == 0);
        assert(a.jid == 0xABABABABu);                        // the caller's
        assert(a.at_ns > 0 && b.at_ns >= a.at_ns && b.ifaces_id == a.ifaces_id);
        assert(b.rx_bytes >= a.rx_bytes && b.tx_bytes >= a.tx_bytes);
        assert(b.rx_packets >= a.rx_packets && b.tx_packets >= a.tx_packets);
    }

    // 5d. Which devstat entries the disk totals count: md(4) memory
    //     disks (tmpmfs; a vnode-backed image, counted on the disk under
    //     it) and CTL's block-backend LUNs (cbb, an iSCSI target's) are
    //     DEVSTAT_TYPE_DIRECT too, and were counted as disks.
    {
        for (const char* disk : {"ada", "da", "nda", "nvd", "vtbd", "mmcsd", "xbd"}) {
            assert(budyk_freebsd_disk_counted(disk) != 0);
        }
        assert(budyk_freebsd_disk_counted("md") == 0 && budyk_freebsd_disk_counted("cbb") == 0);
        assert(budyk_freebsd_disk_counted("mdx") != 0);       // another driver
    }

    // 5e. A process's state as ps(1) prints it: a sleep a signal cannot
    //     end (TDF_SINTR clear: biowait, an NFS server gone) is D and
    //     counts as blocked, as on Linux; an interruptible one S; a
    //     process being created R. Every SSLEEP was S, SIDL was I, and
    //     proc.blocked counted SLOCK only.
    {
        assert(budyk_freebsd_proc_state(SSLEEP, TDF_SINTR) == 'S');
        assert(budyk_freebsd_proc_state(SSLEEP, TDF_SINTR | 0x100) == 'S');
        assert(budyk_freebsd_proc_state(SSLEEP, 0) == 'D');
        assert(budyk_freebsd_proc_state(SRUN, 0) == 'R' && budyk_freebsd_proc_state(SIDL, 0) == 'R');
        assert(budyk_freebsd_proc_state(SLOCK, 0) == 'L' && budyk_freebsd_proc_state(SSTOP, 0) == 'T');
        assert(budyk_freebsd_proc_state(SZOMB, 0) == 'Z' && budyk_freebsd_proc_state(SWAIT, 0) == 'W');
        // A kernel process (P_SYSTEM) sleeps without PCATCH and the idle
        // process runs: counted as sleeping, as Linux's kernel threads
        // are (some 20 of them were "blocked" on an idle host, for ever).
        assert(budyk_freebsd_proc_counted_state(SSLEEP, 0, 1) == 'S');
        assert(budyk_freebsd_proc_counted_state(SLOCK, 0, 1) == 'S');
        assert(budyk_freebsd_proc_counted_state(SRUN, 0, 1) == 'S');
        assert(budyk_freebsd_proc_counted_state(SSLEEP, 0, 0) == 'D');   // a user process: as before
        assert(budyk_freebsd_proc_counted_state(SRUN, 0, 0) == 'R');
        assert(budyk_freebsd_proc_counted_state(SSTOP, 0, 1) == 'T');
        assert(budyk_freebsd_proc_counted_state(SZOMB, 0, 1) == 'Z');
    }

    // 5f. A mount hidden under a later mount on the same point is left
    //     out: statfs() of the point reaches the covering filesystem (an
    //     NFS mount over a ZFS dataset on /home had the server asked on
    //     every tick).
    {
        struct statfs list[3];
        std::memset(list, 0, sizeof(list));
        std::snprintf(list[0].f_mntonname, sizeof(list[0].f_mntonname), "/");
        std::snprintf(list[1].f_mntonname, sizeof(list[1].f_mntonname), "/home");
        std::snprintf(list[2].f_mntonname, sizeof(list[2].f_mntonname), "/home");
        assert(budyk_freebsd_mount_hidden(list, 3, 0) == 0);
        assert(budyk_freebsd_mount_hidden(list, 3, 1) == 1);     // under list[2]
        assert(budyk_freebsd_mount_hidden(list, 3, 2) == 0);     // the top one
        assert(budyk_freebsd_mount_hidden(list, 2, 1) == 0);     // nothing after it
        assert(budyk_freebsd_mount_hidden(nullptr, 3, 1) == 0 && budyk_freebsd_mount_hidden(list, 3, 3) == 0);
    }

    // 5c. On this host, the cloners read from the kernel: the collector
    //     runs, and lo0 is in no list. (tests/smoke/net_totals.sh has an
    //     epair renamed as jib names it, its traffic left out.)
    {
        budyk_net_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.timestamp_nanos = now_ns();
        assert(budyk_collect_network_freebsd_ex(&ctx, &s, d.get()) == 0);
        for (uint32_t i = 0; i < d->nifaces; ++i) assert(std::strcmp(d->ifaces[i].name, "lo0") != 0);
    }

    // 6. Network — same timestamp on consecutive calls must not divide
    //    by zero — collector yields zero rates instead.
    {
        budyk_net_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.timestamp_nanos = 5'000'000'000ULL;
        assert(budyk_collect_network_freebsd(&ctx, &s) == 0);   // baseline

        budyk_sample_c s2;
        std::memset(&s2, 0, sizeof(s2));
        s2.timestamp_nanos = 5'000'000'000ULL;                  // same ns
        assert(budyk_collect_network_freebsd(&ctx, &s2) == 0);
        assert(s2.net.rx_bytes_per_sec == 0);
        assert(s2.net.tx_bytes_per_sec == 0);
    }

    // 7. Null-pointer guard for every collector.
    {
        budyk_cpu_ctx_c cctx{};
        budyk_net_ctx_c nctx{};
        budyk_sample_c  s{};
        assert(budyk_collect_cpu_freebsd    (nullptr, &s) != 0);
        assert(budyk_collect_cpu_freebsd    (&cctx, nullptr) != 0);
        assert(budyk_collect_memory_freebsd (nullptr) != 0);
        assert(budyk_collect_uptime_freebsd (nullptr) != 0);
        assert(budyk_collect_load_freebsd   (nullptr) != 0);
        assert(budyk_collect_network_freebsd(nullptr, &s) != 0);
        assert(budyk_collect_network_freebsd(&nctx, nullptr) != 0);
        assert(budyk_collect_proc_freebsd   (nullptr) != 0);
    }

    // 8. Process count — one kern.proc.proc walk. Total > 0 on any
    //    running host (pid 1 + the test binary).
    //    `running` counts entries with ki_stat == SRUN. We *can't*
    //    assert running > 0 because at the nanosecond of the sysctl
    //    every process might be sleeping; the bound is the useful one.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        int rc = budyk_collect_proc_freebsd(&s);
        assert(rc == 0);
        assert(s.proc.total > 0);
        assert(s.proc.running <= s.proc.total);
        // Every process is in one state; each has at least one thread.
        assert(s.proc.running + s.proc.sleeping + s.proc.blocked + s.proc.stopped +
               s.proc.zombie <= s.proc.total);
        assert(s.proc.sleeping > 0);              // init sleeps
        assert(s.proc.threads >= s.proc.total);
    }

    // 8a. The counts are per process: the total against kern.proc.proc
    //     read here (kern.proc.all has an entry per thread, and the
    //     kernel alone has dozens), the threads against the sum of its
    //     ki_numthreads (summed over per-thread entries they grew as the
    //     square); each pid once among the top processes.
    {
        size_t len = 0;
        assert(sysctlbyname("kern.proc.proc", nullptr, &len, nullptr, 0) == 0);
        std::vector<struct kinfo_proc> procs(len / sizeof(struct kinfo_proc) + 32);
        len = procs.size() * sizeof(struct kinfo_proc);
        assert(sysctlbyname("kern.proc.proc", procs.data(), &len, nullptr, 0) == 0);
        const uint64_t n = len / sizeof(struct kinfo_proc);
        uint64_t threads = 0;
        for (size_t i = 0; i < n; ++i) threads += static_cast<uint64_t>(procs[i].ki_numthreads);

        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.timestamp_nanos = now_ns();
        assert(budyk_collect_proc_freebsd_ex(&s, d.get()) == 0);
        const auto apart = [](uint64_t a, uint64_t b) { return a > b ? a - b : b - a; };
        std::printf("test_freebsd_collector: %u processes, %u threads (kern.proc.proc: %llu, %llu)\n",
                    s.proc.total, s.proc.threads,
                    static_cast<unsigned long long>(n), static_cast<unsigned long long>(threads));
        assert(apart(s.proc.total, n) <= 3 + n / 50);
        assert(apart(s.proc.threads, threads) <= 10 + threads / 50);
        for (uint32_t i = 0; i < d->nprocs; ++i) {
            for (uint32_t j = i + 1; j < d->nprocs; ++j) assert(d->procs[i].pid != d->procs[j].pid);
        }
    }

    // 9. Entropy — FreeBSD has no /proc/sys/kernel/random/entropy_avail
    //    equivalent, so the collector reports present=0 unconditionally.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        int rc = budyk_collect_entropy_freebsd(&s);
        assert(rc == 0);
        assert(s.entropy.present == 0);
        assert(s.entropy.available_bits == 0);

        assert(budyk_collect_entropy_freebsd(nullptr) != 0);
    }

    // 10. Self-metrics — getrusage(RUSAGE_SELF). On FreeBSD the kernel
    //     updates ru_maxrss lazily, so peak_rss_bytes may legitimately
    //     read 0 immediately after process start (observed reliably on
    //     15.0). We assert the call succeeded and the CPU accumulators
    //     are non-negative; peak RSS is best-effort.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        int rc = budyk_collect_self_freebsd(&s);
        assert(rc == 0);
        assert(s.self_.cpu_user_seconds   >= 0.0);
        assert(s.self_.cpu_system_seconds >= 0.0);

        assert(budyk_collect_self_freebsd(nullptr) != 0);
    }

    // 10a. Disk — devstat walk. Two calls: first populates the ctx
    //      baseline (rates = 0), second computes a delta. We can't
    //      assert non-zero rates because a freshly-booted VM might do
    //      nothing in the gap; we just check the API contract.
    {
        budyk_disk_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_sample_c   s;
        std::memset(&s, 0, sizeof(s));

        s.timestamp_nanos = 1'000'000'000ULL;
        int rc = budyk_collect_disk_freebsd(&ctx, &s);
        assert(rc == 0);
        assert(s.disk.read_bytes_per_sec  == 0);   // first call → baseline
        assert(s.disk.write_bytes_per_sec == 0);
        assert(ctx.has_prev != 0);

        s.timestamp_nanos = 2'000'000'000ULL;
        rc = budyk_collect_disk_freebsd(&ctx, &s);
        assert(rc == 0);
        // device_count typically ≥ 1 even in jails, but we don't gate
        // on it — some minimal VMs have no whole-disk providers.
        // Rates are best-effort; just verify they're sensible u64.
        assert(s.disk.read_bytes_per_sec  < UINT64_MAX);
        assert(s.disk.write_bytes_per_sec < UINT64_MAX);

        assert(budyk_collect_disk_freebsd(nullptr, &s) != 0);
        assert(budyk_collect_disk_freebsd(&ctx, nullptr) != 0);
    }

    // 11. Thermal — dev.cpu.<N>.temperature sysctl chain. rc == 0
    //     always (soft-fail). Present=true on bare-metal hosts with
    //     ACPI/coretemp, false on virt without sensor passthrough.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        int rc = budyk_collect_thermal_freebsd(&s);
        assert(rc == 0);
        if (s.thermal.present) {
            assert(s.thermal.sensor_count > 0);
        } else {
            assert(s.thermal.sensor_count == 0);
        }

        assert(budyk_collect_thermal_freebsd(nullptr) != 0);
    }

    // 12. CPU breakdown: the parts add up to 100 on the second call;
    //     FreeBSD has no iowait or steal.
    {
        budyk_cpu_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_cpu_freebsd(&ctx, &s) == 0);
        volatile double spin = 0.0;
        for (int i = 0; i < 20000000; ++i) spin = spin + 1.0;
        ::usleep(50000);
        assert(budyk_collect_cpu_freebsd(&ctx, &s) == 0);
        const double sum = s.cpu.user_percent + s.cpu.system_percent + s.cpu.irq_percent +
                           s.cpu.idle_percent;
        assert(sum > 99.0 && sum < 101.0);
        assert(s.cpu.iowait_percent == 0.0 && s.cpu.steal_percent == 0.0);
        assert(std::fabs(s.cpu.total_percent - (100.0 - s.cpu.idle_percent)) < 1e-6);
    }

    // 13. TCP / UDP / ICMP from the netstat sysctls: present, rates zero on the
    //     baseline call and non-negative after.
    {
        budyk_netstat_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.timestamp_nanos = 1'000'000'000ULL;
        assert(budyk_collect_netstat_freebsd(&ctx, &s) == 0);
        assert(s.tcp.present && s.udp.present && s.icmp.present);
        assert(s.tcp.in_segments_per_sec == 0.0 && s.icmp.in_msgs_per_sec == 0.0);
        s.timestamp_nanos = 2'000'000'000ULL;
        assert(budyk_collect_netstat_freebsd(&ctx, &s) == 0);
        assert(s.tcp.in_segments_per_sec >= 0.0 && s.udp.in_datagrams_per_sec >= 0.0);
        assert(s.icmp.in_msgs_per_sec >= 0.0 && s.icmp.in_errors_per_sec >= 0.0);
        assert(budyk_collect_netstat_freebsd(nullptr, &s) != 0);
    }

    // 13a. budyk_freebsd_read_stats(): a struct shorter than the kernel's
    //      (a build for an older FreeBSD) gets its own part, nothing past
    //      it is written; one longer is zeros after the kernel's; a kernel
    //      with less than what is needed is refused.
    {
        uint64_t words = 0;
        size_t len = 0;
        assert(sysctlbyname("net.inet.tcp.stats", nullptr, &len, nullptr, 0) == 0);
        words = len / sizeof(uint64_t);
        assert(words > 40 && words < 500);
        std::vector<uint64_t> full(words), part(words, ~0ull), more(words + 8, ~0ull);
        const char* name = "net.inet.tcp.stats";
        assert(budyk_freebsd_read_stats(name, full.data(), len, len) == 0);
        assert(budyk_freebsd_read_stats(name, part.data(), len - 16, 280) == 0);
        assert(part[words - 1] == ~0ull && part[words - 2] == ~0ull);
        for (size_t i = 0; i < 35; ++i) assert(part[i] >= full[i]);   // counters: they only grow
        assert(budyk_freebsd_read_stats(name, more.data(), len + 64, len) == 0);
        for (size_t i = 0; i < 35; ++i) assert(more[i] >= part[i]);
        for (size_t i = words; i < words + 8; ++i) assert(more[i] == 0);
        assert(budyk_freebsd_read_stats(name, full.data(), len, len + 8) == -EPROTO);
        assert(budyk_freebsd_read_stats("net.inet.budyk.stats", full.data(), len, 8) == -ENOENT);
        assert(budyk_freebsd_read_stats(nullptr, full.data(), len, 8) == -EINVAL);
        assert(budyk_freebsd_read_stats(name, nullptr, len, 8) == -EINVAL);
    }

    // 13b. budyk_freebsd_icmp_totals(): a 64-bit kernel's counters, one a
    //      field of struct icmpstat, and a 32-bit kernel's (i386, armv7),
    //      one for each pair of fields, where the group was left out. The
    //      32-bit kernel's are made here as its VNET_PCPUSTAT_ADD() makes
    //      them: the counter at offsetof / 8 of a struct of 4-byte fields.
    {
        constexpr size_t F = sizeof(struct icmpstat) / sizeof(u_long);
        auto at = [](size_t off) { return off / sizeof(u_long); };
        const size_t out0 = at(offsetof(struct icmpstat, icps_outhist));
        const size_t in0  = at(offsetof(struct icmpstat, icps_inhist));
        std::vector<uint64_t> f(F, 0);
        f[at(offsetof(struct icmpstat, icps_error))]    = 9;
        f[at(offsetof(struct icmpstat, icps_oldshort))] = 1;
        f[at(offsetof(struct icmpstat, icps_badcode))]  = 2;
        f[at(offsetof(struct icmpstat, icps_tooshort))] = 3;
        f[at(offsetof(struct icmpstat, icps_checksum))] = 4;
        f[at(offsetof(struct icmpstat, icps_badlen))]   = 5;
        // A ping flood answered (1000 echo requests in, as many replies
        // reflected: icps_reflect and outhist[ECHOREPLY]), 3 timestamp
        // requests answered, 20 replies to our own pings, 9 unreachables
        // sent and 11 received.
        f[in0 + ICMP_ECHO]        = 1000;
        f[out0 + ICMP_ECHOREPLY]  = 1000;
        f[in0 + ICMP_TSTAMP]      = 3;
        f[out0 + ICMP_TSTAMPREPLY] = 3;
        f[at(offsetof(struct icmpstat, icps_reflect))] = 1003;
        f[in0 + ICMP_ECHOREPLY]   = 20;
        f[out0 + ICMP_UNREACH]    = 9;
        f[in0 + ICMP_UNREACH]     = 11;
        f[at(offsetof(struct icmpstat, icps_bmcastecho))] = 6;
        f[at(offsetof(struct icmpstat, icps_noroute))]    = 8;

        budyk_icmp_totals_c t{};
        assert(budyk_freebsd_icmp_totals(f.data(), F, &t) == 0);
        assert(t.in_errors == 14 && t.in == 14 + 1000 + 3 + 20 + 11);
        assert(t.out == 1000 + 3 + 9 && t.in_unreach == 11);

        auto fold = [&f](std::vector<uint64_t>* c) {
            c->assign(F / 2, 0);
            for (size_t i = 0; i < F; ++i) (*c)[i / 2] += f[i];
        };
        std::vector<uint64_t> c;
        fold(&c);
        budyk_icmp_totals_c h{};
        assert(budyk_freebsd_icmp_totals(c.data(), c.size(), &h) == 0);
        assert(h.in_errors == t.in_errors && h.in == t.in && h.out == t.out &&
               h.in_unreach == t.in_unreach);
        // icps_oldicmp shares a counter with the echo replies sent: in
        // and out are off by it, and in no lower than the errors.
        f[at(offsetof(struct icmpstat, icps_oldicmp))] = 2;
        fold(&c);
        assert(budyk_freebsd_icmp_totals(c.data(), c.size(), &h) == 0);
        assert(h.out == t.out + 2 && h.in == t.in - 2 && h.in_errors == t.in_errors);
        f[at(offsetof(struct icmpstat, icps_oldicmp))] = 5000;
        fold(&c);
        assert(budyk_freebsd_icmp_totals(c.data(), c.size(), &h) == 0);
        assert(h.in == t.in_errors);
        // A count of counters of neither kernel.
        assert(budyk_freebsd_icmp_totals(c.data(), c.size() - 1, &h) == -EPROTO);
        assert(budyk_freebsd_icmp_totals(nullptr, F, &h) == -EINVAL);

#if defined(__LP64__)
        // This kernel's counters as the collector reads them: its own
        // struct icmpstat, read as one before and after.
        auto direct = [](budyk_icmp_totals_c* d) {
            struct icmpstat st{};
            size_t len = sizeof(st);
            assert(sysctlbyname("net.inet.icmp.stats", &st, &len, nullptr, 0) == 0);
            d->in_errors = st.icps_badcode + st.icps_tooshort + st.icps_checksum + st.icps_badlen;
            d->in = d->in_errors;
            d->out = 0;
            for (int i = 0; i <= ICMP_MAXTYPE; ++i) {
                d->in  += st.icps_inhist[i];
                d->out += st.icps_outhist[i];
            }
            d->in_unreach = st.icps_inhist[ICMP_UNREACH];
        };
        budyk_icmp_totals_c before{}, after{}, live{};
        direct(&before);
        std::vector<uint64_t> k(F, 0);
        size_t len = F * sizeof(uint64_t);
        assert(sysctlbyname("net.inet.icmp.stats", k.data(), &len, nullptr, 0) == 0);
        assert(len == F * sizeof(uint64_t));
        direct(&after);
        assert(budyk_freebsd_icmp_totals(k.data(), len / sizeof(uint64_t), &live) == 0);
        assert(before.in <= live.in && live.in <= after.in);
        assert(before.out <= live.out && live.out <= after.out);
        assert(before.in_errors <= live.in_errors && live.in_errors <= after.in_errors);
        assert(before.in_unreach <= live.in_unreach && live.in_unreach <= after.in_unreach);
#endif
    }

    // 14. Filesystems: the root filesystem at least (CI VMs mount it
    //     read-write), a usage in (0, 100].
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_fs_freebsd(&s) == 0);
        assert(s.fs.present && s.fs.count >= 1);
        assert(s.fs.max_used_percent > 0.0 && s.fs.max_used_percent <= 100.0);
        assert(budyk_collect_fs_freebsd(nullptr) != 0);
    }

    // 15. Clock sync: ntp_adjtime() answers without privilege.
    {
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_clock_freebsd(&s) == 0);
        assert(s.clock.present && s.clock.max_error_ms >= 0.0);
        assert(budyk_collect_clock_freebsd(nullptr) != 0);
    }

    // 16. Per-entity detail: one entry per CPU (the count the totals
    //     report), rates after the second read; the interfaces and the
    //     local filesystems the totals counted; disks named as iostat.
    {
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_cpu_ctx_c cctx;
        std::memset(&cctx, 0, sizeof(cctx));
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        assert(budyk_collect_cpu_freebsd_ex(&cctx, &s, d.get()) == 0);
        assert(d->ncores == s.cpu.count);
        ::usleep(50000);
        assert(budyk_collect_cpu_freebsd_ex(&cctx, &s, d.get()) == 0);
        for (uint32_t i = 0; i < d->ncores; ++i) {
            const double sum = d->cores[i].user_percent + d->cores[i].system_percent +
                               d->cores[i].irq_percent + d->cores[i].idle_percent;
            assert(sum == 0.0 || (sum > 99.0 && sum < 101.0));    // 0: no ticks in 50 ms
        }

        budyk_net_ctx_c nctx;
        std::memset(&nctx, 0, sizeof(nctx));
        s.timestamp_nanos = 1'000'000'000ULL;
        assert(budyk_collect_network_freebsd_ex(&nctx, &s, d.get()) == 0);
        assert(d->nifaces == s.net.interface_count && d->nifaces >= 1);
        assert(d->ifaces[0].name[0] != '\0');

        budyk_disk_ctx_c dctx;
        std::memset(&dctx, 0, sizeof(dctx));
        assert(budyk_collect_disk_freebsd_ex(&dctx, &s, d.get()) == 0);
        assert(d->ndisks == s.disk.device_count);
        for (uint32_t i = 0; i < d->ndisks; ++i) assert(d->disks[i].name[0] != '\0');

        assert(budyk_collect_fs_freebsd_ex(&s, d.get()) == 0);
        assert(d->nmounts == s.fs.count && d->nmounts >= 1);
        assert(d->mounts[0].mount[0] == '/' && d->mounts[0].total_bytes > 0);
    }

    // 17. The top processes: the second read lists some, largest CPU
    //     first, each with a pid, a name and a state letter; no system
    //     process (the kernel, idle) among them; this test itself, busy
    //     between the reads, has a CPU time.
    {
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.timestamp_nanos = now_ns();
        assert(budyk_collect_proc_freebsd_ex(&s, d.get()) == 0);
        volatile double spin = 0;
        const uint64_t until = now_ns() + 300000000ULL;
        while (now_ns() < until) spin = spin + 1.0;
        s.timestamp_nanos = now_ns();
        assert(budyk_collect_proc_freebsd_ex(&s, d.get()) == 0);
        assert(d->nprocs >= 1 && d->nprocs <= 2 * BUDYK_TOP_EACH);
        bool me = false;
        for (uint32_t i = 0; i < d->nprocs; ++i) {
            const budyk_process_c& p = d->procs[i];
            assert(p.pid > 0 && p.name[0] != '\0' && p.state != '\0');
            assert(std::strcmp(p.name, "idle") != 0 && std::strcmp(p.name, "kernel") != 0);
            if (i > 0) assert(d->procs[i - 1].cpu_percent >= p.cpu_percent);
            if (p.pid == getpid()) me = p.cpu_percent > 10.0;
        }
        assert(me);
    }

    // 18. ZFS: with zfs.ko loaded, the ARC's limits are the sysctls',
    //     the second read has rates, and each pool listed has a state
    //     (the state kstat found by walking the OIDs: sysctl -a does not
    //     list it), each dataset listed a name of its pool's; without it,
    //     present = 0 and no error. The pools against zpool(8) and the
    //     datasets' I/O against their kstats are tests/smoke/zfs.sh's.
    {
        uint64_t c_max = 0;
        size_t sz = sizeof(c_max);
        const bool loaded =
            sysctlbyname("kstat.zfs.misc.arcstats.c_max", &c_max, &sz, nullptr, 0) == 0;
        std::unique_ptr<budyk_zfs_ctx_c> zctx(new budyk_zfs_ctx_c());
        budyk_zfs_ctx_c& ctx = *zctx;
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.timestamp_nanos = now_ns();
        assert(budyk_collect_zfs_freebsd(&ctx, &s, d.get()) == 0);
        assert((s.zfs.present != 0) == loaded);
        if (loaded) {
            assert(ctx.baseline == 1 && s.zfs.arc_max == c_max && s.zfs.arc_size > 0);
            s.timestamp_nanos += 1000000000ULL;
            assert(budyk_collect_zfs_freebsd(&ctx, &s, d.get()) == 0);
            assert(ctx.baseline == 0);
            assert(s.zfs.arc_hit_percent >= 0.0 && s.zfs.arc_hit_percent <= 100.0);
            assert(s.zfs.arc_demand_hit_percent >= 0.0 && s.zfs.arc_demand_hit_percent <= 100.0);
            assert(s.zfs.arc_metadata_size > 0 && s.zfs.arc_compress_ratio >= 1.0);
            assert(d->npools == s.zfs.pools && s.zfs.pools_unhealthy <= s.zfs.pools);
            for (uint32_t i = 0; i < d->npools; ++i) {
                assert(d->pools[i].name[0] != '\0');
                assert(std::strcmp(d->pools[i].state, "UNKNOWN") != 0);
                if (i > 0) assert(std::strcmp(d->pools[i - 1].name, d->pools[i].name) < 0);
            }
            // Each dataset is of a pool listed: its name is the pool's, or
            // starts with it and '/' or '@'.
            assert(d->ndatasets <= s.zfs.datasets && d->ndatasets <= BUDYK_MAX_ENTITIES);
            for (uint32_t i = 0; i < d->ndatasets; ++i) {
                const char* name = d->datasets[i].name;
                bool of_a_pool = false;
                for (uint32_t k = 0; k < d->npools; ++k) {
                    const size_t n = std::strlen(d->pools[k].name);
                    of_a_pool = of_a_pool || (std::strncmp(name, d->pools[k].name, n) == 0 &&
                                              (name[n] == '\0' || name[n] == '/' || name[n] == '@'));
                }
                assert(of_a_pool);
                if (i > 0) assert(std::strcmp(d->datasets[i - 1].name, name) < 0);
            }
            if (s.zfs.datasets <= BUDYK_MAX_ENTITIES) assert(d->ndatasets == s.zfs.datasets);
            std::printf("zfs: %u pool(s), %u dataset(s), ARC %llu of %llu\n", s.zfs.pools,
                        s.zfs.datasets, static_cast<unsigned long long>(s.zfs.arc_size),
                        static_cast<unsigned long long>(s.zfs.arc_max));
        } else {
            assert(s.zfs.pools == 0 && d->npools == 0 && ctx.baseline == 0);
            assert(s.zfs.datasets == 0 && d->ndatasets == 0);
            std::printf("zfs: not loaded\n");
        }
    }

    // 19. Jails: jail_get(2)'s walk, each listed by jid with a name and
    //     a path, as many as counted; the first read a baseline, the
    //     second a CPU % of the host's CPUs; the jailed processes no more
    //     than all of them. A budyk not root on a system that hides other
    //     users' processes is refused (the sums would be of what it may
    //     see). RACCT: none without a jail; with one, read (root, RACCT
    //     on: every jail's, each limit an amount or none), or why not
    //     (ENOSYS off, EPERM not root) and no jail has it. The jails
    //     against jls(8) and rctl(8) are tests/smoke/jails.sh's.
    {
        auto ctx = std::make_unique<budyk_jails_ctx_c>();
        std::memset(ctx.get(), 0, sizeof(*ctx));
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_sample_c s;
        std::memset(&s, 0, sizeof(s));
        s.timestamp_nanos = now_ns();
        const int rc = budyk_collect_jails_freebsd(ctx.get(), &s, d.get());
        if (rc == -EACCES) {
            assert(geteuid() != 0);
            std::printf("jails: other users' processes hidden from this user\n");
        } else {
            assert(rc == 0 && s.jails.present == 1 && ctx->baseline == 1);
            s.timestamp_nanos += 1000000000ULL;
            assert(budyk_collect_jails_freebsd(ctx.get(), &s, d.get()) == 0);
            assert(ctx->baseline == 0 && s.jails.present == 1);
            assert(s.jails.cpu_percent >= 0.0 && s.jails.cpu_percent <= 100.0);
            assert(s.jails.vnet <= s.jails.count);
            assert(d->njails == (s.jails.count < BUDYK_MAX_ENTITIES ? s.jails.count
                                                                    : BUDYK_MAX_ENTITIES));
            uint32_t procs = 0;
            for (uint32_t i = 0; i < d->njails; ++i) {
                const budyk_jail_c& x = d->jails[i];
                assert(x.jid > 0 && x.name[0] != '\0' && x.path[0] == '/');
                assert(x.cpu_percent >= 0.0 && x.cpu_percent <= 100.0);
                if (i > 0) assert(d->jails[i - 1].jid < x.jid);
                procs += x.processes;
            }
            assert(procs <= s.jails.processes);
            const int e = ctx->racct_errno;
            assert(d->njails > 0 || e == 0);
            int on = 0;
            size_t want = sizeof(on);
            if (sysctlbyname("kern.racct.enable", &on, &want, nullptr, 0) != 0) on = 0;
            if (d->njails > 0) {
                if (on == 0) assert(e == ENOSYS);
                else if (geteuid() != 0) assert(e == EPERM);
                else assert(e == 0);
            }
            for (uint32_t i = 0; i < d->njails; ++i) {
                const budyk_jail_c& x = d->jails[i];
                if (e != 0) assert(x.has_racct == 0);
                for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
                    assert(x.racct_limit[r] == BUDYK_RACCT_NO_LIMIT ||
                           x.racct_limit[r] <= static_cast<uint64_t>(INT64_MAX));
                }
            }
            std::printf("jails: RACCT %s\n", e == 0 ? (d->njails > 0 ? "read" : "(no jail)")
                                                    : std::strerror(e));
            budyk_sample_c all;
            std::memset(&all, 0, sizeof(all));
            assert(budyk_collect_proc_freebsd_ex(&all, nullptr) == 0);
            assert(s.jails.processes <= all.proc.total + 64);   // a few forked between the reads
            std::printf("jails: %u (%u VNET), %u processes, CPU %.1f%%\n", s.jails.count,
                        s.jails.vnet, s.jails.processes, s.jails.cpu_percent);
        }
        budyk_jails_ctx_free(ctx.get());
    }

    // 20. The helper that reads the VNET jails' traffic: root's only. As
    //     root (and a kernel with VNET) it starts, answers for a jail
    //     that is not there with no rate and no complaint, says who has
    //     gone when killed, and starts again. Neither its children nor
    //     itself is left a zombie (from FreeBSD 15.2 on, closing the
    //     process descriptor reaps nothing). The traffic of real jails
    //     is tests/smoke/jails.sh's.
    {
        const int mine = children_of(getpid());
        auto ctx = std::make_unique<budyk_jails_ctx_c>();
        std::memset(ctx.get(), 0, sizeof(*ctx));
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->njails = 1;
        d->jails[0].jid = 999999;
        d->jails[0].vnet = 0;
        assert(budyk_jail_net_start(nullptr) == -EINVAL);
        assert(budyk_jail_net_read(nullptr, d.get(), 100) == -EINVAL);
        assert(budyk_jail_net_read(ctx.get(), d.get(), 100) == 0);   // no VNET jail: none needed
        d->jails[0].vnet = 1;
        const int none = budyk_jail_net_read(ctx.get(), d.get(), 100);
        assert(none == (geteuid() != 0 ? -EPERM : -ESRCH));
        const int rc = budyk_jail_net_start(ctx.get());
        if (geteuid() != 0) {
            assert(rc == -EPERM && ctx->net_on == 0);
        } else if (rc != -ENOTSUP) {
            assert(rc == 0 && ctx->net_on == 1);
            assert(budyk_jail_net_start(ctx.get()) == -EBUSY);
            for (int i = 0; i < 3; ++i) {
                d->jails[0].has_net = 1;
                assert(budyk_jail_net_read(ctx.get(), d.get(), 5000) == 0);
                assert(d->jails[0].has_net == 0 && ctx->net_jail_errno == 0 && ctx->net_owed == 0);
            }
            pid_t helper = 0;
            assert(pdgetpid(ctx->net_pd, &helper) == 0 && helper > 0);
            assert(helper == ctx->net_pid);
            assert(children_of(helper) == 0);
            assert(children_of(getpid()) == mine + 1);
            assert(kill(helper, SIGKILL) == 0);
            const int gone = budyk_jail_net_read(ctx.get(), d.get(), 5000);
            assert(gone < 0 && gone != -ETIMEDOUT && ctx->net_on == 0);
            assert(children_of(getpid()) == mine);
            assert(budyk_jail_net_read(ctx.get(), d.get(), 100) == -ESRCH);
            assert(budyk_jail_net_start(ctx.get()) == 0);
            assert(budyk_jail_net_read(ctx.get(), d.get(), 5000) == 0);
        }
        std::printf("jails: traffic helper %s\n", rc == 0 ? "started" : std::strerror(-rc));
        budyk_jails_ctx_free(ctx.get());
        assert(ctx->net_on == 0);
        assert(children_of(getpid()) == mine);
    }

    std::printf("test_freebsd_collector: PASS\n");
    return 0;
}
