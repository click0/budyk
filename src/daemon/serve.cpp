// SPDX-License-Identifier: BSD-3-Clause
#include "daemon/serve.h"

#include "config/config.h"
#include "core/clock.h"
#include "core/sample.h"
#include "core/sample_c.h"
#include "daemon/collect.h"
#include "daemon/gpu_reader.h"
#include "daemon/router.h"
#include "daemon/zpool_reader.h"
#include "hot_buffer/hot_buffer.h"
#include "rules/alert.h"
#include "rules/lua_engine.h"
#include "rules/yaml_compat.h"
#include "scheduler/scheduler.h"
#include "security/file_watcher.h"
#include "storage/codec.h"
#include "storage/detail_store.h"
#include "storage/tier_manager.h"
#include "util/dir_lock.h"
#include "util/self_exe.h"
#include "util/text_file.h"
#include "web/json.h"
#include "web/login_limiter.h"
#include "web/server.h"
#include "web/session.h"
#include "web/ws_hub.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <climits>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

// ----------------------------------------------------------------------------
// `budyk serve` — main daemon loop.
// ----------------------------------------------------------------------------
// The collector runs in the foreground thread (fits the spec MVP — a real
// thread-pool wakes up later when the WS hub joins the picture). Each tick:
//   1. resolve the cadence from the scheduler's current Level,
//   2. nanosleep until the next deadline (interruptible by SIGINT/SIGTERM),
//   3. populate a Sample from the platform collectors,
//   4. push it through Scheduler.tick() to update the level,
//   5. store via TierManager + push to HotBuffer + eval_tick on LuaEngine.
//
// Platform collectors are gated on BUDYK_PLATFORM via the budyk_collector
// static lib. We use the C-shim Sample type for collector calls and copy
// the relevant fields back into budyk::Sample for the rest of the pipeline.

// Atomics, not sig_atomic_t: a signal is taken by whichever thread does
// not block it (the HTTP thread, in accept()), so the handler's store
// and the main thread's reads are on different threads (ThreadSanitizer
// reported the race once serve.sh looked at the signal runs' log). A
// lock-free atomic is async-signal-safe.
static std::atomic<bool> g_stop{false};
static std::atomic<int> g_reload{0};

// Self-pipe that wakes the collection loop out of interruptible_sleep().
// A dashboard or TUI that connects while the loop sleeps at L1 (up to
// 5 min) must see L3 samples at once, not after the sleep ends. Written
// from the HTTP server thread and from the signal handler; a non-blocking
// write() on a pipe is thread-safe and async-signal-safe, and a full pipe
// (EAGAIN) means a wake-up is pending anyway.
static int g_wake_pipe[2] = {-1, -1};

// The handler also wakes the sleep: a signal is delivered to any thread
// that does not block it, and taken by the HTTP thread (in accept) it left
// the main thread's poll() asleep; a SIGTERM then waited out the sleep
// (up to the L1 interval, past systemd's stop timeout, then SIGKILL).
extern "C" void budyk_serve_signal_handler(int sig) {
    const int saved = errno;
    if (sig == SIGHUP) g_reload = 1;
    else               g_stop   = true;
    if (g_wake_pipe[1] >= 0) {
        const char b = 0;
        (void)!::write(g_wake_pipe[1], &b, 1);
    }
    errno = saved;
}

