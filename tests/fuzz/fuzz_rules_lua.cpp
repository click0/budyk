// SPDX-License-Identifier: BSD-3-Clause
// A Lua rules file as budyk serve loads it: the sandbox (spec §3.6.3,
// CLAUDE.md's design decision 1) and its bindings on anything a rules
// file can hold. If it loads, a few ticks run: a sample with every
// group, one with none (the rules skip what it lacks), one with the
// detail lists, each tick's `files` too, and the alerts they raise are
// taken. The engine's heap stays within its limit, the alerts' names
// and messages within theirs, the queue within kMaxPendingAlerts, and
// the counts of the state saved, loaded into an engine of the same
// rules, are counts its rules can hold.
//
// The limits are small, rules.limits as an operator could set them: a
// call's instructions, and the heap, which bounds the strings that C
// work an instruction does not count runs over (a tonumber() of a long
// string of digits, a comparison). A call may take a second and more by
// design (LuaEngine::cpu_limit_ns(), ten times that sanitized), so the
// target keeps an input well inside run.sh's 10 s: a rules file of more
// than kMaxRules is loaded and not run, and the ticks stop after kBudget
// of CPU. Eight rules of tonumber() over the longest string of digits
// the heap holds took 1.5 s under ASan.

#include "core/metric_set.h"
#include "core/sample.h"
#include "rules/lua_engine.h"
#include "security/file_watcher.h"
#include "tmpdir.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

using namespace budyk;

namespace {

constexpr uint64_t kInstructions = 5000;
constexpr size_t   kMemory       = 256u << 10;   // 256 KiB
constexpr int      kTicks        = 3;
constexpr int      kMaxRules     = 8;
constexpr double   kBudget       = 0.25;         // s of CPU for the ticks
constexpr size_t   kCutMark      = 40;           // " … (N bytes cut)"

double cpu_now() {
    struct timespec ts{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) / 1e9;
}

void fill_detail(budyk_detail_c* d) {
    std::memset(d, 0, sizeof(*d));
    d->collected = kDetailAll;
    d->ncores = 2;
    d->cores[0].total_percent = 40.0;
    d->cores[1].total_percent = 3.0;
    d->cores[1].id = 1;
    d->ndisks = 1;
    std::snprintf(d->disks[0].name, sizeof(d->disks[0].name), "sda");
    d->disks[0].busy_percent = 77.0;
    d->nifaces = 1;
    std::snprintf(d->ifaces[0].name, sizeof(d->ifaces[0].name), "eth0");
    d->ifaces[0].up = 1;
    d->nmounts = 1;
    std::snprintf(d->mounts[0].mount, sizeof(d->mounts[0].mount), "/");
    d->mounts[0].used_percent = 91.0;
    d->nprocs = 1;
    d->procs[0].pid = 42;
    std::snprintf(d->procs[0].name, sizeof(d->procs[0].name), "busy");
    d->procs[0].cpu_percent = 99.0;
    d->procs[0].state = 'R';
    d->npools = 1;
    std::snprintf(d->pools[0].name, sizeof(d->pools[0].name), "tank");
    std::snprintf(d->pools[0].state, sizeof(d->pools[0].state), "DEGRADED");
    d->ndatasets = 1;
    std::snprintf(d->datasets[0].name, sizeof(d->datasets[0].name), "tank/home dir");
    d->datasets[0].write_bytes_per_sec = 1u << 20;
    // A jail with RACCT and a limit or two, and one without.
    d->ngpus = 2;
    std::snprintf(d->gpus[0].name, sizeof(d->gpus[0].name), "Tesla T4");
    d->gpus[0].found = BUDYK_GPU_ALL;
    d->gpus[0].util_percent = 97;
    d->gpus[0].celsius = 81;
    d->gpus[1].index = 1;                    // reports nothing: nil
    d->nzpools = 2;
    std::snprintf(d->zpools[0].name, sizeof(d->zpools[0].name), "tank");
    std::snprintf(d->zpools[0].state, sizeof(d->zpools[0].state), "DEGRADED");
    d->zpools[0].found = BUDYK_ZPOOL_ALL;
    d->zpools[0].size = 1000;
    d->zpools[0].allocated = 910;
    d->zpools[0].errors = 3;
    std::snprintf(d->zpools[1].name, sizeof(d->zpools[1].name), "gone");   // told nothing: nil
    d->nvdevs = 2;
    std::snprintf(d->vdevs[0].name, sizeof(d->vdevs[0].name), "tank/mirror-0");
    std::snprintf(d->vdevs[1].name, sizeof(d->vdevs[1].name), "tank/sda");
    d->vdevs[1].depth = d->vdevs[1].leaf = 1;
    d->vdevs[1].checksum_errors = 3;
    d->nspaces = 1;
    std::snprintf(d->spaces[0].name, sizeof(d->spaces[0].name), "tank/home");
    d->spaces[0].used = 95;
    d->spaces[0].available = 5;
    d->njails = 2;
    std::snprintf(d->jails[0].name, sizeof(d->jails[0].name), "www");
    d->jails[0].jid = 1;
    d->jails[0].processes = 3;
    d->jails[0].has_racct = 1;
    for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
        d->jails[0].racct[r] = 100 * static_cast<uint64_t>(r + 1);
        d->jails[0].racct_limit[r] = BUDYK_RACCT_NO_LIMIT;
    }
    d->jails[0].racct_limit[BUDYK_RACCT_MEMORYUSE] = 120;
    d->jails[0].racct_limit[BUDYK_RACCT_PCPU] = 800;
    d->jails[0].vnet = 1;
    d->jails[0].has_net = 1;
    d->jails[0].rx_bytes_per_sec = 4096;
    d->jails[0].tx_packets_per_sec = 1.5;
    std::snprintf(d->jails[1].name, sizeof(d->jails[1].name), "plain");
    d->jails[1].jid = 2;
    for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) d->jails[1].racct_limit[r] = BUDYK_RACCT_NO_LIMIT;
}

