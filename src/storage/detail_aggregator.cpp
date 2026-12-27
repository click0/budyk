// SPDX-License-Identifier: BSD-3-Clause
#include "storage/detail_aggregator.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace budyk {

namespace {

// Byte rates are whole: the mean rounded, as TierAggregator rounds them.
uint64_t whole(double v) {
    if (!(v > 0)) return 0;                              // 0, below, NaN
    const double r = v + 0.5;
    if (r >= 18446744073709551616.0) return UINT64_MAX;  // 2^64
    return static_cast<uint64_t>(r);
}

// RACCT's rates (pcpu and the I/O), folded as means; the rest are
// amounts, folded as the most.
bool racct_is_rate(int r) {
    return r == BUDYK_RACCT_PCPU || r == BUDYK_RACCT_READBPS || r == BUDYK_RACCT_WRITEBPS ||
           r == BUDYK_RACCT_READIOPS || r == BUDYK_RACCT_WRITEIOPS;
}

// A process's key: its pid and name (a pid reused within the window by
// another program is another process).
std::string proc_key(const budyk_process_c& p) {
    return std::to_string(p.pid) + '/' + p.name;
}

// How bad a pool's or a vdev's state is: ONLINE, DEGRADED (redundancy lost), any
// other (FAULTED, UNAVAIL, SUSPENDED, REMOVED, OFFLINE: data out of reach).
int pool_rank(const char* state) {
    if (std::strcmp(state, "ONLINE") == 0) return 0;
    if (std::strcmp(state, "DEGRADED") == 0) return 1;
    return 2;
}

// A zpool's and a vdev's four rates: into the sums, and their means out.
template <typename T>
void add_rates(const T& x, double (&sum)[4]) {
    sum[0] += static_cast<double>(x.read_bytes_per_sec);
    sum[1] += static_cast<double>(x.write_bytes_per_sec);
    sum[2] += x.reads_per_sec;
    sum[3] += x.writes_per_sec;
}
template <typename T>
void mean_rates(const double (&sum)[4], uint32_t ticks, T* x) {
    const double n = ticks > 0 ? ticks : 1;   // none had them: the sums are 0
    x->read_bytes_per_sec  = whole(sum[0] / n);
    x->write_bytes_per_sec = whole(sum[1] / n);
    x->reads_per_sec       = sum[2] / n;
    x->writes_per_sec      = sum[3] / n;
}

} // namespace

DetailAggregator::DetailAggregator(Level out_level) : out_level_(out_level) {}

size_t DetailAggregator::size() const { return n_; }

uint64_t DetailAggregator::first_timestamp() const { return first_ts_; }

void DetailAggregator::reset() {
    n_ = 0;
    first_ts_ = last_ts_ = 0;
    proc_ticks_ = 0;
    cores_.clear(); disks_.clear(); ifaces_.clear(); mounts_.clear(); procs_.clear(); pools_.clear();
    jails_.clear(); datasets_.clear(); gpus_.clear(); gpu_at_.clear();
    zpools_.clear(); vdevs_.clear(); zpool_at_.clear(); vdev_at_.clear();
    spaces_.clear(); space_at_.clear();
    core_at_.clear(); disk_at_.clear(); iface_at_.clear(); mount_at_.clear(); proc_at_.clear();
    pool_at_.clear(); jail_at_.clear(); dataset_at_.clear();
}

