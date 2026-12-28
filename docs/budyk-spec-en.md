# Technical Specification: budyk — Lightweight FreeBSD Server Monitoring with Adaptive Collection

> **Project name:** budyk (Ukrainian "будик" — alarm clock)
> **License:** BSD-3-Clause
> **Target platform:** FreeBSD 13.x / 14.x / 15.x (amd64, arm64); nice-to-have — NetBSD/OpenBSD/Linux compatibility
> **Language:** C++ (C++17 minimum, C++20 preferred) + C for platform-specific collectors
> **Build system:** CMake 3.22+ (or Meson, to be decided at M0)
> **Form factor:** single repository with modular build + statically linked CLI binary
> **Reference systems:** kula, Netdata, btop, Glances, sysstat/sar, atop, RRDtool

---

## 0. Positioning

### 0.1. What We Are Building
An original project (BSD-3-Clause) — a self-contained monitoring daemon for FreeBSD servers. Single binary, no external dependencies, no database. The key differentiator from existing tools is an **adaptive collection model** (§3.4): the system truly sleeps when not needed and instantly wakes up when it is.

### 0.2. What This Is Not
This is not a port, fork, or derivative work of any specific project. Ideas and approaches are borrowed from multiple systems (see Appendix A); the implementation is entirely from scratch.

### 0.3. Reference Systems
Each solves part of the problem; none solves all of it:

| System | What we take | What we skip |
|--------|-------------|-------------|
| **kula** (Go, AGPL-3.0) | Ring-buffer tier architecture, embedded SPA, single-binary design, `Sample` struct as the contract between collector and storage | Always-on 1 Hz (wasteful), JSON codec (slow), `/proc` coupling |
| **Netdata** (C, GPL-3.0) | Tier storage architecture, ML anomaly detection (concept), parent-child streaming | Heavy footprint (~200 MB RSS), cloud dependency, always-on |
| **btop / htop** (C++/C) | On-demand model (collect only while running), minimal footprint | No history, no web UI, no daemon |
| **Glances** (Python) | REST API + WebSocket stream, cross-platform, psutil abstraction | Python overhead, no on-disk persistence |
| **sysstat/sar** (C) | Binary metric storage format, cron-based heartbeat, post-mortem replay | Fixed interval, no web UI, no real-time |
| **atop** (C) | Post-mortem replay of binary logs, full system snapshot | Heavy snapshots, fixed interval |
| **RRDtool** (C) | Ring-buffer tier pioneer, predictable disk usage, consolidation functions | Outdated API, separate daemon |

---

## 1. Phase 1 — Reference System Study

### 1.1. What to Extract from Each Reference System
For kula (closest in scope) — deep per-module analysis. For the rest — targeted study of specific subsystems.

**From kula** (`github.com/c0m4r/kula`, Go, AGPL-3.0):

- **`internal/collector/`**
  - List of all `/proc/*` and `/sys/*` paths read (grep for `os.Open`, `os.ReadFile`).
  - Format of each input file (columns, units, deltas vs absolute values).
  - Aggregation algorithm: how per-core deltas are computed, how disk `%util` is calculated, how TCP counters are aggregated.
  - Sampling frequency, jitter compensation, gap handling.
  - `Sample` struct definition (`collector/types.go`) — the contract between collectors and storage.

- **`internal/storage/`**
  - Exact on-disk ring-buffer file format: header, record, tail, endianness.
  - Codec (`codec.go`) — JSON or binary? If JSON — it is a CPU bottleneck at 1 Hz; our project should use `msgpack` or a custom binary format.
  - Rotation logic: what is written to the header, how the write-cursor is tracked, how crash-recovery works.
  - Aggregation algorithm Tier 1 → Tier 2 → Tier 3: which fields are averaged, which use last-value, which use max/min.
  - Default sizes: 250 / 150 / 50 MB → estimate how many records this holds and how many hours/days of history.

- **`internal/web/`**
  - Complete REST endpoint registry (method, path, query/body, response format).
  - WebSocket protocol: frame format, heartbeat, backpressure, broadcast hub.
  - Auth flow: cookie issuance, sliding expiration, at-rest session persistence, Argon2id parameters (m, t, p).
  - SPA embedding: `//go:embed static/*` → C/C++ equivalent via `xxd -i` or `incbin`.

- **`internal/tui/`**
  - Screens, navigation, which metrics are displayed.
  - TUI refresh rate and how it subscribes to the collector.

- **`cmd/kula/main.go`**
  - Subcommands: `serve`, `tui`, `hash-password`, ... — collect the full list and describe each as a CLI contract.

- **`config.example.yaml`**
  - Full config schema with types, defaults, env-override rules (`KULA_*`).

**From Netdata** (targeted):
- `dbengine` tier architecture — how 3-tier storage is organized, how aggregation works, which consolidation functions.
- ML anomaly detection — which algorithms (k-means at edge), which features, overhead.

**From sysstat/sar** (targeted):
- Binary `sa*` file format — how metrics are encoded, headers, endianness.
- Which sysctl/procfs values `sadc` collects and how it aggregates.

**From atop** (targeted):
- Binary log format, replay mechanism, how "time travel" across snapshots works.

### 1.2. Phase 1 Deliverable
`docs/reference-study/` — a set of markdown files, one per system, plus:
- `data-contract.md` — Sample struct and its evolution through tiers
- `storage-format.md` — byte-level ring-buffer format
- `http-api.md` — OpenAPI spec (YAML)
- `ws-protocol.md` — frame description
- `config-schema.md` — JSON Schema for config

---

## 2. Phase 2 — Linux → FreeBSD Data Source Mapping

This is the critical phase. FreeBSD has **no** `/proc` by default and will **never** have an equivalent `/sys`. We need an abstraction — an abstract class `MetricSource` (C++) or vtable interface (C) — behind which Linux and FreeBSD implementations hide.

### 2.1. Mapping Table (minimum)

