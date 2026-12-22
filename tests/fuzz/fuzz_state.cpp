// SPDX-License-Identifier: BSD-3-Clause
// The files budyk serve reads back from its data_dir when it starts,
// whatever a crash, a full disk or another program left there. The first
// byte picks one; the rest is the file:
//
//   even  rule_state.tsv, the rules' counts (LuaEngine::load_state()),
//         for the two rules of kRules. Each count is one its rule can
//         hold (a cooldown no longer than the rule's, fewer hits than
//         fire it), the rules then run ten ticks, and the state saved
//         and read back into another engine is the same.
//   odd   sessions.tsv, the logins (SessionStore::load()), under a
//         password or none (bit 1). The table saved and read back holds
//         no more sessions than it did.

#include "core/sample.h"
#include "rules/lua_engine.h"
#include "tmpdir.h"
#include "web/session.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>

using namespace budyk;

namespace {

const char kRules[] =
    "watch('hot', { when = function() return cpu.total_percent > 50 end,\n"
    "               for_ticks = 3, cooldown = 5, action = function() end })\n"
    "watch('always', { when = function() return true end, action = function() end })\n";

void write_file(const std::string& path, const uint8_t* data, size_t size) {
    std::FILE* f = std::fopen(path.c_str(), "we");
    assert(f != nullptr);
    assert(size == 0 || std::fwrite(data, 1, size, f) == size);
    assert(std::fclose(f) == 0);
}

void check_counts(const LuaEngine& e) {
    for (const LuaRule& r : e.rules()) {
        assert(r.consecutive_hits >= 0 && r.consecutive_hits < r.for_ticks);
        assert(r.cooldown_remaining >= 0 && r.cooldown_remaining <= r.cooldown_ticks);
    }
}

void rule_state(const uint8_t* data, size_t size, const std::string& dir) {
    const std::string path = dir + "/rule_state.tsv";
    const std::string again = dir + "/rule_state.saved";
    write_file(path, data, size);

    LuaEngine e;
    assert(e.init(false) == 0);
    assert(e.load_string(kRules) == 0);
    assert(e.load_state(path.c_str()) == 0);
    check_counts(e);
    Sample s{};
    s.groups = kGroupsAll;
    s.level  = Level::L3;
    for (int i = 0; i < 10; ++i) {
        s.timestamp_nanos  += 1000000000;
        s.cpu.total_percent = (i % 4) != 3 ? 90.0 : 10.0;
        (void)e.eval_tick(s);
        check_counts(e);
    }
    assert(e.save_state(again.c_str()) == 0);

    LuaEngine back;
    assert(back.init(false) == 0);
    assert(back.load_string(kRules) == 0);
    assert(back.load_state(again.c_str()) == 0);
    assert(back.rules().size() == e.rules().size());
    for (size_t i = 0; i < e.rules().size(); ++i) {
        const LuaRule& a = e.rules()[i];
        const LuaRule& b = back.rules()[i];
        assert(a.consecutive_hits == b.consecutive_hits);
        assert(a.cooldown_remaining == b.cooldown_remaining);
        assert(a.fire_count == b.fire_count);
    }
    back.shutdown();
    e.shutdown();
}

void sessions(const uint8_t* data, size_t size, bool password, const std::string& dir) {
    const std::string path = dir + "/sessions.tsv";
    const std::string again = dir + "/sessions.saved";
    write_file(path, data, size);

    SessionStore st(3600);
    if (password) st.set_credential("$argon2id$v=19$m=65536,t=2,p=1$c2FsdA$aGFzaA");
    bool stale = false;
    assert(st.load(path.c_str(), &stale) == 0);
    assert(!stale || st.size() == 0);
    assert(st.save(again.c_str()) == 0);

    SessionStore back(3600);
    if (password) back.set_credential("$argon2id$v=19$m=65536,t=2,p=1$c2FsdA$aGFzaA");
    assert(back.load(again.c_str(), &stale) == 0);
    assert(!stale);
    // No more: one that expired in between is gone.
    assert(back.size() <= st.size());
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size == 0) return 0;
    const std::string& dir = budyk_fuzz::tmpdir("state");
    if ((data[0] & 1) == 0) {
        rule_state(data + 1, size - 1, dir);
    } else {
        sessions(data + 1, size - 1, (data[0] & 2) != 0, dir);
    }
    return 0;
}