void DetailAggregator::add(const DetailTick& t) {
    if (t.empty()) return;
    if (n_ == 0) first_ts_ = t.timestamp_nanos;
    last_ts_ = t.timestamp_nanos;
    ++n_;

    for (const auto& c : t.cores) {
        auto it = core_at_.find(c.id);
        if (it == core_at_.end()) {
            it = core_at_.emplace(c.id, cores_.size()).first;
            cores_.emplace_back();
        }
        CoreAcc& a = cores_[it->second];
        a.last = c;
        const double v[7] = {c.total_percent, c.user_percent, c.system_percent, c.iowait_percent,
                             c.irq_percent, c.steal_percent, c.idle_percent};
        for (int k = 0; k < 7; ++k) a.sum[k] += v[k];
        ++a.n;
    }
    for (const auto& x : t.disks) {
        auto it = disk_at_.find(x.name);
        if (it == disk_at_.end()) {
            it = disk_at_.emplace(x.name, disks_.size()).first;
            disks_.emplace_back();
        }
        DiskAcc& a = disks_[it->second];
        a.last = x;
        const double v[5] = {static_cast<double>(x.read_bytes_per_sec),
                             static_cast<double>(x.write_bytes_per_sec),
                             x.reads_per_sec, x.writes_per_sec, x.busy_percent};
        for (int k = 0; k < 5; ++k) a.sum[k] += v[k];
        ++a.n;
    }
    for (const auto& x : t.ifaces) {
        auto it = iface_at_.find(x.name);
        if (it == iface_at_.end()) {
            it = iface_at_.emplace(x.name, ifaces_.size()).first;
            ifaces_.emplace_back();
        }
        IfaceAcc& a = ifaces_[it->second];
        a.last = x;
        const double v[7] = {static_cast<double>(x.rx_bytes_per_sec),
                             static_cast<double>(x.tx_bytes_per_sec),
                             x.rx_packets_per_sec, x.tx_packets_per_sec,
                             x.rx_errors_per_sec, x.tx_errors_per_sec, x.rx_drops_per_sec};
        for (int k = 0; k < 7; ++k) a.sum[k] += v[k];
        ++a.n;
    }
    for (const auto& m : t.mounts) {
        auto it = mount_at_.find(m.mount);
        if (it == mount_at_.end()) {
            mount_at_.emplace(m.mount, mounts_.size());
            mounts_.push_back(MountAcc{m});
            continue;
        }
        budyk_mount_c& a = mounts_[it->second].m;
        // The fullest the filesystem was; its size, type and device as
        // the window ends.
        const uint64_t used = std::max(a.used_bytes, m.used_bytes);
        const uint64_t avail = std::min(a.avail_bytes, m.avail_bytes);
        const double   pct = std::max(a.used_percent, m.used_percent);
        const uint64_t iused = std::max(a.inodes_used, m.inodes_used);
        const double   ipct = std::max(a.inodes_used_percent, m.inodes_used_percent);
        a = m;
        a.used_bytes = used;
        a.avail_bytes = avail;
        a.used_percent = pct;
        a.inodes_used = iused;
        a.inodes_used_percent = ipct;
    }
    if (!t.procs.empty()) ++proc_ticks_;
    for (const auto& p : t.procs) {
        const std::string key = proc_key(p);
        auto it = proc_at_.find(key);
        if (it == proc_at_.end()) {
            if (procs_.size() >= kMaxProcesses) continue;
            it = proc_at_.emplace(key, procs_.size()).first;
            procs_.emplace_back();
        }
        ProcAcc& a = procs_[it->second];
        a.last = p;
        a.cpu_sum += p.cpu_percent;
        a.rss_max = std::max(a.rss_max, p.rss_bytes);
        a.threads_max = std::max(a.threads_max, p.threads);
    }
    for (const auto& p : t.pools) {
        const int rank = pool_rank(p.state);
        auto it = pool_at_.find(p.name);
        if (it == pool_at_.end()) {
            pool_at_.emplace(p.name, pools_.size());
            pools_.push_back(PoolAcc{p, rank});
            continue;
        }
        PoolAcc& a = pools_[it->second];
        if (rank >= a.rank) a = PoolAcc{p, rank};
    }
    for (const auto& j : t.jails) {
        auto it = jail_at_.find(j.name);
        if (it == jail_at_.end()) {
            it = jail_at_.emplace(j.name, jails_.size()).first;
            jails_.emplace_back();
        }
        JailAcc& a = jails_[it->second];
        a.last = j;
        a.sum[0] += j.cpu_percent;
        a.sum[1] += static_cast<double>(j.rss_bytes);
        a.procs_max = std::max(a.procs_max, j.processes);
        ++a.n;
        if (j.has_racct != 0) {
            for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
                const double v = static_cast<double>(j.racct[r]);
                if (racct_is_rate(r)) a.racct[r] += v;
                else                  a.racct[r] = std::max(a.racct[r], v);
                a.racct_limit[r] = j.racct_limit[r];
            }
            ++a.racct_n;
        }
        if (j.has_net != 0) {
            a.net[0] += static_cast<double>(j.rx_bytes_per_sec);
            a.net[1] += static_cast<double>(j.tx_bytes_per_sec);
            a.net[2] += j.rx_packets_per_sec;
            a.net[3] += j.tx_packets_per_sec;
            ++a.net_n;
        }
    }
    for (const auto& x : t.datasets) {
        auto it = dataset_at_.find(x.name);
        if (it == dataset_at_.end()) {
            it = dataset_at_.emplace(x.name, datasets_.size()).first;
            datasets_.emplace_back();
        }
        DatasetAcc& a = datasets_[it->second];
        a.last = x;
        const double v[4] = {static_cast<double>(x.read_bytes_per_sec),
                             static_cast<double>(x.write_bytes_per_sec),
                             x.reads_per_sec, x.writes_per_sec};
        for (int k = 0; k < 4; ++k) a.sum[k] += v[k];
        ++a.n;
    }
    for (const auto& x : t.gpus) {
        auto it = gpu_at_.find(x.index);
        if (it == gpu_at_.end()) {
            it = gpu_at_.emplace(x.index, gpus_.size()).first;
            gpus_.emplace_back();
            gpus_.back().g.index = x.index;
        }
        GpuAcc& a = gpus_[it->second];
        std::memcpy(a.g.name, x.name, sizeof(a.g.name));
        std::memcpy(a.g.uuid, x.uuid, sizeof(a.g.uuid));
        a.g.found |= x.found;
        const struct { uint32_t bit; double v; } means[3] = {
            {BUDYK_GPU_UTIL, x.util_percent}, {BUDYK_GPU_POWER, x.power_watts},
            {BUDYK_GPU_FAN, x.fan_percent},
        };
        for (int k = 0; k < 3; ++k) {
            if ((x.found & means[k].bit) == 0) continue;
            a.sum[k] += means[k].v;
            ++a.n[k];
        }
        if ((x.found & BUDYK_GPU_CELSIUS) != 0)     a.g.celsius = std::max(a.g.celsius, x.celsius);
        if ((x.found & BUDYK_GPU_POWER_LIMIT) != 0) a.g.power_limit_watts = x.power_limit_watts;
        if ((x.found & BUDYK_GPU_MEMORY) != 0) {
            a.g.memory_total = x.memory_total;
            a.g.memory_used  = std::max(a.g.memory_used, x.memory_used);
        }
    }
    for (const auto& x : t.zpools) {
        auto it = zpool_at_.find(x.name);
        if (it == zpool_at_.end()) {
            it = zpool_at_.emplace(x.name, zpools_.size()).first;
            zpools_.emplace_back();
            zpools_.back().z = x;
        }
        ZpoolAcc& a = zpools_[it->second];
        if (pool_rank(x.state) >= pool_rank(a.z.state)) std::memcpy(a.z.state, x.state, sizeof(a.z.state));
        if ((x.found & BUDYK_ZPOOL_SPACE) != 0 && x.allocated >= a.z.allocated) {
            a.z.size      = x.size;
            a.z.allocated = x.allocated;
            a.z.free      = x.free;
        }
        a.z.found |= x.found;
        a.z.fragmentation_percent = std::max(a.z.fragmentation_percent, x.fragmentation_percent);
        if ((x.found & BUDYK_ZPOOL_VDEVS) == 0) continue;
        a.z.disks           = x.disks;
        a.z.disks_unhealthy = std::max(a.z.disks_unhealthy, x.disks_unhealthy);
        a.z.errors          = std::max(a.z.errors, x.errors);
        add_rates(x, a.sum);
        ++a.n;
    }
    for (const auto& x : t.vdevs) {
        auto it = vdev_at_.find(x.name);
        if (it == vdev_at_.end()) {
            it = vdev_at_.emplace(x.name, vdevs_.size()).first;
            vdevs_.emplace_back();
            vdevs_.back().v = x;
        }
        VdevAcc& a = vdevs_[it->second];
        if (pool_rank(x.state) >= pool_rank(a.v.state)) std::memcpy(a.v.state, x.state, sizeof(a.v.state));
        if (x.allocated >= a.v.allocated) {
            a.v.size      = x.size;
            a.v.allocated = x.allocated;
        }
        a.v.depth           = x.depth;
        a.v.leaf            = x.leaf;
        a.v.read_errors     = std::max(a.v.read_errors, x.read_errors);
        a.v.write_errors    = std::max(a.v.write_errors, x.write_errors);
        a.v.checksum_errors = std::max(a.v.checksum_errors, x.checksum_errors);
        add_rates(x, a.sum);
        ++a.n;
    }
    for (const auto& x : t.spaces) {
        const auto it = space_at_.emplace(x.name, spaces_.size());
        if (it.second) {
            spaces_.push_back(x);
        } else if (budyk_dataset_space_c& a = spaces_[it.first->second];
                   budyk_dataset_used_percent(&x) >= budyk_dataset_used_percent(&a)) {
            a = x;
        }
    }
}