void engine(LuaEngine* e) {
    assert(e->init(false) == 0);                     // exec() off: nothing is run
    e->set_limits(kInstructions, kMemory);
    e->set_level_names({"L1", "L2", "L3", "burst"});
}

void check_alerts(LuaEngine* e) {
    const auto alerts = e->take_alerts();
    assert(alerts.size() <= LuaEngine::kMaxPendingAlerts);
    // Cut to their limits, then marked " … (N bytes cut)".
    for (const auto& a : alerts) {
        assert(a.rule.size() <= LuaEngine::kMaxAlertNameBytes + kCutMark);
        assert(a.message.size() <= LuaEngine::kMaxAlertMessageBytes + kCutMark);
    }
    (void)e->take_escalations();
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static const std::string dir = budyk_fuzz::tmpdir("fuzz_rules_lua");
    static budyk_detail_c detail;
    fill_detail(&detail);
    const std::string code(reinterpret_cast<const char*>(data), size);

    LuaEngine e;
    engine(&e);
    const int rc = e.load_buffer(code, "=rules");
    assert(e.memory_used() <= e.memory_limit());
    check_alerts(&e);
    if (rc != 0 || e.rule_count() > kMaxRules) {
        e.shutdown();
        return 0;
    }

    FileWatchState files;
    files.watched.push_back("/etc/passwd");
    files.modifies["/etc/passwd"] = 2;
    files.tampered_this_tick.insert("/etc/passwd");
    e.set_file_state(files);

    const double t0 = cpu_now();
    Sample s{};
    s.level = Level::L3;
    s.cpu.total_percent     = 95.0;
    s.mem.available_percent = 3.0;
    for (int i = 0; i < kTicks && cpu_now() - t0 < kBudget; ++i) {
        s.timestamp_nanos += 1000000000;
        s.groups = i == 1 ? 0 : kGroupsAll;
        (void)e.eval_tick(s, i == 2 ? &detail : nullptr);
        assert(e.memory_used() <= e.memory_limit());
        check_alerts(&e);
        if (cpu_now() - t0 >= kBudget) break;
        (void)e.eval_files(s);
        assert(e.memory_used() <= e.memory_limit());
        check_alerts(&e);
    }

    const std::string state = dir + "/rule_state.tsv";
    if (e.save_state(state.c_str()) == 0) {
        // The same text may not load alike (a rule that reads the heap's
        // state, collectgarbage("count")): only one that does is checked.
        LuaEngine back;
        engine(&back);
        if (back.load_buffer(code, "=rules") == 0 && back.rule_count() == e.rule_count()) {
            (void)back.load_state(state.c_str());
            for (const LuaRule& r : back.rules()) {
                assert(r.consecutive_hits >= 0 &&
                       r.consecutive_hits < (r.for_ticks > 1 ? r.for_ticks : 1));
                assert(r.cooldown_remaining >= 0 && r.cooldown_remaining <= r.cooldown_ticks);
            }
        }
        back.shutdown();
    }
    e.shutdown();
    return 0;
}
