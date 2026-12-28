# budyk

**English** | [Українська](README.uk.md)

**Lightweight server monitoring with adaptive collection.**

budyk (Ukrainian "будик", alarm clock) is a self-contained monitoring
daemon for FreeBSD and Linux servers. It ships as one static binary with
no runtime dependencies (the alert channels and `suggest-rules --ai`
run `curl(1)`) and no database: metrics live in fixed-size ring files
on disk, the dashboard is embedded in the binary, and alerting rules
are plain Lua or YAML.

## Key idea: collect only as much as someone needs

Most monitoring tools sample every second whether or not anyone is
looking. budyk switches between three collection levels:

| Level | Cadence | When |
|-------|---------|------|
| **L1 Heartbeat** | every 5 min | nobody is watching and the system is healthy |
| **L2 Watchful** | 30 s | a threshold (load, CPU, swap) is crossed |
| **L3 Active** | 1 Hz | a dashboard or TUI client is connected, or a threshold has stayed crossed for 5 min |

Opening the dashboard switches to L3 at once. A crossed threshold is
seen at the next tick and switches to L2; if it stays crossed for
`escalate_after` (5 min), L3 follows. Each level steps back down
after a hold period: 60 s after the last client leaves, 5 min after the
threshold clears. All intervals and thresholds are set in the config,
and you can add your own levels (see [Custom levels](#custom-levels)).
On a quiet host budyk mostly sleeps.

CI holds it to the figures of the spec on every change
(`tests/smoke/resources.sh`): idle, at most 10 MB of memory, about no
CPU and under 1 KB a minute to disk; with a dashboard open at 1 Hz, at
most 25 MB and 1 % of one CPU; L3 within 2 s of a client connecting,
and its 300-record catch-up within 100 ms. The static amd64 binary is
under 5 MB stripped. On a CI runner the release build uses about
4.5 MB and 0.1 to 0.2 % of a CPU at L3.

## How it works

budyk has no central server. Each server runs its own `budyk serve`,
and that one process collects the metrics, stores them, evaluates the
rules and serves its own dashboard. A browser or `budyk tui` connects
straight to it.

```
budyk serve (one process per server)
│
│  collection loop, one pass per tick; the level sets the gap (defaults):
│  L1 5 min · L2 30 s · L3 1 s · custom levels: your own
│
│  collectors ─► sample ─► scheduler picks the level ─┬─► ring file for that level ─► GET /api/range
│  (sysctl,                                           ├─► hot buffer (RAM, 300)    ─► GET /api/samples
│   /proc)                                            ├─► rule engine              ─► alert channels
│                                                     └─► WebSocket push           ─► open dashboards
│
└─ HTTP server (own thread, :8080): dashboard page, REST API, /api/ws
     a new WebSocket client or TUI poll wakes the loop ─► L3 immediately
```

On each tick the collection loop:

1. reads the kernel counters (`sysctl`, devstat and kvm on FreeBSD,
   `/proc` and `/sys` on Linux) that the level's
   [metric set](#what-each-level-collects) asks for into one sample;
2. asks the scheduler for the level: **L3** while a dashboard or TUI is
   connected and for `grace_period` (60 s) after it leaves, or once a
   threshold has stayed crossed for `escalate_after` (5 min), **L2**
   while a load, CPU or swap threshold is crossed and for `hysteresis`
   (5 min) after, **L1** otherwise, or a [custom level](#custom-levels)
   whose priority is higher;
3. appends the sample to the ring file for that level (tier 1 for L3,
   2 for L2, 3 for L1, `level-<name>.ring` for a custom level), each
   record tagged with its level. While L3 or a custom level runs, its
   samples are also folded into one record per L2 interval in tier 2
   and one per L1 interval in tier 3, so the coarse rings have no holes.
   The per-entity lists the tick read (each core, disk, interface,
   filesystem, the top processes) go the same way into
   `tier2-detail.ring` and `tier3-detail.ring`;
4. keeps the last 300 samples in an in-memory hot buffer;
5. evaluates the rules and sends any alerts;
6. pushes the sample to every open WebSocket;
7. sleeps until the next tick.

**How the dashboard gets its data.** The daemon serves the dashboard
page itself. The page:

- calls `/api/samples` first to check the session, and shows the login
  form if the answer is 401;
- opens a WebSocket at `/api/ws`. The first frame is the hot-buffer
  history, then one frame arrives per tick;
- loads the history chart from `/api/range?level=all` (every level's
  ring, merged and thinned to fit) and refreshes it every minute; with a
  device chosen above the chart (a core, a disk, an interface, a
  filesystem, a ZFS pool or dataset, a jail), from `/api/detail`. A click on the chart lists the top
  processes at that time.

Opening the WebSocket wakes the loop, so the level moves to L3 and
samples arrive every second from the first frame on. When the last
dashboard closes, the daemon stays at L3 for the grace period and then
steps back down. `budyk tui` has no WebSocket: it polls `/api/samples`
every second, and a poll counts as a connected client.

**Several servers.** Run budyk on each one and open each server's own
dashboard, for example through an SSH tunnel or a reverse proxy. A
single dashboard that combines servers isn't part of budyk yet.

## Features

- **Metrics:** CPU (with user / system / iowait / irq / steal),
  memory, swap, load average, disk I/O, network, processes by state,
  TCP, UDP and ICMP, filesystem usage (space and inodes), clock sync,
  entropy, temperature, uptime, a container's cgroup limits, ZFS (the
  ARC, the L2ARC, each pool's health, each dataset's I/O; and, if asked
  for, each pool's and dataset's space and each disk's I/O and errors),
  FreeBSD's jails (each jail, the CPU and memory its processes use, a
  VNET jail's network traffic, and with RACCT its usage against its rctl(8) limits), NVIDIA GPUs (off
  unless asked for), and budyk's own CPU/RSS; each
  core, disk, interface and filesystem, and the top processes by CPU and
  by memory, live and in a history of their own.
- **Ring-file storage:** one size-capped file per level, so 1 Hz detail
  from busy or watched periods sits next to sparse 5-minute heartbeats.
  No database.
- **Web dashboard:** live charts over WebSocket, plus a history view
  over the stored tiers. Optional password login (Argon2id).
- **Terminal UI:** `budyk tui`.
- **Custom levels:** your own cadences next to L1–L3, such as 2 Hz
  under pressure or 30 min on an idle box, switched on by a condition or
  by a rule.
- **Per-level metric sets:** what each level reads, such as a
  heartbeat of five groups (`minimal`) and a watchful level that reads
  everything; or `collection.mode: always` / `on-demand`.
- **Rules:** Lua `watch()` rules or a simple YAML form, reloaded on
  `SIGHUP` without a restart. Cooldowns survive restarts.
- **Alert channels:** ntfy, Discord, Telegram, SMTP e-mail, Twilio SMS,
  Slack, PagerDuty and a webhook of your own (JSON).
- **Prometheus export:** `GET /metrics` serves every reading in
  Prometheus's text format or in OpenMetrics', each core, disk,
  interface, filesystem, pool and jail labelled; a scrape does not wake
  collection.
- **Capability mode (FreeBSD):** `fsck`, `suggest-rules` and the TUI
  read rings, an LLM's reply and the daemon's replies in capsicum's
  capability mode: no path, connection or program within reach.
- **Incident response:** a file-change watcher (`/etc/sudoers`,
  `/etc/passwd`, …) and `freeze()` / `unfreeze()` to pause a runaway
  process. Both are off by default.
- **Rule suggestions:** `budyk suggest-rules`, or a button in the
  dashboard, proposes thresholds from collected history; the dashboard
  offers each rule to accept or reject.

## Install

### Release binaries

Each [release](https://github.com/click0/budyk/releases) has static
binaries for Linux amd64, FreeBSD 14.5 / 15.1 / 15.2 amd64 and FreeBSD
aarch64:

```
budyk-<version>-linux-amd64.tar.gz
budyk-<version>-freebsd14.5-amd64.tar.gz
budyk-<version>-freebsd15.1-amd64.tar.gz
budyk-<version>-freebsd15.2-amd64.tar.gz
budyk-<version>-freebsd14.5-aarch64.tar.gz
```

A binary built for 14.5 runs on later 14.x releases and on 15.x. Up to
0.8.10 the FreeBSD 14 files were built for 14.4 (`freebsd14.4-*`), whose
support ends on 31 December 2026.

Each archive also has a `-debug` variant with symbols, and a `.sha256`
checksum file. Unpack it and put `budyk` somewhere in your `PATH`.

### Linux packages

Each release also has a `.deb` (Debian, Ubuntu) and an `.rpm` (Fedora,
RHEL and alike) of the same static binary:

```sh
sudo apt install ./budyk_<version>_amd64.deb      # or: sudo dnf install ./budyk-<version>-1.x86_64.rpm
sudo systemctl enable --now budyk                 # the dashboard on http://127.0.0.1:8080
```

They install `/usr/bin/budyk`, the config `/etc/budyk/config.yaml` and
rules `/etc/budyk/rules.lua` (kept on upgrade if you changed them), the
systemd unit, the man page and the example rules in
`/usr/share/budyk/rules/`; create the system user `budyk` and the data
directory `/var/lib/budyk`. The service is not started until you enable
it; an upgrade restarts it if it runs. Removing the package stops it; purging (`apt purge`) also deletes
`/var/lib/budyk` and the config. `addons/linux/mkpkg.sh` builds both from
a binary of your own.

### Build from source

Dependencies:

```sh
# FreeBSD (ncurses is in base)
pkg install cmake-core pkgconf lua54 libyaml libargon2

# Debian / Ubuntu
apt install cmake g++ pkg-config liblua5.4-dev libyaml-dev libargon2-dev libncurses-dev
```

Build, test and install:

```sh
cmake -B build
cmake --build build -j
ctest --test-dir build
cmake --install build      # binary, example config, rules, man page
```

The build is fully static by default. Pass `-DSTATIC_LINK=OFF` to link
against shared libraries instead. `cmake/static-deps.sh TARGET DIR`
(`linux-amd64`, or `host` on FreeBSD) unpacks the static libyaml, Lua and
Argon2 the releases are built with
([budyk-static-deps](https://github.com/click0/budyk-static-deps), pinned
by SHA-256 in the script); pass `-DCMAKE_PREFIX_PATH=DIR`, and the
distribution's packages of those three are not needed. Without them:
FreeBSD's libyaml package has no static archive since 0.2.7, and a
static build that finds no `libyaml.a` builds libyaml from its release
source, pinned by hash, which the configure step downloads
(`-DFETCHCONTENT_SOURCE_DIR_LIBYAML=DIR` takes an unpacked `yaml-0.2.7`
instead; `-DBUNDLED_LIBYAML=ON` builds it so on any system).
`-DENABLE_LLM=OFF` leaves the LLM client out of the binary: `budyk
suggest-rules --ai` then says so, and the local suggestions remain (the
FreeBSD port and the Docker image are built so). `-DENABLE_EXEC=OFF`
leaves the rules' `exec()` out, for a host where no rule may run a
program whatever its config says: `exec()` then fails with an error that
says why, and `budyk serve` says so at start when `--enable-exec` or
`rules.exec.enabled` asks for it. The alert senders still run curl(1).

With Doxygen installed, `cmake --build build --target docs` writes the
API reference of the headers in `src/` to `build/docs/html/index.html`.
CI builds it on every push and keeps it as the `api-reference` artifact.

### Cross-compiling for FreeBSD

A Linux host with clang, lld and llvm builds the FreeBSD binary, for amd64
or aarch64, against a sysroot of a FreeBSD release. The toolchain takes
clang 18 (`apt install clang-18 lld-18 llvm-18`, Ubuntu 24.04's default),
or clang 21 when there is no 18 (`-DBUDYK_FREEBSD_CLANG_VERSIONS=21` puts
21 first). The sysroot's libc++ supports only the Clang of its own release
and the one before: 15.1's libc++ 19 takes 18, but 14.5's and 15.2's
libc++ 21 wants 20 or later, and the configure step warns when the clang
is older.

```sh
cmake/toolchains/freebsd-sysroot.sh 14.5 aarch64 ~/sysroot-14.5-aarch64
cmake -B build-freebsd --toolchain cmake/toolchains/freebsd-aarch64.cmake \
      -DFREEBSD_SYSROOT=$HOME/sysroot-14.5-aarch64
cmake --build build-freebsd -j
```

The script downloads the release's `base.txz`, checked against the
release's `MANIFEST`, and puts in its `usr/local` the static libyaml, Lua
and Argon2 of budyk-static-deps, checked against the SHA-256
`cmake/static-deps.sh` pins. A binary built for 14.5
runs on later 14.x and on 15.x. The tests are built but run only on
FreeBSD; CI runs the collectors' unit test and the smoke scripts with the
cross-compiled amd64 binary on FreeBSD 15.1 and 15.2.

### Running as a service

- **FreeBSD:** the port is in [`addons/freebsd/`](addons/freebsd/):
  copied to `/usr/ports/sysutils/budyk` (with `budyk` added to the tree's
  `UIDs` and `GIDs`), `make makesum install` builds and installs it, the
  config and the FreeBSD default rules in `/usr/local/etc/budyk/` and the
  data directory `/var/db/budyk`. Then `sysrc budyk_enable=YES` and
  `service budyk start`. The rc.d script reads `budyk_enable`,
  `budyk_config`, `budyk_user`, `budyk_group` and `budyk_args` (more
  options for `budyk serve`, such as `--enable-exec`); budyk logs to
  syslog (`/var/log/messages`). `addons/freebsd/test-port.sh` builds,
  installs and starts it end to end, as CI does on 14.5, 15.1 and 15.2.
- **Linux:** the packages above install a hardened systemd unit; for a
  binary installed by hand it is in
  [`addons/linux/budyk.service`](addons/linux/budyk.service). The unit
  runs as the user `budyk` and reads `/etc/budyk/config.yaml`, neither
  of which `cmake --install` makes (it puts the example config under
  `etc/budyk/` of the prefix): after it,

  ```sh
  sudo useradd -r -s /sbin/nologin -d /var/db/budyk budyk
  sudo install -d -o root -g budyk -m 0750 /etc/budyk
  sudo install -o root -g budyk -m 0640 config.example.yaml /etc/budyk/config.yaml
  sudo install -o root -g budyk -m 0640 rules/examples.lua /usr/local/etc/budyk/rules.lua
  sudo install -m 0644 addons/linux/budyk.service /etc/systemd/system/budyk.service
  sudo systemctl daemon-reload && sudo systemctl enable --now budyk
  ```

  (the rules where the example config's `rules.path` looks; edit the
  config first: `listen`, `port`, the password hash). The unit lets
  budyk write under `/var/db/budyk` alone (`ProtectSystem=strict` and
  `ReadWritePaths`): another `data_dir` needs `systemctl edit budyk`
  with `ReadWritePaths=` for it and the `ExecStartPre=` line that
  creates it, or the daemon fails with "cannot lock ... Read-only file
  system" and restarts in a loop.
- **Docker:** a `Dockerfile` and `docker-compose.yml` are in
  [`addons/docker/`](addons/docker/). The compose file runs budyk with
  the host's network and process table and reads `config.yaml` next to
  it: `cp config.example.yaml addons/docker/config.yaml`, edit it, then
  `docker compose -f addons/docker/docker-compose.yml up -d`. `mem` and
  `cpu` are the host's; a limit on the container (`mem_limit`, `cpus`)
  is in `cgroup`, as it is for budyk run inside another container to
  watch that one. The
  filesystems are the host's: the compose file mounts its `/` at
  `/host`, read-only, and runs `serve --host-root /host`
  (`collection.host_root` in the config), which reads the host's mount
  table and each filesystem under `/host`, named as the host names it.
  `rslave` shows a filesystem the host mounts later; Docker refuses it
  where the host's `/` is a private mount ("not a shared or slave
  mount"): drop `,rslave` there and restart the container after a new
  mount. Without `--host-root` they are the container's own mounts. For
  `security.file_watch`, watch a file through a mounted directory, not
  a file mounted on its own (`/host/etc/passwd` is one): a file mounted
  on its own keeps the one it was given, and a save by rename on the
  host (vipw, sed -i, a package upgrade) is never seen inside (budyk
  logs it once).

## Quick start

```sh
cp config.example.yaml config.yaml     # edit data_dir, listen, port
budyk serve --config config.yaml
```

Open the dashboard at <http://127.0.0.1:8080>. For the terminal UI:

```sh
budyk tui [--host 127.0.0.1] [--port 8080]
```

To protect the dashboard with a password, generate a hash and put it in
the config:

```sh
budyk hash-password                    # prints an $argon2id$... hash
```

```yaml
web:
  auth:
    enabled: true
    password_hash: "$argon2id$v=19$..."   # keep the quotes
```

Failed logins are throttled: after 5 failures from one address within a
minute (`web.auth.max_login_failures`, `web.auth.login_window`), further
attempts from that address get HTTP 429 until the minute is up, and no
password hash is computed for them. A successful login clears the count.
Fifty failures from all addresses together within the window (or
`max_login_failures`, if higher) throttle every login the same way
(many addresses taking turns, or a proxy that makes every client one
address), and the log says so. Behind a reverse proxy, list it in
`web.trusted_proxies` and have it send `X-Forwarded-For`: the throttle
then counts each client's address, not the proxy's. With `enabled: true` and no
`password_hash`, or one that is not Argon2id, the daemon refuses to start:
nobody could have logged in.
A session lasts 24 hours from its last request: the dashboard's reloads
and the TUI's polls keep it going, an open dashboard that only receives
the stream does not. Signing out ends it at once, and so does a change
of the password (the sessions file carries a fingerprint of the hash:
one made under another password is dropped at start). The login takes
the dashboard's own page only (its `Origin` against `Host`) with a JSON
body, so a page on another site cannot post guesses, or failures that
throttle the admin's own address; on `listen: 127.0.0.1` it must also
be sent to one of budyk's names (below). The session cookie is
`budyk_session_<tag>`, the tag from the host's name and the port: two
budyks reached through SSH tunnels or one reverse proxy keep their
sessions apart (two hosts of the same name on the same port, such as
clones of one image, share it).

budyk speaks plain HTTP. To reach the dashboard from another machine,
keep `listen: 127.0.0.1` and put a TLS reverse proxy in front that sets
`X-Forwarded-Proto: https`; the session cookie is then marked `Secure`.
With auth on and a non-loopback `listen`, the daemon warns at start-up.
The proxy must pass the browser's name on, in `Host` (nginx:
`proxy_set_header Host $host;`) or in `X-Forwarded-Host` (nginx:
`proxy_set_header X-Forwarded-Host $host;`; Apache adds it): the
dashboard's WebSocket is accepted only from a page of the same origin,
so another site open in the browser cannot read the stream, and the
name is what the check below reads. A proxy that rewrites `Host` to
`127.0.0.1` (nginx's and Apache's default) and passes no name lets
every name in. A
logout (the dashboard's "sign out"), or a session that expires, also
ends the WebSocket it opened. The dashboard's URLs are relative, so the
proxy may serve it under a path: `location /budyk/ { proxy_pass
http://127.0.0.1:8080/; }` (the trailing slashes matter), with the
WebSocket's `Upgrade` headers passed on. Have it send that path as
`X-Forwarded-Prefix /budyk` too: the session cookie is then set for
`/budyk` alone, not for every application on the host.

On `listen: 127.0.0.1`, budyk answers only to its own names in `Host`
and in each entry of `X-Forwarded-Host`: an IP address, `localhost`
(and `*.localhost`), the host's name, and those in
`web.allowed_hosts`; without a password every request, with one the
login. Anything else gets 403. On another listen address the names are
checked once `web.allowed_hosts` lists some (and without a password
the daemon warns at start-up). Otherwise a site open in the
browser could point a name of its own at 127.0.0.1 (DNS rebinding) and
read the API as if budyk were that site, or post guesses at the
password; an SSH tunnel to the dashboard is open to it the same way. A
proxy that passes its public name in `Host` to budyk needs that name in
the list:

```yaml
web:
  allowed_hosts: [budyk.example.com]
```

A response goes out at `web.min_send_rate` (KiB/s, default 256) at
least, past the 5 s a connection has for its request: the one HTTP
thread serves one connection at a time, and a slow reader would hold
it. The dashboard's 7-day history (1000 points) is about a megabyte,
so a link under about 1 Mbit/s loses it at the default; set it lower
there (`min_send_rate: 64`), at the cost of a slow reader's longer hold.

If the dashboard is password-protected, `budyk tui` asks for the password
once at startup (without echoing it) and logs in. If the session later
expires, for example after a daemon restart, it logs in again by itself;
a login that does not get through (the daemon still starting, a proxy's
502) is tried again a few seconds later, a throttled one (429) after
its `Retry-After`, and only a refused password (401) ends the attempts.
`q` and Ctrl-C end the TUI at once, while a request waits too; a reply
is read for at most a minute and 16 MiB.

All settings are documented in
[`config.example.yaml`](config.example.yaml).

## Custom levels

Besides L1, L2 and L3 you can define up to 16 levels of your own under
`collection.levels`:

```yaml
collection:
  levels:
    - name: burst          # 2 Hz while the box is under real pressure
      interval: 0.5        # seconds between ticks; fractions allowed
      priority: 40         # above L3, so it beats an open dashboard too
      when: "cpu.total_percent > 95 or load.avg_1m > cpu.count * 2"
      hold: 120            # stay 2 min after the condition clears
      storage_mb: 100      # its own ring file, level-burst.ring
    - name: deep_sleep     # slower than L1 on a truly idle box
      interval: 1800
      priority: 5          # above L1 only: any anomaly or client wins
      when: "load.avg_1m < 0.05 and cpu.total_percent < 2"
```

**Which level runs.** Every level is either active or not, and the
active level with the highest `priority` wins. On a tie, the shorter
interval wins. The built-ins have fixed priorities:

| Level | Priority | Active when |
|-------|----------|-------------|
| L1 | 0 | always (the fallback) |
| L2 | 20 | a threshold is crossed, and for `hysteresis` after |
| L3 | 30 | a dashboard or TUI is connected, and for `grace_period` after; or a threshold has stayed crossed for `escalate_after`, until it has been clear for `grace_period` |
| custom | yours | its `when` is true (and for `hold` seconds after), or a rule called `escalate()` |

So `burst` (40) wins even while someone watches the dashboard, and
`deep_sleep` (5) only runs when nothing else is active.

**Switching a level on from a rule.** Leave `when` out and call
`escalate()` from any rule:

```lua
watch("disk_storm", {
    when   = function() return disk.write_bytes_per_sec > 500 * 1024 * 1024 end,
    action = function() escalate("burst", 300) end,   -- 5 minutes of 2 Hz
})
```

**Fields.** `name`, `interval` and `priority` are required. `name` uses
letters, digits, `_` or `-`, can't be L1–L3, and must be unique.
`interval` is 0.1–86400 s. `priority` is an integer from -1000 to 1000;
one below L1's 0, or at 0 with an interval no shorter than L1's, can
never be entered, and the daemon says so. `when`, `hold` (default 0) and `storage_mb`
(default 50) are optional. An invalid level is skipped with a message
in the daemon log, and the other levels still load. A `when` that
doesn't compile is also logged; that level can then only be switched on
with `escalate()`.

**Where the data goes.** Samples taken at a custom level are stored in
that level's own ring file and carry its id in their `level` field.
`/api/levels` maps ids to names, and `/api/range?level=<name>` reads one
level. The dashboard shows the current level and includes every level
in its history chart.

## What each level collects

Each level reads its own set of metrics, `metrics:` under the level:

```yaml
collection:
  l1: { metrics: minimal }                  # the heartbeat: five groups
  l3: { metrics: [standard, cpu.cores] }    # every total, and each core
  levels:
    - { name: burst, interval: 0.5, priority: 40, metrics: [disk, disk.devices] }
```

| Set | Holds |
|-----|-------|
| `minimal` | `cpu`, `mem`, `swap`, `load`, `uptime` |
| `standard` | every group: the above and `disk`, `net`, `proc`, `entropy`, `self`, `thermal`, `tcp`, `udp`, `icmp`, `fs`, `clock`, `cgroup`, `zfs`, `jails`, `gpu`, `zpool` |
| `full` | `standard` and the per-entity lists `cpu.cores`, `disk.devices`, `net.interfaces`, `fs.mounts`, `proc.top`, `zfs.pools`, `jails.list`, `zfs.datasets`, `gpu.devices`, `zpool.pools`, `zpool.vdevs`, `zpool.datasets` |

A list may name sets, groups and lists. Every set includes `minimal`
(the thresholds are checked against it), and a list brings its group
(`disk.devices` reads `disk`). The defaults, L1 `standard` and L2, L3
and custom levels `full`, read what earlier versions read. The file
watcher, when enabled, runs at every level. An unknown name is logged
and the level keeps its default.

A tick reads the set of the level it slept at, or of the level a client
or a request has raised it to since. Each sample says what it has
(`groups` in the JSON; the dashboard and the TUI mark the rest "not
collected at this level"). A rate (CPU, disk, network, TCP and UDP, and
the per-core, per-disk and per-interface rates) is the change between
two reads in a row: on the daemon's first tick, and on the first tick of
a level that reads it after one that did not, there is only a baseline
and the sample leaves the group out.

**Rules.** A `when` that reads a group or list the sample does not have
skips the rule for that tick: it is not an error, and the rule's
`for_ticks` count stays where it was. A rate's first read passes in a
tick and is not logged; a level that does not collect what a rule reads
is, once per rule:

```
budyk: rule 'io' skipped while the level does not collect what it reads: rules.lua:3: disk is not collected at this level
```

`collected("disk")` or `collected("disk.devices")` tells a rule what the
sample has. An action that reads what is missing fails with the same
message; a custom level's `when` that does counts as false.

**Modes.** `collection.mode` changes the levels themselves:

| Mode | Behaviour |
|------|-----------|
| `adaptive` | the default: the levels as described above |
| `always` | L3 all the time, like an always-on monitor; the L2 and L1 rings get folded records. A custom level of higher priority still wins |
| `on-demand` | collect only while someone looks: a dashboard or TUI (and `grace_period` after), or a custom level switched on in the meantime. Thresholds raise no level, L1 and L2 collect nothing, and samples go to the hot buffer only: nothing is written to the rings, whose earlier history stays readable |

### NVIDIA GPUs

budyk reads NVIDIA GPUs by running the driver's own `nvidia-smi`, on
Linux and FreeBSD alike. It is off until you turn it on:

```yaml
collection:
  gpu:
    enabled: true
    nvidia_smi: nvidia-smi      # a name in PATH, or the full path
    interval: 5                 # seconds; the least between two runs
```

Each card then has its utilisation, memory, temperature, power, power
limit and fan speed, in the rules, the dashboard, the TUI, `/metrics`
and the history.

- **The ticks do not wait for it.** A thread of its own runs
  `nvidia-smi` shortly before the tick that needs the reading. Ticks
  within `interval` of a run have the same reading again.
- **When it fails** (the driver not loaded, no card, not installed) the
  `gpu` group is left out of the samples, the log says why once, and
  budyk tries again a minute later. A run is killed after 20 s, and a
  driver that hangs does not keep budyk from stopping.
- **Under systemd** the unit's `PrivateDevices=yes` hides
  `/dev/nvidia*`. Run `systemctl edit budyk` and add `[Service]` and
  `PrivateDevices=no`. The device files have to be there already
  (`nvidia-persistenced` makes them, for one): the unit does not let
  `nvidia-smi` make them itself.
- **In a container:** the Docker image has no `nvidia-smi`, and the
  driver's needs glibc, which the image (Alpine) does not have. Run
  budyk on the host to read its GPUs.

This is tested against a stand-in that prints what `nvidia-smi` is
documented to, not on a machine with a GPU. AMD and Intel GPUs are not
read.

### ZFS pools' space and disks

The `zfs` group has what the kernel module publishes: the ARC, each
pool's state, each dataset's I/O. How full a pool is, what each of its
disks reads, writes and fails at, and how much space each dataset takes,
only ZFS's own `zpool` and `zfs` tell, so budyk runs those. It is off
until you turn it on:

```yaml
collection:
  zpool:
    enabled: true
    zpool_path: zpool           # a name in PATH, or the full path
    datasets: true              # the datasets' space too
    zfs_path: zfs               # what tells it
    interval: 30                # seconds; the least between two runs
```

Each pool then has its size, its allocated and free space, its
fragmentation, its I/O and its errors. Each vdev (a disk, or the mirror,
raidz or draid it is in) has its state, its I/O and its read, write and
checksum errors. Each dataset (a file system or a volume) has the space
it uses, what is left to it, what its snapshots hold and its quota. They
are in the rules, the dashboard, the TUI, `/metrics` and the history.

- **The ticks do not wait for it**, and a failure leaves the `zpool`
  group out, as with [the GPUs](#nvidia-gpus). The rates are the change
  between two runs, so the first run only has the ticks wait for the
  second, some 2 s later.
- **It needs no root.** ZFS lets every user read this through `/dev/zfs`.
- **OpenZFS 2.2 or later** tells the vdevs' I/O and errors; FreeBSD 14
  and 15 have it. With an older one the pools still have their space,
  the rest is `nil`, and the log says so once.
- **Space is counted as `zpool list` counts it:** a raidz with its
  parity, a mirror once. So a pool's `free` is not what a dataset has
  left: that is the dataset's `available`.
- **A dataset's space is `zfs list`'s:** `used` has its snapshots' and
  its children's in it, `available` is what its quota and the pool leave
  it, and `used_percent` is `used` of the two. `used_by_snapshots` is
  what deleting all of its snapshots would free. Snapshots are not
  listed one by one.
- **Many datasets:** the first 256 by name are listed, the totals count
  every one. If `zfs list` takes too long, budyk leaves the datasets out
  and tries again every 10 minutes; `datasets: false` does without them.
  If `zfs` fails, the pools and disks stay.
- **I/O is counted at the disks.** Both halves of a mirror's write
  count, and a mirror's or a raidz's rate is its disks' summed.
- **Errors** are counted since the pool was imported or `zpool clear`
  was run, as `zpool status` shows them.
- **Left out:** cache devices and spares not in use, for which ZFS keeps
  no such counters. What the cache devices do is in the `zfs` group
  (`l2_*`).
- **Under systemd** the unit's `PrivateDevices=yes` hides `/dev/zfs`.
  Run `systemctl edit budyk` and add `[Service]` and
  `PrivateDevices=no`.
- **In a container:** the Docker image has no `zpool` and no `zfs`. Run
  budyk on the host.

```lua
watch("pool_filling", {
    when = function()
        for name, p in pairs(zpool.pools) do
            if (p.used_percent or 0) > 80 then return true end
        end
        return false
    end,
    message = "a ZFS pool is over 80% full",
})

watch("disk_errors", {
    when = function()
        for name, v in pairs(zpool.vdevs) do
            if v.read_errors + v.write_errors + v.checksum_errors > 0 then return true end
        end
        return false
    end,
    message = "a ZFS disk has errors: see zpool status",
})

watch("dataset_filling", {
    when = function()
        for name, d in pairs(zpool.datasets) do
            if d.quota and d.used_percent > 90 then return true end
        end
        return false
    end,
    message = "a ZFS dataset is close to its quota",
})
```

## Rules

Point `rules.path` at a `.lua` or `.yaml` file. After editing it, send
`SIGHUP` (`service budyk reload`, `systemctl reload budyk`, or `kill -HUP
<pid>`) to reload without a restart. Per-rule cooldowns carry over the
reload.

### Lua

```lua
watch("high_cpu", {
    when      = function() return cpu.total_percent > 90 end,
    for_ticks = 5,           -- consecutive ticks the condition must hold (default 1)
    cooldown  = 60,          -- ticks to stay quiet after firing (default: for_ticks)
    severity  = "warning",   -- "info" | "warning" (default) | "critical"
    message   = "CPU above 90%",   -- default: the rule name
})

-- A function action, for anything beyond a fixed message:
watch("swap_under_load", {
    when   = function() return swap.used_percent > 80 and load.avg_1m > cpu.count end,
    action = function()
        alert("swap_under_load", "critical",
              string.format("swap %.0f%% used, load %.2f", swap.used_percent, load.avg_1m))
    end,
})
```

`when` is required. It returns `true` to fire (once it has held for
`for_ticks` ticks in a row) and `false` to reset that streak. `nil`
means "cannot tell on this tick", a device that is not there, say:
the tick is skipped and the streak kept (spec §3.6.5). A `when` that
returns nothing at all, an `if` without an `else`, counts as `false`.

After firing, a rule stays quiet for `cooldown` ticks: as many as
`for_ticks` unless set, `cooldown = 0` for none. `for_ticks` and
`cooldown` are whole numbers; anything else is an error.

`action` is one of these, or a list of them run in order
(`action = { alert, escalate }`):

| `action` | On fire |
|----------|---------|
| `alert` or `"alert"` (default) | Raises an alert with `message` and `severity`: logged, sent to every alert channel and to the dashboards, and kept for `/api/alerts`. |
| `"log"` | Writes `[budyk] <message>` to the daemon log. |
| `escalate` or `"escalate"` | Keeps L3 on for 60 s. |
| a function | Calls it with no arguments. `severity` and `message` aren't used. |
| `exec(cmd)` | With `exec` enabled, runs `cmd` (see below). |

`exec()` written in the rules file, outside any `when` or action, runs
nothing: it checks the command (enabled, absolute path, the allowlist)
and returns it as an action, so `action = { alert, exec("/usr/local/bin/drop-caches.sh") }`
alerts and then runs the script each time the rule fires.

Anything else is an error: loading stops at that rule, and the daemon
log shows the file, line and rule name. Rules defined above it stay
active.
[`rules/examples.lua`](rules/examples.lua) has more examples.

Functions available to rules:

| Function | Purpose |
|----------|---------|
| `alert(name, severity, message)` | Raise an alert: logged, sent to every configured channel and to the dashboards, kept for `/api/alerts`. `severity` is `"info"`, `"warning"` (default) or `"critical"`. The name is cut to 256 bytes and the message to 4096, marked `… (N bytes cut)`; past 256 alerts in one tick the rest reach the log and the channels, not the dashboards. |
| `print(...)` | Write to the daemon log (the bytes written count against `rules.limits.instructions`, as an `alert()`'s do and `collectgarbage()` counts the heap it walks; `collectgarbage("stop")` and the tuning options are not available). |
| `exec(cmd [, timeout_s])` | Run a program: a string or an argv table, absolute path, 30 s timeout by default (in the rules file itself it returns the command as an action instead, see above). **Off by default.** Enable with `rules.exec.enabled` or `--enable-exec`, and restrict it with `rules.exec.allow`; a budyk built with `-DENABLE_EXEC=OFF` has none. The command runs in the background: the call returns `{ queued = true }` at once (or `{ queued = false, error = "exec queue full" }`), the rules carry on, and the outcome is logged. To run it inline and get its result, `exec(cmd, { timeout = 5, wait = true })` returns `{ ok, exit_status, signal, timed_out, elapsed_seconds }`; the tick waits, so that timeout is capped at 60 s. |
| `freeze(pid)` / `unfreeze(pid)` | Send `SIGSTOP` / `SIGCONT`. **Off by default.** Enable with `rules.freeze.enabled` or `--enable-freeze`, and restrict by process name with `rules.freeze.allow`. |
| `collected(name)` | Whether the sample has a group (`"disk"`, `"self"`) or list (`"disk.devices"`); see [What each level collects](#what-each-level-collects). Raises for an unknown name. |
| `escalate(level [, seconds])` | Keep a collection level active for `seconds` (default 60): a [custom level](#custom-levels)'s name, `"L2"` or `"L3"`. Takes effect for the current sleep. Raises for an unknown level. |

Metrics are refreshed every tick as globals:

| Global | Fields |
|--------|--------|
| `cpu` | `total_percent`, `count`, `user_percent`, `system_percent`, `iowait_percent`, `irq_percent`, `steal_percent`, `idle_percent` |
| `mem` | `total`, `available`, `available_percent` |
| `swap` | `total`, `used`, `used_percent` |
| `load` | `avg_1m`, `avg_5m`, `avg_15m` |
| `disk` | `read_bytes_per_sec`, `write_bytes_per_sec`, `device_count` |
| `net` | `rx_bytes_per_sec`, `tx_bytes_per_sec` (the devices' interfaces: a NIC, Wi-Fi, a VM's virtio, but not an SR-IOV VF under another device, which has its traffic; not a veth, bridge, bond, VLAN, tun/tap, epair or WireGuard interface, whose traffic a device carries too; every interface's when there is no device, as in a container), `interface_count` (every one but loopback) |
| `proc` | `total`, `running`, `sleeping`, `blocked`, `stopped`, `zombie`, `threads` |
| `entropy` | `available_bits`, `present` |
| `thermal` | `max_celsius`, `sensor_count`, `present` (the ACPI zones and the hwmon chips; not drivetemp, whose read is a command to the drive; a reading of +127 or -128 °C, an input with nothing wired to it, or a sensor that says it is faulty is none) |
| `tcp` | `established`, `time_wait`, `active_opens_per_sec`, `passive_opens_per_sec`, `retransmits_per_sec`, `in_segments_per_sec`, `out_segments_per_sec`, `in_errors_per_sec`, `present` |
| `udp` | `in_datagrams_per_sec`, `out_datagrams_per_sec`, `no_port_per_sec`, `in_errors_per_sec`, `present` |
| `icmp` | `in_msgs_per_sec`, `out_msgs_per_sec`, `in_errors_per_sec`, `in_dest_unreachs_per_sec`, `present` (ICMP over IPv4) |
| `fs` | `count`, `max_used_percent`, `max_inodes_used_percent`, `present` |
| `clock` | `offset_ms`, `max_error_ms`, `synced`, `present` |
| `cgroup` | `memory_limit`, `memory_used` (the inactive page cache left out), `memory_available`, `memory_available_percent`, `memory_limited`, `cpu_limit` (CPUs), `cpu_percent` (of the limit), `cpu_throttled_percent` (of the quota's periods), `oom_kills` (since the last tick), `present`: the cgroup budyk runs in, in a container the container's (Linux, cgroup v2 or v1). Each limit is the lowest of its own and its parents', and no more than the host has: without one, the host's memory and CPUs, and `memory_limited` / `cpu_limited` false. `mem` and `cpu` stay the host's |
| `zfs` | `arc_size`, `arc_target` (the size the ARC aims at), `arc_min`, `arc_max`, `arc_hits_per_sec`, `arc_misses_per_sec`, `arc_hit_percent` (of the lookups since the last tick; 100 with none), `l2_size`, `l2_hits_per_sec`, `l2_misses_per_sec` (the L2ARC: 0 without one), `arc_data_size`, `arc_metadata_size` (what of the ARC is files' and volumes' blocks, and ZFS's own), `arc_compress_ratio` (the blocks held, uncompressed over as held; 1 with none), `arc_demand_hits_per_sec`, `arc_demand_misses_per_sec`, `arc_demand_hit_percent` (the lookups something waited for: no prefetches), `arc_throttles_per_sec` (writes held back because memory was short), `l2_device_size` (what `l2_size` takes on the cache devices), `l2_read_bytes_per_sec`, `l2_write_bytes_per_sec` (from and to them), `l2_errors` (failed reads, writes and checksums there since ZFS was loaded), `pools` (imported), `pools_unhealthy` (whose state is not `ONLINE`), `datasets` (those with I/O counters: a mounted filesystem, a volume, a mounted snapshot), `read_bytes_per_sec`, `write_bytes_per_sec`, `reads_per_sec`, `writes_per_sec` (their I/O summed, as applications ask for it: a read the ARC answers counts, a write counts when it is made, before compression; a dataset new since the last tick or mounted anew moves nothing), `present` (false without ZFS loaded) |
| `jails` | `count` (a dying jail left out), `vnet` (those with a network stack of their own), `processes` (in a jail), `cpu_percent` (theirs, of the host's CPUs, since the last tick), `rss_bytes` (summed: a page shared by two processes counts twice), `present` (false on Linux). FreeBSD: a budyk not root on a system that hides other users' processes (`security.bsd.see_other_uids` or `see_other_gids` 0, `see_jail_proc` 0, mac_seeotheruids) leaves the group out |
| `gpu` | `count`, `max_util_percent` (the busiest card's), `max_memory_percent` (the fullest card's, of its own memory), `max_celsius`, `power_watts`, `memory_total`, `memory_used` (summed), `present` (false unless [`collection.gpu`](#nvidia-gpus) is on) |
| `zpool` | `count` (pools), `disks` (disks, partitions and files), `disks_unhealthy` (of them, not `ONLINE`), `max_used_percent` (the fullest pool's), `max_fragmentation_percent`, `size`, `allocated`, `free` (summed), `read_bytes_per_sec`, `write_bytes_per_sec`, `reads_per_sec`, `writes_per_sec` (the disks'), `errors` (reads, writes and checksums that failed), `dataset_count`, `max_dataset_used_percent` (the fullest dataset's), `used_by_snapshots` (summed; the three are `nil` where `zfs` was not read), `present` (false unless [`collection.zpool`](#zfs-pools-space-and-disks) is on) |
| `self_` | `rss_bytes`, `peak_rss_bytes`, `cpu_user_seconds`, `cpu_system_seconds` |
| `uptime_seconds` | number |
| `files` | `files["/path"].modifies`, `.deletes`, `.tampered` (with `security.file_watch` on: an entry for every watched path, and a rule reading it runs when one changes, between ticks too; an empty table otherwise, so a shared rules file runs everywhere) |

Inside some of them, the newest sample's per-entity detail as read-only
collections: `cpu.cores` (an array: `#cpu.cores`, `cpu.cores[1].iowait_percent`;
`id`, the CPU's number, which skips an offline one),
`disk.devices["sda"]` (`read_bytes_per_sec`, `write_bytes_per_sec`,
`reads_per_sec`, `writes_per_sec`, `busy_percent`),
`net.interfaces["eth0"]` (`rx/tx_bytes_per_sec`, `rx/tx_packets_per_sec`,
`rx/tx_errors_per_sec`, `rx_drops_per_sec`, `up`: the interface set up,
not its link; a pulled cable leaves it true), `fs.mounts["/var"]`
(`type`, `device`, `total_bytes`, `used_bytes`, `avail_bytes`,
`used_percent`, `inodes_total`, `inodes_used`, `inodes_used_percent`)
and `proc.top`, an array of the top 10 processes by CPU and the top 10
by memory, each once, busiest first (`pid`, `name`, `state`, `threads`,
`cpu_percent` of one CPU over the last interval, `rss_bytes`; kernel
threads are left out), `zfs.pools["tank"]` (`state`: `ONLINE`,
`DEGRADED`, `FAULTED`, `OFFLINE`, `REMOVED`, `UNAVAIL`, `SUSPENDED` as
ZFS names it; `online`), `zfs.datasets["tank/home"]` (`read_bytes_per_sec`,
`write_bytes_per_sec`, `reads_per_sec`, `writes_per_sec`; a snapshot's
name has its `@`), `gpu.devices[0]` (by the card's index, from 0: `index`,
`name`, `uuid`, `util_percent`, `memory_total`, `memory_used`,
`memory_percent`, `celsius`, `power_watts`, `power_limit_watts`,
`fan_percent`, `nil` for what the card does not report),
`zpool.pools["tank"]` (`state`, `online`, `size`, `allocated`, `free`,
`used_percent`, `fragmentation_percent`, `disks`, `disks_unhealthy`,
`read_bytes_per_sec`, `write_bytes_per_sec`, `reads_per_sec`,
`writes_per_sec`, `errors`; `nil` for what `zpool` does not tell),
`zpool.vdevs["tank/mirror-0"]` and `zpool.vdevs["tank/sda"]` (the pool's
name, `/` and the vdev's as `zpool status` has it: `state`, `online`,
`leaf` (a disk), `depth` (0 right under the pool), `size`, `allocated`
(`nil` with a depth), the four rates, `read_errors`, `write_errors`,
`checksum_errors`), `zpool.datasets["tank/home"]` (`volume`, `used`,
`available`, `used_percent`, `referenced`, `used_by_snapshots`, `quota`,
`nil` without one) and `jails.list["www"]` (`jid`, `hostname`,
`path`, `vnet`, `processes`, `cpu_percent` of the host's CPUs,
`rss_bytes`, and `racct` and `net`: the jail's RACCT and its network
traffic read, see below).
`gpu.devices` holds the first 64 cards;
`disk.devices`, `net.interfaces`, `fs.mounts`, `zfs.pools`, `zfs.datasets`, `zpool.pools`, `zpool.vdevs`, `zpool.datasets` and `jails.list` hold the first 256 of
each, in the kernel's order (the pools and the datasets by name, the vdevs pool by pool, the jails by jid), and the disk, network
and datasets' totals follow 1024 devices or datasets of each kind; past that the log says so once.
A device that is gone is `nil`; iterate with `ipairs` / `pairs`:

```lua
watch("partition_full", {
    when = function()
        for mount, m in pairs(fs.mounts) do
            if m.used_percent > 95 then return true end
        end
        return false
    end,
    severity = "critical",
})
```

A group or list the current level does not collect skips the rule; see
[What each level collects](#what-each-level-collects).

**A jail's resource limits (FreeBSD).** With RACCT on
(`kern.racct.enable=1` in `/boot/loader.conf`, read at boot) and budyk
run as root, each `jails.list` entry has `racct` true and what the
kernel accounts to the jail: `memoryuse`, `vmemoryuse`, `swapuse`
(bytes), `maxproc` (processes), `nthr` (threads), `openfiles`, `pcpu`
(% of one CPU, the kernel's decaying average: 400 is four CPUs),
`readbps`, `writebps` (bytes a second), `readiops`, `writeiops`. Each
has its limit beside it, `memoryuse_limit` and so on: the lowest of the
jail's own rctl(8) rules that enforce it (`deny`, `throttle`, a signal;
not `log` or `devctl`, and not a rule per process, `/process`), or
`math.huge` with none, so a comparison needs no test for one. Without
RACCT (off, or budyk not root: the kernel tells its usage to root
only) `racct` is false, every field `nil`, and the log says why once.

```lua
watch("jail_near_memory_limit", {
    when = function()
        for name, j in pairs(jails.list) do
            if j.racct and j.memoryuse > 0.9 * j.memoryuse_limit then return true end
        end
        return false
    end,
    severity = "warning",
})
```

**A VNET jail's network traffic (FreeBSD).** With budyk run as root, the
`jails.list` entry of a jail with a network stack of its own (`vnet`)
has `net` true and `rx_bytes_per_sec`, `tx_bytes_per_sec`,
`rx_packets_per_sec`, `tx_packets_per_sec`: what the jail's interfaces
received and sent. They are its end of an epair(4) or netgraph pair and
the network cards given to it, not a bridge, VLAN or tunnel over them;
with none of these, every interface but the loopback. `net` is false and
the rates `nil` in the first tick, when the jail's interfaces change,
and for a jail on the host's network stack, whose traffic FreeBSD does
not count apart. Only a process attached to the jail can read these
counters, so budyk starts a helper before it reads its config (`budyk:
jail traffic` in ps(1)), which at each read sends a child into each VNET
jail for a moment; the jail's root cannot trace it. The tick waits for
them 100 ms at most: with many jails, or one that does not answer, the
rates are a tick late or missing from it. Run as another user, budyk
says once that the traffic is root's to read. Where no level reads
`jails.list`, there is no helper.

```lua
watch("jail_sends_a_lot", {
    when = function()
        for name, j in pairs(jails.list) do
            if j.net and j.tx_bytes_per_sec > 50e6 then return true end
        end
        return false
    end,
    for_ticks = 60,
    severity = "warning",
})
```

Rules run in a sandbox that has only the base library, `math`, `string`
and `table`. `io`, `os`, `require`, `load`, `loadfile`, `dofile` and
`string.dump` are not available, and the rules file is read as text
(not as precompiled bytecode).

A rule cannot stall the daemon. Each call into Lua (a `when`, an
action, a custom level's `when`, the rules file being loaded) may run
at most `rules.limits.instructions` VM instructions (default 1 000 000,
about 10 ms), and the engine may hold at most `rules.limits.memory_mb`
(default 16). Work the count does not see, such as comparing two long
strings (one instruction, however long they are), is held to the
thread's CPU time: 1 µs for each instruction of the limit, 1 s at the
default. A rule that overruns gets an error logged once and is
skipped on that tick; the other rules and collection carry on.
Library work done in C counts too: the pattern functions (`find`,
`match`, `gmatch`, `gsub`) charge their steps, and `table.move` its
moves. A `pcall` cannot catch the limit and go on. Because Lua runs
finalizers with its hooks off, `setmetatable` refuses `__gc`. For the
same reason `table.concat`, `insert`, `remove` and `sort` refuse a table
with `__len`, `__index` or `__newindex`, since in C those loops are not
counted.

### YAML

For simple threshold rules:

```yaml
- name: disk_busy
  when: "disk.write_bytes_per_sec > 200000000"   # Lua expression
  for_ticks: 3
  cooldown: 60
  severity: critical        # info | warning | critical
  action: alert             # alert | log | escalate (the alert, and L3 for a minute)
  message: "Disk writes above 200 MB/s"
```

Each entry is converted to a `watch()` call when the file is loaded. A
severity or an action that is none of those, a `for_ticks` that is not
a whole number, a key that is not one of the seven above (a typo), one
given twice, or a list where a value belongs is an error naming the
rule, and the file is not loaded; a `when` that does not parse names
the rule and its line. A key with no value (`message:`) is one left
out. The file holds one YAML document (nothing after a `---`): the
list, or a mapping whose one key `rules:` holds it.

### Suggested rules

```sh
budyk suggest-rules --config config.yaml --window 7d --output suggested.lua
```

This reads the collected history (the L2 and L1 rings: every L1
interval is there, whether anyone was looking or not; each record
weighs the time it stands for, so an hour at L2 counts as an hour) and
writes `watch()` rules with thresholds derived from it, each to fire
when its condition holds 5 ticks in a row (3 for memory). From the
per-disk history it adds a rule for each disk that did any I/O: busy
above 90 % for longer than the longest such stretch in the window (in
L2 ticks, 10 at least), the 32 busiest; the file says why when there is
none (the history off, or only L1's `standard` ticks). A threshold
that would land inside what the host does every day (a CPU at 99 %, a
host running on swap) is a comment saying so, not a rule. The file is
loaded as `budyk serve` would load it with this config (exec on or off,
its allowlist, the limits, the custom levels) before it is written; a
window with no samples writes nothing, exit 1. Review the rules before
use. `--ai` sends the statistics (no host names, no addresses; the
disks by the kernel's names) to the LLM
through `curl(1)`, which must be on the `PATH`; a reply that does not
load that way, or holds a control byte, is refused. `--json` writes the
local suggestions one by one (`window`, `samples`, `header`, and
`items`: each with what it is `about`, whether it is a `rule` or a
comment, and its Lua `text`): what the dashboard shows.

The dashboard's **Rule suggestions** section does the same from the
browser: pick a window, press *Suggest rules*, and the daemon runs
`budyk suggest-rules --json` on its own rings (this binary, its config;
one run at a time, at nice 10, up to 2 minutes). Each rule can be
edited, accepted or rejected; the accepted ones are put together to
copy or to download as `suggested-rules.lua`. Nothing is written to
the rules file: add them to it and reload (`SIGHUP`). The LLM's
suggestions stay with the command line.

### Checking the ring files

```sh
budyk fsck --config config.yaml        # or: budyk fsck /var/db/budyk
budyk fsck --repair /var/db/budyk      # with the daemon stopped
```

`fsck` reads every ring file in the data directory and reports per ring
the records, their time span and any problem: damaged records (skipped
on read; nothing to repair), records of the wrong level, a clock that
stepped back. The one thing it repairs is a record written but not yet
counted, which a crash between the write and the index update leaves
behind; `budyk serve` also does that on start. Exit status: 0 clean,
1 repaired, 4 problems left, 8 the check could not run. A check can
run next to the daemon; `--repair` needs it stopped, and so does a
second daemon: `budyk serve` locks `budyk.lock` in the data directory.

### The per-entity history

Each core, disk, interface, filesystem, ZFS pool, dataset and vdev, jail
and GPU, and the top processes, are kept in two rings of their own: `tier2-detail.ring` at the L2 cadence
and `tier3-detail.ring` at the L1 cadence (`storage.tier2_detail_max_mb`,
100, and `tier3_detail_max_mb`, 50; 0 leaves a ring out). A tick stores
the lists its [metric set](#what-each-level-collects) reads: L2 and L3
read them by default, L1 (`standard`) does not, so an idle host writes
none and the history has the stretches when a dashboard was open, an
anomaly raised the level, or a level set to read them ran. L3 and the
custom levels are folded into one tick per L2 and per L1 interval: per
entity the mean of its rates and percentages, the fullest a filesystem
or a dataset was, the worst state a pool or a disk was in, a dataset's
mean I/O, a jail's mean CPU and RSS and its most processes (its RACCT: the mean of the rates, the most of the
amounts, the last limits; its traffic: the mean), and the top 10 processes by mean CPU and by largest RSS. Records
are 1 KiB; a tick of a small server takes three or four, so 100 MiB
holds about a week of its L2 ticks.

```sh
curl -s 'http://127.0.0.1:8080/api/detail?kind=disks&name=sda&since=1767225600000000000'
curl -s 'http://127.0.0.1:8080/api/detail?kind=processes&until=1767229200000000000&limit=1'
```

## Alerts

Every alert is written to the daemon log (`budyk alert: critical
disk_full: ...`), pushed to open dashboards, which list the latest, and
kept for `/api/alerts` (the last 100, in RAM). It is also sent to the
channels under `alerts.channels`; if one fails, the rest still get the
message. Sending happens
on a separate thread: a channel that is slow or down never delays
collection. The queue holds 256 alerts; beyond that, new ones are
dropped and logged until it drains.

| `type` | Destination |
|--------|-------------|
| `ntfy` | ntfy.sh or a self-hosted ntfy server |
| `discord` | Discord webhook |
| `telegram` | Telegram Bot API (chat, group or channel) |
| `smtp` | E-mail through an SMTP / SMTPS relay (`smtp://` with a `token` requires STARTTLS) |
| `twilio` | SMS through Twilio |
| `slack` | Slack incoming webhook (Mattermost's too) |
| `webhook` | one JSON object to a URL of your own: `source`, `host`, `time`, `severity`, `rule`, `message`; with a `token`, as a bearer |
| `pagerduty` | a PagerDuty Events API v2 event, one incident per rule and host (`dedup_key` `budyk:<host>:<rule>`) |

See [`config.example.yaml`](config.example.yaml) for the fields each type
needs. A channel of an unknown type, or without a field its type needs,
is left out when the config loads and named in the log, so the start-up
line's "registered N alert channel(s)" counts channels that can send.

## HTTP API

| Method | Path | Auth | Returns |
|--------|------|------|---------|
| `GET` | `/api/health` | no | status, version, hostname |
| `POST` | `/api/auth/login` | no | body `{"password": "..."}` as `application/json`, same origin; sets the `budyk_session_<tag>` cookie |
| `POST` | `/api/auth/logout` | no | clears the session |
| `GET` | `/api/samples` | yes | the newest 300 samples of the in-memory buffer (the catch-up's size); `?last=N` the newest N, up to the buffer |
| `GET` | `/api/range` | yes | stored history: `since`, `until` (nanoseconds since the epoch), `limit` (up to 5000), and either `level` (`L1`–`L3`, a custom level's name, or `all` for every level merged and thinned over the window) or `tier` (`1` = L3 samples, `2` = L2, `3` = L1) |
| `GET` | `/api/detail` | yes | the per-entity history: `{"count":N,"ticks":[{"ts","level","folded","cores","disks","interfaces","filesystems","processes","pools","jails","datasets","gpus","zpools","vdevs","dataset_space"}]}`, each list as in the live `detail`; `kind` (`cores`, `disks`, `interfaces`, `filesystems`, `processes`, `pools`, `jails`, `datasets`, `gpus`, `zpools`, `vdevs`, `dataset_space`, comma-separated, or the rules' names), `name` (one entity: a core's or a GPU's number, a disk's or interface's name, a mount point, a process's, a pool's, a jail's, a dataset's or a vdev's (`tank%2Fsda`) name; percent-encoded), `since`, `until`, `level` (`all`, the default, `L2` or `L1`), `limit` (ticks, 300 by default, up to 2000, fewer when they are wide: some 10 000 rows in all) |
| `GET` | `/api/alerts` | yes | the latest 100 alerts (RAM only), oldest first: `ts`, `severity`, `rule`, `message`; new ones also come over `/api/ws` as `{"alerts":[...]}` |
| `GET` | `/api/levels` | yes | every level: `id` (the value of a sample's `level`), `name`, `interval_ms`, `priority`, `builtin`, `collects` (false for L1 and L2 in on-demand mode), `metrics` (its set, by name) |
| `POST` | `/api/suggest` | yes | starts the rule suggestions over `window` (`7d` by default, up to a year), same origin: 202, or 409 while a run goes on |
| `GET` | `/api/suggest` | yes | how the last run went: `state` (`none`, `running`, `done`, `failed`), `window`, `started`, `finished` (ns), and `result` (`suggest-rules --json`'s object) or `error` |
| `GET` | `/api/ws` | yes | WebSocket live stream |
| `GET` | `/metrics` | token | the newest readings in Prometheus's text format or OpenMetrics' (below) |

"Auth" applies only when `web.auth.enabled` is `true`.

### Prometheus

`GET /metrics` serves what budyk read last, in the format the scraper
asks for in its `Accept` header:
- **OpenMetrics (version 1.0.0):** where the header names
  `application/openmetrics-text` and does not prefer `text/plain`, as
  Prometheus's own does. It adds each family's unit and an end mark
  (`# EOF`), so a scrape cut short is not taken for a whole one.
- **Prometheus's text format (version 0.0.4):** otherwise, for `curl`
  and a browser too.

The series are the same in both:
- **Totals:** every group's, such as `budyk_cpu_usage_percent`,
  `budyk_memory_available_bytes`, `budyk_disk_read_bytes_per_second`
  and `budyk_zfs_pools_unhealthy`.
- **Lists:** each core, disk, interface, filesystem, ZFS pool, dataset
  and vdev, jail and GPU, as a labelled series:
  `budyk_disk_device_busy_percent{device="sda"}`,
  `budyk_filesystem_used_percent{mountpoint="/",fstype="ext4",device="/dev/sda1"}`,
  `budyk_zfs_dataset_write_bytes_per_second{dataset="tank/home"}`,
  `budyk_jail_cpu_percent{jail="www"}`; with RACCT,
  `budyk_jail_racct{jail="www",resource="memoryuse"}` and, for each
  limit, `budyk_jail_racct_limit{jail="www",resource="memoryuse"}`; for
  a VNET jail, `budyk_jail_network_receive_bytes_per_second{jail="www"}`
  and three more; `budyk_gpu_temperature_celsius{gpu="0"}`, the card's
  name and uuid in `budyk_gpu_info`, and no series for a value the card
  does not report; `budyk_zpool_free_bytes{pool="tank"}`,
  `budyk_zpool_vdev_checksum_errors{pool="tank",vdev="sda"}` and
  `budyk_zpool_dataset_used_bytes{dataset="tank/home",type="filesystem"}`.

The top processes are left out, because their pids come and go.

**A scrape is not a client.** It does not wake collection, raise the
level or count as a watching client: it is served each group's newest
reading.
- **When each was read:** `budyk_last_read_timestamp_seconds{group="cpu"}`
  says when budyk last read each group and each list, so
  `time() - budyk_last_read_timestamp_seconds` is a reading's age.
- **What an idle budyk serves:** one in the default adaptive mode reads
  its totals every 5 minutes (L1) and its lists only while L2 or L3
  runs.
- **For a scraper's cadence:** set `collection.l1.interval` (and
  `l1.metrics: full` for the lists) to the scrape interval, or
  `collection.mode: always`.
- **Stale readings:** a group or list not read for twice the slowest
  level's interval is left out, so its series end in Prometheus. Only its
  timestamp stays.
- **Absent things:** `budyk_group_present{group="zfs"}` is 0 on a host
  without ZFS, jails or a cgroup, or with the GPUs or `zpool` off.

Without a password, `/metrics` is open, as the rest of the API is. With
`web.auth.enabled`, Prometheus cannot log in, so it sends a token: put a
random one in a file that only budyk's user and Prometheus can read, and
name the file in the config.

```sh
openssl rand -hex 32 > /usr/local/etc/budyk/metrics.token
chmod 600 /usr/local/etc/budyk/metrics.token
```

```yaml
web:
  metrics:
    token_file: /usr/local/etc/budyk/metrics.token
```

```yaml
# prometheus.yml
scrape_configs:
  - job_name: budyk
    authorization:
      credentials_file: /etc/prometheus/budyk.token
    static_configs:
      - targets: ["db1.example:8080"]
```

How the token is checked:
- **Which requests need it:** with a token file set, a scrape needs the
  token even without a password. A logged-in browser's session is let
  in too.
- **What it opens:** `/metrics` only.
- **Length:** it must be 16 bytes or more of printable ASCII.
- **When it is read:** once, at start; a new token takes a restart.
- **A bad file:** a file serve cannot read, or a token too short, stops
  serve with the reason. A file open to group or others is warned about.

## Signals

| Signal | Effect |
|--------|--------|
| `SIGHUP` | Reload the rules file. |
| `SIGTERM`, `SIGINT` | Save rule state and shut down cleanly. |

## Platforms

- **FreeBSD 14.5, 15.1, 15.2:** primary target, built and tested in CI.
- **FreeBSD aarch64:** cross-compiled; the release binary passes the
  smoke scripts in an emulated arm64 FreeBSD 14.5 before it is published.
- **Linux:** built and tested in CI on Ubuntu.

Other versions and systems aren't tested. NetBSD and OpenBSD have no
collector yet.

### Capability mode on FreeBSD

`budyk fsck`, `budyk suggest-rules` and `budyk tui` read what comes
from outside in capability mode, `capsicum(4)`: a ring file budyk's
user wrote (`fsck` is often run as root), an LLM's reply, the daemon's
replies. Each opens what it needs first (the data directory, the
`--output` file or its directory, the terminal, and for the TUI a
helper process that makes its connections), limits those descriptors
to what it does with them (the data directory to reading its files, and
writing them for `fsck --repair`; the terminal without the ioctl that
pushes characters into its input), then enters capability mode: from
there on it opens no file by a path, makes no connection and runs no
program. With `suggest-rules --ai` the rings are read before the
request (`curl` is a program), and only the reply after. A command that
cannot enter capability mode says so and exits. The daemon does not run
in it: its collectors read sysctls, jails and mount points by name.

## License

[BSD-3-Clause](LICENSE)
