// SPDX-License-Identifier: BSD-3-Clause
// What FreeBSD's kernel writes about the jails' RACCT
// (src/collector/jails_common.c): a jail's usage, as rctl_get_racct(2)
// gives it, and every jail's rules, as rctl_get_rules(2) gives them for
// `jail:`. The text is the kernel's, but a jail's name in it is anyone's
// who can make a jail. On both platforms: the parsers are common.

#include "core/sample_c.h"

#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string text(reinterpret_cast<const char*>(data), size);   // NUL-terminated by c_str()

    // The usage: how many it found, or refused with the usage as it was.
    uint64_t u[BUDYK_RACCT_COUNT];
    for (auto& x : u) x = 12345;
    const int found = budyk_racct_parse_usage(text.c_str(), u);
    assert(found == -EINVAL || (found >= 0 && found <= BUDYK_RACCT_COUNT));
    if (found == -EINVAL) {
        for (const auto& x : u) assert(x == 12345);
    }
    for (const auto& x : u) assert(x <= UINT64_C(0x7fffffffffffffff) || x == 12345);

    // The rules, for a list of jails with names a rule might name.
    static std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
    budyk_jails_c j{};
    d->njails = 0;
    const char* names[] = {"probe1", "a", "www", "j.x", "a,b", "a:b", "", "jail", "probe"};
    uint32_t jid = 0;
    for (const char* n : names) budyk_jails_add_jail(&j, d.get(), ++jid, n, "", "/", 0);
    const int applied = budyk_racct_apply_rules(d.get(), text.c_str());
    size_t rules = 1;
    for (char c : text) rules += c == ',';
    assert(applied >= 0 && static_cast<size_t>(applied) <= rules);
    for (uint32_t i = 0; i < d->njails; ++i) {
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
            const uint64_t l = d->jails[i].racct_limit[r];
            assert(l == BUDYK_RACCT_NO_LIMIT || l <= UINT64_C(0x7fffffffffffffff));
        }
    }
    // A jail whose name has a comma or a colon, or none, never gets one.
    for (uint32_t i = 0; i < d->njails; ++i) {
        const char* n = d->jails[i].name;
        if (std::strchr(n, ',') == nullptr && std::strchr(n, ':') == nullptr && n[0] != '\0') continue;
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) assert(d->jails[i].racct_limit[r] == BUDYK_RACCT_NO_LIMIT);
    }
    return 0;
}
