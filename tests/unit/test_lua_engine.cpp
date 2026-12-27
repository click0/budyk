// SPDX-License-Identifier: BSD-3-Clause
#include "core/sample.h"
#include "core/metric_set.h"
#include "rules/lua_engine.h"
#include "rules/alert.h"
#include "rules/cpu_meter.h"
#include "rules/freeze.h"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
}

#include <atomic>
#include <cassert>
#include <cerrno>
#include <memory>
#include <thread>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <vector>

using namespace budyk;

static Sample mk(double cpu_pct, double mem_avail_pct, double load1, double swap_used_pct) {
    Sample s{};
    s.groups                 = kGroupsAll;
    s.timestamp_nanos        = 1;
    s.level                  = Level::L3;
    s.cpu.total_percent      = cpu_pct;
    s.cpu.count              = 4;
    s.mem.available_percent  = mem_avail_pct;
    s.mem.total              = 16ULL << 30;
    s.mem.available          = 4ULL  << 30;
    s.swap.used_percent      = swap_used_pct;
    s.load.avg_1m            = load1;
    s.uptime_seconds         = 1234.5;
    return s;
}

static Sample mk_io(uint64_t disk_read, uint64_t disk_write,
                    uint64_t net_rx,    uint64_t net_tx) {
    Sample s                   = mk(0, 0, 0, 0);
    s.disk.read_bytes_per_sec  = disk_read;
    s.disk.write_bytes_per_sec = disk_write;
    s.disk.device_count        = 2;
    s.net.rx_bytes_per_sec     = net_rx;
    s.net.tx_bytes_per_sec     = net_tx;
    s.net.interface_count      = 3;
    return s;
}

int main() {
    // 1. Init / shutdown idempotent + rule_count starts at 0.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.rule_count() == 0);
        assert(e.last_fire_count() == 0);
        e.shutdown();

        // Re-init after shutdown works.
        assert(e.init(false) == 0);
        e.shutdown();
    }

    // 2. watch() registers a rule; eval_tick() returns fire count.
    {
        LuaEngine e;
        assert(e.init(false) == 0);

        const char* script =
            "watch('high_cpu', { when = function() return cpu.total_percent > 90 end })\n";
        assert(e.load_string(script) == 0);
        assert(e.rule_count() == 1);

        // Not firing.
        assert(e.eval_tick(mk(50.0, 80.0, 0.1, 0.0)) == 0);
        assert(e.last_fire_count() == 0);

        // Firing.
        assert(e.eval_tick(mk(95.0, 10.0, 2.5, 0.0)) == 1);
        assert(e.last_fire_count() == 1);
        assert(e.rules()[0].fire_count == 1);

        // Then a cooldown as long as for_ticks (spec §3.6.4): one tick.
        assert(e.rules()[0].cooldown_ticks == 1);
        assert(e.eval_tick(mk(95.0, 10.0, 2.5, 0.0)) == 0);

        // Firing again accumulates fire_count.
        assert(e.eval_tick(mk(95.0, 10.0, 2.5, 0.0)) == 1);
        assert(e.rules()[0].fire_count == 2);

        e.shutdown();
    }

    // 3. Multiple rules in one eval_tick, independent state.
    {
        LuaEngine e;
        assert(e.init(false) == 0);

        const char* script =
            "watch('cpu_hot',   { when = function() return cpu.total_percent > 80 end })\n"
            "watch('mem_low',   { when = function() return mem.available_percent < 5 end })\n"
            "watch('load_high', { when = function() return load.avg_1m > 4.0 end })\n";
        assert(e.load_string(script) == 0);
        assert(e.rule_count() == 3);

        // Only cpu_hot + load_high fire.
        assert(e.eval_tick(mk(85.0, 50.0, 5.0, 10.0)) == 2);

        // Only mem_low fires.
        assert(e.eval_tick(mk(10.0, 2.0, 0.1, 0.0)) == 1);

        e.shutdown();
    }

    // 4. Sandbox: io / os / require / loadfile / dofile / load are all nil.
    {
        LuaEngine e;
        assert(e.init(false) == 0);

        // `load` is the load-average group (a table from the start, as
        // every sample global is); the function of that name is not there.
        const char* script =
            "results = {}\n"
            "for _, name in ipairs({'io','os','require','loadfile','dofile'}) do\n"
            "  results[#results + 1] = tostring(_G[name] == nil)\n"
            "end\n"
            "results[#results + 1] = tostring(type(load) == 'table')\n"
            "all_nil = (table.concat(results, ',') == 'true,true,true,true,true,true')\n";
        assert(e.load_string(script) == 0);

        // Register a rule that exposes all_nil — simplest way to read back a boolean.
        assert(e.load_string(
            "watch('sandbox_check', { when = function() return all_nil == true end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);

        e.shutdown();
    }

    // 5. Lua-function action fires side effects.
    {
        LuaEngine e;
        assert(e.init(false) == 0);

        const char* script =
            "counter = 0\n"
            "watch('bump', {\n"
            "  when   = function() return cpu.total_percent > 50 end,\n"
            "  action = function() counter = counter + 1 end,\n"
            "  cooldown = 0\n"
            "})\n"
            "watch('observer', { when = function() return counter >= 2 end })\n";
        assert(e.load_string(script) == 0);

        // First tick: bump fires, observer doesn't (counter=1).
        assert(e.eval_tick(mk(60, 0, 0, 0)) == 1);
        // Second tick: bump fires, observer fires (counter=2).
        assert(e.eval_tick(mk(60, 0, 0, 0)) == 2);

        e.shutdown();
    }

    // 6. exec() is rejected when not enabled.
    {
        LuaEngine e;
        assert(e.init(/*enable_exec*/ false) == 0);
        // A rule that calls exec() in its when() — pcall catches the error
        // and returns nil/false → rule doesn't fire, engine keeps running.
        assert(e.load_string(
            "watch('uses_exec', { when = function() exec('/bin/true'); return true end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 0);

        e.shutdown();
    }

    // 6b. ENABLE_EXEC: with it, init(true) turns exec() on; a build
    //     without it (-DENABLE_EXEC=OFF) has none to turn on: exec()
    //     raises kExecNotBuilt in a rule and runs nothing, and written in
    //     the rules file it fails the load.
    {
        LuaEngine e;
        assert(e.init(/*enable_exec*/ true) == 0);
        assert(e.exec_enabled() == budyk::kExecBuilt);
#ifndef BUDYK_EXEC_BUILT
        char tmpl[] = "/tmp/budyk_noexec_XXXXXX";
        const char* dir = ::mkdtemp(tmpl);
        assert(dir != nullptr);
        const std::string marker = std::string(dir) + "/ran";
        const std::string rules =
            "watch('uses_exec', { cooldown = 0, when = function()\n"
            "  return exec({'/bin/sh', '-c', 'touch " + marker + "'}, { timeout = 5, wait = true }).ok\n"
            "end })\n";
        assert(e.load_string(rules.c_str()) == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 0);
        assert(e.rules()[0].last_error.find("-DENABLE_EXEC=OFF") != std::string::npos);
        assert(access(marker.c_str(), F_OK) != 0);
        assert(e.exec_worker().completed() == 0);
        assert(e.load_string("x = exec('/bin/true')") != 0);
        assert(e.last_error().find("-DENABLE_EXEC=OFF") != std::string::npos);
        ::rmdir(dir);
#endif
        e.shutdown();
    }

    // 7. Bad Lua rejected at load.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string("this is not valid lua !@#") != 0);
        assert(e.rule_count() == 0);
        e.shutdown();
    }

    // 8. for_ticks — rule requires N consecutive hits before it fires.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        const char* script =
            "watch('sustained', {\n"
            "  when      = function() return cpu.total_percent > 50 end,\n"
            "  for_ticks = 3,\n"
            "  cooldown  = 0,\n"
            "})\n";
        assert(e.load_string(script) == 0);

        // First two ticks do not fire — counter is still ramping.
        Sample hot = mk(60, 0, 0, 0);
        assert(e.eval_tick(hot) == 0);
        assert(e.rules()[0].consecutive_hits == 1);
        assert(e.eval_tick(hot) == 0);
        assert(e.rules()[0].consecutive_hits == 2);
        // Third consecutive true fires; counter resets.
        assert(e.eval_tick(hot) == 1);
        assert(e.rules()[0].consecutive_hits == 0);
        assert(e.rules()[0].fire_count       == 1);

        e.shutdown();
    }

    // 9. Breaking the streak resets consecutive_hits.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('streak', {\n"
            "  when = function() return cpu.total_percent > 50 end,\n"
            "  for_ticks = 3, cooldown = 0\n"
            "})\n") == 0);

        assert(e.eval_tick(mk(60, 0, 0, 0)) == 0);    // hit 1
        assert(e.eval_tick(mk(60, 0, 0, 0)) == 0);    // hit 2
        assert(e.eval_tick(mk(10, 0, 0, 0)) == 0);    // reset
        assert(e.rules()[0].consecutive_hits == 0);
        assert(e.eval_tick(mk(60, 0, 0, 0)) == 0);    // hit 1 again
        assert(e.rules()[0].fire_count       == 0);
        e.shutdown();
    }

    // 10. Cooldown: after fire, subsequent ticks are skipped for N ticks
    //     and the rule's action is not re-run.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "fires = 0\n"
            "watch('cd', {\n"
            "  when      = function() return cpu.total_percent > 50 end,\n"
            "  for_ticks = 1,\n"
            "  cooldown  = 3,\n"
            "  action    = function() fires = fires + 1 end,\n"
            "})\n") == 0);

        assert(e.eval_tick(mk(60, 0, 0, 0)) == 1);             // fire #1
        assert(e.rules()[0].cooldown_remaining == 3);
        // Next three ticks skipped — even though condition still true.
        assert(e.eval_tick(mk(60, 0, 0, 0)) == 0);
        assert(e.eval_tick(mk(60, 0, 0, 0)) == 0);
        assert(e.eval_tick(mk(60, 0, 0, 0)) == 0);
        assert(e.rules()[0].cooldown_remaining == 0);
        // Cooldown expired — next hit fires again.
        assert(e.eval_tick(mk(60, 0, 0, 0)) == 1);             // fire #2

        // The Lua-side action counter should be exactly fire_count.
        assert(e.load_string(
            "watch('observer', { when = function() return fires == 2 end })\n") == 0);
        assert(e.eval_tick(mk(10, 0, 0, 0)) == 1);
        e.shutdown();
    }

    // 11. for_ticks=0 is clamped to 1 (backwards-compatible with existing
    //     rules), and so is the cooldown it brings.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('default', { when = function() return true end, for_ticks = 0 })\n") == 0);
        assert(e.rules()[0].for_ticks == 1 && e.rules()[0].cooldown_ticks == 1);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        e.shutdown();
    }

