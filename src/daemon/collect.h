// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "core/metric_set.h"
#include "core/sample.h"
#include "core/sample_c.h"

#include <memory>
#include <string>

namespace budyk {

class GpuReader;
class ZpoolReader;

/// CollectContext::cut bits besides the MetricDetail ones: the disk and
/// the network totals followed BUDYK_MAX_COUNTED devices, the ZFS
/// datasets' I/O totals as many datasets, and there were more.
constexpr uint32_t kCutDiskTotals    = 1u << 16;
constexpr uint32_t kCutNetTotals     = 1u << 17;
constexpr uint32_t kCutDatasetTotals = 1u << 18;

/// What the stateful collectors (rates from counter deltas) keep across
/// ticks. Zero-initialise it before the first tick.
struct CollectContext {
    budyk_cpu_ctx_c     cpu{};
    budyk_disk_ctx_c    disk{};
    budyk_net_ctx_c     net{};
    budyk_netstat_ctx_c netstat{};
    budyk_cgroup_ctx_c  cgroup{};
    /// The ARC's and each dataset's previous counters (~80 KB, hence the
    /// heap).
    std::unique_ptr<budyk_zfs_ctx_c> zfs{new budyk_zfs_ctx_c()};
    /// The jailed processes' previous CPU times (allocated as they come).
    struct JailsCtxFree {
        void operator()(budyk_jails_ctx_c* c) const {
            budyk_jails_ctx_free(c);
            delete c;
        }
    };
    std::unique_ptr<budyk_jails_ctx_c, JailsCtxFree> jails{new budyk_jails_ctx_c()};
    /// What reads the GPUs (`collection.gpu`); null: off, and the group is
    /// there with present false. The caller's.
    GpuReader* gpu = nullptr;
    /// What reads the pools (`collection.zpool`), in the same way.
    ZpoolReader* zpool = nullptr;
    /// Each core, disk, interface and filesystem, and their previous
    /// counters (~1 MB, hence the heap).
    std::unique_ptr<budyk_detail_c> detail{new budyk_detail_c()};
    /// The groups and lists read on the previous tick (MetricGroup /
    /// MetricDetail bits). A rate is the change between two reads in a
    /// row; one not read then has only a baseline now.
    uint32_t last_groups = 0;
    uint32_t last_detail = 0;
    /// The groups whose collector failed on the last call: not in
    /// s->groups, and a baseline when they read again.
    uint32_t failed = 0;
    /// The previous read's wall and monotonic clocks: a rate is a change
    /// over the wall-clock interval, so a tick across a clock step (an
    /// NTP step at boot, a VM resumed from a snapshot, `date -s`) reads
    /// its rates as a baseline, not as a reading.
    uint64_t last_wall_ns = 0;
    uint64_t last_mono_ns = 0;
    /// The caller's monotonic clock at this tick (now_monotonic_ns()),
    /// set before each collect_one(); 0 (a test with synthetic
    /// timestamps) skips the check.
    uint64_t mono_now_ns = 0;
    /// Mount points the filesystem collector could not reach last time
    /// (budyk_fs_c::unreadable), logged when the count changes.
    uint32_t fs_unreadable = 0;
    /// Why the jails had no RACCT when last logged
    /// (budyk_jails_ctx_c::racct_errno), logged when it changes.
    int jails_racct = 0;
    /// The same for the VNET jails' traffic (budyk_jails_ctx_c::net_errno;
    /// ETIMEDOUT, a reply taken a tick later, is said once, in
    /// jails_net_late), and the jail whose own did not read.
    int      jails_net       = 0;
    bool     jails_net_late  = false;
    int      jails_net_jail_errno = 0;
    uint32_t jails_net_jail  = 0;
    /// What was cut short when last checked, logged when it starts: a
    /// list holds BUDYK_MAX_ENTITIES, the totals follow BUDYK_MAX_COUNTED
    /// devices of each kind (bits: kCutDiskTotals, kCutNetTotals,
    /// kCutDatasetTotals, and the MetricDetail bit of the list). A call that does not read a list or
    /// a group leaves its bit as it was.
    uint32_t cut = 0;
};

/// One collection tick: runs the platform collectors (plain C, chosen by
/// BUDYK_LINUX / BUDYK_FREEBSD) that `set` asks for, plus those of the
/// minimal set, into the C-shim sample and copies the result into `s`;
/// ctx->detail gets the lists `set` asks for. A list brings its group.
///
/// s->groups and ctx->detail->collected then say what this tick has:
/// what was read (file_watch is the serve loop's to add; a collector that
/// failed is left out, logged when it starts failing), and not the rates
/// read for the first time in a row: cpu, disk, net, tcp, udp, icmp and the
/// cores, disks, interfaces and processes lists, whose first read is a
/// baseline (on the first tick, or after a level that did not read them).
/// A group the
/// sample lacks is zeroed (clear_groups), a list it lacks is empty;
/// s->baseline and ctx->detail->baseline name those first reads.
void collect_one(Sample* s, CollectContext* ctx, const MetricSet& set = MetricSet{});

/// Starts the VNET jails' traffic helper (budyk_jail_net_start(),
/// FreeBSD as root) into `ctx`, before the config is read and a thread
/// started: it has a copy of the memory it is forked from. Nothing where
/// there is none to start; one that fails is said on stderr.
void start_jail_traffic(CollectContext* ctx);
/// Ends it: no level reads jails.list.
void stop_jail_traffic(CollectContext* ctx);

/// collection.host_root / `serve --host-root`: the host's filesystems,
/// from a container that has the host's root directory mounted at `root`
/// (budyk_linux_set_host_root()). 0; or -errno with `*why` saying what
/// failed, and the filesystems stay budyk's own: the host's mount table,
/// `<root>/proc/1/mountinfo`, does not read (the volume is not mounted,
/// a typo), or -ENOTSUP off Linux. An empty `root`, or "/", is none.
int set_host_root(const char* root, std::string* why);

} // namespace budyk
