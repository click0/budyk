// SPDX-License-Identifier: BSD-3-Clause
#include "core/sample.h"
#include "core/sample_c.h"

namespace budyk {

void clear_groups(Sample* s, uint32_t groups) {
    if (s == nullptr) return;
    if ((groups & kGroupCpu)       != 0) s->cpu        = CpuStats{};
    if ((groups & kGroupMem)       != 0) s->mem        = MemStats{};
    if ((groups & kGroupSwap)      != 0) s->swap       = SwapStats{};
    if ((groups & kGroupLoad)      != 0) s->load       = LoadStats{};
    if ((groups & kGroupDisk)      != 0) s->disk       = DiskStats{};
    if ((groups & kGroupNet)       != 0) s->net        = NetStats{};
    if ((groups & kGroupProc)      != 0) s->proc       = ProcessStats{};
    if ((groups & kGroupEntropy)   != 0) s->entropy    = EntropyStats{};
    if ((groups & kGroupSelf)      != 0) s->self_      = SelfStats{};
    if ((groups & kGroupThermal)   != 0) s->thermal    = ThermalStats{};
    if ((groups & kGroupFileWatch) != 0) s->file_watch = FileWatchSample{};
    if ((groups & kGroupUptime)    != 0) s->uptime_seconds = 0.0;
    if ((groups & kGroupTcp)       != 0) s->tcp        = TcpStats{};
    if ((groups & kGroupUdp)       != 0) s->udp        = UdpStats{};
    if ((groups & kGroupIcmp)      != 0) s->icmp       = IcmpStats{};
    if ((groups & kGroupFs)        != 0) s->fs         = FsStats{};
    if ((groups & kGroupClock)     != 0) s->clock      = ClockStats{};
    if ((groups & kGroupCgroup)    != 0) s->cgroup     = CgroupStats{};
    if ((groups & kGroupZfs)       != 0) s->zfs        = ZfsStats{};
    if ((groups & kGroupJails)     != 0) s->jails      = JailsStats{};
    if ((groups & kGroupGpu)       != 0) s->gpu        = GpuStats{};
    if ((groups & kGroupZpool)     != 0) s->zpool      = ZpoolStats{};
    s->groups &= ~groups;
}

void copy_groups(Sample* dst, const Sample& src, uint32_t groups) {
    if (dst == nullptr) return;
    if ((groups & kGroupCpu)       != 0) dst->cpu        = src.cpu;
    if ((groups & kGroupMem)       != 0) dst->mem        = src.mem;
    if ((groups & kGroupSwap)      != 0) dst->swap       = src.swap;
    if ((groups & kGroupLoad)      != 0) dst->load       = src.load;
    if ((groups & kGroupDisk)      != 0) dst->disk       = src.disk;
    if ((groups & kGroupNet)       != 0) dst->net        = src.net;
    if ((groups & kGroupProc)      != 0) dst->proc       = src.proc;
    if ((groups & kGroupEntropy)   != 0) dst->entropy    = src.entropy;
    if ((groups & kGroupSelf)      != 0) dst->self_      = src.self_;
    if ((groups & kGroupThermal)   != 0) dst->thermal    = src.thermal;
    if ((groups & kGroupFileWatch) != 0) dst->file_watch = src.file_watch;
    if ((groups & kGroupUptime)    != 0) dst->uptime_seconds = src.uptime_seconds;
    if ((groups & kGroupTcp)       != 0) dst->tcp        = src.tcp;
    if ((groups & kGroupUdp)       != 0) dst->udp        = src.udp;
    if ((groups & kGroupIcmp)      != 0) dst->icmp       = src.icmp;
    if ((groups & kGroupFs)        != 0) dst->fs         = src.fs;
    if ((groups & kGroupClock)     != 0) dst->clock      = src.clock;
    if ((groups & kGroupCgroup)    != 0) dst->cgroup     = src.cgroup;
    if ((groups & kGroupZfs)       != 0) dst->zfs        = src.zfs;
    if ((groups & kGroupJails)     != 0) dst->jails      = src.jails;
    if ((groups & kGroupGpu)       != 0) dst->gpu        = src.gpu;
    if ((groups & kGroupZpool)     != 0) dst->zpool      = src.zpool;
    dst->groups |= groups & kGroupsAll;
}

} // namespace budyk

// The RACCT resources budyk reads, in BUDYK_RACCT_* order (sample_c.h):
// here, for the collector, the rules, the JSON and /metrics alike.
namespace {
const char* const kRacctNames[BUDYK_RACCT_COUNT] = {
    "memoryuse", "vmemoryuse", "swapuse", "maxproc", "nthr", "openfiles",
    "pcpu", "readbps", "writebps", "readiops", "writeiops",
};
const char* const kRacctLimitNames[BUDYK_RACCT_COUNT] = {
    "memoryuse_limit", "vmemoryuse_limit", "swapuse_limit", "maxproc_limit", "nthr_limit",
    "openfiles_limit", "pcpu_limit", "readbps_limit", "writebps_limit", "readiops_limit",
    "writeiops_limit",
};
} // namespace

extern "C" const char* budyk_racct_name(int i) {
    return i >= 0 && i < BUDYK_RACCT_COUNT ? kRacctNames[i] : nullptr;
}

extern "C" const char* budyk_racct_limit_name(int i) {
    return i >= 0 && i < BUDYK_RACCT_COUNT ? kRacctLimitNames[i] : nullptr;
}

extern "C" double budyk_gpu_memory_percent(const budyk_gpu_c* g) {
    if (g == nullptr || (g->found & BUDYK_GPU_MEMORY) == 0 || g->memory_total == 0) return 0.0;
    return 100.0 * static_cast<double>(g->memory_used) / static_cast<double>(g->memory_total);
}

extern "C" double budyk_zpool_used_percent(const budyk_zpool_c* p) {
    if (p == nullptr || (p->found & BUDYK_ZPOOL_SPACE) == 0 || p->size == 0) return 0.0;
    return 100.0 * static_cast<double>(p->allocated) / static_cast<double>(p->size);
}

extern "C" double budyk_dataset_used_percent(const budyk_dataset_space_c* d) {
    if (d == nullptr || d->used == 0) return 0.0;
    const auto used = static_cast<double>(d->used);
    return 100.0 * used / (used + static_cast<double>(d->available));
}
