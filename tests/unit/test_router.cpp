// SPDX-License-Identifier: BSD-3-Clause
//
// The daemon's HTTP routes, called directly through the handler that
// make_router() returns — no socket, no daemon. Real collaborators
// (hot buffer, tier manager on a temp dir, session store, limiter,
// hub, scheduler), so what is checked is what the daemon serves.
#include "daemon/router.h"

#include "core/clock.h"
#include "core/metric_set.h"
#include "core/sample.h"
#include "storage/detail_store.h"
#include "web/auth.h"
#include "web/http_util.h"

#include <atomic>
#include <deque>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace budyk;

namespace {

struct World {
    Config                 cfg;
    HotBuffer              hot{16};
    std::mutex             hot_mtx;
    TierManager            tm;
    DetailStore            ds;
    int                    detail_l1_mb = 1;    // tier3-detail.ring; 0 leaves it out
    bool                   with_detail = true;  // RouterDeps::ds set
    SessionStore           sessions;
    LoginLimiter           limiter{2, 60};     // two failures, then 429
    WebSocketHub           ws;
    Scheduler              sched;
    std::atomic<uint64_t>  last_poll{0};
    std::deque<AlertEvent> alerts;
    int                    wakes = 0;
    std::string            dir;
    HttpHandler            handler;
    int                    io_timeout_ms = 5000;        // the server's bounds, for the WebSocket upgrade
    size_t                 min_send_rate = 256 * 1024;
    MetricsSnapshot        metrics;
    bool                   with_metrics = true;         // RouterDeps::metrics set
    std::string            metrics_token;
    RuleSuggester*         suggester = nullptr;     // RouterDeps::suggester

    World() : sched(cfg.scheduler) {}
    explicit World(const SchedulerConfig& sc) : sched(sc) {}
    World(size_t hot_cap, uint64_t session_ttl_s)
        : hot(hot_cap), sessions(session_ttl_s), sched(cfg.scheduler) {}

    void init() {
        char tmpl[] = "/tmp/budyk_router_XXXXXX";
        dir = ::mkdtemp(tmpl);
        assert(!dir.empty());
        assert(tm.init(dir.c_str(), 1, 1, 1) == 0);
        assert(ds.init(dir.c_str(), 1, detail_l1_mb) == 0);
        RouterDeps d;
        d.cfg = &cfg; d.hot = &hot; d.hot_mtx = &hot_mtx; d.tm = &tm;
        if (with_detail) d.ds = &ds;
        d.sessions = &sessions; d.limiter = &limiter; d.ws = &ws; d.sched = &sched;
        d.last_poll_ns = &last_poll;
        d.poller_window_ns = 5ULL * 1000000000ULL;
        d.wake = [this] { ++wakes; };
        d.version = "9.9.9-test";
        d.hostname = "db\"1";                // escaped in the JSON
        d.recent_alerts = &alerts;
        d.io_timeout_ms = io_timeout_ms;
        d.min_send_rate = min_send_rate;
        if (with_metrics) d.metrics = &metrics;
        d.metrics_token = metrics_token;
        d.metrics_max_age_ns = 600ULL * 1000000000ULL;
        d.suggester = suggester;
        handler = make_router(d);
    }
    ~World() {
        tm.close();
        ds.close();
        for (const char* f : {"tier1.ring", "tier2.ring", "tier3.ring", "tier2-detail.ring",
                              "tier3-detail.ring"}) {
            ::unlink((dir + "/" + f).c_str());
        }
        ::rmdir(dir.c_str());
    }
};

// Requests as the HTTP server hands them over: the target already split
// into path and query.
HttpRequest get(const char* target, const std::string& cookie = "") {
    HttpRequest r;
    r.method = "GET";
    split_target(target, &r.path, &r.query);
    r.peer   = "127.0.0.1";
    if (!cookie.empty()) r.headers.push_back({"Cookie", cookie});
    return r;
}

HttpRequest post(const char* target, const std::string& body, const std::string& peer = "127.0.0.1",
                 const char* content_type = "application/json") {
    HttpRequest r;
    r.method = "POST";
    split_target(target, &r.path, &r.query);
    r.body   = body;
    r.peer   = peer;
    if (content_type != nullptr) r.headers.push_back({"Content-Type", content_type});
    return r;
}

std::string header(const HttpResponse& r, const char* name) {
    for (const auto& kv : r.extra_headers) if (kv.first == name) return kv.second;
    return {};
}

bool has(const std::string& s, const char* needle) { return s.find(needle) != std::string::npos; }

// The session cookie's name from a Set-Cookie value: one per budyk
// (`budyk_session_<tag>`), so the tests take it from the login.
std::string cookie_name(const std::string& set_cookie) {
    return set_cookie.substr(0, set_cookie.find('='));
}

} // namespace

