// SPDX-License-Identifier: BSD-3-Clause
#include "ai/baseline.h"
#include "core/sample.h"

#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace budyk;

static bool near(double a, double b, double eps = 1e-9) {
    return std::fabs(a - b) < eps;
}

int main() {
    // 1. Empty input yields all-zero stats with n == 0.
    {
        MetricBaseline b = compute_stats(nullptr, 0);
        assert(b.n == 0);
        assert(b.min == 0.0 && b.max == 0.0 && b.mean == 0.0);
        assert(b.stddev == 0.0 && b.p95 == 0.0 && b.p99 == 0.0);
    }

    // 2. Single value — all point stats equal that value.
    {
        double x = 42.0;
        MetricBaseline b = compute_stats(&x, 1);
        assert(b.n == 1);
        assert(near(b.min, 42.0) && near(b.max, 42.0) && near(b.mean, 42.0));
        assert(near(b.stddev, 0.0));
        assert(near(b.p95, 42.0) && near(b.p99, 42.0));
    }

    // 3. Constant vector — stddev = 0, percentiles equal the value.
    {
        double v[10];
        for (auto& x : v) x = 7.0;
        MetricBaseline b = compute_stats(v, 10);
        assert(b.n == 10);
        assert(near(b.mean, 7.0));
        assert(near(b.stddev, 0.0));
        assert(near(b.p95, 7.0));
    }

    // 4. Known sequence 1..10 — mean=5.5, stddev=~2.872, min=1, max=10.
    //    Percentiles via nearest-rank: p95 → index ceil(0.95*10)-1 = 9 → 10;
    //    p99 → index ceil(0.99*10)-1 = 9 → 10.
    {
        double v[10];
        for (int i = 0; i < 10; ++i) v[i] = static_cast<double>(i + 1);
        MetricBaseline b = compute_stats(v, 10);
        assert(b.n == 10);
        assert(near(b.min, 1.0));
        assert(near(b.max, 10.0));
        assert(near(b.mean, 5.5));
        assert(near(b.stddev, std::sqrt(8.25), 1e-9));
        assert(near(b.p95, 10.0));
        assert(near(b.p99, 10.0));
    }

    // 5. Larger sequence — p95 and p99 land inside the range.
    //    v = 1..100. p95: idx = 94 → value 95; p99: idx = 98 → value 99.
    {
        double v[100];
        for (int i = 0; i < 100; ++i) v[i] = static_cast<double>(i + 1);
        MetricBaseline b = compute_stats(v, 100);
        assert(b.n == 100);
        assert(near(b.p95, 95.0));
        assert(near(b.p99, 99.0));
    }

    // 6. Sample extractors — cpu.total_percent pulled and aggregated.
    {
        Sample s[5]{};
        for (int i = 0; i < 5; ++i) {
            s[i].groups = kGroupsAll;
            s[i].cpu.total_percent     = 10.0 * (i + 1);
            s[i].mem.available_percent = 20.0 + i;
            s[i].swap.used_percent     = 0.0;
            s[i].load.avg_1m           = 0.5 * (i + 1);
        }
        MetricBaseline cpu  = compute_cpu_total_percent_stats   (s, 5);
        MetricBaseline mem  = compute_mem_available_percent_stats(s, 5);
        MetricBaseline swap = compute_swap_used_percent_stats    (s, 5);
        MetricBaseline load = compute_load_1m_stats              (s, 5);

        assert(cpu.n == 5 && near(cpu.mean, 30.0));   // mean of 10,20,30,40,50
        assert(near(mem.mean, 22.0));                 // mean of 20..24
        assert(near(swap.mean, 0.0) && near(swap.stddev, 0.0));
        assert(near(load.mean, 1.5));                 // mean of 0.5..2.5
        assert(near(cpu.max, 50.0) && near(cpu.min, 10.0));
    }

    // 7. Null Sample pointer / zero count — safe empty result.
    {
        MetricBaseline b = compute_cpu_total_percent_stats(nullptr, 10);
        assert(b.n == 0);
        Sample s{};
        b = compute_cpu_total_percent_stats(&s, 0);
        assert(b.n == 0);
    }

    // 8. Disk + net extractors — uint64 throughput pulled into double stats.
    {
        Sample s[5]{};
        for (int i = 0; i < 5; ++i) {
            s[i].groups = kGroupsAll;
            s[i].disk.read_bytes_per_sec  = static_cast<uint64_t>(1'000'000ULL * static_cast<unsigned long long>(i + 1));
            s[i].disk.write_bytes_per_sec = static_cast<uint64_t>(  500'000ULL * static_cast<unsigned long long>(i + 1));
            s[i].net.rx_bytes_per_sec     = static_cast<uint64_t>(2'000'000ULL * static_cast<unsigned long long>(i + 1));
            s[i].net.tx_bytes_per_sec     = static_cast<uint64_t>(  750'000ULL * static_cast<unsigned long long>(i + 1));
        }
        MetricBaseline dr = compute_disk_read_bytes_per_sec_stats (s, 5);
        MetricBaseline dw = compute_disk_write_bytes_per_sec_stats(s, 5);
        MetricBaseline nr = compute_net_rx_bytes_per_sec_stats    (s, 5);
        MetricBaseline nt = compute_net_tx_bytes_per_sec_stats    (s, 5);

        assert(dr.n == 5 && near(dr.mean, 3'000'000.0));  // 1M..5M mean = 3M
        assert(near(dw.mean, 1'500'000.0));
        assert(near(nr.mean, 6'000'000.0));
        assert(near(nt.mean, 2'250'000.0));
        assert(near(dr.max, 5'000'000.0));
        assert(near(nr.min, 2'000'000.0));
    }

    // 9. A sample without the metric's group (a level that does not
    //     collect it, a rate's first read) is left out; the CPU count is
    //     the newest sample's that has cpu.
    {
        Sample s[4]{};
        for (int i = 0; i < 4; ++i) {
            s[i].groups = kGroupsAll;
            s[i].cpu.total_percent = 10.0 * (i + 1);
            s[i].cpu.count = uint32_t(2 + i);
            s[i].disk.read_bytes_per_sec = 100;
        }
        s[0].groups &= ~uint32_t(kGroupCpu);   // the first read: zeros
        s[0].cpu.total_percent = 0.0;
        s[3].groups &= ~uint32_t(kGroupCpu | kGroupDisk);
        s[3].disk.read_bytes_per_sec = 0;
        const MetricBaseline cpu = compute_cpu_total_percent_stats(s, 4);
        assert(cpu.n == 2 && near(cpu.mean, 25.0) && near(cpu.min, 20.0));
        const MetricBaseline rd = compute_disk_read_bytes_per_sec_stats(s, 4);
        assert(rd.n == 3 && near(rd.min, 100.0));
        assert(compute_net_rx_bytes_per_sec_stats(s, 4).n == 4);
        assert(newest_cpu_count(s, 4) == 4);   // s[2]
        assert(newest_cpu_count(s, 1) == 0 && newest_cpu_count(nullptr, 4) == 0);
        for (Sample& x : s) x.groups = 0;
        assert(compute_load_1m_stats(s, 4).n == 0);
    }

    // 10. Weights: with every weight 1 the statistics are the unweighted
    //     ones; a value of weight 99 against one of weight 1 is the mean
    //     and the p99 (the weight so far reaches 99 % at it), while at
    //     98 against 2 the p99 is the other value.
    {
        double v[10], one[10];
        for (int i = 0; i < 10; ++i) { v[i] = static_cast<double>(i + 1); one[i] = 1.0; }
        const MetricBaseline a = compute_stats(v, 10), b = compute_stats(v, 10, one);
        assert(near(a.mean, b.mean) && near(a.stddev, b.stddev));
        assert(near(a.p95, b.p95) && near(a.p99, b.p99) && a.n == b.n);
        const double two[2] = {10.0, 20.0};
        const double w99[2] = {99.0, 1.0}, w98[2] = {98.0, 2.0};
        const MetricBaseline c = compute_stats(two, 2, w99);
        assert(c.n == 2 && near(c.mean, 10.1) && near(c.min, 10.0) && near(c.max, 20.0));
        assert(near(c.p95, 10.0) && near(c.p99, 10.0));
        assert(near(c.stddev, std::sqrt((99.0 * 0.01 + 1.0 * 98.01) / 100.0)));
        const MetricBaseline d = compute_stats(two, 2, w98);
        assert(near(d.p95, 10.0) && near(d.p99, 20.0));
        // Through a Sample array: the extractor hands the weight on.
        Sample s[2]{};
        s[0].groups = s[1].groups = kGroupsAll;
        s[0].cpu.total_percent = 10.0; s[1].cpu.total_percent = 20.0;
        assert(near(compute_cpu_total_percent_stats(s, 2, w98).p99, 20.0));
        assert(near(compute_cpu_total_percent_stats(s, 2, w99).p99, 10.0));
    }

    // 11. sample_weights(): each sample stands for the time since the one
    //     before it, at most the cap (a gap while nothing was collected
    //     stands for nothing); the first for the cap; two at the same
    //     instant a millisecond.
    {
        const uint64_t sec = 1000000000ULL;
        Sample s[5]{};
        const uint64_t at[5] = {0, 30, 60, 1000, 1000};
        for (int i = 0; i < 5; ++i) s[i].timestamp_nanos = at[i] * sec;
        const std::vector<double> w = sample_weights(s, 5, 300 * sec);
        assert(w.size() == 5);
        assert(near(w[0], 300.0) && near(w[1], 30.0) && near(w[2], 30.0));
        assert(near(w[3], 300.0) && near(w[4], 0.001));
        assert(sample_weights(nullptr, 3, 300 * sec).empty());
    }

    // 12. compute_disk_busy(): each disk's busy_percent over the per-disk
    //     history, by name; a stretch above the threshold is the time its
    //     ticks stand for, ended by a tick under it, a tick without the
    //     disk, or a gap of more than half an interval again.
    {
        const uint64_t sec = 1000000000ULL;
        auto tick = [&](uint64_t at_s, Level lv) {
            DetailTick t;
            t.timestamp_nanos = at_s * sec;
            t.level = lv;
            return t;
        };
        auto disk = [](DetailTick* t, const char* name, double busy) {
            budyk_disk_dev_c d{};
            std::snprintf(d.name, sizeof(d.name), "%s", name);
            d.busy_percent = busy;
            t->disks.push_back(d);
        };
        std::vector<DetailTick> ticks;
        // L2 ticks 30 s apart; sda above 90 % in ticks 1-3 (90 s, one
        // of them 10 s late: still next to the one before) and 5.
        const uint64_t at[] = {0, 30, 60, 100, 130, 160, 190};
        const double sda[]  = {10, 95, 95, 95, 10, 95, 10};
        for (int i = 0; i < 7; ++i) {
            ticks.push_back(tick(at[i], Level::L2));
            disk(&ticks.back(), "sda", sda[i]);
        }
        // sdb above 90 % in ticks 0 and 2, not in tick 1: two stretches.
        disk(&ticks[0], "sdb", 99);
        disk(&ticks[2], "sdb", 99);
        // A gap of 790 s, then sda above 90 % again: a new stretch.
        ticks.push_back(tick(980, Level::L2));
        disk(&ticks.back(), "sda", 97);
        // L1 ticks 300 s apart, both above 90 %: one stretch of 600 s.
        ticks.push_back(tick(2000, Level::L1));
        disk(&ticks.back(), "sdc", 92);
        ticks.push_back(tick(2300, Level::L1));
        disk(&ticks.back(), "sdc", 93);
        disk(&ticks.back(), "sdc", 1);    // twice in one tick: the first counts
        // A name that fills its 32 bytes, no NUL.
        ticks.push_back(tick(2330, Level::L2));
        budyk_disk_dev_c full{};
        std::memset(full.name, 'x', sizeof(full.name));
        full.busy_percent = 50;
        ticks.back().disks.push_back(full);

        const std::vector<DiskBusy> got = compute_disk_busy(ticks, 90.0, 30 * sec, 300 * sec);
        assert(got.size() == 4);
        assert(got[0].name == "sda" && got[1].name == "sdb" && got[2].name == "sdc");
        assert(got[3].name == std::string(32, 'x'));
        const DiskBusy& a = got[0];
        assert(a.busy.n == 8 && a.stretches == 3 && near(a.longest_above_s, 90.0));
        assert(near(a.busy.max, 97.0) && near(a.busy.min, 10.0));
        assert(near(a.busy.mean, 507.0 / 8));   // each tick 30 s, the late one too
        const DiskBusy& b = got[1];
        assert(b.busy.n == 2 && b.stretches == 2 && near(b.longest_above_s, 30.0));
        const DiskBusy& c = got[2];
        assert(c.busy.n == 2 && c.stretches == 1 && near(c.longest_above_s, 600.0));
        assert(near(c.busy.mean, 92.5));
        assert(got[3].stretches == 0 && near(got[3].longest_above_s, 0.0));
        // The weights: a tick after a gap stands for its own interval,
        // 30 s, not the 1000 s since the one before it.
        std::vector<DetailTick> two;
        two.push_back(tick(0, Level::L2));
        disk(&two.back(), "sda", 0);
        two.push_back(tick(1000, Level::L2));
        disk(&two.back(), "sda", 100);
        assert(near(compute_disk_busy(two, 90.0, 30 * sec, 300 * sec)[0].busy.mean, 50.0));
        assert(compute_disk_busy({}, 90.0, 30 * sec, 300 * sec).empty());
        // A value that is no number is no reading, and ends a stretch.
        std::vector<DetailTick> odd;
        const double vals[] = {95, NAN, 95, INFINITY, 95};
        for (int i = 0; i < 5; ++i) {
            odd.push_back(tick(30 * static_cast<uint64_t>(i), Level::L2));
            disk(&odd.back(), "sda", vals[i]);
        }
        const DiskBusy o = compute_disk_busy(odd, 90.0, 30 * sec, 300 * sec)[0];
        assert(o.busy.n == 3 && o.stretches == 3 && near(o.busy.max, 95.0));
    }

    std::printf("test_baseline: PASS\n");
    return 0;
}
