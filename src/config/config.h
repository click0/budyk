// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "scheduler/scheduler.h"

#include <string>
#include <vector>

namespace budyk {

struct Config {
    char listen_addr[64] = "127.0.0.1";
    int  listen_port     = 8080;
    char data_dir[256]   = "/var/db/budyk";
    char rules_path[256] = "/usr/local/etc/budyk/rules.lua";

    /// Persist per-rule cooldown / fire counters across restarts so a
    /// bounce doesn't re-fire rules that were mid-cooldown. Empty
    /// state_path ⇒ derive `<data_dir>/rule_state.tsv`.
    bool rules_persist_state    = true;
    char rules_state_path[256]  = "";

    SchedulerConfig scheduler;
    /// collection.host_root: where the host's root directory is mounted
    /// when budyk runs in a container (the compose file: /host). The
    /// filesystems are then the host's (budyk_linux_set_host_root());
    /// empty, budyk's own mounts. Linux only.
    char host_root[256] = "";
    /// collection.gpu: the NVIDIA GPUs, read by running nvidia-smi(1)
    /// (GpuReader), a path or a name looked up in PATH, no more often than
    /// every gpu_interval_sec. Off, the gpu group says present false.
    int  gpu_interval_sec    = 5;
    char gpu_nvidia_smi[256] = "nvidia-smi";
    bool gpu_enabled         = false;
    /// collection.zpool: the ZFS pools' space and their vdevs' I/O, read
    /// by running zpool(8) (ZpoolReader), a path or a name looked up in
    /// PATH, no more often than every zpool_interval_sec. Off, the zpool
    /// group says present false. The datasets' space comes from zfs(8) in
    /// the same run, unless zpool_datasets is false.
    bool zpool_enabled       = false;
    bool zpool_datasets      = true;
    int  zpool_interval_sec  = 30;
    char zpool_path[256]     = "zpool";
    char zfs_path[256]       = "zfs";

    bool  auth_enabled        = false;
    char  password_hash[256]  = "";
    /// Persist web sessions to `<data_dir>/sessions.tsv` (mode 0600) so a
    /// daemon restart doesn't log everyone out. Set false for RAM-only.
    bool  auth_persist_sessions = true;
    /// Login throttle (LoginLimiter): after this many failed attempts
    /// from one address within the window, further attempts from it get
    /// 429 until the window ends.
    int   auth_max_login_failures = 5;
    int   auth_login_window_sec   = 60;
    /// web.allowed_hosts: names, besides an IP address, localhost and
    /// this host's name, that a request's Host (and each entry of its
    /// X-Forwarded-Host) may carry while budyk listens on loopback
    /// without a password, or on any address once the list is set (DNS
    /// rebinding, src/daemon/router.cpp). Case does not matter; no port.
    std::vector<std::string> web_allowed_hosts;
    /// web.trusted_proxies: the addresses of reverse proxies whose
    /// X-Forwarded-For names the client (its last entry): the login
    /// throttle counts that address, not the proxy's, which every client
    /// behind it shared. IP addresses only, as the peer is written.
    std::vector<std::string> web_trusted_proxies;
    /// web.min_send_rate: KiB/s a client must take a response at, past
    /// the I/O timeout, or it is cut off (the one HTTP thread serves one
    /// connection at a time). The 7-day history (1000 points, about a
    /// megabyte) needs a link of about 1 Mbit/s at the default.
    int   web_min_send_rate_kib  = 256;
    /// web.metrics.token_file: a file holding the token a scraper of
    /// `/metrics` sends (Authorization: Bearer). Empty: /metrics is open
    /// where the API is (no password), refused with a password on.
    char  web_metrics_token_file[512] = "";

    int   tier1_max_mb           = 250;
    int   tier2_max_mb           = 150;
    int   tier3_max_mb           = 50;
    /// storage.tier2_detail_max_mb, tier3_detail_max_mb: the rings of the
    /// per-entity history (DetailStore: each core, disk, interface,
    /// filesystem and the top processes) at the L2 and L1 cadence; 0
    /// leaves the ring out.
    int   tier2_detail_max_mb    = 100;
    int   tier3_detail_max_mb    = 50;

    int   hot_buffer_capacity    = 300;
    int   hot_buffer_warm_grace  = 60;

    bool                     rules_enable_exec = false;
    /// Absolute paths that `exec()` is permitted to launch. Empty = any
    /// absolute path allowed (still subject to path-traversal guard).
    std::vector<std::string> rules_exec_allow;

    /// Execution limits for the Lua engine (rules.limits): VM
    /// instructions per call into Lua, and the memory the whole state
    /// may hold. See LuaEngine::set_limits.
    int                      rules_instruction_limit = 1000000;
    int                      rules_memory_mb         = 16;

    bool                     rules_enable_freeze = false;
    /// Process names (kernel `comm`) that freeze()/unfreeze() are
    /// allowed to signal. Empty = no name-based gate (the engine-wide
    /// enabled flag still applies).
    std::vector<std::string> rules_freeze_allow;

    /// File watcher — paths the daemon should keep tabs on. Each path
    /// is fed into a single FileWatcher; events surface as the `files`
    /// Lua global with per-path .modifies / .deletes / .tampered.
    bool                     file_watch_enabled = false;
    std::vector<std::string> file_watch_paths;

    /// Alert channels — POD mirror of rules::AlertChannel. Kept here to
    /// avoid pulling budyk_config into budyk_rules' dep graph. main.cpp
    /// copies the fields into a rules::AlertChannel for each entry.
    struct AlertChannelConfig {
        std::string name;
        std::string type;     ///< ntfy / discord / telegram / smtp / twilio / slack / webhook / pagerduty
        std::string url;
        std::string topic;
        std::string token;
        std::string from;
    };
    std::vector<AlertChannelConfig> alert_channels;
};

/// What an alert channel lacks to send anything, or null when it has
/// what its type needs: ntfy `url` and `topic`, discord `url`, telegram
/// `token` (or a `url` that replaces the Bot API's) and `topic` (the
/// chat id), smtp `url`, `from` and `topic`, twilio `url`, `token`,
/// `from` and `topic`, slack and webhook `url`, pagerduty `token` (the
/// routing key); an unknown type lacks a type. The loader leaves
/// such a channel out and says so; the dispatcher asks the same.
const char* alert_channel_missing(const Config::AlertChannelConfig& ch);

/// Load a YAML config into `out`, starting from defaults. Missing
/// keys leave defaults in place, and so does an empty file. Returns 0 on
/// success, negative on I/O or parse error.
/// `error`, when given, gets the reason for a non-zero return: the
/// strerror of a failed open, or the parser's reason with its line and
/// column. A setting that does not read (a value of the wrong kind, an
/// unknown key) is not an error: it is reported on stderr under its full
/// name and the default kept. A key given twice is reported, and the
/// first one read.
int config_load        (const char* path, Config* out, std::string* error = nullptr);
/// config_load() on YAML text instead of a file.
int config_load_string (const char* yaml, Config* out, std::string* error = nullptr);

/// The config a command reads without --config:
/// /usr/local/etc/budyk/config.yaml, or on Linux /etc/budyk/config.yaml
/// (where the .deb and the .rpm put it) when only that one is there.
/// `exists` says whether a path is there (access(2) when null).
const char* default_config_path(bool (*exists)(const char* path) = nullptr);

} // namespace budyk
