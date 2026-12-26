// SPDX-License-Identifier: BSD-3-Clause
// What the TUI reads off the daemon's replies (any server it is pointed
// at, or anyone between): the HTTP reply, its cookie and Retry-After,
// and the /api/samples (its processes, the jail nearest a limit
// and the one with the most traffic), /api/levels and /api/health bodies.

#include "tui/tui.h"

#include <cassert>
#include <cstdint>
#include <string>

using namespace budyk::tui_detail;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string s(reinterpret_cast<const char*>(data), size);

    HttpReply r;
    if (parse_http_reply(s, &r)) {
        (void)session_cookie(r.headers);
        const int ra = retry_after_seconds(r.headers);
        assert(ra >= 0);
    }
    (void)session_cookie(s);
    (void)retry_after_seconds(s);

    (void)sample_number(s, "mem", "total");
    (void)sample_number(s, nullptr, "uptime_seconds");
    (void)sample_number(s, "cgroup", "memory_limited", -1.0);
    (void)sample_in_list(s, "groups", "cpu");
    (void)sample_has_group(s, "disk");
    (void)has_sample(s);
    (void)health_hostname(s);
    for (const ProcessRow& p : parse_processes(s)) (void)fit_columns(p.name, 24);
    JailLimit lim;
    if (nearest_jail_limit(s, &lim)) {
        assert(lim.limit > 0);
        (void)fit_columns(lim.jail, 24);
    }
    JailTraffic net;
    if (busiest_jail_net(s, &net)) (void)fit_columns(net.jail, 24);
    const auto levels = parse_levels(s);
    (void)level_label(levels, 3);
    (void)json_quote(s);
    return 0;
}