bool DetailAggregator::fold(DetailTick* out) {
    if (n_ == 0) { reset(); return false; }
    *out = DetailTick{};
    out->timestamp_nanos = last_ts_;
    out->level  = out_level_;
    out->folded = true;

    for (const auto& a : cores_) {
        budyk_core_c c = a.last;
        const double n = a.n;
        c.total_percent  = a.sum[0] / n; c.user_percent  = a.sum[1] / n;
        c.system_percent = a.sum[2] / n; c.iowait_percent = a.sum[3] / n;
        c.irq_percent    = a.sum[4] / n; c.steal_percent = a.sum[5] / n;
        c.idle_percent   = a.sum[6] / n;
        out->cores.push_back(c);
    }
    std::sort(out->cores.begin(), out->cores.end(),
              [](const budyk_core_c& x, const budyk_core_c& y) { return x.id < y.id; });
    for (const auto& a : disks_) {
        budyk_disk_dev_c x = a.last;
        const double n = a.n;
        x.read_bytes_per_sec  = whole(a.sum[0] / n);
        x.write_bytes_per_sec = whole(a.sum[1] / n);
        x.reads_per_sec  = a.sum[2] / n;
        x.writes_per_sec = a.sum[3] / n;
        x.busy_percent   = a.sum[4] / n;
        out->disks.push_back(x);
    }
    for (const auto& a : ifaces_) {
        budyk_iface_c x = a.last;
        const double n = a.n;
        x.rx_bytes_per_sec   = whole(a.sum[0] / n);
        x.tx_bytes_per_sec   = whole(a.sum[1] / n);
        x.rx_packets_per_sec = a.sum[2] / n;
        x.tx_packets_per_sec = a.sum[3] / n;
        x.rx_errors_per_sec  = a.sum[4] / n;
        x.tx_errors_per_sec  = a.sum[5] / n;
        x.rx_drops_per_sec   = a.sum[6] / n;
        out->ifaces.push_back(x);
    }
    for (const auto& a : mounts_) out->mounts.push_back(a.m);
    for (const auto& a : pools_) out->pools.push_back(a.p);
    std::sort(out->pools.begin(), out->pools.end(), [](const budyk_pool_c& x, const budyk_pool_c& y) {
        return std::strcmp(x.name, y.name) < 0;
    });
    for (const auto& a : jails_) {
        budyk_jail_c j = a.last;
        const double n = a.n;
        j.cpu_percent = a.sum[0] / n;
        j.rss_bytes   = whole(a.sum[1] / n);
        j.processes   = a.procs_max;
        j.has_racct   = a.racct_n > 0 ? 1 : 0;
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
            const double v = racct_is_rate(r) && a.racct_n > 0 ? a.racct[r] / a.racct_n : a.racct[r];
            j.racct[r]       = a.racct_n > 0 ? whole(v) : 0;
            j.racct_limit[r] = a.racct_n > 0 ? a.racct_limit[r] : BUDYK_RACCT_NO_LIMIT;
        }
        const double net_n = a.net_n > 0 ? a.net_n : 1;   // none read: the sums are 0
        j.has_net            = a.net_n > 0 ? 1 : 0;
        j.rx_bytes_per_sec   = whole(a.net[0] / net_n);
        j.tx_bytes_per_sec   = whole(a.net[1] / net_n);
        j.rx_packets_per_sec = a.net[2] / net_n;
        j.tx_packets_per_sec = a.net[3] / net_n;
        out->jails.push_back(j);
    }
    std::sort(out->jails.begin(), out->jails.end(),
              [](const budyk_jail_c& x, const budyk_jail_c& y) { return x.jid < y.jid; });
    for (const auto& a : datasets_) {
        budyk_dataset_c x = a.last;
        const double n = a.n;
        x.read_bytes_per_sec  = whole(a.sum[0] / n);
        x.write_bytes_per_sec = whole(a.sum[1] / n);
        x.reads_per_sec  = a.sum[2] / n;
        x.writes_per_sec = a.sum[3] / n;
        out->datasets.push_back(x);
    }
    std::sort(out->datasets.begin(), out->datasets.end(),
              [](const budyk_dataset_c& x, const budyk_dataset_c& y) {
                  return std::strcmp(x.name, y.name) < 0;
              });

    for (const auto& a : gpus_) {
        budyk_gpu_c x = a.g;
        x.util_percent = a.n[0] > 0 ? a.sum[0] / a.n[0] : 0.0;
        x.power_watts  = a.n[1] > 0 ? a.sum[1] / a.n[1] : 0.0;
        x.fan_percent  = a.n[2] > 0 ? a.sum[2] / a.n[2] : 0.0;
        out->gpus.push_back(x);
    }
    std::sort(out->gpus.begin(), out->gpus.end(),
              [](const budyk_gpu_c& x, const budyk_gpu_c& y) { return x.index < y.index; });

    for (const auto& a : zpools_) {
        out->zpools.push_back(a.z);
        mean_rates(a.sum, a.n, &out->zpools.back());
    }
    std::sort(out->zpools.begin(), out->zpools.end(),
              [](const budyk_zpool_c& x, const budyk_zpool_c& y) {
                  return std::strcmp(x.name, y.name) < 0;
              });
    for (const auto& a : vdevs_) {
        out->vdevs.push_back(a.v);
        mean_rates(a.sum, a.n, &out->vdevs.back());
    }
    out->spaces = spaces_;
    std::sort(out->spaces.begin(), out->spaces.end(),
              [](const budyk_dataset_space_c& x, const budyk_dataset_space_c& y) {
                  return std::strcmp(x.name, y.name) < 0;
              });

    // The top by the window's mean CPU and by RSS, as the live list.
    std::vector<budyk_process_c> all;
    all.reserve(procs_.size());
    for (const auto& a : procs_) {
        budyk_process_c p = a.last;
        p.cpu_percent = proc_ticks_ > 0 ? a.cpu_sum / proc_ticks_ : 0.0;
        p.rss_bytes   = a.rss_max;
        p.threads     = a.threads_max;
        all.push_back(p);
    }
    std::vector<size_t> by_cpu, by_rss;
    for (size_t i = 0; i < all.size(); ++i) {
        if (all[i].cpu_percent > 0.0) by_cpu.push_back(i);
        by_rss.push_back(i);
    }
    auto cpu_first = [&](size_t a, size_t b) {
        if (all[a].cpu_percent != all[b].cpu_percent) return all[a].cpu_percent > all[b].cpu_percent;
        return all[a].pid < all[b].pid;
    };
    auto rss_first = [&](size_t a, size_t b) {
        if (all[a].rss_bytes != all[b].rss_bytes) return all[a].rss_bytes > all[b].rss_bytes;
        return all[a].pid < all[b].pid;
    };
    const size_t kTop = BUDYK_TOP_EACH;
    if (by_cpu.size() > kTop) {
        std::partial_sort(by_cpu.begin(), by_cpu.begin() + kTop, by_cpu.end(), cpu_first);
        by_cpu.resize(kTop);
    } else {
        std::sort(by_cpu.begin(), by_cpu.end(), cpu_first);
    }
    if (by_rss.size() > kTop) {
        std::partial_sort(by_rss.begin(), by_rss.begin() + kTop, by_rss.end(), rss_first);
        by_rss.resize(kTop);
    } else {
        std::sort(by_rss.begin(), by_rss.end(), rss_first);
    }
    for (size_t i : by_cpu) out->procs.push_back(all[i]);
    for (size_t i : by_rss) {
        if (std::find(by_cpu.begin(), by_cpu.end(), i) == by_cpu.end()) out->procs.push_back(all[i]);
    }

    reset();
    return true;
}

} // namespace budyk
