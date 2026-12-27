// SPDX-License-Identifier: BSD-3-Clause
#include "daemon/collect.h"

#include "core/clock.h"
#include "daemon/gpu_reader.h"
#include "daemon/zpool_reader.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace budyk {

namespace {

// Why the VNET jails have no traffic, logged when it changes, and the
// first of them whose own did not read.
void log_jails_net(CollectContext* ctx) {
    const budyk_jails_ctx_c& j = *ctx->jails;
    // A tick with no VNET jail to read says nothing, nor does it have
    // the reason said again when one is started anew.
    bool vnet = false;
    for (uint32_t i = 0; i < ctx->detail->njails && !vnet; ++i) vnet = ctx->detail->jails[i].vnet != 0;
    if (!vnet) return;
    const int e = j.net_errno;
    if (e == ETIMEDOUT) {
        // Taken a tick later: said once, not at each such tick.
        if (!ctx->jails_net_late) {
            std::fprintf(stderr, "budyk: the VNET jails' traffic took longer to read than a tick "
                                 "waits: it may be a tick late, or missing from one\n");
        }
        ctx->jails_net_late = true;
        return;
    }
    if (e != ctx->jails_net) {
        if (e == EPERM) {
            std::fprintf(stderr, "budyk: the VNET jails' traffic is root's to read (jail_attach: %s): "
                                 "none for them while budyk runs as another user\n", std::strerror(e));
        } else if (e == ESRCH) {
            std::fprintf(stderr, "budyk: no helper to read the VNET jails' traffic: none for them "
                                 "until budyk is started again\n");
        } else if (e != 0) {
            std::fprintf(stderr, "budyk: reading the VNET jails' traffic failed: %s\n", std::strerror(e));
        }
        ctx->jails_net = e;
    }
    if (j.net_jail_errno != 0 &&
        (j.net_jail_errno != ctx->jails_net_jail_errno || j.net_jail != ctx->jails_net_jail)) {
        std::fprintf(stderr, "budyk: the traffic of the jail with jid %u does not read: %s\n",
                     j.net_jail, std::strerror(j.net_jail_errno));
        ctx->jails_net_jail_errno = j.net_jail_errno;
        ctx->jails_net_jail       = j.net_jail;
    }
}

} // namespace

