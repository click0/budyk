// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "config/config.h"
#include "core/alert_event.h"
#include "daemon/suggester.h"
#include "hot_buffer/hot_buffer.h"
#include "scheduler/scheduler.h"
#include "storage/detail_store.h"
#include "storage/tier_manager.h"
#include "web/login_limiter.h"
#include "web/prometheus.h"
#include "web/server.h"
#include "web/session.h"
#include "web/ws_hub.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>

namespace budyk {

/// Everything the HTTP routes touch, handed over explicitly so the
/// router can be built and called in a unit test without a socket or a
/// daemon (tests/unit/test_router.cpp). The handler runs on the HTTP
/// thread: it reads `cfg` and `sched`'s fixed level table, takes
/// `hot_mtx` to snapshot the hot buffer, and calls into tm, sessions,
/// limiter and ws, which synchronise themselves.
struct RouterDeps {
    const Config*          cfg          = nullptr;
    HotBuffer*             hot          = nullptr;
    std::mutex*            hot_mtx      = nullptr;
    /// The newest sample's detail JSON (detail_to_json), under hot_mtx;
    /// /api/samples adds it. Optional.
    const std::string*     latest_detail = nullptr;
    /// The latest alerts (the last kRecentAlerts, oldest first), under
    /// hot_mtx; /api/alerts returns them. Optional.
    const std::deque<AlertEvent>* recent_alerts = nullptr;
    TierManager*           tm           = nullptr;
    /// The per-entity history, for /api/detail (404 without it).
    const DetailStore*     ds           = nullptr;
    SessionStore*          sessions     = nullptr;
    LoginLimiter*          limiter      = nullptr;
    WebSocketHub*          ws           = nullptr;
    const Scheduler*       sched        = nullptr;
    /// Realtime ns of the last authenticated GET /api/samples: a poller
    /// (the TUI) has no WebSocket, so a poll within poller_window_ns
    /// counts as one client for the scheduler.
    std::atomic<uint64_t>* last_poll_ns = nullptr;
    uint64_t               poller_window_ns = 5ULL * 1000000000ULL;
    /// Called when a client appears (a poller after a quiet spell, a
    /// WebSocket upgrade) so the collection loop steps up to L3 at once.
    std::function<void()>  wake;
    const char*            version      = "";
    /// This host's name (gethostname), in /api/health.
    std::string            hostname;
    /// The HTTP server's bounds (HttpServer::io_timeout_ms() and
    /// min_send_rate()), for what the WebSocket upgrade sends before the
    /// hub takes the socket: the handshake and the catch-up frame.
    int                    io_timeout_ms = 5000;
    size_t                 min_send_rate = 256 * 1024;
    /// Each group's and list's newest reading, under hot_mtx, for
    /// `/metrics` (404 without it).
    const MetricsSnapshot* metrics      = nullptr;
    /// The scraper's token (web.metrics.token_file); empty: none.
    std::string            metrics_token;
    /// A reading older than this is left out of /metrics
    /// (metrics_max_age_ns()); 0: none is.
    uint64_t               metrics_max_age_ns = 0;
    /// The dashboard's rule suggestions, for /api/suggest (404 without).
    RuleSuggester*         suggester    = nullptr;
};

/// How many alerts the daemon keeps for /api/alerts (RAM only).
constexpr size_t kRecentAlerts = 100;

/// The daemon's HTTP routes: the SPA, /api/health, /metrics, auth,
/// samples, range, detail, levels, alerts, suggest and the WebSocket
/// upgrade.
HttpHandler make_router(const RouterDeps& deps);

/// The session cookie's name, one per budyk: `budyk_session_` and a
/// digest of this host's name and the listen port (two budyks on one
/// host name shared `budyk_session`, and a login to one signed you out
/// of the other). The TUI takes any `budyk_session*` cookie.
std::string session_cookie_name(const std::string& hostname, int port);

} // namespace budyk
