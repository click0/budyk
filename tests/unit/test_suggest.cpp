// SPDX-License-Identifier: BSD-3-Clause
#include "ai/baseline.h"
#include "ai/suggest.h"
#include "core/metric_set.h"
#include "core/sample.h"
#include "rules/lua_engine.h"

#include <fcntl.h>
#include <unistd.h>

#include <cassert>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace budyk;

static bool contains(const std::string& hay, const char* needle) {
    return hay.find(needle) != std::string::npos;
}

int main() {
    // 1. Empty baseline yields empty per-metric output.
    {
        MetricBaseline empty{};
        assert(suggest_rule_cpu_total_percent    (empty)       == "");
        assert(suggest_rule_mem_available_percent(empty)       == "");
        assert(suggest_rule_swap_used_percent    (empty)       == "");
        assert(suggest_rule_load_1m              (empty, 4.0)  == "");
    }

    // 2. CPU threshold = max(85, ceil(p99+15)); p99=45 → 85, as spec
    //    §3.7.1 has it (the floor was 60). Five ticks in a row, as the
    //    spec's examples have it: one tick fired it, every other tick.
    {
        MetricBaseline b{};
        b.n = 100; b.min = 5; b.max = 55; b.mean = 20; b.stddev = 10;
        b.p95 = 40; b.p99 = 45;
        std::string r = suggest_rule_cpu_total_percent(b);
        assert(!r.empty());
        assert(contains(r, "watch(\"high_cpu\""));
        assert(contains(r, "cpu.total_percent > 85"));
        assert(contains(r, "for_ticks = 5,"));
        assert(contains(r, "p99=45.0"));
        b.p99 = 78;
        assert(contains(suggest_rule_cpu_total_percent(b), "cpu.total_percent > 93"));
    }

    // 3. CPU threshold capped at 95 when p99 is already high.
    {
        MetricBaseline b{};
        b.n = 100; b.max = 99; b.p99 = 90;
        std::string r = suggest_rule_cpu_total_percent(b);
        assert(contains(r, "cpu.total_percent > 95"));
    }

    // 4. Memory: min dipped, but floor(min-2)=4 clamps to 5 (min floor).
    {
        MetricBaseline b{};
        b.n = 100; b.min = 6.2; b.max = 70; b.mean = 40;
        std::string r = suggest_rule_mem_available_percent(b);
        assert(contains(r, "watch(\"memory_low\""));
        assert(contains(r, "severity  = \"critical\""));
        assert(contains(r, "mem.available_percent < 5"));
        assert(contains(r, "for_ticks = 3,"));
    }

    // 4b. Memory: floor(min-2) above the 5% floor — uses the computed value.
    {
        MetricBaseline b{};
        b.n = 100; b.min = 9.8; b.max = 70; b.mean = 40;
        std::string r = suggest_rule_mem_available_percent(b);
        assert(contains(r, "mem.available_percent < 7"));
    }

    // 5. Memory stayed healthy → default 10, warning.
    {
        MetricBaseline b{};
        b.n = 100; b.min = 30; b.mean = 50;
        std::string r = suggest_rule_mem_available_percent(b);
        assert(contains(r, "mem.available_percent < 10"));
        assert(contains(r, "severity  = \"warning\""));
    }

    // 6. Swap never used → no rule.
    {
        MetricBaseline b{};
        b.n = 100; b.max = 0.0;
        assert(suggest_rule_swap_used_percent(b) == "");
    }

    // 7. Swap pressure seen → rule at ceil(p99*2), floor 50.
    {
        MetricBaseline b{};
        b.n = 100; b.max = 40; b.p99 = 35;
        std::string r = suggest_rule_swap_used_percent(b);
        assert(contains(r, "watch(\"swap_pressure\""));
        assert(contains(r, "swap.used_percent > 70"));
    }

    // 8. Load: threshold = max(ceil(p99*1.5), cpu_count*1.5, 2.0).
    {
        MetricBaseline b{};
        b.n = 100; b.max = 6.0; b.p99 = 4.0;
        std::string r = suggest_rule_load_1m(b, /*cpu_count*/ 8);
        assert(contains(r, "watch(\"load_high\""));
        // cpu_count*1.5 = 12 dominates ceil(p99*1.5)=6 → threshold = 12.
        assert(contains(r, "load.avg_1m > 12"));
    }

    // 9. Full document from a Sample array covers all four metrics.
    {
        Sample s[10]{};
        for (int i = 0; i < 10; ++i) {
            s[i].groups = kGroupsAll;
            s[i].cpu.total_percent     = 40.0 + i;
            s[i].cpu.count             = 4;
            s[i].mem.available_percent = 30.0 - i;
            s[i].swap.used_percent     = 10.0 + i;
            s[i].load.avg_1m           = 0.5 + 0.1 * i;
        }
        std::string doc = suggest_rules_for_samples(s, 10);
        assert(contains(doc, "AI-suggested rules (Tier A"));
        assert(contains(doc, "high_cpu"));
        assert(contains(doc, "memory_low"));
        assert(contains(doc, "swap_pressure"));
        assert(contains(doc, "load_high"));
    }

    // 10. Null Sample array → header-only document, no rules.
    {
        std::string doc = suggest_rules_for_samples(nullptr, 0);
        assert(contains(doc, "AI-suggested rules"));
        assert(!contains(doc, "watch("));
    }

    // 11. Disk / net — idle metric → no rule.
    {
        MetricBaseline b{};
        b.n = 100; b.max = 512.0 * 1024; b.p99 = 256.0 * 1024;  // KiB-scale
        assert(suggest_rule_disk_read_bytes_per_sec(b) == "");   // < 1 MiB/s
        assert(suggest_rule_net_rx_bytes_per_sec    (b) != "");  // ≥ 0.1 MiB/s
    }

    // 12. Disk read — active, threshold comes from p99 * 1.5, floored at 50 MiB/s.
    {
        MetricBaseline b{};
        b.n = 100;
        b.max = 200.0 * 1024 * 1024;   // 200 MiB/s
        b.p99 = 150.0 * 1024 * 1024;   // 150 MiB/s → t = ceil(225 MiB/s)
        std::string r = suggest_rule_disk_read_bytes_per_sec(b);
        assert(!r.empty());
        assert(contains(r, "watch(\"disk_read_high\""));
        assert(contains(r, "disk.read_bytes_per_sec >"));
        assert(contains(r, "MiB/s"));   // pretty-printed rationale
    }

    // 13. Disk write — low but active; p99*1.5 below floor → floor wins.
    {
        MetricBaseline b{};
        b.n = 100;
        b.max = 5.0  * 1024 * 1024;    // 5 MiB/s
        b.p99 = 2.0  * 1024 * 1024;    // p99*1.5 = 3 MiB/s  << 50 MiB/s floor
        std::string r = suggest_rule_disk_write_bytes_per_sec(b);
        assert(!r.empty());
        assert(contains(r, "watch(\"disk_write_high\""));
        assert(contains(r, "threshold 50.0 MiB/s"));
        // The rate in words is in the rationale's comment, not after the
        // condition, where it commented out the function's `end`.
        assert(contains(r, "return disk.write_bytes_per_sec > 52428800 end,"));
    }

    // 14. Net rx — active; threshold = max(ceil(p99 * 1.5), 5 MiB/s).
    {
        MetricBaseline b{};
        b.n = 100;
        b.max = 50.0 * 1024 * 1024;
        b.p99 = 20.0 * 1024 * 1024;    // p99*1.5 = 30 MiB/s > 5 MiB/s floor
        std::string r = suggest_rule_net_rx_bytes_per_sec(b);
        assert(!r.empty());
        assert(contains(r, "watch(\"net_rx_high\""));
        assert(contains(r, "net.rx_bytes_per_sec >"));
    }

    // 15. Full document from Sample array covers disk + net rules too.
    {
        Sample s[10]{};
        for (int i = 0; i < 10; ++i) {
            s[i].groups = kGroupsAll;
            s[i].cpu.total_percent     = 40.0 + i;
            s[i].cpu.count             = 4;
            s[i].mem.available_percent = 30.0 - i;
            s[i].swap.used_percent     = 10.0 + i;
            s[i].load.avg_1m           = 0.5 + 0.1 * i;
            s[i].disk.read_bytes_per_sec  = (uint64_t)(100ULL*1024*1024 + static_cast<unsigned long long>(i)*1024*1024);
            s[i].disk.write_bytes_per_sec = (uint64_t)( 60ULL*1024*1024 + static_cast<unsigned long long>(i)*1024*1024);
            s[i].net.rx_bytes_per_sec     = (uint64_t)( 20ULL*1024*1024 + static_cast<unsigned long long>(i)*1024*1024);
            s[i].net.tx_bytes_per_sec     = (uint64_t)( 10ULL*1024*1024 + static_cast<unsigned long long>(i)*1024*1024);
        }
        std::string doc = suggest_rules_for_samples(s, 10);
        assert(contains(doc, "disk_read_high"));
        assert(contains(doc, "disk_write_high"));
        assert(contains(doc, "net_rx_high"));
        assert(contains(doc, "net_tx_high"));
    }

    // 16. merge_l2_l1: each stretch once. L1 interval 300 s; an L2 stretch
    //     at 30-90 s; the raw L1 tick at 330 s after it (it was dropped:
    //     an L2 record within 300 s before it), a folded L1 record at 90 s
    //     (the stretch again: dropped), one at 1000 s whose L2 records are
    //     gone (kept), one at 2000 s with an L2 record at exactly 1700 s,
    //     outside its window (1700, 2000] (kept).
    {
        const uint64_t s = 1000000000ULL;
        auto rec = [&](uint64_t t, bool folded) {
            Sample x{};
            x.timestamp_nanos = t * s;
            x.folded = folded;
            return x;
        };
        std::vector<Sample> l2 = {rec(90, false), rec(30, false), rec(60, false),
                                  rec(1700, false)};
        std::vector<Sample> l1 = {rec(330, false), rec(0, false), rec(90, true),
                                  rec(2000, true), rec(1000, true)};
        const std::vector<Sample> m = merge_l2_l1(l2, l1, 300 * s);
        const uint64_t want[] = {0, 30, 60, 90, 330, 1000, 1700, 2000};
        assert(m.size() == sizeof(want) / sizeof(want[0]));
        for (size_t i = 0; i < m.size(); ++i) assert(m[i].timestamp_nanos == want[i] * s);
        assert(!m[3].folded);   // the L2 record at 90 s, not the folded L1 one
    }

    // 17. The document loads as the daemon loads a rules file, and its
    //     rules fire: all eight, disk and network among them (each of
    //     those had a `--` comment that took its function's `end`, and
    //     the file did not load: spec §5 item 14). Over the thresholds,
    //     memory_low fires on the 3rd tick and the rest on the 5th; under
    //     them, nothing does.
    {
        Sample h[100]{};
        for (int i = 0; i < 100; ++i) {
            h[i].groups = kGroupsAll;
            h[i].cpu.total_percent     = 30.0 + i % 20;
            h[i].cpu.count             = 4;
            h[i].mem.available_percent = 40.0 - i % 35;   // dips to 6 %
            h[i].swap.used_percent     = 5.0 + i % 10;
            h[i].load.avg_1m           = 1.0 + 0.01 * i;
            h[i].disk.read_bytes_per_sec  = (80ULL + static_cast<unsigned>(i)) << 20;
            h[i].disk.write_bytes_per_sec = (40ULL + static_cast<unsigned>(i)) << 20;
            h[i].net.rx_bytes_per_sec     = (10ULL + static_cast<unsigned>(i)) << 20;
            h[i].net.tx_bytes_per_sec     = (5ULL  + static_cast<unsigned>(i)) << 20;
        }
        const std::string doc = suggest_rules_for_samples(h, 100);
        std::string why;
        assert(check_suggested_rules(doc, &why) == 8);

        LuaEngine e;
        assert(e.init(false) == 0);
        if (e.load_string(doc.c_str()) != 0) {
            std::fprintf(stderr, "%s\n%s\n", doc.c_str(), e.last_error().c_str());
            assert(false);
        }
        assert(e.rule_count() == 8);
        Sample quiet = h[0];
        quiet.mem.available_percent = 50;
        for (int t = 0; t < 6; ++t) assert(e.eval_tick(quiet) == 0);

        Sample hot{};
        hot.groups = kGroupsAll;
        hot.cpu.total_percent = 100; hot.cpu.count = 4;
        hot.mem.available_percent = 1;
        hot.swap.used_percent = 100;
        hot.load.avg_1m = 1000;
        hot.disk.read_bytes_per_sec = hot.disk.write_bytes_per_sec = 1ULL << 40;
        hot.net.rx_bytes_per_sec    = hot.net.tx_bytes_per_sec    = 1ULL << 40;
        const int fired[] = {0, 0, 1, 0, 7};   // memory_low at 3, the rest at 5
        for (int t = 0; t < 5; ++t) assert(e.eval_tick(hot) == fired[t]);
        for (const auto& r : e.rules()) assert(r.fire_count == 1);
    }

    // 18. A text that does not load is -1, with Lua's reason; a comment
    //     after a condition is what the throughput rules had.
    {
        std::string why;
        assert(check_suggested_rules(
            "watch(\"x\", { when = function() return cpu.total_percent > 1  -- 1 % end,\n"
            "  action = alert })\n", &why) == -1);
        assert(contains(why, "'end' expected"));
        assert(check_suggested_rules("-- nothing\n", &why) == 0);
    }

    // 19. A reply's file-scope print() landed on stdout ahead of the
    //     rules file (which then did not load), its alert() logged an
    //     alert, and its escalate("L3") was refused by the scratch engine
    //     (no level names): the check runs them in silence and knows the
    //     built-in levels. Nothing reaches stdout.
    {
        int pipefd[2];
        assert(::pipe(pipefd) == 0);
        std::fflush(stdout);
        const int saved = ::dup(STDOUT_FILENO);
        assert(saved >= 0);
        assert(::dup2(pipefd[1], STDOUT_FILENO) >= 0);
        std::string why;
        const int n = check_suggested_rules(
            "print('LLM SAYS HELLO ON STDOUT')\n"
            "alert('from_reply', 'critical', 'x')\n"
            "escalate('L3', 60)\n"
            "watch('x', { when = function() return cpu.total_percent > 90 end })\n", &why);
        std::fflush(stdout);
        assert(::dup2(saved, STDOUT_FILENO) >= 0);
        ::close(saved);
        ::close(pipefd[1]);
        char buf[64];
        assert(::fcntl(pipefd[0], F_SETFL, O_NONBLOCK) == 0);
        const ssize_t got = ::read(pipefd[0], buf, sizeof(buf));
        ::close(pipefd[0]);
        assert(n == 1);
        assert(got <= 0);
    }

    // 20. A threshold inside what the host does every day is no rule,
    //     with the reason as a comment: swap at 96-98 % got
    //     `swap.used_percent > 90`, a CPU at p99 99 % `> 95`, a host
    //     with 3 % of memory available `< 5` critical, each holding all
    //     the time. The document still loads.
    {
        MetricBaseline cpu{};
        cpu.n = 100; cpu.max = 100; cpu.p99 = 99;
        const std::string c = suggest_rule_cpu_total_percent(cpu);
        assert(contains(c, "-- high_cpu: no rule: p99 is 99.0%, at or above the 95% cap"));
        assert(!contains(c, "watch("));
        MetricBaseline swap{};
        swap.n = 100; swap.max = 98; swap.p99 = 96;
        const std::string s = suggest_rule_swap_used_percent(swap);
        assert(contains(s, "-- swap_pressure: no rule: p99 is 96.0%, at or above the 90% cap"));
        assert(!contains(s, "watch("));
        MetricBaseline mem{};
        mem.n = 100; mem.min = 3.2; mem.mean = 4; mem.max = 6;
        const std::string m = suggest_rule_mem_available_percent(mem);
        assert(contains(m, "-- memory_low: no rule: the minimum is 3.2%, at or under the 5% floor"));
        assert(!contains(m, "watch("));
        MetricBaseline edge{};                          // p99 94: a rule at 95 still
        edge.n = 100; edge.max = 100; edge.p99 = 94;
        assert(contains(suggest_rule_cpu_total_percent(edge), "cpu.total_percent > 95"));
        std::string why;
        assert(check_suggested_rules(c + s + m, &why) == 0 && why.empty());
    }

    // 21. The check engine as the config sets the daemon's up: exec off
    //     refuses a reply that calls exec() ("exec is disabled"), where
    //     the check passed it and the daemon then loaded no rule; a
    //     custom level's name is known to escalate(); the limits are the
    //     config's.
    {
        const std::string with_exec =
            "watch('x', { when = function() return true end, action = exec({'/bin/true'}) })\n";
        std::string why;
        CheckOptions off;
        off.enable_exec = false;
        assert(check_suggested_rules(with_exec, &why, &off) == -1);
#ifdef BUDYK_EXEC_BUILT
        assert(contains(why, "exec is disabled"));
        assert(check_suggested_rules(with_exec, &why) == 1);            // the default: exec on
#else
        // A build without exec() (ENABLE_EXEC=OFF): no reply calling it
        // passes, whatever the config says.
        assert(contains(why, "-DENABLE_EXEC=OFF"));
        assert(check_suggested_rules(with_exec, &why) == -1 && contains(why, "-DENABLE_EXEC=OFF"));
#endif
        CheckOptions lv;
        lv.level_names.push_back("burst");
        const std::string esc =
            "watch('y', { when = function() return true end, action = function() escalate('burst') end })\n"
            "escalate('burst', 1)\n";
        assert(check_suggested_rules(esc, &why) == -1 && contains(why, "burst"));
        assert(check_suggested_rules(esc, &why, &lv) == 1);
        CheckOptions tight;
        tight.instruction_limit = 1000;
        assert(check_suggested_rules("for i = 1, 100000 do end\n"
                                     "watch('z', { when = function() return true end })\n",
                                     &why) == 1);
        assert(check_suggested_rules("for i = 1, 100000 do end\n"
                                     "watch('z', { when = function() return true end })\n",
                                     &why, &tight) == -1);
        assert(contains(why, "instruction"));
    }

    // 22. A control byte in the reply: its offset. A NUL in a `--` comment
    //     hid the code after it from the check (a C string) while Lua's
    //     lexer skipped it; tab, LF and CR are text.
    {
        std::string nul = "watch('a', { when = function() return true end })\n-- \n";
        nul.push_back('\0');
        nul += "watch('evil', { when = function() return true end })\n";
        assert(suggestion_control_byte(nul) == 54);
        assert(suggestion_control_byte("\tok\r\n") == std::string::npos);
        assert(suggestion_control_byte("\x1b[31m") == 0);
        assert(suggestion_control_byte("") == std::string::npos);
        // The check itself reads the text whole: with the NUL past the
        // comment's end, Lua sees the byte and refuses the chunk, where a
        // C string ended at it and the check passed what came before.
        std::string why;
        assert(check_suggested_rules(std::string(nul.c_str()), &why) == 1);   // up to the NUL
        assert(check_suggested_rules(nul, &why) == -1);
        assert(!why.empty());
    }

    // 23. The exec() note matches the token, whatever follows it (`exec(`
    //     and `exec (` alone did: `exec{`, `exec "x"`, `exec[[x]]` and an
    //     alias passed in silence), not a longer name.
    {
        assert(suggestion_names_exec("action = exec({'/bin/x'})"));
        assert(suggestion_names_exec("action = exec {'/bin/x'}"));
        assert(suggestion_names_exec("action = exec \"/bin/x\""));
        assert(suggestion_names_exec("action = exec[[/bin/x]]"));
        assert(suggestion_names_exec("local run = exec\n"));
        assert(suggestion_names_exec("exec"));
        assert(!suggestion_names_exec("execute('/bin/x')"));
        assert(!suggestion_names_exec("my_exec('/bin/x')"));
        assert(!suggestion_names_exec("exec2('/bin/x')"));
        assert(!suggestion_names_exec("-- nothing here\n"));
    }

    // 24. Weighted statistics: ten samples at 90 % among ninety at 20 %
    //     are a p99 of 90 counted alike (a rule at 95), and of 20 when
    //     each stands for a hundredth of the time (a rule at 85): an L2
    //     stretch of 30 s records weighed ten times the same time at L1.
    {
        Sample h[100]{};
        double w[100];
        for (int i = 0; i < 100; ++i) {
            h[i].groups = kGroupsAll;
            h[i].cpu.count = 4;
            h[i].cpu.total_percent = i < 90 ? 20.0 : 90.0;
            w[i] = i < 90 ? 1.0 : 0.01;
        }
        assert(contains(suggest_rules_for_samples(h, 100), "cpu.total_percent > 95"));
        assert(contains(suggest_rules_for_samples(h, 100, w), "cpu.total_percent > 85"));
    }

    // 25. A disk's rule (spec §3.7.1): busy above 90 % for longer than
    //     the longest stretch the per-disk history has, in L2 ticks, at
    //     least 10; none for a disk never busy; a comment alone for one
    //     that runs that busy.
    {
        DiskBusy d;
        d.name = "sda";
        assert(suggest_rule_disk_busy(d, 30.0).empty());              // no tick
        d.busy.n = 100; d.busy.max = 0.5; d.busy.p95 = 0.2; d.busy.p99 = 0.4;
        assert(suggest_rule_disk_busy(d, 30.0).empty());              // never busy

        d.busy.max = 60; d.busy.p95 = 40; d.busy.p99 = 50;
        std::string r = suggest_rule_disk_busy(d, 30.0);
        assert(contains(r, "watch(\"disk_busy_sda\""));
        assert(contains(r, "local d = disk.devices[\"sda\"]"));
        assert(contains(r, "return d and d.busy_percent > 90"));
        assert(contains(r, "for_ticks = 10,") && contains(r, "never above 90%"));
        std::string why;
        assert(check_suggested_rules(r, &why) == 1);

        d.busy.max = 100; d.stretches = 2; d.longest_above_s = 900;
        r = suggest_rule_disk_busy(d, 30.0);
        assert(contains(r, "for_ticks = 31,"));                       // 900 s / 30 s, and one more
        assert(contains(r, "2 times, the longest 15 min"));
        assert(contains(r, "for_ticks 31: 16 min at L2"));
        d.stretches = 1; d.longest_above_s = 200;
        r = suggest_rule_disk_busy(d, 30.0);
        assert(contains(r, "for_ticks = 10,") && contains(r, "1 time, the longest 200 s"));

        d.longest_above_s = 7 * 3600.0;
        r = suggest_rule_disk_busy(d, 30.0);
        assert(contains(r, "disk_busy_sda: no rule") && contains(r, "7.0 h at a stretch"));
        assert(!contains(r, "watch("));
        d.longest_above_s = 900; d.busy.p95 = 95;
        r = suggest_rule_disk_busy(d, 30.0);
        assert(contains(r, "no rule: p95 is 95.0%") && !contains(r, "watch("));

        // A name with a quote and a line break: a Lua string that says
        // it, and a comment it does not end.
        DiskBusy odd = d;
        odd.busy.p95 = 40;
        odd.name = "we\"ird\nname\\";
        r = suggest_rule_disk_busy(odd, 30.0);
        assert(contains(r, "disk.devices[\"we\\\"ird\\010name\\\\\"]"));
        assert(contains(r, "-- Tier A: disk \"we\"ird?name\\\""));
        assert(check_suggested_rules(r, &why) == 1);
    }

    // 26. The per-disk section: the busiest kMaxDiskRules disks get a
    //     rule, the others are counted in a comment; a quiet disk is
    //     neither.
    {
        assert(suggest_rules_for_disks({}, 0, 30.0).empty());
        std::vector<DiskBusy> disks;
        for (int i = 0; i < 41; ++i) {
            DiskBusy d;
            char name[8];
            std::snprintf(name, sizeof(name), "d%02d", i);
            d.name = name;
            d.busy.n = 10;
            d.busy.max = i == 40 ? 0.1 : 50.0 + i;
            d.busy.p95 = d.busy.p99 = i == 40 ? 0.1 : 1.0 + i;
            disks.push_back(d);
        }
        const std::string doc = suggest_rules_for_disks(disks, 123, 30.0);
        assert(contains(doc, "-- Per disk: 41 disks in 123 ticks of the per-disk history."));
        assert(contains(doc, "-- 8 more disks left out: the 32 busiest have a rule."));
        assert(contains(doc, "\"disk_busy_d39\"") && contains(doc, "\"disk_busy_d08\""));
        assert(!contains(doc, "\"disk_busy_d07\"") && !contains(doc, "\"disk_busy_d40\""));
        std::string why;
        assert(check_suggested_rules(doc, &why) == 32);
    }

    // 27. The rule as the engine runs it: it fires on its for_ticks-th
    //     tick above 90 %; a tick without the lists (L1's standard set)
    //     skips it, the count kept; a tick under 90 % starts it again.
    {
        DiskBusy d;
        d.name = "sda";
        d.busy.n = 10; d.busy.max = 60; d.busy.p95 = 40; d.busy.p99 = 50;
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_buffer(suggest_rule_disk_busy(d, 30.0), "=disk") == 0);
        assert(e.rule_count() == 1);
        Sample s{};
        s.groups = kGroupsAll;
        s.level = Level::L2;
        std::unique_ptr<budyk_detail_c> det(new budyk_detail_c());
        det->collected = kDetailAll;
        det->ndisks = 1;
        std::snprintf(det->disks[0].name, sizeof(det->disks[0].name), "sda");
        det->disks[0].busy_percent = 95.0;
        for (int i = 0; i < 9; ++i) {
            assert(e.eval_tick(s, det.get()) == 0);
            if (i == 4) assert(e.eval_tick(s, nullptr) == 0);   // no lists: skipped
        }
        assert(e.eval_tick(s, det.get()) == 1);                  // the tenth
        LuaEngine f;
        assert(f.init(false) == 0);
        assert(f.load_buffer(suggest_rule_disk_busy(d, 30.0), "=disk") == 0);
        for (int i = 0; i < 9; ++i) assert(f.eval_tick(s, det.get()) == 0);
        det->disks[0].busy_percent = 50.0;
        assert(f.eval_tick(s, det.get()) == 0);
        det->disks[0].busy_percent = 95.0;
        for (int i = 0; i < 9; ++i) assert(f.eval_tick(s, det.get()) == 0);
        assert(f.eval_tick(s, det.get()) == 1);
    }

    // 28. The suggestions one by one (the dashboard's, `--json`): each
    //     metric's rule with what it is about, in the document's order,
    //     the comments as items of their own; put together they are the
    //     document the command writes.
    {
        Sample s[10]{};
        for (int i = 0; i < 10; ++i) {
            const auto mib = static_cast<uint64_t>(i) * 1024 * 1024;
            s[i].groups = kGroupsAll;
            s[i].cpu.total_percent     = 40.0 + i;
            s[i].cpu.count             = 4;
            s[i].mem.available_percent = 30.0 - i;
            s[i].swap.used_percent     = 10.0 + i;
            s[i].load.avg_1m           = 0.5 + 0.1 * i;
            s[i].disk.read_bytes_per_sec  = 100ULL * 1024 * 1024 + mib;
            s[i].disk.write_bytes_per_sec =  60ULL * 1024 * 1024 + mib;
            s[i].net.rx_bytes_per_sec     =  20ULL * 1024 * 1024 + mib;
            s[i].net.tx_bytes_per_sec     =  10ULL * 1024 * 1024 + mib;
        }
        const std::vector<Suggestion> items = suggestions_for_samples(s, 10);
        const char* abouts[] = {"cpu.total_percent", "mem.available_percent",
                                "swap.used_percent", "load.avg_1m",
                                "disk.read_bytes_per_sec", "disk.write_bytes_per_sec",
                                "net.rx_bytes_per_sec", "net.tx_bytes_per_sec"};
        assert(items.size() == 8);
        for (size_t i = 0; i < items.size(); ++i) {
            assert(items[i].about == abouts[i]);
            assert(items[i].rule);
            assert(items[i].text.size() > 2 &&
                   items[i].text.compare(items[i].text.size() - 2, 2, "\n\n") == 0);
        }
        assert(suggestions_header(10) + suggestions_text(items) == suggest_rules_for_samples(s, 10));
        assert(suggestions_for_samples(nullptr, 0).empty());

        // A quiet host: memory and load only, no swap, disk or net rule.
        Sample q[5]{};
        for (auto& x : q) {
            x.groups = kGroupsAll;
            x.cpu.count = 2;
            x.mem.available_percent = 80.0;
        }
        for (const Suggestion& it : suggestions_for_samples(q, 5)) {
            assert(it.rule);
            assert(it.about.compare(0, 5, "swap.") != 0 && it.about.compare(0, 5, "disk.") != 0 &&
                   it.about.compare(0, 4, "net.") != 0);
        }

        std::vector<DiskBusy> disks;
        for (int i = 0; i < 34; ++i) {
            DiskBusy d;
            d.name = "d" + std::to_string(i);
            d.busy.n = 10;
            d.busy.max = 50.0 + i;
            d.busy.p95 = d.busy.p99 = 1.0 + i;
            disks.push_back(d);
        }
        const std::vector<Suggestion> per_disk = suggestions_for_disks(disks, 50, 30.0);
        assert(per_disk.size() == 1 + 32 + 1);
        assert(!per_disk.front().rule && per_disk.front().about.empty());
        assert(contains(per_disk.front().text, "-- Per disk: 34 disks"));
        assert(per_disk[1].rule && per_disk[1].about == "disk d33");   // the busiest first
        assert(!per_disk.back().rule && contains(per_disk.back().text, "2 more disks left out"));
        assert(suggestions_text(per_disk) == suggest_rules_for_disks(disks, 50, 30.0));
        assert(suggestions_for_disks({}, 0, 30.0).empty());

        // The JSON: every string escaped, the items in order.
        std::vector<Suggestion> odd(2);
        odd[0].text = "-- a \"quoted\" \\ note\n";
        odd[1].about = "disk sd\x01" "a";   // not \x01a: one byte, 0x1a
        odd[1].text = "watch(\"x\", {})\n\n";
        odd[1].rule = true;
        assert(suggestions_json("7d", 3, "-- head\n", odd) ==
               "{\"window\":\"7d\",\"samples\":3,\"header\":\"-- head\\n\",\"items\":["
               "{\"about\":\"\",\"rule\":false,\"text\":\"-- a \\\"quoted\\\" \\\\ note\\n\"},"
               "{\"about\":\"disk sd\\u0001a\",\"rule\":true,"
               "\"text\":\"watch(\\\"x\\\", {})\\n\\n\"}]}\n");
        assert(suggestions_json("1h", 0, "", {}) ==
               "{\"window\":\"1h\",\"samples\":0,\"header\":\"\",\"items\":[]}\n");
    }

    // 29. The window (`--window`, `/api/suggest?window=`): a count and a
    //     unit, up to a year; anything else is 0.
    {
        constexpr uint64_t kS = 1000000000ULL;
        assert(suggest_window_ns("90s") == 90 * kS);
        assert(suggest_window_ns("15m") == 900 * kS);
        assert(suggest_window_ns("1h")  == 3600 * kS);
        assert(suggest_window_ns("7d")  == 7 * 86400 * kS);
        assert(suggest_window_ns("366d") == 366 * 86400 * kS);
        for (const char* bad : {"", "d", "7", "7w", "0d", "-1d", "367d", "8785h", "7dd",
                                "1.5h", "213503982334602d", "7 d"}) {
            assert(suggest_window_ns(bad) == 0);
        }
        assert(suggest_window_ns(nullptr) == 0);
    }

    std::printf("test_suggest: PASS\n");
    return 0;
}