#ifdef BUDYK_EXEC_BUILT   // exec() in the build: ENABLE_EXEC (6b without it)
    // 11b. exec(cmd, { wait = true }) in a rule — Lua gets a result table
    //      for /bin/true / /bin/false. Engine is initialised with
    //      enable_exec=true.
    {
        LuaEngine e;
        assert(e.init(/*enable_exec*/ true) == 0);
        const bool have_true  = access("/bin/true",  X_OK) == 0;
        const bool have_false = access("/bin/false", X_OK) == 0;

        if (have_true) {
            assert(e.load_string(
                "watch('true_ok', { when = function()\n"
                "  local r = exec('/bin/true', { timeout = 5, wait = true })\n"
                "  return r.ok == true and r.exit_status == 0 and r.timed_out == false\n"
                "end })\n") == 0);
            assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        }
        if (have_false) {
            assert(e.load_string(
                "watch('false_ok', { when = function()\n"
                "  local r = exec('/bin/false', { timeout = 5, wait = true })\n"
                "  return r.exit_status == 1 and r.ok == false\n"
                "end })\n") == 0);
            // 'true_ok' is in its cooldown: the new rule fires alone.
            assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        }
        e.shutdown();
    }

    // 11c. exec() with an argv table — exec({'/bin/sh', '-c', 'exit 7'}, 5).
    {
        if (access("/bin/sh", X_OK) == 0) {
            LuaEngine e;
            assert(e.init(/*enable_exec*/ true) == 0);
            assert(e.load_string(
                "watch('sh7', { when = function()\n"
                "  local r = exec({'/bin/sh', '-c', 'exit 7'}, { timeout = 5, wait = true })\n"
                "  return r.exit_status == 7 and r.ok == false\n"
                "end })\n") == 0);
            assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
            e.shutdown();
        }
    }

    // 11d. Hardening — exec('true') without absolute path is rejected.
    {
        LuaEngine e;
        assert(e.init(/*enable_exec*/ true) == 0);
        assert(e.load_string(
            "ok, err = pcall(exec, 'true', 5)\n"
            "blocked = (ok == false and tostring(err):find('absolute') ~= nil)\n"
            "watch('no_relative', { when = function() return blocked end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        e.shutdown();
    }

    // 11e. Hardening — path traversal rejected ("/bin/../bin/true").
    {
        LuaEngine e;
        assert(e.init(/*enable_exec*/ true) == 0);
        assert(e.load_string(
            "ok, err = pcall(exec, '/bin/../bin/true', 5)\n"
            "blocked = (ok == false and tostring(err):find('traversal') ~= nil)\n"
            "watch('no_dotdot', { when = function() return blocked end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        e.shutdown();
    }

    // 11f. Hardening — allowlist denies /bin/true when only /bin/echo listed.
    {
        LuaEngine e;
        assert(e.init(/*enable_exec*/ true) == 0);
        e.set_exec_allowlist({"/bin/echo"});
        assert(e.load_string(
            "ok, err = pcall(exec, '/bin/true', 5)\n"
            "blocked = (ok == false and tostring(err):find('allowlist') ~= nil)\n"
            "watch('denied', { when = function() return blocked end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        e.shutdown();
    }

    // 11g. Hardening — allowlist permits exactly-matching path.
    if (access("/bin/true", X_OK) == 0) {
        LuaEngine e;
        assert(e.init(/*enable_exec*/ true) == 0);
        e.set_exec_allowlist({"/bin/true", "/bin/echo"});
        assert(e.load_string(
            "watch('allowed', { when = function()\n"
            "  local r = exec('/bin/true', { timeout = 5, wait = true })\n"
            "  return r.ok == true and r.exit_status == 0\n"
            "end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        e.shutdown();
    }

#endif // BUDYK_EXEC_BUILT
    // 12. Disk + net bindings — rules reference `disk.*` and `net.*` tables.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        const char* script =
            "watch('disk_hot', { when = function() return disk.read_bytes_per_sec > 10000000 end, cooldown = 0 })\n"
            "watch('net_hot',  { when = function() return net.tx_bytes_per_sec  > 1000000  end, cooldown = 0 })\n"
            "watch('iface_ok', { when = function() return net.interface_count   >= 2       end, cooldown = 0 })\n"
            "watch('devs_ok',  { when = function() return disk.device_count     >= 2       end, cooldown = 0 })\n";
        assert(e.load_string(script) == 0);
        assert(e.rule_count() == 4);

        // Idle — only iface_ok + devs_ok fire (2 IFs ≥ 2, 2 devs ≥ 2).
        assert(e.eval_tick(mk_io(0, 0, 0, 0)) == 2);

        // Disk hot + net hot also fire.
        assert(e.eval_tick(mk_io(20ULL*1024*1024, 0, 0, 5ULL*1024*1024)) == 4);

        // Only net_hot — disk quiet.
        assert(e.eval_tick(mk_io(0, 0, 0, 5ULL*1024*1024)) == 3);

        e.shutdown();
    }

    // 16. freeze() is disabled by default — calling it from a rule
    //     should raise an error and load_string therefore fails.
    {
        budyk::LuaEngine e;
        assert(e.init(/*enable_exec=*/false) == 0);
        // Run freeze() at file scope so the error surfaces from
        // load_string. We use pid 1 — gate runs before the actual kill.
        const int rc = e.load_string("freeze(1)\n");
        assert(rc != 0);   // luaL_error → load_string returns -2
        e.shutdown();
    }

    // 17. freeze() with engine.set_freeze_enabled(true) but the target's
    //     comm not in the allowlist → also rejected at gate time, never
    //     touches kill(). We point freeze() at our own pid (we know the
    //     name resolves) but list a name that doesn't match.
    {
        budyk::LuaEngine e;
        assert(e.init(false) == 0);
        e.set_freeze_enabled(true);
        e.set_freeze_allowlist({"this-name-definitely-does-not-match"});
        char buf[128];
        std::snprintf(buf, sizeof(buf), "freeze(%d)\n",
                      static_cast<int>(::getpid()));
        // load_string runs at the file scope; the gate error surfaces
        // as a luaL_error, which dostring reports as a non-zero rc.
        const int rc = e.load_string(buf);
        assert(rc != 0);
        e.shutdown();
    }

    // 17b. An allowlist entry longer than the kernel keeps of a process
    //      name (kCommMax) matches a process by its first kCommMax
    //      bytes: `postgres-checkpointer` never matched `postgres-checkp`.
    //      A child of ours has our name, cut to kCommMax when it is that
    //      long (Linux: "test_lua_engine" is 15); it is frozen and
    //      thawed through the longer entry, and refused through one that
    //      is not its prefix.
    {
        char comm[64] = {0};
        assert(budyk::proc_name_of(static_cast<int>(::getpid()), comm, sizeof(comm)) == 0);
        if (std::strlen(comm) == budyk::kCommMax) {
            const pid_t child = ::fork();
            assert(child >= 0);
            if (child == 0) {
                for (;;) ::pause();
            }
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                          "r = freeze(%d)\nassert(r.ok)\nassert(unfreeze(%d).ok)\n",
                          static_cast<int>(child), static_cast<int>(child));
            budyk::LuaEngine e;
            assert(e.init(false) == 0);
            e.set_freeze_enabled(true);
            e.set_freeze_allowlist({std::string(comm) + "_and_more"});
            assert(e.load_string(buf) == 0);                  // past the allowlist
            budyk::LuaEngine f;
            assert(f.init(false) == 0);
            f.set_freeze_enabled(true);
            std::string other(comm);
            other.back() = other.back() == 'x' ? 'y' : 'x';   // not the comm's prefix
            f.set_freeze_allowlist({other + "_and_more"});
            assert(f.load_string(buf) != 0);
            assert(f.last_error().find("not in allowlist") != std::string::npos);
            ::kill(child, SIGKILL);
            int status = 0;
            assert(::waitpid(child, &status, 0) == child);
        } else {
            std::printf("test_lua_engine: 17b skipped (comm '%s' is shorter than %zu)\n",
                        comm, budyk::kCommMax);
        }
    }

    // 18. `files` global is bound when set_file_state() has been
    //     called; rules can read .modifies / .tampered.
    {
        budyk::LuaEngine e;
        assert(e.init(false) == 0);

        budyk::FileWatchState st;
        st.modifies["/etc/sudoers"]            = 3;
        st.deletes ["/var/log/audit"]          = 1;
        st.tampered_this_tick.insert("/etc/sudoers");
        e.set_file_state(st);

        assert(e.load_string(R"(
            watch("sudoers_tamper", {
                when = function()
                    local f = files["/etc/sudoers"]
                    return f
                       and f.modifies == 3
                       and f.tampered == true
                end,
            })
        )") == 0);

        budyk::Sample s{};
        assert(e.eval_tick(s) == 1);
        e.shutdown();
    }

    // 18b. A watched file changed between ticks (eval_files()): only the
    //      rules that read `files` run; the others keep their sustain
    //      counts, and no cooldown counts down (a cooldown counts the
    //      level's ticks: a busy watched file passed a 5 h one in 15 s,
    //      and `return true` fired on every change). A configured path
    //      has an entry before its first event. count_down_cooldowns()
    //      is an idle tick's count.
    {
        budyk::LuaEngine e;
        assert(e.init(false) == 0);
        budyk::FileWatchState st;
        st.watched.push_back("/w");
        e.set_file_state(st);
        assert(e.load_string(R"(
            watch("const", { when = function() return true end, cooldown = 0 })
            watch("up",    { when = function() return uptime_seconds > 50 end,
                             for_ticks = 3, cooldown = 0 })
            watch("cool",  { when = function() return true end, cooldown = 3 })
            watch("f",     { when = function() return files["/w"].tampered end, cooldown = 0 })
            watch("cpu_f", { when = function()
                                 return files["/w"].tampered and cpu.total_percent >= 0
                             end, cooldown = 0 })
        )") == 0);
        budyk::Sample full{};
        full.groups         = budyk::kGroupsAll;
        full.uptime_seconds = 100;
        assert(e.eval_tick(full) == 2);                 // const, cool
        for (const auto& r : e.rules()) assert(r.last_error.empty());   // files["/w"] is there
        assert(e.rules()[1].consecutive_hits == 1);
        assert(e.rules()[2].cooldown_remaining == 3);

        st.tampered_this_tick.insert("/w");
        st.modifies["/w"] = 1;
        e.set_file_state(st);
        budyk::Sample fw{};
        fw.groups         = budyk::kGroupFileWatch;
        fw.uptime_seconds = 0;                           // would reset 'up' if it ran
        assert(e.eval_files(fw) == 1);                   // f; cpu_f skipped (no cpu)
        assert(e.rules()[0].fire_count == 1);            // const did not run
        assert(e.rules()[1].consecutive_hits == 1);      // up kept its count
        assert(e.rules()[2].cooldown_remaining == 3);    // no count down
        assert(e.rules()[3].fire_count == 1);
        assert(e.rules()[4].fire_count == 0 && e.rules()[4].last_error.empty());
        assert(e.eval_files(fw) == 1);                   // a second change: f again
        assert(e.rules()[2].cooldown_remaining == 3);

        e.count_down_cooldowns();
        assert(e.rules()[2].cooldown_remaining == 2);
        assert(e.eval_tick(full) == 3);                  // const, f, cpu_f (still tampered)
        assert(e.rules()[1].consecutive_hits == 2);
        assert(e.rules()[2].cooldown_remaining == 1);
        e.shutdown();
    }

    // 21. tampered_this_tick is cleared between ticks — a rule that
    //     fires on .tampered won't keep firing forever once the event
    //     drains. We seed a tampered path, eval once (fires), then
    //     hand in an "empty events" apply() and eval again (no fire).
    {
        budyk::LuaEngine e;
        assert(e.init(false) == 0);

        budyk::FileWatchState st;
        st.modifies["/etc/sudoers"] = 1;
        st.tampered_this_tick.insert("/etc/sudoers");
        e.set_file_state(st);

        assert(e.load_string(R"(
            watch("once", {
                when = function()
                    local f = files["/etc/sudoers"]
                    return f and f.tampered == true
                end,
            })
        )") == 0);

        budyk::Sample s{};
        assert(e.eval_tick(s) == 1);

        // Simulate a tick with no events — daemon would call
        // st.apply({}) which clears tampered_this_tick.
        st.apply({});
        e.set_file_state(st);
        assert(e.eval_tick(s) == 0);

        e.shutdown();
    }

    // 22. save_state / load_state — a rule mid-cooldown survives a
    //     simulated restart, so it does NOT re-fire immediately.
    {
        char tmpl[] = "/tmp/budyk_state_XXXXXX";
        int  fd     = ::mkstemp(tmpl);
        assert(fd >= 0);
        ::close(fd);

        const char* rule =
            "watch('hot', {\n"
            "  when = function() return cpu.total_percent > 90 end,\n"
            "  for_ticks = 1,\n"
            "  cooldown  = 5,\n"
            "})\n";

        // First engine: fire the rule once → cooldown_remaining = 5.
        {
            LuaEngine e;
            assert(e.init(false) == 0);
            assert(e.load_string(rule) == 0);
            assert(e.eval_tick(mk(95, 0, 0, 0)) == 1);   // fires
            assert(e.eval_tick(mk(95, 0, 0, 0)) == 0);   // in cooldown
            assert(e.rules()[0].cooldown_remaining > 0);
            assert(e.rules()[0].fire_count == 1);
            assert(e.save_state(tmpl) == 0);
            e.shutdown();
        }

        // Second engine ("after restart"): same rule, restore state.
        // The very next tick must NOT fire because cooldown persisted.
        {
            LuaEngine e;
            assert(e.init(false) == 0);
            assert(e.load_string(rule) == 0);
            assert(e.load_state(tmpl) == 0);
            assert(e.rules()[0].cooldown_remaining > 0);
            assert(e.rules()[0].fire_count == 1);        // counter restored
            // Condition is still hot, but cooldown blocks the fire.
            assert(e.eval_tick(mk(95, 0, 0, 0)) == 0);
            e.shutdown();
        }

        ::unlink(tmpl);
    }

    // 23. load_state on a missing file is a no-op success (fresh box).
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_state("/tmp/budyk_state_does_not_exist_zz") == 0);
        e.shutdown();
    }

    // 23b. load_state() keeps each count within what its rule holds now:
    //      hits at INT_MAX overflowed on the next hit, and a cooldown or a
    //      negative count past the rule's own (a file of an older for_ticks
    //      or cooldown, or another program's) kept it silent for as many
    //      ticks. Found by fuzz_state.
    {
        char tmpl[] = "/tmp/budyk_state_XXXXXX";
        const int fd = ::mkstemp(tmpl);
        assert(fd >= 0);
        const char text[] =
            "# budyk rule state v1\n"
            "99999999999\t2147483647\t4\thot\n"
            "-5\t-2147483648\t1\tcool\n"
            "7\t9\t2\tone\n";
        assert(::write(fd, text, sizeof(text) - 1) == static_cast<ssize_t>(sizeof(text) - 1));
        ::close(fd);
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('hot',  { when = function() return cpu.total_percent > 90 end,\n"
            "                for_ticks = 3, cooldown = 5, action = function() end })\n"
            "watch('cool', { when = function() return cpu.total_percent > 90 end,\n"
            "                for_ticks = 2, action = function() end })\n"
            "watch('one',  { when = function() return cpu.total_percent > 90 end,\n"
            "                cooldown = 0, action = function() end })\n") == 0);
        assert(e.load_state(tmpl) == 0);
        const auto& r = e.rules();
        assert(r[0].cooldown_remaining == 5 && r[0].consecutive_hits == 2 && r[0].fire_count == 4);
        assert(r[1].cooldown_remaining == 0 && r[1].consecutive_hits == 0 && r[1].fire_count == 1);
        assert(r[2].cooldown_remaining == 0 && r[2].consecutive_hits == 0 && r[2].fire_count == 2);
        // 'cool' fires on its second hot tick, 'one' on its first.
        assert(e.eval_tick(mk(95, 0, 0, 0)) == 1);
        assert(e.eval_tick(mk(95, 0, 0, 0)) == 2);
        e.shutdown();
        ::unlink(tmpl);
    }

    // 24. Alert channels survive shutdown()/init() — the dispatcher is a
    //     LuaEngine member, not tied to the Lua state. This is the exact
    //     invariant the SIGHUP reload path relies on: it must NOT
    //     re-register channels after the swap, or they duplicate and each
    //     alert fires N+1 times after N reloads. Regression guard for the
    //     channel-dup bug shipped in the initial SIGHUP PR.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        AlertChannel ch;
        ch.name = "test";
        ch.type = "ntfy";
        ch.url  = "http://127.0.0.1:0";
        ch.topic = "t";
        e.alerts().add_channel(ch);
        assert(e.alerts().channel_count() == 1);

        // Simulate a SIGHUP reload: save state, tear down the Lua VM,
        // re-init. The dispatcher (and its channels) must be untouched.
        e.shutdown();
        assert(e.alerts().channel_count() == 1);   // survives shutdown
        assert(e.init(false) == 0);
        assert(e.alerts().channel_count() == 1);   // survives re-init
        e.shutdown();
    }

    // 25. Default action (no `action`) sends alert(name, severity, message)
    //     using the rule's severity / message. Before this was fixed, the
    //     "alert" tag was stored but never acted on: rules fired, nothing
    //     was sent.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('hot', {\n"
            "  when     = function() return cpu.total_percent > 90 end,\n"
            "  severity = 'critical',\n"
            "  message  = 'CPU pegged',\n"
            "})\n") == 0);
        assert(e.eval_tick(mk(95, 50, 1, 0)) == 1);
        assert(e.alerts().dispatch_calls() == 1);
        assert(e.alerts().last_event().severity == AlertSeverity::Critical);
        assert(e.alerts().last_event().rule     == "hot");
        assert(e.alerts().last_event().message  == "CPU pegged");
        // Not firing → nothing sent.
        assert(e.eval_tick(mk(10, 50, 1, 0)) == 0);
        assert(e.alerts().dispatch_calls() == 1);
        e.shutdown();
    }

    // 26. `action = alert` (the builtin itself, the form the shipped
    //     examples and the old README used) means the "alert" action.
    //     Previously alert() was called with no arguments, raised inside
    //     pcall, and nothing was sent. Message defaults to the rule name;
    //     severity defaults to warning.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('bare', { when = function() return true end,"
            "                action = alert })\n") == 0);
        assert(e.eval_tick(mk(0, 50, 0, 0)) == 1);
        assert(e.alerts().dispatch_calls() == 1);
        assert(e.alerts().last_event().severity == AlertSeverity::Warning);
        assert(e.alerts().last_event().message  == "bare");
        e.shutdown();
    }

    // 27. action = "log" fires without dispatching an alert; a function
    //     action is still called and does its own thing.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "hits = 0\n"
            "watch('l', { when = function() return true end, action = 'log' })\n"
            "watch('f', { when = function() return true end,\n"
            "             action = function() hits = hits + 1 end })\n") == 0);
        assert(e.eval_tick(mk(0, 50, 0, 0)) == 2);
        assert(e.alerts().dispatch_calls() == 0);
        assert(e.load_string("assert(hits == 1)") == 0);
        e.shutdown();
    }

    // 28. Invalid rules fail at load time instead of silently doing
    //     nothing: an unknown action string, alone or in a list, an empty
    //     list, an unknown severity, a non-string message, a for_ticks or
    //     cooldown that is not a whole number in range. None of them
    //     registers a rule.
    {
        const char* bad[] = {
            "watch('t', { when = function() return true end, action = 'page' })",
            "watch('t', { when = function() return true end, action = { alert, 'page' } })",
            "watch('t', { when = function() return true end, action = { alert, 42 } })",
            "watch('t', { when = function() return true end, action = {} })",
            "watch('t', { when = function() return true end, action = 42 })",
            "watch('t', { when = function() return true end, severity = 'high' })",
            "watch('t', { when = function() return true end, message = 42 })",
            "watch('t', { when = function() return true end, for_ticks = 2.5 })",
            "watch('t', { when = function() return true end, for_ticks = -1 })",
            "watch('t', { when = function() return true end, for_ticks = 'x' })",
            "watch('t', { when = function() return true end, for_ticks = 1000001 })",
            "watch('t', { when = function() return true end, cooldown = -1 })",
            "watch('t', { when = function() return true end, cooldown = 0.5 })",
            "watch('t', { when = function() return true end, cooldown = {} })",
        };
        for (const char* code : bad) {
            LuaEngine e;
            assert(e.init(false) == 0);
            assert(e.load_string(code) != 0);
            assert(e.rule_count() == 0);
            // The error text is kept so the daemon can log it.
            assert(std::strstr(e.last_error().c_str(), "watch(t):") != nullptr);
            e.shutdown();
        }
    }

    // 29. severity is case-insensitive. cooldown defaults to for_ticks
    //     (spec §3.6.4): a rule that keeps holding fires once per
    //     2 * for_ticks ticks; cooldown = 0 fires on every hot tick.
    //     A whole number given as a string or a float counts.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('i', { when = function() return true end,"
            "             severity = 'INFO' })\n"
            "watch('three', { when = function() return true end, for_ticks = 3, action = 'log' })\n"
            "watch('every', { when = function() return true end, cooldown = 0, action = 'log' })\n"
            "watch('str', { when = function() return false end, for_ticks = '4', cooldown = 2.0 })\n") == 0);
        assert(e.rules()[0].cooldown_ticks == 1);
        assert(e.rules()[1].for_ticks == 3 && e.rules()[1].cooldown_ticks == 3);
        assert(e.rules()[2].cooldown_ticks == 0);
        assert(e.rules()[3].for_ticks == 4 && e.rules()[3].cooldown_ticks == 2);
        int fires_i = 0, fires_three = 0, fires_every = 0;
        for (int t = 0; t < 12; ++t) {
            e.eval_tick(mk(0, 50, 0, 0));
            fires_i     = static_cast<int>(e.rules()[0].fire_count);
            fires_three = static_cast<int>(e.rules()[1].fire_count);
            fires_every = static_cast<int>(e.rules()[2].fire_count);
        }
        assert(fires_i == 6 && fires_three == 2 && fires_every == 12);
        assert(e.alerts().dispatch_calls() == 6);
        assert(e.alerts().last_event().severity == AlertSeverity::Info);
        e.shutdown();
    }

    // 30. Custom-level conditions: compiled as `return (<expr>)` against
    //     the sample; true ones are reported by id, a compile error is
    //     reported, a runtime error counts as false.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.add_level_condition(4, "cpu.total_percent > 90") == 0);
        assert(e.add_level_condition(5, "load.avg_1m >= 0") == 0);
        assert(e.add_level_condition(6, "nosuch.field > 1") == 0);   // raises at runtime
        assert(e.add_level_condition(7, "cpu.total_percent >") == -2);
        assert(!e.last_error().empty());
        std::vector<uint8_t> active;
        e.eval_level_conditions(mk(95, 50, 1, 0), &active);
        assert(active.size() == 2 && active[0] == 4 && active[1] == 5);
        e.eval_level_conditions(mk(10, 50, 1, 0), &active);
        assert(active.size() == 1 && active[0] == 5);
        e.shutdown();
    }

    // 31. escalate(level, seconds): known names (case-insensitive) queue a
    //     request that take_escalations() hands over once; an unknown
    //     level or a bad duration raises, so the action fails and nothing
    //     is queued.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        e.set_level_names({"L1", "L2", "L3", "burst"});
        assert(e.load_string(
            "watch('a', { when = function() return true end,"
            "             action = function() escalate('BURST', 5) end, cooldown = 0 })\n"
            "watch('b', { when = function() return true end,"
            "             action = function() escalate('L3') end, cooldown = 0 })\n"
            "watch('c', { when = function() return true end,"
            "             action = function() escalate('nope', 5) end, cooldown = 0 })\n"
            "watch('d', { when = function() return true end,"
            "             action = function() escalate('burst', 0) end, cooldown = 0 })\n") == 0);
        assert(e.eval_tick(mk(0, 50, 0, 0)) == 4);
        auto esc = e.take_escalations();
        assert(esc.size() == 2);
        assert(esc[0].level == "BURST" && esc[0].seconds == 5);
        assert(esc[1].level == "L3"    && esc[1].seconds == 60);   // default
        assert(e.take_escalations().empty());
        e.shutdown();
    }

    // 32. Instruction limit: a when() that never returns is cut off with
    //     an error on that rule only; the other rules still evaluate,
    //     and the next tick runs normally. load_string gets the same
    //     treatment for a loop at file level.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.instruction_limit() == LuaEngine::kDefaultInstructionLimit);
        e.set_limits(200000, LuaEngine::kDefaultMemoryLimit);
        assert(e.instruction_limit() == 200000);

        assert(e.load_string(
            "watch('spin', { when = function() while true do end end, cooldown = 0 })\n"
            "watch('ok',   { when = function() return cpu.total_percent > 50 end, cooldown = 0 })\n") == 0);
        assert(e.rule_count() == 2);

        for (int tick = 0; tick < 3; ++tick) {
            assert(e.eval_tick(mk(90.0, 50.0, 0.1, 0.0)) == 1);   // only 'ok'
            assert(e.rules()[0].last_error.find("instruction limit") != std::string::npos);
            assert(e.rules()[0].fire_count == 0);
            assert(e.rules()[1].fire_count == static_cast<uint64_t>(tick + 1));
        }

        // A runaway action is contained the same way: the rule still
        // counts as fired, the error is recorded, the tick completes.
        assert(e.load_string(
            "watch('spin_action', { when = function() return true end,"
            " action = function() local n = 0 while true do n = n + 1 end end, cooldown = 0 })\n") == 0);
        assert(e.eval_tick(mk(90.0, 50.0, 0.1, 0.0)) == 2);
        assert(e.rules()[2].fire_count == 1);
        assert(e.rules()[2].last_error.find("instruction limit") != std::string::npos);

        // Top-level loop in the rules file.
        assert(e.load_string("local n = 0 while true do n = n + 1 end\n") == -2);
        assert(e.last_error().find("instruction limit") != std::string::npos);
        assert(e.rule_count() == 3);                 // engine still usable
        assert(e.eval_tick(mk(10.0, 50.0, 0.1, 0.0)) == 1);   // spin_action only

        e.shutdown();
    }

    // 33. Memory limit: a rule that allocates without bound gets "not
    //     enough memory" instead of taking the daemon down; what it
    //     allocated is released, and the engine keeps working.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.memory_limit() == LuaEngine::kDefaultMemoryLimit);
        const size_t base = e.memory_used();
        assert(base > 0 && base < (1u << 20));      // libs + stdlib, well under 1 MiB

        e.set_limits(LuaEngine::kDefaultInstructionLimit, 2u << 20);   // 2 MiB
        assert(e.load_string(
            "watch('hog', { when = function()\n"
            "  local t = {}\n"
            "  for i = 1, 1000000 do t[i] = ('x'):rep(1024) end\n"
            "  return true\n"
            "end, cooldown = 0 })\n"
            "watch('ok', { when = function() return true end, cooldown = 0 })\n") == 0);

        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);   // 'ok' fires, 'hog' errors
        assert(e.rules()[0].last_error.find("not enough memory") != std::string::npos);
        assert(e.memory_used() <= (2u << 20));

        // One huge string from a single C call: no VM instructions to
        // count, so this is the memory limit's job alone.
        assert(e.load_string(
            "watch('big', { when = function() local s = ('x'):rep(64 * 1024 * 1024) return true end, cooldown = 0 })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        assert(e.rules()[2].last_error.find("not enough memory") != std::string::npos);

        // After a full collection the state is back near its baseline:
        // nothing leaked past the refused allocations.
        assert(e.load_string("collectgarbage('collect')") == 0);
        assert(e.memory_used() < base + (256u << 10));

        e.shutdown();
        assert(e.memory_used() == 0);
    }

    // 34. Level conditions are under the same instruction limit: a
    //     looping condition counts as false and is logged, the others
    //     still evaluate.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        e.set_limits(100000, LuaEngine::kDefaultMemoryLimit);
        assert(e.add_level_condition(4, "(function() while true do end end)()") == 0);
        assert(e.add_level_condition(5, "cpu.total_percent > 50") == 0);
        std::vector<uint8_t> active;
        e.eval_level_conditions(mk(90.0, 50.0, 0.1, 0.0), &active);
        assert(active.size() == 1 && active[0] == 5);
        e.shutdown();
    }