| Metric | Linux (source) | FreeBSD (source) | C/C++ API |
|--------|----------------|-------------------|-----------|
| CPU per-core (user/sys/idle/iowait/irq/steal) | `/proc/stat` | `sysctl kern.cp_times` (array `long[CPUSTATES * ncpu]`) | `sysctlbyname(3)` |
| Load average | `/proc/loadavg` | `sysctl vm.loadavg` or `getloadavg(3)` | `getloadavg(3)` — POSIX |
| Memory | `/proc/meminfo` | `sysctl vm.stats.vm.*`, `hw.physmem`, `hw.pagesize` | `sysctlbyname(3)` |
| Swap | `/proc/swaps` + `/proc/meminfo` | `kvm_getswapinfo(3)` or `sysctl vm.swap_info` | `<kvm.h>` + `-lkvm` |
| Uptime | `/proc/uptime` | `sysctl kern.boottime` + `CLOCK_MONOTONIC` | `clock_gettime(2)` — POSIX |
| Hostname | `/proc/sys/kernel/hostname` | `gethostname(3)` | `gethostname(3)` — POSIX |
| Entropy | `/proc/sys/kernel/random/entropy_avail` | Not directly exposed on FreeBSD — either omit or use `kern.random.*` (different semantics) | `sysctlbyname(3)` |
| Clock sync | `/proc/sys/kernel/...`, NTP-check | `ntp_gettime(2)` / `ntp_adjtime(2)` (`struct ntptimeval`) | `<sys/timex.h>` |
| Network per-interface | `/proc/net/dev` | `getifaddrs(3)` + `struct if_data` (via `AF_LINK` address) | `getifaddrs(3)`, `<net/if.h>` |
| TCP/UDP/ICMP counters | `/proc/net/snmp`, `netstat -s` | `sysctl net.inet.{tcp,udp,ip,icmp}.stats` (returns `struct *stat`) | `sysctlbyname(3)` + `<netinet/tcp_var.h>` etc. |
| Sockets (established/...) | `/proc/net/tcp[6]` | `sysctl net.inet.tcp.pcblist` + `xtcpcb` | `sysctlbyname(3)` + `<netinet/tcp_var.h>` |
| Disk I/O per-device | `/proc/diskstats` | `devstat(3)` API (`devstat_getdevs`, `devstat_compute_statistics`) | `<devstat.h>` + `-ldevstat` |
| Filesystem usage | `/proc/mounts` + `statfs` | `getmntinfo(3)` + `struct statfs` | `getmntinfo(3)` — BSD |
| Inode usage | `statfs.f_files/f_ffree` | `statfs.f_files/f_ffree` (identical) | ditto |
| Processes by state | `/proc/*/stat` scan | `sysctl kern.proc.all` → array of `struct kinfo_proc`, field `ki_stat` | `sysctlbyname(3)` + `<sys/user.h>` |
| Threads total | `/proc/*/status` | `kinfo_proc.ki_numthreads` | ditto |
| Self metrics (CPU%, RSS) | `/proc/self/stat`, `/proc/self/status` | `kinfo_getproc(getpid())` from `libutil` | `<libutil.h>` + `-lutil` |
| cgroup limits and use (as implemented: the `cgroup` group) | `/proc/self/cgroup` + `/proc/self/mountinfo`, then v2's `memory.max`, `memory.current`, `memory.stat`, `memory.events`, `cpu.max`, `cpu.stat`, `cpuset.cpus.effective`, or v1's memory, cpu, cpuacct and cpuset hierarchies | none (no cgroups; rctl(8) limits are not read) | file reads |
| ZFS: ARC, L2ARC, pools' health, datasets' I/O (as implemented: the `zfs` group, the `zfs.pools` and `zfs.datasets` lists) | `/proc/spl/kstat/zfs/arcstats`; each pool's `/proc/spl/kstat/zfs/<pool>/state`; each dataset's `/proc/spl/kstat/zfs/<pool>/objset-0x<id>` (`dataset_name`, `reads`, `nread`, `writes`, `nwritten`: a mounted filesystem's, a volume's) | `sysctl kstat.zfs.misc.arcstats.*`; each pool's `kstat.zfs.<pool>.misc.state`, found by walking the OIDs (`CTL_SYSCTL_NEXTNOSKIP`: the state is hidden from `sysctl -a`; a dot in a pool's name is `%25` in its node's); each dataset's `kstat.zfs.<pool>.dataset.objset-0x<id>.*` | file reads / `sysctl(3)` |
| ZFS: the pools' space, their vdevs' state, I/O and errors, the datasets' space (as implemented: the `zpool` group, the `zpool.pools`, `zpool.vdevs` and `zpool.datasets` lists; `collection.zpool`, off by default) | `zpool list -H -p`, for each pool `zpool get -H -p ... <pool> all-vdevs` (the vdev properties of OpenZFS 2.2 and later; without them the pools' space alone) and `zfs list -H -p -t filesystem,volume` (`collection.zpool.datasets`; the pools stay when it fails), run by a thread of its own shortly before the tick that reads the group, no more often than `collection.zpool.interval` (30 s). The kernel module has them in no kstat and no sysctl. The I/O is read from the disks and summed up: the kernel's own sums for a mirror or a raidz change at every run | the same program | `fork(2)` / `execvp(3)`, no shell |
| Jails and what their processes use (as implemented: the `jails` group, the `jails.list` list) | none (no jails: present false) | `jail_get(2)` from `lastjid` (jid, `name`, `host.hostname`, `path`, `vnet` where the kernel has VIMAGE; a dying jail left out); `kern.proc.proc`'s `ki_jid`, `ki_runtime` (the CPU % is each process's change since the last read), `ki_rssize`; with RACCT on and budyk root, each jail's usage (`rctl_get_racct(2)`, `jail:<name>:`) and its limits, the lowest amount of its own rules that enforce, per jail (one `rctl_get_rules(2)`, `jail:`); with budyk root, a VNET jail's network traffic, its interfaces' counters summed by a process that attaches to the jail for each read (`jail_attach(2)`) | `jail_get(2)` / `sysctlbyname(3)` / `rctl_get_racct(2)` / `getifaddrs(3)` |
| Temperature/thermal | `/sys/class/thermal/*` | `sysctl dev.cpu.N.temperature`, `hw.acpi.thermal.*` | `sysctlbyname(3)` |
| GPU NVIDIA (as implemented: the `gpu` group, the `gpu.devices` list; `collection.gpu`, off by default) | the driver's `nvidia-smi --query-gpu=... --format=csv,noheader,nounits`, run by a thread of its own shortly before the tick that reads the group, no more often than `collection.gpu.interval` (5 s); not NVML, which a static binary cannot load | the same program, from the driver's port | `fork(2)` / `execvp(3)`, no shell |

### 2.2. Phase 2 Deliverable
`docs/platform-mapping.md` + prototype module `collector_freebsd.c` with stubs for all functions returning `ENOSYS`. This allows upper layers to be developed in parallel.

---

## 3. Phase 3 — Architecture (C/C++)

### 3.1. Project Layout (as implemented)

The layout first proposed here was replaced as the code grew. This is the
tree as built; `CLAUDE.md` in the repository keeps a file-level map.

```
budyk/
├── CMakeLists.txt          # top level; the platform is CMAKE_SYSTEM_NAME (host or toolchain)
├── cmake/
│   ├── platform.cmake      # BUDYK_FREEBSD / BUDYK_LINUX, warnings, static linking
│   ├── docs.cmake          # the `docs` target: Doxygen over the headers in src/
│   └── toolchains/         # cross-compiling for FreeBSD on Linux: freebsd-sysroot.sh,
│                           # freebsd-{amd64,aarch64}.cmake
├── src/
│   ├── core/               # Sample, codec, metric_set, json_text, endian.h, clock.h (C++, no I/O)
│   ├── util/               # the data_dir lock, private temp files, libyaml DOM lookups
│   ├── collector/          # platform metric collection (plain C)
│   │   ├── freebsd/        # sysctl, devstat, kvm, getifaddrs
│   │   └── linux/          # /proc, /sys parsers
│   ├── scheduler/          # L1↔L2↔L3 (+ custom levels) tick scheduler, anomaly detection
│   ├── hot_buffer/         # in-memory ring for WS catch-up (RAM-only)
│   ├── storage/            # ring files (mmap'd header, pwrite, CRC32C), TierManager,
│   │                       # TierAggregator (the L2/L1 folds), ring_check (fsck, recovery)
│   ├── rules/              # Lua 5.4 engine, sandbox, bindings, alerts, exec, freeze, Worker,
│   │                       # lua_pattern.c (Lua's own string patterns, step-counted)
│   ├── security/           # file watcher (inotify / kqueue) feeding the `files` Lua global
│   ├── ai/                 # rule suggestions (Tier A: local stats; Tier B: LLM via curl)
│   ├── web/                # HTTP/1.1 + WebSocket server, auth (Argon2id), sessions,
│   │                       # login throttle, JSON, the SPA (a string literal in spa.cpp)
│   ├── tui/                # ncurses terminal UI
│   ├── config/             # YAML config loader (libyaml)
│   ├── daemon/             # serve.cpp (loop, signals, reload, shutdown), router.cpp
│   │                       # (HTTP routes), collect.cpp (C collectors → Sample)
│   ├── cli/                # one-shot commands: hash-password, suggest-rules, watch-files, tui, fsck
│   └── main.cpp            # dispatch only
├── rules/                  # examples.lua, freebsd-defaults.lua
├── tests/
│   ├── unit/               # one assert()-based executable per module (ctest)
│   ├── smoke/              # daemon-level scripts: serve, crash, fsck, upgrade, resources, ...
│   └── fuzz/               # libFuzzer targets, their seeds (ctest), run.sh
├── addons/
│   ├── freebsd/            # the port, rc.d script, test-port.sh
│   ├── linux/              # systemd unit, the .deb and .rpm (mkpkg.sh, test-packages.sh)
│   └── docker/
├── docs/                   # this specification (en/uk), budyk.8
└── config.example.yaml
```