void collect_one(Sample* s, CollectContext* ctx, const MetricSet& set) {
    budyk_sample_c c{};
    c.timestamp_nanos = s->timestamp_nanos;
    const uint64_t mono = ctx->mono_now_ns;

    const uint32_t lists = set.detail & kDetailAll;
    uint32_t want = set.groups | kGroupsMinimal;
    if ((lists & kDetailDisks)      != 0) want |= kGroupDisk;
    if ((lists & kDetailInterfaces) != 0) want |= kGroupNet;
    if ((lists & kDetailMounts)     != 0) want |= kGroupFs;
    if ((lists & kDetailProcesses)  != 0) want |= kGroupProc;
    if ((lists & kDetailPools)      != 0) want |= kGroupZfs;
    if ((lists & kDetailJails)      != 0) want |= kGroupJails;
    if ((lists & kDetailDatasets)   != 0) want |= kGroupZfs;
    if ((lists & kDetailGpus)       != 0) want |= kGroupGpu;
    if ((lists & (kDetailZpools | kDetailVdevs | kDetailSpaces)) != 0) want |= kGroupZpool;
    // tcp, udp and icmp come from one read.
    constexpr uint32_t kNetstat = kGroupTcp | kGroupUdp | kGroupIcmp;
    if ((want & kNetstat) != 0) want |= kNetstat;

    budyk_detail_c* d = ctx->detail.get();
    d->ncores = d->ndisks = d->nifaces = d->nmounts = d->nprocs = d->npools = d->njails = 0;
    d->ndatasets = d->ngpus = d->nzpools = d->nvdevs = d->nspaces = 0;
    auto list = [&](uint32_t bit) { return (lists & bit) != 0 ? d : nullptr; };
    // The zfs collector fills both of its lists, or neither: the one not
    // asked for is emptied below.
    budyk_detail_c* zfs_lists = list(kDetailPools | kDetailDatasets);
    auto wants = [&](uint32_t group) { return (want & group) != 0; };
    // A collector that fails (-errno) leaves its groups zeroed: they are
    // not collected on this tick, rather than zeros read as a reading
    // (proc.total = 0 when kern.proc.proc failed in a fork storm).
    // Logged when it starts failing, with the reason, not on every tick.
    uint32_t failed = 0;
    auto run = [&failed, ctx](uint32_t groups, int rc) {
        if (rc >= 0) return;
        if ((ctx->failed & groups) == 0) {
            std::fprintf(stderr, "budyk: collecting %s failed: %s; left out until it reads again\n",
                         metric_group_name(groups & (0u - groups)), std::strerror(-rc));
        }
        failed |= groups;
    };

    // The VNET jails' counters are read with the list only: a rate since
    // an older read than the last tick's is not this interval's.
    if ((ctx->last_detail & kDetailJails) == 0) budyk_jails_net_forget(ctx->jails.get());

#if defined(BUDYK_LINUX)
    run(kGroupCpu, budyk_collect_cpu_linux_ex(&ctx->cpu, &c, list(kDetailCores)));
    run(kGroupMem | kGroupSwap, budyk_collect_memory_linux(&c));
    run(kGroupUptime, budyk_collect_uptime_linux(&c));
    run(kGroupLoad,   budyk_collect_load_linux(&c));
    if (wants(kGroupDisk))    run(kGroupDisk, budyk_collect_disk_linux_ex(&ctx->disk, &c, list(kDetailDisks)));
    if (wants(kGroupNet))     run(kGroupNet,  budyk_collect_network_linux_ex(&ctx->net, &c, list(kDetailInterfaces)));
    if (wants(kGroupProc))    run(kGroupProc, budyk_collect_proc_linux_ex(&c, list(kDetailProcesses)));
    if (wants(kGroupEntropy)) run(kGroupEntropy, budyk_collect_entropy_linux(&c));
    if (wants(kGroupSelf))    run(kGroupSelf,    budyk_collect_self_linux(&c));
    if (wants(kGroupThermal)) run(kGroupThermal, budyk_collect_thermal_linux(&c));
    if (wants(kGroupTcp))     run(kNetstat,      budyk_collect_netstat_linux(&ctx->netstat, &c));
    if (wants(kGroupFs))      run(kGroupFs,      budyk_collect_fs_linux_ex(&c, list(kDetailMounts)));
    if (wants(kGroupClock))   run(kGroupClock,   budyk_collect_clock_linux(&c));
    // After cpu and mem: their host totals are the cgroup's ceiling.
    if (wants(kGroupCgroup))  run(kGroupCgroup,  budyk_collect_cgroup_linux(&ctx->cgroup, &c));
    if (wants(kGroupZfs))     run(kGroupZfs,     budyk_collect_zfs_linux(ctx->zfs.get(), &c, zfs_lists));
    if (wants(kGroupJails))   run(kGroupJails,   budyk_collect_jails_linux(ctx->jails.get(), &c, list(kDetailJails)));
#elif defined(BUDYK_FREEBSD)
    run(kGroupCpu, budyk_collect_cpu_freebsd_ex(&ctx->cpu, &c, list(kDetailCores)));
    run(kGroupMem | kGroupSwap, budyk_collect_memory_freebsd(&c));
    run(kGroupUptime, budyk_collect_uptime_freebsd(&c));
    run(kGroupLoad,   budyk_collect_load_freebsd(&c));
    if (wants(kGroupDisk))    run(kGroupDisk, budyk_collect_disk_freebsd_ex(&ctx->disk, &c, list(kDetailDisks)));
    if (wants(kGroupNet))     run(kGroupNet,  budyk_collect_network_freebsd_ex(&ctx->net, &c, list(kDetailInterfaces)));
    if (wants(kGroupProc))    run(kGroupProc, budyk_collect_proc_freebsd_ex(&c, list(kDetailProcesses)));
    if (wants(kGroupEntropy)) run(kGroupEntropy, budyk_collect_entropy_freebsd(&c));
    if (wants(kGroupSelf))    run(kGroupSelf,    budyk_collect_self_freebsd(&c));
    if (wants(kGroupThermal)) run(kGroupThermal, budyk_collect_thermal_freebsd(&c));
    if (wants(kGroupTcp))     run(kNetstat,      budyk_collect_netstat_freebsd(&ctx->netstat, &c));
    if (wants(kGroupFs))      run(kGroupFs,      budyk_collect_fs_freebsd_ex(&c, list(kDetailMounts)));
    if (wants(kGroupClock))   run(kGroupClock,   budyk_collect_clock_freebsd(&c));
    if (wants(kGroupZfs))     run(kGroupZfs,     budyk_collect_zfs_freebsd(ctx->zfs.get(), &c, zfs_lists));
    if (wants(kGroupJails))   run(kGroupJails,   budyk_collect_jails_freebsd(ctx->jails.get(), &c, list(kDetailJails)));
#else
    (void)list;
    (void)wants;
    (void)run;
    (void)zfs_lists;
#endif

    // The GPUs: what the reader's last run of nvidia-smi read, taken
    // without waiting. It logs why it fails itself.
    bool gpu_waiting = false;
    if (wants(kGroupGpu) && ctx->gpu != nullptr) {
        const GpuReader::Result r = ctx->gpu->take(mono != 0 ? mono : now_monotonic_ns(), &c.gpu,
                                                   list(kDetailGpus));
        gpu_waiting = r == GpuReader::Result::Waiting;
        if (r == GpuReader::Result::Failed) failed |= kGroupGpu;
    }
    // The ZFS pools as zpool(8) reads them, in the same way.
    ZpoolStats zpool{};
    bool zpool_waiting = false;
    if (wants(kGroupZpool) && ctx->zpool != nullptr) {
        const ZpoolReader::Result r = ctx->zpool->take(mono != 0 ? mono : now_monotonic_ns(), &zpool,
                                                       list(kDetailZpools), list(kDetailVdevs),
                                                       list(kDetailSpaces));
        zpool_waiting = r == ZpoolReader::Result::Waiting;
        if (r == ZpoolReader::Result::Failed) failed |= kGroupZpool;
    }

    // More devices than a list holds, or than the totals follow: the
    // rest are left out. Logged when it starts, not on every tick. A
    // check that did not run (its group or list not read at this level,
    // its collector failed) keeps what it last found: it was cleared, so
    // the message came again each time the level rose.
    uint32_t cut = 0, checked = 0;
    auto cut_short = [&cut, &checked, ctx](uint32_t bit, bool over, uint32_t have,
                                           uint32_t kept, const char* what, const char* where) {
        checked |= bit;
        if (!over) return;
        if ((ctx->cut & bit) == 0) {
            std::fprintf(stderr, "budyk: %u %s: %s the first %u\n", have, what, where, kept);
        }
        cut |= bit;
    };
    if ((failed & kGroupDisk) == 0 && wants(kGroupDisk)) {
        cut_short(kCutDiskTotals, c.disk.device_count > ctx->disk.ndev, c.disk.device_count,
                  ctx->disk.ndev, "disks", "the disk totals follow");
        if (list(kDetailDisks) != nullptr) {
            cut_short(kDetailDisks, c.disk.device_count > d->ndisks,
                      c.disk.device_count, d->ndisks, "disks", "disk.devices lists");
        }
    }
    if ((failed & kGroupNet) == 0 && wants(kGroupNet)) {
        cut_short(kCutNetTotals, c.net.interface_count > ctx->net.ndev, c.net.interface_count,
                  ctx->net.ndev, "network interfaces", "the network totals follow");
        if (list(kDetailInterfaces) != nullptr) {
            cut_short(kDetailInterfaces, c.net.interface_count > d->nifaces,
                      c.net.interface_count, d->nifaces, "network interfaces",
                      "net.interfaces lists");
        }
    }
    if ((failed & kGroupFs) == 0 && wants(kGroupFs) && list(kDetailMounts) != nullptr) {
        cut_short(kDetailMounts, c.fs.count > d->nmounts,
                  c.fs.count, d->nmounts, "filesystems", "fs.mounts lists");
    }
    if ((failed & kGroupCpu) == 0 && list(kDetailCores) != nullptr) {
        cut_short(kDetailCores, c.cpu.count > d->ncores, c.cpu.count, d->ncores,
                  "CPUs", "cpu.cores lists");
    }
    // Mount points budyk cannot reach (EACCES as the service user: a
    // mount under /root or a 0700 home) are not in fs, and were skipped
    // in silence; logged when their number changes.
    if ((failed & kGroupFs) == 0 && wants(kGroupFs) && c.fs.unreadable != ctx->fs_unreadable) {
        if (c.fs.unreadable > 0) {
            std::fprintf(stderr,
                "budyk: %u mount point(s) budyk cannot reach (Permission denied): not in fs; "
                "run it as root or give it search access to the directories above them\n",
                c.fs.unreadable);
        } else {
            std::fprintf(stderr, "budyk: every mount point is reachable again\n");
        }
        ctx->fs_unreadable = c.fs.unreadable;
    }
    // Past BUDYK_MAX_TRACKED_PROCS a process has no CPU time kept, so no
    // CPU rate: proc.top by CPU leaves it out. Said like the other caps
    // (it was the one cut without a word).
    if ((failed & kGroupProc) == 0 && wants(kGroupProc) && list(kDetailProcesses) != nullptr) {
        cut_short(kDetailProcesses, c.proc.total > BUDYK_MAX_TRACKED_PROCS, c.proc.total,
                  BUDYK_MAX_TRACKED_PROCS, "processes", "proc.top ranks by CPU");
    }
    if ((failed & kGroupZfs) == 0 && wants(kGroupZfs)) {
        if (list(kDetailPools) != nullptr) {
            cut_short(kDetailPools, c.zfs.pools > d->npools, c.zfs.pools, d->npools,
                      "ZFS pools", "zfs.pools lists");
        }
        const uint32_t counted = ctx->zfs->nds[ctx->zfs->ds_cur];
        cut_short(kCutDatasetTotals, c.zfs.datasets > counted, c.zfs.datasets, counted,
                  "ZFS datasets", "the datasets' I/O totals follow");
        if (list(kDetailDatasets) != nullptr) {
            cut_short(kDetailDatasets, c.zfs.datasets > d->ndatasets, c.zfs.datasets,
                      d->ndatasets, "ZFS datasets", "zfs.datasets lists");
        }
    }
    if ((failed & kGroupJails) == 0 && wants(kGroupJails) && list(kDetailJails) != nullptr) {
        cut_short(kDetailJails, c.jails.count > d->njails, c.jails.count, d->njails,
                  "jails", "jails.list lists");
        // Why the jails have no RACCT, logged when it changes; a read
        // with no jail to read it for says nothing.
        const int e = ctx->jails->racct_errno;
        if (d->njails > 0 && e != ctx->jails_racct) {
            if (e == ENOSYS) {
                std::fprintf(stderr, "budyk: the jails' RACCT is off: no usage or limits for them "
                                     "(kern.racct.enable=1 in /boot/loader.conf turns it on at the next boot)\n");
            } else if (e == EPERM) {
                std::fprintf(stderr, "budyk: the jails' RACCT is root's (rctl: %s): no usage or limits "
                                     "for them while budyk runs as another user\n", std::strerror(e));
            } else if (e != 0) {
                std::fprintf(stderr, "budyk: reading the jails' RACCT failed: %s; no usage or limits "
                                     "for them until it reads again\n", std::strerror(e));
            } else {
                std::fprintf(stderr, "budyk: the jails' RACCT reads again\n");
            }
            ctx->jails_racct = e;
        }
        log_jails_net(ctx);
    }
    ctx->cut = (ctx->cut & ~checked) | cut;

    // Copy the C-shim back into the C++ Sample (same field names, scalar
    // types match by construction in core/sample_c.h).
    s->cpu.total_percent      = c.cpu.total_percent;
    s->cpu.count              = c.cpu.count;
    s->cpu.user_percent       = c.cpu.user_percent;
    s->cpu.system_percent     = c.cpu.system_percent;
    s->cpu.iowait_percent     = c.cpu.iowait_percent;
    s->cpu.irq_percent        = c.cpu.irq_percent;
    s->cpu.steal_percent      = c.cpu.steal_percent;
    s->cpu.idle_percent       = c.cpu.idle_percent;
    s->mem.total              = c.mem.total;
    s->mem.available          = c.mem.available;
    s->mem.available_percent  = c.mem.available_percent;
    s->swap.total             = c.swap.total;
    s->swap.used              = c.swap.used;
    s->swap.used_percent      = c.swap.used_percent;
    s->load.avg_1m            = c.load.avg_1m;
    s->load.avg_5m            = c.load.avg_5m;
    s->load.avg_15m           = c.load.avg_15m;
    s->disk.read_bytes_per_sec  = c.disk.read_bytes_per_sec;
    s->disk.write_bytes_per_sec = c.disk.write_bytes_per_sec;
    s->disk.device_count        = c.disk.device_count;
    s->net.rx_bytes_per_sec     = c.net.rx_bytes_per_sec;
    s->net.tx_bytes_per_sec     = c.net.tx_bytes_per_sec;
    s->net.interface_count      = c.net.interface_count;
    s->proc.total              = c.proc.total;
    s->proc.running            = c.proc.running;
    s->proc.sleeping           = c.proc.sleeping;
    s->proc.blocked            = c.proc.blocked;
    s->proc.stopped            = c.proc.stopped;
    s->proc.zombie             = c.proc.zombie;
    s->proc.threads            = c.proc.threads;
    s->entropy.available_bits  = c.entropy.available_bits;
    s->entropy.present         = (c.entropy.present != 0);
    s->self_.rss_bytes          = c.self_.rss_bytes;
    s->self_.peak_rss_bytes     = c.self_.peak_rss_bytes;
    s->self_.cpu_user_seconds   = c.self_.cpu_user_seconds;
    s->self_.cpu_system_seconds = c.self_.cpu_system_seconds;
    s->thermal.max_celsius      = c.thermal.max_celsius;
    s->thermal.sensor_count     = c.thermal.sensor_count;
    s->thermal.present          = (c.thermal.present != 0);
    s->tcp.established           = c.tcp.established;
    s->tcp.time_wait             = c.tcp.time_wait;
    s->tcp.active_opens_per_sec  = c.tcp.active_opens_per_sec;
    s->tcp.passive_opens_per_sec = c.tcp.passive_opens_per_sec;
    s->tcp.retransmits_per_sec   = c.tcp.retransmits_per_sec;
    s->tcp.in_segments_per_sec   = c.tcp.in_segments_per_sec;
    s->tcp.out_segments_per_sec  = c.tcp.out_segments_per_sec;
    s->tcp.in_errors_per_sec     = c.tcp.in_errors_per_sec;
    s->tcp.present               = (c.tcp.present != 0);
    s->udp.in_datagrams_per_sec  = c.udp.in_datagrams_per_sec;
    s->udp.out_datagrams_per_sec = c.udp.out_datagrams_per_sec;
    s->udp.no_port_per_sec       = c.udp.no_port_per_sec;
    s->udp.in_errors_per_sec     = c.udp.in_errors_per_sec;
    s->udp.present               = (c.udp.present != 0);
    s->icmp.in_msgs_per_sec          = c.icmp.in_msgs_per_sec;
    s->icmp.out_msgs_per_sec         = c.icmp.out_msgs_per_sec;
    s->icmp.in_errors_per_sec        = c.icmp.in_errors_per_sec;
    s->icmp.in_dest_unreachs_per_sec = c.icmp.in_dest_unreachs_per_sec;
    s->icmp.present                  = (c.icmp.present != 0);
    s->fs.count                   = c.fs.count;
    s->fs.max_used_percent        = c.fs.max_used_percent;
    s->fs.max_inodes_used_percent = c.fs.max_inodes_used_percent;
    s->fs.present                 = (c.fs.present != 0);
    s->clock.offset_ms    = c.clock.offset_ms;
    s->clock.max_error_ms = c.clock.max_error_ms;
    s->clock.synced       = (c.clock.synced != 0);
    s->clock.present      = (c.clock.present != 0);
    s->cgroup.memory_limit             = c.cgroup.memory_limit;
    s->cgroup.memory_used              = c.cgroup.memory_used;
    s->cgroup.memory_available         = c.cgroup.memory_available;
    s->cgroup.memory_available_percent = c.cgroup.memory_available_percent;
    s->cgroup.cpu_limit                = c.cgroup.cpu_limit;
    s->cgroup.cpu_percent              = c.cgroup.cpu_percent;
    s->cgroup.cpu_throttled_percent    = c.cgroup.cpu_throttled_percent;
    s->cgroup.oom_kills                = c.cgroup.oom_kills;
    s->cgroup.memory_limited           = (c.cgroup.memory_limited != 0);
    s->cgroup.cpu_limited              = (c.cgroup.cpu_limited != 0);
    s->cgroup.present                  = (c.cgroup.present != 0);
    s->zfs.arc_size           = c.zfs.arc_size;
    s->zfs.arc_target         = c.zfs.arc_target;
    s->zfs.arc_min            = c.zfs.arc_min;
    s->zfs.arc_max            = c.zfs.arc_max;
    s->zfs.arc_hits_per_sec   = c.zfs.arc_hits_per_sec;
    s->zfs.arc_misses_per_sec = c.zfs.arc_misses_per_sec;
    s->zfs.arc_hit_percent    = c.zfs.arc_hit_percent;
    s->zfs.l2_size            = c.zfs.l2_size;
    s->zfs.l2_hits_per_sec    = c.zfs.l2_hits_per_sec;
    s->zfs.l2_misses_per_sec  = c.zfs.l2_misses_per_sec;
    s->zfs.pools              = c.zfs.pools;
    s->zfs.pools_unhealthy    = c.zfs.pools_unhealthy;
    s->zfs.datasets            = c.zfs.datasets;
    s->zfs.read_bytes_per_sec  = c.zfs.read_bytes_per_sec;
    s->zfs.write_bytes_per_sec = c.zfs.write_bytes_per_sec;
    s->zfs.reads_per_sec       = c.zfs.reads_per_sec;
    s->zfs.writes_per_sec      = c.zfs.writes_per_sec;
    s->zfs.arc_data_size             = c.zfs.arc_data_size;
    s->zfs.arc_metadata_size         = c.zfs.arc_metadata_size;
    s->zfs.arc_compress_ratio        = c.zfs.arc_compress_ratio;
    s->zfs.arc_demand_hits_per_sec   = c.zfs.arc_demand_hits_per_sec;
    s->zfs.arc_demand_misses_per_sec = c.zfs.arc_demand_misses_per_sec;
    s->zfs.arc_demand_hit_percent    = c.zfs.arc_demand_hit_percent;
    s->zfs.arc_throttles_per_sec     = c.zfs.arc_throttles_per_sec;
    s->zfs.l2_device_size            = c.zfs.l2_device_size;
    s->zfs.l2_read_bytes_per_sec     = c.zfs.l2_read_bytes_per_sec;
    s->zfs.l2_write_bytes_per_sec    = c.zfs.l2_write_bytes_per_sec;
    s->zfs.l2_errors                 = c.zfs.l2_errors;
    s->zfs.present            = (c.zfs.present != 0);
    s->jails.count            = c.jails.count;
    s->jails.vnet             = c.jails.vnet;
    s->jails.processes        = c.jails.processes;
    s->jails.cpu_percent      = c.jails.cpu_percent;
    s->jails.rss_bytes        = c.jails.rss_bytes;
    s->jails.present          = (c.jails.present != 0);
    s->gpu.count              = c.gpu.count;
    s->gpu.max_util_percent   = c.gpu.max_util_percent;
    s->gpu.max_memory_percent = c.gpu.max_memory_percent;
    s->gpu.max_celsius        = c.gpu.max_celsius;
    s->gpu.power_watts        = c.gpu.power_watts;
    s->gpu.memory_total       = c.gpu.memory_total;
    s->gpu.memory_used        = c.gpu.memory_used;
    s->gpu.present            = (c.gpu.present != 0);
    s->zpool                  = zpool;
    s->uptime_seconds         = c.uptime_seconds;

    constexpr uint32_t kRateGroups = kGroupCpu | kGroupDisk | kGroupNet | kNetstat | kGroupCgroup |
                                     kGroupZfs | kGroupJails;
    constexpr uint32_t kRateLists  = kDetailCores | kDetailDisks | kDetailInterfaces |
                                     kDetailProcesses;
    // A list goes with its group's collector.
    uint32_t failed_lists = 0;
    if ((failed & kGroupCpu)  != 0) failed_lists |= kDetailCores;
    if ((failed & kGroupDisk) != 0) failed_lists |= kDetailDisks;
    if ((failed & kGroupNet)  != 0) failed_lists |= kDetailInterfaces;
    if ((failed & kGroupFs)   != 0) failed_lists |= kDetailMounts;
    if ((failed & kGroupProc) != 0) failed_lists |= kDetailProcesses;
    if ((failed & kGroupZfs)  != 0) failed_lists |= kDetailPools | kDetailDatasets;
    if ((failed & kGroupJails) != 0) failed_lists |= kDetailJails;
    if ((failed & kGroupGpu)  != 0) failed_lists |= kDetailGpus;
    if ((failed & kGroupZpool) != 0) failed_lists |= kDetailZpools | kDetailVdevs | kDetailSpaces;
    // The pools were read, the datasets not: zfs failed, or is not asked.
    if (ctx->zpool != nullptr && !zpool_waiting && !zpool.datasets_read) failed_lists |= kDetailSpaces;
    const uint32_t read       = want & ~failed;
    const uint32_t read_lists = lists & ~failed_lists;
    uint32_t have       = read & ~(kRateGroups & ~ctx->last_groups);
    uint32_t have_lists = read_lists & ~(kRateLists & ~ctx->last_detail);
    // The collectors divide a counter's change by the wall-clock interval
    // since their previous read: across a clock step (an NTP step at boot,
    // a VM resumed from a snapshot, `date -s`) that interval is not the
    // time that passed, and the rates read as zero or diluted, stored as
    // a reading. When the wall clock and the monotonic clock disagree
    // about the interval by more than a second, the rates of this tick
    // are a baseline, as a first read's.
    if (mono != 0 && ctx->last_wall_ns != 0 && ctx->last_mono_ns != 0 && mono > ctx->last_mono_ns) {
        const uint64_t mono_dt = mono - ctx->last_mono_ns;
        const uint64_t wall_dt = s->timestamp_nanos > ctx->last_wall_ns
                               ? s->timestamp_nanos - ctx->last_wall_ns : 0;
        const uint64_t off = mono_dt > wall_dt ? mono_dt - wall_dt : wall_dt - mono_dt;
        if (wall_dt == 0 || off > 1000000000ULL) {
            have       &= ~kRateGroups;
            have_lists &= ~kRateLists;
        }
    }
    // A core taken offline or back since the previous read: the kernel's
    // aggregate idle and iowait of a core change counters with it, and
    // the tick read iowait 330 % (budyk_cpu_ctx_c::baseline).
    if (ctx->cpu.baseline != 0) {
        have       &= ~kGroupCpu;
        have_lists &= ~kDetailCores;
    }
    // The first read of a cgroup, or of another one budyk moved to.
    if (ctx->cgroup.baseline != 0) have &= ~kGroupCgroup;
    // The first read of the ARC's counters, or after they started over.
    if (ctx->zfs->baseline != 0) have &= ~kGroupZfs;
    // The pools have no rate, but they are reached through the zfs group
    // (zfs.pools): while it is a baseline, so is the list. The datasets'
    // rates are the group's: their counters are kept whenever it is read,
    // so their list is a baseline when the group is, not when the list
    // was not read last time.
    if ((have & kGroupZfs) == 0) have_lists &= ~(kDetailPools | kDetailDatasets);
    // The jails' first read, a baseline of their CPU times; the list goes
    // with the group, as the pools do.
    if (ctx->jails->baseline != 0) have &= ~kGroupJails;
    if ((have & kGroupJails) == 0) have_lists &= ~kDetailJails;
    // No run of nvidia-smi has ended yet, or none in time for this tick;
    // of zpool, not the two its rates need.
    if (gpu_waiting) have &= ~kGroupGpu;
    if ((have & kGroupGpu) == 0) have_lists &= ~kDetailGpus;
    if (zpool_waiting) have &= ~kGroupZpool;
    if ((have & kGroupZpool) == 0) have_lists &= ~(kDetailZpools | kDetailVdevs | kDetailSpaces);
    ctx->last_wall_ns = s->timestamp_nanos;
    ctx->last_mono_ns = mono;
    ctx->last_groups = read;
    ctx->last_detail = read_lists;
    ctx->failed      = failed;

    s->groups = kGroupsAll;
    clear_groups(s, kGroupsAll & ~have);
    s->baseline = read & ~have;
    if ((have_lists & kDetailCores)      == 0) d->ncores  = 0;
    if ((have_lists & kDetailDisks)      == 0) d->ndisks  = 0;
    if ((have_lists & kDetailInterfaces) == 0) d->nifaces = 0;
    if ((have_lists & kDetailMounts)     == 0) d->nmounts = 0;
    if ((have_lists & kDetailProcesses)  == 0) d->nprocs  = 0;
    if ((have_lists & kDetailPools)      == 0) d->npools  = 0;
    if ((have_lists & kDetailJails)      == 0) d->njails  = 0;
    if ((have_lists & kDetailDatasets)   == 0) d->ndatasets = 0;
    if ((have_lists & kDetailGpus)       == 0) d->ngpus     = 0;
    if ((have_lists & kDetailZpools)     == 0) d->nzpools   = 0;
    if ((have_lists & kDetailVdevs)      == 0) d->nvdevs    = 0;
    if ((have_lists & kDetailSpaces)     == 0) d->nspaces   = 0;
    d->collected = have_lists;
    d->baseline  = read_lists & ~have_lists;
}