#ifdef BUDYK_EXEC_BUILT   // exec() in the build: ENABLE_EXEC (6b without it)
    // 35. exec() without wait runs the command on the engine's worker:
    //     the call (and the tick) returns at once with { queued = true },
    //     the command still runs to completion, and a reload
    //     (shutdown + init) neither waits for it nor loses it.
    if (access("/bin/sh", X_OK) == 0) {
        char tmpl[] = "/tmp/budyk_exec_XXXXXX";
        const char* dir = ::mkdtemp(tmpl);
        assert(dir != nullptr);
        const std::string marker = std::string(dir) + "/done";

        LuaEngine e;
        assert(e.init(/*enable_exec*/ true) == 0);
        const std::string bg =
            "watch('bg', { when = function()\n"
            "  r = exec({'/bin/sh', '-c', 'sleep 0.3; touch " + marker + "'})\n"
            "  return r.queued == true and r.ok == true\n"
            "end, cooldown = 0 })\n";
        assert(e.load_string(bg.c_str()) == 0);
        const auto t0 = std::chrono::steady_clock::now();
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        const double secs = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - t0).count();
        assert(secs < 0.25);                          // did not wait 0.3 s
        assert(access(marker.c_str(), F_OK) != 0);    // not done yet

        e.shutdown();                                 // as a SIGHUP reload does
        assert(e.init(/*enable_exec*/ true) == 0);
        assert(e.exec_worker().wait_idle(5000));
        assert(e.exec_worker().completed() == 1);
        assert(access(marker.c_str(), F_OK) == 0);    // it ran

        // wait = true caps the timeout at a minute and the result shows
        // a kill; a plain number as the second argument means a timeout.
        assert(e.load_string(
            "watch('bg2', { when = function()\n"
            "  local r2 = exec({'/bin/sh', '-c', 'sleep 5'}, { timeout = 1, wait = true })\n"
            "  local r3 = exec('/bin/true', 5)\n"
            "  return r2.timed_out == true and r2.ok == false and r3.queued == true\n"
            "end, cooldown = 0 })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) >= 1);
        assert(e.exec_worker().wait_idle(5000));
        assert(e.exec_worker().completed() == 2);
        e.shutdown();
        ::unlink(marker.c_str());
        ::rmdir(dir);
    }

    // 36. The exec() allowlist is compared by realpath, resolved when the
    //     list is set, and by the name as written: a symlink to an allowed
    //     binary under its own name and a path with "//" are allowed; an
    //     allowed path that is later re-pointed at another binary is not,
    //     nor a link to the allowed binary under another name (a
    //     multi-call binary runs the program its name says).
    if (access("/bin/true", X_OK) == 0 && access("/bin/false", X_OK) == 0) {
        char tmpl[] = "/tmp/budyk_allow_XXXXXX";
        const char* dir = ::mkdtemp(tmpl);
        assert(dir != nullptr);
        const std::string link  = std::string(dir) + "/cmd";
        const std::string same  = std::string(dir) + "/true";
        assert(::symlink("/bin/true", link.c_str()) == 0);
        assert(::symlink("/bin/true", same.c_str()) == 0);

        auto run = [](LuaEngine& e, const std::string& cmd) {
            // One rule whose when() runs the command inline; a rejected
            // exec() raises, which eval_tick logs and counts as no hit.
            const std::string src =
                "watch('x', { when = function() local r = exec('" + cmd +
                "', { timeout = 5, wait = true }) return r.ok == true end, cooldown = 0 })\n";
            assert(e.load_string(src.c_str()) == 0);
            const int fired = e.eval_tick(mk(0, 0, 0, 0));
            const std::string err = e.rules().back().last_error;
            e.shutdown();
            return std::make_pair(fired, err);
        };

        // Allowed by resolved identity and name, not by spelling.
        {
            LuaEngine e;
            assert(e.init(true) == 0);
            e.set_exec_allowlist({"/bin/true"});
            auto [fired, err] = run(e, same);                 // <dir>/true -> /bin/true
            assert(fired == 1 && err.empty());
        }
        {
            LuaEngine e;
            assert(e.init(true) == 0);
            e.set_exec_allowlist({"/bin/true"});
            auto [fired, err] = run(e, link);                 // <dir>/cmd -> /bin/true
            assert(fired == 0);
            assert(err.find("not in allowlist") != std::string::npos);
        }
        {
            LuaEngine e;
            assert(e.init(true) == 0);
            e.set_exec_allowlist({"/bin/true"});
            auto [fired, err] = run(e, "/bin//true");
            assert(fired == 1 && err.empty());
        }
        // The allowed entry is the symlink; it resolved to /bin/true when
        // set. Re-point it at /bin/false: the command's realpath no
        // longer matches, so it is refused even though the spelling is
        // exactly the allowed one.
        {
            LuaEngine e;
            assert(e.init(true) == 0);
            e.set_exec_allowlist({link});
            assert(::unlink(link.c_str()) == 0);
            assert(::symlink("/bin/false", link.c_str()) == 0);
            auto [fired, err] = run(e, link);
            assert(fired == 0);
            assert(err.find("not in allowlist") != std::string::npos);
        }
        ::unlink(link.c_str());
        ::unlink(same.c_str());
        ::rmdir(dir);
    }

    // 36b. A multi-call binary (BusyBox: /bin/sh, /usr/bin/logger, ... all
    //      links to one file) dispatches on argv[0]. With one applet
    //      allowed, another link to the same file used to pass the
    //      realpath check and run as itself. A stand-in records the name
    //      it was run under.
    if (access("/bin/sh", X_OK) == 0) {
        char tmpl[] = "/tmp/budyk_multi_XXXXXX";
        const char* dir = ::mkdtemp(tmpl);
        assert(dir != nullptr);
        const std::string multi   = std::string(dir) + "/multi";
        const std::string allowed = std::string(dir) + "/logger";
        const std::string other   = std::string(dir) + "/sh";
        const std::string record  = std::string(dir) + "/ran";
        {
            FILE* f = std::fopen(multi.c_str(), "w");
            assert(f != nullptr);
            std::fprintf(f, "#!/bin/sh\necho \"${0##*/}\" >> '%s'\n", record.c_str());
            std::fclose(f);
            ::chmod(multi.c_str(), 0755);
        }
        assert(::symlink(multi.c_str(), allowed.c_str()) == 0);
        assert(::symlink(multi.c_str(), other.c_str()) == 0);

        LuaEngine e;
        assert(e.init(true) == 0);
        e.set_exec_allowlist({allowed});
        const std::string src =
            "watch('a', { cooldown = 0, when = function() return exec('" + allowed +
            "', { timeout = 5, wait = true }).ok end })\n"
            "watch('b', { cooldown = 0, when = function() return exec('" + other +
            "', { timeout = 5, wait = true }).ok end })\n";
        assert(e.load_string(src.c_str()) == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);                 // 'a' only
        assert(e.rules()[1].last_error.find("not in allowlist") != std::string::npos);
        char ran[64] = "";
        FILE* f = std::fopen(record.c_str(), "r");
        assert(f != nullptr);
        assert(std::fgets(ran, sizeof(ran), f) != nullptr);
        assert(std::fgets(ran + std::strlen(ran), static_cast<int>(sizeof(ran) - std::strlen(ran)), f) == nullptr);
        std::fclose(f);
        assert(std::strcmp(ran, "logger\n") == 0);              // never as "sh"

        // 36c. A NUL in argv[0] ended the path realpath() and execvp()
        //      saw, not the name the check read: "<dir>/sh\0<dir>/logger"
        //      resolved to the allowed file, was named logger, and ran as
        //      sh. Refused, in any argument.
        const std::string nul_src =
            "watch('c', { cooldown = 0, when = function() return exec('" + other +
            "\\0" + allowed + "', { timeout = 5, wait = true }).ok end })\n"
            "watch('d', { cooldown = 0, when = function() return exec({'" + allowed +
            "', 'x\\0y'}, { timeout = 5, wait = true }).ok end })\n";
        LuaEngine e2;
        assert(e2.init(true) == 0);
        e2.set_exec_allowlist({allowed});
        assert(e2.load_string(nul_src.c_str()) == 0);
        assert(e2.eval_tick(mk(0, 0, 0, 0)) == 0);
        assert(e2.rules()[0].last_error.find("argv[1] holds a NUL byte") != std::string::npos);
        assert(e2.rules()[1].last_error.find("argv[2] holds a NUL byte") != std::string::npos);
        f = std::fopen(record.c_str(), "r");
        assert(f != nullptr);
        assert(std::fgets(ran, sizeof(ran), f) != nullptr);
        assert(std::fgets(ran, sizeof(ran), f) == nullptr);      // nothing ran since
        std::fclose(f);
        e2.shutdown();
        e.shutdown();
        ::unlink(allowed.c_str());
        ::unlink(other.c_str());
        ::unlink(multi.c_str());
        ::unlink(record.c_str());
        ::rmdir(dir);
    }

#endif // BUDYK_EXEC_BUILT
    // 37. Sample tables are read-only proxies, created once and updated in
    //     place (spec §3.6, review M6):
    //     - assigning a field raises, names the field, and the next rule
    //       still sees the real value;
    //     - the global is the same table from tick to tick, with new values;
    //     - pairs() iterates the real fields; getmetatable() says
    //       "read-only" and setmetatable() cannot replace it;
    //     - a rule that replaces the global, or rawset()s onto the proxy,
    //       affects that tick at most.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "tick = 0\n"
            "watch('writer', { when = function() cpu.total_percent = 0 return true end, cooldown = 0 })\n"
            "watch('reader', { when = function() return cpu.total_percent > 50 end, cooldown = 0 })\n"
            "watch('same', { when = function()\n"
            "  tick = tick + 1\n"
            "  if tick == 1 then first = cpu return false end\n"
            "  return rawequal(cpu, first) and cpu.total_percent == 20\n"
            "end, cooldown = 0 })\n"
            "watch('pairs', { when = function()\n"
            "  local n = 0\n"
            "  for k, v in pairs(cpu) do n = n + 1 end\n"
            "  return n == 9\n"           // 8 numbers and cpu.cores
            "end, cooldown = 0 })\n"
            "watch('meta', { when = function()\n"
            "  local ok = pcall(setmetatable, cpu, nil)\n"
            "  return getmetatable(cpu) == 'read-only' and not ok\n"
            "end, cooldown = 0 })\n") == 0);

        // Tick 1: cpu 90. 'writer' errors; 'reader' still sees 90.
        assert(e.eval_tick(mk(90.0, 50.0, 0.1, 0.0)) == 3);   // reader, pairs, meta
        assert(e.rules()[0].fire_count == 0);
        assert(e.rules()[0].last_error.find("cpu.total_percent is read-only") != std::string::npos);
        // ...prefixed with the rule's chunk and line, like any Lua error.
        assert(e.rules()[0].last_error.find("]:2: cpu.total_percent") != std::string::npos);
        assert(e.rules()[1].fire_count == 1);
        assert(e.rules()[2].fire_count == 0);                  // stashed the table
        // Tick 2: cpu 20. The same table, the new value.
        assert(e.eval_tick(mk(20.0, 50.0, 0.1, 0.0)) == 3);   // same, pairs, meta
        assert(e.rules()[1].fire_count == 1);                  // 20 is not > 50
        assert(e.rules()[2].fire_count == 1);
        assert(e.rules()[3].fire_count == 2 && e.rules()[4].fire_count == 2);
        e.shutdown();
    }
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "t = 0\n"
            "watch('clobber', { when = function()\n"
            "  t = t + 1\n"
            "  if t == 1 then rawset(cpu, 'total_percent', -1) mem = nil end\n"
            "  return false\n"
            "end, cooldown = 0 })\n"
            "watch('see', { when = function()\n"
            "  seen_cpu = cpu.total_percent\n"
            "  seen_mem = mem and mem.available_percent\n"
            "  return true\n"
            "end, cooldown = 0 })\n") == 0);
        // Tick 1: the rawset into the proxy is seen within the tick; the
        // global assigned is set back once the rule ran, and is its
        // error (test 51)...
        assert(e.load_string("seen_cpu = nil seen_mem = nil") == 0);
        assert(e.eval_tick(mk(90.0, 25.0, 0.1, 0.0)) == 1);
        assert(e.load_string("assert(seen_cpu == -1 and seen_mem == 25)") == 0);
        assert(e.rules()[0].last_error.find("assigned 'mem'") != std::string::npos);
        // ...and both are gone on the next one.
        assert(e.eval_tick(mk(70.0, 30.0, 0.1, 0.0)) == 1);
        assert(e.load_string("assert(seen_cpu == 70 and seen_mem == 30)") == 0);
        e.shutdown();
    }

    // N. The v8 metrics reach rules: the CPU parts, process states, tcp,
    //    udp, fs and clock, read-only like every sample group.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('iowait', { when = function() return cpu.iowait_percent > 20 end, cooldown = 0 })\n"
            "watch('zombies', { when = function() return proc.zombie > 3 and proc.threads == 900 end, cooldown = 0 })\n"
            "watch('retrans', { when = function() return tcp.present and tcp.retransmits_per_sec > 10 end, cooldown = 0 })\n"
            "watch('udp', { when = function() return udp.no_port_per_sec > 1 end, cooldown = 0 })\n"
            "watch('disk_full', { when = function() return fs.max_used_percent >= 95 end, cooldown = 0 })\n"
            "watch('clock', { when = function() return clock.present and not clock.synced end, cooldown = 0 })\n"
            "watch('ro', { when = function() fs.max_used_percent = 0 return true end, cooldown = 0 })\n") == 0);
        Sample x = mk(10.0, 50.0, 0.1, 0.0);
        x.cpu.iowait_percent       = 25.0;
        x.proc.zombie              = 4;
        x.proc.threads             = 900;
        x.tcp.present              = true;
        x.tcp.retransmits_per_sec  = 12.5;
        x.udp.present              = true;
        x.udp.no_port_per_sec      = 3.0;
        x.fs.present               = true;
        x.fs.max_used_percent      = 96.0;
        x.clock.present            = true;
        x.clock.synced             = false;
        assert(e.eval_tick(x) == 6);
        assert(e.rules()[6].last_error.find("fs.max_used_percent is read-only") != std::string::npos);
        x.fs.max_used_percent = 50.0;
        x.clock.synced        = true;
        assert(e.eval_tick(x) == 4);
        e.shutdown();
    }

    // N+1. The per-entity detail reaches rules as read-only collections:
    //      cpu.cores (an array: # and ipairs work), disk.devices,
    //      net.interfaces and fs.mounts (by name). A device that is gone
    //      is gone from its table; without detail none is collected. Item
    //      tables are reused, and dropped with the item, so names that
    //      come and go (veths) do not grow the state.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('cores', { when = function()\n"
            "  local n = 0\n"
            "  for i, c in ipairs(cpu.cores) do n = n + 1 end\n"
            "  return #cpu.cores == 2 and n == 2 and cpu.cores[2].iowait_percent == 30 and\n"
            "         cpu.cores[2].id == 3\n"
            "end, cooldown = 0 })\n"
            "watch('disk', { when = function()\n"
            "  return disk.devices.sda ~= nil and disk.devices.sda.busy_percent > 50\n"
            "end, cooldown = 0 })\n"
            "watch('nic', { when = function()\n"
            "  return net.interfaces.eth0 ~= nil and net.interfaces.eth0.up\n"
            "end, cooldown = 0 })\n"
            "watch('full', { when = function()\n"
            "  for mnt, m in pairs(fs.mounts) do\n"
            "    if m.used_percent > 90 and m.type == 'ext4' then return true end\n"
            "  end\n"
            "  return false\n"
            "end, cooldown = 0 })\n"
            "watch('ro_item', { when = function() cpu.cores[1].user_percent = 0 return true end, cooldown = 0 })\n"
            "watch('ro_coll', { when = function() fs.mounts['/x'] = 1 return true end, cooldown = 0 })\n") == 0);

        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->collected = kDetailAll;
        d->ncores = 2;
        d->cores[1].iowait_percent = 30.0;
        d->cores[1].id = 3;                      // cpu3: cpu1 and cpu2 offline
        d->ndisks = 1;
        std::snprintf(d->disks[0].name, sizeof(d->disks[0].name), "sda");
        d->disks[0].busy_percent = 75.0;
        d->nifaces = 1;
        std::snprintf(d->ifaces[0].name, sizeof(d->ifaces[0].name), "eth0");
        d->ifaces[0].up = 1;
        d->nmounts = 2;
        std::snprintf(d->mounts[0].mount, sizeof(d->mounts[0].mount), "/");
        std::snprintf(d->mounts[0].type,  sizeof(d->mounts[0].type),  "ext4");
        d->mounts[0].used_percent = 95.0;
        std::snprintf(d->mounts[1].mount, sizeof(d->mounts[1].mount), "/var");
        std::snprintf(d->mounts[1].type,  sizeof(d->mounts[1].type),  "xfs");
        const Sample x = mk(10.0, 50.0, 0.1, 0.0);
        assert(e.eval_tick(x, d.get()) == 4);
        assert(e.rules()[4].last_error.find("cpu.cores[1].user_percent is read-only") != std::string::npos);
        assert(e.rules()[5].last_error.find("fs.mounts./x is read-only") != std::string::npos);

        // sda went away, sdb came; the mount filled less.
        std::snprintf(d->disks[0].name, sizeof(d->disks[0].name), "sdb");
        d->mounts[0].used_percent = 50.0;
        assert(e.eval_tick(x, d.get()) == 2);   // cores, nic
        assert(e.eval_tick(x, nullptr) == 0);   // no detail: no list collected, all skip

        // Interface names that change every tick: the state does not grow.
        for (int i = 0; i < 200; ++i) {
            std::snprintf(d->ifaces[0].name, sizeof(d->ifaces[0].name), "veth%d", i);
            e.eval_tick(x, d.get());
        }
        const size_t after_200 = e.memory_used();
        for (int i = 200; i < 2200; ++i) {
            std::snprintf(d->ifaces[0].name, sizeof(d->ifaces[0].name), "veth%d", i);
            e.eval_tick(x, d.get());
        }
        assert(e.memory_used() < after_200 + 64 * 1024);
        e.shutdown();
    }

    // N+1'. A metric read at file scope (spec §3.6.2's loop over
    //       net.interfaces, as the spec wrote it) stops the load: there is
    //       no sample yet. The error says so; the loop inside when loads.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "for name, iface in pairs(net.interfaces) do\n"
            "  watch('errors_' .. name, { when = function() return true end })\n"
            "end\n") != 0);
        assert(e.last_error().find("net is not collected at this level") != std::string::npos);
        assert(e.last_error().find("the rules file runs before the first sample") != std::string::npos);
        LuaEngine f;
        assert(f.init(false) == 0);
        assert(f.load_string("local x = nil + 1\n") != 0);   // any other error: no such words
        assert(f.last_error().find("before the first sample") == std::string::npos);
        LuaEngine g;
        assert(g.init(false) == 0);
        assert(g.load_string(
            "watch('interface_errors', { when = function()\n"
            "  for name, iface in pairs(net.interfaces) do\n"
            "    if iface.rx_errors_per_sec > 100 then return true end\n"
            "  end\n"
            "  return false\n"
            "end, for_ticks = 5, action = alert })\n") == 0);
        e.shutdown();
        f.shutdown();
        g.shutdown();
    }

    // N+2. A group or list the sample's level did not collect (spec
    //      §3.6.5): reading it, its length or pairs() over it raises "<name>
    //      is not collected at this level"; a when() that does is skipped,
    //      its sustain count kept, the skip logged once (last_skip), no
    //      error. collected(name) tells. An action that reads it fails
    //      like any other. A rule may still pcall() around it. A level
    //      condition that reads it is false. Once collected, it reads again.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('io', { for_ticks = 3, when = function()\n"
            "  return disk.read_bytes_per_sec > 100\n"
            "end, cooldown = 0 })\n"
            "watch('len', { when = function() return #cpu.cores >= 0 end, cooldown = 0 })\n"
            "watch('iter', { when = function() for k in pairs(tcp) do end return true end, cooldown = 0 })\n"
            "watch('guard', { when = function()\n"
            "  return collected('disk') and collected('disk.devices') and collected('self_')\n"
            "end, cooldown = 0 })\n"
            "watch('typo', { when = function() return collected('dsik') end, cooldown = 0 })\n"
            "watch('act', { when = function() return true end,\n"
            "               action = function() local x = net.rx_bytes_per_sec end, cooldown = 0 })\n"
            "watch('caught', { when = function()\n"
            "  local ok, err = pcall(function() return disk.read_bytes_per_sec end)\n"
            "  return not ok and err:find('disk is not collected at this level') ~= nil\n"
            "end, cooldown = 0 })\n") == 0);
        assert(e.add_level_condition(kFirstCustomLevel, "disk.read_bytes_per_sec > 100") == 0);
        assert(e.add_level_condition(kFirstCustomLevel + 1, "cpu.total_percent >= 0") == 0);

        Sample full = mk_io(500, 0, 0, 0);
        Sample bare = full;
        clear_groups(&bare, kGroupsAll & ~kGroupsMinimal);   // an L1 with metrics: minimal
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->collected = kDetailAll;
        std::unique_ptr<budyk_detail_c> none(new budyk_detail_c());

        // full, bare, full, full: 'io' fires on the 4th (3 hits, the skip kept the count).
        assert(e.eval_tick(full, d.get()) == 4);   // len, iter, guard, act; io 1/3, caught false
        assert(e.rules()[0].consecutive_hits == 1);
        assert(e.eval_tick(bare, none.get()) == 2);   // act (fires, its action fails), caught
        assert(e.rules()[0].consecutive_hits == 1 && e.rules()[0].last_error.empty());
        assert(e.rules()[0].last_skip.find("disk is not collected at this level") != std::string::npos);
        assert(e.rules()[1].last_skip.find("]:4: cpu.cores is not collected at this level") != std::string::npos);
        assert(e.rules()[2].last_skip.find("]:5: tcp is not collected at this level") != std::string::npos);
        assert(e.rules()[3].last_skip.empty() && e.rules()[3].last_error.empty());
        assert(e.rules()[4].last_error.find("collected: unknown metric 'dsik'") != std::string::npos);
        assert(e.rules()[5].last_error.find("net is not collected at this level") != std::string::npos);
        std::vector<uint8_t> active;
        e.eval_level_conditions(bare, &active, none.get());
        assert((active == std::vector<uint8_t>{uint8_t(kFirstCustomLevel + 1)}));
        assert(e.level_conditions()[0].last_skip.find("disk is not collected at this level") !=
               std::string::npos);
        assert(e.level_conditions()[0].last_error.empty());
        e.eval_level_conditions(full, &active, d.get());
        assert(active.size() == 2);

        assert(e.eval_tick(full, d.get()) == 4);
        assert(e.rules()[0].consecutive_hits == 2);
        assert(e.eval_tick(full, d.get()) == 5);   // io fires
        assert(e.rules()[0].fire_count == 1);

        // A rate on its first read (s.baseline, d->baseline): skipped the
        // same way, sustain kept, but not logged; the error says so.
        Sample first = full;
        clear_groups(&first, kGroupDisk | kGroupTcp);
        first.baseline = kGroupDisk | kGroupTcp;
        std::unique_ptr<budyk_detail_c> fd(new budyk_detail_c());
        fd->collected = kDetailAll & ~kDetailCores;
        fd->baseline  = kDetailCores;
        LuaEngine f;
        assert(f.init(false) == 0);
        assert(f.load_string(
            "watch('io', { for_ticks = 2, when = function() return disk.read_bytes_per_sec > 100 end, cooldown = 0 })\n"
            "watch('len', { when = function() return #cpu.cores >= 0 end, cooldown = 0 })\n"
            "watch('why', { when = function()\n"
            "  local ok, err = pcall(function() return tcp.established end)\n"
            "  return not ok and err:find('tcp has no rate yet: its first read at this level') ~= nil\n"
            "end, cooldown = 0 })\n"
            "watch('none', { when = function() return not collected('disk') end, cooldown = 0 })\n"
            "watch('nocores', { when = function() return not collected('cpu.cores') end, cooldown = 0 })\n") == 0);
        assert(f.eval_tick(full, d.get()) == 1);    // len; io 1/2
        assert(f.eval_tick(first, fd.get()) == 3);  // why, none, nocores; io and len skipped
        assert(f.rules()[0].consecutive_hits == 1);
        assert(f.rules()[0].last_skip.empty() && f.rules()[0].last_error.empty());
        assert(f.rules()[1].last_skip.empty() && f.rules()[1].last_error.empty());
        assert(f.eval_tick(full, d.get()) == 2);    // len, and io: the first read kept its count
        assert(f.add_level_condition(kFirstCustomLevel, "disk.read_bytes_per_sec > 100") == 0);
        f.eval_level_conditions(first, &active, fd.get());
        assert(active.empty());
        assert(f.level_conditions()[0].last_skip.empty() && f.level_conditions()[0].last_error.empty());
        f.shutdown();

        // A list alone: cpu collected, cpu.cores not.
        d->collected = kDetailAll & ~kDetailCores;
        assert(e.eval_tick(full, d.get()) == 3);   // len skipped, guard still true
        assert(e.rules()[1].fire_count == 3);

        // Swapping the handlers back and forth allocates nothing that stays.
        for (int i = 0; i < 200; ++i) e.eval_tick(i % 2 ? full : bare, i % 2 ? d.get() : none.get());
        const size_t settled = e.memory_used();
        for (int i = 0; i < 2000; ++i) e.eval_tick(i % 2 ? full : bare, i % 2 ? d.get() : none.get());
        assert(e.memory_used() < settled + 64 * 1024);
        e.shutdown();
    }

    // N+3. when() results (spec §3.6.5): nil skips the tick and keeps the
    //      streak; no value (an `if` without an else) is false and resets
    //      it, like false.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "mode = 'true'\n"
            "local function pick()\n"
            "  if mode == 'true' then return true elseif mode == 'nil' then return nil\n"
            "  elseif mode == 'false' then return false end\n"
            "end\n"
            "watch('r', { for_ticks = 3, cooldown = 0, action = 'log', when = pick })\n") == 0);
        const Sample x = mk(1, 50, 0, 0);
        auto set = [&](const char* m) {
            assert(e.load_string((std::string("mode = '") + m + "'").c_str()) == 0);
        };
        assert(e.eval_tick(x) == 0 && e.rules()[0].consecutive_hits == 1);
        set("nil");
        assert(e.eval_tick(x) == 0 && e.rules()[0].consecutive_hits == 1);   // kept
        set("true");
        assert(e.eval_tick(x) == 0 && e.rules()[0].consecutive_hits == 2);
        set("none");                                                         // no value
        assert(e.eval_tick(x) == 0 && e.rules()[0].consecutive_hits == 0);
        set("true");
        e.eval_tick(x); e.eval_tick(x);
        set("false");
        assert(e.eval_tick(x) == 0 && e.rules()[0].consecutive_hits == 0);
        set("true");
        e.eval_tick(x); e.eval_tick(x);
        set("nil");
        e.eval_tick(x); e.eval_tick(x);
        set("true");
        assert(e.eval_tick(x) == 1 && e.rules()[0].fire_count == 1);       // 2 + nil + 1
        assert(e.rules()[0].last_error.empty());
        e.shutdown();
    }

    // N+4. An action list (spec §3.6.2) runs in order: the built-ins as
    //      values or names, functions, a failing function logged without
    //      stopping the rest. Every alert is queued for take_alerts() (and
    //      the WebSocket), as is one from alert() in Lua; past the cap
    //      they are counted, not kept.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        e.set_level_names({"L1", "L2", "L3"});
        assert(e.load_string(
            "order = {}\n"
            "watch('multi', { cooldown = 0, severity = 'critical', message = 'disk full',\n"
            "  when = function() return true end,\n"
            "  action = { function() order[#order + 1] = 'a' end, alert, 'log',\n"
            "             function() error('boom') end, escalate,\n"
            "             function() order[#order + 1] = 'b' end } })\n"
            "watch('esc', { cooldown = 0, when = function() return true end, action = escalate })\n"
            "watch('lua', { cooldown = 0, when = function() return true end,\n"
            "  action = function() alert('from_lua', 'info', 'hello') end })\n") == 0);
        assert(e.eval_tick(mk(1, 50, 0, 0)) == 3);
        assert(e.load_string("assert(table.concat(order, ',') == 'a,b')") == 0);
        assert(e.rules()[0].last_error.find("boom") != std::string::npos);
        const auto esc = e.take_escalations();
        assert(esc.size() == 2 && esc[0].level == "L3" && esc[0].seconds == 60);
        auto alerts = e.take_alerts();
        assert(alerts.size() == 2);
        assert(alerts[0].rule == "multi" && alerts[0].severity == "critical" &&
               alerts[0].message == "disk full" && alerts[0].ts_ns > 0);
        assert(alerts[1].rule == "from_lua" && alerts[1].severity == "info" &&
               alerts[1].message == "hello");
        assert(e.take_alerts().empty());
        assert(e.alerts().dispatch_calls() == 2);

        assert(e.load_string("for i = 1, 300 do alert('flood') end") == 0);
        assert(e.take_alerts().size() == LuaEngine::kMaxPendingAlerts);
        assert(e.alerts_dropped() == 300 - LuaEngine::kMaxPendingAlerts);
        e.shutdown();
    }