### 3.2. Key Dependencies (as implemented)

| Subsystem | As built | The plan proposed |
|-----------|----------|-------------------|
| Event loop | none: a main thread, an HTTP thread and Worker threads (§3.3) | libuv, raw `kqueue`/`epoll` |
| HTTP + WebSocket | hand-written HTTP/1.1 and RFC 6455 server, `src/web` | mongoose, libwebsockets |
| YAML config | **libyaml** (C) | libyaml or yaml-cpp |
| JSON | hand-written writer and a small key reader (`src/web/json.cpp`, `src/core/json_text.cpp`) | cJSON, nlohmann/json |
| Binary codec (storage) | own versioned little-endian codec (`src/core/codec.cpp`, version 13); older rings are converted on start | msgpack-c or custom |
| Argon2 | **libargon2** | libargon2 |
| Rule engine | **Lua 5.4** | Lua 5.4 |
| TUI | **ncurses**, the wide library (ncursesw) | ncurses or notcurses |
| CLI parsing | hand-written dispatch (`src/main.cpp`, `src/cli/`) | getopt_long, argtable3 |
| Logging | stderr, collected by rc.d, systemd or Docker | syslog(3) |
| CRC32C | table-driven, computed at compile time (`src/storage/codec.cpp`) | SSE4.2, zlib |
| SPA embedding | a C++ raw string literal in `src/web/spa.cpp` | xxd, incbin |
| Alert delivery | `curl(1)` run as a child from a Worker thread (ntfy, Discord, Telegram, SMTP, Twilio, Slack, a webhook, PagerDuty) | — |
| Testing | `assert()`-based executables under ctest, `tests/smoke/` scripts, libFuzzer targets in `tests/fuzz/` | cmocka, Google Test |

**What the binary links:** libyaml, Lua 5.4, libargon2 and ncursesw, plus
libdevstat and libkvm (and libelf for a static link) on FreeBSD; with
`STATIC_LINK=ON`, the default, all of them go into the one binary.

### 3.3. Key Architectural Invariants (as implemented)

1. **Separation of concerns**: `core/` — pure structs and the codec, no I/O. Collectors are plain C; the platform is chosen at configure time from `CMAKE_SYSTEM_NAME`, and code branches only on `BUDYK_FREEBSD` / `BUDYK_LINUX`.
2. **No `MetricSource` in the collection path.** `collect_one()` calls the C collectors directly and leaves out the ones a level's `MetricSet` does not ask for. `MetricSource` and `create_collector()` are kept, unused, for a later milestone.
3. **Storage knows nothing about the collector** — accepts a `Sample` and writes bytes. The format is our own, binary, little-endian and versioned (§3.5).
4. **WS hub — non-blocking client fds, slow consumers dropped.** A send takes what the socket holds and the rest waits for the next tick; a client more than 1 MiB behind is dropped. The main thread services the hub once per tick (what is owed, at most 4 KiB read per client, pings, close frames, hung-up clients); at most 64 clients.
5. **Config is immutable after startup.** `SIGHUP` reloads the rules file only, into a scratch engine first: one that does not load leaves the rules as they were.
6. **No event loop; the collector tick is never blocked.** The main thread runs the tick (collect → store → hot buffer → rules → WebSocket broadcast) and sleeps in `poll()` on a wake pipe until the next one. The HTTP thread is one blocking accept-handle-close loop, every connection bounded by a timeout and a minimum send rate. Slow work (alert delivery, `exec()`) goes to Worker threads with bounded queues of 256 jobs.
7. **No C++ exceptions, no RTTI** (`-fno-exceptions -fno-rtti`). Errors are return codes: `-errno`, or small negative ordinals with a `describe()` that names the reason.
8. **Static linking by default** (`STATIC_LINK=ON`) — a single binary with no runtime dependencies.

### 3.4. Adaptive Collection Model

Most monitoring tools (kula, Netdata, Prometheus node_exporter, Telegraf, collectd) use an **always-on** model: collecting every second regardless of whether anyone is watching the dashboard. This is wasteful — per Netdata issue #238 and similar discussions, a monitoring daemon burns 2–5% CPU 99.99% of the time for nothing.

Our project implements a **3-level adaptive model + a separate hot buffer**.

#### 3.4.1. Three Collector Levels (nested matryoshka)

```
                  ┌─────────────────────────────────────────────┐
                  │  L3 — ACTIVE (1 Hz, full metric set)        │
                  │  Trigger: WS client connected OR             │
                  │           escalation from L2 (anomaly > N m) │
                  │  ┌─────────────────────────────────────────┐ │
                  │  │  L2 — WATCHFUL (15–60s, extended set)   │ │
                  │  │  Trigger: L1 detected anomaly OR         │ │
                  │  │           config: l2_always_on: true      │ │
                  │  │  ┌─────────────────────────────────────┐ │ │
                  │  │  │  L1 — HEARTBEAT (5 min, minimum)    │ │ │
                  │  │  │  Always running. Load, CPU%,         │ │ │
                  │  │  │  mem total, swap, uptime.            │ │ │
                  │  │  │  ~1 sysctl call, ~200 B to disk.    │ │ │
                  │  │  └─────────────────────────────────────┘ │ │
                  │  └─────────────────────────────────────────┘ │
                  └─────────────────────────────────────────────┘
```

**L1 — Heartbeat (always active).** One tick every 5 minutes. Minimum set: load average, total CPU%, total memory, swap, uptime. One `sysctl` call, ~200 bytes written to disk. Per day — 288 records × 200 B ≈ 56 KB (vs ~165 MB/day for always-on monitoring at Tier 1). Purpose: know the machine is alive; coarse picture over weeks. (As implemented: L1 reads what `collection.l1.metrics` names, `standard` by default: every group, the per-entity lists left out, in one 542-byte record, about 152 KB a day; `minimal` is the five groups above. On FreeBSD a group is a few `sysctl` calls, not one.)

**L2 — Watchful (conditional).** Tick every 15–60 seconds (configurable). Extended set: per-core CPU, per-interface net, per-device disk I/O, TCP counters, process counts. Activated by: (a) L1 detecting an anomaly (load/CPU/swap above threshold), (b) config `l2_always_on: true`. De-escalation — with 5-minute hysteresis after normalization.

**L3 — Active (client or alert).** 1 Hz, full set including thermal, entropy, clock sync, self-metrics. Activated by: WS client or TUI connection, or escalation from L2 (anomaly persisting > N minutes). De-escalation — grace period of 30–60 seconds after the last client disconnects.

**Nesting:** when L3 is active, L2 and L1 do not launch separate collections — the L3 tick contains all data. The aggregator periodically folds L3 samples into records for the L2 ring (every 15–60s) and L1 ring (every 5 min).

**Scheduler:** the central point — tick scheduler, governed by three inputs:
1. `atomic_int` — active WS/TUI subscriber count
2. `enum anomaly_state { NORMAL, ELEVATED, CRITICAL }` — anomaly-check result from the last L1 tick
3. Current level

