// SPDX-License-Identifier: BSD-3-Clause
#include "daemon/router.h"

#include "core/clock.h"
#include "core/metric_set.h"
#include "storage/detail_store.h"
#include "web/auth.h"
#include "web/http_util.h"
#include "web/json.h"
#include "web/spa.h"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

namespace budyk {

namespace {

// The newest samples of the hot buffer a WebSocket client gets on
// connect. The dashboard draws the last one and the file-watch sparkline
// from the ones before it; the whole buffer was sent (152 MB at a
// capacity of 100000, three copies of it, ten minutes of the HTTP
// thread), and the hub drops a client more than kMaxBacklog (1 MiB)
// behind, which the frame must leave room under.
constexpr size_t kCatchupSamples = 300;

// The media type of a request's body, without parameters, in lower
// case: "application/json; charset=utf-8" is "application/json".
std::string media_type(const HttpRequest& req) {
    std::string ct = req.header("Content-Type");
    const size_t semi = ct.find(';');
    if (semi != std::string::npos) ct.resize(semi);
    while (!ct.empty() && (ct.back() == ' ' || ct.back() == '\t')) ct.pop_back();
    for (char& c : ct) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return ct;
}

// The first entry of a header a chain of proxies may have appended to,
// without the blanks around it.
std::string first_entry(std::string v) {
    const size_t comma = v.find(',');
    if (comma != std::string::npos) v.resize(comma);
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
    size_t b = 0;
    while (b < v.size() && (v[b] == ' ' || v[b] == '\t')) ++b;
    return v.substr(b);
}

// True when the browser reached us over HTTPS through a reverse proxy:
// the proxy says so in X-Forwarded-Proto (the first entry, when proxies
// are chained). budyk itself speaks plain HTTP, and the start-up warning
// for a non-loopback listen address recommends exactly such a proxy.
// A client that sends the header itself only makes its own cookie
// stricter.
bool via_https(const HttpRequest& req) {
    return ascii_ieq(first_entry(req.header("X-Forwarded-Proto")), "https");
}

// Whether a WebSocket upgrade comes from the dashboard's own page. A
// browser always sends Origin on one, and a page on another site can open
// a WebSocket to 127.0.0.1 as easily as the dashboard can: without this
// it read the live stream (host name, processes, mounts, alerts) and held
// the daemon at L3. The Origin's host[:port] must be the Host the request
// was sent to, or the X-Forwarded-Host of a proxy that rewrote Host. No
// Origin: not a browser (a script, a test), let in as before.
bool same_origin(const HttpRequest& req) {
    const std::string origin = req.header("Origin");
    if (origin.empty()) return true;
    const size_t sep = origin.find("://");
    if (sep == std::string::npos) return false;          // "null", or not a URL
    std::string authority = origin.substr(sep + 3);
    const size_t slash = authority.find('/');
    if (slash != std::string::npos) authority.resize(slash);
    if (authority.empty()) return false;
    for (const char* h : { "Host", "X-Forwarded-Host" }) {
        const std::string v = first_entry(req.header(h));
        if (!v.empty() && ascii_ieq(v, authority.c_str())) return true;
    }
    return false;
}

// The name in a Host header: without the port, the brackets of an IPv6
// address or a trailing dot.
std::string host_name(std::string h) {
    if (!h.empty() && h[0] == '[') {
        const size_t close = h.find(']');
        return close == std::string::npos ? std::string() : h.substr(1, close - 1);
    }
    const size_t colon = h.find(':');
    if (colon != std::string::npos) h.resize(colon);
    if (!h.empty() && h.back() == '.') h.pop_back();
    return h;
}

// Whether `raw` (a Host header, or one entry of X-Forwarded-Host) names
// budyk: an IP address, localhost and *.localhost (which browsers keep
// to loopback), this host's name, or a name in web.allowed_hosts.
bool own_name(std::string raw, const Config& cfg, const std::string& hostname) {
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t')) raw.erase(0, 1);
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t')) raw.pop_back();
    const std::string h = host_name(raw);
    if (h.empty()) return false;
    unsigned char addr[16];
    if (::inet_pton(AF_INET, h.c_str(), addr) == 1 || ::inet_pton(AF_INET6, h.c_str(), addr) == 1) {
        return true;
    }
    if (ascii_ieq(h, "localhost")) return true;
    if (h.size() > 10 && ascii_ieq(h.substr(h.size() - 10), ".localhost")) return true;
    if (!hostname.empty() && ascii_ieq(h, hostname.c_str())) return true;
    for (const std::string& allowed : cfg.web_allowed_hosts) {
        if (ascii_ieq(h, allowed.c_str())) return true;
    }
    return false;
}

// Whether a request was sent to one of budyk's own names (own_name()).
// Listening on loopback without a password, budyk is open to the local
// user only; but a page on another site can point a name of its own at
// 127.0.0.1 once it has loaded (DNS rebinding), and the browser then
// takes budyk for that site: the page reads the API and the WebSocket as
// its own origin, so the Origin check passes too. Such a request carries
// that name in Host. No Host (not a browser) is let in. With a password
// on, any name but for the login (`login`): a page under another name
// has no session, but it could post guesses at the password and read the
// answer (401 or 200), five a minute.
//
// Behind a reverse proxy that rewrites Host to 127.0.0.1 (nginx's and
// Apache's defaults), Host passed for every request: the browser's name
// is in X-Forwarded-Host, which Apache adds and nginx can be told to
// set. Each of its entries must be budyk's too, where it was not read
// (the page can set it, but only to fail its own request). A proxy that
// rewrites Host and passes no name leaves budyk unable to tell: the
// README says to pass one.
//
// On a network address any name is let in (budyk is open to the network
// anyway), unless web.allowed_hosts lists some: then the names are
// checked there as on loopback. A page on a LAN host's browser could
// rebind to the LAN address, and the list did nothing there.
bool own_host(const HttpRequest& req, const Config& cfg, const std::string& hostname,
              bool login) {
    if (std::strncmp(cfg.listen_addr, "127.", 4) != 0 && cfg.web_allowed_hosts.empty()) return true;
    if (cfg.auth_enabled && !login) return true;
    const std::string raw = req.header("Host");
    if (raw.empty()) return true;
    if (!own_name(raw, cfg, hostname)) return false;
    const std::string fwd = req.header("X-Forwarded-Host");
    for (size_t at = 0; at <= fwd.size(); ) {
        size_t comma = fwd.find(',', at);
        if (comma == std::string::npos) comma = fwd.size();
        const std::string entry = fwd.substr(at, comma - at);
        if (entry.find_first_not_of(" \t") != std::string::npos && !own_name(entry, cfg, hostname)) {
            return false;
        }
        at = comma + 1;
    }
    return true;
}

// The client's address for the login throttle and its log line: the TCP
// peer, or, when the peer is one of web.trusted_proxies, the last entry of
// its X-Forwarded-For (the address that proxy took the connection from;
// an entry before it is whatever the client sent). Behind the recommended
// proxy every client was its 127.0.0.1: five wrong logins a minute from
// anyone kept everyone out, and the log named the proxy.
std::string client_address(const HttpRequest& req, const Config& cfg) {
    bool trusted = false;
    for (const std::string& p : cfg.web_trusted_proxies) trusted = trusted || p == req.peer;
    if (!trusted) return req.peer;
    const std::string xff = req.header("X-Forwarded-For");
    const size_t comma = xff.rfind(',');
    std::string last = comma == std::string::npos ? xff : xff.substr(comma + 1);
    while (!last.empty() && (last.front() == ' ' || last.front() == '\t')) last.erase(0, 1);
    while (!last.empty() && (last.back() == ' ' || last.back() == '\t')) last.pop_back();
    unsigned char a[16];
    if (::inet_pton(AF_INET, last.c_str(), a) == 1 || ::inet_pton(AF_INET6, last.c_str(), a) == 1) {
        return last;
    }
    return req.peer;   // none, or not an address: the proxy's own
}

// The path the session cookie is for: the proxy's X-Forwarded-Prefix
// (`/budyk`) when budyk is served under a path, else `/`. With `Path=/`
// always, the browser sent the token to every application on that host
// (`/app/`'s backend and its logs). A prefix that is not a plain path
// is `/`: the header is the proxy's to set, but a stray value must not
// make a cookie line of it.
std::string cookie_path(const HttpRequest& req) {
    const std::string p = first_entry(req.header("X-Forwarded-Prefix"));
    if (p.empty() || p[0] != '/' || p.size() > 200) return "/";
    for (const char c : p) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '/' || c == '-' || c == '_' || c == '.' || c == '~';
        if (!ok) return "/";
    }
    // Without its trailing slash: a cookie for `/budyk` is sent to
    // `/budyk/` and below.
    return p.size() > 1 && p.back() == '/' ? p.substr(0, p.size() - 1) : p;
}

// Attributes of the session cookie: HttpOnly and SameSite=Strict always,
// Secure when the request came over HTTPS, so the browser never sends
// the bearer token over plain HTTP.
std::string cookie_attrs(const HttpRequest& req) {
    std::string a = "; HttpOnly; Path=" + cookie_path(req) + "; SameSite=Strict";
    if (via_https(req)) a += "; Secure";
    return a;
}

// GET /api/detail: the per-entity history (DetailStore).
//   kind   cores, disks, interfaces, filesystems, processes, pools, jails,
//          datasets, gpus, zpools, vdevs, dataset_space (or the rules' names:
//          cpu.cores, disk.devices, net.interfaces, fs.mounts, proc.top,
//          zfs.pools, jails.list, zfs.datasets, gpu.devices, zpool.pools,
//          zpool.vdevs, zpool.datasets), comma-separated; all when absent
//   name   one entity: a core's or a GPU's number, a disk's or interface's name, a
//          mount point, a process's, a pool's, a jail's or a dataset's
//          name (percent-encoded)
//   since, until  ns, as /api/range (until 0: now)
//   level  all (default: both rings, as /api/range?level=all), L2, L1
//   limit  ticks, spread over the window, the newest in (default 300,
//          at most 2000), fewer when the ticks are wide: some kMaxRows
//          rows in all
constexpr uint64_t kDetailDefaultTicks = 300;
constexpr uint64_t kDetailMaxTicks     = 2000;
constexpr size_t   kDetailMaxRows      = 10000;

HttpResponse detail_response(const std::string& query, const DetailStore* ds,
                             const Scheduler& sched) {
    auto bad = [](int status, const std::string& why) {
        return HttpResponse{status, "application/json",
                            "{\"error\":\"" + json_escape(why) + "\"}\n"};
    };
    if (ds == nullptr) return bad(404, "no detail history in this budyk");

    uint32_t kinds = 0;
    const std::string kind = url_decode(query_str(query, "kind"));
    static const struct { const char* key; uint32_t bit; } kKinds[] = {
        {"cores", kDetailCores}, {"disks", kDetailDisks}, {"interfaces", kDetailInterfaces},
        {"filesystems", kDetailMounts}, {"processes", kDetailProcesses}, {"pools", kDetailPools},
        {"jails", kDetailJails}, {"datasets", kDetailDatasets}, {"gpus", kDetailGpus},
        {"zpools", kDetailZpools}, {"vdevs", kDetailVdevs}, {"dataset_space", kDetailSpaces},
    };
    size_t p = 0;
    while (p < kind.size()) {
        size_t comma = kind.find(',', p);
        if (comma == std::string::npos) comma = kind.size();
        const std::string k = kind.substr(p, comma - p);
        p = comma + 1;
        if (k.empty()) continue;
        uint32_t bit = 0;
        for (const auto& e : kKinds) {
            if (k == e.key || k == metric_detail_name(e.bit)) bit = e.bit;
        }
        if (bit == 0) {
            return bad(400, "unknown kind '" + k + "' (cores, disks, interfaces, filesystems, "
                            "processes, pools, jails, datasets, gpus, zpools, vdevs, "
                            "dataset_space)");
        }
        kinds |= bit;
    }
    if (kinds == 0) kinds = kDetailAll;
    const std::string name = url_decode(query_str(query, "name"));
    const uint64_t since = query_u64(query, "since", 0);
    const uint64_t until = query_u64(query, "until", 0);
    uint64_t limit = query_u64(query, "limit", kDetailDefaultTicks);
    if (limit == 0 || limit > kDetailMaxTicks) limit = kDetailMaxTicks;

    const std::string level_name = query_str(query, "level");
    bool all = level_name.empty() || level_name == "all";
    Level lv = Level::L1;
    if (!all) {
        if (!sched.level_by_name(level_name, &lv)) return bad(404, "unknown level");
        if (lv != Level::L2 && lv != Level::L1) {
            return bad(400, "the detail history is kept at L2 and L1 (a finer level's ticks are folded in)");
        }
        if (!ds->has(lv)) {
            return bad(404, std::string("no detail ring for ") + sched.level_name(lv) +
                            " (storage.tier" + (lv == Level::L2 ? "2" : "3") + "_detail_max_mb is 0)");
        }
    }
    auto run = [&](size_t n, std::vector<DetailTick>* out) {
        return all ? ds->query_all(since, until, n, kinds, name, out)
                   : ds->query(lv, since, until, n, kinds, name, out);
    };

    // The newest tick's rows say how many ticks fit in kDetailMaxRows.
    std::vector<DetailTick> ticks;
    if (run(1, &ticks) < 0) return bad(400, "bad detail query");
    if (!ticks.empty()) {
        const size_t rows = ticks.front().rows() > 0 ? ticks.front().rows() : 1;
        const size_t fit  = kDetailMaxRows / rows > 0 ? kDetailMaxRows / rows : 1;
        if (limit > fit) limit = fit;
        if (limit > 1) {
            ticks.clear();
            run(static_cast<size_t>(limit), &ticks);
        }
    }
    // Wider ticks than the newest: every other one dropped, the newest
    // kept, until they fit.
    auto total = [&ticks]() {
        size_t n = 0;
        for (const auto& t : ticks) n += t.rows();
        return n;
    };
    while (ticks.size() > 1 && total() > 2 * kDetailMaxRows) {
        std::vector<DetailTick> kept;
        for (size_t i = ticks.size(); i-- > 0;) {
            if ((ticks.size() - 1 - i) % 2 == 0) kept.push_back(std::move(ticks[i]));
        }
        ticks.assign(std::make_move_iterator(kept.rbegin()), std::make_move_iterator(kept.rend()));
    }

    std::string body = "{\"count\":" + std::to_string(ticks.size()) + ",\"ticks\":[";
    for (size_t i = 0; i < ticks.size(); ++i) {
        const DetailTick& t = ticks[i];
        if (i > 0) body.push_back(',');
        body += "{\"ts\":" + std::to_string(t.timestamp_nanos) +
                ",\"level\":" + std::to_string(static_cast<unsigned>(t.level));
        if (t.folded) body += ",\"folded\":true";
        body.push_back(',');
        DetailLists l;
        l.cores  = t.cores.data();  l.ncores  = t.cores.size();
        l.disks  = t.disks.data();  l.ndisks  = t.disks.size();
        l.ifaces = t.ifaces.data(); l.nifaces = t.ifaces.size();
        l.mounts = t.mounts.data(); l.nmounts = t.mounts.size();
        l.procs  = t.procs.data();  l.nprocs  = t.procs.size();
        l.pools  = t.pools.data();  l.npools  = t.pools.size();
        l.jails  = t.jails.data();  l.njails  = t.jails.size();
        l.datasets = t.datasets.data(); l.ndatasets = t.datasets.size();
        l.gpus   = t.gpus.data();   l.ngpus   = t.gpus.size();
        l.zpools = t.zpools.data(); l.nzpools = t.zpools.size();
        l.vdevs  = t.vdevs.data();  l.nvdevs  = t.vdevs.size();
        l.spaces = t.spaces.data(); l.nspaces = t.spaces.size();
        append_detail_lists(&body, l);
        body.push_back('}');
    }
    body += "]}\n";
    return HttpResponse{200, "application/json", std::move(body)};
}

} // namespace