#ifdef BUDYK_EXEC_BUILT   // exec() in the build: ENABLE_EXEC (6b without it)
    // N+5. exec() written in the rules file runs nothing: it is checked
    //      (enabled, absolute, no traversal, allowlist) and returns the
    //      command as an action, alone or in a list, run (queued) when
    //      the rule fires and checked again then.
    if (access("/bin/sh", X_OK) == 0) {
        char tmpl[] = "/tmp/budyk_defer_XXXXXX";
        const char* dir = ::mkdtemp(tmpl);
        assert(dir != nullptr);
        const std::string marker = std::string(dir) + "/ran";
        LuaEngine e;
        assert(e.init(/*enable_exec*/ true) == 0);
        const std::string rules =
            "loaded = exec({'/bin/sh', '-c', 'touch " + marker + ".load'})\n"
            "watch('fix', { cooldown = 0, when = function() return cpu.total_percent > 90 end,\n"
            "  action = { 'log', exec({'/bin/sh', '-c', 'touch " + marker + "'}) } })\n"
            "watch('one', { cooldown = 0, when = function() return cpu.total_percent > 90 end,\n"
            "  action = exec({'/bin/sh', '-c', 'touch " + marker + ".one'}) })\n"
            "assert(type(loaded) == 'function')\n";
        assert(e.load_string(rules.c_str()) == 0);
        assert(e.exec_worker().wait_idle(2000));
        assert(e.exec_worker().completed() == 0);
        assert(access((marker + ".load").c_str(), F_OK) != 0);   // nothing ran at load

        assert(e.eval_tick(mk(10, 50, 0, 0)) == 0);
        assert(e.eval_tick(mk(95, 50, 0, 0)) == 2);
        assert(e.exec_worker().wait_idle(5000));
        assert(e.exec_worker().completed() == 2);
        assert(access(marker.c_str(), F_OK) == 0 && access((marker + ".one").c_str(), F_OK) == 0);

        // Checked again when it runs: an allowlist set since makes it fail.
        e.set_exec_allowlist({"/bin/true"});
        assert(e.eval_tick(mk(95, 50, 0, 0)) == 2);
        assert(e.rules()[0].last_error.find("not in allowlist") != std::string::npos);
        assert(e.exec_worker().wait_idle(2000) && e.exec_worker().completed() == 2);

        // At load: a bad command fails the load, so does exec disabled.
        for (const char* bad : { "x = exec('sh')", "x = exec('/bin/../bin/sh')",
                                 "x = exec('/bin/sh')" }) {
            assert(e.load_string(bad) != 0);
        }
        assert(e.last_error().find("not in allowlist") != std::string::npos);
        e.shutdown();
        LuaEngine off;
        assert(off.init(/*enable_exec*/ false) == 0);
        assert(off.load_string(
            "watch('x', { when = function() return true end, action = exec('/bin/true') })") != 0);
        assert(off.last_error().find("exec is disabled") != std::string::npos);
        assert(off.rule_count() == 0);
        off.shutdown();
        for (const char* f : { "", ".one" }) ::unlink((marker + f).c_str());
        ::rmdir(dir);
    }