void start_jail_traffic(CollectContext* ctx) {
#if defined(BUDYK_FREEBSD)
    const int rc = budyk_jail_net_start(ctx->jails.get());
    // Not root, or a kernel without VNET: said when a VNET jail is there.
    if (rc != 0 && rc != -EPERM && rc != -ENOTSUP) {
        std::fprintf(stderr, "budyk serve: cannot start the helper that reads the VNET jails' "
                             "traffic: %s; none for them\n", std::strerror(-rc));
    }
#else
    (void)ctx;
#endif
}

void stop_jail_traffic(CollectContext* ctx) {
#if defined(BUDYK_FREEBSD)
    budyk_jail_net_stop(ctx->jails.get());
#else
    (void)ctx;
#endif
}

int set_host_root(const char* root, std::string* why) {
    std::string r = root != nullptr ? root : "";
    while (!r.empty() && r.back() == '/') r.pop_back();
#if defined(BUDYK_LINUX)
    if (r.empty()) {
        budyk_linux_set_host_root(nullptr);
        return 0;
    }
    const std::string table = r + "/proc/1/mountinfo";
    FILE* f = std::fopen(table.c_str(), "re");
    if (f == nullptr) {
        const int e = errno;
        *why = "cannot read " + table + ": " + std::strerror(e);
        return -e;
    }
    std::fclose(f);
    budyk_linux_set_host_root(r.c_str());
    return 0;
#else
    if (r.empty()) return 0;
    *why = "the host's filesystems from a container are read on Linux only";
    return -ENOTSUP;
#endif
}

} // namespace budyk