namespace budyk {

namespace {

void wake_collection_loop() {
    if (g_wake_pipe[1] < 0) return;
    const char b = 1;
    (void)!::write(g_wake_pipe[1], &b, 1);
}

// Realtime ns of the last authenticated GET /api/samples. The TUI (and
// any other poller) has no WebSocket, so a poll within kPollerWindowNs
// counts as one connected client for the scheduler.
static std::atomic<uint64_t> g_last_poll_ns{0};
constexpr uint64_t kNsPerSec       = 1000000000;
constexpr uint64_t kPollerWindowNs = 5 * kNsPerSec;

void install_signal_handlers() {
    struct sigaction sa{};
    sa.sa_handler = budyk_serve_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;                      // no SA_RESTART — let nanosleep return
    ::sigaction(SIGINT,  &sa, nullptr);
    ::sigaction(SIGTERM, &sa, nullptr);
    ::sigaction(SIGHUP,  &sa, nullptr);   // → rules reload

    struct sigaction ign{};
    ign.sa_handler = SIG_IGN;
    ::sigaction(SIGPIPE, &ign, nullptr);
}

void warn_if_writable_by_others(const char* what, const char* path) {
    struct stat st{};
    if (path == nullptr || *path == '\0' || ::stat(path, &st) != 0) return;
    if ((st.st_mode & (S_IWGRP | S_IWOTH)) == 0) return;
    std::fprintf(stderr,
        "budyk serve: WARNING: %s '%s' is writable by group or others (mode %04o); "
        "whoever can write it controls this daemon\n",
        what, path, static_cast<unsigned>(st.st_mode & 07777));
}

// The least time between two ticks that a wake-up may cut a sleep to. A
// rate is the change between two reads over the time between them: a
// dashboard's /api/samples poll and its WebSocket connect, a few ms
// apart, woke two ticks a few ms apart, and the second read 100% for a
// core that had run for 3 ms of 3. A level's own interval may be shorter
// (a custom level, down to 100 ms).
constexpr int kMinWakeGapMs = 250;

// Sleep for at most `ms` milliseconds, returning early when:
//   * a signal sets g_stop (shutdown), at once, whichever thread took it
//     (the handler writes the wake pipe);
//   * wake_collection_loop() is called (a client connected), or
//     `watch_fd` (the file watcher's) has an event to read, but not
//     before kMinWakeGapMs into the sleep: a wake-up earlier than that
//     shortens the sleep to it. The change to a watched file was seen
//     at the next tick, in on-demand mode up to the L1 interval later.
// A SIGHUP (g_reload) is applied here, through `reload`, and the sleep
// goes on: it no longer waits out an L1 sleep, and no longer ends it
// either (a tick right after the last one stored rates over a few ms).
// g_stop is looked at again after every wake and every reload: a SIGTERM
// taken during a reload was left to wait out the sleep. Safe to call with
// ms <= 0 (no-op). Returns what ended it: a watched file's change is not
// a client's (the caller runs the rules on the files and sleeps on: it
// collected and stored a sample, and a busy watched file put L1 at 4 Hz).
enum class Wake { Time, Client, Files };
Wake interruptible_sleep(int ms, const std::function<void()>& reload, int watch_fd = -1) {
    if (ms <= 0 || g_stop) return Wake::Time;
    struct timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    const int64_t start_ms = static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
    int64_t deadline_ms    = start_ms + static_cast<int64_t>(ms);
    // poll() leaves a negative descriptor out. The watcher's is taken
    // out once it has fired: its event stays readable until the tick
    // reads it, and the sleep goes on to its floor.
    struct pollfd pfds[2] = {{g_wake_pipe[0], POLLIN, 0}, {watch_fd, POLLIN, 0}};
    Wake why = Wake::Time;   // what cut the sleep short, at its floor
    for (;;) {
        if (g_reload) {
            g_reload = 0;
            reload();
        }
        if (g_stop) return Wake::Time;
        ::clock_gettime(CLOCK_MONOTONIC, &ts);
        const int64_t now_ms = static_cast<int64_t>(ts.tv_sec) * 1000 +
                               ts.tv_nsec / 1000000;
        if (now_ms >= deadline_ms) return why;

        pfds[0].revents = pfds[1].revents = 0;
        const int rc = ::poll(pfds, 2, static_cast<int>(deadline_ms - now_ms));
        if (rc > 0) {
            // A client's wake writes 1, the signal handler's 0: a signal
            // is handled at the top of the loop, with no floor; a client
            // wake keeps its floor (and a SIGHUP that came with it is the
            // caller's to apply). A watched file's change keeps it too.
            char buf[64];
            bool client = false;
            bool files  = false;
            if (pfds[0].revents != 0) {
                for (ssize_t n; (n = ::read(g_wake_pipe[0], buf, sizeof(buf))) > 0; ) {
                    for (ssize_t i = 0; i < n; ++i) client = client || buf[i] != 0;
                }
            }
            if (pfds[1].revents != 0) {
                files      = true;
                pfds[1].fd = -1;
            }
            if (g_stop) return Wake::Time;
            if (client) why = Wake::Client;
            else if (files && why == Wake::Time) why = Wake::Files;
            if (client || files) {
                if (now_ms - start_ms >= kMinWakeGapMs) return why;
                if (start_ms + kMinWakeGapMs < deadline_ms) deadline_ms = start_ms + kMinWakeGapMs;
            }
            continue;
        }
        if (rc < 0 && errno != EINTR) return Wake::Time;
        if (g_stop) return Wake::Time;
    }
}

} // namespace

int cmd_serve(int argc, char* argv[], const char* version) {
    const char* config_path     = budyk::default_config_path();
    bool        cli_enable_exec   = false;
    bool        cli_enable_freeze = false;
    const char* cli_host_root     = nullptr;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            config_path = argv[++i];
        } else if (std::strcmp(argv[i], "--host-root") == 0 && i + 1 < argc) {
            cli_host_root = argv[++i];
        } else if (std::strcmp(argv[i], "--enable-exec") == 0) {
            cli_enable_exec = true;
        } else if (std::strcmp(argv[i], "--enable-freeze") == 0) {
            cli_enable_freeze = true;
        } else if (std::strcmp(argv[i], "--config") == 0) {
            std::fprintf(stderr, "budyk serve: --config needs a value (the config file)\n");
            return 1;
        } else if (std::strcmp(argv[i], "--host-root") == 0) {
            std::fprintf(stderr, "budyk serve: --host-root needs a value (where the host's / is "
                                 "mounted)\n");
            return 1;
        } else {
            std::fprintf(stderr, "budyk serve: unknown arg '%s'\n", argv[i]);
            return 1;
        }
    }

    // First thing: a SIGHUP in the first milliseconds (a deploy script's
    // `service budyk start && kill -HUP`) ended the daemon with nothing
    // logged, SIGHUP's default being to terminate. The handlers only set
    // flags and write to the wake pipe when there is one.
    install_signal_handlers();

    // The VNET jails' traffic (FreeBSD, as root) is read by a helper
    // whose children go into the jails: forked here, before the config's
    // secrets are in memory and before any thread.
    budyk::CollectContext collect_ctx;
    budyk::start_jail_traffic(&collect_ctx);

    budyk::Config cfg;
    std::string cfg_err;
    if (budyk::config_load(config_path, &cfg, &cfg_err) != 0) {
        std::fprintf(stderr,
            "budyk serve: failed to load config '%s': %s\n", config_path,
            cfg_err.c_str());
        return 1;
    }
    // CLI flags override config (operator intent on the command line wins).
    if (cli_enable_exec)   cfg.rules_enable_exec   = true;
    if (cli_enable_freeze) cfg.rules_enable_freeze = true;
    // A build without exec() (ENABLE_EXEC=OFF) has nothing to turn on:
    // said once here, and a rule that calls exec() gets the same error.
    // The daemon still starts: the monitoring is not what is missing.
    if (!budyk::kExecBuilt && cfg.rules_enable_exec) {
        std::fprintf(stderr, "budyk serve: %s asks for exec(), but %s; a rule calling it fails\n",
                     cli_enable_exec ? "--enable-exec" : "rules.exec.enabled",
                     budyk::kExecNotBuilt);
        cfg.rules_enable_exec = false;
    }
    if (cli_host_root != nullptr) {
        if (std::strlen(cli_host_root) >= sizeof(cfg.host_root)) {
            std::fprintf(stderr, "budyk serve: --host-root: %zu bytes, longer than the %zu it can "
                                 "hold\n", std::strlen(cli_host_root), sizeof(cfg.host_root) - 1);
            return 1;
        }
        std::snprintf(cfg.host_root, sizeof(cfg.host_root), "%s", cli_host_root);
    }
    // The host's filesystems, from a container: a root without the
    // host's mount table under it is said, and they stay budyk's own.
    if (cfg.host_root[0] != '\0') {
        std::string why;
        if (budyk::set_host_root(cfg.host_root, &why) == 0) {
            std::fprintf(stderr, "budyk serve: the filesystems are the host's, under %s\n",
                         cfg.host_root);
        } else {
            std::fprintf(stderr, "budyk serve: %s %s: %s; the filesystems are budyk's own mounts\n",
                         cli_host_root != nullptr ? "--host-root" : "collection.host_root",
                         cfg.host_root, why.c_str());
        }
    }

    // A password required with no hash, or not an Argon2id one, is a
    // dashboard nobody can log in to; it started without a word.
    if (cfg.auth_enabled && std::strncmp(cfg.password_hash, "$argon2id$", 10) != 0) {
        std::fprintf(stderr,
            "budyk serve: web.auth.enabled is true but web.auth.password_hash is %s: "
            "nobody could log in. Run `budyk hash-password` and quote the hash.\n",
            cfg.password_hash[0] == '\0' ? "empty" : "not an Argon2id hash ($argon2id$...)");
        return 1;
    }

    // Anyone who can write the rules file runs Lua as this daemon, and
    // anyone who can write the config decides what it does; say so when
    // group or others can.
    warn_if_writable_by_others("config", config_path);
    if (cfg.rules_path[0] != '\0') warn_if_writable_by_others("rules file", cfg.rules_path);

    // The scraper's token: read once, here (a new one takes a restart).
    // One that does not read is a /metrics nobody could scrape.
    std::string metrics_token;
    if (cfg.web_metrics_token_file[0] != '\0') {
        std::string why;
        if (budyk::load_metrics_token(cfg.web_metrics_token_file, &metrics_token, &why) != 0) {
            std::fprintf(stderr, "budyk serve: web.metrics.token_file %s: %s\n",
                         cfg.web_metrics_token_file, why.c_str());
            return 1;
        }
        struct stat st{};
        if (::stat(cfg.web_metrics_token_file, &st) == 0 && (st.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
            std::fprintf(stderr,
                "budyk serve: WARNING: web.metrics.token_file '%s' is open to group or others "
                "(mode %04o); whoever reads it reads /metrics\n",
                cfg.web_metrics_token_file, static_cast<unsigned>(st.st_mode & 07777));
        }
    }
    // budyk speaks plain HTTP. With a password on and a non-loopback
    // listen address, the password and the session cookie cross the
    // network in the clear.
    if (cfg.auth_enabled && std::strncmp(cfg.listen_addr, "127.", 4) != 0) {
        std::fprintf(stderr,
            "budyk serve: WARNING: web.auth is enabled but listen=%s is not loopback; "
            "budyk serves plain HTTP, so the password and the session cookie travel "
            "unencrypted. Bind to 127.0.0.1 and put a TLS reverse proxy in front.\n",
            cfg.listen_addr);
    }
    // Open to the network without a password: said, and so is what
    // web.allowed_hosts adds (a page in a browser on that network could
    // rebind a name of its own to this address and read the API).
    if (!cfg.auth_enabled && std::strncmp(cfg.listen_addr, "127.", 4) != 0) {
        std::fprintf(stderr,
            "budyk serve: WARNING: listen=%s is not loopback and web.auth is off: anyone who "
            "reaches the port reads the API and the stream%s\n", cfg.listen_addr,
            cfg.web_allowed_hosts.empty()
                ? ", and so can a page in their browser under a name of its own (DNS "
                  "rebinding; web.allowed_hosts limits the names)" : "");
    }

    if (::pipe2(g_wake_pipe, O_NONBLOCK | O_CLOEXEC) != 0) {
        // Not fatal: without it a new client waits for the current sleep
        // to end before the level steps up to L3.
        std::fprintf(stderr,
            "budyk serve: wake pipe unavailable (%s); clients will "
            "switch the level to L3 on the next tick\n", std::strerror(errno));
        g_wake_pipe[0] = g_wake_pipe[1] = -1;
    }

    // Create data_dir if it is missing (one level, mode 0750 as the rc.d
    // script does), so a manual `budyk serve` on a fresh host works; a
    // missing parent is an error that names it (the example config's
    // /var/db/budyk on a Linux host without /var/db was reported as
    // "cannot lock budyk.lock: No such file or directory").
    {
        struct stat st{};
        if (::stat(cfg.data_dir, &st) != 0 && errno == ENOENT) {
            if (::mkdir(cfg.data_dir, 0750) == 0) {
                std::fprintf(stderr, "budyk serve: created data_dir '%s'\n", cfg.data_dir);
            } else if (errno == ENOENT) {
                std::fprintf(stderr,
                    "budyk serve: cannot create data_dir '%s': its parent directory does not "
                    "exist (create it, or set data_dir to one that does)\n", cfg.data_dir);
                return 1;
            } else {
                std::fprintf(stderr, "budyk serve: cannot create data_dir '%s': %s\n",
                             cfg.data_dir, std::strerror(errno));
                return 1;
            }
        } else if (::stat(cfg.data_dir, &st) == 0 && !S_ISDIR(st.st_mode)) {
            std::fprintf(stderr, "budyk serve: data_dir '%s' is not a directory\n",
                         cfg.data_dir);
            return 1;
        }
    }

    // One daemon per data_dir (two would interleave records in the same
    // rings). The descriptor stays open, and the lock held, until exit.
    {
        std::string holder;
        const int lock_fd = budyk::lock_data_dir(cfg.data_dir, &holder);
        if (lock_fd == -EWOULDBLOCK) {
            std::fprintf(stderr,
                "budyk serve: data_dir '%s' is in use by another budyk (pid %s, "
                "see %s/budyk.lock)\n",
                cfg.data_dir, holder.empty() ? "?" : holder.c_str(), cfg.data_dir);
            return 1;
        }
        if (lock_fd < 0) {
            std::fprintf(stderr, "budyk serve: cannot lock '%s/budyk.lock': %s\n",
                         cfg.data_dir, std::strerror(-lock_fd));
            return 1;
        }
    }

    budyk::TierManager tm;
    std::vector<budyk::LevelRingSpec> level_rings;
    level_rings.reserve(cfg.scheduler.custom_levels.size());
    for (const auto& lv : cfg.scheduler.custom_levels) {
        level_rings.push_back(budyk::LevelRingSpec{lv.id, lv.name, lv.storage_mb});
    }
    if (tm.init(cfg.data_dir,
                cfg.tier1_max_mb, cfg.tier2_max_mb, cfg.tier3_max_mb,
                level_rings) != 0) {
        // Which ring and why: a missing or unwritable data_dir, or a ring
        // whose size no longer matches its storage_mb / tierN_max_mb.
        std::fprintf(stderr,
            "budyk serve: TierManager.init('%s') failed: %s\n",
            cfg.data_dir, tm.last_error().c_str());
        return 1;
    }
    for (const auto& c : tm.converted()) {
        std::fprintf(stderr,
            "budyk serve: %s: converted from %u-byte records (an older budyk) to %zu: "
            "%llu record(s) kept, %llu dropped\n",
            c.ring.c_str(), c.from_record_size, budyk::record_size_for_sample(),
            static_cast<unsigned long long>(c.kept), static_cast<unsigned long long>(c.dropped));
        if (c.dir_sync_errno != 0) {
            std::fprintf(stderr,
                "budyk serve: WARNING: %s: syncing data_dir after the conversion failed: %s "
                "(a power loss could bring back the old ring)\n",
                c.ring.c_str(), std::strerror(c.dir_sync_errno));
        }
    }
    for (const auto& r : tm.recovered()) {
        std::fprintf(stderr,
            "budyk serve: %s: %llu record(s) written before a crash and not yet "
            "indexed, now counted in\n",
            r.ring.c_str(), static_cast<unsigned long long>(r.records));
    }
    // The per-entity history (each core, disk, interface, filesystem, the
    // top processes): its two rings beside tier2 and tier3.
    budyk::DetailStore ds;
    if (ds.init(cfg.data_dir, cfg.tier2_detail_max_mb, cfg.tier3_detail_max_mb) != 0) {
        std::fprintf(stderr, "budyk serve: the detail history in '%s' cannot be opened: %s\n",
                     cfg.data_dir, ds.last_error().c_str());
        tm.close();
        return 1;
    }
    for (const auto& r : ds.recovered()) {
        std::fprintf(stderr,
            "budyk serve: %s: %llu record(s) written before a crash and not yet "
            "indexed, now counted in\n",
            r.ring.c_str(), static_cast<unsigned long long>(r.records));
    }
    if (!ds.has(budyk::Level::L2) && !ds.has(budyk::Level::L1)) {
        std::fprintf(stderr, "budyk serve: the detail history is off "
                             "(storage.tier2_detail_max_mb and tier3_detail_max_mb are 0)\n");
    }
    for (const auto& lv : cfg.scheduler.custom_levels) {
        std::fprintf(stderr,
            "budyk serve: level '%s' (id %u): every %d ms, priority %d%s%s\n",
            lv.name.c_str(), static_cast<unsigned>(lv.id), lv.interval_ms,
            lv.priority, lv.when.empty() ? "" : ", when: ",
            lv.when.c_str());
    }

    budyk::HotBuffer hot(static_cast<size_t>(cfg.hot_buffer_capacity));
    // hot is read by the HTTP thread (/api/samples) and written by this
    // collector thread; HotBuffer itself isn't synchronised, so wrap
    // both sides in a mutex. Single-admin traffic + one push per tick
    // means contention is essentially zero.
    std::mutex hot_mtx;
    // The newest sample's per-entity detail as JSON, for the WebSocket
    // frame and /api/samples. Written by this thread under hot_mtx.
    std::string latest_detail;
    // The latest alerts, for /api/alerts; under hot_mtx too.
    std::deque<budyk::AlertEvent> recent_alerts;
    // Each group's and list's newest reading, for /metrics; under
    // hot_mtx too.
    budyk::MetricsSnapshot metrics_snap;

    std::unique_ptr<budyk::GpuReader>   gpu;
    std::unique_ptr<budyk::ZpoolReader> zpool;
    {
        uint32_t lists  = cfg.scheduler.l1_metrics.detail | cfg.scheduler.l2_metrics.detail |
                          cfg.scheduler.l3_metrics.detail;
        uint32_t groups = cfg.scheduler.l1_metrics.groups | cfg.scheduler.l2_metrics.groups |
                          cfg.scheduler.l3_metrics.groups;
        for (const budyk::CustomLevel& lv : cfg.scheduler.custom_levels) {
            lists  |= lv.metrics.detail;
            groups |= lv.metrics.groups;
        }
        if ((lists & budyk::kDetailJails) == 0) budyk::stop_jail_traffic(&collect_ctx);
        if (cfg.gpu_enabled && (groups & budyk::kGroupGpu) == 0) {
            std::fprintf(stderr, "budyk serve: collection.gpu is on, but no level's metrics have gpu: "
                                 "the GPUs are not read\n");
        } else if (cfg.gpu_enabled) {
            gpu.reset(new budyk::GpuReader(cfg.gpu_nvidia_smi, cfg.gpu_interval_sec));
            if (const int rc = gpu->start(); rc != 0) {
                std::fprintf(stderr, "budyk serve: cannot start the thread that reads the GPUs: %s; "
                                     "they are not read\n", std::strerror(-rc));
                gpu.reset();
            } else {
                std::fprintf(stderr, "budyk serve: the GPUs are read by %s, every %d s at most\n",
                             cfg.gpu_nvidia_smi, cfg.gpu_interval_sec);
            }
        }
        collect_ctx.gpu = gpu.get();
        if (cfg.zpool_enabled && (groups & budyk::kGroupZpool) == 0) {
            std::fprintf(stderr, "budyk serve: collection.zpool is on, but no level's metrics have "
                                 "zpool: the pools are not read by it\n");
        } else if (cfg.zpool_enabled) {
            const char* zfs = cfg.zpool_datasets ? cfg.zfs_path : "";
            zpool.reset(new budyk::ZpoolReader(cfg.zpool_path, zfs,
                                               cfg.zpool_interval_sec));
            if (const int rc = zpool->start(); rc != 0) {
                std::fprintf(stderr, "budyk serve: cannot start the thread that runs zpool: %s; "
                                     "no zpool group\n", std::strerror(-rc));
                zpool.reset();
            } else {
                std::fprintf(stderr, "budyk serve: the ZFS pools are read by %s%s%s, every %d s at most\n",
                             cfg.zpool_path, *zfs != '\0' ? " and the datasets by " : "", zfs,
                             cfg.zpool_interval_sec);
            }
        }
        collect_ctx.zpool = zpool.get();
    }

    budyk::Scheduler sched(cfg.scheduler);

    // While L3 or a custom level collects, the L2 and L1 rings still get
    // one folded record per their interval (spec §3.4.1).
    constexpr uint64_t kNsPerMs = 1000000;
    tm.set_fold_windows(
        static_cast<uint64_t>(sched.interval_ms(budyk::Level::L2)) * kNsPerMs,
        static_cast<uint64_t>(sched.interval_ms(budyk::Level::L1)) * kNsPerMs);
    ds.set_fold_windows(
        static_cast<uint64_t>(sched.interval_ms(budyk::Level::L2)) * kNsPerMs,
        static_cast<uint64_t>(sched.interval_ms(budyk::Level::L1)) * kNsPerMs);

    budyk::LuaEngine engine;

    // Both initial setup and SIGHUP reload do the same dance: init the
    // engine, apply exec/freeze gates + allowlists, load rules (yaml or
    // lua by extension), optionally register alert channels, then
    // optionally restore per-rule state from `restore_path` so cooldowns
    // survive. Factored into a lambda so the reload path can't drift away
    // from initial setup. Returns the engine.init rc (0 on success).
    //
    // register_channels MUST be false on reload: the AlertDispatcher is a
    // member of LuaEngine and shutdown() does NOT clear it, so the
    // channels registered at startup are still live after the swap. Alert
    // channels are config-level (not reloadable) anyway — re-adding them
    // would append duplicates (add_channel has no dedup), firing every
    // alert N+1 times after N reloads.
    // The rules file into `e`, by extension: .yaml / .yml goes through
    // the simple-YAML transpiler first, anything else is fed to Lua
    // verbatim (the transpiler emits regular watch() calls, so the engine
    // sees no difference downstream). 0, or nonzero with the reason in
    // *err. No rules file (or none readable) is no rules: 0, and said so
    // (the FreeBSD port and the Docker image put the rules where the
    // config did not look, and the daemon ran without any, in silence).
    // On a reload a file that is not there, or cannot be read, is a load
    // that failed, and the rules stay (a deploy's `mv rules.lua
    // rules.lua.bak` followed by a HUP, a mount briefly gone, a chmod
    // mistake dropped every rule in silence); at start it is no rules.
    // The file is read once, whole (a regular file only: a FIFO held the
    // daemon until something wrote to it, a directory named rules.yaml
    // was read as a file of 2^63 bytes and the daemon aborted), and the
    // text read is what is loaded: a reload read it twice, once for the
    // check and once for the engine, and a file replaced in between was
    // loaded unchecked.
    struct RulesSource {
        std::string text;
        bool        is_yaml = false;
        bool        none    = true;         // no rules file: no rules
    };
    auto read_rules = [&cfg](RulesSource* rs, std::string* err, bool reload) -> int {
        rs->none = true;
        if (cfg.rules_path[0] == '\0') {
            std::fprintf(stderr, "budyk serve: rules.path is empty; running without rules\n");
            return 0;
        }
        std::string why;
        if (budyk::read_text_file(cfg.rules_path, &rs->text, &why) != 0) {
            if (reload) {
                *err = why;
                return -1;
            }
            std::fprintf(stderr, "budyk serve: rules file '%s': %s; running without rules\n",
                         cfg.rules_path, why.c_str());
            return 0;
        }
        const size_t plen = std::strlen(cfg.rules_path);
        rs->is_yaml =                       // any case: rules.YAML was loaded as Lua
            (plen >= 5 && ::strcasecmp(cfg.rules_path + plen - 5, ".yaml") == 0) ||
            (plen >= 4 && ::strcasecmp(cfg.rules_path + plen - 4, ".yml")  == 0);
        rs->none = false;
        return 0;
    };
    auto load_rules_into = [&cfg](budyk::LuaEngine& e, const RulesSource& rs,
                                  std::string* err) -> int {
        if (rs.none) return 0;
        int rc = 0;
        if (rs.is_yaml) {
            std::string lua_src;
            if (budyk::yaml_rules_to_lua(rs.text, &lua_src, err) != 0) {
                rc = -1;                       // *err: which rule and what
            } else {
                const std::string chunk = std::string("=") + cfg.rules_path + " (generated Lua)";
                if ((rc = e.load_buffer(lua_src, chunk.c_str())) != 0) *err = e.last_error();
            }
        } else {
            const std::string chunk = std::string("@") + cfg.rules_path;
            if ((rc = e.load_buffer(rs.text, chunk.c_str())) != 0) *err = e.last_error();
        }
        return rc;
    };
    // init() and what the config says of limits and gates.
    auto init_engine = [&cfg](budyk::LuaEngine& e) -> int {
        if (e.init(cfg.rules_enable_exec) != 0) return -1;
        // A SIGTERM ends an inline exec() (wait = true) and the tick's
        // rules after it: two rules waiting on hung commands held the
        // shutdown for 120 s, past systemd's 90, and the SIGKILL lost
        // the rule state and the open fold windows.
        e.set_stop_flag(&g_stop);
        e.set_limits(static_cast<uint64_t>(cfg.rules_instruction_limit),
                     static_cast<size_t>(cfg.rules_memory_mb) << 20);
        if (!cfg.rules_exec_allow.empty()) e.set_exec_allowlist(cfg.rules_exec_allow);
        e.set_freeze_enabled(cfg.rules_enable_freeze);
        if (!cfg.rules_freeze_allow.empty()) e.set_freeze_allowlist(cfg.rules_freeze_allow);
        // The names escalate() accepts: here, for the probe engine of a
        // reload too (it knew none, so a file with escalate("L3") at file
        // scope loaded at start and was refused at every SIGHUP).
        std::vector<std::string> names = {"L1", "L2", "L3"};
        for (const auto& lv : cfg.scheduler.custom_levels) names.push_back(lv.name);
        e.set_level_names(std::move(names));
        return 0;
    };
    // This host's name: in /api/health, and in the alerts of the channels
    // that say where one came from (a webhook's, PagerDuty's).
    std::string hostname;
    {
        char name[256] = "";
        if (::gethostname(name, sizeof(name) - 1) == 0) hostname = name;
    }
    // `checked`: the rules text a reload's probe loaded, else the file is
    // read here (at start).
    auto setup_engine = [&](const char* restore_path, bool register_channels,
                            const RulesSource* checked) -> int {
        if (init_engine(engine) != 0) return -1;
        {
            // The custom levels' `when` conditions. Re-applied on reload:
            // shutdown() drops them.
            for (const auto& lv : cfg.scheduler.custom_levels) {
                if (lv.when.empty()) continue;
                if (engine.add_level_condition(lv.id, lv.when) != 0) {
                    std::fprintf(stderr,
                        "budyk serve: level '%s': 'when' doesn't compile: %s; "
                        "the level can still be entered with escalate()\n",
                        lv.name.c_str(), engine.last_error().c_str());
                }
            }
        }
        {
            std::string err;
            RulesSource fresh;
            if (checked == nullptr) read_rules(&fresh, &err, /*reload=*/false);
            if (load_rules_into(engine, checked != nullptr ? *checked : fresh, &err) != 0) {
                // Loading stops at the first error; rules defined above it
                // stay registered, so report how many are actually active.
                std::fprintf(stderr,
                    "budyk serve: rules file '%s' failed to load: %s "
                    "(%d rule(s) before the error remain active)\n",
                    cfg.rules_path, err.c_str(), engine.rule_count());
            }
        }
        // Restore per-rule cooldown / fire counters. Must come after
        // load_file/load_string (matches saved entries to rules by name).
        if (restore_path != nullptr) {
            engine.load_state(restore_path);
        }
        // Register configured alert channels so rules can call
        // alert(name, severity, message) and reach them. Startup only —
        // see register_channels note above: the dispatcher survives the
        // reload swap, so re-adding here would duplicate every channel.
        if (register_channels) {
            engine.alerts().set_host(hostname);
            for (const auto& src : cfg.alert_channels) {
                budyk::AlertChannel ch;
                ch.name  = src.name;
                ch.type  = src.type;
                ch.url   = src.url;
                ch.topic = src.topic;
                ch.token = src.token;
                ch.from  = src.from;
                engine.alerts().add_channel(std::move(ch));
            }
        }
        return 0;
    };

    // Initial: derive state_path now; restore on init.
    std::string state_path;
    if (cfg.rules_persist_state) {
        state_path = cfg.rules_state_path[0] != '\0'
                   ? std::string(cfg.rules_state_path)
                   : std::string(cfg.data_dir) + "/rule_state.tsv";
    }
    if (setup_engine(state_path.empty() ? nullptr : state_path.c_str(),
                     /*register_channels=*/true, /*checked=*/nullptr) != 0) {
        std::fprintf(stderr, "budyk serve: LuaEngine.init failed\n");
        tm.close();
        ds.close();
        return 1;
    }
    if (!cfg.alert_channels.empty()) {
        std::fprintf(stderr,
            "budyk serve: registered %zu alert channel(s)\n",
            cfg.alert_channels.size());
    }

    // SIGHUP reload: persist current cooldowns to a transient file,
    // shutdown the engine, set it up again, restore from that file.
    // Cooldowns / fire_count survive even when rules.persist_state is
    // disabled — the transient file lives only across the swap.
    auto reload_rules = [&]() {
        // The new file is loaded into a scratch engine first: one with an
        // error at rule 200 of 300 used to replace the working set with
        // the 199 before it. A file that does not load leaves the rules
        // as they are. The text the probe checked is what the engine
        // loads.
        RulesSource rs;
        {
            budyk::LuaEngine probe;
            std::string err;
            int rc = init_engine(probe);
            probe.set_probe(true);              // a check: nothing it loads goes out
            if (rc == 0) rc = read_rules(&rs, &err, /*reload=*/true);
            if (rc == 0) rc = load_rules_into(probe, rs, &err);
            probe.shutdown();
            if (rc != 0) {
                std::fprintf(stderr,
                    "budyk serve: SIGHUP — rules file '%s' failed to load: %s; "
                    "keeping the %d rule(s) loaded before\n",
                    cfg.rules_path, err.empty() ? "engine init failed" : err.c_str(),
                    engine.rule_count());
                return;
            }
        }
        const std::string rp = std::string(cfg.data_dir) + "/.reload.tsv";
        // If the snapshot can't be written (disk full, bad perms) the
        // restore below reads a missing/stale file and silently zeroes
        // every cooldown — warn so an operator can see why rules that
        // were mid-cooldown suddenly re-fire after the reload.
        if (const int rc = engine.save_state(rp.c_str()); rc != 0) {
            std::fprintf(stderr,
                "budyk serve: SIGHUP — could not snapshot rule state to '%s': %s; "
                "cooldowns may reset\n", rp.c_str(), std::strerror(-rc));
        }
        engine.shutdown();
        if (setup_engine(rp.c_str(), /*register_channels=*/false, &rs) != 0) {
            std::fprintf(stderr,
                "budyk serve: SIGHUP — engine re-init failed; daemon is now ruleless\n");
        } else {
            std::fprintf(stderr,
                "budyk serve: SIGHUP — rules reloaded (%d rule(s))\n",
                engine.rule_count());
        }
        ::unlink(rp.c_str());
    };

    budyk::HttpServer    http;
    budyk::SessionStore  sessions;       // 24-h default TTL
    // Login throttle. Used only from the HTTP thread (the router), so
    // it needs no lock.
    budyk::LoginLimiter  login_limiter(cfg.auth_max_login_failures,
                                       cfg.auth_login_window_sec);
    budyk::WebSocketHub  ws;

    // Restore logged-in sessions across restarts. The file holds live
    // bearer tokens (mode 0600); load drops any already past their TTL.
    if (cfg.auth_persist_sessions) {
        const std::string session_path =
            std::string(cfg.data_dir) + "/sessions.tsv";
        // The file carries a fingerprint of the password hash: one made
        // under another password is dropped, so a password change ends
        // every session (it ended none, and with the sliding expiration
        // whoever had the old password kept the dashboard for ever).
        if (cfg.auth_enabled) sessions.set_credential(cfg.password_hash);
        bool stale = false;
        if (const int rc = sessions.load(session_path.c_str(), &stale); rc != 0) {
            std::fprintf(stderr, "budyk serve: cannot read the sessions from '%s': %s\n",
                         session_path.c_str(), std::strerror(-rc));
        } else if (stale) {
            std::fprintf(stderr,
                "budyk serve: '%s' holds sessions made under another password: dropped, "
                "every dashboard signs in again\n", session_path.c_str());
        }
        sessions.set_persist_path(session_path);   // autosave on mutation
    }


    // The HTTP thread only reads sched's level table (names, intervals,
    // priorities), which is fixed at construction, never its live state.
    RouterDeps deps;
    deps.cfg              = &cfg;
    deps.hot              = &hot;
    deps.hot_mtx          = &hot_mtx;
    deps.latest_detail    = &latest_detail;
    deps.recent_alerts    = &recent_alerts;
    deps.tm               = &tm;
    deps.ds               = &ds;
    deps.sessions         = &sessions;
    deps.limiter          = &login_limiter;
    deps.ws               = &ws;
    deps.sched            = &sched;
    deps.last_poll_ns     = &g_last_poll_ns;
    deps.poller_window_ns = kPollerWindowNs;
    deps.wake             = [] { wake_collection_loop(); };
    deps.version          = version;
    deps.io_timeout_ms    = http.io_timeout_ms();
    http.set_min_send_rate(static_cast<size_t>(cfg.web_min_send_rate_kib) * 1024);
    deps.min_send_rate    = http.min_send_rate();
    deps.metrics          = &metrics_snap;
    deps.metrics_token    = metrics_token;
    {
        int custom_ms = 0;
        for (const budyk::CustomLevel& lv : cfg.scheduler.custom_levels) {
            if (lv.interval_ms > custom_ms) custom_ms = lv.interval_ms;
        }
        deps.metrics_max_age_ns = budyk::metrics_max_age_ns(
            cfg.scheduler.l1_interval_sec, cfg.scheduler.l2_interval_sec,
            cfg.scheduler.l3_interval_sec, custom_ms);
    }
    deps.hostname = hostname;
    // The dashboard's rule suggestions: `budyk suggest-rules --json`, this
    // binary, with this config (by its full path).
    std::unique_ptr<budyk::RuleSuggester> suggester;
    {
        int exe_err = 0;
        const std::string exe = budyk::self_exe_path(&exe_err);
        if (exe.empty()) {
            std::fprintf(stderr,
                "budyk serve: the dashboard's rule suggestions are off: cannot find budyk's "
                "own program: %s\n", std::strerror(exe_err));
        } else {
            char real[PATH_MAX];
            const char* config_full = ::realpath(config_path, real) != nullptr ? real : config_path;
            suggester.reset(new budyk::RuleSuggester(exe, config_full));
            deps.suggester = suggester.get();
        }
    }
    const HttpHandler router = make_router(deps);
    // A listen address that cannot be bound (not an IPv4 address, a port
    // in use) is not the end: the rules and the alerts still run, and the
    // started line says there is no dashboard (it said "listen=...:0").
    bool http_up = true;
    if (const int hrc = http.start(cfg.listen_addr, cfg.listen_port, router); hrc != 0) {
        http_up = false;
        std::fprintf(stderr,
            "budyk serve: HttpServer.start(%s:%d) failed: %s%s%s — continuing without HTTP "
            "(no dashboard, no TUI, no API; listen takes an IPv4 address)\n",
            cfg.listen_addr, cfg.listen_port, budyk::HttpServer::describe(hrc),
            http.last_errno() != 0 ? ": " : "",
            http.last_errno() != 0 ? std::strerror(http.last_errno()) : "");
    }

    if (http_up) {
        std::fprintf(stderr,
            "budyk serve: started (config=%s, data_dir=%s, rules=%d, listen=%s:%d)\n",
            config_path, cfg.data_dir, engine.rule_count(),
            cfg.listen_addr, http.bound_port());
    } else {
        std::fprintf(stderr,
            "budyk serve: started (config=%s, data_dir=%s, rules=%d, no HTTP)\n",
            config_path, cfg.data_dir, engine.rule_count());
    }
    if (sched.mode() == budyk::CollectionMode::Always) {
        std::fprintf(stderr, "budyk serve: collection.mode always: collecting at L3 all the time\n");
    } else if (sched.mode() == budyk::CollectionMode::OnDemand) {
        std::fprintf(stderr,
            "budyk serve: collection.mode on-demand: collecting only while a client is "
            "connected; nothing is written to the rings\n");
    }

    // File watcher — init once before the loop, add every configured
    // path. Init failures (kernel unable to allocate inotify/kqueue)
    // disable the feature for this run; per-path add failures are
    // logged and the rest of the list still gets wired up.
    budyk::FileWatcher    file_watcher;
    budyk::FileWatchState file_state;
    bool                  fw_active = false;
    if (cfg.file_watch_enabled && !cfg.file_watch_paths.empty()) {
        if (const int irc = file_watcher.init(); irc != 0) {
            std::fprintf(stderr,
                "budyk serve: the file watcher cannot start: %s; file_watch disabled\n",
                std::strerror(-irc));
        } else {
            fw_active = true;
            for (const auto& p : cfg.file_watch_paths) {
                const int rc = file_watcher.add(p);
                if (rc < 0) {
                    std::fprintf(stderr,
                        "budyk serve: cannot watch '%s': %s\n",
                        p.c_str(), std::strerror(-rc));
                } else {
                    file_state.watched.push_back(p);
                }
            }
            // The paths not there yet are watched too, as they appear: the
            // count left them out.
            std::fprintf(stderr,
                "budyk serve: file_watch active on %zu path(s), %zu not there yet\n",
                file_watcher.count(), file_watcher.pending());
            engine.set_file_state(file_state);
        }
    }

    // Flush rule state to disk every 60s as crash insurance (graceful
    // shutdown also saves below). A crash loses at most 60s of cooldown
    // decrement — acceptable, and erring toward "still in cooldown".
    time_t next_state_save = ::time(nullptr) + 60;
    // Drop expired web sessions on the same cadence. verify() and
    // create() also purge, but a quiet daemon sees neither for hours,
    // and the table (and sessions.tsv) would hold every past login.
    time_t next_session_purge = next_state_save;
    int    state_save_rc      = 0;   // the last save's: a failure is logged once
    auto housekeeping = [&] {
        const time_t now = ::time(nullptr);
        if (cfg.rules_persist_state && now >= next_state_save) {
            const int rc = engine.save_state(state_path.c_str());
            if (rc != 0 && rc != state_save_rc) {
                std::fprintf(stderr, "budyk serve: cannot save the rule state to '%s': %s\n",
                             state_path.c_str(), std::strerror(-rc));
            }
            state_save_rc   = rc;
            next_state_save = now + 60;
        }
        if (now >= next_session_purge) {
            sessions.purge_expired();
            next_session_purge = now + 60;
        }
    };

    // hot_buffer.warm_grace: empty the hot buffer once no client has been
    // connected for this long (see WarmGrace).
    budyk::WarmGrace warm(static_cast<uint64_t>(cfg.hot_buffer_warm_grace) * kNsPerSec);

    // Hold time per custom level id, and a reusable list of the levels
    // whose `when` holds on the current sample.
    uint64_t level_hold_ns[budyk::kMaxLevelId + 1] = {};
    for (const auto& lv : cfg.scheduler.custom_levels) {
        level_hold_ns[lv.id] = static_cast<uint64_t>(lv.hold_sec) * kNsPerSec;
    }
    std::vector<uint8_t> level_hits;
    bool escalated = false;   // a sustained anomaly holds L3 (logged on change)
    // The level the loop last slept at: the next tick collects its
    // metric set (or that of a level selected since, if higher).
    budyk::Level slept_at = budyk::Level::L1;
    const bool on_demand = sched.mode() == budyk::CollectionMode::OnDemand;
    std::string store_error;   // the last failed store's, until one succeeds
    std::string detail_error;  // the same, of the detail history

    // The file watcher drained into the engine, and the sample told what
    // it saw: on a collecting tick with that tick's sample, and on an
    // idle tick (on-demand mode without a client) with a sample of the
    // file_watch group alone, so a watched file's change is reported
    // when it happens, not when a dashboard next connects (the inotify
    // queue filled meanwhile, and every path read as changed).
    // apply() always clears the tampered set first, so a tick with zero
    // events drops `files[p].tampered` back to false (one-shot).
    auto drain_file_watch = [&](budyk::Sample* sp) {
        std::vector<budyk::FileChangeEvent> events;
        const int n = file_watcher.poll(/*timeout_ms=*/0, &events);
        if (n < 0) {
            std::fprintf(stderr,
                "budyk serve: file_watcher.poll failed: %s\n", std::strerror(-n));
        }
        file_state.apply(events);
        engine.set_file_state(file_state);
        sp->file_watch.events_this_tick =
            static_cast<uint32_t>(file_state.tampered_this_tick.size());
        sp->file_watch.watched_count = static_cast<uint32_t>(file_watcher.count());
        sp->file_watch.present = true;
        sp->groups |= budyk::kGroupFileWatch;
    };
    // What the rules asked for: a level from escalate(), and the alerts,
    // which go to the dashboards as they happen (spec §3.6.4) and stay
    // for /api/alerts.
    std::set<std::string> escalations_refused;   // each logged once
    auto publish_rule_results = [&] {
        for (const auto& e : engine.take_escalations()) {
            const uint64_t from = now_realtime_ns();
            if (!sched.request_by_name(e.level, from + static_cast<uint64_t>(e.seconds) * kNsPerSec,
                                       from) &&
                escalations_refused.insert(e.level).second) {
                std::fprintf(stderr, "budyk serve: escalate('%s'): the scheduler has no such "
                                     "level; nothing escalated\n", e.level.c_str());
            }
        }
        if (std::vector<budyk::AlertEvent> fired = engine.take_alerts(); !fired.empty()) {
            {
                std::lock_guard<std::mutex> g(hot_mtx);
                for (auto& a : fired) recent_alerts.push_back(a);
                while (recent_alerts.size() > budyk::kRecentAlerts) recent_alerts.pop_front();
            }
            if (ws.size() > 0) {
                ws.broadcast(budyk::alerts_to_json(fired.data(), fired.size(),
                                                   budyk::kMaxAlertsFrameBytes));
            }
        }
    };

    // A watched file changed between two ticks: the watcher drained, and
    // the rules on the files run on a sample of the file_watch group
    // alone (eval_files(): no cooldown counts down, the other rules are
    // left as they were), with the uptime of the last collected sample
    // carried on. Nothing is collected or stored: the change ended the
    // sleep as a client's wake does, and the loop collected and stored a
    // sample (a busy watched file put L1 at 4 Hz: a year of history gone
    // in hours, a 5 h cooldown in 15 s). True when a rule's escalate()
    // raised the level above `at` to one that collects: collect now.
    double   uptime_s         = 0;   // the last collected sample's, at:
    uint64_t uptime_at_ns     = 0;
    uint32_t files_since_tick = 0;   // paths changed in the passes since the last tick
    auto files_pass = [&](budyk::Level at) -> bool {
        budyk::Sample fs{};
        fs.timestamp_nanos = now_realtime_ns();
        if (uptime_at_ns != 0 && fs.timestamp_nanos > uptime_at_ns) {
            fs.uptime_seconds = uptime_s + static_cast<double>(fs.timestamp_nanos - uptime_at_ns) / 1e9;
        }
        drain_file_watch(&fs);
        if (fs.file_watch.events_this_tick == 0) return false;   // another entry of a directory
        files_since_tick += fs.file_watch.events_this_tick;
        engine.eval_files(fs);
        publish_rule_results();
        const budyk::Level raised = sched.higher(at, sched.select(now_realtime_ns()));
        return raised != at && sched.collects(raised);
    };

    uint64_t prev_wall_ns = 0, prev_mono_ns = 0;   // the last collecting tick's clocks
    // The sleep wakes on the watcher's descriptor too: a watched file's
    // change was seen at the next tick, in on-demand mode up to the L1
    // interval later with no client.
    const int watch_fd = fw_active ? file_watcher.fd() : -1;
    // A tick longer than its level's interval is said, when it starts
    // and when it stops: the period is the tick's length then, the
    // rates are over it, and the log said nothing (a CI host ticked a
    // 100 ms level at 2 Hz for a minute, with nothing to tell why).
    bool slow_ticks = false;
    while (!g_stop) {
        // SIGHUP latched in the handler — process it at a clean tick
        // boundary so an in-flight eval_tick / store can't race with
        // engine.shutdown(). One signal per cycle is plenty.
        if (g_reload) {
            g_reload = 0;
            reload_rules();
        }

        budyk::Sample s{};
        s.timestamp_nanos = now_realtime_ns();
        // The sleep ends the level's interval after this, the tick's
        // start: slept whole after the tick, it put the tick's length
        // on every period (a 50 ms tick made L3 0.95 Hz).
        const uint64_t tick_mono_ns = now_monotonic_ns();

        // Clients that hold the level at L3: every open WebSocket (the
        // dashboard) plus one for a recent /api/samples poller (the TUI).
        // service() first: it answers pings and drops clients that have
        // closed or stopped reading, so a vanished dashboard releases
        // L3 on this tick rather than when a send finally fails. A
        // client whose session ended (logout, expiry) goes too: the
        // upgrade checked it once, and the stream used to outlive it.
        {
            ws.service();
            if (cfg.auth_enabled) {
                ws.drop_sessions([&sessions](const std::string& t) { return sessions.verify(t); });
            }
            int clients = static_cast<int>(ws.size());
            const uint64_t last_poll = g_last_poll_ns.load();
            if (last_poll != 0 && s.timestamp_nanos >= last_poll &&
                s.timestamp_nanos - last_poll < kPollerWindowNs) {
                ++clients;
            }
            sched.set_client_count(clients);
            // A fast level without a client (an escalation, escalate(), a
            // custom level) fills the buffer as a session does: its burst
            // is emptied after the grace too.
            const bool fast = slept_at != budyk::Level::L1 && slept_at != budyk::Level::L2;
            if (warm.should_reset(clients, s.timestamp_nanos, fast)) {
                std::lock_guard<std::mutex> g(hot_mtx);
                hot.reset();
            }
        }

        // Collect what the level slept at reads, or the level a client or
        // a request has raised it to since (the scheduler can only tell
        // a threshold from the sample itself, so that one waits a tick).
        // In on-demand mode L1 and L2 collect nothing: sleep on.
        const budyk::Level collect_at =
            sched.higher(slept_at, sched.select(s.timestamp_nanos));
        if (!sched.collects(collect_at)) {
            housekeeping();
            slept_at = collect_at;
            // A tick that reads nothing ends the run of reads: the first
            // read after it is a baseline, not a rate over the idle gap
            // (on-demand mode showed 70 % CPU on an idle box, the busy
            // minutes before a client came back).
            collect_ctx.last_groups = 0;
            collect_ctx.last_detail = 0;
            if (gpu) gpu->expect(0);
            if (zpool) zpool->expect(0);
            const int idle_ms = warm.cap_sleep_ms(sched.interval_ms(collect_at), now_realtime_ns(),
                                                  kMinWakeGapMs);
            // The watched files are read on this tick too, and on each
            // change before the next. A rule's escalate() there filed a
            // request the sleep knew nothing of: the loop slept the L1
            // interval and found it expired (a `{ alert, escalate }` on a
            // tampered file collected nothing); it collects at once.
            //
            // Cooldowns count a tick as a collecting one does (the passes on
            // the files between ticks do not). An escalate() off the files
            // leads straight to a collecting tick, which counts them itself;
            // this idle tick counts only when its interval passes with no
            // escalation, so the two no longer spend a tick of every rule's
            // cooldown together.
            bool idled = true;
            if (fw_active && files_pass(collect_at)) idled = false;
            while (idled && !g_stop) {
                const Wake w = interruptible_sleep(
                    budyk::sleep_left_ms(idle_ms, now_monotonic_ns() - tick_mono_ns),
                    reload_rules, watch_fd);
                if (w != Wake::Files) break;                          // timed out or a reload
                if (files_pass(collect_at)) { idled = false; break; }  // escalated: collecting tick counts
            }
            if (idled) engine.count_down_cooldowns();
            continue;
        }
        collect_ctx.mono_now_ns = now_monotonic_ns();
        // The scheduler's timers are on the wall clock (the samples'): a
        // step forward since the last collecting tick (the wall interval
        // over a second longer than the monotonic one: NTP at boot on a
        // host with no RTC, a VM resumed) moves them forward as far, or
        // the jump counted as time an anomaly held (a two-tick anomaly
        // escalated to L3 at once, "held for 300 s").
        if (prev_mono_ns != 0 && collect_ctx.mono_now_ns > prev_mono_ns &&
            s.timestamp_nanos > prev_wall_ns) {
            const uint64_t mono_dt = collect_ctx.mono_now_ns - prev_mono_ns;
            const uint64_t wall_dt = s.timestamp_nanos - prev_wall_ns;
            if (wall_dt > mono_dt && wall_dt - mono_dt > 1000000000ULL) {
                sched.clock_stepped_forward(wall_dt - mono_dt);
            }
        }
        prev_mono_ns = collect_ctx.mono_now_ns;
        prev_wall_ns = s.timestamp_nanos;
        collect_one(&s, &collect_ctx, sched.metrics(collect_at));
        const uint64_t collected_mono_ns = now_monotonic_ns();

        // File-watch drain — non-blocking poll so the tick cadence is
        // unchanged. Done before tm.store/hot.push so the persisted +
        // broadcast sample carries this tick's counts, the changes the
        // rules saw between the ticks with them.
        if (fw_active) {
            drain_file_watch(&s);
            s.file_watch.events_this_tick += files_since_tick;
            files_since_tick = 0;
        }
        if ((s.groups & budyk::kGroupUptime) != 0) {
            uptime_s     = s.uptime_seconds;
            uptime_at_ns = s.timestamp_nanos;
        }

        // Custom levels whose `when` holds on this sample stay requested
        // for their hold time (0 = this tick only).
        engine.eval_level_conditions(s, &level_hits, collect_ctx.detail.get());
        for (uint8_t id : level_hits) {
            sched.request(static_cast<budyk::Level>(id),
                          s.timestamp_nanos + level_hold_ns[id], s.timestamp_nanos);
        }
        s.level = sched.tick(s);
        if (sched.escalated() != escalated) {
            escalated = sched.escalated();
            if (escalated) {
                std::fprintf(stderr,
                    "budyk serve: anomaly held for %d s (load 1m %.2f, cpu %.1f%%, "
                    "swap %.1f%%): collecting at L3 until it clears\n",
                    cfg.scheduler.escalate_after_sec, s.load.avg_1m,
                    s.cpu.total_percent, s.swap.used_percent);
            } else {
                std::fprintf(stderr,
                    "budyk serve: anomaly gone for %d s: escalation to L3 ended\n",
                    cfg.scheduler.grace_period_sec);
            }
        }
        // on-demand: the hot buffer only. A store that fails (a full
        // disk) is logged when it starts and when it stops: the history
        // used to stop without a word.
        // Per ring: one written once an L2 interval failed at each and read
        // as storing again on the ticks between, while another succeeded.
        if (!on_demand) {
            tm.store(s);
            if (!tm.store_error().empty() && tm.store_error() != store_error) {
                store_error = tm.store_error();
                std::fprintf(stderr, "budyk serve: storing a sample failed: %s\n",
                             store_error.c_str());
            } else if (tm.store_error().empty() && !store_error.empty()) {
                std::fprintf(stderr, "budyk serve: storing samples again\n");
                store_error.clear();
            }
            // The lists this tick collected, as the totals: stored at L2
            // and L1, folded at a finer level.
            ds.store(s, *collect_ctx.detail);
            if (!ds.store_error().empty() && ds.store_error() != detail_error) {
                detail_error = ds.store_error();
                std::fprintf(stderr, "budyk serve: storing the detail history failed: %s\n",
                             detail_error.c_str());
            } else if (ds.store_error().empty() && !detail_error.empty()) {
                std::fprintf(stderr, "budyk serve: storing the detail history again\n");
                detail_error.clear();
            }
        }
        {
            std::string detail = budyk::detail_to_json(*collect_ctx.detail);
            std::lock_guard<std::mutex> g(hot_mtx);
            hot.push(s);
            latest_detail.swap(detail);
            metrics_snap.update(s, collect_ctx.detail.get());
        }

        engine.eval_tick(s, collect_ctx.detail.get());
        publish_rule_results();

        housekeeping();

        // Push the freshly-collected sample to every connected WS client.
        // Failed sends are evicted by the hub itself. Nothing to build
        // when nobody is connected, which is the usual state at L1.
        if (ws.size() > 0) ws.broadcast(budyk::samples_to_json(&s, 1, &latest_detail));

        // Re-select after the rules ran, so an escalate() takes effect for
        // this sleep, not only from the next tick. The sample's own level
        // holds until the next tick re-checks its condition.
        const budyk::Level next = sched.higher(s.level, sched.select(now_realtime_ns()));
        slept_at = next;
        // Wake for the warm-grace reset too, or an L1 sleep of minutes
        // would leave stale samples for the next client's catch-up; no
        // sooner than kMinWakeGapMs after this tick (a reset due moments
        // after it made the next tick's rates a few ms wide).
        const int sleep_ms = warm.cap_sleep_ms(
            budyk::sleep_left_ms(sched.interval_ms(next), now_monotonic_ns() - tick_mono_ns),
            now_realtime_ns(), kMinWakeGapMs);
        // nvidia-smi and zpool run before the tick that reads their group,
        // not in it.
        const uint32_t next_groups = sched.metrics(next).groups;
        const uint64_t next_ns = now_monotonic_ns() +
                                 static_cast<uint64_t>(sleep_ms > 0 ? sleep_ms : 0) * kNsPerMs;
        if (gpu)   gpu->expect((next_groups & budyk::kGroupGpu) != 0 ? next_ns : 0);
        if (zpool) zpool->expect((next_groups & budyk::kGroupZpool) != 0 ? next_ns : 0);
        {
            const uint64_t tick_ms    = (now_monotonic_ns() - tick_mono_ns) / 1000000ULL;
            const uint64_t collect_ms = (collected_mono_ns - collect_ctx.mono_now_ns) / 1000000ULL;
            const bool slow = tick_ms > static_cast<uint64_t>(sched.interval_ms(next));
            if (slow != slow_ticks) {
                slow_ticks = slow;
                if (slow) {
                    std::fprintf(stderr,
                        "budyk serve: a tick took %llu ms (collecting %llu ms, the rest the "
                        "store, the rules and the clients), longer than the level's interval "
                        "(%s: %d ms): the period is the tick's length until it is not\n",
                        static_cast<unsigned long long>(tick_ms),
                        static_cast<unsigned long long>(collect_ms),
                        sched.level_name(next), sched.interval_ms(next));
                } else {
                    std::fprintf(stderr, "budyk serve: ticks within the level's interval again\n");
                }
            }
        }
        // A watched file's change on the way is not the next tick: the
        // rules on the files run, and the sleep goes on to the interval.
        for (int left = sleep_ms; !g_stop; ) {
            const Wake w = interruptible_sleep(left, reload_rules, watch_fd);
            if (w != Wake::Files || files_pass(slept_at)) break;
            left = warm.cap_sleep_ms(
                budyk::sleep_left_ms(sched.interval_ms(slept_at), now_monotonic_ns() - tick_mono_ns),
                now_realtime_ns(), kMinWakeGapMs);
            if (left <= 0) break;
        }
    }

    std::fprintf(stderr, "budyk serve: shutting down\n");
    // Final flush so a graceful stop captures the exact cooldown state.
    if (cfg.rules_persist_state) {
        if (const int rc = engine.save_state(state_path.c_str()); rc != 0) {
            std::fprintf(stderr, "budyk serve: cannot save the rule state to '%s': %s\n",
                         state_path.c_str(), std::strerror(-rc));
        }
    }
    http.stop();
    ws.close_all();
    if (suggester) suggester->stop();   // a run under way: its child killed
    if (gpu) gpu->stop(budyk::GpuReader::kDefaultGraceMs);
    if (zpool) zpool->stop(budyk::ZpoolReader::kDefaultGraceMs);
    // Queued alerts get a few seconds to go out and a running exec()
    // child a moment to finish; then the rest is cancelled, so a stuck
    // channel or command cannot hold the stop.
    engine.alerts().stop(5000);
    engine.exec_worker().stop(2000);
    engine.shutdown();
    tm.close();
    ds.close();   // with the open fold windows
    return 0;
}

} // namespace budyk