#endif // BUDYK_EXEC_BUILT
    // N+6. proc.top: the top processes as a read-only array (pid, name,
    //      state, threads, cpu_percent, rss_bytes); not collected without
    //      the list.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('hog', { cooldown = 0, action = 'log', when = function()\n"
            "  for _, p in ipairs(proc.top) do\n"
            "    if p.cpu_percent > 90 and p.name == 'stress' and p.state == 'R' then return true end\n"
            "  end\n"
            "  return false\n"
            "end })\n"
            "watch('fat', { cooldown = 0, action = 'log', when = function()\n"
            "  return #proc.top == 2 and proc.top[2].rss_bytes > 1e9 and proc.top[2].pid == 2\n"
            "    and proc.top[2].threads == 4\n"
            "end })\n"
            "watch('ro', { cooldown = 0, when = function() proc.top[1].pid = 0 return true end })\n") == 0);
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->collected = kDetailAll;
        d->nprocs = 2;
        d->procs[0] = budyk_process_c{ 1, "stress", 'R', 1, 99.5, 1000 };
        d->procs[1] = budyk_process_c{ 2, "db", 'S', 4, 0.5, 2ULL << 30 };
        const Sample x = mk(10, 50, 0, 0);
        assert(e.eval_tick(x, d.get()) == 2);
        assert(e.rules()[2].last_error.find("proc.top[1].pid is read-only") != std::string::npos);
        d->collected = kDetailAll & ~kDetailProcesses;
        assert(e.eval_tick(x, d.get()) == 0);
        assert(e.rules()[0].last_skip.find("proc.top is not collected at this level") != std::string::npos);
        e.shutdown();
    }

    // N+7. icmp: read-only like the other groups; not collected without
    //      the group.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('flood', { cooldown = 0, action = 'log', when = function()\n"
            "  return icmp.present and icmp.in_msgs_per_sec > 1000 and icmp.in_dest_unreachs_per_sec == 3\n"
            "end })\n") == 0);
        Sample x = mk(10, 50, 0, 0);
        x.icmp.present = true;
        x.icmp.in_msgs_per_sec = 5000;
        x.icmp.in_dest_unreachs_per_sec = 3;
        assert(e.eval_tick(x) == 1);
        clear_groups(&x, kGroupIcmp);
        assert(e.eval_tick(x) == 0);
        assert(e.rules()[0].last_skip.find("icmp is not collected at this level") != std::string::npos);
        e.shutdown();
    }

    // N+7b. cgroup: the container's memory and CPU against its limits; a
    //       rule's assignment to it is its error and set back, as for the
    //       other groups; not collected without the group.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('tight', { cooldown = 0, action = 'log', when = function()\n"
            "  return cgroup.present and cgroup.memory_limited and cgroup.memory_available_percent < 10\n"
            "     and cgroup.cpu_limit == 1.5 and cgroup.oom_kills == 2 and cgroup.memory_limit == 512\n"
            "end })\n"
            "watch('write', { cooldown = 0, action = 'log', when = function()\n"
            "  cgroup = nil\n"
            "  return false\n"
            "end })\n") == 0);
        Sample x = mk(10, 50, 0, 0);
        x.cgroup.present = true;
        x.cgroup.memory_limited = true;
        x.cgroup.memory_limit = 512;
        x.cgroup.memory_available_percent = 5.0;
        x.cgroup.cpu_limit = 1.5;
        x.cgroup.oom_kills = 2;
        assert(e.eval_tick(x) == 1);
        assert(e.rules()[1].last_error.find("cgroup") != std::string::npos);
        assert(e.eval_tick(x) == 1);                 // set back: the first rule still reads it
        clear_groups(&x, kGroupCgroup);
        assert(e.eval_tick(x) == 0);
        assert(e.rules()[0].last_skip.find("cgroup is not collected at this level") != std::string::npos);
        e.shutdown();
    }

    // N+7c. zfs: the ARC and the pools' health, each pool by name in
    //       zfs.pools (state, online) where the level lists them; a
    //       rule's assignment to it is its error and set back; not
    //       collected without the group, nor the pools without the list.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('pool', { cooldown = 0, action = 'log', when = function()\n"
            "  return zfs.present and zfs.pools_unhealthy == 1 and zfs.arc_hit_percent < 80\n"
            "     and zfs.arc_size == 4096 and zfs.pools['back.up'].state == 'DEGRADED'\n"
            "     and zfs.arc_demand_hit_percent == 55.5 and zfs.arc_metadata_size == 1024\n"
            "     and zfs.arc_compress_ratio == 1.5 and zfs.l2_errors == 3\n"
            "     and not zfs.pools['back.up'].online and zfs.pools.tank.online\n"
            "     and zfs.pools.gone == nil\n"
            "end })\n"
            "watch('write', { cooldown = 0, action = 'log', when = function()\n"
            "  zfs = nil\n"
            "  return false\n"
            "end })\n") == 0);
        Sample x = mk(10, 50, 0, 0);
        x.zfs.present = true;
        x.zfs.pools = 2;
        x.zfs.pools_unhealthy = 1;
        x.zfs.arc_hit_percent = 60.0;
        x.zfs.arc_size = 4096;
        x.zfs.arc_demand_hit_percent = 55.5;
        x.zfs.arc_metadata_size = 1024;
        x.zfs.arc_compress_ratio = 1.5;
        x.zfs.l2_errors = 3;
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->collected = kDetailPools;
        d->npools = 2;
        d->pools[0] = budyk_pool_c{ "back.up", "DEGRADED" };
        d->pools[1] = budyk_pool_c{ "tank", "ONLINE" };
        assert(e.eval_tick(x, d.get()) == 1);
        assert(e.rules()[1].last_error.find("zfs") != std::string::npos);
        assert(e.eval_tick(x, d.get()) == 1);        // set back: the first rule still reads it
        d->collected = 0;
        assert(e.eval_tick(x, d.get()) == 0);
        assert(e.rules()[0].last_skip.find("zfs.pools is not collected at this level") !=
               std::string::npos);
        d->collected = kDetailPools;
        clear_groups(&x, kGroupZfs);
        assert(e.eval_tick(x, d.get()) == 0);
        assert(e.rules()[0].last_skip.find("zfs is not collected at this level") != std::string::npos);
        e.shutdown();
    }

    // N+7c2. zfs.datasets: each dataset by name (blanks and all), its
    //        rates; the totals in the group; a baseline of the list is
    //        a quiet skip, the list not read one with its reason.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('busy', { cooldown = 0, action = 'log', when = function()\n"
            "  local h = zfs.datasets['tank/home dir']\n"
            "  return zfs.datasets == zfs.datasets and h ~= nil\n"
            "     and h.write_bytes_per_sec == 1048576 and h.read_bytes_per_sec == 0\n"
            "     and h.writes_per_sec == 8 and h.reads_per_sec == 0.5\n"
            "     and zfs.datasets['tank/gone'] == nil and #zfs.datasets == 0\n"
            "     and zfs.write_bytes_per_sec == 2097152 and zfs.writes_per_sec == 16\n"
            "     and zfs.read_bytes_per_sec == 4096 and zfs.reads_per_sec == 1.5\n"
            "end })\n"
            "watch('count', { cooldown = 0, action = 'log', when = function()\n"
            "  local n = 0\n"
            "  for name, d in pairs(zfs.datasets) do n = n + 1 end\n"
            "  return n == 2\n"
            "end })\n") == 0);
        Sample x = mk(10, 50, 0, 0);
        x.zfs.present = true;
        x.zfs.datasets = 2;
        x.zfs.read_bytes_per_sec = 4096;
        x.zfs.write_bytes_per_sec = 2097152;
        x.zfs.reads_per_sec = 1.5;
        x.zfs.writes_per_sec = 16.0;
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->collected = kDetailDatasets;
        d->ndatasets = 2;
        d->datasets[0] = budyk_dataset_c{};
        std::snprintf(d->datasets[0].name, sizeof(d->datasets[0].name), "tank");
        d->datasets[1] = budyk_dataset_c{};
        std::snprintf(d->datasets[1].name, sizeof(d->datasets[1].name), "tank/home dir");
        d->datasets[1].write_bytes_per_sec = 1048576;
        d->datasets[1].writes_per_sec = 8.0;
        d->datasets[1].reads_per_sec = 0.5;
        assert(e.eval_tick(x, d.get()) == 2);
        d->collected = 0;
        d->baseline = kDetailDatasets;
        assert(e.eval_tick(x, d.get()) == 0);
        assert(e.rules()[0].last_skip.empty() && e.rules()[0].last_error.empty());   // passes quietly
        d->baseline = 0;
        assert(e.eval_tick(x, d.get()) == 0);
        assert(e.rules()[1].last_skip.find("zfs.datasets is not collected at this level") !=
               std::string::npos);
        e.shutdown();
    }

    // N+7c3. gpu: the totals, and each GPU by its index (from 0) in
    //        gpu.devices; a value the card does not report is nil, and
    //        back to nil on the tick it stops reporting one. Assigning to
    //        gpu is the rule's error.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('hot', { cooldown = 0, action = 'log', when = function()\n"
            "  local a, b = gpu.devices[0], gpu.devices[1]\n"
            "  return gpu.present and gpu.count == 2 and gpu.max_util_percent == 97\n"
            "     and gpu.max_memory_percent == 50 and gpu.max_celsius == 81\n"
            "     and gpu.power_watts == 65.5 and gpu.memory_total == 4096\n"
            "     and gpu.memory_used == 2048 and gpu.devices[2] == nil\n"
            "     and a.index == 0 and a.name == 'Tesla T4' and a.uuid == 'GPU-a'\n"
            "     and a.util_percent == 97 and a.celsius == 81 and a.power_watts == 65.5\n"
            "     and a.power_limit_watts == 70 and a.fan_percent == 30\n"
            "     and a.memory_total == 4096 and a.memory_used == 2048 and a.memory_percent == 50\n"
            "     and b.name == 'old' and b.util_percent == nil and b.memory_total == nil\n"
            "     and b.memory_percent == nil and b.celsius == nil and b.fan_percent == nil\n"
            "end })\n"
            "watch('silent', { cooldown = 0, action = 'log', when = function()\n"
            "  local n = 0\n"
            "  for i, g in pairs(gpu.devices) do if g.util_percent == nil then n = n + 1 end end\n"
            "  return n == 2\n"
            "end })\n"
            "watch('write', { cooldown = 0, action = 'log', when = function()\n"
            "  gpu = {}\n"
            "end })\n") == 0);
        Sample x = mk(10, 50, 0, 0);
        x.gpu.present = true;
        x.gpu.count = 2;
        x.gpu.max_util_percent = 97;
        x.gpu.max_memory_percent = 50;
        x.gpu.max_celsius = 81;
        x.gpu.power_watts = 65.5;
        x.gpu.memory_total = 4096;
        x.gpu.memory_used = 2048;
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->collected = kDetailGpus;
        d->ngpus = 2;
        d->gpus[0] = budyk_gpu_c{};
        std::snprintf(d->gpus[0].name, sizeof(d->gpus[0].name), "Tesla T4");
        std::snprintf(d->gpus[0].uuid, sizeof(d->gpus[0].uuid), "GPU-a");
        d->gpus[0].found = BUDYK_GPU_ALL;
        d->gpus[0].util_percent = 97;
        d->gpus[0].celsius = 81;
        d->gpus[0].power_watts = 65.5;
        d->gpus[0].power_limit_watts = 70;
        d->gpus[0].fan_percent = 30;
        d->gpus[0].memory_total = 4096;
        d->gpus[0].memory_used = 2048;
        d->gpus[1] = budyk_gpu_c{};
        d->gpus[1].index = 1;
        std::snprintf(d->gpus[1].name, sizeof(d->gpus[1].name), "old");
        assert(e.eval_tick(x, d.get()) == 1);
        assert(e.rules()[0].last_error.empty() && e.rules()[0].last_skip.empty());
        assert(!e.rules()[2].last_error.empty());
        d->gpus[0].found = BUDYK_GPU_ALL & ~BUDYK_GPU_UTIL;      // the item's table is reused
        x.gpu.count = 3;                                         // 'hot' is out of it
        assert(e.eval_tick(x, d.get()) == 1);
        assert(e.rules()[1].last_error.empty());
        d->collected = 0;
        assert(e.eval_tick(x, d.get()) == 0);
        assert(e.rules()[1].last_skip.find("gpu.devices is not collected at this level") !=
               std::string::npos);
        clear_groups(&x, kGroupGpu);
        assert(e.eval_tick(x, d.get()) == 0);
        assert(e.rules()[0].last_skip.find("is not collected at this level") != std::string::npos);
        e.shutdown();
    }

    // N+7c3. zpool.datasets: the space of each, by its name; the totals
    //        nil while zfs is not read, and the list then is not there.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('all', { cooldown = 0, action = 'log', when = function()\n"
            "  local h, v = zpool.datasets['tank/my home'], zpool.datasets['tank/vm']\n"
            "  return zpool.dataset_count == 7 and zpool.max_dataset_used_percent == 99.5\n"
            "     and zpool.used_by_snapshots == 4096 and not h.volume and h.used == 750\n"
            "     and h.available == 250 and h.used_percent == 75 and h.referenced == 500\n"
            "     and h.used_by_snapshots == 200 and h.quota == 1000\n"
            "     and v.volume and v.quota == nil and v.used_percent == 0\n"
            "end })\n"
            "watch('none', { cooldown = 0, action = 'log', when = function()\n"
            "  return zpool.count == 1 and zpool.dataset_count == nil\n"
            "     and zpool.max_dataset_used_percent == nil and zpool.used_by_snapshots == nil\n"
            "end })\n") == 0);
        Sample x = mk(10, 50, 0, 0);
        x.zpool.present = x.zpool.datasets_read = true;
        x.zpool.count = 1;
        x.zpool.dataset_count = 7;
        x.zpool.max_dataset_used_percent = 99.5;
        x.zpool.used_by_snapshots = 4096;
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->collected = kDetailSpaces;
        d->nspaces = 2;
        budyk_dataset_space_c& h = d->spaces[0];
        std::snprintf(h.name, sizeof(h.name), "tank/my home");
        h.used = 750; h.available = 250; h.referenced = 500; h.used_by_snapshots = 200; h.quota = 1000;
        std::snprintf(d->spaces[1].name, sizeof(d->spaces[1].name), "tank/vm");
        d->spaces[1].volume = 1;
        assert(e.eval_tick(x, d.get()) == 1);
        assert(e.rules()[0].last_error.empty() && e.rules()[0].last_skip.empty());
        x.zpool.datasets_read = false;
        x.zpool.dataset_count = 0;
        d->collected = 0;
        d->nspaces = 0;
        assert(e.eval_tick(x, d.get()) == 1 && e.rules()[1].last_error.empty());
        assert(e.rules()[0].last_skip.find("zpool.datasets is not collected at this level") !=
               std::string::npos);
    }

    // N+7c4. zpool: the totals, the pools by name and the vdevs by
    //        `pool/vdev`; what zpool does not tell is nil, and back to nil
    //        on the tick it stops telling it.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('all', { cooldown = 0, action = 'log', when = function()\n"
            "  local t, x = zpool.pools.tank, zpool.pools.x\n"
            "  local m, a = zpool.vdevs['tank/mirror-0'], zpool.vdevs['tank/sda']\n"
            "  return zpool.present and zpool.count == 2 and zpool.disks == 5 and zpool.disks_unhealthy == 1\n"
            "     and zpool.max_used_percent == 81.5 and zpool.max_fragmentation_percent == 12\n"
            "     and zpool.size == 1000 and zpool.allocated == 600 and zpool.free == 400\n"
            "     and zpool.read_bytes_per_sec == 11 and zpool.write_bytes_per_sec == 12\n"
            "     and zpool.reads_per_sec == 1.5 and zpool.writes_per_sec == 2.5 and zpool.errors == 3\n"
            "     and t.state == 'DEGRADED' and not t.online and t.used_percent == 25\n"
            "     and t.size == 1000 and t.allocated == 250 and t.free == 750\n"
            "     and t.fragmentation_percent == 7 and t.disks == 2 and t.disks_unhealthy == 1\n"
            "     and t.read_bytes_per_sec == 10 and t.write_bytes_per_sec == 20\n"
            "     and t.reads_per_sec == 0.5 and t.writes_per_sec == 1.25 and t.errors == 4\n"
            "     and x.online and x.size == nil and x.used_percent == nil and x.errors == nil\n"
            "     and x.fragmentation_percent == nil and x.disks == nil and x.reads_per_sec == nil\n"
            "     and m.depth == 0 and not m.leaf and m.size == 1000 and m.allocated == 250\n"
            "     and m.online and a.leaf and a.depth == 1 and a.size == 5 and a.allocated == nil\n"
            "     and a.state == 'FAULTED' and not a.online and a.read_bytes_per_sec == 6\n"
            "     and a.write_bytes_per_sec == 7 and a.reads_per_sec == 0.75 and a.writes_per_sec == 0.25\n"
            "     and a.read_errors == 1 and a.write_errors == 2 and a.checksum_errors == 3\n"
            "end })\n"
            "watch('silent', { cooldown = 0, action = 'log', when = function()\n"
            "  local n = 0\n"
            "  for name, p in pairs(zpool.pools) do if p.used_percent == nil then n = n + 1 end end\n"
            "  return n == 2\n"
            "end })\n"
            "watch('vdevs', { cooldown = 0, action = 'log', when = function()\n"
            "  return zpool.vdevs['tank/sda'] == nil\n"
            "end })\n") == 0);
        Sample x = mk(10, 50, 0, 0);
        x.zpool.present = true;           x.zpool.count = 2;
        x.zpool.disks = 5;                x.zpool.disks_unhealthy = 1;
        x.zpool.max_used_percent = 81.5;  x.zpool.max_fragmentation_percent = 12;
        x.zpool.size = 1000;              x.zpool.allocated = 600;
        x.zpool.free = 400;               x.zpool.errors = 3;
        x.zpool.read_bytes_per_sec = 11;  x.zpool.write_bytes_per_sec = 12;
        x.zpool.reads_per_sec = 1.5;      x.zpool.writes_per_sec = 2.5;
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->collected = kDetailZpools | kDetailVdevs;
        d->nzpools = 2;
        budyk_zpool_c& t = d->zpools[0];
        std::snprintf(t.name, sizeof(t.name), "tank");
        std::snprintf(t.state, sizeof(t.state), "DEGRADED");
        t.found = BUDYK_ZPOOL_ALL;
        t.size = 1000; t.allocated = 250; t.free = 750; t.fragmentation_percent = 7;
        t.disks = 2; t.disks_unhealthy = 1; t.errors = 4;
        t.read_bytes_per_sec = 10; t.write_bytes_per_sec = 20; t.reads_per_sec = 0.5; t.writes_per_sec = 1.25;
        std::snprintf(d->zpools[1].name, sizeof(d->zpools[1].name), "x");
        std::snprintf(d->zpools[1].state, sizeof(d->zpools[1].state), "ONLINE");
        d->nvdevs = 2;
        std::snprintf(d->vdevs[0].name, sizeof(d->vdevs[0].name), "tank/mirror-0");
        std::snprintf(d->vdevs[0].state, sizeof(d->vdevs[0].state), "ONLINE");
        d->vdevs[0].size = 1000; d->vdevs[0].allocated = 250;
        budyk_vdev_c& a = d->vdevs[1];
        std::snprintf(a.name, sizeof(a.name), "tank/sda");
        std::snprintf(a.state, sizeof(a.state), "FAULTED");
        a.depth = 1; a.leaf = 1; a.size = 5; a.allocated = 5;
        a.read_bytes_per_sec = 6; a.write_bytes_per_sec = 7; a.reads_per_sec = 0.75; a.writes_per_sec = 0.25;
        a.read_errors = 1; a.write_errors = 2; a.checksum_errors = 3;
        assert(e.eval_tick(x, d.get()) == 1);
        assert(e.rules()[0].last_error.empty() && e.rules()[0].last_skip.empty());
        t.found = BUDYK_ZPOOL_VDEVS;                             // the item's table is reused
        d->nvdevs = 1;
        assert(e.eval_tick(x, d.get()) == 2);                    // 'silent' and 'vdevs'
        assert(e.rules()[1].last_error.empty());
        d->collected = kDetailZpools;
        assert(e.eval_tick(x, d.get()) == 1);
        assert(e.rules()[2].last_skip.find("zpool.vdevs is not collected at this level") !=
               std::string::npos);
        clear_groups(&x, kGroupZpool);
        assert(e.eval_tick(x, d.get()) == 0);
        assert(e.rules()[0].last_skip.find("is not collected at this level") != std::string::npos);
        e.shutdown();
    }

    // N+7d. jails: their count and what their processes use, each jail
    //       by name in jails.list (jid, hostname, path, vnet, processes,
    //       cpu_percent, rss_bytes) where the level lists them; a
    //       rule's assignment to it is its error and set back; not
    //       collected without the group, nor the list without its bit.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('jail', { cooldown = 0, action = 'log', when = function()\n"
            "  local w = jails.list.www\n"
            "  return jails.present and jails.count == 2 and jails.vnet == 1\n"
            "     and jails.processes == 30 and jails.cpu_percent > 50\n"
            "     and jails.rss_bytes == 4096 and w.jid == 3 and w.vnet\n"
            "     and w.hostname == 'www.example' and w.path == '/jails/www'\n"
            "     and w.processes == 20 and w.cpu_percent == 55.5 and w.rss_bytes == 1024\n"
            "     and not jails.list['db.1'].vnet and jails.list.gone == nil\n"
            "end })\n"
            "watch('write', { cooldown = 0, action = 'log', when = function()\n"
            "  jails = nil\n"
            "  return false\n"
            "end })\n") == 0);
        Sample x = mk(10, 50, 0, 0);
        x.jails.present = true;
        x.jails.count = 2;
        x.jails.vnet = 1;
        x.jails.processes = 30;
        x.jails.cpu_percent = 60.0;
        x.jails.rss_bytes = 4096;
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->collected = kDetailJails;
        d->njails = 2;
        d->jails[0] = budyk_jail_c{};
        std::snprintf(d->jails[0].name, sizeof(d->jails[0].name), "db.1");
        d->jails[0].jid = 1;
        d->jails[1] = budyk_jail_c{};
        std::snprintf(d->jails[1].name, sizeof(d->jails[1].name), "www");
        std::snprintf(d->jails[1].hostname, sizeof(d->jails[1].hostname), "www.example");
        std::snprintf(d->jails[1].path, sizeof(d->jails[1].path), "/jails/www");
        d->jails[1].jid = 3;
        d->jails[1].vnet = 1;
        d->jails[1].processes = 20;
        d->jails[1].cpu_percent = 55.5;
        d->jails[1].rss_bytes = 1024;
        assert(e.eval_tick(x, d.get()) == 1);
        assert(e.rules()[1].last_error.find("jails") != std::string::npos);
        assert(e.eval_tick(x, d.get()) == 1);        // set back: the first rule still reads it
        d->collected = 0;
        assert(e.eval_tick(x, d.get()) == 0);
        assert(e.rules()[0].last_skip.find("jails.list is not collected at this level") !=
               std::string::npos);
        d->collected = kDetailJails;
        clear_groups(&x, kGroupJails);
        assert(e.eval_tick(x, d.get()) == 0);
        assert(e.rules()[0].last_skip.find("jails is not collected at this level") !=
               std::string::npos);
        e.shutdown();
    }

    // N+7d2. A jail's RACCT, flat in its entry: `racct`, each resource
    //        by rctl(8)'s name and its `_limit` (math.huge with none);
    //        all nil without RACCT, also after a tick that had it (the
    //        entry's table outlives the tick).
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('near', { cooldown = 0, action = 'log', when = function()\n"
            "  local w = jails.list.www\n"
            "  return w.racct and w.memoryuse > 0.9 * w.memoryuse_limit\n"
            "     and w.memoryuse_limit == 1000 and w.pcpu == 40 and w.pcpu_limit == 50\n"
            "     and w.maxproc == 3 and w.writeiops == 7 and math.type(w.maxproc) == 'integer'\n"
            "     and w.nthr_limit == math.huge and not (w.nthr > 0.9 * w.nthr_limit)\n"
            "end })\n"
            "watch('none', { cooldown = 0, action = 'log', when = function()\n"
            "  local w = jails.list.www\n"
            "  return w.racct == false and w.memoryuse == nil and w.memoryuse_limit == nil\n"
            "     and w.writeiops_limit == nil and w.processes == 2\n"
            "end })\n") == 0);
        Sample x = mk(10, 50, 0, 0);
        x.jails.present = true;
        x.jails.count = 1;
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->collected = kDetailJails;
        d->njails = 1;
        d->jails[0] = budyk_jail_c{};
        std::snprintf(d->jails[0].name, sizeof(d->jails[0].name), "www");
        d->jails[0].processes = 2;
        d->jails[0].has_racct = 1;
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) d->jails[0].racct_limit[r] = BUDYK_RACCT_NO_LIMIT;
        d->jails[0].racct[BUDYK_RACCT_MEMORYUSE] = 950;
        d->jails[0].racct[BUDYK_RACCT_PCPU] = 40;
        d->jails[0].racct[BUDYK_RACCT_MAXPROC] = 3;
        d->jails[0].racct[BUDYK_RACCT_NTHR] = 1000000;
        d->jails[0].racct[BUDYK_RACCT_WRITEIOPS] = 7;
        d->jails[0].racct_limit[BUDYK_RACCT_MEMORYUSE] = 1000;
        d->jails[0].racct_limit[BUDYK_RACCT_PCPU] = 50;
        assert(e.eval_tick(x, d.get()) == 1);
        assert(e.rules()[0].last_error.empty() && e.rules()[1].last_error.empty());
        // Below 90 % of its limit: false.
        d->jails[0].racct[BUDYK_RACCT_MEMORYUSE] = 899;
        assert(e.eval_tick(x, d.get()) == 0);
        // Without RACCT: every field nil; the first rule, guarded by
        // w.racct, false, the second true.
        d->jails[0].has_racct = 0;
        assert(e.eval_tick(x, d.get()) == 1);
        assert(e.rules()[0].last_error.empty() && e.rules()[1].last_error.empty());
        e.shutdown();
    }

    // N+7d3. A VNET jail's traffic, flat in its entry: `net` and the four
    //        rates, nil without, also after a tick that had them.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('busy', { cooldown = 0, action = 'log', when = function()\n"
            "  local w = jails.list.www\n"
            "  return w.net and w.rx_bytes_per_sec == 4096 and math.type(w.rx_bytes_per_sec) == 'integer'\n"
            "     and w.tx_bytes_per_sec > 1000 and w.rx_packets_per_sec == 2.5 and w.tx_packets_per_sec == 0\n"
            "end })\n"
            "watch('none', { cooldown = 0, action = 'log', when = function()\n"
            "  local w = jails.list.www\n"
            "  return w.net == false and w.rx_bytes_per_sec == nil and w.tx_bytes_per_sec == nil\n"
            "     and w.rx_packets_per_sec == nil and w.tx_packets_per_sec == nil and w.vnet\n"
            "end })\n") == 0);
        Sample x = mk(10, 50, 0, 0);
        x.jails.present = true;
        x.jails.count = 1;
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->collected = kDetailJails;
        d->njails = 1;
        d->jails[0] = budyk_jail_c{};
        std::snprintf(d->jails[0].name, sizeof(d->jails[0].name), "www");
        d->jails[0].vnet = 1;
        d->jails[0].has_net = 1;
        d->jails[0].rx_bytes_per_sec = 4096;
        d->jails[0].tx_bytes_per_sec = 1001;
        d->jails[0].rx_packets_per_sec = 2.5;
        assert(e.eval_tick(x, d.get()) == 1);
        d->jails[0].tx_bytes_per_sec = 1000;
        assert(e.eval_tick(x, d.get()) == 0);
        d->jails[0].has_net = 0;
        assert(e.eval_tick(x, d.get()) == 1);
        assert(e.rules()[0].last_error.empty() && e.rules()[1].last_error.empty());
        e.shutdown();
    }

    // N+8. A "strict globals" guard on _G (a __newindex that raises for
    //      an undeclared global) does not trip the bind: the sample
    //      globals and `files` are raw-set. The bind used to call it
    //      outside any protected call: a Lua panic, the daemon aborted.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        FileWatchState fs;
        fs.modifies["/etc/passwd"] = 2;
        e.set_file_state(fs);
        assert(e.load_string(
            "watch('hot', { cooldown = 0, when = function()\n"
            "  return cpu.total_percent > 50 and files['/etc/passwd'].modifies == 2\n"
            "    and uptime_seconds > 0\n"
            "end })\n"
            "setmetatable(_G, { __newindex = function(_, k) error('undeclared global ' .. k) end })\n")
            == 0);
        assert(e.eval_tick(mk(90, 50, 0, 0)) == 1);
        assert(e.rules()[0].last_error.empty());
        // A rule's own assignment to a new global still meets the guard.
        assert(e.load_string("watch('w', { cooldown = 0, when = function() x = 1 return true end })")
               == 0);
        assert(e.eval_tick(mk(90, 50, 0, 0)) == 1);
        assert(e.rules()[1].last_error.find("undeclared global x") != std::string::npos);
        e.shutdown();
    }

    // N+9. A rule that holds the state at rules.limits.memory_mb makes
    //      the next bind's allocations fail: the tick goes without rules
    //      (logged), the daemon goes on, and the rules run again once
    //      there is room. That bind used to raise unprotected: a panic.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        e.set_limits(LuaEngine::kDefaultInstructionLimit, 2u << 20);
        assert(e.load_string(
            "watch('fill', { cooldown = 0, when = function()\n"
            "  if filled then return false end\n"
            "  filled = true\n"
            "  while true do hog = { hog } end\n"   // small tables, up to the last bytes
            "end })\n"
            "watch('ok', { cooldown = 0, when = function() return true end })\n") == 0);
        const Sample x = mk(10, 50, 0, 0);
        e.eval_tick(x);                                   // 'fill' fills the state
        assert(e.rules()[0].last_error.find("not enough memory") != std::string::npos);
        const uint64_t ok_fired = e.rules()[1].fire_count;

        // New processes: new item tables and names, so the bind allocates.
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        d->collected = kDetailAll;
        d->nprocs = 2 * BUDYK_TOP_EACH;
        for (uint32_t i = 0; i < d->nprocs; ++i) {
            d->procs[i] = budyk_process_c{ static_cast<int32_t>(i + 1), "", 'S', 1, 0.0, 1 };
            std::snprintf(d->procs[i].name, sizeof(d->procs[i].name), "proc-%u", i);
        }
        assert(e.eval_tick(x, d.get()) == 0);
        assert(e.rules()[1].fire_count == ok_fired);      // nothing evaluated

        e.set_limits(LuaEngine::kDefaultInstructionLimit, 64u << 20);
        assert(e.eval_tick(x, d.get()) == 1);             // 'ok' again
        assert(e.rules()[1].fire_count == ok_fired + 1);
        e.shutdown();
    }

    // N+10. pairs() over a sample table hands out the proxy, not the data
    //       behind it: a rule cannot write through it, and the next rule
    //       reads the real value.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('writer', { cooldown = 0, when = function()\n"
            "  local _, t = pairs(cpu)\n"
            "  local ok = pcall(function() t.total_percent = 0 end)\n"
            "  return t == cpu and not ok\n"
            "end })\n"
            "watch('reader', { cooldown = 0, when = function()\n"
            "  local seen\n"
            "  for k, v in pairs(cpu) do if k == 'total_percent' then seen = v end end\n"
            "  return cpu.total_percent == 75 and seen == 75\n"
            "end })\n") == 0);
        assert(e.eval_tick(mk(75, 50, 0, 0)) == 2);
        e.shutdown();
    }

    // N+11. watch() reads each field of opts once: an __index that
    //       answers differently the second time (a table where a string
    //       was) used to crash the load, the message read again by C++.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "local seen = {}\n"
            "local fields = { message = 'first', when = function() return true end }\n"
            "watch('flip', setmetatable({ cooldown = 0 }, { __index = function(_, k)\n"
            "  if seen[k] then return {} end\n"
            "  seen[k] = true\n"
            "  return fields[k]\n"
            "end }))\n") == 0);
        assert(e.rule_count() == 1);
        assert(e.rules()[0].message == "first");
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        e.shutdown();
    }

    // N+12. save_state() that cannot write keeps the old file: a write
    //       that fails (a full disk; RLIMIT_FSIZE stands in, EFBIG with
    //       SIGXFSZ ignored) used to be renamed over it, and every
    //       cooldown reset on the next start. The temp file is made anew
    //       (open_fresh_private()): a link there, /dev/full say, is
    //       removed, not written through.
    {
        char tmpl[] = "/tmp/budyk_state_XXXXXX";
        const char* dir = ::mkdtemp(tmpl);
        assert(dir != nullptr);
        const std::string path = std::string(dir) + "/state.tsv";
        const std::string tmp  = path + ".tmp";

        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string("watch('r', { for_ticks = 1, cooldown = 5, when = function() return true end })")
               == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);                // cooldown 5
        assert(e.save_state(path.c_str()) == 0);

        assert(::symlink("/dev/null", tmp.c_str()) == 0);        // removed, not followed
        e.eval_tick(mk(0, 0, 0, 0));                             // cooldown 4
        struct sigaction ign{}, old_act{};
        ign.sa_handler = SIG_IGN;
        sigemptyset(&ign.sa_mask);
        assert(::sigaction(SIGXFSZ, &ign, &old_act) == 0);
        struct rlimit lim{}, old_lim{};
        assert(::getrlimit(RLIMIT_FSIZE, &old_lim) == 0);
        lim = old_lim;
        lim.rlim_cur = 16;                                       // the next write fails
        assert(::setrlimit(RLIMIT_FSIZE, &lim) == 0);
        const int rc = e.save_state(path.c_str());
        assert(::setrlimit(RLIMIT_FSIZE, &old_lim) == 0);
        ::sigaction(SIGXFSZ, &old_act, nullptr);
        assert(rc == -EFBIG);
        assert(access(tmp.c_str(), F_OK) != 0);                  // the temp file is gone

        LuaEngine back;                                          // the old file is intact
        assert(back.init(false) == 0);
        assert(back.load_string("watch('r', { for_ticks = 1, cooldown = 5, when = function() return true end })")
               == 0);
        assert(back.load_state(path.c_str()) == 0);
        assert(back.rules()[0].cooldown_remaining == 5);
        back.shutdown();
        e.shutdown();
        ::unlink(path.c_str());
        ::rmdir(dir);
    }

    // N+12b. A state that has not changed is not written again: the daemon
    //        saves every 60 s, and wrote and fsynced the file on every idle
    //        L1 tick (a new file each time: the rename's inode tells).
    {
        char tmpl[] = "/tmp/budyk_state_XXXXXX";
        const char* dir = ::mkdtemp(tmpl);
        assert(dir != nullptr);
        const std::string path = std::string(dir) + "/state.tsv";
        auto inode = [&path] {
            struct stat st{};
            assert(::stat(path.c_str(), &st) == 0);
            return st.st_ino;
        };
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string("watch('r', { cooldown = 2, when = function() return false end })") == 0);
        assert(e.save_state(path.c_str()) == 0);
        const auto first = inode();
        e.eval_tick(mk(0, 0, 0, 0));                             // nothing changes
        assert(e.save_state(path.c_str()) == 0);
        assert(inode() == first);
        assert(e.save_state((path + ".other").c_str()) == 0);   // another file is written
        assert(::access((path + ".other").c_str(), F_OK) == 0);
        assert(e.load_string("watch('s', { when = function() return true end })") == 0);
        e.eval_tick(mk(0, 0, 0, 0));                             // s fires: its counts change
        assert(e.save_state(path.c_str()) == 0);
        assert(inode() != first);
        e.shutdown();
        ::unlink(path.c_str());
        ::unlink((path + ".other").c_str());
        ::rmdir(dir);
    }

    // N+13. The instruction limit holds against what used to dodge it.
    //       Each case once never returned (the tick waited forever); the
    //       alarm turns a regression into a failure instead of a hang.
    ::alarm(120);
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        e.set_limits(200000, LuaEngine::kDefaultMemoryLimit);
        const char* runaway[] = {
            // pcall() / xpcall() catching the limit's error and going on
            "while true do pcall(function() while true do end end) end",
            "while true do xpcall(function() while true do end end, function() while true do end end) end",
            // a message handler looping on its own: Lua ran it with the
            // hooks off, the limit's error having come from the hook
            "xpcall(function() while true do end end, function() while true do end end)",
            "local ok = pcall(function() while true do end end) error({})",
            // backtracking patterns: one VM instruction, unbounded C
            "return string.find(string.rep('a', 4000), string.rep('a*', 12) .. 'b')",
            "return (string.rep('a', 4000)):match(string.rep('a-', 12) .. 'b')",
            "for _ in string.gmatch(string.rep('a', 4000), string.rep('a*', 12) .. 'b') do end",
            "return string.gsub(string.rep('a', 4000), string.rep('a*', 12) .. 'b', '')",
            "return string.find(string.rep('(', 4000), '%b()')",
            // a plain search with a long needle
            "return string.find(string.rep('a', 1000000), string.rep('a', 400000) .. 'b', 1, true)",
            // nil moved onto nil, a quintillion times
            "table.move({}, 1, math.maxinteger - 1, 2)",
        };
        std::string src;
        int i = 0;
        for (const char* body : runaway) {
            src += "watch('r" + std::to_string(i++) + "', { cooldown = 0, when = function() " +
                   body + " end })\n";
        }
        src += "watch('ok', { cooldown = 0, when = function() return true end })\n";
        assert(e.load_string(src.c_str()) == 0);
        const int n = static_cast<int>(sizeof(runaway) / sizeof(runaway[0]));
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);                  // only 'ok'
        for (int r = 0; r < n; ++r) {
            const std::string& err = e.rules()[static_cast<size_t>(r)].last_error;
            if (err.find("instruction limit of 200000 exceeded") == std::string::npos) {
                std::fprintf(stderr, "rule r%d: '%s'\n", r, err.c_str());
                assert(false);
            }
        }
        // The next tick starts with the hook back at its interval.
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);

        // A level condition is held to it the same way.
        assert(e.add_level_condition(4, "string.find(string.rep('a', 4000), "
                                        "string.rep('a*', 12) .. 'b') ~= nil") == 0);
        std::vector<uint8_t> active;
        e.eval_level_conditions(mk(0, 0, 0, 0), &active);
        assert(active.empty());
        assert(e.level_conditions()[0].last_error.find("instruction limit") != std::string::npos);
        e.shutdown();
    }

    // N+13b. Work in C under the default limit: each body stayed within
    //        it in VM instructions and took from half a second to minutes
    //        a tick (one instruction copies a string of any length; a
    //        match under 1024 steps was never charged; a plain search
    //        charged only where its first character turned up; insert
    //        and sort loop in C). Each now ends at the limit, and the
    //        tick takes no more than a fraction of a second for them all.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        const char* heavy[] = {
            "local s = string.rep('a', 2^21) for i = 1, 150000 do local t = s .. 'x' end",
            "local s = string.rep('a', 2^22) for i = 1, 20000 do local t = s:upper() end",
            "local s = string.rep('a', 330) for i = 1, 100000 do s:find('^a*b') end",
            "local s = string.rep('a', 2^22) for i = 1, 20000 do s:find('b', 1, true) end",
            "local t = {} for i = 1, 100000 do table.insert(t, 1, i) end",
            "local t = {} for i = 1, 100000 do t[i] = -i end table.sort(t)",
            // table.sort with no comparator compares strings in C, an
            // O(length) memcmp the n log n count did not see: 2000 refs
            // to one 4 MiB string held the tick for 5 s.
            "local s = string.rep('x', 2^22) local t = {} "
            "for i = 1, 2000 do t[i] = s end table.sort(t)",
            // 1500 refs to a 4 KB string: the bytes alone are under the
            // limit, so it is the log2 n factor (a comparison per level)
            // that carries it over.
            "local s = string.rep('x', 4000) local t = {} "
            "for i = 1, 1500 do t[i] = s end table.sort(t)",
        };
        std::string src;
        int i = 0;
        for (const char* body : heavy) {
            src += "watch('h" + std::to_string(i++) + "', { cooldown = 0, when = function() " +
                   body + " end })\n";
        }
        assert(e.load_string(src.c_str()) == 0);
        const auto t0 = std::chrono::steady_clock::now();
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 0);
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const int n = static_cast<int>(sizeof(heavy) / sizeof(heavy[0]));
        for (int r = 0; r < n; ++r) {
            const std::string& err = e.rules()[static_cast<size_t>(r)].last_error;
            if (err.find("instruction limit of 1000000 exceeded") == std::string::npos) {
                std::fprintf(stderr, "rule h%d: '%s'\n", r, err.c_str());
                assert(false);
            }
        }
        std::fprintf(stderr, "N+13b: %d heavy rules ended at the limit in %.3f s\n", n, took);
        // Ordinary string building stays well inside it.
        LuaEngine ok;
        assert(ok.init(false) == 0);
        assert(ok.load_string(
            "watch('fine', { cooldown = 0, when = function()\n"
            "  local parts = {}\n"
            "  for i = 1, 2000 do parts[#parts + 1] = string.format('%d:%s', i, ('x'):rep(40)) end\n"
            "  local t = {} for i = 1, 500 do table.insert(t, 1, i) end table.sort(t)\n"
            "  local names = { 'mango', 'apple', 'pear', 'kiwi', 'fig' }\n"
            "  table.sort(names)\n"                   // short strings, the default comparator
            "  return #table.concat(parts, ',') > 0 and string.find(table.concat(parts), '1999:', 1, true) ~= nil\n"
            "    and names[1] == 'apple' and names[5] == 'pear'\n"
            "end })\n") == 0);
        assert(ok.eval_tick(mk(0, 0, 0, 0)) == 1);
        assert(ok.rules()[0].last_error.empty());
        // The up-front charge above is for the default comparator, in C.
        // A sort with a Lua comparator runs it between comparisons, so the
        // count hook fires: its `a < b` over long strings is the same
        // uncharged instruction 45c's CPU-time limit covers.
    }

    // N+14. What the limit does not need to stop still works as Lua's:
    //       patterns, rep, move, xpcall and the table functions on plain
    //       tables. rep("") is "" at once; a table with __len, __index or
    //       __newindex is refused by concat / insert / remove / sort, and
    //       a metatable with __gc by setmetatable.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('lua', { cooldown = 0, when = function()\n"
            "  local k, v = ('key=value'):match('^(%w+)=(%w+)$')\n"
            "  local s, n = string.gsub('a,b,,c', ',', ';')\n"
            "  local up = ('hello world'):gsub('%w+', function(w) return w:upper() end)\n"
            "  local words = 0 for _ in ('one two  three'):gmatch('%S+') do words = words + 1 end\n"
            "  local i, j = string.find('x(a(b)c)y', '%b()')\n"
            "  local f = string.find('THE (quick) fox', '%f[%a]%a+', 5)\n"
            "  local p = string.find('a.b', '.', 1, true)\n"
            "  local t = { 3, 1, 2 } table.sort(t) table.insert(t, 4) table.remove(t, 1)\n"
            "  local m = table.move({ 1, 2, 3 }, 1, 3, 2, {})\n"
            "  return k == 'key' and v == 'value' and s == 'a;b;;c' and n == 3\n"
            "    and up == 'HELLO WORLD' and words == 3 and i == 2 and j == 8 and f == 6\n"
            "    and p == 2 and table.concat(t, ',') == '2,3,4' and m[2] == 1 and m[4] == 3\n"
            "    and string.rep('ab', 3, '-') == 'ab-ab-ab' and string.rep('', math.maxinteger) == ''\n"
            "    and string.rep('', 5, '') == '' and string.rep('x', 0) == ''\n"
            "    and select(2, xpcall(function(a, b) return a + b end, print, 2, 3)) == 5\n"
            "    and select(2, xpcall(function() error('x', 0) end, function(m) return m .. '!' end)) == 'x!'\n"
            "    and not xpcall(error, function() error('again') end)\n"
            "    and getmetatable(setmetatable({}, { __index = {} })) ~= nil\n"
            "end })\n"
            "watch('len', { cooldown = 0, when = function()\n"
            "  table.insert(setmetatable({}, { __len = function() return 1e15 end }), 1, 'x')\n"
            "end })\n"
            "watch('index', { cooldown = 0, when = function()\n"
            "  return table.concat(setmetatable({}, { __index = table.concat }), '', 1, 1e15)\n"
            "end })\n"
            // Lua runs finalizers with hooks off: no __gc in rules
            "watch('gc', { cooldown = 0, when = function()\n"
            "  setmetatable({}, { __gc = function() while true do end end })\n"
            "end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        assert(e.rules()[0].last_error.empty());
        assert(e.rules()[1].last_error.find("table.insert: a table with __len is not supported") !=
               std::string::npos);
        assert(e.rules()[2].last_error.find("table.concat: a table with __index is not supported") !=
               std::string::npos);
        assert(e.rules()[3].last_error.find("setmetatable: __gc is not supported") != std::string::npos);
        e.shutdown();
    }

    // watch() registers rules while the rules file loads. From a rule's
    // when() or action it ran while eval_tick() walked the rules: the
    // vector grew under the loop (a heap use-after-free under ASan on the
    // first tick), and each tick added rules. It is an error there now,
    // and the rules stay as loaded.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('w', { cooldown = 0, when = function()\n"
            "  for i = 1, 64 do watch('x' .. i, { when = function() return true end }) end\n"
            "  return true\n"
            "end })\n"
            "watch('a', { cooldown = 0, when = function() return true end,\n"
            "  action = function() watch('y', { when = function() return true end }) end })\n")
            == 0);
        for (int t = 0; t < 3; ++t) assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);   // 'a' fires
        assert(e.rule_count() == 2);
        assert(e.rules()[0].last_error.find("cannot be called from a rule") != std::string::npos);
        assert(e.rules()[1].last_error.find("cannot be called from a rule") != std::string::npos);
        e.shutdown();
    }
    ::alarm(0);

    // 38. freeze(): a pid past INT_MAX is refused, not taken as the int it
    //     truncates to (2^32 + n was n); budyk's own pid and init are
    //     refused before kill() whatever the allowlist (a rule over
    //     proc.top with budyk at the top SIGSTOPped the daemon, and
    //     nothing ever sent SIGCONT).
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        e.set_freeze_enabled(true);
        char buf[160];
        std::snprintf(buf, sizeof(buf), "freeze(%lld)\n",
                      4294967296LL + static_cast<long long>(::getpid()));
        assert(e.load_string(buf) != 0);
        assert(e.last_error().find("pid must be a positive integer") != std::string::npos);
        std::snprintf(buf, sizeof(buf), "freeze(%d)\n", static_cast<int>(::getpid()));
        assert(e.load_string(buf) != 0);                  // we are still running
        assert(e.last_error().find("budyk itself") != std::string::npos);
        assert(e.load_string("unfreeze(1)\n") != 0);
        assert(e.last_error().find("refusing pid 1 (init)") != std::string::npos);
        e.shutdown();
    }

    // 39. alert() with a message that is not a string (a comparison's
    //     boolean, a table) is an error, not an empty message sent without
    //     a word; a number reads as its text.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string("alert('r', 'warning', cpu == nil)\n") != 0);
        assert(e.last_error().find("'message' must be a string, not boolean") != std::string::npos);
        assert(e.load_string("alert('r', 'warning', {})\n") != 0);
        assert(e.last_error().find("not table") != std::string::npos);
        assert(e.load_string("alert('r', 'warning', 42)\n") == 0);
        const auto alerts = e.take_alerts();
        assert(alerts.size() == 1 && alerts[0].message == "42");
        e.shutdown();
    }

