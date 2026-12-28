// SPDX-License-Identifier: BSD-3-Clause
// The daemon's routes on a request off the wire: the bytes parsed as the
// server parses them (http_take_head()), then handed to the router. Two
// daemons: one with no password (every route reached) and one with a
// password (the login, the session cookie, the Host and Origin checks,
// /metrics's token in the Authorization header); the first byte picks
// one and the peer's address. The password's hash
// is not one Argon2 can use, so a login fails at once: the fuzzer is
// after the JSON, the cookie, the headers, the query.

#include "core/sample.h"
#include "daemon/router.h"
#include "web/http_parse.h"
#include "tmpdir.h"

#include <sys/stat.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

using namespace budyk;

namespace {

struct Daemon {
    Config                 cfg;
    HotBuffer              hot{32};
    std::mutex             hot_mtx;
    std::string            detail = "{\"collected\":[],\"cores\":[]}";
    std::deque<AlertEvent> alerts;
    TierManager            tm;
    SessionStore           sessions;
    LoginLimiter           limiter{1000000, 60, 1000000};   // never throttled: the login runs
    WebSocketHub           ws;
    Scheduler              sched;
    std::atomic<uint64_t>  last_poll{0};
    MetricsSnapshot        metrics;
    HttpHandler            handler;

    explicit Daemon(bool auth) : sched(cfg.scheduler) {
        if (auth) {
            cfg.auth_enabled = true;
            std::snprintf(cfg.password_hash, sizeof(cfg.password_hash), "%s", "$argon2id$v=19$fuzz");
        }
        cfg.web_allowed_hosts = {"budyk.example"};
        cfg.web_trusted_proxies = {"10.0.0.1"};
        const std::string dir = budyk_fuzz::tmpdir("router") + (auth ? "/auth" : "/open");
        ::mkdir(dir.c_str(), 0700);
        const int rc = tm.init(dir.c_str(), 1, 1, 1);
        assert(rc == 0);
        (void)rc;
        // A few samples, in the hot buffer and the rings, for /api/samples
        // and /api/range to serve.
        for (uint64_t i = 1; i <= 8; ++i) {
            Sample s{};
            s.timestamp_nanos = i * 1000000000ULL;
            s.level  = Level::L3;
            s.groups = kGroupsAll;
            hot.push(s);
            (void)tm.store(s);
            metrics.update(s, nullptr);
        }
        alerts.push_back(AlertEvent{1, "warning", "disk", "almost \"full\""});
        RouterDeps d;
        d.cfg = &cfg; d.hot = &hot; d.hot_mtx = &hot_mtx; d.tm = &tm;
        d.latest_detail = &detail; d.recent_alerts = &alerts;
        d.sessions = &sessions; d.limiter = &limiter; d.ws = &ws; d.sched = &sched;
        d.last_poll_ns = &last_poll;
        d.wake = [] {};
        d.version = "0.0.0-fuzz";
        d.hostname = "db1";
        d.metrics = &metrics;
        if (auth) d.metrics_token = "fuzz-token-0123456789";
        handler = make_router(d);
    }
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static std::unique_ptr<Daemon> open(new Daemon(false));
    static std::unique_ptr<Daemon> locked(new Daemon(true));
    if (size < 1) return 0;
    const uint8_t pick = data[0];
    const char* buf = reinterpret_cast<const char*>(data + 1);
    const size_t n = size - 1;

    const size_t end = http_find_header_end(buf, n < kHttpHeaderReadCap ? n : kHttpHeaderReadCap, 0);
    if (end == 0) return 0;
    HttpRequest req;
    size_t      len = 0;
    const char* why = nullptr;
    if (http_take_head(buf, n, end, &req, &len, &why) != 0) return 0;
    static const char* const kPeers[] = {"127.0.0.1", "10.0.0.1", "::1", "192.0.2.7"};
    req.peer = kPeers[(pick >> 1) & 3];

    Daemon& d = (pick & 1) != 0 ? *locked : *open;
    const HttpResponse r = d.handler(req);
    assert(r.status >= 100 && r.status <= 599);
    // /metrics in OpenMetrics' format ends in its mark, in the other has none.
    if (r.status == 200 && req.path == "/metrics") {
        const bool om  = r.content_type.compare(0, 28, "application/openmetrics-text") == 0;
        const bool eof = r.body.size() >= 6 && r.body.compare(r.body.size() - 6, 6, "# EOF\n") == 0;
        assert(om == eof);
        (void)om; (void)eof;
    }
    // A WebSocket upgrade's hijack takes a socket: not called here.
    return 0;
}