Escalation — instant (next tick). De-escalation — with hysteresis (protection against oscillation on unstable WS connections or browser F5).

#### 3.4.2. Hot Buffer (separate entity, RAM-only)

The hot buffer **is not part of the tier storage pyramid**. It is an in-memory circular buffer of fixed size (300 records = 5 minutes at 1 Hz, ~600 KB RAM), existing solely to serve WebSocket streams.

Lifecycle:
- On WS client connect: client receives a dump of current hot buffer contents (catch-up — charts are not empty), then subscribes to broadcast.
- Hot buffer **never writes to disk**. Data is ephemeral.
- Hot buffer and Tier 1 ring file are fed from **one collector tick** — one collect → two consumers (storage + hot buffer).
- Grace period: after the last client leaves, hot buffer remains "warm" for 60 seconds (the next client instantly sees 5 minutes of charts). After grace — reset.

#### 3.4.3. Consequences for Storage

Data density in ring files is **non-uniform over time**: periods of 1-second resolution alternate with 5-minute gaps. This is a fundamental difference from always-on monitors (constant density).

Consequences:
1. Each record carries an **absolute timestamp** (not a delta).
2. Each record carries a **level marker** (L1/L2/L3) — the frontend knows how to interpolate and where to draw "low-resolution zones."
3. Tier 1 → Tier 2 aggregation works with irregular samples: "all records within a 1-minute window, however many there are."
4. The `/api/history` API returns data with resolution zone markers.

#### 3.4.4. Configuration (as implemented)

```yaml
collection:
  mode: adaptive          # always | adaptive | on-demand
  l1:
    interval: 300s        # heartbeat
    metrics: standard     # every group; minimal = cpu, mem, swap, load, uptime
  l2:
    interval: 30s
    always_on: false       # true = L2 always runs
    escalation_thresholds:
      load_1m: 4.0
      cpu_percent: 85
      swap_used_percent: 50
    hysteresis: 300s       # 5 min before de-escalation
    escalate_after: 300s   # an anomaly held this long switches L3 on; 0 = never
    metrics: full
  l3:
    interval: 1s
    metrics: full
    grace_period: 60s      # after last client disconnects
  hot_buffer:
    capacity: 300          # records (= 5 min at 1 Hz)
    warm_grace: 60s        # how long to keep after clients leave
  levels:                  # custom levels beside L1/L2/L3 (at most 16)
    - name: burst
      interval: 0.5
      priority: 40         # L1 = 0, L2 = 20, L3 = 30; the highest active wins
      when: "cpu.total_percent > 95"
      hold: 120
```

Durations take a unit or none (300, 300s, 5m, 1h, 1d); the defaults are those shown. `metrics` is `minimal`, `standard`, `full` or a list of groups and lists (`[standard, cpu.cores]`); the default is `standard` at L1 and `full` elsewhere. In `always` mode — behavior identical to kula/Netdata (L3 always). In `on-demand` mode — L1 disabled, L2 disabled, collection only on client connect (hot buffer only, ring-buffer not used). `config.example.yaml` has every key with its explanation.

#### 3.4.5. Resource Comparison

| Scenario | always-on (kula/Netdata) | Our project (adaptive) |
|----------|--------------------------|------------------------|
| Idle, 0 clients, 24h | 86,400 records, ~165 MB disk, CPU ~2% | 288 records (L1), ~56 KB disk, CPU ≈ 0% |
| 1 client, 1 hour | 3,600 records, ~7 MB | 3,600 records (L3) + 288 (L1), ~7 MB |
| Idle, 0 clients, 30 days | ~4.8 GB Tier 1 (ring overwritten) | ~1.6 MB (L1) |

### 3.5. Storage Format (as implemented)

All fields little-endian.

```
[ File header 64 B ]
  +0   magic:       "BDYKRB\0\x01"     8 B
  +8   version:     u32                 format version, 1
  +12  tier:        u8                  1|2|3; 0x80 for a custom level's ring;
                                        0x42, 0x43 for the detail rings
  +13  _pad:        u8[3]
  +16  record_size: u32                 fixed size of a record
  +20  capacity:    u64                 number of slots
  +28  write_idx:   u64                 records written (see below)
  +36  step_back:   u64                 newest record stamped before the one ahead of it, 0 if none
  +44  _reserved:   u8[20]

[ Record 0 ] [ Record 1 ] ... [ Record N-1 ]

Record (14-byte header + payload):
  timestamp_nanos: u64                  absolute (not a delta)
  level:           u8                   1=L1, 2=L2, 3=L3, 4..19 custom levels in config order
  flags:           u8                   bit 0: folded (§3.4.1); padding, always 0, before 0.7.0
  crc32c:          u32                  covers everything but these four bytes
  payload:         u8[record_size - 14] the Sample, own codec (§3.2)
```