#ifdef BUDYK_EXEC_BUILT   // exec() in the build: ENABLE_EXEC (6b without it)
    // 40. exec() with a timeout of 0, a negative one or a fraction is an
    //     error (each meant the default 30 s, without a word); a table
    //     without one keeps the default.
    {
        LuaEngine e;
        assert(e.init(/*enable_exec*/ true) == 0);
        assert(e.load_string(
            "ok, err = pcall(exec, '/bin/true', 0)\n"
            "bad0 = (ok == false and tostring(err):find('timeout') ~= nil)\n"
            "ok, err = pcall(exec, '/bin/true', -5)\n"
            "badneg = (ok == false and tostring(err):find('whole number') ~= nil)\n"
            "ok, err = pcall(exec, '/bin/true', 0.5)\n"
            "badfrac = (ok == false and tostring(err):find('timeout') ~= nil)\n"
            "ok, err = pcall(exec, '/bin/true', { timeout = 0 })\n"
            "badtbl = (ok == false and tostring(err):find('timeout') ~= nil)\n"
            "ok, err = pcall(exec, '/bin/true', { wait = false })\n"
            "fine = (ok == true)\n"
            "watch('t', { when = function() return bad0 and badneg and badfrac and badtbl and fine end })\n")
            == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        e.shutdown();
    }

#endif // BUDYK_EXEC_BUILT
    // 41. One rule per name: a second watch() of a name is refused at load
    //     (the state file keeps one line per name, so two rules called
    //     the same both read the second's zeros after a reload, and the
    //     first re-fired mid-cooldown).
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('dup', { when = function() return true end })\n"
            "watch('dup', { when = function() return false end })\n") != 0);
        assert(e.last_error().find("watch(dup): a rule of that name is already registered")
               != std::string::npos);
        assert(e.rule_count() == 1);
        e.shutdown();
    }

    // 42. `files` is a table whether the watcher runs or not: with
    //     security.file_watch off it was nil, and a rules file shared with
    //     hosts that watch files errored on every tick ("attempt to index
    //     a nil value (global 'files')"). The rule is simply false.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('tamper', { when = function()\n"
            "  local f = files['/etc/sudoers']\n"
            "  return f ~= nil and f.tampered\n"
            "end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 0);
        assert(e.rules()[0].last_error.empty());
        e.shutdown();
    }

    // 43. The sample globals exist at load time, as proxies of a sample
    //     with nothing collected: a file-scope read (spec §3.6.2's
    //     `pairs(net.interfaces)`) is refused as "not collected", not as
    //     "attempt to index a nil value (global 'net')".
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string("for name, iface in pairs(net.interfaces) do end\n") != 0);
        assert(e.last_error().find("nil value") == std::string::npos);
        assert(e.last_error().find("collected") != std::string::npos);
        e.shutdown();
    }

    // 44. collectgarbage() is charged with the heap it walks: a loop of
    //     full collections ran under the instruction limit (one CALL
    //     each) and held the tick for minutes on a large heap. "count"
    //     reads; "stop" (collection off for every later tick) is refused.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "t = {}\n"
            "for i = 1, 20000 do t[i] = { i } end\n"
            "watch('gc', { when = function()\n"
            "  for i = 1, 1000 do collectgarbage() end\n"
            "  return false\n"
            "end })\n"
            "watch('count', { when = function() return collectgarbage('count') > 0 end })\n"
            "watch('stop', { when = function() collectgarbage('stop') return false end })\n") == 0);
        e.set_limits(100000, LuaEngine::kDefaultMemoryLimit);    // the heap is a megabyte: 6 collections
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);                 // 'count' fired
        assert(e.rules()[0].last_error.find("instruction limit") != std::string::npos);
        assert(e.rules()[1].last_error.empty());
        assert(e.rules()[2].last_error.find("not available") != std::string::npos);
        e.shutdown();
    }

    // 45. print() is charged with the bytes it writes: print(big) in a
    //     loop wrote gigabytes to the log in one tick under the limit.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        e.set_limits(20000, LuaEngine::kDefaultMemoryLimit);
        assert(e.load_string(
            "big = string.rep('x', 100000)\n"
            "watch('p', { when = function()\n"
            "  for i = 1, 100 do print(big) end\n"
            "  return false\n"
            "end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 0);
        assert(e.rules()[0].last_error.find("instruction limit") != std::string::npos);
        e.shutdown();
    }

    // 45b. alert() is charged by the bytes it sends out, as print() is:
    //      in a loop it wrote 670 MB to the log in one tick, 5.6 s of it,
    //      under the limit (each call was one instruction).
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        e.set_limits(20000, LuaEngine::kDefaultMemoryLimit);
        assert(e.load_string(
            "msg = string.rep('m', 4000)\n"
            "watch('a', { when = function()\n"
            "  for i = 1, 1000 do alert('a', 'info', msg) end\n"
            "  return false\n"
            "end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 0);
        assert(e.rules()[0].last_error.find("instruction limit") != std::string::npos);
        const size_t sent = e.take_alerts().size() + static_cast<size_t>(e.alerts_dropped());
        assert(sent < 400);   // some 300 of 4 KiB in 20 000 instructions, not 1000
        e.shutdown();
    }

    // 45c. Work the instruction count does not see is bounded by the
    //      thread's CPU time: comparing two long strings is one VM
    //      instruction and an O(n) memcmp, and 200 000 of two 5 MiB
    //      strings held the tick 55 s under the default limits.
    const auto cpu_now = [] {
        struct timespec ts{};
        assert(::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0);
        return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) / 1e9;
    };
    double cmp_cpu = 0;   // CPU time of one comparison of two 2 MiB strings, s (45d too)
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        const uint64_t limit = e.cpu_limit_ns();          // 1 s at the defaults (10 s sanitized)
        assert(limit == 1000000000ULL || limit == 10000000000ULL);
        // What a comparison of two 2 MiB strings takes on this machine,
        // in the thread's CPU time, as the limit is.
        LuaEngine probe;
        assert(probe.init(false) == 0);
        assert(probe.load_string(
            "a = string.rep('x', 2 << 20)\n"
            "b = string.rep('x', 2 << 20)\n"
            "watch('cmp', { when = function()\n"
            "  for i = 1, 100 do if a == b then end end\n"
            "  return false\n"
            "end })\n") == 0);
        const double p0 = cpu_now();
        assert(probe.eval_tick(mk(0, 0, 0, 0)) == 0);
        cmp_cpu = (cpu_now() - p0) / 100;
        assert(probe.rules()[0].last_error.empty());
        probe.shutdown();
        // The comparisons must cost some times the limit's share of an
        // instruction (1 us, 10 us sanitized), or the loop ends under the
        // CPU limit, or at the instruction limit: compared as globals,
        // five instructions a pass, 2 MiB strings took 9 us an
        // instruction on a CI runner, and 200 000 comparisons ended in
        // 9 s, under the sanitized limit of 10 s. Here a comparison is
        // some two instructions (locals, eight a pass), and the strings
        // are doubled until it costs four times their share: the 50 000
        // passes, 850 000 instructions, take nearly four limits of CPU.
        // No more than 8 MiB: the load's allocations are charged too, 64
        // bytes an instruction, and two strings of 16 MiB and their
        // buffers are the whole limit.
        const double share = static_cast<double>(limit) / 1e9 /
                             static_cast<double>(LuaEngine::kDefaultInstructionLimit);
        int mib = 2;
        while (cmp_cpu * mib / 2 < 4 * share * 17 / 8 && mib < 8) mib *= 2;
        const double cmp = cmp_cpu * mib / 2;             // one of the loop's comparisons, s
        e.set_limits(LuaEngine::kDefaultInstructionLimit, static_cast<size_t>(4 * mib + 8) << 20);
        assert(e.cpu_limit_ns() == limit);
        char chunk[512];
        std::snprintf(chunk, sizeof(chunk),
            "a = string.rep('x', %d << 20)\n"
            "b = string.rep('x', %d << 20)\n"
            "watch('cmp', { when = function()\n"
            "  local x, y = a, b\n"
            "  for i = 1, 50000 do\n"
            "    if x == y then end if x == y then end if x == y then end if x == y then end\n"
            "    if x == y then end if x == y then end if x == y then end if x == y then end\n"
            "  end\n"
            "  return false\n"
            "end })\n", mib, mib);
        assert(e.load_string(chunk) == 0);
        // The clock is read once a hook interval (1000 instructions, some
        // 470 of these comparisons), so the limit may be overrun by one:
        // milliseconds here, where the interval then shrinks, but seconds
        // on an emulated CPU, where the first interval crosses the limit
        // by itself: on FreeBSD arm64 under QEMU, 100 comparisons of 4
        // MiB strings took 36 ms each, and a call was stopped after
        // nearly three intervals' time. The allowance is some eight.
        const auto w0 = std::chrono::steady_clock::now();
        const double t0 = cpu_now();
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 0);
        const double took = cpu_now() - t0;
        std::fprintf(stderr, "test_lua_engine: 45c took %.3f s of CPU (%.3f s wall), %llu clock "
                     "reads, %.3f ms of CPU a comparison of %d MiB, limit %.3f s\n", took,
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - w0).count(),
                     static_cast<unsigned long long>(e.clock_reads()), cmp * 1e3, mib,
                     static_cast<double>(limit) / 1e9);
        char want[64];
        std::snprintf(want, sizeof(want), "CPU time limit of %llu ms exceeded",
                      static_cast<unsigned long long>(limit / 1000000));
        assert(e.rules()[0].last_error.find(want) != std::string::npos);
        // Four limits or more unbounded (400 000 comparisons).
        assert(took < static_cast<double>(limit) / 1e9 + 4000 * cmp + 0.5);
        // The CPU time is each call's, not the engine's: rules that each
        // take a few ms, tick after tick, past the limit in all, run on.
        LuaEngine busy;
        assert(busy.init(false) == 0);
        assert(busy.load_string(
            "watch('work', { when = function()\n"
            "  local x = 0 for k = 1, 300000 do x = x + k end\n"
            "  return false\n"
            "end })\n") == 0);
        const auto b0 = std::chrono::steady_clock::now();
        int calls = 0;
        const auto past = std::chrono::milliseconds(static_cast<long long>(limit / 1000000) + 500);
        while (std::chrono::steady_clock::now() - b0 < past) {
            busy.eval_tick(mk(0, 0, 0, 0));
            assert(busy.rules()[0].last_error.empty());
            ++calls;
        }
        assert(calls >= 2);
        busy.shutdown();
        LuaEngine big;                                    // the limit scales with the count
        assert(big.init(false) == 0);
        big.set_limits(4'000'000, LuaEngine::kDefaultMemoryLimit);
        assert(big.cpu_limit_ns() == 4 * limit);
        big.shutdown();
        e.shutdown();
    }

    // 45c2. A thread's CPU clock that steps back, as FreeBSD's may, counts
    //       as nothing: the difference, unsigned, was past every limit
    //       and stopped a rule of a few ms.
    {
        CpuMeter m;
        m.begin(5'000'000);
        assert(m.total_ns() == 0 && m.read(5'000'400) == 400);
        assert(m.read(1'000'000) == 0 && m.total_ns() == 400);     // 4 ms back
        assert(m.read(1'000'250) == 250 && m.total_ns() == 650);   // on from there
        assert(m.read(1'000'250) == 0 && m.total_ns() == 650);
        m.begin(10);
        assert(m.total_ns() == 0 && m.read(0) == 0 && m.read(7) == 7 && m.total_ns() == 7);
    }

    // 45d. The hook's interval follows the work: while comparisons of
    //      long strings run, the clock is read every millisecond or so
    //      (once in 1000 instructions, some 260 comparisons, they could
    //      overrun the limit by that much each time), and once cheap
    //      instructions follow it is read once in 1000 again. Read on
    //      every instruction after one slow interval, as it was, a rules
    //      file of 80 million instructions took minutes to load in an
    //      emulated VM, and 40 million took 10 s of CPU here, not 0.3 s.
    {
        // Some 0.1 s of comparisons, and more than one interval of them
        // (an emulated CPU takes seconds for those 400).
        const double want_n = 0.1 / cmp_cpu;
        const int n = want_n < 400 ? 400 : want_n > 3000 ? 3000 : static_cast<int>(want_n);
        char slow[256];
        std::snprintf(slow, sizeof(slow),
            "a = string.rep('x', 2 << 20)\n"
            "b = string.rep('x', 2 << 20)\n"
            "watch('slow', { when = function()\n"
            "  for i = 1, %d do if a == b then end end\n"
            "  return false\n"
            "end })\n", n);
        LuaEngine e;
        assert(e.init(false) == 0);
        e.set_limits(100'000'000, 64u << 20);
        assert(e.load_string(slow) == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 0);
        assert(e.rules()[0].last_error.empty());
        std::fprintf(stderr, "test_lua_engine: 45d %d comparisons, %llu clock reads\n", n,
                     static_cast<unsigned long long>(e.clock_reads()));
        // One read in 1000 instructions at the full interval (at most 12);
        // one every 0.5 to 1 ms of comparisons past the first: some 70.
        assert(e.clock_reads() > 20);
        e.shutdown();
        LuaEngine c;
        assert(c.init(false) == 0);
        c.set_limits(100'000'000, 64u << 20);
        assert(c.load_string(
            "a = string.rep('x', 2 << 20)\n"
            "b = string.rep('x', 2 << 20)\n"
            "watch('then_cheap', { when = function()\n"
            "  for i = 1, 400 do if a == b then end end\n"
            "  local x = 0 for i = 1, 5000000 do x = x + i end\n"
            "  return false\n"
            "end })\n") == 0);
        assert(c.eval_tick(mk(0, 0, 0, 0)) == 0);
        assert(c.rules()[0].last_error.empty());
        // 10 million cheap instructions: 10 000 reads at the full
        // interval, millions at one.
        assert(c.clock_reads() < 30000);
        c.shutdown();
    }

    // 46. An alert's name and message are cut to kMaxAlertNameBytes /
    //     kMaxAlertMessageBytes (copies of them live outside the Lua
    //     heap's limit: the queue, the channels' jobs, the dashboard's
    //     frame), and past kMaxPendingAlerts a tick the rest are counted.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "watch('big', { when = function()\n"
            "  alert(string.rep('n', 1000), 'warning', string.rep('m', 10000))\n"
            "  for i = 1, 299 do alert('many', 'info', 'x') end\n"
            "  return false\n"
            "end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 0);
        const std::vector<AlertEvent> got = e.take_alerts();
        assert(got.size() == LuaEngine::kMaxPendingAlerts);
        assert(e.alerts_dropped() == 300 - LuaEngine::kMaxPendingAlerts);
        assert(got[0].rule.size() < LuaEngine::kMaxAlertNameBytes + 32);
        assert(got[0].rule.find(" bytes cut)") != std::string::npos);
        assert(got[0].message.size() < LuaEngine::kMaxAlertMessageBytes + 32);
        assert(got[0].message.compare(0, 10, "mmmmmmmmmm") == 0);
        assert(got[0].message.find("(5904 bytes cut)") != std::string::npos);
        assert(got[1].message == "x");
        e.shutdown();
    }

    // 47. A rules file is text: Lua does not verify bytecode, and a
    //     precompiled chunk could do what no sandbox prevents. string.dump
    //     is gone with it.
    {
        // Real bytecode, from a plain Lua state of this test's own: a
        // chunk that defines a rule, as `luac` would write it.
        std::string chunk;
        {
            lua_State* L = luaL_newstate();
            assert(L != nullptr);
            assert(luaL_loadstring(L, "watch('compiled', { when = function() return true end })") == LUA_OK);
            auto writer = [](lua_State*, const void* p, size_t sz, void* ud) -> int {
                static_cast<std::string*>(ud)->append(static_cast<const char*>(p), sz);
                return 0;
            };
            assert(lua_dump(L, writer, &chunk, 0) == 0);
            lua_close(L);
        }
        assert(chunk.size() > 4 && chunk[0] == '\x1b');
        char tmpl[] = "/tmp/budyk_rules_bin_XXXXXX";
        const int fd = ::mkstemp(tmpl);
        assert(fd >= 0);
        assert(::write(fd, chunk.data(), chunk.size()) == static_cast<ssize_t>(chunk.size()));
        ::close(fd);
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_file(tmpl) != 0);                          // it loaded, and the rule ran
        assert(e.last_error().find("binary chunk") != std::string::npos);
        assert(e.rule_count() == 0);
        assert(e.load_string("assert(string.dump == nil)") == 0);
        e.shutdown();
        ::unlink(tmpl);
    }

    // 48. `files` and its entries are read-only, as the sample tables are:
    //     a rule could set files[p].tampered = false and hide the event
    //     from the rule after it.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        FileWatchState st;
        st.modifies["/etc/x"] = 1;
        st.tampered_this_tick.insert("/etc/x");
        e.set_file_state(st);
        assert(e.load_string(
            "watch('hide', { when = function() files['/etc/x'].tampered = false return false end })\n"
            "watch('add',  { when = function() files.y = 1 return false end })\n"
            "watch('read', { when = function() return files['/etc/x'].tampered and files['/etc/x'].modifies == 1 end })\n"
            "watch('iter', { when = function() local n = 0 for p, f in pairs(files) do n = n + f.modifies end return n == 1 end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 2);
        assert(e.rules()[0].last_error.find("read-only") != std::string::npos);
        assert(e.rules()[1].last_error.find("read-only") != std::string::npos);
        assert(e.rules()[2].last_error.empty() && e.rules()[3].last_error.empty());
        e.shutdown();
    }

    // 49. A probe engine (the reload's check of the new file): alert()
    //     at file scope queues nothing and sends nothing (it went out
    //     twice per reload), and escalate() needs the level names, which
    //     the daemon gives the probe too.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        e.set_probe(true);
        e.set_level_names({"L1", "L2", "L3"});
        assert(e.load_string("alert('boot', 'info', 'loaded')\nescalate('L3', 5)\n") == 0);
        assert(e.take_alerts().empty());
        assert(e.take_escalations().size() == 1);
        e.shutdown();
    }