int main() {
    // 1. Public routes: the SPA, /api/health with the version and the
    //    hostname, 404 for the rest, and a method that doesn't match.
    {
        World w; w.init();
        HttpResponse r = w.handler(get("/"));
        assert(r.status == 200 && has(r.content_type, "text/html") && has(r.body, "<html"));
        // Its URLs are relative: behind a proxy under a path, "/api/..."
        // went to the proxy's own /api.
        assert(!has(r.body, "fetch(\"/api") && !has(r.body, "`/api") && !has(r.body, "host}/api"));
        assert(w.handler(get("/index.html")).status == 200);
        r = w.handler(get("/api/health"));
        assert(r.status == 200 &&
               r.body == "{\"status\":\"ok\",\"version\":\"9.9.9-test\",\"hostname\":\"db\\\"1\","
                         "\"auth\":false}\n");
        assert(!has(r.body, "data_dir"));
        assert(w.handler(get("/nope")).status == 404);
        assert(w.handler(post("/api/health", "")).status == 404);
    }

    // 2. Auth disabled: login is refused (403), everything else is open.
    {
        World w; w.init();
        assert(w.handler(post("/api/auth/login", "{\"password\":\"x\"}")).status == 403);
        assert(w.handler(get("/api/samples")).status == 200);
        assert(w.handler(get("/api/levels")).status == 200);
        assert(w.handler(get("/api/range")).status == 200);
    }

    // 3. Auth enabled: the login flow, the throttle, the cookie, logout.
    {
        World w;
        w.cfg.auth_enabled = true;
        std::string hash;
        assert(argon2_hash("hunter2", Argon2Params{}, &hash) == 0);
        std::snprintf(w.cfg.password_hash, sizeof(w.cfg.password_hash), "%s", hash.c_str());
        w.init();

        assert(w.handler(get("/api/samples")).status == 401);
        assert(w.handler(get("/api/levels")).status  == 401);
        assert(w.handler(get("/api/alerts")).status  == 401);
        assert(w.handler(get("/api/range")).status   == 401);
        assert(w.handler(get("/api/detail")).status  == 401);

        assert(w.handler(post("/api/auth/login", "{}")).status == 400);
        assert(w.handler(post("/api/auth/login", "{\"password\":\"\"}")).status == 400);
        assert(w.handler(post("/api/auth/login", "{\"password\":\"wrong\"}")).status == 401);
        assert(w.handler(post("/api/auth/login", "{\"password\":\"wrong\"}")).status == 401);
        // Third attempt from this address: throttled before the hash.
        HttpResponse r = w.handler(post("/api/auth/login", "{\"password\":\"hunter2\"}"));
        assert(r.status == 429);
        assert(!header(r, "Retry-After").empty());
        assert(has(r.body, "retry_after"));
        // Another address is not.
        r = w.handler(post("/api/auth/login", "{\"password\":\"hunter2\"}", "10.0.0.2"));
        assert(r.status == 200);
        const std::string set = header(r, "Set-Cookie");
        // One cookie name per budyk (this host's name and the port):
        // two budyks on one host name shared `budyk_session`, and a
        // login to one signed you out of the other.
        const std::string name = cookie_name(set);
        assert(name.compare(0, 14, "budyk_session_") == 0 && name.size() == 22);
        assert(has(set, "HttpOnly") && has(set, "SameSite=Strict"));
        const std::string tok = cookie_value(set, name.c_str());
        assert(!tok.empty());
        const std::string cookie = name + "=" + tok;
        assert(cookie_value(cookie, "budyk_session").empty());   // the old name is not it

        assert(w.handler(get("/api/samples", cookie)).status == 200);
        assert(w.handler(get("/api/levels", cookie)).status  == 200);
        assert(w.handler(get("/api/samples", name + "=forged")).status == 401);

        // The login takes the dashboard's own page only, with a JSON
        // body: a page on any site posted to it without a preflight (a
        // no-cors fetch, text/plain), five a minute, and the admin's
        // own address was throttled out of the login for as long as the
        // page stayed open. Origin against Host; a Content-Type with
        // parameters is fine; the TUI sends none of the three headers
        // but application/json.
        HttpRequest cross = post("/api/auth/login", "{\"password\":\"hunter2\"}", "10.0.0.5");
        cross.headers.push_back({"Origin", "http://evil.example"});
        cross.headers.push_back({"Host", "127.0.0.1:8080"});
        assert(w.handler(cross).status == 403);
        HttpRequest same = post("/api/auth/login", "{\"password\":\"hunter2\"}", "10.0.0.5");
        same.headers.push_back({"Origin", "http://127.0.0.1:8080"});
        same.headers.push_back({"Host", "127.0.0.1:8080"});
        assert(w.handler(same).status == 200);
        assert(w.handler(post("/api/auth/login", "{\"password\":\"hunter2\"}", "10.0.0.6",
                              "text/plain")).status == 415);
        assert(w.handler(post("/api/auth/login", "{\"password\":\"hunter2\"}", "10.0.0.6",
                              nullptr)).status == 415);
        assert(w.handler(post("/api/auth/login", "{\"password\":\"hunter2\"}", "10.0.0.6",
                              "Application/JSON; charset=utf-8")).status == 200);
        // Neither 403 counted as a failure: the address is not throttled.
        assert(w.handler(post("/api/auth/login", "{\"password\":\"hunter2\"}", "10.0.0.5")).status == 200);
        // On loopback, the login must be sent to one of budyk's names
        // with a password on too: a page that rebound its own name to
        // 127.0.0.1 could post guesses and read the answer.
        HttpRequest rebound = post("/api/auth/login", "{\"password\":\"hunter2\"}", "10.0.0.7");
        rebound.headers.push_back({"Host", "evil.example"});
        assert(w.handler(rebound).status == 403);
        HttpRequest api = get("/api/samples", cookie);
        api.headers.push_back({"Host", "evil.example"});
        assert(w.handler(api).status == 200);                    // the rest as before: a session is needed

        // Plain HTTP: no Secure (the browser would drop the cookie).
        assert(!has(set, "Secure"));
        // Behind a TLS proxy: Secure, whatever the case or a proxy chain.
        for (const char* proto : {"https", "HTTPS", "https, http", " https "}) {
            HttpRequest via = post("/api/auth/login", "{\"password\":\"hunter2\"}", "10.0.0.3");
            via.headers.push_back({"X-Forwarded-Proto", proto});
            r = w.handler(via);
            assert(r.status == 200);
            assert(has(header(r, "Set-Cookie"), "; Secure"));
            assert(has(header(r, "Set-Cookie"), "HttpOnly"));
        }
        for (const char* proto : {"http", "http, https", ""}) {
            HttpRequest via = post("/api/auth/login", "{\"password\":\"hunter2\"}", "10.0.0.3");
            via.headers.push_back({"X-Forwarded-Proto", proto});
            r = w.handler(via);
            assert(r.status == 200);
            assert(!has(header(r, "Set-Cookie"), "Secure"));
        }

        // Behind a proxy under a path (X-Forwarded-Prefix): the cookie's
        // Path is that prefix, without its trailing slash, so the token
        // is not sent to every application on the host; none, or one
        // that is not a plain path, is Path=/ (it was Path=/ always).
        assert(has(set, "; Path=/;"));
        struct Prefix { const char* given; const char* path; };
        const Prefix prefixes[] = {
            {"/budyk", "; Path=/budyk;"}, {"/budyk/", "; Path=/budyk;"}, {"/a/b-c_d.e~", "; Path=/a/b-c_d.e~;"},
            {"/", "; Path=/;"}, {"budyk", "; Path=/;"}, {"/bud yk", "; Path=/;"},
            {"/x;Secure", "; Path=/;"}, {"/x\r\nSet-Cookie: a=b", "; Path=/;"}, {"", "; Path=/;"},
        };
        for (const Prefix& p : prefixes) {
            HttpRequest via = post("/api/auth/login", "{\"password\":\"hunter2\"}", "10.0.0.4");
            via.headers.push_back({"X-Forwarded-Prefix", p.given});
            r = w.handler(via);
            assert(r.status == 200);
            assert(has(header(r, "Set-Cookie"), p.path));
            HttpRequest out = post("/api/auth/logout", "");
            out.headers.push_back({"Cookie", header(r, "Set-Cookie").substr(0, header(r, "Set-Cookie").find(';'))});
            out.headers.push_back({"X-Forwarded-Prefix", p.given});
            r = w.handler(out);
            assert(r.status == 200 && has(header(r, "Set-Cookie"), p.path));   // cleared on the same path
        }

        HttpRequest lo = post("/api/auth/logout", "");
        lo.headers.push_back({"Cookie", cookie});
        lo.headers.push_back({"X-Forwarded-Proto", "https"});
        r = w.handler(lo);
        assert(r.status == 200 && has(header(r, "Set-Cookie"), "Max-Age=0"));
        assert(has(header(r, "Set-Cookie"), "; Secure"));
        assert(has(header(r, "Set-Cookie"), (name + "=;").c_str()));
        assert(w.handler(get("/api/samples", cookie)).status == 401);   // revoked
        // Logout without a cookie is harmless.
        assert(w.handler(post("/api/auth/logout", "")).status == 200);
    }

    // 4. /api/samples serves the hot buffer, records the poll and wakes
    //    the loop once per quiet spell, not on every poll.
    {
        World w; w.init();
        Sample s{};
        s.timestamp_nanos = 123456789;
        s.level = Level::L3;
        s.cpu.total_percent = 42.5;
        { std::lock_guard<std::mutex> g(w.hot_mtx); w.hot.push(s); }
        HttpResponse r = w.handler(get("/api/samples"));
        assert(r.status == 200 && has(r.body, "\"ts\":123456789") && has(r.body, "42.5"));
        assert(w.last_poll.load() != 0);
        assert(w.wakes == 1);
        w.handler(get("/api/samples"));
        assert(w.wakes == 1);                         // within the window: no second wake
        w.last_poll.store(1);                         // long ago
        w.handler(get("/api/samples"));
        assert(w.wakes == 2);

        // ?last=N: the newest N (the TUI asks for 1, it drew one and was
        // sent the whole buffer each second); more than there are is all.
        for (const uint64_t ts : {uint64_t{200}, uint64_t{300}}) {
            s.timestamp_nanos = ts;
            std::lock_guard<std::mutex> g(w.hot_mtx);
            w.hot.push(s);
        }
        r = w.handler(get("/api/samples?last=1"));
        assert(r.status == 200 && has(r.body, "\"ts\":300") && !has(r.body, "\"ts\":200") &&
               !has(r.body, "\"ts\":123456789"));
        r = w.handler(get("/api/samples?last=2"));
        assert(has(r.body, "\"ts\":200") && has(r.body, "\"ts\":300") &&
               !has(r.body, "\"ts\":123456789"));
        r = w.handler(get("/api/samples?last=99"));
        assert(has(r.body, "\"ts\":123456789") && has(r.body, "\"ts\":300"));

        // Without `last` (or 0): the newest 300, the catch-up's size,
        // not the whole buffer (170 MB at hot_buffer.capacity 100000);
        // `last` past 300 is honoured up to the buffer.
        World big(400, 86400); big.init();
        for (uint64_t ts = 1000; ts < 1400; ++ts) {
            s.timestamp_nanos = ts;
            std::lock_guard<std::mutex> g(big.hot_mtx);
            big.hot.push(s);
        }
        r = big.handler(get("/api/samples"));
        assert(has(r.body, "\"count\":300,") && has(r.body, "\"ts\":1399") && has(r.body, "\"ts\":1100") &&
               !has(r.body, "\"ts\":1099"));
        r = big.handler(get("/api/samples?last=0"));
        assert(has(r.body, "\"count\":300,"));
        r = big.handler(get("/api/samples?last=350"));
        assert(has(r.body, "\"count\":350,") && has(r.body, "\"ts\":1050"));
        r = big.handler(get("/api/samples?last=1000"));
        assert(has(r.body, "\"count\":400,") && has(r.body, "\"ts\":1000"));
    }

    // 5. /api/levels lists the built-in levels in order with their ids.
    {
        World w; w.init();
        HttpResponse r = w.handler(get("/api/levels"));
        assert(r.status == 200);
        assert(has(r.body, "{\"id\":1,\"name\":\"L1\""));
        assert(has(r.body, "{\"id\":2,\"name\":\"L2\""));
        assert(has(r.body, "{\"id\":3,\"name\":\"L3\""));
        assert(has(r.body, "\"builtin\":true"));
        assert(r.body.find("\"builtin\":false") == std::string::npos);
    }

    // 6. /api/range: what is stored comes back; parameters are clamped
    //    and bad ones fall back; an unknown level is 404; level wins
    //    over tier.
    {
        World w; w.init();
        for (uint64_t ts = 1000; ts <= 1005; ++ts) {
            Sample s{};
            s.timestamp_nanos = ts;
            s.level = Level::L3;
            assert(w.tm.store(s) == 0);
        }
        Sample l1{};
        l1.timestamp_nanos = 2000;
        l1.level = Level::L1;
        assert(w.tm.store(l1) == 0);

        HttpResponse r = w.handler(get("/api/range"));
        assert(r.status == 200 && has(r.body, "\"count\":6"));            // tier 1 = L3 ring
        r = w.handler(get("/api/range?tier=3"));
        assert(r.status == 200 && has(r.body, "\"count\":1") && has(r.body, "\"ts\":2000"));
        r = w.handler(get("/api/range?tier=9"));
        assert(r.status == 200 && has(r.body, "\"count\":6"));            // clamped to 1
        r = w.handler(get("/api/range?since=1003&until=1004"));
        assert(r.status == 200 && has(r.body, "\"count\":2"));
        r = w.handler(get("/api/range?limit=2"));
        assert(r.status == 200 && has(r.body, "\"count\":2") && has(r.body, "\"ts\":1005"));
        r = w.handler(get("/api/range?limit=abc&since=-5"));
        assert(r.status == 200 && has(r.body, "\"count\":6"));            // fallbacks
        r = w.handler(get("/api/range?level=L1&tier=1"));
        assert(r.status == 200 && has(r.body, "\"count\":1") && has(r.body, "\"ts\":2000"));
        r = w.handler(get("/api/range?level=all"));
        assert(r.status == 200 && has(r.body, "\"count\":7"));
        r = w.handler(get("/api/range?level=nope"));
        assert(r.status == 404 && has(r.body, "unknown level"));
    }

    // 6b. /api/detail: the per-entity history, by kind and name (the
    //     name percent-decoded), by level; what cannot be asked is said.
    {
        World w; w.init();
        auto tick = [](uint64_t ts, bool folded) {
            DetailTick t;
            t.timestamp_nanos = ts;
            t.level = Level::L2;
            t.folded = folded;
            budyk_disk_dev_c a{}, b{};
            std::snprintf(a.name, sizeof(a.name), "sda");
            std::snprintf(b.name, sizeof(b.name), "sdb");
            a.read_bytes_per_sec = ts;
            b.read_bytes_per_sec = 7;
            t.disks = {a, b};
            budyk_mount_c m{};
            std::snprintf(m.mount, sizeof(m.mount), "/mnt/my disk");
            m.used_percent = 50;
            t.mounts.push_back(m);
            budyk_process_c pr{};
            pr.pid = 42;
            std::snprintf(pr.name, sizeof(pr.name), "budyk");
            pr.state = 'R';
            t.procs.push_back(pr);
            budyk_pool_c pl{};
            std::snprintf(pl.name, sizeof(pl.name), "my.pool");
            std::snprintf(pl.state, sizeof(pl.state), ts == 1003 ? "DEGRADED" : "ONLINE");
            t.pools.push_back(pl);
            budyk_jail_c jl{};
            jl.jid = 5;
            std::snprintf(jl.name, sizeof(jl.name), "my jail");
            std::snprintf(jl.path, sizeof(jl.path), "/jails/one");
            jl.processes = ts == 1004 ? 9 : 3;
            t.jails.push_back(jl);
            budyk_dataset_c dl{};
            std::snprintf(dl.name, sizeof(dl.name), "tank/my fs@snap");
            dl.write_bytes_per_sec = ts == 1005 ? 1048576 : 0;
            t.datasets.push_back(dl);
            for (uint32_t i = 0; i < 2; ++i) {
                budyk_gpu_c gl{};
                gl.index = i;
                std::snprintf(gl.name, sizeof(gl.name), "Tesla T4");
                gl.found = BUDYK_GPU_UTIL;
                gl.util_percent = ts == 1006 ? 75.0 + i : 1.0;
                t.gpus.push_back(gl);
            }
            budyk_zpool_c zp{};
            std::snprintf(zp.name, sizeof(zp.name), "tank");
            std::snprintf(zp.state, sizeof(zp.state), "ONLINE");
            zp.found = BUDYK_ZPOOL_VDEVS;
            zp.disks = 2;
            t.zpools.push_back(zp);
            for (const char* name : {"tank/mirror-0", "tank/sd a"}) {
                budyk_vdev_c vd{};
                std::snprintf(vd.name, sizeof(vd.name), "%s", name);
                std::snprintf(vd.state, sizeof(vd.state), "ONLINE");
                vd.read_errors = ts;
                t.vdevs.push_back(vd);
            }
            budyk_dataset_space_c sp{};
            std::snprintf(sp.name, sizeof(sp.name), "tank/my fs");
            sp.used = ts;
            t.spaces.push_back(sp);
            return t;
        };
        for (uint64_t ts = 1000; ts < 1010; ++ts) assert(w.ds.store(tick(ts, ts == 1009)) == 0);

        HttpResponse r = w.handler(get("/api/detail"));
        assert(r.status == 200 && has(r.body, "{\"count\":10,\"ticks\":[{\"ts\":1000,\"level\":2,\"cores\":[]"));
        assert(has(r.body, "\"ts\":1009,\"level\":2,\"folded\":true,"));
        assert(has(r.body, "\"mount\":\"/mnt/my disk\"") && has(r.body, "\"state\":\"R\""));
        r = w.handler(get("/api/detail?kind=disks&name=sdb&limit=2"));
        assert(r.status == 200 && has(r.body, "\"count\":2") && has(r.body, "\"ts\":1009"));
        assert(has(r.body, "\"sdb\"") && !has(r.body, "\"sda\"") && has(r.body, "\"filesystems\":[]"));
        r = w.handler(get("/api/detail?kind=filesystems&name=%2Fmnt%2Fmy+disk&since=1005&until=1006"));
        assert(r.status == 200 && has(r.body, "\"count\":2") && has(r.body, "my disk"));
        r = w.handler(get("/api/detail?kind=fs.mounts,proc.top,&name=budyk&level=L2"));   // the rules' names
        assert(r.status == 200 && has(r.body, "\"count\":10") && has(r.body, "\"pid\":42"));
        r = w.handler(get("/api/detail?kind=pools&name=my.pool&since=1003&until=1003"));
        assert(r.status == 200 && has(r.body, "\"count\":1") && !has(r.body, "\"sda\"") &&
               has(r.body, "\"pools\":[{\"name\":\"my.pool\",\"state\":\"DEGRADED\"}]"));
        r = w.handler(get("/api/detail?kind=zfs.pools&limit=1"));                  // the rules' name
        assert(r.status == 200 && has(r.body, "\"state\":\"ONLINE\"") && has(r.body, "\"processes\":[]"));
        r = w.handler(get("/api/detail?kind=jails&name=my+jail&since=1004&until=1004"));
        assert(r.status == 200 && has(r.body, "\"count\":1") && !has(r.body, "my.pool") &&
               has(r.body, "\"jails\":[{\"jid\":5,\"name\":\"my jail\",\"hostname\":\"\","
                           "\"path\":\"/jails/one\",\"vnet\":false,\"processes\":9,"));
        r = w.handler(get("/api/detail?kind=jails.list&name=other"));      // the rules' name
        assert(r.status == 200 && has(r.body, "{\"count\":0,\"ticks\":[]}"));
        r = w.handler(get("/api/detail?kind=datasets&name=tank%2Fmy+fs%40snap&since=1005&until=1005"));
        assert(r.status == 200 && has(r.body, "\"count\":1") && !has(r.body, "my jail") &&
               has(r.body, "\"datasets\":[{\"name\":\"tank/my fs@snap\",\"read_bytes_per_sec\":0,"
                           "\"write_bytes_per_sec\":1048576,"));
        r = w.handler(get("/api/detail?kind=zfs.datasets&limit=1"));        // the rules' name
        assert(r.status == 200 && has(r.body, "\"count\":1") && has(r.body, "\"jails\":[]") &&
               has(r.body, "\"name\":\"tank/my fs@snap\""));
        r = w.handler(get("/api/detail?kind=gpus&name=1&since=1006&until=1006"));   // by its index
        assert(r.status == 200 && has(r.body, "\"count\":1") && !has(r.body, "my fs") &&
               has(r.body, "\"gpus\":[{\"index\":1,\"name\":\"Tesla T4\",\"uuid\":\"\",\"util_percent\":76,"
                           "\"memory_total\":null,"));
        r = w.handler(get("/api/detail?kind=vdevs&name=tank%2Fsd%20a&since=1006&until=1006"));
        assert(r.status == 200 && has(r.body, "\"zpools\":[],\"vdevs\":[{\"name\":\"tank/sd a\",") &&
               has(r.body, "\"read_errors\":1006,") && !has(r.body, "mirror-0"));
        r = w.handler(get("/api/detail?kind=dataset_space&name=tank%2Fmy+fs&since=1006&until=1006"));
        assert(r.status == 200 && has(r.body, "\"vdevs\":[],\"dataset_space\":[{\"name\":\"tank/my fs\",") &&
               has(r.body, "\"used\":1006,"));
        r = w.handler(get("/api/detail?kind=zpool.datasets&limit=1"));      // the rules' name
        assert(r.status == 200 && has(r.body, "\"used\":1009,"));
        r = w.handler(get("/api/detail?kind=zpool.pools&limit=1"));
        assert(r.status == 200 && has(r.body, "\"zpools\":[{\"name\":\"tank\",\"state\":\"ONLINE\",\"size\":null,") &&
               has(r.body, "\"disks\":2,") && has(r.body, "\"vdevs\":[]"));
        r = w.handler(get("/api/detail?kind=gpu.devices&limit=1"));         // the rules' name
        assert(r.status == 200 && has(r.body, "\"index\":0,") && has(r.body, "\"index\":1,"));
        r = w.handler(get("/api/detail?kind=processes&until=1004&limit=1"));
        assert(r.status == 200 && has(r.body, "\"count\":1,\"ticks\":[{\"ts\":1004,"));
        r = w.handler(get("/api/detail?name=nothing"));
        assert(r.status == 200 && has(r.body, "{\"count\":0,\"ticks\":[]}"));
        r = w.handler(get("/api/detail?level=L1"));
        assert(r.status == 200 && has(r.body, "\"count\":0"));
        r = w.handler(get("/api/detail?kind=disks,bogus"));
        assert(r.status == 400 && has(r.body, "unknown kind 'bogus'") &&
               has(r.body, "processes, pools, jails, datasets, gpus, zpools, vdevs, dataset_space)"));
        r = w.handler(get("/api/detail?kind=%22%3C"));                     // escaped in the reply
        assert(r.status == 400 && has(r.body, "unknown kind '\\\"<'"));
        r = w.handler(get("/api/detail?level=L3"));
        assert(r.status == 400 && has(r.body, "kept at L2 and L1"));
        r = w.handler(get("/api/detail?level=nope"));
        assert(r.status == 404 && has(r.body, "unknown level"));
        assert(w.handler(post("/api/detail", "")).status == 404);            // GET only
    }
    {
        World w;
        w.detail_l1_mb = 0;
        w.init();
        HttpResponse r = w.handler(get("/api/detail?level=L1"));
        assert(r.status == 404 && has(r.body, "no detail ring for L1") && has(r.body, "tier3_detail_max_mb"));
        assert(w.handler(get("/api/detail?level=L2")).status == 200);
    }
    {
        World w;
        w.with_detail = false;
        w.init();
        HttpResponse r = w.handler(get("/api/detail"));
        assert(r.status == 404 && has(r.body, "no detail history"));
    }
    // 6c. /api/detail keeps to some 10000 rows: as many ticks as the
    //     newest one's rows let, and wider ones before it thinned.
    {
        World w; w.init();
        auto wide = [](uint64_t ts, uint32_t ncores) {
            DetailTick t;
            t.timestamp_nanos = ts;
            t.level = Level::L2;
            for (uint32_t i = 0; i < ncores; ++i) {
                budyk_core_c c{};
                c.id = i;
                t.cores.push_back(c);
            }
            return t;
        };
        for (uint64_t ts = 1; ts <= 20; ++ts) assert(w.ds.store(wide(ts, 1024)) == 0);
        HttpResponse r = w.handler(get("/api/detail?kind=cores"));
        assert(r.status == 200 && has(r.body, "\"count\":9,") && has(r.body, "\"ts\":20,"));
        r = w.handler(get("/api/detail?kind=cores&name=7"));                // one row a tick
        assert(r.status == 200 && has(r.body, "\"count\":20,"));
        for (uint64_t ts = 21; ts <= 25; ++ts) assert(w.ds.store(wide(ts, 1024)) == 0);
        assert(w.ds.store(wide(26, 1)) == 0);
        r = w.handler(get("/api/detail?kind=cores"));                       // 25601 rows: halved
        assert(r.status == 200 && has(r.body, "\"count\":13,") && has(r.body, "\"ts\":26,") &&
               has(r.body, "\"ts\":24,") && !has(r.body, "\"ts\":25,"));
    }

    // 7. /api/ws: not an upgrade → 400; an upgrade when unauthenticated
    //    → 401; a valid upgrade hands the connection over (hijack set,
    //    nothing written as a normal response).
    {
        World w; w.init();
        assert(w.handler(get("/api/ws")).status == 400);
        HttpRequest up = get("/api/ws");
        up.headers.push_back({"Upgrade", "websocket"});
        up.headers.push_back({"Connection", "Upgrade"});
        up.headers.push_back({"Sec-WebSocket-Version", "13"});
        up.headers.push_back({"Sec-WebSocket-Key", "dGhlIHNhbXBsZSBub25jZQ=="});
        HttpResponse r = w.handler(up);
        assert(static_cast<bool>(r.hijack));
        assert(r.body.empty());

        w.cfg.auth_enabled = true;
        std::snprintf(w.cfg.password_hash, sizeof(w.cfg.password_hash), "%s", "$argon2id$v=19$dummy");
        r = w.handler(up);
        assert(r.status == 401 && !r.hijack);
    }

    // 7c. The hijack sends the handshake, then hands the fd to the hub
    //     with the catch-up frame: the newest kCatchupSamples (300) of the
    //     hot buffer, not the whole of it (152 MB at a capacity of
    //     100000, sent blocking on the HTTP thread), oldest first, sent as
    //     the socket takes it (service() finishes it); the wake is asked.
    {
        World w(400, 86400); w.init();
        for (uint64_t ts = 1; ts <= 400; ++ts) {
            Sample s{};
            s.timestamp_nanos = ts * 1000000000ULL;
            s.level = Level::L3;
            s.groups = kGroupsAll;
            std::lock_guard<std::mutex> g(w.hot_mtx);
            w.hot.push(s);
        }
        HttpRequest up = get("/api/ws");
        up.headers.push_back({"Upgrade", "websocket"});
        up.headers.push_back({"Connection", "Upgrade"});
        up.headers.push_back({"Sec-WebSocket-Version", "13"});
        up.headers.push_back({"Sec-WebSocket-Key", "dGhlIHNhbXBsZSBub25jZQ=="});
        HttpResponse r = w.handler(up);
        assert(static_cast<bool>(r.hijack));
        int sv[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        r.hijack(sv[0]);
        assert(w.ws.size() == 1 && w.wakes == 1);
        std::string got;
        char buf[65536];
        for (int i = 0; i < 2000; ++i) {
            const ssize_t n = ::recv(sv[1], buf, sizeof(buf), MSG_DONTWAIT);
            if (n > 0) { got.append(buf, static_cast<size_t>(n)); continue; }
            if (got.find("\"ts\":400000000000") != std::string::npos &&
                got.find("]}") != std::string::npos) break;
            w.ws.service();
            ::usleep(1000);
        }
        assert(got.compare(0, 12, "HTTP/1.1 101") == 0);           // the handshake first
        size_t count = 0;
        for (size_t at = 0; (at = got.find("\"ts\":", at)) != std::string::npos; ++at) ++count;
        assert(count == 300);
        assert(got.find("\"ts\":101000000000") != std::string::npos);   // the newest 300: 101..400
        assert(got.find("\"ts\":100000000000") == std::string::npos);
        assert(got.find("\"ts\":400000000000") != std::string::npos);
        w.ws.close_all();
        ::close(sv[1]);
    }

    // 7b. /api/ws from another site's page (CSWSH): a browser always sends
    //     Origin on a WebSocket, and one that is not the Host the request
    //     went to (or a proxy's X-Forwarded-Host) is refused with 403.
    //     Past WebSocketHub::kMaxClients, 503. Both used to get the stream.
    {
        World w; w.init();
        auto upgrade = [](const char* origin, const char* host) {
            HttpRequest up = get("/api/ws");
            up.headers.push_back({"Upgrade", "websocket"});
            up.headers.push_back({"Connection", "Upgrade"});
            up.headers.push_back({"Sec-WebSocket-Version", "13"});
            up.headers.push_back({"Sec-WebSocket-Key", "dGhlIHNhbXBsZSBub25jZQ=="});
            if (host != nullptr)   up.headers.push_back({"Host", host});
            if (origin != nullptr) up.headers.push_back({"Origin", origin});
            return up;
        };
        HttpResponse r = w.handler(upgrade("http://evil.example", "127.0.0.1:8080"));
        assert(r.status == 403 && !r.hijack);
        assert(w.handler(upgrade("null", "127.0.0.1:8080")).status == 403);
        assert(w.handler(upgrade("http://127.0.0.1:8081", "127.0.0.1:8080")).status == 403);
        assert(static_cast<bool>(w.handler(upgrade("http://127.0.0.1:8080", "127.0.0.1:8080")).hijack));
        assert(static_cast<bool>(w.handler(upgrade("http://LocalHost:8080", "localhost:8080")).hijack));
        assert(static_cast<bool>(w.handler(upgrade(nullptr, "127.0.0.1:8080")).hijack));   // not a browser
        HttpRequest proxied = upgrade("https://budyk.example.com", "127.0.0.1:8080");
        proxied.headers.push_back({"X-Forwarded-Host", "budyk.example.com"});
        // The proxy's public name, as in Host, must be in web.allowed_hosts.
        assert(w.handler(proxied).status == 403 && !w.handler(proxied).hijack);
        World named; named.cfg.web_allowed_hosts = {"budyk.example.com"};
        named.init();
        assert(static_cast<bool>(named.handler(proxied).hijack));
        named.ws.close_all();

        std::vector<int> peers;
        for (size_t i = 0; i < WebSocketHub::kMaxClients; ++i) {
            int sp[2];
            assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
            w.ws.add(sp[0]);
            peers.push_back(sp[1]);
        }
        r = w.handler(upgrade(nullptr, "127.0.0.1:8080"));
        assert(r.status == 503 && !r.hijack);
        w.ws.close_all();
        for (const int p : peers) ::close(p);
    }

    // 3b. Behind a proxy in web.trusted_proxies the throttle counts the
    //     client of X-Forwarded-For (its last entry): every client was the
    //     proxy's 127.0.0.1, and two wrong logins here (five by default)
    //     kept everyone out. A peer not listed is counted as itself,
    //     whatever X-Forwarded-For it sends.
    {
        World w;
        w.cfg.auth_enabled = true;
        w.cfg.web_trusted_proxies = {"127.0.0.1"};
        std::string hash;
        assert(argon2_hash("hunter2", Argon2Params{}, &hash) == 0);
        std::snprintf(w.cfg.password_hash, sizeof(w.cfg.password_hash), "%s", hash.c_str());
        w.init();
        auto via = [](const char* body, const char* peer, const char* xff) {
            HttpRequest r = post("/api/auth/login", body, peer);
            if (xff != nullptr) r.headers.push_back({"X-Forwarded-For", xff});
            return r;
        };
        const char* bad  = "{\"password\":\"wrong\"}";
        const char* good = "{\"password\":\"hunter2\"}";
        assert(w.handler(via(bad, "127.0.0.1", "6.6.6.6")).status == 401);
        assert(w.handler(via(bad, "127.0.0.1", "9.9.9.9, 10.9.9.9, 6.6.6.6")).status == 401);
        assert(w.handler(via(good, "127.0.0.1", "6.6.6.6")).status == 429);      // that client
        assert(w.handler(via(good, "127.0.0.1", "1.2.3.4")).status == 200);      // not another
        assert(w.handler(via(good, "127.0.0.1", nullptr)).status == 200);        // the proxy's own
        assert(w.handler(via(good, "127.0.0.1", "not-an-address")).status == 200);
        assert(w.handler(via(bad, "10.0.0.9", "1.1.1.1")).status == 401);       // not a proxy:
        assert(w.handler(via(bad, "10.0.0.9", "2.2.2.2")).status == 401);       // counted as itself
        assert(w.handler(via(good, "10.0.0.9", "3.3.3.3")).status == 429);
    }

    // 7c. DNS rebinding: on loopback without a password, a page whose own
    //     name now points at 127.0.0.1 reads the API (and the WebSocket,
    //     Origin and Host agreeing) as its own origin. Its name is in
    //     Host: only an address, localhost, this host's name or
    //     web.allowed_hosts are let in. X-Forwarded-Host, which the page
    //     sets itself, does not let a name in; behind a proxy that
    //     rewrote Host to 127.0.0.1 (nginx's and Apache's defaults) each
    //     of its entries is held to the same names (every name got in
    //     there). With a password on any name is, and on a network
    //     address too unless web.allowed_hosts lists some.
    {
        World w;
        w.cfg.web_allowed_hosts = {"budyk.example.com"};
        w.init();
        auto at = [](const char* path, const char* host) {
            HttpRequest r = get(path);
            if (host != nullptr) r.headers.push_back({"Host", host});
            return r;
        };
        for (const char* host : {"127.0.0.1:8080", "127.0.0.1", "[::1]:8080", "localhost:8080",
                                 "LOCALHOST", "localhost.", "dash.localhost:8080",
                                 "db\"1", "budyk.example.com", "Budyk.Example.Com:443"}) {
            assert(w.handler(at("/api/samples", host)).status == 200);
        }
        assert(w.handler(at("/api/samples", nullptr)).status == 200);       // not a browser
        for (const char* host : {"evil.example:8080", "evil.example", "localhost.evil.example",
                                 "127.0.0.1.evil.example", "[::1", "budyk.example.com.evil",
                                 ":8080"}) {
            HttpResponse r = w.handler(at("/api/samples", host));
            assert(r.status == 403 && has(r.body, "web.allowed_hosts"));
        }
        HttpRequest forged = at("/api/samples", "evil.example:8080");
        forged.headers.push_back({"X-Forwarded-Host", "127.0.0.1:8080"});
        assert(w.handler(forged).status == 403);
        auto proxied = [&at](const char* fwd) {
            HttpRequest r = at("/api/samples", "127.0.0.1:8080");   // Host as the proxy rewrote it
            r.headers.push_back({"X-Forwarded-Host", fwd});
            return r;
        };
        assert(w.handler(proxied("evil.example")).status == 403);
        assert(w.handler(proxied("budyk.example.com, evil.example")).status == 403);
        assert(w.handler(proxied("budyk.example.com")).status == 200);
        assert(w.handler(proxied("localhost:8080, budyk.example.com ")).status == 200);
        HttpRequest ws = at("/api/ws", "evil.example:8080");
        ws.headers.push_back({"Upgrade", "websocket"});
        ws.headers.push_back({"Connection", "Upgrade"});
        ws.headers.push_back({"Sec-WebSocket-Version", "13"});
        ws.headers.push_back({"Sec-WebSocket-Key", "dGhlIHNhbXBsZSBub25jZQ=="});
        ws.headers.push_back({"Origin", "http://evil.example:8080"});      // same origin
        HttpResponse r = w.handler(ws);
        assert(r.status == 403 && !r.hijack);
        assert(w.handler(at("/", "evil.example:8080")).status == 403);

        World open; std::snprintf(open.cfg.listen_addr, sizeof(open.cfg.listen_addr), "0.0.0.0");
        open.init();
        assert(open.handler(at("/api/samples", "evil.example:8080")).status == 200);
        // A network address with web.allowed_hosts: the names are checked
        // there too (the list did nothing off loopback).
        World lan; std::snprintf(lan.cfg.listen_addr, sizeof(lan.cfg.listen_addr), "0.0.0.0");
        lan.cfg.web_allowed_hosts = {"budyk.lan"};
        lan.init();
        assert(lan.handler(at("/api/samples", "evil.example:8080")).status == 403);
        assert(lan.handler(at("/api/samples", "budyk.lan:8080")).status == 200);
        assert(lan.handler(at("/api/samples", "192.168.1.5:8080")).status == 200);
        World authed; authed.cfg.auth_enabled = true;
        authed.init();
        assert(authed.handler(at("/api/samples", "evil.example:8080")).status == 401);
    }

    // 8. /api/levels: each level's metric set and whether it collects
    //    (L1 and L2 do not in on-demand mode).
    {
        SchedulerConfig sc;
        sc.mode = CollectionMode::OnDemand;
        sc.l1_metrics = metric_set_minimal();
        CustomLevel lv;
        lv.id = kFirstCustomLevel; lv.name = "burst"; lv.interval_ms = 300; lv.priority = 40;
        lv.metrics = MetricSet{kGroupsMinimal | kGroupDisk, kDetailDisks};
        sc.custom_levels.push_back(lv);
        World w(sc);
        w.init();
        const HttpResponse r = w.handler(get("/api/levels"));
        assert(r.status == 200);
        assert(has(r.body, "{\"id\":1,\"name\":\"L1\",\"interval_ms\":300000,\"priority\":0,"
                           "\"builtin\":true,\"collects\":false,"
                           "\"metrics\":[\"cpu\",\"mem\",\"swap\",\"load\",\"uptime\"]}"));
        assert(has(r.body, "\"name\":\"L2\",\"interval_ms\":30000,\"priority\":20,"
                           "\"builtin\":true,\"collects\":false,\"metrics\":[\"cpu\","));
        assert(has(r.body, "\"name\":\"L3\",\"interval_ms\":1000,\"priority\":30,"
                           "\"builtin\":true,\"collects\":true,\"metrics\":[\"cpu\","));
        assert(has(r.body, "\"tcp\",\"udp\",\"fs\",\"clock\",\"icmp\",\"cgroup\",\"zfs\","
                           "\"jails\",\"gpu\",\"zpool\",\"cpu.cores\",\"disk.devices\",\"net.interfaces\","
                           "\"fs.mounts\",\"proc.top\",\"zfs.pools\",\"jails.list\","
                           "\"zfs.datasets\",\"gpu.devices\",\"zpool.pools\",\"zpool.vdevs\","
                           "\"zpool.datasets\"]}"));
        assert(has(r.body, "{\"id\":4,\"name\":\"burst\",\"interval_ms\":300,\"priority\":40,"
                           "\"builtin\":false,\"collects\":true,"
                           "\"metrics\":[\"cpu\",\"mem\",\"swap\",\"load\",\"disk\",\"uptime\","
                           "\"disk.devices\"]}]\n"));
    }

    // 9. /api/alerts: what the serve loop keeps, oldest first; none yet
    //    is an empty list.
    {
        World w;
        w.init();
        HttpResponse r = w.handler(get("/api/alerts"));
        assert(r.status == 200 && r.body == "{\"count\":0,\"alerts\":[]}\n");
        w.alerts.push_back(AlertEvent{1, "warning", "a", "first"});
        w.alerts.push_back(AlertEvent{2, "critical", "b", "second"});
        r = w.handler(get("/api/alerts"));
        assert(r.status == 200 && r.content_type == "application/json");
        assert(has(r.body, "{\"count\":2,\"alerts\":[{\"ts\":1,\"severity\":\"warning\","
                           "\"rule\":\"a\",\"message\":\"first\"},{\"ts\":2,"));
    }

    // 10. Sliding expiration (spec §3.2): a request with the session cookie
    //     keeps the session going, so one in use does not end at the TTL.
    //     A session ended TTL after the login however much it was used:
    //     the dashboard, or the TUI polling each second, got the login
    //     screen in the middle of the day.
    {
        World w(16, /*session_ttl_s*/ 2);
        w.cfg.auth_enabled = true;
        std::snprintf(w.cfg.password_hash, sizeof(w.cfg.password_hash), "%s", "$argon2id$v=19$dummy");
        w.init();
        const std::string name   = session_cookie_name("db\"1", w.cfg.listen_port);
        const std::string cookie = name + "=" + w.sessions.create();
        assert(w.handler(get("/api/samples", cookie)).status == 200);
        std::this_thread::sleep_for(std::chrono::milliseconds(600));   // past an eighth of the TTL
        assert(w.handler(get("/api/samples", cookie)).status == 200);  // slid: ends at 2.6 s now
        std::this_thread::sleep_for(std::chrono::milliseconds(1600));  // 2.2 s: past the login's TTL
        assert(w.handler(get("/api/samples", cookie)).status == 200);
        assert(w.handler(get("/api/samples", name + "=nope")).status == 401);
    }

    // 11. The WebSocket handshake goes out within the server's bounds
    //     (io_timeout_ms plus the size at min_send_rate), as a response
    //     does; the catch-up frame goes through the hub, so the hijack is
    //     back within those bounds whatever the client reads (a client
    //     that read a byte at a time held the HTTP thread for the whole
    //     frame). A client that does not read joins the hub with the frame
    //     owed, and is dropped once it is kMaxBacklog behind, its socket
    //     closed; one that reads gets the handshake and the newest 300
    //     samples from the hijack itself, before any service() (left to
    //     the ticks, the catch-up came two ticks after the connect).
    {
        World w(2000, 86400);
        w.io_timeout_ms = 500;
        w.min_send_rate = 4 * 1024 * 1024;
        w.init();
        Sample s{};
        for (int i = 0; i < 2000; ++i) {          // the whole buffer was over 1 MB
            s.timestamp_nanos = 1000 + static_cast<uint64_t>(i);
            w.hot.push(s);
        }
        auto upgrade = [] {
            HttpRequest up = get("/api/ws");
            up.headers.push_back({"Upgrade", "websocket"});
            up.headers.push_back({"Connection", "Upgrade"});
            up.headers.push_back({"Sec-WebSocket-Version", "13"});
            up.headers.push_back({"Sec-WebSocket-Key", "dGhlIHNhbXBsZSBub25jZQ=="});
            return up;
        };
        HttpResponse r = w.handler(upgrade());
        assert(static_cast<bool>(r.hijack));
        int sp[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
        const auto t0 = std::chrono::steady_clock::now();
        r.hijack(sp[0]);                           // the peer reads nothing
        const auto took = std::chrono::steady_clock::now() - t0;
        assert(took < std::chrono::seconds(1));
        assert(w.ws.size() == 1 && w.wakes == 1);  // in the hub, the frame owed
        assert(::fcntl(sp[0], F_GETFD) != -1);     // the hub owns the socket
        // Its send buffer holds a tick's frames (size_send_buffer()): the
        // hub writes once a tick, and FreeBSD's 32 KiB took a fraction of
        // a tick's 256 KiB alerts frame.
        int sndbuf = 0;
        socklen_t sndbuf_len = sizeof(sndbuf);
        assert(::getsockopt(sp[0], SOL_SOCKET, SO_SNDBUF, &sndbuf, &sndbuf_len) == 0);
        assert(sndbuf >= 256 * 1024);
        char head[64];
        const ssize_t n = ::read(sp[1], head, sizeof(head));
        assert(n >= 12 && std::memcmp(head, "HTTP/1.1 101", 12) == 0);
        // Behind by more than kMaxBacklog: dropped at a next frame, the
        // socket closed. The socket takes what its buffer holds first, so
        // after a frame or two of kMaxBacklog, never at the first.
        int frames = 0;
        while (w.ws.size() == 1 && frames < 8) {
            w.ws.broadcast(std::string(WebSocketHub::kMaxBacklog, 'x'));
            ++frames;
        }
        assert(w.ws.size() == 0 && frames >= 2);
        assert(::fcntl(sp[0], F_GETFD) == -1 && errno == EBADF);
        ::close(sp[1]);

        r = w.handler(upgrade());
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
        // A peer that starts reading 100 ms after the connect gets the
        // frame from the hijack itself, no service(): the hijack waits
        // for the socket (within 500 ms plus the frame at 4 MiB/s) for
        // what its buffer did not take at once (flush_owed(), test_ws),
        // or the rest would wait for the ticks.
        const int small = 8192;
        ::setsockopt(sp[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof(small));
        ::setsockopt(sp[1], SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));
        std::atomic<size_t> got{0};
        std::thread reader([&] {
            ::usleep(100000);
            char b[4096];
            ssize_t k;
            while ((k = ::read(sp[1], b, sizeof(b))) > 0) got += static_cast<size_t>(k);
        });
        r.hijack(sp[0]);                           // the peer reads it all, late
        assert(w.ws.size() == 1 && w.wakes == 2);
        for (int i = 0; i < 2000 && got.load() < 300000; ++i) {   // sent already: no service()
            ::usleep(1000);
        }
        w.ws.close_all();                          // the reader sees the end
        reader.join();
        ::close(sp[1]);
        // The handshake and 300 samples (some 1.6 KB each), not 2000.
        assert(got.load() > 300000 && got.load() < 1000000);
    }

    // N. /metrics: the Prometheus text of each group's newest reading.
    //    Open where the API is; with a password on, a token
    //    (web.metrics.token_file) or a session; with a token, the token
    //    even where the API is open. A scrape is no client.
    {
        const std::string tok = "0123456789abcdef0123456789abcdef";
        const auto bearer = [](const char* target, const std::string& t) {
            HttpRequest r = get(target);
            r.headers.push_back({"Authorization", "Bearer " + t});
            return r;
        };
        {
            World w;
            w.with_metrics = false;
            w.init();
            assert(w.handler(get("/metrics")).status == 404);
        }
        {
            World w;
            w.init();
            HttpResponse r = w.handler(get("/metrics"));
            assert(r.status == 200);
            assert(r.content_type == "text/plain; version=0.0.4; charset=utf-8");
            assert(has(r.body, "budyk_build_info{version=\"9.9.9-test\"} 1"));
            assert(!has(r.body, "budyk_cpu_usage_percent"));
            Sample s{};
            s.timestamp_nanos = now_realtime_ns();
            s.level = Level::L3;
            s.groups = kGroupCpu;
            s.cpu.total_percent = 42.5;
            {
                std::lock_guard<std::mutex> g(w.hot_mtx);
                w.metrics.update(s, nullptr);
            }
            r = w.handler(get("/metrics"));
            assert(r.status == 200 && has(r.body, "\nbudyk_cpu_usage_percent 42.5\n"));
            assert(has(r.body, "\nbudyk_collection_level 3\n"));
            assert(header(r, "Vary") == "Accept" && !has(r.body, "# EOF"));
            // OpenMetrics to a scraper that asks for it, the same readings.
            HttpRequest om = get("/metrics");
            om.headers.push_back({"Accept", "application/openmetrics-text;version=1.0.0;q=0.5,"
                                            "text/plain;version=0.0.4;q=0.2,*/*;q=0.1"});
            r = w.handler(om);
            assert(r.status == 200);
            assert(r.content_type == "application/openmetrics-text; version=1.0.0; charset=utf-8");
            assert(has(r.body, "# TYPE budyk_build info\n"));
            assert(has(r.body, "budyk_build_info{version=\"9.9.9-test\"} 1\n"));
            assert(has(r.body, "\nbudyk_cpu_usage_percent 42.5\n"));
            assert(r.body.size() > 6 && r.body.compare(r.body.size() - 6, 6, "# EOF\n") == 0);
            // Not a client: no poll noted, no wake.
            assert(w.last_poll.load() == 0 && w.wakes == 0);
            // Any token is let in where nothing asks for one.
            assert(w.handler(bearer("/metrics", "whatever")).status == 200);
            HttpRequest p = get("/metrics");
            p.method = "POST";
            assert(w.handler(p).status == 404);
        }
        {
            // A password, no token: a scraper is refused, and told why;
            // a logged-in browser is let in.
            World w;
            w.cfg.auth_enabled = true;
            std::string hash;
            assert(argon2_hash("hunter2", Argon2Params{}, &hash) == 0);
            std::snprintf(w.cfg.password_hash, sizeof(w.cfg.password_hash), "%s", hash.c_str());
            w.init();
            HttpResponse r = w.handler(get("/metrics"));
            assert(r.status == 401 && has(r.body, "web.metrics.token_file"));
            assert(header(r, "WWW-Authenticate") == "Bearer realm=\"budyk\"");
            assert(w.handler(bearer("/metrics", tok)).status == 401);
            r = w.handler(post("/api/auth/login", "{\"password\":\"hunter2\"}"));
            assert(r.status == 200);
            const std::string set = header(r, "Set-Cookie");
            const std::string cookie = set.substr(0, set.find(';'));
            assert(w.handler(get("/metrics", cookie)).status == 200);
        }
        {
            // A password and a token: the token, or a session.
            World w;
            w.cfg.auth_enabled = true;
            std::string hash;
            assert(argon2_hash("hunter2", Argon2Params{}, &hash) == 0);
            std::snprintf(w.cfg.password_hash, sizeof(w.cfg.password_hash), "%s", hash.c_str());
            w.metrics_token = tok;
            w.init();
            HttpResponse r = w.handler(get("/metrics"));
            assert(r.status == 401 && has(r.body, "Authorization: Bearer"));
            assert(w.handler(bearer("/metrics", tok + "x")).status == 401);
            assert(w.handler(bearer("/metrics", "1123456789abcdef0123456789abcdef")).status == 401);
            assert(w.handler(bearer("/metrics", tok)).status == 200);
            // The token opens /metrics only.
            assert(w.handler(bearer("/api/samples", tok)).status == 401);
            r = w.handler(post("/api/auth/login", "{\"password\":\"hunter2\"}"));
            const std::string set = header(r, "Set-Cookie");
            assert(w.handler(get("/metrics", set.substr(0, set.find(';')))).status == 200);
        }
        {
            // No password, a token: the token, though the API is open.
            World w;
            w.metrics_token = tok;
            w.init();
            assert(w.handler(get("/metrics")).status == 401);
            assert(w.handler(bearer("/metrics", "wrong-token-wrong-token")).status == 401);
            assert(w.handler(bearer("/metrics", tok)).status == 200);
            assert(w.handler(get("/api/samples")).status == 200);
        }
    }

    // 12. /api/suggest: the dashboard's rule suggestions. Not there
    //     without a RuleSuggester (no program to run); behind the login;
    //     POST starts a run from the page's own origin only (202, 409
    //     while one runs, 400 for a window that does not read), GET says
    //     where it is and gives the child's JSON as it is.
    {
        {
            World w; w.init();
            HttpResponse r = w.handler(get("/api/suggest"));
            assert(r.status == 404 && has(r.body, "no rule suggestions here"));
            assert(w.handler(post("/api/suggest?window=7d", "")).status == 404);
        }
        char tmpl[] = "/tmp/budyk_router_sugg_XXXXXX";
        assert(::mkdtemp(tmpl) != nullptr);
        const std::string exe = std::string(tmpl) + "/budyk";
        {
            FILE* f = std::fopen(exe.c_str(), "we");
            assert(f != nullptr);
            std::fprintf(f, "#!/bin/sh\nsleep 0.3\n"
                            "printf '{\"window\":\"%%s\",\"samples\":2,\"header\":\"\","
                            "\"items\":[]}\\n' \"$5\"\n");
            assert(std::fclose(f) == 0);
            assert(::chmod(exe.c_str(), 0700) == 0);
        }
        RuleSuggester sugg(exe, "/etc/budyk/budyk.yaml");
        {
            World w;
            w.suggester = &sugg;
            w.init();
            HttpResponse r = w.handler(get("/api/suggest"));
            assert(r.status == 200 && r.body == "{\"state\":\"none\"}\n");
            assert(r.content_type == "application/json");
            HttpRequest cross = post("/api/suggest?window=7d", "");
            cross.headers.push_back({"Host", "127.0.0.1:8080"});
            cross.headers.push_back({"Origin", "http://evil.example"});
            assert(w.handler(cross).status == 403);
            assert(sugg.status().state == RuleSuggester::State::kNone);
            r = w.handler(post("/api/suggest?window=7w", ""));
            assert(r.status == 400 && has(r.body, "window"));
            HttpRequest own = post("/api/suggest?window=1h", "");
            own.headers.push_back({"Host", "127.0.0.1:8080"});
            own.headers.push_back({"Origin", "http://127.0.0.1:8080"});
            r = w.handler(own);
            assert(r.status == 202 && has(r.body, "\"state\":\"running\",\"window\":\"1h\""));
            assert(w.handler(post("/api/suggest", "")).status == 409);   // 7d asked: busy
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            for (;;) {
                r = w.handler(get("/api/suggest"));
                assert(r.status == 200);
                if (!has(r.body, "\"running\"")) break;
                assert(std::chrono::steady_clock::now() < end);
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            assert(has(r.body, "{\"state\":\"done\",\"window\":\"1h\""));
            assert(has(r.body, ",\"result\":{\"window\":\"1h\",\"samples\":2,\"header\":\"\","
                               "\"items\":[]}}\n"));
            // Without ?window=: 7d.
            assert(w.handler(post("/api/suggest", "")).status == 202);
            assert(sugg.status().window == "7d");
            assert(w.handler(get("/api/suggest?window=1h")).status == 200);   // GET starts nothing
            assert(sugg.status().window == "7d");
        }
        {
            World w;
            w.suggester = &sugg;
            w.cfg.auth_enabled = true;
            std::string hash;
            assert(argon2_hash("hunter2", Argon2Params{}, &hash) == 0);
            std::snprintf(w.cfg.password_hash, sizeof(w.cfg.password_hash), "%s", hash.c_str());
            w.init();
            assert(w.handler(get("/api/suggest")).status == 401);
            assert(w.handler(post("/api/suggest?window=1h", "")).status == 401);
            HttpResponse r = w.handler(post("/api/auth/login", "{\"password\":\"hunter2\"}"));
            assert(r.status == 200);
            const std::string set = header(r, "Set-Cookie");
            const std::string cookie = set.substr(0, set.find(';'));
            assert(w.handler(get("/api/suggest", cookie)).status == 200);
        }
        sugg.stop();
        ::unlink(exe.c_str());
        assert(::rmdir(tmpl) == 0);
    }

    std::printf("test_router: PASS\n");
    return 0;
}