A record is written with `pwrite(2)` at its slot, and `write_idx` is
advanced only after the `pwrite`. The header is `mmap`'d, but its
`write_idx` field sits at +28 and is not 8-byte aligned: an atomic there
faults on arm64 (SIGBUS). So the index is a `std::atomic` in `RingFile`,
which the writer copies into the header after each `pwrite`. A new ring's
header goes in with `pwrite` before the file is mapped (a store through
the mapping into a sparse file's hole is SIGBUS on a full disk). On start
a record that reached its slot but not the index is counted in, so a
crash loses no stored record; a ring of an older codec version is
converted on start. `step_back` is the logical index of the newest
record whose timestamp is earlier than that of the record written
before it (a clock step back, or a previous lap's records left under
the index by a power loss); the writer keeps it, and an open for
writing also looks over the newest 1024 records for one (a ring an
older budyk wrote leaves the field 0). While it is at or below the
oldest live record, the ring is in time order and a query finds the
end of its window by a binary search; otherwise it walks from the
newest record.

The per-entity detail (each core, disk, interface, filesystem, ZFS pool,
dataset and vdev, jail, GPU and the top processes, §2.1) has two rings of its own beside `tier2.ring` and
`tier3.ring`: `tier2-detail.ring` (tier 0x42) at the L2 cadence and
`tier3-detail.ring` (0x43) at the L1 cadence, `storage.tier2_detail_max_mb`
(100) and `tier3_detail_max_mb` (50), 0 leaving the ring out. A tick of
L2 or L1 stores the lists its metric set collects (L1's `standard` has
none, so an idle host writes no detail); the ticks of L3 and the custom
levels, and L2's into the L1 ring, are folded per interval as the totals
are (§3.4.1): per entity the mean of the rates and percentages, the
fullest a filesystem was, the worst state a pool was in (not ONLINE at
any tick: so; DEGRADED giving way to the rest), a dataset's mean I/O, a
jail's mean CPU and RSS and its most processes (its RACCT: the mean of
the rates, `pcpu` and the I/O, the most of the amounts, the last
limits; its network traffic's mean), a GPU's mean utilisation, watts and
fan speed, its highest temperature and most memory used, the space of the
tick a pool was fullest at, a pool's and a vdev's mean I/O, most errors
and worst state, a dataset's space as it was at its fullest, a process's mean CPU and largest RSS, and the top 10 processes by each, as the live list. The header is the same;
the records are 1024 bytes, a tick taking as many as its rows need,
each with the tick's timestamp (a row is never split):

```
Detail record (1024 B):
  timestamp_nanos: u64                  the tick's (a fold: its window's last)
  level:           u8                   2 (tier2-detail) or 1 (tier3-detail)
  flags:           u8                   bit 0: folded
  crc32c:          u32                  covers everything but these four bytes
  version:         u8                   1
  rows:            u16                  in this record
  rows:            { kind u8, length u16, body }, then zeros to the end

  kind 1  core       u32 id; f32 total, user, system, iowait, irq, steal, idle %
  kind 2  disk       str name; u64 read, write B/s; f32 reads/s, writes/s, busy %
  kind 3  interface  str name; u64 rx, tx B/s; f32 rx, tx packets/s,
                     rx, tx errors/s, rx drops/s; u8 up
  kind 4  filesystem str mount point, type, device; u64 total, used, avail
                     bytes; f32 used %; u64 inodes total, used; f32 inodes %
  kind 5  process    i32 pid; str name; u8 state; u32 threads; f32 CPU %;
                     u64 RSS bytes
  kind 6  pool       str name; str state (ONLINE, DEGRADED, ...)
  kind 7  jail       u32 jid; str name, hostname, path; u8 vnet;
                     u32 processes; f32 CPU %; u64 RSS bytes;
                     u8 RACCT, if 1: u64 memoryuse, vmemoryuse,
                     swapuse, maxproc, nthr, openfiles, pcpu, readbps,
                     writebps, readiops, writeiops, then their limits
                     (2^64 - 1: none); u8 network traffic, if 1:
                     u64 rx, tx B/s; f32 rx, tx packets/s
  kind 8  dataset    str name; u64 read, write B/s; f32 reads/s, writes/s
  kind 9  gpu        u32 index; str name, uuid; u8 the values it reports
                     (1 utilisation, 2 memory, 4 temperature, 8 power,
                     16 power limit, 32 fan); f32 utilisation %, °C, W,
                     W limit, fan %; u64 memory total, used bytes
  kind 10 zpool      str name, state; u8 what zpool told (1 space,
                     2 fragmentation, 4 vdevs); u32 disks, those not
                     ONLINE; u64 size, allocated, free bytes;
                     f32 fragmentation %; u64 read, write B/s;
                     f32 reads/s, writes/s; u64 errors
  kind 11 vdev       str pool/vdev, state; u8 depth; u8 leaf; u64 size,
                     allocated bytes; u64 read, write B/s; f32 reads/s,
                     writes/s; u64 read, write, checksum errors
  kind 12 space      str dataset; u8 volume; u64 used, available,
                     referenced, used by snapshots, quota (0: none) bytes
  (str: u8 length, the bytes)
```

A reader skips a kind it does not know and the bytes after the fields it
knows, so a later version adds kinds and appends fields without a new
record size: the pools, the jails, the datasets, the GPUs and what zpool(8) and zfs(8) tell came that way, and a
budyk of before them skips their rows; a jail's row that ends at its RSS
(before RACCT) or after its RACCT (before its traffic) has none of what
came later. `GET /api/detail` serves them (by kind, by an entity's
name, by level or both rings merged as `/api/range?level=all`), and
`budyk fsck` checks them as the other rings.

### 3.6. Rule Engine (Lua-based)

The rule engine embeds Lua 5.4 to evaluate user-defined monitoring rules against each collected `Sample`. Instead of inventing a custom DSL with a bespoke parser, we use a real programming language — one that FreeBSD already ships in its bootloader since 12.0.

#### 3.6.1. Why Lua, Not a Custom DSL

A custom YAML-based condition language (`condition: "> 90"`, `all:`, `any:`, wildcard `*`) requires building a parser, AST evaluator, and combinator logic — roughly 2,000 lines of code that replicate what any scripting language already provides. Lua adds ~200 KB to the binary, embeds via `#include <lua.h>` with ~200 lines of glue code, and gives users full expressiveness: `and`, `or`, loops, functions, math, string operations.

Simple rules remain as readable as monit. Complex rules (computed thresholds, iteration over dynamic device sets, cross-metric correlations) are just Lua — not a limited DSL that needs extensions.

#### 3.6.2. Rule Syntax

```lua
-- rules.lua — simple example, readable without Lua experience

watch("high_cpu", {
  when = function() return cpu.total_percent > 90 end,
  for_ticks = 5,
  severity = "warning",
  action = alert
})

watch("memory_critical", {
  when = function() return mem.available_percent < 5 end,
  for_ticks = 3,
  severity = "critical",
  action = { alert, exec("/usr/local/bin/drop-caches.sh") }
})

-- Computed threshold — impossible in a simple DSL
watch("swap_under_load", {
  when = function()
    return swap.used_percent > 80 and load.avg_1m > cpu.count * 2
  end,
  for_ticks = 3,
  action = { alert, escalate }  -- force L3 collection
})

-- Iterate over interfaces — just a loop, no wildcard DSL
for name, iface in pairs(net.interfaces) do
  watch("errors_" .. name, {
    when = function() return iface.rx_errors_per_sec > 100 end,
    for_ticks = 5,
    action = alert
  })
end
```

(As implemented: the loop above does not load. A rules file runs before the first sample, when every group reads as not collected, so `pairs(net.interfaces)` at file scope stops the load: "net is not collected at this level". The interfaces are iterated inside `when`, each tick, over that tick's list:)

```lua
watch("interface_errors", {
  when = function()
    for name, iface in pairs(net.interfaces) do
      if iface.rx_errors_per_sec > 100 then return true end
    end
    return false
  end,
  for_ticks = 5,
  action = alert
})
```

Optionally, a thin YAML compatibility layer transpiles simple YAML rules into Lua `watch()` calls at load time — for users who prefer YAML for basic cases. Internally, the engine is always Lua.

#### 3.6.3. Sandboxing (as implemented)

Lua rules run in a restricted sandbox:
- Only the `base`, `math`, `string` and `table` libraries are opened; `dofile`, `loadfile`, `load`, `loadstring` and `require` are removed from `base`. No `io`, `os`, `debug` or `package`.
- `exec()` is a C function under our control: gated by `--enable-exec` or `rules.exec.enabled` plus an allowlist, run with a timeout, rlimits and its own process group; `cmake -DENABLE_EXEC=OFF` leaves it out of the binary.
- `Sample` fields are exposed as read-only proxy tables, created once and updated in place.
- Instead of a time limit, every call into Lua is limited to `rules.limits.instructions` (default 1 000 000), counted by a `lua_sethook` count hook, and the whole engine to `rules.limits.memory_mb` (default 16). Library work in C is charged to the instruction count too: string patterns run through a step-counted copy of Lua's matcher (`lua_pattern.c`), and bytes the state allocates count as instructions. Past the limit the hook raises on every instruction, so no `pcall` carries on. A runaway rule gets an error, not the daemon.
- No filesystem access, no network access, no FFI.

#### 3.6.4. Evaluation Pipeline

On each collector tick:

1. **Load** — rule files parsed once at startup (or on `SIGHUP`). Each `watch()` call registers a rule in a C-side rule array. No per-tick parsing.
2. **Bind** — current `Sample` struct fields pushed into Lua global tables (`cpu.total_percent`, `mem.available_percent`, etc.) as read-only values.
3. **Eval** — for each registered rule, call its `when()` function. Boolean result.
4. **Sustain** — increment or reset per-rule counter (C-side, not in Lua). Counter reaches `for_ticks` → fire.
5. **Act** — `alert`: log + WS event. `exec()`: fork+exec, non-blocking, with timeout. `escalate`: signal to scheduler. `log`: structured log entry.
6. **Cooldown** — after firing, rule enters cooldown (configurable, default = `for_ticks * interval`).

Performance budget: 100 rules evaluated per tick within ≤ 1ms. Lua function calls with numeric comparisons are trivially fast.

#### 3.6.5. Rules vs Collection Level

Not all metrics are available at all levels. L1 collects only `load`, `cpu_total`, `mem_total`, `swap`, `uptime`. If a rule's `when()` accesses `disk.sda.util_percent`, that field is `nil` at L1. (As implemented: each level collects what its `collection.<level>.metrics` names, L1 `standard` by default, so there only the per-entity lists such as `disk.devices` are missing. A group or list the sample lacks raises when a rule reads it, and the engine skips the rule for that tick, as for `nil`.)

The engine handles this: if `when()` returns `nil` (because it accessed a nil field and Lua's comparison with nil yields nil/false), the rule is skipped for that tick, and the sustain counter is not reset. Counter survives level transitions: L3 (4/5 hits) → L1 (skipped, stays at 4) → L3 (resumes from 4).

### 3.7. AI-Assisted Rule Generation

The rule engine is useful only if it has good rules. Writing rules requires understanding normal baselines and typical failure patterns — exactly what AI is good at. This section describes an AI layer that **proposes** rules; it never autonomously applies them.

#### 3.7.1. Two Tiers of AI Assistance

**Tier A — Local Heuristics (no external API, always available).**

Built-in statistical analysis of collected history. Runs as a CLI command:

```
$ budyk suggest-rules --window 7d --output suggested-rules.lua
```

How it works:
1. Read Tier 2/Tier 3 ring-buffers for the requested window.
2. For each metric, compute: mean, stddev, p95, p99, min, max over the window (as implemented: each record weighs the time it stands for, so an L2 stretch of 30 s records counts as the time it covers, not ten times that).
3. Apply heuristic templates. Examples: if `cpu.total_percent` p99 is 45% → suggest threshold at 85% (≈ 2× headroom). If `memory.available_percent` ever dropped below 10% → suggest a rule at 8% with severity critical (as implemented: at `max(5, floor(min − 2))`, critical; the templates are CPU, memory, swap, load, disk and network bytes/s, and each disk's `busy_percent` below; a threshold that would land inside the observed range is a comment saying so, not a rule). If `disk.*.util_percent` shows sustained >90% episodes → suggest with the observed duration as `for_ticks` (as implemented: each disk's `disk.devices["<name>"].busy_percent` from the per-disk history of §3.5, each tick weighed by the time it stands for; a stretch above 90% ends at a tick under it, a tick without the disk or a gap in the history, and the rule fires after one L2 tick more than the longest stretch, 10 at least; L1's `standard` set reads no lists, so at L1 the rule is skipped. A disk never busier than 1% gets no rule, one above 90% at p95 or for over 6 hours at a stretch a comment saying so; the 32 busiest disks get a rule, the rest are counted in a comment. The other templates' `for_ticks` is 5, 3 for memory).
4. Output a `suggested-rules.lua` file with `watch()` calls and comments explaining rationale.

This is **not** machine learning. It is arithmetic + templates. It runs locally, does not require network access, and completes in seconds. It is always available even on air-gapped systems.

**Tier B — LLM-Assisted (optional, requires API access).**

For users who want smarter suggestions: send anonymized metric summaries (not raw data) to an LLM API and receive rule suggestions with natural-language explanations.

How it works:
1. User runs: `$ budyk suggest-rules --ai --api-key $KEY`
2. The tool computes the same statistical summary as Tier A.
3. It constructs a prompt: "Here are 7-day metric summaries for a FreeBSD server. Suggest monitoring rules as Lua `watch()` calls. For each rule, explain why." (As implemented: the prompt names the fields a rule may use and asks for Lua only, in a code block, no prose; the window and the OS are not sent, only the sample count, the CPU count and the distributions.)
4. Summary is anonymized: no hostnames, no IPs, no usernames. Only numeric distributions. (As implemented: the disks are named by the kernel's names, `sda`, `nvme0n1`, with their `busy_percent` distributions and stretches above 90%; a name of other characters is left out.)
5. LLM responds with Lua rules + explanations. Lua is a widely known format — LLMs generate it far more reliably than a custom DSL.
6. The tool validates the response (as implemented: it must load in the rules sandbox and define at least one `watch()` rule, or nothing is written; fields and thresholds are not checked beyond that).
7. Output to `suggested-rules.lua` with `-- AI-suggested` markers.

**The user always reviews and approves.** The tool never writes directly to `config.yaml`. The workflow is always: `suggest → review → copy to config → restart/reload`.

#### 3.7.2. AI in the Dashboard

A future version may integrate AI suggestions directly into the SPA dashboard: a "Suggest Rules" button that runs Tier A locally (via API call to the daemon) or Tier B (via browser → LLM API, with user-provided key). Results appear as a diff-style preview: "Add this rule? [Accept] [Modify] [Reject]." This is explicitly out of scope for v1.0 but the architecture should not prevent it.

As implemented (Tier A only): the dashboard's *Rule suggestions* section asks for a window and `POST /api/suggest?window=7d` starts a run; `GET /api/suggest` says how it went (`state`: none, running, done or failed, and the `result` or the `error`). The daemon runs `budyk suggest-rules --json` itself, as a child (its own binary, its config by its full path; one run at a time, at nice 10, 2 minutes at most, killed when the daemon stops), so the rings are read as the command reads them (in capability mode on FreeBSD) and the memory goes with the child; the daemon passes the child's JSON on. `--json` gives the suggestions one by one: what each is about (a metric, a disk), whether it is a rule or a comment saying why there is none, and its Lua. Each rule can be edited, accepted or rejected; the accepted ones, under the file's header, are offered to copy or to download as `suggested-rules.lua`. Nothing is written to the rules file: the workflow stays `suggest → review → copy → reload`. Tier B stays with the command line: the dashboard sends nothing to an LLM.

#### 3.7.3. Architecture Constraints

1. **AI is never in the hot path.** Rule evaluation (§3.6) is pure arithmetic, no AI. AI only runs when the user explicitly asks for suggestions.
2. **No always-on AI.** The daemon does not phone home, does not send telemetry, does not run background ML models. Tier A is local arithmetic. Tier B is user-initiated.
3. **Tier B is optional at compile time.** `cmake -DENABLE_LLM=OFF` removes the LLM client entirely. Zero network code for LLM in the binary. Air-gapped systems get Tier A only.
4. **No API keys in config.** Keys are passed via environment variable or CLI flag, never kept by the tool: the key reaches curl through a private temporary file (mode 0600) removed when the request ends, Ctrl-C included.

---

## 4. Phase 4 — Implementation Plan

Milestones (each = a separate PR series, a separate `0.x` release):

| M | Scope | Definition of Done |
|---|-------|--------------------|
| M0 | Project skeleton, CMake, CI (GitHub Actions + Cirrus CI for FreeBSD 13/14/15), clang-tidy + clang-format + cppcheck | `cmake --build .` green on Linux and FreeBSD |
| M1 | `core/` — struct Sample + msgpack codec + unit tests roundtrip + `enum Level` | 100% coverage on Sample serialization |
| M2 | `collector/linux/` MVP (CPU+mem+net+disk+load) | matches `top`, `vmstat`, `/proc` data on the same host (golden tests) |
| M3 | `collector/freebsd/` MVP (CPU+mem+net+disk+load via sysctl/devstat/getifaddrs) | matches `top`, `netstat -ib`, `iostat` within ±1% |
| M4 | `storage/` — ring-buffer with level markers + tier aggregation (irregular samples) + crash-recovery | fsck tool and recovery with no more than 1 record lost |
| M4.1 | **Tick scheduler** — L1/L2/L3 adaptive logic + anomaly detector (threshold-based) + hysteresis | Unit tests: escalation/de-escalation scenarios; integration test: WS connect → L3 within < 2s |
| M4.2 | **Hot buffer** — lock-free in-memory ring, catch-up dump on client connect, grace period | WS client receives 300 records catch-up on connect; hot buffer resets 60s after disconnect |
| M5 | `web/` — REST endpoints with resolution zone markers | `/api/history` returns records with `level` field and `L1/L2/L3` zones |
| M6 | WS hub + embedded SPA (with resolution zone visualization) | Dashboard shows L1 zones with gray background, L3 zones — full charts |
| M7 | `auth/` Argon2id + sessions | Auth tests, login rate-limit |
| M8 | `tui/` on ncurses/notcurses | CPU, mem, net, disk, load, processes — like btop but lighter |
| M8.1 | **Lua rule engine** — embedded Lua 5.4 VM, sandbox, `watch()`/`alert()`/`exec()`/`escalate()` builtins, per-tick eval, sustain counters, cooldown | 20 example rules pass; sandbox blocks `io`/`os`; `exec` runs with timeout; scheduler escalation on rule fire |
| M8.2 | **AI rule suggestions (Tier A)** — local heuristic engine, `budyk suggest-rules` CLI command | Given 7d of synthetic history, produces valid Lua `watch()` calls that parse and evaluate without errors |
| M9 | Packaging: FreeBSD port (`Makefile` for `/usr/ports/sysutils/budyk`), rc.d script, pkg-message; Linux — deb/rpm | `pkg install budyk` works on FreeBSD 13/14/15 |
| M10 | Documentation, man page, changelog, 1.0.0 | Release |

---

## 5. Acceptance Criteria

1. **Full metric set** (table in §2.1) — all `struct Sample` fields populated on FreeBSD 13/14/15.
2. **Idle performance (adaptive, 0 clients)**: CPU ≈ 0% (1 sysctl every 5 min; as implemented, one L1 tick of the `standard` set every 5 min), disk I/O < 1 KB/min (the records written: 542 bytes every 5 min). RSS ≤ 10 MB.
3. **Active client performance**: RSS ≤ 25 MB, CPU ≤ 1% on a 4-core host at L3 (1 Hz) with one WS client.
4. **L1→L3 escalation**: ≤ 2 seconds from WS client connect to first sample at 1 Hz.
5. **Hot buffer catch-up**: WS client receives ≤ 300 history records within ≤ 100ms on connect.
6. **Binary footprint**: ≤ 5 MB stripped static on amd64.
7. **Stability**: 72h soak test under nemesis (kill -9 every N minutes) — recovery without ring-buffer corruption. Valgrind/ASan clean.
8. **Cross-compilation**: `cmake --toolchain=freebsd-amd64.cmake` and `freebsd-aarch64.cmake` from a Linux host (via cross-clang or FreeBSD sysroot).
9. **Security**: cppcheck clean, clang-tidy clean, `-fsanitize=address,undefined` in CI, Argon2id parameters no lower than OWASP 2024 recommendations.
10. **Tests**: `core/` and `storage/` coverage ≥ 85% by lines (gcov/lcov); golden tests for parsers; scenario tests for tick scheduler (escalation/de-escalation).
11. **Platforms**: CI green on FreeBSD 13.4, 14.2, 15-CURRENT + Linux (Ubuntu 24.04) + Cirrus CI.
12. **Documentation**: Doxygen without warnings, man page, README with FreeBSD quickstart.
13. **Rule engine**: Lua 5.4 sandbox; 100 `watch()` rules evaluated per tick within ≤ 1ms; `exec` actions run with configurable timeout (default 30s); sustain counters survive level transitions (L3→L1→L3); sandbox blocks `io`, `os`, `loadfile`.
14. **AI suggestions (Tier A)**: `budyk suggest-rules` CLI command completes within 5s on 30 days of Tier 2 data; output is valid Lua that parses without errors; suggested thresholds are within plausible range.

---

## 6. Risks and Mitigation

| Risk | Probability | Impact | Mitigation |
|------|-------------|--------|------------|
| Reference systems mutate, their APIs/protocols become outdated | Medium | Low | Our project does not depend on them — they are only idea sources |
| AGPL contamination from accidental code copying from kula/Netdata | Low | Critical | Code review on every PR, SPDX headers in all files, `scancode-toolkit` in CI |
| `devstat`/`kinfo_proc` API changes between FreeBSD 13→14→15 | Medium | Medium | `#ifdef` branching by `__FreeBSD_version`, CI on 13/14/15-CURRENT |
| Memory safety (buffer overflow, use-after-free) in C/C++ | High | Critical | `-fsanitize=address,undefined` in CI, Valgrind on every PR, `-D_FORTIFY_SOURCE=2`, `-fstack-protector-strong`. Collectors (C) — maximally simple, no dynamic allocations |
| NVML on FreeBSD — limited support | High | Low | `#ifdef HAVE_NVML`, disabled by default. As implemented: no NVML on either platform, `nvidia-smi` instead (§2.1), off by default |
| mongoose/libyaml dependency disappears or becomes unmaintained | Low | Medium | Both libraries vendored in `third_party/`, can be forked |
| capsicum sandboxing issues on FreeBSD with mmap+sysctl | Low | Low | Defer sandbox to v1.1. As implemented: the one-shot commands (`fsck`, `suggest-rules`, `tui`) read rings, the LLM's reply and the daemon's replies in capability mode, through descriptors opened and limited before it (the TUI's connections made by a helper process); the daemon does not, its collectors reading sysctls, jails and mount points by name |
| C++ ABI incompatibility between clang/gcc across FreeBSD versions | Low | Medium | Static linking by default, `-static-libstdc++` |
| Rule `exec` action runs arbitrary commands as daemon user | Medium | High | Document security implications; recommend running daemon as unprivileged user; `exec` disabled by default, enabled via `--enable-exec` flag; commands run with timeout + resource limits (setrlimit) |
| LLM API sends metric data externally (Tier B) | Low | Medium | Only anonymized statistical summaries sent (no raw samples, no hostnames); Tier B is opt-in, off by default, requires explicit `--ai` flag + API key |

---

## 7. Out of Scope (v1.0)

- Cluster federation (multiple nodes → single dashboard)
- Prometheus/OpenMetrics export. As implemented: `GET /metrics`, the Prometheus text format (0.0.4), or OpenMetrics' (1.0.0) where the scraper's `Accept` asks for it, of every group's newest reading and of each core, disk, interface, filesystem, pool and jail, with when each was read; a scrape collects nothing and does not raise the level; a scraper's token in `web.metrics.token_file`. The top processes are not exported, nor the stored history
- Notification delivery (email, Slack, webhook, PagerDuty) — v1.0 rules fire `alert` to log + WS event only; external notification integrations deferred to v1.1. As implemented: every alert is logged, sent over the WebSocket and kept for `/api/alerts`, and sent to ntfy, Discord, Telegram, SMTP, Twilio, Slack, a webhook (one JSON object, with a bearer token if given) or PagerDuty (an Events API v2 event, one incident per rule and host) through `curl(1)` from a worker thread (§3.2)
- AI rule suggestions Tier B (LLM-assisted) — architecture prepared, implementation deferred to v1.1; Tier A (local heuristics) is in scope. As implemented: `suggest-rules --ai` (§3.7.1), with `ENABLE_LLM` (on by default; off in the FreeBSD port and the Docker image)
- AI in dashboard (interactive rule builder) — v1.2+. As implemented: Tier A's suggestions, each to edit, accept or reject, the accepted ones to copy or download (§3.7.2); nothing is written to the rules file, and the dashboard sends nothing to an LLM
- Jails/VNET-aware metrics (deferred to v1.1 — FreeBSD-specific, separate topic). As implemented: each jail (jid, name, hostname, path, whether it has a network stack of its own) and what its processes use, CPU % and RSS (the `jails` group, the `jails.list` list); with RACCT on (`kern.racct.enable`) and budyk root, its usage and its rctl(8) limits (`racct`, `<resource>`, `<resource>_limit` in the rules, the dashboard's nearest limit, `budyk_jail_racct` and `budyk_jail_racct_limit`); with budyk root, a VNET jail's network traffic (`net` and its four rates in the rules, `budyk_jail_network_*`), read by a helper process forked before the config is read, whose children attach to the jails; a jail on the host's network stack has none, as the kernel does not count its traffic apart
- ZFS-specific metrics (`kstat.zfs.*` — rich separate topic, v1.2). As implemented: the ARC and the L2ARC (sizes, hits, the demand lookups alone, compression, throttled writes, the cache devices' bytes and errors), each pool's state and each dataset's I/O, reads and writes and their bytes as applications ask for them (the `zfs` group, the `zfs.pools` and `zfs.datasets` lists); a vdev's I/O and a dataset's space are the `zpool` group's (§2.1)
- Windows/macOS

---

## 8. Next Steps

Upon approval of this spec:

1. Create repository `budyk` with CMake skeleton (M0), BSD-3-Clause in every file.
2. Assign one person to Phase 1 (reference study) and another to the FreeBSD collector prototype.
3. Start Phase 1 — expected duration 1–2 weeks per engineer.
4. In parallel, begin collecting sysctl values on a real FreeBSD host (13.x, 14.x, 15-CURRENT) to validate §2.1 mapping.
5. Decide on HTTP library (mongoose vs libwebsockets) — write PoC echo-server on both, measure footprint and complexity.

---

## Appendix A. Prior Art: Software with Similar Collection Models

Our 3-level adaptive model is not entirely new. Below is a registry of existing systems that implement elements of this approach. None of them implements all three elements (multi-level adaptive collection + anomaly-triggered escalation + on-demand hot buffer) together.

### A.1. Pure On-Demand (model 3: collect only when a client is present)

| Software | Language | How It Works | What to Take |
|----------|----------|--------------|--------------|
| **htop / btop / top** | C / C++ | Classic TUI monitors: collect and display metrics **only while running**. No background daemon, no history. Close — data lost. | Validation that the on-demand model works and is in demand (btop — one of the most starred TUIs on GitHub). |
| **Glances** (server mode `-w`) | Python / psutil | Web server starts, but collectors always run while the process is alive. Without DB export — data in-memory, lost on restart. | REST API, WebSocket stream, cross-platform via `psutil`. |
| **Netdata issue #238** (2016, earthgecko) | — | "Power saving mode" proposal: start Netdata collection only on HTTP request to port. Implemented as a hack via `nc → start netdata`. Upstream **rejected** — Netdata fundamentally builds on always-on 1 Hz. | Validation of the idea: if 99.99% of the time nobody is watching, always-on is waste. |

### A.2. Fixed Tiered Collection (no adaptivity)

| Software | Language | How It Works | What to Take |
|----------|----------|--------------|--------------|
| **Kula** | Go | 3 storage tiers (1s, 1m, 5m ring-buffers), but **collection always at 1 Hz**. Tiers are aggregation at storage, not at collection. | Ring-buffer design, JSON codec (its weakness — we replace with msgpack/binary). |
| **Netdata** | C | 3 storage tiers (1s, 1m/5m aggregates), always 1 Hz collection. RAM-mode support for child nodes (no disk I/O). ML anomaly detection at Parent level. | Tier architecture, parent-child streaming. ML for anomaly — but Netdata does not reduce collection frequency in response to anomaly, it alerts instead. |
| **sysstat / sar** | C | Cron-based: fixed interval (10 min default), binary files `/var/log/sa/saDD`, daily rotation. No adaptivity. | sa-file format — example of compact binary metric storage. |
| **atop** | C | Fixed interval (10 min default), binary snapshots in `/var/log/atop/`. Post-mortem replay (`atop -r`). | Post-mortem replay concept from binary logs. |
| **RRDtool** (Round Robin Database) | C | Classic tiered ring-buffer: multiple RRAs (Round Robin Archives) with different consolidation (AVG, MAX, MIN) and step. Fixed file size. Used in Cacti, Munin, collectd. | Ring-buffer tier pioneer. Format well-studied. |
| **Prometheus** | Go | Pull model with fixed scrape_interval (15s default). Recording rules for aggregation to coarser intervals. Downsampling via Thanos/Cortex. | Recording rules — analogous to our L3→L2→L1 aggregation. |

### A.3. Adaptive Sampling (interval changes by condition)

| Software | Language | How It Works | What to Take |
|----------|----------|--------------|--------------|
| **AdaM** (University of Cyprus, IEEE TSC 2018) | Python/C | IoT framework: dynamically changes collection frequency and filtering based on current metric variability. If metric is stable — interval grows; if volatile — it shrinks. Result: 74% data volume reduction, 71% energy savings, >89% accuracy. | Closest academic analog to our model. Confidence-based estimation algorithm for choosing T. |
| **Azure Application Insights Adaptive Sampling** | .NET | Automatic adjustment of request sampling percentage to maintain a volume budget. Not about host metrics — about APM traces. | "IOPS budget / record budget" idea — transferable to our storage. |
| **Datadog Adaptive Sampling** | — | Auto-adjusting sampling rate for distributed traces based on budget. Up to 800 service/env combinations. | Per-service sampling rate mechanism — analogy to per-metric level in our L1/L2/L3. |
| **FAST** (PID controller for adaptive sampling) | Python | Uses a PID controller for optimal collection interval selection. Aggressive — large intervals during stable periods. Accuracy lower than AdaM on volatile signals. | PID approach as an alternative to the threshold-based anomaly detector for v1.1+ |
| **Meng et al. (violation-likelihood)** | — | For cloud networks: increases monitoring frequency when metric value approaches a user-defined threshold. Otherwise — fixed rate. | Direct analogy to our L1→L2 escalation by thresholds. |

### A.4. Anomaly-Triggered Escalation (collection accelerates on problem detection)

| Software | Language | How It Works | What to Take |
|----------|----------|--------------|--------------|
| **Dynatrace Davis AI** | proprietary | Auto-adaptive thresholds + seasonal baselines. On anomaly detection — automatic topology binding, root-cause analysis. Does not change agent collection frequency, but changes processing intensity. | "Investigation escalation" concept — on anomaly detection, engage more analysis resources (in our case — more metrics via L2→L3). |
| **Netdata ML** | C + Python | Anomaly detection at edge. ML models trained on Parent node, inference on Child. Anomaly → alert, but **not** collection frequency change. | ML anomaly rate — can be used as an additional L1→L2 trigger in future versions (v1.1+). |
| **Chowdhury et al. (policy-violation framework)** | — | Adjusts monitoring intensity on user policy violation. | Policy-driven escalation concept — extension of our threshold model. |

### A.5. Conclusion: Our Position

None of the identified tools combines all three elements:

1. **Multi-level adaptive collection** (L1/L2/L3 with different frequency and metric sets)
2. **Anomaly-triggered escalation** (automatic transition to more frequent collection upon problem detection)
3. **On-demand hot buffer** (RAM-only for live streaming with zero disk I/O in idle)

AdaM (§A.3) is the closest in spirit, but it targets IoT with battery constraints, not server monitoring. Netdata issue #238 shows the "always-on overhead" problem is recognized by the community, but major projects do not solve it — instead, they optimize the footprint of the always-on approach.

Our project occupies an empty niche: **a minimal self-contained monitor that truly sleeps when not needed and instantly wakes up when needed**.

---

*Document — version 0.7, draft. v0.7: project named "budyk"; rule engine rewritten from custom YAML DSL to embedded Lua 5.4; Lua sandbox, `watch()` API; AI Tier A generates Lua `watch()` calls.*