#ifdef BUDYK_EXEC_BUILT   // exec() in the build: ENABLE_EXEC (6b without it)
    // 50. exec()'s arguments together are bounded (64 KiB): a queued job
    //     keeps a copy outside the Lua heap's limit.
    {
        LuaEngine e;
        assert(e.init(true) == 0);
        assert(e.load_string(
            "watch('huge', { when = function()\n"
            "  exec({ '/bin/true', string.rep('a', 70000) })\n"
            "  return false\n"
            "end })\n"
            "watch('fine', { when = function()\n"
            "  local r = exec({ '/bin/true', string.rep('a', 1000) })\n"
            "  return r.queued\n"
            "end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        assert(e.rules()[0].last_error.find("over 65536") != std::string::npos);
        assert(e.rules()[1].last_error.empty());
        e.exec_worker().stop(2000);
        e.shutdown();
    }

#endif // BUDYK_EXEC_BUILT
    // 51. What a rule assigns of budyk's globals (the sample tables,
    //     files, uptime_seconds) is set back once it ran, and is its
    //     error: `uptime_seconds = 0` (a typo for ==) changed what every
    //     rule after it in the tick read. The rules after it read what
    //     the bind set; a rules file's own globals are set as before; a
    //     file-scope assignment is the file's error at load.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "state = 0\n"
            "watch('typo',   { when = function() uptime_seconds = 0 return true end, cooldown = 0 })\n"
            "watch('drop',   { when = function() cpu = nil return true end, cooldown = 0 })\n"
            "watch('mine',   { when = function() state = state + 1 return state == 1 end, cooldown = 0 })\n"
            "watch('reads',  { when = function() return uptime_seconds == 1234 and cpu.total_percent == 42 end, cooldown = 0 })\n"
            "watch('again',  { when = function() return true end, cooldown = 0,\n"
            "                  action = function() uptime_seconds = 5 end })\n") == 0);
        Sample s = mk(42, 0, 0, 0);
        s.uptime_seconds = 1234;
        assert(e.eval_tick(s) == 5);
        assert(e.rules()[0].last_error.find("assigned 'uptime_seconds'") != std::string::npos);
        assert(e.rules()[1].last_error.find("assigned 'cpu'") != std::string::npos);
        assert(e.rules()[2].last_error.empty() && e.rules()[3].last_error.empty());
        assert(e.rules()[4].last_error.find("assigned 'uptime_seconds'") != std::string::npos);
        // The next tick (mine's state is past 1): the rule that reads
        // them still finds the bound values (the action's assignment
        // was set back too).
        assert(e.eval_tick(s) == 4 && e.rules()[3].last_error.empty() &&
               e.rules()[3].fire_count == 2);
        LuaEngine f;
        assert(f.init(false) == 0);
        assert(f.load_string("files = {}\n") != 0);
        assert(f.last_error().find("assigned 'files'") != std::string::npos);
        f.shutdown();
        e.shutdown();
    }

    // 52. A rules file that gives _G a metatable of its own (a
    //     strict-globals guard) keeps working: the bind raw-sets, and
    //     what the file's guard refuses is the rule's error as before.
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_string(
            "setmetatable(_G, { __newindex = function(t, k, v) rawset(t, k, v) end,\n"
            "                   __index = function(t, k) error('undefined global ' .. k) end })\n"
            "counter = 0\n"
            "watch('own', { when = function() counter = counter + 1 return counter == 1 and cpu.total_percent == 0 end })\n"
            "watch('undef', { when = function() return nosuch end })\n") == 0);
        assert(e.eval_tick(mk(0, 0, 0, 0)) == 1);
        assert(e.rules()[0].last_error.empty());
        assert(e.rules()[1].last_error.find("undefined global nosuch") != std::string::npos);
        e.shutdown();
    }

    // 53. load_buffer() loads the text whole, as the chunk it is named:
    //     an error names the file ("@x.lua" reads "x.lua:2:"), and a NUL
    //     byte is a byte of the text, not its end (load_string() stopped
    //     there, and a rules file with one past a comment loaded what
    //     the check never saw).
    {
        LuaEngine e;
        assert(e.init(false) == 0);
        assert(e.load_buffer("x = 1\nx = = 2\n", "@x.lua") != 0);
        assert(e.last_error().rfind("x.lua:2:", 0) == 0);
        const std::string with_nul("y = 1\n\0z = 2\n", 13);
        assert(e.load_string(with_nul.c_str()) == 0);         // "y = 1\n" alone
        assert(e.load_buffer(with_nul, "@y.lua") != 0);       // the NUL is read
        assert(e.last_error().rfind("y.lua:2:", 0) == 0);
        assert(e.load_buffer("watch('b', { when = function() return true end })\n",
                             "=rules.yaml (generated Lua)") == 0);
        assert(e.rule_count() == 1);
        e.shutdown();
    }