std::string session_cookie_name(const std::string& hostname, int port) {
    // Cookies are not kept apart by port (RFC 6265 §8.5), so two budyks
    // reached through SSH tunnels (localhost:8081, localhost:8082) or a
    // reverse proxy's paths shared one `budyk_session` cookie: signing
    // in to one signed you out of the other.
    const std::string key = hostname + ":" + std::to_string(port);
    uint32_t h = 2166136261u;                         // FNV-1a
    for (const char c : key) {
        h ^= static_cast<uint8_t>(c);
        h *= 16777619u;
    }
    char tag[16];
    std::snprintf(tag, sizeof(tag), "%08x", h);
    return std::string("budyk_session_") + tag;
}

HttpHandler make_router(const RouterDeps& d) {
    return [d](const HttpRequest& req) -> HttpResponse {
        const Config&   cfg           = *d.cfg;
        HotBuffer&      hot           = *d.hot;
        std::mutex&     hot_mtx       = *d.hot_mtx;
        TierManager&    tm            = *d.tm;
        SessionStore&   sessions      = *d.sessions;
        LoginLimiter&   login_limiter = *d.limiter;
        WebSocketHub&   ws            = *d.ws;
        const Scheduler& sched        = *d.sched;
        const bool login = req.method == "POST" && req.path == "/api/auth/login";

        if (!own_host(req, cfg, d.hostname, login)) {
            return budyk::HttpResponse{
                403, "text/plain",
                "budyk: this Host is not one of budyk's names; add it to web.allowed_hosts\n"};
        }

        // touch(): a session in use is kept going (sliding expiration);
        // one left alone for the TTL ends. The dashboard's reloads and
        // the TUI's polls are such use; an open WebSocket alone is not.
        const std::string cookie_name = session_cookie_name(d.hostname, cfg.listen_port);
        auto authed = [&cfg, &sessions, &cookie_name](const HttpRequest& r) -> bool {
            if (!cfg.auth_enabled) return true;
            const std::string c = r.header("Cookie");
            if (c.empty())        return false;
            const std::string tok = cookie_value(c, cookie_name.c_str());
            return !tok.empty() && sessions.touch(tok);
        };

        // Static SPA — served at / and /index.html. Always public; the JS
        // itself does the auth-probe + login round-trip. Its URLs are
        // relative, so a reverse proxy may serve it under a path (/budyk/).
        if (req.method == "GET" &&
            (req.path == "/" || req.path == "/index.html")) {
            budyk::HttpResponse r;
            r.status       = 200;
            r.content_type = "text/html; charset=utf-8";
            r.body.assign(budyk::kSpaIndexHtml, budyk::kSpaIndexHtmlLen);
            return r;
        }

        // Health is always public so liveness probes work pre-auth, so it
        // says only what a probe needs: no paths or other host details.
        if (req.method == "GET" && req.path == "/api/health") {
            budyk::HttpResponse r;
            r.status       = 200;
            r.content_type = "application/json";
            // auth: whether the dashboard has a password, so it can offer
            // to sign out (an API request without a session says it too).
            r.body         = std::string("{\"status\":\"ok\",\"version\":\"") + d.version +
                             "\",\"hostname\":\"" + budyk::json_escape(d.hostname) +
                             "\",\"auth\":" + (cfg.auth_enabled ? "true" : "false") + "}\n";
            return r;
        }

        // The Prometheus export. A scraper sends the token of
        // web.metrics.token_file; without one, /metrics is open where the
        // API is (no password) and refused where it is not, a logged-in
        // browser's session let in either way. A scrape is no client: it
        // is served what budyk read last and makes it read nothing.
        if (req.method == "GET" && req.path == "/metrics" && d.metrics != nullptr) {
            const bool by_token = budyk::bearer_matches(req.header("Authorization"), d.metrics_token);
            const bool by_session = d.metrics_token.empty() ? authed(req)
                                                            : cfg.auth_enabled && authed(req);
            if (!by_token && !by_session) {
                budyk::HttpResponse r{401, "text/plain",
                    d.metrics_token.empty()
                        ? "budyk: /metrics wants a token with a password on: set web.metrics.token_file\n"
                        : "budyk: /metrics wants the token of web.metrics.token_file "
                          "(Authorization: Bearer)\n"};
                r.extra_headers.push_back({"WWW-Authenticate", "Bearer realm=\"budyk\""});
                return r;
            }
            budyk::MetricsSnapshot snap;
            {
                std::lock_guard<std::mutex> g(hot_mtx);
                snap = *d.metrics;
            }
            budyk::MetricsInfo info;
            info.version    = d.version;
            info.max_age_ns = d.metrics_max_age_ns;
            info.now_ns     = now_realtime_ns();
            const budyk::MetricsFormat format = budyk::metrics_format(req.header("Accept"));
            budyk::HttpResponse r;
            r.status       = 200;
            r.content_type = budyk::prometheus_content_type(format);
            r.body         = budyk::prometheus_text(snap, info, format);
            r.extra_headers.push_back({"Vary", "Accept"});
            return r;
        }

        if (login) {
            if (!cfg.auth_enabled || cfg.password_hash[0] == '\0') {
                return budyk::HttpResponse{
                    403, "text/plain", "auth disabled\n"};
            }
            // The dashboard's own page only (its Origin against Host), and
            // a JSON body: a page on any site could post to the login
            // without a preflight (a no-cors fetch with a text/plain
            // body), and five of those a minute kept the admin's address,
            // the same 127.0.0.1 on a loopback listen or an SSH tunnel,
            // throttled out of the login (and the TUI's) for as long as
            // the page stayed open. The TUI and the dashboard both send
            // application/json.
            if (!same_origin(req)) {
                return budyk::HttpResponse{
                    403, "application/json", "{\"error\":\"cross-origin login\"}\n"};
            }
            if (media_type(req) != "application/json") {
                return budyk::HttpResponse{
                    415, "application/json",
                    "{\"error\":\"the login wants a JSON body (Content-Type: application/json)\"}\n"};
            }
            // Throttled before the body is even looked at, so a blocked
            // client costs no Argon2 run. The windows are on the monotonic
            // clock: on the wall clock, one stepped back by an hour kept
            // every blocked address blocked an hour longer (Retry-After
            // said so), and one stepped forward unblocked them all.
            const uint64_t now_s = now_monotonic_ns() / 1000000000ULL;
            const std::string client = client_address(req, cfg);
            if (const int wait = login_limiter.retry_after(client, now_s); wait > 0) {
                budyk::HttpResponse r;
                r.status       = 429;
                r.content_type = "application/json";
                r.body         = "{\"error\":\"too many attempts\",\"retry_after\":" +
                                 std::to_string(wait) + "}\n";
                r.extra_headers.push_back({"Retry-After", std::to_string(wait)});
                return r;
            }
            std::string pw;
            if (!budyk::json_get_string(req.body, "password", &pw) || pw.empty()) {
                return budyk::HttpResponse{
                    400, "application/json",
                    "{\"error\":\"missing password\"}\n"};
            }
            if (budyk::argon2_verify(pw, cfg.password_hash) != 0) {
                bool all = false;
                if (login_limiter.record_failure(client, now_s, &all)) {
                    std::fprintf(stderr,
                        "budyk serve: %d failed logins from %s; refusing attempts for %d s\n",
                        login_limiter.max_failures(), client.c_str(),
                        login_limiter.window_sec());
                }
                if (all) {
                    std::fprintf(stderr,
                        "budyk serve: %d failed logins from all addresses within %d s (the "
                        "last from %s); refusing every login until the window ends\n",
                        login_limiter.global_max(), login_limiter.window_sec(), client.c_str());
                }
                return budyk::HttpResponse{
                    401, "application/json",
                    "{\"error\":\"invalid credentials\"}\n"};
            }
            login_limiter.record_success(client);
            const std::string tok = sessions.create();
            if (tok.empty()) {
                return budyk::HttpResponse{
                    500, "application/json",
                    "{\"error\":\"entropy unavailable\"}\n"};
            }
            budyk::HttpResponse r;
            r.status       = 200;
            r.content_type = "application/json";
            r.body         = "{\"ok\":true}\n";
            r.extra_headers.push_back({"Set-Cookie",
                cookie_name + "=" + tok + cookie_attrs(req)});
            return r;
        }

        if (req.method == "POST" && req.path == "/api/auth/logout") {
            const std::string c = req.header("Cookie");
            if (!c.empty()) {
                const std::string tok = cookie_value(c, cookie_name.c_str());
                if (!tok.empty()) sessions.revoke(tok);
            }
            budyk::HttpResponse r{200, "application/json", "{\"ok\":true}\n"};
            r.extra_headers.push_back({"Set-Cookie",
                cookie_name + "=" + cookie_attrs(req) + "; Max-Age=0"});
            return r;
        }

        if (req.method == "GET" && req.path == "/api/samples") {
            if (!authed(req)) {
                return budyk::HttpResponse{
                    401, "application/json", "{\"error\":\"unauthenticated\"}\n"};
            }
            // A poller (the TUI) counts as a connected client. Wake the loop
            // only when one appears, not on every poll, so an L3 cadence
            // isn't disturbed by extra ticks.
            {
                const uint64_t now  = now_realtime_ns();
                const uint64_t prev = d.last_poll_ns->exchange(now);
                if (prev == 0 || now < prev || now - prev > d.poller_window_ns) {
                    if (d.wake) d.wake();
                }
            }
            // ?last=N: the newest N only. The TUI, drawing one sample a
            // second, took the whole buffer each time (250 KB at the
            // default 300; at the most, 100 000, the HTTP thread's whole
            // second).
            // Without `last`, or with 0: the newest kCatchupSamples, as
            // the WebSocket's catch-up. The whole buffer went out by
            // default (170 MB at hot_buffer.capacity 100000, the HTTP
            // thread's ten seconds) for the dashboard's session probe.
            uint64_t last = query_u64(req.query, "last", 0);
            if (last == 0) last = kCatchupSamples;
            std::vector<budyk::Sample> snap;
            std::string detail;
            {
                std::lock_guard<std::mutex> g(hot_mtx);
                const size_t have = hot.size();
                snap.resize(last < have ? static_cast<size_t>(last) : have);
                if (!snap.empty()) hot.dump_last(snap.data(), snap.size());
                if (d.latest_detail != nullptr) detail = *d.latest_detail;
            }
            budyk::HttpResponse r;
            r.status       = 200;
            r.content_type = "application/json";
            r.body         = budyk::samples_to_json(snap.data(), snap.size(), &detail);
            return r;
        }

        // Historical range query against the on-disk tier rings — lets
        // the SPA show hours/days, not just the 300-record hot buffer.
        //   GET /api/range?since=<ns>&until=<ns>&tier=<1|2|3>&limit=<n>
        //     since  — lower bound on timestamp_nanos (default 0 = all)
        //     until  — upper bound, 0 = now (default 0)
        //     tier   — 1 raw L3 / 2 1-min L2 / 3 5-min L1 (default 1)
        //     limit  — max samples returned, newest kept (default+cap 5000);
        //              with level=all, thinned over the window, the newest
        //              sample always included
        {
            const std::string& rquery = req.query;
            if (req.method == "GET" && req.path == "/api/range") {
                if (!authed(req)) {
                    return budyk::HttpResponse{
                        401, "application/json",
                        "{\"error\":\"unauthenticated\"}\n"};
                }
                constexpr uint64_t kMaxLimit = 5000;
                const uint64_t since = query_u64(rquery, "since", 0);
                const uint64_t until = query_u64(rquery, "until", 0);
                uint64_t tier        = query_u64(rquery, "tier",  1);
                uint64_t limit       = query_u64(rquery, "limit", kMaxLimit);
                if (tier < 1 || tier > 3) tier = 1;
                if (limit == 0 || limit > kMaxLimit) limit = kMaxLimit;
                // level=<name> (L1..L3 or a custom level) takes precedence
                // over tier and is the only way to read a custom level;
                // level=all merges every ring (see TierManager::query_all).
                const std::string level_name = query_str(rquery, "level");

                std::vector<budyk::Sample> out;
                int n = -1;
                if (level_name == "all") {
                    n = tm.query_all(since, until, static_cast<size_t>(limit), &out);
                } else if (!level_name.empty()) {
                    budyk::Level lv;
                    if (!sched.level_by_name(level_name, &lv)) {
                        return budyk::HttpResponse{
                            404, "application/json",
                            "{\"error\":\"unknown level\"}\n"};
                    }
                    n = tm.query_level(lv, since, until,
                                       static_cast<size_t>(limit), &out);
                } else {
                    n = tm.query(static_cast<int>(tier), since, until,
                                 static_cast<size_t>(limit), &out);
                }
                if (n < 0) {
                    return budyk::HttpResponse{
                        400, "application/json",
                        "{\"error\":\"bad range query\"}\n"};
                }
                budyk::HttpResponse r;
                r.status       = 200;
                r.content_type = "application/json";
                r.body         = budyk::samples_to_json(out.data(), out.size());
                return r;
            }
        }

        // The dashboard's rule suggestions (spec §3.7.2, RuleSuggester):
        // POST starts a run over ?window= (7d by default), GET says where
        // it is and, once done, what it gave. Nothing is written to the
        // rules file: the page offers each rule, and the accepted ones
        // to copy. The run is a child of the daemon, one at a time.
        if (req.path == "/api/suggest" && (req.method == "GET" || req.method == "POST")) {
            if (d.suggester == nullptr) {
                return budyk::HttpResponse{
                    404, "application/json",
                    "{\"error\":\"no rule suggestions here: budyk cannot find its own "
                    "program to run them\"}\n"};
            }
            if (!authed(req)) {
                return budyk::HttpResponse{
                    401, "application/json", "{\"error\":\"unauthenticated\"}\n"};
            }
            if (req.method == "GET") {
                return budyk::HttpResponse{200, "application/json", d.suggester->status_json()};
            }
            // A run reads every ring: started from the dashboard's own
            // page only (a form on another site posts with no cookie,
            // and a budyk without a password needs none).
            if (!same_origin(req)) {
                return budyk::HttpResponse{
                    403, "application/json", "{\"error\":\"cross-origin request refused\"}\n"};
            }
            std::string window = budyk::query_str(req.query, "window");
            if (window.empty()) window = "7d";
            const int rc = d.suggester->start(window);
            if (rc == -EINVAL) {
                return budyk::HttpResponse{
                    400, "application/json",
                    "{\"error\":\"window wants <N>s, m, h or d, up to a year: 7d\"}\n"};
            }
            const int status = rc == 0 ? 202 : rc == -EBUSY ? 409 : 503;
            return budyk::HttpResponse{status, "application/json", d.suggester->status_json()};
        }

        // The per-entity history: see detail_response().
        if (req.method == "GET" && req.path == "/api/detail") {
            if (!authed(req)) {
                return budyk::HttpResponse{
                    401, "application/json", "{\"error\":\"unauthenticated\"}\n"};
            }
            return detail_response(req.query, d.ds, sched);
        }

        // The latest alerts the rules raised (RAM only): what a dashboard
        // shows when it opens; new ones arrive over the WebSocket.
        if (req.method == "GET" && req.path == "/api/alerts") {
            if (!authed(req)) {
                return budyk::HttpResponse{
                    401, "application/json", "{\"error\":\"unauthenticated\"}\n"};
            }
            std::vector<budyk::AlertEvent> snap;
            if (d.recent_alerts != nullptr) {
                std::lock_guard<std::mutex> g(*d.hot_mtx);
                snap.assign(d.recent_alerts->begin(), d.recent_alerts->end());
            }
            budyk::HttpResponse r;
            r.status       = 200;
            r.content_type = "application/json";
            r.body         = budyk::alerts_to_json(snap.data(), snap.size());
            return r;
        }

        // Level table, so clients can name the `level` id carried by every
        // sample: [{"id","name","interval_ms","priority","builtin",
        // "collects","metrics"}, ...]; "collects" is false for L1 and L2 in
        // on-demand mode, "metrics" names what the level reads.
        if (req.method == "GET" && req.path == "/api/levels") {
            if (!authed(req)) {
                return budyk::HttpResponse{
                    401, "application/json", "{\"error\":\"unauthenticated\"}\n"};
            }
            std::string body = "[";
            auto add = [&](budyk::Level lv, bool builtin) {
                if (body.size() > 1) body += ",";
                char buf[256];
                std::snprintf(buf, sizeof(buf),
                    "{\"id\":%u,\"name\":\"%s\",\"interval_ms\":%d,"
                    "\"priority\":%d,\"builtin\":%s,\"collects\":%s,\"metrics\":[",
                    static_cast<unsigned>(lv), sched.level_name(lv),
                    sched.interval_ms(lv), sched.priority(lv),
                    builtin ? "true" : "false", sched.collects(lv) ? "true" : "false");
                body += buf;
                const auto names = budyk::metric_set_names(sched.metrics(lv));
                for (size_t i = 0; i < names.size(); ++i) {
                    if (i > 0) body += ",";
                    body += "\"" + names[i] + "\"";
                }
                body += "]}";
            };
            add(budyk::Level::L1, true);
            add(budyk::Level::L2, true);
            add(budyk::Level::L3, true);
            for (const auto& c : sched.custom_levels()) {
                add(static_cast<budyk::Level>(c.id), false);
            }
            body += "]\n";
            budyk::HttpResponse r;
            r.status       = 200;
            r.content_type = "application/json";
            r.body         = body;
            return r;
        }

        if (req.path == "/api/ws") {
            if (!budyk::is_websocket_upgrade(req)) {
                return budyk::HttpResponse{
                    400, "text/plain", "expected websocket upgrade\n"};
            }
            if (!same_origin(req)) {
                return budyk::HttpResponse{
                    403, "text/plain", "cross-origin websocket refused\n"};
            }
            if (!authed(req)) {
                return budyk::HttpResponse{
                    401, "text/plain", "unauthenticated\n"};
            }
            if (ws.size() >= budyk::WebSocketHub::kMaxClients) {
                return budyk::HttpResponse{
                    503, "text/plain", "too many websocket clients\n"};
            }
            // The session it was let in with: the hub drops the client
            // when that session ends (logout, expiry).
            const std::string session =
                cfg.auth_enabled ? cookie_value(req.header("Cookie"), cookie_name.c_str()) : std::string();
            const std::string key = req.header("Sec-WebSocket-Key");
            const std::string handshake = budyk::ws_handshake_response(key);

            budyk::HttpResponse r;
            // The handshake within the server's bounds, as a response is.
            // The catch-up frame, the newest kCatchupSamples of the hot
            // buffer, goes through the hub: its snapshot is taken as the
            // client is registered, under the hub's lock, so a tick
            // broadcast meanwhile reaches the client (it went to neither
            // the snapshot nor the client: every connect under L3 lost
            // the ticks of the send), and the hub sends it as the socket
            // takes it (a blocking send held the HTTP thread for a slow
            // reader, ten minutes at a hot_buffer.capacity of 100000).
            // The HTTP thread then waits for the socket within the
            // bounds a response has (flush_owed): left to the ticks'
            // service() alone, a frame larger than the socket's buffer
            // reached the dashboard two ticks after the connect.
            r.hijack = [handshake, session, &ws, &hot, &hot_mtx, wake = d.wake,
                        io = d.io_timeout_ms, rate = d.min_send_rate](int fd) {
                if (budyk::send_bounded(fd, handshake.data(), handshake.size(), io, rate) < 0) {
                    ::close(fd);
                    return;
                }
                // Room for a tick's frames: the hub writes once a tick.
                budyk::WebSocketHub::size_send_buffer(fd);
                ws.add(fd, session, [&hot, &hot_mtx]() {
                    std::vector<budyk::Sample> snap;
                    {
                        std::lock_guard<std::mutex> g(hot_mtx);
                        const size_t n = hot.size() < kCatchupSamples ? hot.size() : kCatchupSamples;
                        snap.resize(n);
                        if (n > 0) hot.dump_last(snap.data(), n);
                    }
                    return budyk::ws_text_frame(budyk::samples_to_json(snap.data(), snap.size()));
                });
                if (wake) wake();         // step up to L3 now, not after the sleep
                ws.flush_owed(fd, io, rate);
            };
            return r;
        }
        return budyk::HttpResponse{404, "text/plain", "not found\n"};
    };
}

} // namespace budyk