#ifdef BUDYK_EXEC_BUILT   // exec() in the build: ENABLE_EXEC (6b without it)
    // 54. The stop flag ends the tick: an inline exec() (wait = true) in
    //     progress is cancelled, and the rules after it do not run. Two
    //     rules waiting on hung commands held the daemon's SIGTERM for
    //     120 s (60 each), past systemd's 90, and the SIGKILL lost the
    //     rule state and the open fold windows.
    if (access("/bin/sleep", X_OK) == 0) {
        LuaEngine e;
        assert(e.init(/*enable_exec*/ true) == 0);
        std::atomic<bool> stop{false};
        e.set_stop_flag(&stop);
        assert(e.load_string(
            "watch('slow', { when = function()\n"
            "  local r = exec({'/bin/sleep', '20'}, { timeout = 30, wait = true })\n"
            "  return r.ok == false\n"
            "end })\n"
            "watch('next', { when = function() return true end })\n") == 0);
        std::thread t([&stop] {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            stop = true;
        });
        const auto t0 = std::chrono::steady_clock::now();
        const int fired = e.eval_tick(mk(0, 0, 0, 0));
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        t.join();
        assert(took < 5.0);                     // not the command's 20 s
        assert(fired == 1);                     // 'slow' fired (r.ok false: cancelled)
        assert(e.rules()[0].fire_count == 1 && e.rules()[1].fire_count == 0);   // 'next' did not run
        stop = false;
        e.eval_tick(mk(0, 0, 0, 0));            // the flag down: the rules run again ('slow' waits
        assert(e.rules()[1].fire_count == 1);   // its 20 s? no: its cooldown holds it, 'next' fires)
        e.shutdown();
    }

#endif // BUDYK_EXEC_BUILT
    std::printf("test_lua_engine: PASS\n");
    return 0;
}
