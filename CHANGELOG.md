# Changelog

All notable changes to budyk will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.9.3] — 2026-12-29

Two fixes: a data file with a large damaged stretch no longer stops the
dashboard, and L3 no longer drops under a client that polls. The record
format is 0.9.2's: its rings are used as they are.

### Fixed

- **A data file with a large damaged stretch no longer stops the
  dashboard.** Past records that do not read (a disk's lost blocks), each
  step of a search by time read the whole stretch again, and a query over
  all levels searches once for every folded record. With 40 % of a
  `tier1.ring` of 100,000 records lost, `/api/range?level=all` took 45 s
  for 50 records, and more for more; `/api/detail` took 7 s with most of
  `tier2-detail.ring` lost. The HTTP server answers one request at a
  time, so the dashboard waited for all of it; the collection went on.
  A query now reads such a stretch once: 0.3 s for the same 50 records,
  0.6 s for 5000. The replies are the same. `suggest-rules` reads the
  detail rings the same way.
- **L3 no longer drops under a client that polls.** The TUI, or any other
  poller of `/api/samples`, holds L3 as a dashboard does. A poll that
  arrived in the moment a tick began was stamped later than the tick and
  read as no poller at all. With `l3.grace_period` no longer than the L3
  interval the collection fell to L1 and stayed there for the L1
  interval, the client still polling; the default, 60 s, covered it up.

## [0.9.2] — 2026-12-28

`GET /metrics` speaks OpenMetrics 1.0.0 to a scraper that asks for it, as
Prometheus does, with the same series as before. The record format is
0.9.1's: its rings are used as they are.

### Added

- **OpenMetrics at `/metrics`.** A scraper whose `Accept` header asks for
  `application/openmetrics-text` (version 1.0.0) gets that format; the
  others, `curl` and a browser get Prometheus's text format as before.
  Prometheus itself asks for OpenMetrics, so it takes the new format
  with no change to its config. The series keep their names and labels.
  OpenMetrics adds each family's unit, the `counter` and `info` types by
  its own rules, and `# EOF` at the end, so a scrape cut short is not
  taken for a whole one.

## [0.9.1] — 2026-12-27

Fixes for FreeBSD 15.x, and files built on FreeBSD 15.2. On 15.2 budyk
as root beside VNET jails no longer leaves zombie processes, and the
files built for 14.5 show the TCP counters on 15.x. The record format is
0.9.0's: its rings are used as they are.

### Added

- **FreeBSD 15.2**, released on 15 December 2026: CI builds and tests
  budyk on it beside 14.5 and 15.1, and a release has files built on it,
  `budyk-<version>-freebsd15.2-amd64.tar.gz` and its `-debug` variant.
  15.1 stays: it is supported until 31 March 2027.

### Fixed

- **Zombies on FreeBSD 15.2.** Where budyk runs as root beside VNET jails,
  a short-lived process reads each one's traffic. From 15.2 on the
  kernel keeps such a process as a zombie until its parent asks for it,
  which budyk did not: every read left one per VNET jail, until the
  system could start no process any more. It asks now, on every FreeBSD.
  0.8.22 to 0.9.0 do this on 15.2; there,
  `sysctl kern.pdfork_implicit_nowaitpid=1` stops it.
- **TCP counters on FreeBSD 15.x of a budyk built on 14.5.** The kernel's
  `struct tcpstat` is longer on 15.x, and the read of a shorter one
  failed: no connections, segments or retransmits, `tcp.present` false,
  and nothing in the log. This was so for the release's `freebsd14.5`
  files, amd64 and aarch64, on a 15.x host. budyk now takes whatever
  length the kernel has.

## [0.9.0] — 2026-12-27

ZFS pools, disks and datasets, read through `zpool` and `zfs` and off by
default: the space of each pool and dataset, and each disk's state, I/O
and errors, in the rules, `/metrics`, the dashboard, the TUI and the
per-entity history. The ARC and the L2ARC have more counters, with
nothing to turn on. The record format changes: rings of older releases
are converted on the first start, and 0.8.23 cannot read them
afterwards.

### Added

- **The ZFS pools' space and disks.** With `collection.zpool.enabled:
  true` budyk runs `zpool` (Linux and FreeBSD), as the kernel publishes
  neither a pool's space nor its disks' counters. The new `zpool` group
  has the fullest pool's use, the space summed, the disks and those not
  `ONLINE`, their I/O and their errors. The new lists are `zpool.pools`
  (each pool's space, fragmentation, I/O and errors) and `zpool.vdevs`
  (each disk's, mirror's and raidz's state, I/O and read, write and
  checksum errors, by a name such as `tank/sda`). They are in the rules,
  the live `detail` (`"zpools"`, `"vdevs"`), `/metrics`
  (`budyk_zpool_free_bytes`, `budyk_zpool_vdev_checksum_errors`), the
  dashboard, the TUI and the detail rings (`/api/detail?kind=vdevs`).
  The vdevs need OpenZFS 2.2 or later; with an older one the pools have
  their space alone. No root needed. A thread of its own runs `zpool`
  before the tick that reads the group, `collection.zpool.interval`
  (30 s) apart at least. Off by default, and then nothing is run.
- **The ZFS datasets' space.** With `collection.zpool.enabled: true`
  budyk also runs `zfs list`. The new list `zpool.datasets` has each file
  system's and volume's `used`, `available`, `used_percent`,
  `referenced`, `used_by_snapshots` and `quota`; the `zpool` group has
  how many there are, the fullest one's use and what the snapshots hold.
  They are in the rules, the live `detail` (`"dataset_space"`),
  `/metrics` (`budyk_zpool_dataset_used_bytes`), the dashboard and the
  detail rings (`/api/detail?kind=dataset_space`). If `zfs` fails, the
  pools and disks stay; if it takes over 20 s, it is tried again every
  10 minutes. `collection.zpool.datasets: false` leaves it out, and
  `zfs_path` says where it is.
- **More of the ARC and the L2ARC** in the `zfs` group, on Linux and
  FreeBSD: `arc_data_size` and `arc_metadata_size`;
  `arc_compress_ratio`; `arc_demand_hits_per_sec`,
  `arc_demand_misses_per_sec` and `arc_demand_hit_percent`, the lookups
  something waited for, without the prefetches that make
  `arc_hit_percent` look better or worse than what applications see;
  `arc_throttles_per_sec`, the writes held back because memory was
  short; `l2_device_size`, `l2_read_bytes_per_sec`,
  `l2_write_bytes_per_sec` and `l2_errors`, what the cache devices hold,
  read, write and fail at. They are in the rules, the JSON, `/metrics`
  (`budyk_zfs_arc_demand_hit_percent`, `budyk_zfs_l2arc_errors` and
  more) and the hint of the dashboard's ZFS row. They come from the
  arcstats budyk reads already.

### Changed

- The records grow to 1038 bytes (codec v17). Rings of older releases are
  converted on start, and 0.8.23 refuses the new ones. A ring of the same
  size holds 20 % fewer records.

### Fixed

- **A rule stopped for a CPU time it had not used** (FreeBSD). Where the
  CPU's ticks have no fixed rate, the kernel corrects the rate now and
  then, and a thread's CPU time then steps back. budyk took the
  difference for a huge one: a rule that ran for a few ms failed on that
  tick with `CPU time limit of 1000 ms exceeded`. A step back now counts
  as nothing.
- **A slow Ubuntu mirror no longer fails CI and the release.** On 27
  December 2026 Azure's mirror gave one job 100 to 300 KB/s, and three
  attempts of 240 s were not enough for LLVM 18's 78 MB.
  `.github/scripts/apt-install.sh` now goes on from what it has fetched
  at the next mirror of the runner's list. It stops after three attempts
  in a row that fetched nothing, or 15 minutes.

## [0.8.23] — 2026-12-26

NVIDIA GPUs, read through the driver's `nvidia-smi` and off by default:
each card's utilisation, memory, temperature, power and fan speed, in
the rules, `/metrics`, the dashboard, the TUI and the per-entity
history. The record format changes: rings of older releases are
converted on the first start, and 0.8.22 cannot read them afterwards.

### Added

- **NVIDIA GPUs.** With `collection.gpu.enabled: true` budyk reads the
  cards by running the driver's `nvidia-smi`, on Linux and FreeBSD. The
  new `gpu` group has `count`, `max_util_percent`,
  `max_memory_percent`, `max_celsius`, `power_watts`, `memory_total` and
  `memory_used`; the new list `gpu.devices` has each card by its index:
  its name, uuid, utilisation, memory, temperature, power, power limit
  and fan speed, `nil` for what it does not report. A rule can watch
  one: `(gpu.devices[0].celsius or 0) > 85`. They are in the rules, the live
  `detail` (`"gpus"`), `/metrics` (`budyk_gpu_temperature_celsius{gpu="0"}`
  and more), the dashboard, the TUI and the per-entity history
  (`/api/detail?kind=gpus&name=0`). A thread of its own runs
  `nvidia-smi` shortly before the tick that needs it, every
  `collection.gpu.interval` (5 s) at most, so no tick waits for the
  driver; one that hangs does not keep budyk from stopping either. While
  it fails, the group is left out and the log says why once. The systemd
  unit hides the device files: it needs `PrivateDevices=no`. Tested
  against a stand-in that prints the documented output, not on a machine
  with a GPU. Off by default, and then nothing is run.

### Changed

- The records grow to 830 bytes (codec v14, the `gpu` group). Rings of
  older releases are converted on start, and 0.8.22 refuses the new
  ones. A ring of the same size holds 7 % fewer records.

## [0.8.22] — 2026-12-26

Each VNET jail's network traffic on FreeBSD. With budyk run as root,
a jail with a network stack of its own has the bytes and packets a
second its interfaces receive and send, in the rules, `/metrics`, the
dashboard, the TUI and the per-entity history. The port's service runs
as the user `budyk`, not root, and then has none. The rings keep their
format: those of 0.8.21 are used as they are.

### Added

- **A VNET jail's network traffic (FreeBSD).** With budyk run as root,
  each jail in `jails.list` with a network stack of its own has `net`
  true and `rx_bytes_per_sec`, `tx_bytes_per_sec`, `rx_packets_per_sec`,
  `tx_packets_per_sec`: its end of an epair or netgraph pair and the
  network cards given to it, summed. A rule can watch one:
  `jails.list["www"].net and jails.list["www"].tx_bytes_per_sec > 50e6`.
  The rates are in the live `detail` (`"net"`, null without),
  `/metrics` (`budyk_jail_network_receive_bytes_per_second{jail="www"}`
  and three more), the dashboard's jail table and history, the TUI (the
  busiest) and the per-entity history (`/api/detail?kind=jails`, the
  mean per fold). Only a process attached to the jail can read its
  counters, so budyk starts a helper before it reads its config, whose
  children go into the jails for a moment at each read: they cannot be
  traced from the jail, hold no secret and end with budyk however it
  ends. Without root, `net` is false and the log says why once. A jail
  on the host's network stack has no traffic of its own to read: FreeBSD
  does not count it apart. A detail ring of 0.8.21 is used as it is, and
  0.8.21 reads the new rows without the traffic.

## [0.8.21] — 2026-12-25

Each ZFS dataset's I/O and a FreeBSD jail's resource usage against
its limits. The `zfs` group sums the datasets' reads and writes, and
`zfs.datasets` has each one's, from OpenZFS's objset kstats. With RACCT
on and budyk run as root, each jail has what the kernel accounts to it
(memory, swap, processes, threads, open files, CPU, I/O), each beside
the lowest of the jail's rctl(8) rules that enforce, for a rule to
watch a jail near its limit. Both are in the rules, `/metrics`, the
dashboard, the TUI and the per-entity history. The records grow to 774
bytes (codec v13): rings of older releases are converted on start, and
0.8.20 refuses the new ones.

### Added

- **The I/O of each ZFS dataset.** The `zfs` group has the datasets'
  reads and writes, summed: `datasets` (those the kernel counts: a
  mounted filesystem, a volume, a mounted snapshot),
  `read_bytes_per_sec`, `write_bytes_per_sec`, `reads_per_sec`,
  `writes_per_sec`. The new list `zfs.datasets` has each dataset by name
  with its own four rates, so a rule can watch one:
  `zfs.datasets["tank/db"].write_bytes_per_sec > 100e6`. The counts are
  the I/O applications ask for, from OpenZFS's objset kstats (Linux:
  `/proc/spl/kstat/zfs/<pool>/objset-0x<id>`; FreeBSD:
  `kstat.zfs.<pool>.dataset.objset-0x<id>`): a read the ARC answers
  counts, and a write counts when it is made, before compression. A
  dataset new since the last read, or mounted anew, moves nothing. The
  list is in the `full` set, the live `detail`, `/metrics`
  (`budyk_zfs_dataset_write_bytes_per_second{dataset="tank/db"}` and
  three more), the dashboard's ZFS card and history, the TUI and the
  per-entity history (`/api/detail?kind=datasets`, a dataset's mean I/O
  per fold). It holds the first 256 datasets by name, and the totals
  follow 1024.
- **A FreeBSD jail's resource usage against its limits.** With RACCT on
  (`kern.racct.enable=1` in `/boot/loader.conf`) and budyk run as root,
  each jail in `jails.list` has what the kernel accounts to it:
  `memoryuse`, `vmemoryuse`, `swapuse`, `maxproc`, `nthr`, `openfiles`,
  `pcpu`, `readbps`, `writebps`, `readiops`, `writeiops`, each with its
  limit beside it (`memoryuse_limit`): the lowest of the jail's own
  rctl(8) rules that enforce, a `log` or `devctl` rule and a rule per
  process left out, `math.huge` with none. A rule can watch a jail near
  its limit: `j.racct and j.memoryuse > 0.9 * j.memoryuse_limit`. The
  usage and the limits are in the live `detail` (`"racct"`), `/metrics`
  (`budyk_jail_racct{jail,resource}`, `budyk_jail_racct_limit`), the
  dashboard's jails table (the nearest limit, a bar) and history
  (memory, I/O), the TUI (the jail nearest a limit) and the per-entity
  history (the rates' mean, the amounts' most per fold). Without RACCT,
  or as another user (the kernel tells it to root only), every jail's
  is null and the log says why once.

### Changed

- **Records of 774 bytes (codec v13).** The datasets' totals are
  appended to the `zfs` group. Rings of 0.8.19 and 0.8.20 (734 bytes)
  and older ones are converted on start. 0.8.20 refuses the new rings
  (written by a newer budyk), so going back to it means moving them
  aside. The detail rings keep their format: a dataset is a row of a new
  kind, which an older budyk skips, and a jail's RACCT is appended to
  its row, which an older budyk reads as before.

## [0.8.20] — 2026-12-25

Three more alert channels: Slack (and Mattermost) through an incoming
webhook, a webhook of your own that gets one JSON object an alert, and
PagerDuty through its Events API v2, one incident per rule and host.
Slack's text is escaped, so a `<!channel>` in a process name notifies
nobody; the URLs, tokens and routing keys reach curl in 0600 files.
The records are unchanged (codec v12, 734 bytes): rings of 0.8.19 are
used as they are, and those of older releases converted as before.
The libraries are unchanged (libyaml 0.2.7, Lua 5.4.8, Argon2
20190702, from budyk-static-deps 1.0.1).

### Added

- **Alert channels: Slack, a webhook and PagerDuty.** An alert reached
  ntfy, Discord, Telegram, a mail or an SMS; a team on Slack, a
  pipeline of its own or PagerDuty's on-call had none of them. Three
  channel types are new under `alerts.channels`:
  - `slack`: an incoming webhook's `url` (Mattermost reads the same
    body): "[severity] rule" as the text, the message beneath it in the
    severity's colour. `&`, `<` and `>` are sent escaped, as Slack asks,
    so a `<!channel>` in a process name or a mount point notifies
    nobody.
  - `webhook`: one JSON object posted to `url`, `{"source":"budyk",
    "host":...,"time":...,"severity":...,"rule":...,"message":...}`,
    `time` when the alert was raised; a `token`, when given, goes as
    `Authorization: Bearer <token>`.
  - `pagerduty`: an Events API v2 `trigger` event with the
    integration's routing key as `token` (a `url` for the EU region's
    endpoint). The host is the event's `source`, and its `dedup_key` is
    `budyk:<host>:<rule>`: one rule's alerts on one host are one
    incident until it is resolved. The summary is cut to PagerDuty's
    1024 characters and the whole message kept in `custom_details`.

  As the others, they go out through `curl(1)` from the alerts' thread,
  their URL, token and routing key in 0600 files, none on curl's
  command line. `tests/smoke/serve.sh` sends the daemon's alerts to the
  three, a stand-in on a port of its own.

## [0.8.19] — 2026-12-23

Jails, Prometheus, capability mode and the dashboard's rule
suggestions. The new `jails` group reads FreeBSD's jails and what
their processes use, for the rules, the API, the TUI, the dashboard
and the per-entity history (`tests/smoke/jails.sh` holds it to
`jls(8)` and `ps(1)`). `GET /metrics` serves the newest readings in
Prometheus's text format, a scrape collecting nothing, with a token
file for a scraper. On FreeBSD `fsck`, `suggest-rules` and `tui` read
what comes from outside in capsicum's capability mode. The dashboard
offers the local rule suggestions one by one to accept, edit and copy,
from `budyk suggest-rules --json`, which the daemon runs as a child.
The records grow to 734 bytes (codec v12): rings of 0.8.18 and older
are converted when the daemon starts, and a 0.8.18 daemon does not
open them after that. The libraries are unchanged (libyaml 0.2.7, Lua
5.4.8, Argon2 20190702, from budyk-static-deps 1.0.1).

### Added

- **The `jails` group: FreeBSD's jails and what they use.** A jail host
  saw its processes and CPU only as the host's totals: a jail that took
  every core or the memory was not told from the others. The new group
  has `count` (a dying jail left out), `vnet` (those with a network
  stack of their own), `processes` in a jail, their `cpu_percent` (of
  the host's CPUs, as `cpu.total_percent`) and `rss_bytes`, and
  `present`, false on Linux. The new list `jails.list` has each jail by
  name: `jid`, `hostname`, `path`, `vnet`, `processes`, `cpu_percent`,
  `rss_bytes`, so a rule can watch one:
  `jails.list.www.cpu_percent > 80`. It is in the `standard` set (the
  list in `full`), the rules, the API, the history (the CPU and memory
  averaged over a fold, the processes the most at once), the TUI and the
  dashboard: a row and a jails table where there are jails, and a jails
  CPU chart. Each jail is kept in the per-entity history too
  (`/api/detail?kind=jails`), and the dashboard charts one there. The
  jails come from `jail_get(2)`, their processes from `kern.proc.proc`;
  a jail's CPU is the change in its processes' CPU time since the last
  read. `tests/smoke/jails.sh` checks it against `jls(8)` and `ps(1)`:
  two jails, one VNET, a busy loop's CPU, a rule's alert, one removed.
- **The Prometheus export: `GET /metrics`.** budyk's readings reached
  Prometheus only through a script around `/api/samples`. `/metrics`
  serves them in Prometheus's text format: every group's totals
  (`budyk_cpu_usage_percent`, `budyk_memory_available_bytes`, ...) and
  each core, disk, interface, filesystem, ZFS pool and jail as a
  labelled series (`budyk_filesystem_used_percent{mountpoint="/",...}`);
  not the top processes, whose pids come and go. A scrape collects
  nothing and does not raise the level: an idle budyk is served its L1
  readings, and `budyk_last_read_timestamp_seconds{group=...}` says when
  each group and list was read. One not read for twice the slowest
  level's interval is left out, so its series end rather than repeat an
  old reading. With a password on, Prometheus sends the token in
  `web.metrics.token_file` (`authorization.credentials_file`); with
  none, `/metrics` is open where the API is. `tests/smoke/metrics.sh`
  holds the text to the format and to the API, and checks that scrapes
  leave an idle budyk at L1, and the token.
- **Capability mode for `fsck`, `suggest-rules` and `tui` on FreeBSD.**
  The one-shot commands parse what comes from outside: a ring file
  budyk's user wrote, which `fsck` reads as root as often as not; an
  LLM's reply; the daemon's replies, which the TUI takes from any
  address it is given. Each now opens what it needs, limits those
  descriptors (the data_dir to reading its files, and writing them for
  `fsck --repair`; the standard streams without the ioctl that pushes
  characters into the terminal's input), and enters capsicum's
  capability mode before it reads any of that: a parser taken over
  opens no file by a path, makes no connection and runs no program.
  The rings are opened through the data_dir's descriptor, `fsck
  --repair` without O_CREAT; `suggest-rules --output` is still made or
  emptied only when the rules are written; `--ai` enters once the
  reply is in (curl is a program). The TUI makes its screen first and
  gets its connections from a helper process forked before, which
  connects to the one address and hands each socket over. On Linux
  nothing changes. `test_sandbox` and `test_connector` check, in a
  child in capability mode, what still works and what is refused; the
  FreeBSD VMs run the commands under ktrace(1) and fail on any
  capability violation after `cap_enter`.
- **Rule suggestions in the dashboard (spec §3.7.2).** The suggestions
  were the command line's alone. A new section of the dashboard asks
  for a window (1 hour to 90 days) and shows the local suggestions one
  by one: what each is about, its Lua in a box to edit, *Accept* and
  *Reject*, and the comments that say why a metric or a disk has none.
  The accepted rules, under the file's header, are offered to copy or
  to download as `suggested-rules.lua`; nothing is written to the rules
  file, so the workflow stays suggest, review, copy, reload. The daemon
  runs `budyk suggest-rules --json` for it as a child (its own binary,
  its config; one run at a time, at nice 10, up to 2 minutes, killed
  when it stops), so the rings are read as the command reads them, in
  capability mode on FreeBSD, and the memory goes with the child.
  `POST /api/suggest?window=7d` starts a run, from the dashboard's own
  page only, and `GET /api/suggest` says how it went. The LLM's
  suggestions stay with the command line: the dashboard sends nothing
  out. `suggest-rules --json` is new too: the same suggestions as
  JSON, each with what it is about, whether it is a rule, and its Lua.
  `test_suggester` runs a stand-in program through success, failure,
  a timeout and a shutdown; `serve.sh` asks the daemon for suggestions
  from its own rings.

### Changed

- **Records grow to 734 bytes (codec v12)** for the jails group. A ring
  of 0.8.18 (702-byte records) or older is converted when the daemon
  starts, as on the earlier upgrades (`tests/smoke/upgrade.sh` against
  0.8.18). A 0.8.18 daemon does not open the converted rings.

## [0.8.18] — 2026-12-23

ZFS: the new `zfs` group reads the ARC, the L2ARC and each pool's
health on Linux and FreeBSD, for the rules, the API, the TUI and the
dashboard, and each pool's state is kept in the per-entity history.
`tests/smoke/zfs.sh` holds it to `zpool(8)` on a pool of two files on
both platforms; its first run on FreeBSD found the kernel writing a dot
in a pool's name as `%25`. The records grow to 702 bytes (codec v11):
rings of 0.8.13 to 0.8.17 are converted when the daemon starts, and a
0.8.17 daemon does not open them after that. `/api/range?level=all` no
longer shows a ring's first fold window twice. The libraries are
unchanged (libyaml 0.2.7, Lua 5.4.8, Argon2 20190702, from
budyk-static-deps 1.0.1).

### Added

- **The `zfs` group: the ARC, the L2ARC and the pools' health.** A ZFS
  host's biggest user of memory and its pools' state were not read; a
  pool that lost a disk said nothing until it was too late. The new
  group (Linux and FreeBSD) has the ARC's `arc_size`, `arc_target`,
  `arc_min`, `arc_max`, its hits and misses per second and
  `arc_hit_percent` of the lookups since the last tick; the L2ARC's
  `l2_size`, hits and misses per second; `pools` and `pools_unhealthy`
  (those whose state is not `ONLINE`), and `present`, false where ZFS
  is not loaded. The new list `zfs.pools` has each pool by name and its
  state as ZFS names it (`ONLINE`, `DEGRADED`, `FAULTED`, `UNAVAIL`,
  `SUSPENDED`, ...), so a rule can watch one:
  `zfs.pools.tank.state ~= "ONLINE"`. It is in the `standard` set (the
  list in `full`), the rules, the API, the history (folded as the other
  groups are: the sizes and rates averaged, the hit percentage of the
  window's lookups, the unhealthy pools the most at once), the TUI and
  the dashboard: a row and a pools table where ZFS is loaded, and an
  ARC hit % chart. Each pool's state is kept in the per-entity history
  too (`/api/detail?kind=pools`; a fold keeps the worst state of its
  window, so a pool DEGRADED for a moment is so in the L1 history), and
  the dashboard charts a pool there. Linux reads `/proc/spl/kstat/zfs`;
  FreeBSD the `kstat.zfs` sysctls, each pool's state found by walking
  them, as `sysctl -a` does not list it (a dot in a pool's name is `%25`
  there, read back as the dot).
  `tests/smoke/zfs.sh` checks it against `zpool(8)`: a mirror of two
  files, DEGRADED with one offline, a rule's alert, ONLINE again.

### Changed

- **Records grow to 702 bytes (codec v11)** for the zfs group. A ring
  of 0.8.13 to 0.8.17 (606-byte records) or older is converted when the
  daemon starts, as on the earlier upgrades (`tests/smoke/upgrade.sh`
  against 0.8.17). A 0.8.17 daemon does not open the converted rings.

### Fixed

- **`/api/range?level=all` could show a ring's first fold window
  twice.** A folded L2 or L1 record is left out where a finer ring (L3,
  a custom level) still holds the samples folded into it. The check
  reached back a whole fold interval from the record, which is before
  the window's first sample. When the ticks in a ring's first window
  came unevenly (a slow one), that went further back than the ring
  did, and the folded record was shown beside the samples. A ring that
  has not wrapped has lost nothing, and now covers its first window.
  `tests/smoke/serve.sh` met it under ThreadSanitizer on `main`.

## [0.8.17] — 2026-12-22

`suggest-rules` now suggests a rule for each disk, from the per-disk
history 0.8.16 began to keep. Four new fuzz targets reach what budyk
reads from outside and no target reached before: a YAML rules file, the
state files of the data_dir, the LLM's reply, and a Lua rules file in
the sandbox. The first three found the faults fixed here. FreeBSD on
i386 and armv7 now has the ICMP group. The record formats are 0.8.16's
(codec v10), so its rings are used as they are. The libraries are
unchanged too (libyaml 0.2.7, Lua 5.4.8, Argon2 20190702, from
budyk-static-deps 1.0.1).

### Added

- **`suggest-rules` suggests a rule for each disk.** Spec §3.7.1's
  template for a disk's sustained busy stretches (marked "not
  implemented") now reads the per-disk history 0.8.16 keeps, read-only.
  - Each disk that did any I/O in the window gets `watch("disk_busy_<name>")`:
    `disk.devices["<name>"].busy_percent` above 90 % for one L2 tick
    longer than the longest stretch above 90 % in the window, 10 ticks
    at least.
  - A disk above 90 % at p95, or for over 6 hours at a stretch, gets a
    comment saying so, not a rule; the 32 busiest disks get a rule and
    the rest are counted in a comment.
  - When there is no rule, the file says why: the history is off, a
    ring cannot be read (also said on stderr, with why), or only L1's
    `standard` ticks ran, which read no lists.
  - `--ai` also sends each disk's distribution and its stretches above
    90 %; the prompt names the field.
- **Three more fuzz targets** (`tests/fuzz/`), for what budyk reads from
  outside and no target reached: a YAML rules file (what the
  transpiler takes must load), the state files of the data_dir
  (`rule_state.tsv`, `sessions.tsv`), and the LLM's reply to
  `suggest-rules --ai`, its rules loaded in the rules sandbox. What
  they found is under Fixed.
- **A fuzz target for the rules sandbox itself** (`fuzz_rules_lua`).
  It loads a Lua rules file under small limits and runs it for a few
  ticks, with groups missing, the detail lists and `files`. The heap
  must stay within its limit, alerts within theirs, and the saved state
  must load back. Its seeds are the example rules and the bindings'
  corners. `tests/fuzz/run.sh` now passes a target's words
  (`tests/fuzz/<target>.dict`) to the fuzzer. It found nothing to fix
  in 1.5 million inputs.

### Fixed

- **FreeBSD on i386 and armv7 has the ICMP group.** It was left out:
  `struct icmpstat`'s fields are `u_long`, 4 bytes there, and the
  kernel keeps a `uint64_t` counter for each 8 bytes of a 64-bit
  kernel's struct. A 64-bit kernel copied out more than a 32-bit
  budyk's struct holds (ENOMEM). A 32-bit kernel copied out 47
  counters, each two neighbouring fields. budyk now reads the counters
  as `uint64_t` (`budyk_freebsd_icmp_totals()`). On a 64-bit kernel
  every count is exact. On a 32-bit one the errors and destination
  unreachable are exact, and the messages in and out are off by the
  errors the kernel did not send about an ICMP error (`icps_oldicmp`).
- **A YAML rules file could pass the transpiler and fail to load.** A
  name given twice, a `for_ticks` or `cooldown` past watch()'s
  1 000 000, or a `when` of `...` (a chunk's own varargs, not a
  function's) was taken, and the load then failed with a line of the
  generated Lua chunk. Now the transpiler says which rule and why, as
  it does for the rest: `rule 'a' is named twice (rules 1 and 3)`.
- **The rules' state file could hold counts no rule can.** A count of
  hits at 2147483647 overflowed on the next hit, and a cooldown longer
  than the rule's own, or a negative count, kept the rule silent for as
  many ticks. `rule_state.tsv` comes from a budyk with older settings,
  or from another program. Each count is now cut to what its rule holds:
  no more cooldown than its own, one hit short of firing at most.
- **`suggest-rules --ai` printed the control bytes of the API's reply.**
  An error that quoted the body, or its `stop_reason`, put an ESC from
  it on the terminal as it was. They are now `?`, and the 200-byte cut
  no longer splits a UTF-8 character.
- **CI and the release install packages from Ubuntu's archive alone.**
  GitHub's runner images also carry other vendors' apt sources, and
  budyk installs nothing from them. On 21 December 2026 Microsoft's
  (packages.microsoft.com) answered 403 and failed `apt-get update` in
  three jobs, the 0.8.16 release's first attempt among them.
  `.github/scripts/apt-install.sh` now moves those sources aside on a
  GitHub runner before the update, and the job's log names each one.
- **The unit test of the rules' CPU time limit passed only on a slow
  CPU.** `test_lua_engine` ran 200 000 comparisons of 2 MiB strings and
  expected the 10 s limit of a sanitized build to stop them; a CI runner
  that compared at 45 us ran them all in 9 s. The test now sizes the
  strings from what a comparison takes on the machine, so that the
  loop holds some four limits of CPU.

## [0.8.16] — 2026-12-21

Each core, disk, interface and filesystem, and the top processes, now
have a history: two rings of their own (`tier2-detail.ring`,
`tier3-detail.ring`), `GET /api/detail`, a device chosen above the
dashboard's history chart and the top processes at a clicked time.
An idle host at L1's default `standard` set writes no more than
before. The record format of the totals is 0.8.15's (codec v10), so
its rings are used as they are; the libraries are too (libyaml 0.2.7,
Lua 5.4.8, Argon2 20190702, from budyk-static-deps 1.0.1).

### Added

- **A history for each core, disk, interface and filesystem, and the
  top processes.** The per-entity lists were live only: what a disk or
  a process did an hour ago was gone. They are now kept in two rings of
  their own beside `tier2.ring` and `tier3.ring`: `tier2-detail.ring` at
  the L2 cadence and `tier3-detail.ring` at the L1 cadence
  (`storage.tier2_detail_max_mb`, 100, and `tier3_detail_max_mb`, 50; 0
  leaves a ring out). An L2 or L1 tick stores the lists its metric set
  reads; L1's default `standard` reads none, so an idle host writes no
  more than before. L3 and the custom levels are folded into one tick
  per interval, as the totals are: per entity the mean of its rates and
  percentages, the fullest a filesystem was, the top 10 processes by
  mean CPU and by largest RSS. `GET /api/detail` serves them (`kind`,
  `name`, `since`, `until`, `level`, `limit`); the dashboard's history
  charts one device chosen above the chart, and a click on the chart
  lists the top processes at that time. A crash loses no stored record
  (one written but not indexed is counted in on start), `budyk fsck`
  checks and repairs these rings too, and the record format (spec §3.5)
  takes new kinds and fields without a new size. The rings of the
  totals are unchanged, so an older release's are used as they are.

## [0.8.15] — 2026-12-20

budyk in a container watches the host's filesystems (`--host-root`,
the compose file's `/host`), a build can leave the rules' `exec()` out
(`-DENABLE_EXEC=OFF`), and libFuzzer targets cover what budyk reads
from outside. A 32-bit Linux kernel's device counters are counted
round their wrap, and the TUI no longer casts a number out of its
type's range. The record format is 0.8.14's (codec v10), so its rings
are used as they are; the libraries are too (libyaml 0.2.7, Lua 5.4.8,
Argon2 20190702, from budyk-static-deps 1.0.1).

### Added

- **The host's filesystems from a container**: `collection.host_root`
  or `budyk serve --host-root DIR` names where the host's root
  directory is mounted, and the filesystems are then the host's, read
  from its process 1's mount table (`DIR/proc/1/mountinfo`) and
  measured under `DIR`, named as the host names them. They were the
  container's own mounts, so the compose file watched the container's
  overlay and a few bind mounts, not the host's disks. The compose file
  now mounts the host's `/` read-only at `/host` (`rslave`: a
  filesystem the host mounts later is seen too) and runs
  `--host-root /host`. A directory without the table is reported at
  start, and the filesystems stay the container's own; on FreeBSD it is
  reported as Linux only.
- **`-DENABLE_EXEC=OFF` leaves the rules' `exec()` out of the binary**,
  for a host where no rule may run a program whatever its config says.
  The option has been in `CMakeLists.txt` from the start, OFF and read by
  nothing: every build had `exec()`, off until `--enable-exec` or
  `rules.exec.enabled`. Now it is on by default, so every build still
  has it, and OFF leaves a stub: `exec()` fails with
  "exec is not in this budyk: it was built with -DENABLE_EXEC=OFF", in a
  rule and in the rules file alike, and `budyk serve` says so at start
  when `--enable-exec` or `rules.exec.enabled` asks for it, and starts
  all the same. The alert senders still run curl(1). A build directory
  that cached the old option's OFF takes the new default.
- **Fuzz tests** (`tests/fuzz/`): libFuzzer targets for what budyk
  reads from outside: an HTTP request's head (`http_take_head()`, now
  apart from the socket in `src/web/http_parse.h`) and the routes
  behind it, a WebSocket client's frames into the hub, JSON (the login
  body, UTF-8, escaping), the sample and record codecs of every
  version, a ring file as `budyk fsck` finds it and repairs it, the
  `/proc` files, mountinfo and cgroup lines the Linux collectors parse,
  the YAML config, the TUI's reading of `/api` replies, the headers and
  mail of the alert senders. `-DENABLE_FUZZING=ON` (clang) builds them
  with ASan and UBSan, `tests/fuzz/run.sh` fuzzes each, and CI does so
  30 s a target; without it ctest runs each target's seeds once, the
  inputs a fuzzer found among them.

### Fixed

- **The TUI took a number out of its type's range as it was.** A pid, a
  count, a byte rate or the uptime in a reply past what its integer
  holds (1e300, inf), negative or NaN was cast without a check: C++
  leaves that undefined (clang's UBSan stops there), in practice a
  value of any kind. Now it is 0 below the range or NaN, the type's
  maximum above it, and a bar of NaN percent is empty. budyk itself
  sends no such number; whatever else answers on the port may. Found
  by the TUI's fuzz target.
- **A 32-bit Linux kernel's device counters are counted round their
  wrap.** There (an armv7 board, an i686 host) `/proc/net/dev`'s bytes
  and packets and diskstats' I/Os and sectors are 32-bit and wrap at
  2^32, every 4 GiB of an interface's traffic: the interval of a wrap
  read 0, for the totals, the interfaces and the disks alike. A counter
  that went from the upper half of 32 bits to the lower now moved the
  way round, as the TCP, UDP and ICMP counters already did; on a 64-bit
  kernel (uname(2) says which) a counter that went back was made again
  and still moves nothing, which is why the wrap was not counted
  everywhere: a re-created device read as one gave a spike of up to
  4 GiB.

## [0.8.14] — 2026-12-15

How the FreeBSD binaries are built, not what they do: the daemon is
0.8.13's, as are the libraries (libyaml 0.2.7, Lua 5.4.8, Argon2
20190702, from budyk-static-deps 1.0.1) and the record format (codec
v10): the rings of 0.8.13 are used as they are.

### Changed

- **The FreeBSD virtual machines of CI and of the release run their
  scripts through the `cpa.sh` shell** of cross-platform-actions 1.8.0,
  not its deprecated `run` input: a step starts the VM, the next runs
  the script in it. The script comes in on the VM shell's standard
  input, so it is one `{ ... } < /dev/null` group: a command that read
  its standard input would have read the rest of the script, and bash,
  reading a script from a pipe, ended it there with exit 0. The
  release's FreeBSD amd64 binaries are built this way, and the aarch64
  binary's smoke tests run this way.

## [0.8.13] — 2026-12-10

A container's limits. budyk in a container limited with `-m` or
`--cpus` reported the host's memory and CPU count; the new `cgroup`
group is the cgroup budyk runs in, in a container the container's
(Linux, cgroup v2 or v1): its memory and CPU limits, what it uses of
them, the quota's periods throttled and the OOM kills, in the rules, the
API, the history and on the dashboard. `mem` and `cpu` stay the host's.
Records grow to 606 bytes (codec v10): the rings of 0.8.6 to 0.8.12 are
converted when the daemon starts. The libraries are 0.8.12's (libyaml
0.2.7, Lua 5.4.8, Argon2 20190702), from budyk-static-deps 1.0.1.

### Added

- **The `cgroup` group: a container's limits and its use of them.**
  budyk in a container limited with `-m` or `--cpus` reported the
  host's memory and CPU count, and a rule could not see the container's
  own pressure. The new group is the cgroup budyk runs in, in a
  container the container's (Linux, cgroup v2 or v1):
  `memory_limit`, `memory_used` (the inactive page cache left out, as
  `docker stats` does), `memory_available` and
  `memory_available_percent`, `cpu_limit` (CPUs: the quota, the cpuset,
  the host's), `cpu_percent` of that limit, `cpu_throttled_percent` of
  the quota's periods, `oom_kills` since the last tick, the
  `memory_limited` and `cpu_limited` flags, and `present`. Each limit is
  the lowest of the cgroup's and its parents' and no more than the host
  has, so without one the group reads as the host does. It is in the
  rules (`cgroup.memory_available_percent < 10`), the API, the history
  (folded as the other groups are: the use averaged, the OOM kills
  summed) and on the dashboard: a row where there is a limit, and two
  history charts. `mem` and `cpu` stay the host's: the compose file
  runs budyk as the host's monitor (`pid: host`), and a limit on its
  own container is not the host's. FreeBSD has no cgroups: `present` is
  false there.

### Changed

- **Records grow to 606 bytes (codec v10)** for the cgroup group. A ring
  of 0.8.6 to 0.8.12 (542-byte records) or older is converted when the
  daemon starts, as on the earlier upgrades (`tests/smoke/upgrade.sh`
  against 0.8.12). A 0.8.12 daemon does not open the converted rings.
- **A release tarball has its READMEs, CHANGELOG and man page, or the
  release fails.** The build copied each only if it was there, and a
  copy that failed went by in silence. CI's actions run on Node 24
  (checkout v5, upload-artifact v6, download-artifact v7,
  action-gh-release v3): Node 20 is deprecated on GitHub's runners.
- **The FreeBSD cross builds take LLVM 21 where Ubuntu's archive has no
  clang 18**, as the toolchain file already did: GitHub's ubuntu-26.04
  image of 7 December 2026 has none, and installing clang-18 failed
  the release's aarch64 build. Where the archive has it, clang 18 is
  still the compiler.

## [0.8.12] — 2026-12-09

A dashboard on FreeBSD under an alerts flood. The hub writes to a
WebSocket client once a tick, and FreeBSD's 32 KiB send buffer took a
fraction of a tick's alerts frame: a client that read all it was sent
fell further behind each tick and was dropped (0.8.11's FreeBSD 14.5
CI failed on it now and then). A client's socket now gets a send buffer
of 512 KiB, and a dropped client is logged with why. The FreeBSD cross
builds (the aarch64 binary among them) use clang 18 again, 21 only where
there is no 18. The libraries are 0.8.11's (libyaml 0.2.7, Lua 5.4.8,
Argon2 20190702), from budyk-static-deps 1.0.1. The record format does
not change: the rings of 0.8.6 to 0.8.11 are used as they are.

### Added

- **A dropped WebSocket client is logged, and why**: it fell more than
  1 MiB behind, its socket failed (with the error), or it sent what
  RFC 6455 does not allow. A dashboard used to vanish without a word in
  the log. Its own close (a connection the page reset as it closed
  too) and an ended session are not logged.

### Changed

- **The FreeBSD cross builds' compiler is clang 18 again, clang 21 only
  where there is no 18.** The toolchain file tries
  `BUDYK_FREEBSD_CLANG_VERSIONS` in order (`18;21`), then plain clang;
  0.8.11's aarch64 binary was built with clang 21, the next ones with 18.
  14.5's libc++ 21 supports Clang 20 and later, so a configure with clang
  18 against it says so in a warning (it was an error), and
  `-DBUDYK_FREEBSD_CLANG_VERSIONS=21` builds with 21. 15.1's libc++ 19
  takes 18 without a word. CI installs clang 18 for the cross builds,
  and the FreeBSD side's clang-tidy stays of the libc++'s version (21):
  clang-tidy 18 saw a leak in 14.5's `unique_ptr` that is not there.

### Fixed

- **A dashboard on FreeBSD is no longer dropped under an alerts flood
  that it reads.** The hub writes to a WebSocket client once a tick,
  and a tick sends what the socket's send buffer takes then. FreeBSD's
  starts at 32 KiB and its autosizing grows it only for a peer whose
  window is nearly as large, so for a reader with a small window a
  tick's alerts frame (up to 256 KiB) went out 32 KiB a tick: the
  client fell further behind each tick, even reading every byte it was
  sent, and was dropped at 1 MiB within six ticks (FreeBSD 14.5 in CI,
  whenever the reader was not on a CPU as the hub wrote). A client's
  socket now gets a send buffer of 512 KiB on the upgrade, two ticks'
  alerts frames, as far as the system allows (`kern.ipc.maxsockbuf`,
  Linux's `net.core.wmem_max`); one already larger is left as it is.

## [0.8.11] — 2026-12-09

FreeBSD 14.5. FreeBSD 14.4 reaches its end of life on 31 December 2026,
and its `base.txz` then leaves download.freebsd.org: the FreeBSD 14
binaries are built for 14.5 (`freebsd14.5-amd64`, `freebsd14.5-aarch64`;
they were `freebsd14.4-*`) and no longer run on 14.4; the 15.1 and
Linux binaries are as they were. 14.5's C++ library is libc++ 21, and the
cross builds (the aarch64 binary among them) now use the clang it
supports, 21, FreeBSD's own, instead of Ubuntu 24.04's clang 18. The
libraries are 0.8.10's (libyaml 0.2.7, Lua 5.4.8, Argon2 20190702), from
budyk-static-deps 1.0.1. The record format does not change: the rings of
0.8.6 to 0.8.10 are used as they are.

### Changed

- **The FreeBSD 14 binaries are built for 14.5.** FreeBSD 14.4 reaches
  its end of life on 31 December 2026, and its `base.txz` then leaves
  download.freebsd.org: the release's FreeBSD 14 files are
  `freebsd14.5-amd64` and `freebsd14.5-aarch64` (they were
  `freebsd14.4-*`), built and tested on 14.5, and run on 14.5 and later
  14.x, no longer on 14.4. CI's FreeBSD 14 (the cross builds, the
  virtual machines, the emulated arm64) is 14.5 too, and the static
  libraries are budyk-static-deps 1.0.1's, built against 14.5. FreeBSD
  13, which reached its end of life on 30 April 2026, is no longer
  listed as a gap.
- **The FreeBSD cross builds use the LLVM of the sysroot's libc++.**
  14.5's libc++ is 21 (FreeBSD's own clang 21 built it), and libc++
  supports only the Clang of its own release and the one before: the
  cross builds' clang 18 (Ubuntu 24.04's) read its headers, and clang-tidy
  18 saw a leak in its `unique_ptr` that is not there. The toolchain file
  takes `clang-N` for the sysroot's libc++ N when it is on PATH, and a
  configure with an older clang fails, saying what to install; CI's cross
  builds and the release's aarch64 build install LLVM 21 for it
  (`.github/scripts/apt-install-llvm.sh`), and the FreeBSD side's
  clang-tidy is 21 too (`portability-avoid-pragma-once` off: every header
  uses `#pragma once`).

## [0.8.10] — 2026-12-08

Where the static binaries' libraries come from. FreeBSD's libyaml
package dropped its static archive at 0.2.7 (the port is configured
`--disable-static`), which broke every static FreeBSD build of budyk,
the release's included. The release builds now take libyaml, Lua and
Argon2, for FreeBSD and Linux alike, from
[budyk-static-deps](https://github.com/click0/budyk-static-deps):
static archives built reproducibly from the ports' own source hashes
and pinned here by SHA-256, so neither a package update nor a new build
image changes what a release links. Against 0.8.9, every binary has
libyaml 0.2.7 instead of 0.2.5; Lua 5.4.8 and Argon2 20190702 are as
they were. A static build without the archives still works: one that
finds no `libyaml.a` builds libyaml from its pinned source. The record
format does not change: the rings of 0.8.6 to 0.8.9 are used as they
are.

### Changed

- **The FreeBSD binaries take libyaml, Lua and Argon2 from
  [budyk-static-deps](https://github.com/click0/budyk-static-deps)**,
  not from FreeBSD's packages: static archives of libyaml 0.2.7, Lua 5.4.8
  and Argon2 20190702 built from their pinned sources (the ports' own
  hashes) with budyk's hardening flags, one per FreeBSD major and
  machine, each pinned by SHA-256 in `cmake/static-deps.sh`. The cross
  build's sysroot (`freebsd-sysroot.sh`) puts it in `usr/local` instead
  of the three packages, and no longer reads pkg.freebsd.org (nor needs
  zstd, openssl or python3); the release's FreeBSD builds and CI's static
  configuration on FreeBSD take it through `CMAKE_PREFIX_PATH`. The
  versions are the ones the packages have now (0.8.9's libyaml, from the
  packages of the day, was 0.2.5); what changes is where they come from,
  and that a package update no longer changes a release. On
  FreeBSD, `cmake/static-deps.sh host DIR` and
  `-DCMAKE_PREFIX_PATH=DIR` give a static build of one's own the same.
- **So does the Linux binary.** It had the build image's Ubuntu packages,
  which change with the image (0.8.9's, built on 26.04: Lua 5.4.8 and
  libyaml 0.2.5; 24.04's Lua is 5.4.6): it has libyaml 0.2.7, Lua 5.4.8
  and Argon2 20190702 now, the FreeBSD binaries' own, from the
  `linux-amd64` archive, whatever image builds it. CI's static Linux job
  takes the same archive; the shared, sanitizer and analysis builds keep
  the distribution's. `tests/check_static_deps.sh` fails a static
  configure (Linux, and FreeBSD's, where the packages are installed
  beside the archive) that took any of the three from anywhere else.

### Fixed

- **A static build on FreeBSD failed: libyaml's package has no
  `libyaml.a` since 0.2.7.** The port configures it `--disable-static`,
  so `cmake` stopped at `Could not find YAML_LIB_UTIL`, and with it the
  FreeBSD amd64 CI and release builds (aarch64's packages were still at
  0.2.5). A static build that finds no `libyaml.a` now builds libyaml
  0.2.7 from its release source, pinned by SHA-256 (the port's own), which
  the configure step downloads; `-DFETCHCONTENT_SOURCE_DIR_LIBYAML=DIR`
  takes an unpacked copy instead, and `-DBUNDLED_LIBYAML=ON` builds it so
  on any system. The three separate lookups of libyaml became one target.

## [0.8.9] — 2026-11-16

The tenth round of module reviews: four fixes, nothing on disk changes.
An SMTP channel whose URL has no scheme (`smtp.mail.example:587`, which
curl reads as SMTP from the host) now forces STARTTLS the way a
`smtp://` one does, so a password is never sent in the clear; only an
explicit `smtps://` opts out. In on-demand mode an `escalate()` from a
watched file's change counted each rule's cooldown down twice — once on
the idle tick that ran the rules, once on the collecting tick it
triggers a few milliseconds later — so cooldowns expired about twice as
fast and a rule fired roughly twice as often as its `cooldown` allows;
each cooldown counts down once per collection now. A filesystem that
reports more free inodes than it has (some FUSE and network mounts, and
FreeBSD's `f_ffree` read unsigned when the kernel returns -1) underflowed
to an inodes-used figure near 1.8e19 % and a false alert; free inodes
above the total are no reading now, as a zero total already was. And a
WebSocket session that expired on the collector tick no longer fsyncs the
session file from that tick — the eviction is written on the next
autosave — so slow storage cannot stall a tick. The record format does
not change: the rings of 0.8.6, 0.8.7 and 0.8.8 are used as they are.

### Fixed

- **A scheme-less SMTP URL sent the password in the clear.** curl guesses
  the protocol from the host when the URL has no scheme, so
  `smtp.mail.example:587` is SMTP — but the STARTTLS guard matched only a
  literal `smtp://`, so `--ssl-reqd` was left off and `AUTH` went over a
  plaintext connection. STARTTLS is now forced whenever a password is set
  and the URL is not explicitly `smtps://`.
- **On-demand escalation double-counted rule cooldowns.** A watched
  file's change runs the rules on an idle (L1/L2) tick; an `escalate()`
  there collects at once on a second tick a few milliseconds later. Both
  ticks counted the cooldowns down, so cooldowns expired about twice as
  fast and a rule fired roughly twice as often as its configured
  `cooldown`. Cooldowns now count down once per collection.
- **A filesystem with more free inodes than total inodes underflowed.**
  On some FUSE and network mounts (and FreeBSD's `f_ffree`, read
  unsigned, when the kernel returns -1), `f_ffree > f_files`: the used
  count wrapped to a huge unsigned value and `fs.inodes_used_percent`
  reached about 1.8e19 %, enough to trip any threshold. Free inodes above
  the total are treated as no reading, like a zero total.
- **A session expiring on the collector tick fsynced from that tick.**
  When a WebSocket session's TTL lapsed, `verify()` evicted it and called
  `autosave()`, which fsyncs the session file — blocking I/O on the main
  thread, against the never-block-the-tick rule. The eviction is dropped
  from the in-memory map on the tick and persisted on the next scheduled
  autosave instead.

## [0.8.8] — 2026-11-11

The ninth round of module reviews, and the delivery fix for 0.8.7, which
went out with no files: the Linux packages are built next to the
tarballs now, and the release dry run checks the publish job's patterns
match all 20 assets. The Linux collectors no longer double-count an NVMe
multipath disk, read an unwired Super I/O input or an ACPI zone never
set as a temperature, read drivetemp every tick (a command to the drive
that kept it spinning and a hung one held the tick), count a DSA switch
port twice, keep an autofs automount mounted by stat'ing it, or report a
`see_other_uids`/`hidepid` process table of one; a CPU taken offline or
back makes a baseline, not a sample of garbage, and hidden mounts are
found by the mount tree, not the order of the lines. In storage, a ring
is a regular file of one name (not a link or a FIFO root could be made
to follow or hang on), `fsck` fails a swapped or mis-sized ring, a full
disk's store error is logged once per ring, `suggest-rules` no longer
reserves the whole ring, sizes are 64-bit, a query with `until` after a
clock step back reads the run written since, `level=all` keeps the fold
where a finer ring's history begins, and a conversion whose directory
sync fails is a warning, not a failed start. In the web server, the
DNS-rebinding check reads `X-Forwarded-Host` (a proxy that rewrites
`Host` let every name in), `web.trusted_proxies` keys the login throttle
on the real client, a one-byte head is cut at 1 s, `allowed_hosts`
applies on a network listen, and a tick of many long alerts is held to
a 256 KiB WebSocket frame instead of dropping every dashboard. The file
watcher no longer stores a sample for a watched file's change (a busy
log put L1 at 4 Hz and ran every cooldown out in seconds since 0.8.6),
watches a path not there yet through its parent directory, refuses a
FIFO, reports a directory's entries on both platforms, prints each
change from `watch-files`, and logs a file bind-mounted on its own that
was replaced on the host. In the rules, work the instruction count
cannot see (a comparison or a `table.sort` of long strings) is held to
the thread's CPU time, `alert()` is charged by its bytes, `escalate()`
takes a level's name in any case, the configured escalation thresholds
decide, `smtp://` with a password requires STARTTLS, and the rule state
is written only when it changed. The record format does not change: the
rings of 0.8.6 and 0.8.7 are used as they are (the ring header's step
field was reserved before).

### Fixed

- **The v0.8.7 release went out with no files.** 0.8.7 built the Linux
  packages into `packages/` (so the Fedora container got that directory,
  not the workspace), and the artifact kept the directory: the publish
  job's `dist/*.deb` matched nothing and the job failed after the
  release was created. The packages go up next to the tarballs, and the
  dry run checks that the publish job's patterns match the 20 files
  (it had passed: the publish job is skipped there).
- **NVMe native multipath doubled the disk totals**: each path of a
  namespace (`nvme0c0n1`, a disk the kernel hides) counts every I/O as
  the head (`nvme0n1`) does. Hidden disks are left out.
- **An unwired Super I/O temperature input became the host's
  temperature**: nct67xx and it87 chips read +127 °C (or -128) for an
  input with nothing on it, and `thermal.max_celsius` read 127 for the
  host's life. Such readings, and sensors that say they are faulty, are
  none.
- **drivetemp's sensors were read every tick**: each read is a command to
  the drive, which kept disks set to spin down spinning, and a hung disk
  held the tick for up to a minute. They are not read. The thermal
  core's hwmon twin of an ACPI zone is no longer counted twice.
- **A filesystem automounted on autofs stayed mounted for ever**: each
  stat of its mount point counted as a use and its idle timer never ran
  out. It is left out, and so are virtiofs, orangefs, coda, ocfs2, gfs2
  and beegfs, whose statfs can wait on a daemon or a cluster lock.
- **hidepid: another process of budyk's user** (an alert's curl, an
  `exec()` command) made the hidden process table a reading of two;
  pid 1 decides alone.
- **iowait going back** (the kernel moves a woken task's wait to idle)
  read idle over 100 % and a core's total 0; what it lost is taken off
  idle.
- **A DSA switch port and its conduit both counted** in the network
  totals: an interface whose link is another interface is left out.
- **FreeBSD: with `security.bsd.see_other_uids=0`** (bsdinstall's "Hide
  processes running as other users") budyk's user saw its own processes
  only, and `proc.total` read 2; the group is left out, as under Linux's
  hidepid. On ILP32 the ICMP counters were misread (`u_long` against the
  kernel's `uint64_t`); the group is left out there.
- **Docs:** `net.interfaces[...].up` is the interface's set-up flag, not
  its link; the thermal sources; the 32-bit counter wrap a known gap.
- **`cmake --install` with a prefix of `/usr` still put the example
  config in `/usr/etc/budyk`**, though 0.8.7 said otherwise: the
  relative `CMAKE_INSTALL_SYSCONFDIR` stays `etc` under the prefix. It is
  `CMAKE_INSTALL_FULL_SYSCONFDIR` now, and CI installs with both
  prefixes (`tests/check_install.sh`).
- **The rules' log lines went to stdout**: `print()` and the `log`
  action, though the docs call it the daemon's log, which is stderr; a
  `budyk serve 2>>budyk.log` lost them. They go to stderr.
- **A YAML rules file that is a mapping read `rules:` and ignored any
  other key** (`rule:`, a second list) without a word; another key is an
  error. The mapping form is documented.
- **The login's 415 went out as `415 OK`**: a status without its own
  phrase took "OK". 415 is "Unsupported Media Type", and a status not
  listed takes its class's phrase.
- **The spec's example of a rule per interface (§3.6.2) does not load**:
  it reads `net.interfaces` at file scope, before there is a sample. The
  spec marks it and gives the loop inside `when`, and the load's error
  says why: "the rules file runs before the first sample".
- **Docs:** `freeze()` disabled names `rules.freeze.enabled` as `exec()`
  names its key; the configure summary said `exec(): OFF` for every build
  (`ENABLE_EXEC` is not wired); a key given twice is read the first time,
  not the default; a telegram channel's `url` replaces the whole endpoint;
  the man page lists `help`, `--version` and the other spellings and how
  often `rule_state.tsv` is written; the spec's L1 reads the `standard`
  set by default, not five groups, and a record's level byte is 4..19
  for a custom level; README.uk.md says what README.md says (the
  session cookie's name, the login's checks, the global cap, a password
  change, `service budyk reload`, the alert and `print()` limits).
- **Root running `budyk serve` or `fsck --repair` on the service's
  data_dir wrote through links budyk's user could plant**: a ring or a
  temp file (`rule_state.tsv.tmp`, `sessions.tsv.tmp`) that was a link
  to a root-owned file was opened, sized and written. A ring must be a
  regular file of one name, not a symbolic link (put data_dir itself
  where the rings should be), as the lock already had to be; the temp
  files are made anew, not opened through what was there.
- **A FIFO under a ring's name hung `fsck` and `suggest-rules`** in
  `open()`; a directory was "shorter than a ring header". Anything but
  a regular file is refused, with that reason.
- **`fsck` said "ok" for rings `budyk serve` refuses**: two rings
  swapped (another tier's name), or a ring of another size than the
  config's `storage` settings. Both are problems now (exit 4).
- **On a full disk the store error log flapped**: tier2, written once an
  L2 interval, failed at each, and the ticks between, whose tier1 writes
  succeeded, logged "storing samples again" (some 5760 lines a day). A
  ring is failing until a write to it succeeds.
- **`suggest-rules` reserved memory for the whole ring**, whatever
  `--window`: a full 20 GB tier2 ended it with `bad_alloc`.
- **32-bit builds:** a ring's size is computed in 64 bits, and glibc's
  `off_t` is 64 bits (`_FILE_OFFSET_BITS=64`): a ring over 4 GiB was cut
  and refused at the next start, one over 2 GiB failed its `ftruncate`.
- **Behind a proxy that rewrites `Host` (nginx's and Apache's
  defaults), the DNS-rebinding check let every name in**: `Host` was the
  proxy's `127.0.0.1`, and the browser's name, in `X-Forwarded-Host`,
  was not read. A rebinding page read the API, through Apache the
  WebSocket too, and with a password on could post guesses. Each entry
  of `X-Forwarded-Host` is held to budyk's names as `Host` is, and the
  README says the proxy must pass the browser's name.
- **Behind the recommended reverse proxy, five wrong logins a minute
  kept everyone out**: every client was the proxy's address to the
  throttle. `web.trusted_proxies` names the proxies whose
  `X-Forwarded-For` (its last entry) is the client.
- **One byte per connection held the HTTP thread for the whole 5 s
  bound**, 64 queued ones for minutes: the head must be in within 1 s
  of its first byte; the body has the rest.
- **`web.allowed_hosts` did nothing on a network address**, without a
  word: the names are checked there once it lists some, and a network
  listen without a password is warned about at start-up.
- **The cap on failed logins from all addresses engaged silently**: the
  failure that fills it is logged, and a `max_login_failures` above 50
  raises it (one address was refused below its own limit).
- **README:** two hosts of the same name on the same port share a
  session cookie.
- **A watched file's change made a full tick, stored in the rings**
  (adaptive and always modes): since 0.8.6 the change ends the sleep,
  and the loop collected and stored a sample for it. A log file written
  a few times a second put L1 at 4 Hz, the year of L1 history gone in
  hours, and every rule's cooldown (counted in ticks) passed in seconds:
  a 5 h one in 15 s, an alert again and again. A change now runs the
  rules that read `files`, on a sample of the watched files alone, and
  the sleep goes on to the interval; nothing is collected or stored for
  it, the other rules wait for the tick, and no cooldown counts it. The
  next stored sample counts the changes. In on-demand mode an idle tick
  counts for the cooldowns.
- **A watched path that did not exist yet was seen at the next tick**:
  up to the L1 interval late, and a file made and removed in between
  (an `authorized_keys` written, used and deleted) never. The nearest
  directory above it is watched for it, and its creation wakes the
  daemon. `budyk watch-files --timeout -1` never reported it.
- **A watched path replaced by a file budyk cannot watch was silent**:
  `visudo` writes a new `/etc/sudoers` without the ACL that let budyk
  read the old one, and every later change went unseen with nothing in
  the log. It is logged once ("there but cannot be watched"), and the
  docs advise a group or a default ACL on the directory.
- **`files["/path"]` was nil until the path's first event**, so a rule
  written as the README shows it failed until then (and after every
  restart); every configured path has an entry from the start.
- **A watched directory reported a write to a file inside it on Linux**,
  not on FreeBSD: it reports itself and its entries on both.
- **FreeBSD: a FIFO at a watched path held the daemon** in `open()`
  (anyone who could write the directory could stop every collection and
  alert); only regular files and directories are watched. At most 32
  events were read a poll (a `pkg upgrade` reported over four ticks);
  every one is. Removing another hard link of a watched file reported
  it deleted and created; it is a change. A watched file's filesystem
  cannot be unmounted while budyk runs (kqueue holds it open): said.
- **`budyk watch-files` exited at the first change**, though the man page
  said it prints them for the timeout; it does, each as it comes (its
  first line waited for the exit on a pipe), and a SIGTERM or Ctrl-C ends
  `--timeout -1` with 0. The start-up line counts the paths not there yet.
- **A rule comparing long strings held the collector tick for a
  minute** under the default limits: `a == b` on two 5 MiB strings is
  one VM instruction and a 5 MiB memcmp, which the instruction count
  cannot see (200 000 of them: 55 s). Work the count does not see is
  held to the thread's CPU time, 1 µs an instruction of
  `rules.limits.instructions`, 1 s at the default ("CPU time limit of
  1000 ms exceeded"): enough for a small board, where a million
  instructions take a few hundred ms.
- **`alert()` in a loop wrote 670 MB to the log in one tick** (5.6 s),
  each call one instruction; it is charged by the bytes it sends out,
  as `print()` is.
- **`escalate("Burst")` for a custom level `burst` returned true and
  escalated nothing**: the rules took the name in any case, the
  scheduler only as written. Both take it in any case, and an
  escalation the scheduler refuses is logged.
- **The escalation thresholds above 8 / 95 % / 80 % did nothing**: the
  hidden critical values were checked first and on their own, so a
  `load_1m: 32` on a 32-core host still went to L2 at a load of 10 and
  to L3 after `escalate_after`. A reading over its configured threshold
  is an anomaly, over the critical one as well a critical one.
- **SMTP over `smtp://` sent the password in clear**: curl does not
  upgrade an `smtp://` connection unless told to, and authenticated
  before any TLS on a submission port that offered STARTTLS. With a
  `token`, `smtp://` requires STARTTLS (`--ssl-reqd`); a relay without
  it fails the send. `smtps://` and a relay with no password are as
  they were.
- **The rule state was written and fsynced every L1 tick** whether it
  changed or not (the idle disk figure counted the records alone); an
  unchanged state is not written again.
- **`table.sort` with no comparator held the collector tick for
  seconds**: it compares strings in C, an O(length) `memcmp` the
  instruction count saw as one unit, so 2000 references to one 4 MiB
  string sorted for 5 s under the default limits. The elements' bytes
  are charged now, each about `log2 n` times (the comparisons it takes).
  A sort with a comparator runs it between comparisons, where the
  count hook fires and the CPU-time limit already applies.
- **A window in the past (`/api/range` with `until`) after a clock step
  back left out the run written since**: the binary search for `until`
  took the ring to be in time order, landed among the records from
  before the step and walked down from there. Each ring's header keeps
  where the newest step back is (the reserved bytes at +36; an open
  also looks over the newest 1024 records for one an older budyk or a
  power loss left), and while it is in the ring the walk starts at the
  newest record.
- **`level=all` had a gap where a finer ring's history begins**: a
  folded record was dropped when the finer ring held samples from its
  window, though the ring had wrapped inside the window and kept only
  its end. A folded record is dropped only where the finer ring reaches
  back to its window's start.
- **A ring converted from an older budyk's failed the start when the
  directory's sync failed after the rename**, though the ring was
  converted; the next start found a ring of this version and never
  synced the directory. That failure is now a warning ("a power loss
  could bring back the old ring") and the start goes on.
- **The conversion synced its new ring by opening it again by name**:
  root running `serve` on the service user's data_dir held its start
  on a FIFO put there. The ring is synced through its own descriptor,
  and the directory opened as one (`O_DIRECTORY`, non-blocking).
- **A filesystem left out, or one covered counted, for a tick**:
  mountinfo is read twice, and the second read took line k's "hidden"
  verdict from the first read's line k; a mount removed in between gave
  every later line its neighbour's (a run with 2000 mounts going away:
  the real one missing in 258 of 400 reads). And after `mount --move` an
  older mount listed before the newer one it was moved onto was taken
  for the hidden one: the point's numbers under the lower one's type and
  device. Hidden is now by the mount tree (a mount another is mounted on
  at its point, and every mount under it), looked up by mount id.
- **A CPU taken offline or back made one sample of garbage**: the
  kernel's aggregate counts an offline core's idle and iowait by another
  counter, and the tick read iowait 330 %, the parts 387 %. That tick is
  a baseline; a core that comes back starts anew in `cpu.cores`.
- **FreeBSD: an ACPI thermal zone never set read -273 °C**
  (`thermal.max_celsius` where it was the only sensor): like Linux,
  127 °C or more and -60 °C or less are no reading.
- **FreeBSD: the clock read synchronised for ever after ntpd or chronyd
  died**: the kernel lets the maximum error grow but never marks the
  clock unsynchronised itself. A maximum error of 16 s or more is
  unsynchronised, as Linux's kernel has it.
- **A watched file bind-mounted on its own (`docker -v FILE:FILE`) went
  blind after the first save by rename on the host**, without a word:
  the path keeps the old file. It is logged once ("mount its directory
  instead"), and the README's Docker section says so.
- **A tick of many long alerts dropped every remote dashboard**: 256
  alerts with 4 KiB messages of control bytes, each escaped to six,
  came to a 6 MiB WebSocket frame, and a client was dropped once more
  than its 1 MiB backlog was owed after the frame, however it read.
  The alerts frame holds the newest that fit in 256 KiB and says how
  many it left out (`"omitted"`; all are logged, the last 100 in
  `/api/alerts`), and a client is dropped when it was over the backlog
  before a frame.

## [0.8.7] — 2026-11-05

Six security fixes, each from the eighth review round. An exec or freeze
allowlist with every entry commented out (YAML's null) allowed anything;
it allows nothing and says so. On FreeBSD, an upgrade left a `config.yaml`
edited under 0.8.5 world-readable, with the alert channels' secrets and
the password hash; the port makes it root:budyk 0640. Behind a reverse
proxy under a path, the session cookie went to every application on the
host; a proxy that sends `X-Forwarded-Prefix` gets one for that path. A
NUL byte in an LLM reply hid an `exec()` from `suggest-rules`'s check;
control bytes are refused and the check reads the text whole. A SIGTERM
waited out every inline `exec()` of the tick (two hung commands held it
past systemd's 90 s, and the SIGKILL lost the rule state); the stop flag
cancels the command and ends the tick. `freeze()` refused budyk's pid but
not its threads' ids. CI and release workflows run with a read-only token.
Then the fixes: the config and a YAML rules file are read as one document
from a regular file (a directory named `rules.yaml` aborted the daemon, a
FIFO held it); a YAML rule's typo, duplicate key or list where a value
belongs is an error naming the rule, and a `when` that does not parse
names the rule and its line; `1.1h` is a duration; the SIGHUP check and
the engine load the same bytes. `suggest-rules` weighs each record by the
time it stands for, checks the reply as this config's daemon would load
it, writes no rule that would hold all the time, and refuses an empty
window. The dashboard fetches the level table on every reconnect, draws
the chart in time order after a clock step, keeps a failed history load
visible, shows a 403's reason and fits a phone. `budyk tui` logs in again
after a login that did not get through, ends on `q` and Ctrl-C while a
request waits, bounds a reply, and asks once a second whatever the keys.
The Linux packages recommend `curl`, the .deb is xz, the .rpm records the
config's owner and provides the user and group it creates; the Docker
health check reads the daemon's own config. A tick longer than its level's
interval is logged, `web.min_send_rate` is a setting, and `fsck` next to
a running daemon no longer mistakes the record being written for a crash.

### Added

- `budyk tui`: `q`, Escape and Ctrl-C end it while a request waits too
  (a stalled daemon held the key unread for the 8 s bound; a reply that
  kept trickling, for ever); a request is bounded as a whole (60 s) and
  a reply at 16 MiB ("reply over 16 MiB": a port that streams was read
  into memory until the OOM killer).
- A tick longer than its level's interval is logged, when it starts and
  when it stops ("a tick took 412 ms (collecting 405 ms, ...), longer
  than the level's interval (fast: 100 ms)"): the period is the tick's
  length then, and the rates are over it, and the log said nothing.

- `web.min_send_rate` (KiB/s, default 256, as before): the rate a client
  must take a response at, past the I/O timeout, or it is cut off. The
  dashboard's 7-day history (1000 points, about a megabyte) was lost on
  a link under about 1 Mbit/s, with nothing to set.

### Fixed

- **The dashboard kept the level table from its start**: after a
  daemon restart with other custom levels under the same ids (they
  are numbered in config order) it named a level by the old table
  ("burst" for what was now "deep_sleep"). The table is fetched again
  on every (re)connect.
- **A clock step back drew the history chart backwards and off it**:
  the points were drawn in the rings' and the page's order, and the
  axis took the first and the last as its ends (points at x = -53 and
  1023, the axis reading 16:48 … 15:53); with rings' data from before
  the step, the live ticks after it were not drawn for the step's
  length. The points are drawn in time order, each instant once.
- **A failed history load was hidden within a second**: "error" until
  the next tick's frame redrew the live samples over it ("200 pts",
  the last few minutes under the 7d button). It says "history: error,
  live samples only" until a load succeeds.
- **A refused login said "Server returned 403"** while the reply said
  why (a Host that is not budyk's: "add it to web.allowed_hosts"; a
  cross-origin login). The reason is shown after the status.
- **On a phone the dashboard was wider than the screen**, the readings
  squeezed into a column a word or two wide. Under 40rem the label and
  the bar share a line with the value under them, and the tables
  scroll sideways.
- **Behind a reverse proxy under a path, the session cookie went to
  every application on that host** (`Path=/` always): the token
  reached `/app/`'s backend and its logs. A proxy that sends
  `X-Forwarded-Prefix` (`/budyk`) gets a cookie for that path alone;
  a value that is not a plain path, or none, is `/` as before.
- **`budyk tui` gave up on the password after one login that did not
  get through.** When the session had to be renewed, any login result
  but 200 ended the attempts for good, with "the password is no longer
  accepted": a connection closed with no reply (the daemon restarting,
  its HTTP thread held by idle clients ahead), a proxy's 502, a
  timeout. Only a 401 is for good; a 429 waits out its `Retry-After`
  (60 s without one); anything else is tried again in 5 s, and the
  screen says which ("session ended; login failed (recv: Connection
  reset) — logging in again in 5s").
- **`budyk tui` sent the daemon a request per key press.** The rest of
  the second was slept out only when no key came, so a held key or a
  paste (200 keys over 2 s) made 200 requests of the daemon's one HTTP
  thread. A key that is not a quit, and a resize, waits for the tick.
- **`budyk tui` kept the level table from its start**: after a daemon
  restart with other custom levels under the same ids it named a level
  by the old table (the table was fetched again only for an unknown
  id). It is fetched again after a connection error and after a
  re-login.
- `budyk tui` drew "iowait 0.0%" on the Procs line while the CPU row
  said "measuring..." (the cpu group a baseline, its fields zeros).
- **FreeBSD: an upgrade left a `config.yaml` edited under an older
  budyk world-readable.** 0.8.6 made the file root:budyk 0640 for a
  fresh install (the `@sample` keyword's mode is the copy's), while one
  installed by 0.8.5 as root:wheel 0644 and edited since (the sample
  no longer matched it, so pkg kept it) stayed 0644, with the alert
  channels' secrets and the password hash in it. The package makes an
  existing config root:budyk 0640 on install, and the pkg-message says
  so on an upgrade.
- **Linux packages: `curl(1)` is recommended** (the alert channels and
  `suggest-rules --ai` run it; a host without alerts needs none), and
  the README no longer says "no runtime dependencies" without that.
  The .deb is xz-compressed (dpkg before 1.21.18, Debian 11 and
  Ubuntu 22.04, cannot read the zstd newer hosts' dpkg-deb makes); the
  .rpm records the config as root:budyk 0640 (`rpm --setperms` and
  `--restore` made it world-readable again, `rpm -V` flagged it); the
  .deb's postinst no longer fails when the admin deleted the packaged
  config; the .rpm provides the `budyk` user and group it creates
  (Fedora 42+'s rpm requires `group(budyk)` for the config's owner).
- **`cmake --install` with a prefix of `/usr` put the example config
  in `/usr/etc/budyk`**: it goes to `CMAKE_INSTALL_SYSCONFDIR`
  (`/etc/budyk` there, `/usr/local/etc/budyk` otherwise, as before).
- **The Docker health check read a fixed config path**, not the one
  the daemon runs with: `serve --config /config/budyk.yaml` on another
  port was "unhealthy" for ever. It reads the `--config` of the `budyk
  serve` in the container, then `/etc/budyk/config.yaml`, then the
  example.
- **CI and release workflows ran with a token that could write to the
  repository** in every job, third-party actions and VM copies of the
  workspace included. They run read-only (`permissions: contents:
  read`), the checkouts of the build jobs keep no credentials, the
  publish job alone writes; the Linux packages are built into
  `packages/`, which is what the Fedora container gets (it was the
  workspace), now `fedora:44` (41 is end-of-life). Pinning the
  third-party actions to commits is left to the maintainer.
- Docs: the systemd unit allows writes under `/var/db/budyk` alone,
  so another `data_dir` needs a drop-in (README, the unit, the
  example config); the Ukrainian README has the hand-install steps;
  the Docker compose file's filesystem readings are the container's
  mounts (README, CLAUDE.md).


- **A SIGTERM waited out every inline `exec()` of the tick.** An
  `exec(cmd, { wait = true })` on the main thread ran to its timeout
  (up to 60 s) whatever the signal said, and the tick went on to the
  next rule: two rules waiting on hung commands held the shutdown for
  118 s, past systemd's 90, and the SIGKILL lost the rule state since
  the last periodic save, the open fold windows, and left the commands
  running. The stop flag cancels an inline command (killed with its
  process group) and ends the tick's rules.
- **`freeze()` refused budyk's pid but not its threads' ids**: on
  Linux `kill()` with a thread id signals the whole process, and
  `/proc/<tid>/comm` reads "budyk" as the pid's does, so a rule with a
  number from elsewhere than `proc.top` could stop the daemon. One of
  budyk's own thread ids is refused as its pid is.
- A session that expired while its WebSocket was open (the main thread
  evicting it) and a login (the HTTP thread) autosaved at once, and
  both wrote the "last save result" the log line compares against
  without a lock (ThreadSanitizer: a data race, once the saves fail).
  It is an atomic.
- `drop_sessions()` closed clients by fd number after releasing the
  hub's lock: the HTTP thread could meanwhile drop that client, accept
  a connection with the same number and add it, and the new, valid
  client was the one closed. Matched by fd and token.
- An alert whose `curl` could not be forked named the wrong error: the
  errno was read after the environment's buffers were freed. The
  fork's saved errno is used.
- The wake pipe's failure message printed a bare errno number.


- **The dashboard's history chart said "no data" in on-demand mode**, and
  ended a level's interval ago in the other (5 minutes at L1): it drew
  the rings alone, while the page held the catch-up's 300 samples and
  every tick's since. The samples the page holds are drawn after the
  rings' newest point, and the chart moves with the ticks.
- **`/api/samples` without `last` served the whole hot buffer**: 170 MB
  at `hot_buffer.capacity: 100000`, the HTTP thread's ten seconds, for
  the dashboard's session probe. It serves the newest 300 (the
  catch-up's size); `?last=N` the newest N, up to the buffer.
- **`budyk fsck` next to a running budyk could call the record being
  written a problem** (exit 4, "a crash before the index update"): a
  record reaches its slot before the index moves, and a check in that
  moment read it as one a crash left behind (the emulated arm64 CI,
  slow, saw it). With a budyk running, such a record is noted as being
  written, no problem; with none, it is one a crash left, as before.
- **The tick's own length was added to every period.** The loop slept
  the level's whole interval after the tick, so a 50 ms tick made L3
  0.95 Hz and a 100 ms level 6.7 Hz, and every rate was over a period
  that much longer than the one set. The sleep ends the interval after
  the tick's start (`sleep_left_ms()`).
- **A watched file's change waited for the next tick**: in on-demand
  mode with no client up to the L1 interval later (5 minutes by
  default), while this file said "reported when it happens". The file
  watcher's descriptor is in the sleep's `poll()`: a change wakes the
  loop (no sooner than 250 ms after the tick, as a client's connect
  does), the rules run on it, and in on-demand mode an `escalate()`
  there collects at once.
- **An alert that is not ASCII arrived wrong on ntfy and by mail.** A
  rule's name went raw into ntfy's `Title` header and the mail's
  `Subject`, where a header line is ASCII: shown as mojibake, or the
  request refused. Both are RFC 2047 encoded words now (UTF-8, base64)
  when a byte is not ASCII, plain otherwise. A message that is not
  valid UTF-8 (a process name is anyone's bytes) was taken by ntfy as a
  file, and the alert arrived as an attachment named `attachment.bin`:
  the ntfy body, the mail body and the SMS are made valid UTF-8 (a bad
  byte is U+FFFD). The mail says `Content-Transfer-Encoding: 8bit`, as
  its body is.
- **A rule could assign `uptime_seconds`, or a sample table, for the
  rules after it.** `uptime_seconds = 0`, a typo for `==`, changed what
  every rule after it in the tick read, in silence, until the next
  tick's bind. What a rule assigns of the globals the bind sets (the
  sample tables, `files`, `uptime_seconds`) is set back once the rule
  ran, and is its error ("assigned 'uptime_seconds', which is budyk's:
  set back"); a rules file that assigns one at file scope does not
  load. Its own globals are set as before.
- **FreeBSD: `service budyk status` as anyone but root said "budyk is
  not running"** while it ran: daemon(8) makes the pid file 0600,
  budyk's, and rc.subr read no pid from it. The rc.d script makes the
  file 0644 once the service is started; `addons/freebsd/test-port.sh`
  asks as `nobody`.
- **Ctrl-C ended `budyk tui` with exit 1.** `initscr()` gave SIGINT a
  handler of ncurses' own, which set the terminal back and exited 1, so
  a script running the TUI read a failure in a plain quit. Ctrl-C ends
  it as `q` does, exit 0.
- FreeBSD: the CPU temperatures were read up to the first CPU without a
  `dev.cpu.N.temperature` sysctl. amdtemp(4) and coretemp(4) attach per
  package, so on a host with two the second package's CPUs can have the
  sysctl while the first's do not, and no temperature was read. Every
  CPU's (`hw.ncpu`) is tried.
- `tests/smoke/upgrade.sh` run against an older budyk of the same record
  format (0.8.5 under 0.8.6) failed for want of a conversion that had
  nothing to convert. Such rings must be used as they are, and the test
  checks that now (a conversion logged there is the failure); CI runs
  it against the build itself, next to v0.6.4 and v0.7.0.
- **An exec allowlist with every entry commented out let `exec()` run
  any program.** `allow:` followed by comments alone is YAML's null,
  which the loader read as no key, and an empty allowlist allows any
  absolute path (`rules.freeze.allow` the same). Such an allowlist
  allows nothing, and the config says so ("empty (every entry commented
  out?); it allows nothing"); an empty list, `[]`, still allows any.
- **Only the first YAML document of the config, or of a YAML rules
  file, was read.** `cat base.yaml site.yaml > config.yaml`, each
  starting with `---`, dropped site.yaml's settings (`web.auth.enabled`
  among them) without a word, and rules after a `---` were dropped; a
  syntax error after `---` or `...` was never reported. A second
  document is an error ("a second YAML document (after ---): the file
  must hold one"), as is the syntax error.
- **A YAML rule's unknown key, duplicate key or list where a value
  belongs was dropped without a word**: `cooldwon: 5` set nothing,
  `severity: [critical]` fired as a warning, and `message:` with no
  value sent an empty message. Each is an error naming the rule and the
  key, and the file is not loaded; a key with no value is one left out
  (the message defaults to the name). A `when` that does not parse is
  read before the file is put together, so the error names the rule
  and the YAML line, not a line of the generated Lua and its first rule
  (`[string "watch("r1", {..."]:56: 'end' expected`). A `when` ending
  in a `--` comment loads (it took the generated `end` with it). A NUL
  byte in a YAML rules file is refused, where the rules after it were
  dropped in silence.
- **A directory named by `rules.path` aborted the daemon**, at start
  and on SIGHUP: `rules.yaml` as a directory was read as a file of 2^63
  bytes. A FIFO there held the daemon until something wrote to it (as a
  FIFO named `--config` did). Both are read as regular files only, and
  refused in words ("Is a directory", "not a regular file"); a rules
  file over 16 MiB too. The rules file's extension is read in any case
  (`rules.YAML` was loaded as Lua).
- **A SIGHUP read the rules file twice**: once for the check and once
  for the engine, so a file replaced in between (a deploy's `mv` after
  the HUP) was loaded unchecked, and one gone by then left the daemon
  without rules ("running without rules"). The text the check loaded is
  what the engine loads.
- `login_window: 1.1h`, and every duration with one decimal whose
  product is not exact in binary (4.1m, 2.2h), was refused as "not
  whole seconds". Durations are read to the millisecond.
- A `rules.freeze.allow` entry longer than the kernel keeps of a process
  name (15 bytes on Linux, 19 on FreeBSD) matched nothing, in silence.
  It matches a process by its first 15 (19) bytes, and the config says
  so at load.
- `config.example.yaml` says a ring's size applies when the ring is
  created, and how to resize; the man page describes YAML rules.
- **`suggest-rules --ai` wrote code the check never saw.** A NUL byte
  in the LLM's reply (`\u0000` in the JSON) ended the C string the
  check loaded, while Lua's lexer skipped the byte and the daemon
  loaded the rules after it, an `exec()` among them. A reply with a
  control byte other than tab, LF and CR is refused; the check loads
  the text whole; the standard output is written whole.
- **`suggest-rules` weighed an L2 stretch ten times what the same time
  at L1 weighed.** Each record counted once: 30 s records for the hours
  a dashboard was open or an anomaly ran (the least baseline-like
  hours), 5-minute records for the rest, so every p99 came from those
  hours and the thresholds sat above them (an hour at 90 % CPU in an
  idle week gave `cpu.total_percent > 95`). Each record weighs the time
  it stands for, the gap to the one before it, at most the L1 interval.
- **`suggest-rules` checked the reply as a daemon with `exec()` on
  would load it**, whatever the config said: a reply calling `exec()`
  passed, and `budyk serve` with exec off refused the file ("exec is
  disabled", rules=0). The check engine is set up from the config: exec
  on or off, its allowlist, the limits, the custom levels' names.
- A Tier A threshold clamped inside the observed range made a rule that
  held all the time: swap at 96-98 % got `swap.used_percent > 90`, a
  CPU at p99 99 % `> 95`, 3 % of memory available `< 5` critical. Each
  is a comment saying why there is no rule.
- `suggest-rules` with no sample in the window sent "no samples
  available" to the LLM (a paid request) and wrote the rules it got
  back as "Generated from 0 samples"; Tier A wrote a header alone over
  `--output`. It says "no samples in the last 7d", exit 1, before any
  request or write. A record stamped in the future (the clock stepped
  back since) was in every window; it is in none.
- The note that an LLM suggestion calls `exec()` matched `exec(` and
  `exec (` alone: `exec{...}`, `exec "..."`, `exec[[...]]` and an alias
  passed without it. It matches the name wherever it stands.
- `curl(1)` is run with `-q` first, for alerts and the LLM: it read
  `~/.curlrc`, where a `-v` put the request's headers, the API key or
  the token among them, in the error file the log quotes.
- `ALL_PROXY` and `all_proxy` reach curl and `exec()` commands, as the
  other proxy variables do.
- `suggest-rules --window 366d` on full default rings held about 490 MB:
  the L2 records were copied twice on the way to the statistics. They
  are moved; what the window leaves out is dropped as the rings are
  read.
- Docs: spec §3.7.1 marked where the code differs (weighting, the
  templates, the prompt), the man page and the READMEs on
  `suggest-rules`.

## [0.8.6] — 2026-11-02

Eight security fixes. In the rules, `collectgarbage()` and `print()` are
charged to the instruction limit (a rule could hold the tick for minutes
or fill the log under it), what a rule hands to `alert()` and `exec()`
is bounded outside the Lua heap, a rules file is loaded as text only (no
bytecode), and `files` is read-only. In the web server, a password change
ends every session (the sessions file carries a fingerprint of the hash,
so after this upgrade every dashboard signs in once more), and the login
takes the dashboard's own page alone, as JSON, sent to one of budyk's own
names. Root no longer follows a link planted as the data directory's lock
file, and the FreeBSD port installs `config.yaml` 0640. Then the fixes:
in on-demand mode an `escalate()` from a file-watch rule collects, a
watched file's change no longer waits for a dashboard, and a path not
there yet is watched; a clock step in either direction no longer
escalates, lengthens sessions or empties a query; a dashboard connecting
while L3 runs gets every tick, and not the burst of an anomaly hours ago;
a stop, a silent connection, a slow reader and a flooding WebSocket
client no longer hold the HTTP thread or the tick; the Linux collectors
read hwmon temperatures, the ZFS ARC as available, a `hidepid` `/proc`
and an unreachable mount point for what they are; the FreeBSD collectors
no longer count the kernel's processes as blocked, md(4) and CTL LUNs as
disks, or a filesystem hidden under an NFS mount through the NFS server;
an alert channel's refusal is logged instead of counted as delivered, a
channel missing its fields is refused at start, and a child gets a
minimal environment; `freeze()` refuses budyk's own pid; a thread that
cannot be made is not the daemon's end; a session in use slides. `service
budyk reload` and `systemctl reload budyk` reload the rules, and the rc.d
script puts curl on the daemon's PATH. The record format does not
change: the rings of 0.8.5 are used as they are.

### Changed

- `budyk help`, `--help`, `-h`, `--version` and `-V` are taken (they were
  "unknown command", exit 1); the usage ends with a pointer to budyk(8).
- `service budyk reload` and `systemctl reload budyk` send the SIGHUP that
  reloads the rules; the systemd unit stops budyk alone (`KillMode=mixed`),
  which ends its own children with a grace period, where the default killed
  an alert's curl and an `exec()` command with it. The Docker image has a
  `HEALTHCHECK` on `/api/health`, and the compose file `init: true`.
- The FreeBSD rc.d script puts `%%PREFIX%%/bin` on the daemon's PATH
  (`budyk_env`): rc(8) starts services with `/sbin:/bin:/usr/sbin:/usr/bin`,
  where the curl the alert channels run is not, so every channel failed with
  "curl not found in PATH" when the daemon was started by `service` or at
  boot. The port depends on curl.
- The spec's §3.4.4 (the `collection:` config) and §3.7.1 step 6 / §3.7.3
  item 4 (what the LLM reply check does, where the key goes) say what the
  code does; `config.example.yaml` describes the tiers as the rings they are
  (tier2.ring the L2 samples and the L2 folds, tier3.ring L1's), names the
  files data_dir holds, the `escalate` action of a YAML rule, the login
  throttle's global cap, `priority`'s range; the man page lists
  `rule_state.tsv`, `sessions.tsv` and the rc.d pid file, and `proc.top`
  under `full`; the port's pkg-descr points at the sample the port installs.

### Security

- **A rule could hold the collector tick for minutes, or write
  gigabytes to the log, under the instruction limit.** `collectgarbage()`
  and `print()` work in C with nothing allocated, so neither the count
  hook nor the allocator charged them: a loop of full collections on a
  large heap, or `print(big)` in a loop, ran within one tick's budget.
  `collectgarbage()` is charged with the heap it walks ("stop" and the
  tuning options are refused), `print()` with the bytes it writes.
- **What a rule handed to `alert()` and `exec()` lived outside the memory
  limit.** `rules.limits.memory_mb` bounds the Lua heap; a string held
  there once was copied, whole, into the alert queue, each channel's
  job, the daemon's recent alerts and a WebSocket frame, and into a
  queued `exec()` job: 256 alerts of 15 MiB held gigabytes. An alert's
  name is cut to 256 bytes and its message to 4096 (marked `… (N bytes
  cut)`), `exec()`'s arguments together to 64 KiB, and the first alert
  past the 256 a tick keeps is logged.
- **A rules file could be precompiled bytecode**, which Lua does not
  verify and no sandbox survives. It is loaded as text only, and
  `string.dump` is gone from the sandbox.
- **`files` was writable.** A rule could set `files[p].tampered = false`
  and hide the event from the rule after it; the table and its entries
  are read-only proxies, as the sample tables are.
- **A password change ended no session.** The sessions file held only
  tokens and deadlines, so after `hash-password` and a restart whoever
  had logged in with the leaked password kept the dashboard and the
  API, for ever with the sliding expiration. The file carries a
  fingerprint of the password hash; one made under another is dropped at
  start, said in the log, and every dashboard signs in again.
- **Any web page could post to the login.** A page on another site sent
  `POST /api/auth/login` without a preflight (a no-cors fetch with a
  `text/plain` body), and five of those a minute throttled the admin's
  own address, the same 127.0.0.1 on a loopback listen or an SSH tunnel,
  out of the login and the TUI's for as long as the page stayed open;
  with DNS rebinding it could post guesses and read the answer. The login
  takes the dashboard's own page only (`Origin` against `Host`, 403
  otherwise) with `application/json` (415 otherwise), and on loopback it
  must be sent to one of budyk's names with a password on too.
- **Root followed a link planted as the data directory's lock file.**
  `sudo budyk fsck --repair` (and a `budyk serve` run as root) opened
  `<data_dir>/budyk.lock` through a symbolic or hard link, gave the file
  it led to away to the directory's owner, truncated it and wrote a pid
  into it: the service user, who owns the directory, could point the
  name at `/etc/shadow`. The lock is opened with `O_NOFOLLOW` and must be
  a regular file with one name; a link is refused, said so, and nothing
  is done to what it leads to. Root gives the lock away only when the
  file is root's own.
- **The FreeBSD port installed `config.yaml` world-readable.** It holds
  the alert channels' tokens and the password hash; the package now
  installs it root:budyk 0640, as the Linux packages do
  (`addons/freebsd/test-port.sh` checks the mode).

### Fixed

- **In on-demand mode an `escalate()` from a file-watch rule collected
  nothing.** The idle tick chose its L1 sleep before the rules ran and
  never looked again, so a request shorter than the L1 interval (60 s
  for `{ alert, escalate }`, against 300 s) had expired when the loop
  woke, and a longer one took effect an interval late: a tampered
  sudoers sent the alert and no L3 data. The level is re-selected after
  those rules run, and a level that collects is entered at once.
- **The warm-grace reset could make a tick a few ms after the previous
  one.** The sleep was cut to the time left to the reset with no floor,
  so on a host whose tick takes tens of ms the first L1 tick after a
  session ended could come 2–6 ms after the one before it, with rates
  over those ms (0 % or 100 % CPU) stored in the history and read by
  the anomaly check. The cap is no lower than 250 ms
  (`WarmGrace::cap_sleep_ms()`).
- **A custom level's `when` on the sample where a clock step back is
  seen was still missed when the level had been requested before**: the
  old request, expired on the old clock and never cleared, was "later"
  than the new one, which `request()` dropped, and `tick()` moved the
  old one under now. A request from before a step back is replaced.
- **A clock step forward counted as time an anomaly held**, so a
  two-tick anomaly escalated to L3 at once after NTP stepped the clock
  by hours ("anomaly held for 300 s"), and the client grace, the
  hysteresis and the requests ended early. The loop sees the step
  against the monotonic clock and moves the scheduler's timers forward
  as far (`Scheduler::clock_stepped_forward()`).
- **An escalation's 1 Hz burst stayed in the hot buffer for the next
  client's catch-up.** The warm-grace reset followed client sessions
  only; a dashboard opened at 09:00 got the 290 samples of an anomaly
  at 03:00. A fast level without a client arms the reset too.
- **A SIGHUP refused a rules file that calls `escalate()` at file
  scope**, though the same file loaded at start: the engine that checks
  the new file first knew no level names ("unknown level 'L3'"), so no
  edit of such a file could be applied without a restart. The check
  engine gets the names, and it is a probe: a file-scope `alert()` or
  `freeze()` ran there for real, so each reload sent the alert and
  stopped the process a second time.
- **An `exec()` that could not start was logged as a bare `rc=-4`**, and
  the inline form's `error` was that number. The log says what failed
  and why ("fork: Resource temporarily unavailable"), and `error` is
  that text.
- **The "queue full" alert log line printed the rule's name raw**, so a
  line break in it (a process name's) forged a log line.
- **FreeBSD: `proc.blocked` counted every sleeping kernel process.** A
  kernel process sleeps without PCATCH, so its idle sleep read as D
  (uninterruptible) and some 20 of them (`[kernel]`, `[cam]`,
  `[pagedaemon]`, `[syncer]`, `[zfskern]`) were "blocked" on an idle
  host for its whole life, the idle process "running": a rule such as
  `proc.blocked > 5` fired at once and never cleared. They count as
  sleeping, as Linux's kernel threads do.
- **FreeBSD: a filesystem hidden under another mount on the same point
  was read through the top one.** The skip checks looked at the hidden
  entry (a ZFS dataset), `statfs()` of its point reached the covering
  one (an NFS mount of `/home`): the NFS server was asked on every tick,
  the main thread blocked on a hard mount with the server down, and the
  export was listed as local; a tmpfs over a dataset was counted twice.
  A mount under a later one on the same point is left out, as on Linux.
- **FreeBSD: a failed `devstat_getdevs()` leaked libdevstat's device
  buffer** on every failing tick.
- **FreeBSD on a 32-bit CPU: `kern.cp_time`'s counters read as signed**,
  so once the idle sum passed 2^31 (some 49 days) one tick read 0 % CPU,
  and another at the wrap back. Read as unsigned.
- **Two budyks on one host name shared one session cookie.** Cookies are
  not kept apart by port, so two dashboards reached through SSH tunnels
  (`localhost:8081`, `localhost:8082`) or one reverse proxy's paths
  replaced each other's `budyk_session`: signing in to one signed you
  out of the other. The cookie is `budyk_session_<tag>`, the tag from
  the host's name and the port; the TUI takes either name.
- **A clock stepped back lengthened every session by the step.**
  Deadlines are wall-clock time plus the TTL and were never capped: a
  session made while the clock ran a day ahead lasted two days once NTP
  stepped it back. A deadline past `now + TTL` is brought down to that on
  load, on verify and on touch.
- **The sessions file's errors were never reported**, nor is it fsync'd
  before the rename. A full disk, a `.tmp` that cannot be made or a file
  left root's saved nothing and said nothing, and every browser signed in
  again after the restart; a power cut right after a login could leave
  the file empty. A save that fails is logged when its error changes, a
  file that cannot be read at start too, and the file reaches the disk
  before it replaces the old one.
- **The dashboard drew one of the 300 catch-up samples.** Since 0.8.5 the
  page's backfill asked `api/samples?last=1` and the WebSocket's catch-up
  frame was rendered as its last sample alone, so the file-watch
  sparkline started from one tick on every reload and reconnect. It is
  drawn from the catch-up frame.
- **A stop waited out the response being served.** `HttpServer::stop()`
  closed the listening socket and joined the thread, which was in the
  middle of a response bounded by its size at the minimum rate: minutes
  for a slow reader of `/api/samples` at a large `hot_buffer.capacity`,
  past systemd's stop timeout, so budyk was killed before the fold
  windows were written. The connection being served is shut down too.
- **A connection that sent nothing held the HTTP thread for the whole
  request budget** (5 s): a browser's speculative connections, or six
  silent ones opened on purpose, made the dashboard, the login and the
  TUI wait half a minute. One that has sent nothing by 1 s
  (`HttpServer::kFirstByteMs`) is closed; one that has sent a byte keeps
  the budget.
- **A close frame could land inside a frame the client was still owed.**
  A session's end (1008) and the echo of a client's close were sent past
  what the socket still held, and the browser saw 1006 or 1007. A client
  with bytes owed is closed without one.
- **On a 32-bit host the response bound wrapped past 4.3 MB** (the size
  times 1000 in `size_t`): a 9 MB `/api/range` got 2.7 s instead of 35.
  Computed in 64 bits.
- **`budyk fsck` on a data directory it could not reach said every ring
  was missing, and exited 0.** A directory it cannot list, or a ring it
  cannot reach (budyk's own 0750 directory checked by another user), is
  "cannot list" / "cannot check it" with the reason, exit 8, as budyk(8)
  says; only a ring that is not there is "missing".
- **`budyk watch-files` refused a path that was not there yet when it
  was the only one**, yet watched it next to a path that existed. It is
  watched as `security.file_watch` watches it ("does not exist yet:
  reported as created when it does"; "N not there yet" in the count).
- **The Docker image's HEALTHCHECK asked 127.0.0.1:8080 whatever the
  config said**, so a container on another port was "unhealthy" for
  ever (an orchestrator acting on that restarted a working daemon in a
  loop). The check reads `listen` and `port` from the config the daemon
  runs with (`/usr/local/bin/budyk-health`); CI runs it.
- **The hand-installed systemd unit failed before budyk could say what
  was missing.** Without `/etc/budyk`, `ReadOnlyPaths=` failed the
  unit's namespace setup (226/NAMESPACE); it is `-/etc/budyk` now, and
  the README gives the steps `cmake --install` does not do (the `budyk`
  user, the config at `/etc/budyk/config.yaml` 0640, the rules).
- **Tests that could not fail.** CI's check that the Docker image has
  curl was piped into `head` (the pipeline's status was head's, so a
  missing curl passed); the six SIGHUP+SIGTERM runs of `serve.sh` never
  looked at their log or exit status (a daemon that did not start
  passed); `cli.sh` accepted any non-zero exit with the expected message,
  an ASan abort included, and discarded the TUI's output; `crosscheck.sh`
  ignored the daemon's exit and a leak report. Each checks now, and the
  first run found what the signal runs' log had held all along: the
  stop and reload flags were `sig_atomic_t`, written by the handler on
  the HTTP thread (which takes the signal in `accept()`) and read by the
  main thread, a data race ThreadSanitizer reports. They are atomics.
- **A query whose window started after a stretch out of order read
  nothing.** After a clock step back the records of the new run are
  stamped before the ones under them, and a power loss can leave a
  previous lap's records under the write index (the header's page reached
  the disk, theirs did not); a `tier=` or `level=` query found the first
  older record at the top and stopped: a window after the step was empty,
  one across it the new run alone. The walk looks past such a stretch (up
  to 1024 records) before it stops. (`level=all` still searches by
  halves; a window inside such a stretch there can still miss records.)
- **`/api/range` with `until` in the past walked the whole ring** down to
  it, on the HTTP thread: a second on a full 250 MB tier1 from the page
  cache, far longer cold, for every such request, the TUI and the logins
  waiting. The walk starts at the newest record within `until`, found by
  a binary search; `since` past `until` is nothing, at once.
- **An upgrade right after a crash lost the record written but not
  indexed.** The start-up recovery counts in a record that reached its
  slot but not the index; the conversion of an older ring ran before it
  and copied the indexed records only, so with a newer budyk after a
  SIGKILL that record was gone (spec §3.5 promises no stored record is
  lost on a crash). The conversion copies it too; `count_unindexed()`
  reads a ring with its own record size.
- **A dashboard connecting while L3 ran missed the ticks of its
  catch-up.** The hot buffer was snapshotted, encoded and sent, and the
  client registered with the hub after that: a sample collected meanwhile
  went to a buffer already copied and to a hub the client was not in, so
  it reached the client from neither (some 30 ticks on a slow link in a
  test). The catch-up frame is made as the client is registered, under
  the hub's lock, so the tick's broadcast waits and finds the client; the
  hub sends the frame as the socket takes it, the HTTP thread waiting
  for the socket within the bounds a response has (a blocking send held
  it for a slow reader for as long as the frame took), the rest owed to
  the ticks. The frame carries the newest 300
  samples, not the whole buffer (152 MB at `hot_buffer.capacity: 100000`,
  three copies, ten minutes of the HTTP thread, which `http.stop()` then
  waited for at shutdown); `/api/samples` still serves the buffer.
- **Linux: a tick across a clock step read its rates as readings.** The
  collectors divide a counter's change by the wall-clock interval since
  their previous read; an NTP step at boot (a Pi with no RTC), a VM
  resumed from a snapshot or a `date -s` made that interval nothing or an
  hour, and every rate read as 0, or diluted 3600 times, stored as a
  reading. When the wall clock and the monotonic clock disagree about the
  interval by more than a second, the tick's rates are a baseline.
- **Linux, `/proc` mounted `hidepid`: the process group read budyk's own
  processes as the system's.** As the packaged unit's user, `readdir()`
  listed budyk's pids only, so `proc.total` was 1 and `proc.top` budyk
  alone, nothing logged. Pid 1 that cannot be read means the rest are
  hidden: the group is left out and logged once ("Permission denied").
- **Linux filesystems: a mount point budyk cannot reach was skipped in
  silence**, so a full filesystem under `/root` or a 0700 home was never
  reported as the service user; such mount points are counted and logged
  when their number changes ("3 mount point(s) budyk cannot reach"). **A
  filesystem hidden under another mount on the same point was listed with
  the top one's numbers under its own name and type** (`/dev/shm` mounted
  twice, an image mounted over a directory): only the top one is listed.
  A device name's `\040` is a space, as the mount point's was.
- **Linux memory: a kernel without `MemAvailable` (before 3.14) lost both
  the memory and the swap group** for the daemon's life; it reads free(1)'s
  sum (MemFree + Buffers + Cached + SReclaimable). **ZFS on Linux: the ARC
  counted as used**, as it did on FreeBSD before 0.8.4: a root-on-ZFS host
  read 40 points low and `memory_low` fired. The ARC above its minimum is
  reclaimable and counted available.
- **Linux thermal read `/sys/class/thermal` only**: a server whose sensors
  are hwmon chips (k10temp, coretemp, nvme, drivetemp, IPMI), most of
  them, had no temperature. The hwmon `temp*_input` files are read too.
- Linux: a 32-bit kernel's snmp counter (TCP segments, UDP datagrams)
  wrapping at 2^32 read as 0 for that interval; the wrap is counted. A
  process in state `K` (wakekill, kernels 3.9 to 4.13) counts as blocked,
  `x` (dead) is skipped like `X`. More CPUs than `cpu.cores` holds (1024)
  is said in the log as the other caps are. `tests/smoke/crosscheck.sh`
  leaves `zd`, `bcache` and `drbd` out as the collector does.
- **A SIGHUP while the rules file was missing or unreadable dropped every
  rule.** A deploy's `mv rules.lua rules.lua.bak` with a HUP in between,
  a mount briefly gone, a chmod mistake: the reload took "no file" as "no
  rules" and the daemon ran ruleless until the next HUP, in the words of a
  start without rules. On a reload such a file is a load that failed, and
  the rules loaded before stay; at start it is still no rules, said so.
- **In on-demand mode a watched file's change waited for a dashboard.** The
  watcher was read only on a collecting tick, and without a client there
  was none: a sudoers edit was reported when someone next connected, and
  the kernel's event queue filled meanwhile (every path then read as
  changed). The watcher is read on every tick, and when a file changed
  the rules run on a sample of the file_watch group alone.
- **A watched path that did not exist at start was never watched.** A
  `sudoers.d` drop-in, a log file, a filesystem mounted later: `add()`
  refused it for good, where a path lost after being watched was retried
  every poll. It waits, and is watched, as Created, as soon as it exists.
- **On Linux a watched directory missed a file moved in or removed.**
  inotify reported only a write inside it, where kqueue reports the entry
  too; `install x /etc/cron.d/` and `rm /etc/sudoers.d/x` gave nothing. A
  directory reports an entry made, removed or moved in or out.
- **Two rules of one name lost their saved state.** The state file keeps
  one line per name, so after a reload or a restart both read the second
  rule's zeros and the first re-fired mid-cooldown: a second `watch()` of
  a name is refused when the file loads.
- **`files` was nil with `security.file_watch` off**, so a rules file
  shared with hosts that watch files errored on every tick ("attempt to
  index a nil value (global 'files')"); it is an empty table there. The
  sample globals (`cpu`, `net`, ...) exist at load time too, as proxies of
  a sample with nothing collected: a file-scope read is refused as "not
  collected at this level", not as "attempt to index a nil value".
- **An `exec()` command and curl inherited the daemon's whole
  environment**: a `budyk serve` from an admin's shell, `sudo -E` or an
  env-rich container handed them every token in it (155 variables in a
  test run). A child gets PATH, HOME, LANG, LC_*, TZ, TMPDIR, the proxy
  variables and the CA bundle variables, nothing else. A child that was
  killed on a timeout was not reaped when a signal interrupted the wait
  (a zombie for the daemon's life).
- **`suggest-rules --ai`: the reply's file-scope statements ran as the
  check loaded it**: a `print()` landed on stdout ahead of the rules file,
  which then did not load, an `alert()` logged an alert, and an
  `escalate("L3")` was refused (the scratch engine knew no level names).
  The check silences both and knows the built-in levels.
- The login body's `password` was looked for anywhere in the JSON: with
  `{"user":"password","x":"y","password":"abc"}` the password checked was
  `y`. The key is taken where a key stands.
- **An alert channel that could not send was registered without a word.**
  The config loader took any channel with a `type`; what the type needs
  (ntfy `url` and `topic`, discord `url`, telegram `token` and `topic`,
  smtp `url`, `from` and `topic`, twilio all four) was checked at the first
  alert, so `type: Telegram`, `type: slack`, or an smtp channel with only a
  `url` was "registered 3 alert channel(s)" at start and nothing until the
  first alert went nowhere. Such a channel is left out when the config
  loads, named with what it lacks, and the type is read in any case.
- **`web.auth.enabled: true` with no `password_hash`, or one that is not
  Argon2id, started a dashboard nobody could log in to**, without a word.
  The daemon refuses to start and says what to run.
- **A `data_dir` whose parent is missing was "cannot lock budyk.lock: No
  such file or directory"**, which the shipped example (`/var/db/budyk`)
  does on a Linux host; the error names the missing parent now. A
  `listen` that cannot be bound (not an IPv4 address, a port in use) is
  still not the end, but the started line said `listen=...:0`: it says
  "no HTTP" and the failure line says what is lost.
- A SIGHUP in the daemon's first milliseconds (a deploy script's `service
  budyk start && kill -HUP`) ended it with nothing logged: the handlers
  are installed before the config is read.
- A flag without its value (`budyk serve --config`) was "unknown arg
  '--config'"; `suggest-rules --api-key` without `--ai` was taken in
  silence; `exec()` disabled said only `--enable-exec`, not
  `rules.exec.enabled`; a duration written as `0x10` or `1e1` read as 16
  and 10 seconds; the old flat key `rules.enable_exec` loaded in silence
  (it is still read, and named as the old name); `file_watch` in a level's
  `metrics` was "unknown metric" (the watcher runs at every level).
- **An alert channel's refusal counted as delivered, and was not logged.**
  curl exits 0 on an HTTP 4xx or 5xx, and the dispatcher took that as
  success: a Telegram `chat_id` that is wrong, a Discord webhook that
  was deleted, an ntfy topic the token may not write, a 429, a message
  over the channel's limit: every alert "delivered", none arriving,
  nothing in the log, for as long as it stayed so. The reply's status is
  checked now, and a refusal is logged with its status line and the
  reply's first line (`HTTP/1.1 400 Bad Request: {"ok":false,...
  "description":"Bad Request: chat not found"}`).
- A channel that failed was logged as `failed (rc=-3)`: for a name that
  does not resolve, a TLS failure, a timeout and curl not installed
  alike. curl's own words go to the log now (`curl: (6) Could not
  resolve host: ...`, `curl not found in PATH`).
- The SMTP body's line ends are CR LF whatever the message had. curl
  dot-stuffs a line that starts with `.` only after CR LF, so a bare-LF
  `\n.\n` in a message (a process name is anyone's bytes) went to the
  server as it was, and an MTA that takes `<LF>.<LF>` as the end of DATA
  cut the mail there and read what followed as SMTP commands.
- A line break in an alert's message or an `exec()` argument forged a
  line in budyk's own log; they are logged on one line.
- **budyk could stop itself.** `freeze(pid)` took a pid past 2^31 as the
  int it truncates to, and refused no pid: a rule over `proc.top` with
  budyk at the top (`freeze(proc.top[1].pid)`, the allowlist empty)
  sent SIGSTOP to the daemon, and nothing ever sent SIGCONT. A pid out
  of range, budyk's own and init are errors now, whatever the allowlist.
- **An alert on a host out of processes ended the daemon.** The alert
  and `exec()` worker threads, and the HTTP thread, were `std::thread`s:
  when a thread cannot be made (`RLIMIT_NPROC`, a cgroup's `pids.max`,
  the very condition a "too many processes" rule alerts on) its
  constructor throws, and with exceptions off that is an abort. They
  are made with `pthread_create()` now: a worker that cannot start
  drops the job and says so, an HTTP thread that cannot start is
  reported as any other start-up failure of the server.
- **A YAML rule's `severity: Critical` went out as a warning**, as did
  any severity not spelled in lower case, without a word; `action:
  escalate` sent an alert and escalated nothing. The severity is taken
  in any case, `escalate` is the spec's `{ alert, escalate }`, and a
  severity or action that is none of the known ones is an error that
  names the rule, as `watch()` has it.
- A YAML rules file that did not load said only "YAML parse error",
  whatever was wrong. It says which rule and what now (`rule 'hot_cpu':
  for_ticks '5s' is not a whole number of ticks`, `rule 2: no 'name'`,
  `YAML: did not find expected key at line 4`).
- `alert()` with a message that is not a string (a comparison's boolean,
  a table where the string was meant) sent an empty message; it is an
  error. `exec()` with a timeout of 0, a negative one or a fraction ran
  with the default 30 s; it is an error.
- **A WebSocket client could hold the collector tick for as long as it
  sent.** The hub read everything a client had sent before moving on,
  and a client that kept sending (a data frame declared a terabyte long,
  bytes from a few threads) kept it reading: no samples, no rules, no
  alerts, SIGTERM waiting, until the flood stopped. It reads at most
  4 KiB from each client per tick now; the rest waits in the socket,
  where TCP holds the sender back.
- **A dashboard could be dropped on its first frame, on every
  reconnect.** A frame a client's socket did not take whole was a
  partial write, and a partial write dropped the client. The first
  tick's frame after the hot buffer was emptied carries the whole
  detail block, 60 KB on a host with hundreds of interfaces or mounts,
  more than a fresh connection's buffer takes at once on a real link.
  What the socket does not take is kept and sent as the peer reads
  now; a client more than 1 MiB behind is dropped, as a slow one was.
- One connection could hold the HTTP thread for twice the I/O timeout,
  not "at most this long": a read that began just inside the request's
  deadline ran the socket's own timeout out on its own. The wait is
  bounded by the deadline now.
- The login throttle's windows were on the wall clock: a clock stepped
  back by an hour kept every blocked address blocked an hour longer
  (`Retry-After` said so), one stepped forward unblocked them all. They
  are on the monotonic clock.
- **`collection.l3.grace_period: 0` turned the escalation to L3 off.**
  The tick that found the anomaly held for `escalate_after` ended the
  escalation again on the spot (the anomaly's last tick was that one,
  and 0 is not less than 0), so with a grace of 0, a value the config
  accepts, the level never went above L2 however long the anomaly
  held. The escalation ends only once the anomaly is gone.
- A sample without a reading (its collector failed, or the baseline tick
  after it came back) read as 0 % CPU, load 0 and no swap: NORMAL, which
  broke an anomaly run before it escalated and started the hysteresis.
  The anomaly check reads what the sample has: a reading over a
  threshold says so, a missing one cannot say the anomaly is gone, so
  with one missing and the rest in bounds the state stays as it was.
- After a clock step back, the client grace and the L2 hysteresis were
  left on the old clock and replayed a day later, when the clock reached
  the old stamp again: 60 s of L3 with nobody connected, 5 minutes of
  L2 with no anomaly. They move back with the clock, as the requests do
  since 0.8.5. A custom level's `when` that held on the very sample the
  step was seen on was moved back too, and the level missed for a tick
  (an L1 sleep of 5 minutes): a request already on the new clock stays.
- A custom level with a `priority` below L1's 0, or at 0 with an
  interval no shorter than L1's, can never be entered and was accepted
  without a word; the config says so now (the level is kept).
- **`budyk tui` with stdin at its end flooded the daemon.** Run as
  `budyk tui < /dev/null`, from a script, or with the password piped in
  (`echo "$PW" | budyk tui`), the key read returned at once instead of
  after a second, and the TUI fetched as fast as the daemon answered:
  about 700 requests a second on its one HTTP thread, and `q` could
  never arrive. It asks once a second whatever stdin is.
- **FreeBSD: md(4) memory disks and CTL LUNs counted as disks.** Both
  register with devstat as direct-access devices, so a swap-backed
  `/tmp` (`tmpmfs`) read as hundreds of MB/s of disk writes while no
  disk moved, a vnode-backed image was counted on `md0` and again on
  the disk under it, and an iSCSI target's `cbb0` doubled its backing
  file's I/O. Neither is counted now, as Linux's `loop` and `ram` are
  not. Such hosts read lower disk totals.
- **FreeBSD: `proc.blocked` never counted an uninterruptible sleep.**
  Only `SLOCK` was blocked; a process stuck in `biowait`, `wdrain` or
  `nfsreq` (an NFS server that stopped answering) was sleeping, `S` in
  `proc.top`, and a `proc.blocked > N` rule never fired. The state is as
  ps(1) prints it: a sleep a signal cannot end is `D` and blocked, a
  process being created `R` (it was `I`, which in ps means idle).
- FreeBSD: a clock step (`ntpd -g` at boot, `date(1)`) moved every
  process's start time, which is on the wall clock, so the tracker
  matched none of them for a tick and `proc.top` by CPU was empty. The
  start is taken from the boot time read in the same tick.
- FreeBSD: an IPoIB interface (`ib0`) was left out of the network totals
  whenever an Ethernet interface existed; it is a device's.
- FreeBSD: only `dev.cpu.N.temperature` was read, so a server without
  coretemp or amdtemp loaded (neither is by default) had no temperature
  sensor; the ACPI thermal zones (`hw.acpi.thermal.tzN.temperature`)
  are read too.
- FreeBSD: a filesystem whose mount point the daemon cannot reach (a
  dataset or a jail's root under a 0700 directory, budyk not root) was
  left out of `fs` without a word; the mount list's own numbers stand in.
- **The TUI could lock its address out of the login.** When its session
  ended and the stored password was no longer accepted (the daemon
  restarted with a new hash), or the login was throttled, it posted the
  password again every second for ever: with the daemon's 5 failures a
  minute, its address, a reverse proxy's address meaning everyone, was
  refused the login for as long as it ran, and the screen said only
  "login required or expired". It tries once and says why.
- `uptime_seconds` in the JSON lost seconds past 11 days of uptime:
  every number was written with 6 significant digits (17280042 came out
  as 1.728e+07, 42 s short), and past 115 days the minute the dashboard
  and the TUI showed could be off by one. A whole number from a million
  up is written whole, a fraction with 15 digits.
- The dashboard drew whichever history reply arrived last: 7d clicked
  and then 1h showed the slower 7d window under the 1h button until the
  next refresh. Only the newest request's reply is drawn.

- **A session ended 24 hours after the login however much it was used**:
  the dashboard, or the TUI polling each second, got the login screen in
  the middle of the day. A session in use is kept going now (sliding
  expiration, as spec §3.2 has it): a request with the session cookie,
  once an eighth of the 24 hours has passed, moves its end to 24 hours
  from then. One left alone still ends after 24 hours: a dashboard in a
  background tab asks for nothing and is left alone; a visible one
  refreshes its history each minute and stays signed in.
- **`-DENABLE_LLM=OFF` did not leave the LLM client out** (spec §3.7.3):
  `suggest-rules --ai` was in every binary, the FreeBSD port's and the
  Docker image's included, which are built with it off. The option is
  real now: off, the LLM client is not compiled and `--ai` says so; on,
  the default and the release binaries, as before.
- A WebSocket client that did not read its handshake and catch-up frame
  held the HTTP thread: they were sent with a blocking send(), which on
  FreeBSD SO_SNDTIMEO bounds for each wait for room, not as a whole. They
  go out as a response does now, within the I/O timeout plus the frame's
  size at 256 KiB/s, or the client is dropped.
- `tests/smoke/escalate.sh` and `resources.sh` listened on the same port,
  `fsck.sh` and `crosscheck.sh` on another, `modes.sh` and `upgrade.sh`
  on a third: run at the same time, the second failed on "Address
  already in use". Each has a port of its own.

## [0.8.5] — 2026-10-31

budyk builds with GCC 15 again (Ubuntu 26.04, which the release runners
now are). Three fixes close holes in the rules: a NUL byte in `exec()`'s
command no longer passes the allowlist as another program, an allowlist
written as mappings no longer allows everything, and `watch()` called
from a rule is an error instead of a crash; a rule under the
instruction limit can no longer hold the tick for seconds with long
strings, patterns or table work. `suggest-rules` writes rules that load,
fire after 5 ticks in a row, and refuses an LLM reply that does not
load; Ctrl-C during `--ai` no longer leaves the API key in `$TMPDIR`.
A SIGTERM ends the sleep at once, whichever thread takes it, and
`sudo budyk fsck --repair` no longer leaves a lock file the service
cannot open. Some readings change: on Linux a host with zvols, rbd,
pmem, bcache or drbd reads lower disk totals (that I/O was counted
twice), and on FreeBSD a ZFS host reads more available memory (the ARC
above its minimum). Also fixed: ntfy line breaks and SMTP or Twilio
passwords with blanks, the saved sessions after a restart, a watched
file replaced by rename on Linux, `cpu.cores` with a CPU offline, and
the TUI's fetch each second. The record format does not change: the
rings of 0.8.4 are used as they are.

### Fixed

- **budyk did not build with GCC 15** (Ubuntu 26.04, which `ubuntu-latest`
  runners now are, release builds included). Two loops over a braced list
  of `std::pair` read to GCC 15's `-Wdangling-reference` as references
  into destroyed temporaries, and `-Werror` stopped the build; they run
  over plain arrays now. The Linux CI jobs are back on `ubuntu-latest`,
  so the compiler the release is built with is the one CI checks.
- **The rules `budyk suggest-rules` wrote did not load on almost any
  host.** Each disk and network rule had its threshold in words as a
  comment after the condition (`> 52428800  -- 50.0 MiB/s end,`), which
  took the function's `end` with it, so the whole file failed: "'end'
  expected". A disk read 1 MiB/s at its busiest is enough for such a
  rule. The rate in words is in the rule's comment now, and the file is
  loaded as `budyk serve` loads one before it is written.
- The suggested rules fired on a single tick, and again every other tick
  while the condition held: they wait 5 ticks in a row now (3 for
  memory), as the spec's examples do. The CPU threshold is 85 % at the
  least, as spec §3.7.1 has it for a p99 of 45 % (it was 60 %).
- `suggest-rules` says why a ring cannot be read ("open failed:
  Permission denied": the rings are the service user's, 0600), each
  ring on its own; it said only "run `budyk serve` first".
- **`suggest-rules --ai` wrote whatever the LLM replied, and exit 0.** A
  reply cut off at its length limit ended mid-rule and was written as it
  was. A reply that did not end normally, or that does not load as a
  rules file, is refused now and nothing is written; one that calls
  `exec()` is pointed out.
- **Ctrl-C during `suggest-rules --ai` left the API key on disk.** curl,
  in a process group of its own, did not get the terminal's signal and
  finished the request alone, and its temp files, the request headers
  with the key among them, stayed in `$TMPDIR`. curl is killed now and
  the files removed before the signal ends budyk.
- **A rule that called `watch()` crashed the daemon or ran on freed
  memory.** `watch()` from a rule's `when()` or action added a rule while
  the tick walked them: the list moved under the loop (a use-after-free,
  the first tick under ASan), and each tick added more. It is an error
  there now, logged for that rule; rules are registered while the rules
  file loads.
- **A NUL byte in `exec()`'s command passed the allowlist as another
  program.** `"/bin/sh\0/usr/bin/logger"`, with `/usr/bin/logger` allowed
  on BusyBox, resolved to the allowed file, was named `logger`, and ran
  `/bin/sh`. An argument with a NUL byte is refused.
- The programs `exec()` and the alert channels run started with SIGPIPE
  ignored, as the daemon has it: a script's `producer | head -1` got
  write errors instead of ending quietly. They start with the default
  signals and none blocked.
- `exec()` with an options table, at the memory limit, could skip the
  destructors of its arguments (a leak each call).
- **ntfy messages lost their line breaks** (`-d @file` drops CR and LF):
  `--data-binary`. **An SMTP or Twilio password with blanks was cut at the
  first one** (a netrc file splits on them; a Gmail app password as Google
  shows it, `abcd efgh ijkl mnop`): the user and password go to curl in
  its config file, quoted, as the URL does.
- **A rule under the instruction limit could still hold the tick for
  seconds or minutes.** One VM instruction copies a string of any length
  (`s .. "x"` with `s` of 2 MiB, `s:upper()`): such a loop took 25 s a
  tick, and a SIGTERM waited for it. A pattern match of fewer than 1024
  steps was never charged, a plain `find` only where its first
  character turned up, and `table.insert(t, 1, v)` and `table.sort` loop
  in C. Every 64 bytes the rules allocate count as an instruction now,
  every match is charged in full, and insert, remove, sort and concat
  are charged by the elements they move, compare or read.
- **An exec allowlist written as mappings allowed everything.**
  `rules.exec.allow: [ { path: /usr/local/bin/x } ]`, or a mapping for
  the list, was reported and left the allowlist empty, and an empty one
  lets `exec()` run any absolute path (as one path instead of a list did
  before 0.8.4). An allowlist left with nothing usable allows nothing
  now, and says so; `[]` still allows any. The same for
  `rules.freeze.allow`.
- A path or a password hash longer than its field holds (255 bytes) was
  cut to fit without a word: the daemon wrote its rings to the cut
  `data_dir`, and a cut hash let no one log in. It is reported, and the
  setting kept.
- A custom level's `when`, `hold` or `storage_mb`, a level's `metrics`
  and `collection.mode` left with no value (`~`) are as if not there:
  `hold: ~` dropped the level, `when: ~` was the Lua text `~`.
- `watch-files` with no path it can watch says so and exits 1 (it
  watched nothing until its timeout, for ever with `-1`, and exited 0);
  `hash-password` refuses an argument, and says when the hash cannot be
  written (`> /dev/full` exited 0).
- **The saved sessions could be lost or stale after a restart.** A login
  or a logout (the HTTP thread) and a WebSocket's session expiring (the
  main thread) saved `sessions.tsv` at once through the same temp file:
  one truncated the other's, a rename failed, or the older table was
  the one left, and after a restart signed-in users had to sign in
  again. One save at a time now, and a file that could not be written
  whole (a full disk) does not replace the one there.
- The TUI fetched the whole hot buffer every second to draw its newest
  sample (250 KB at the default 300; at the most, 100 000, a second of
  the HTTP thread each time). `/api/samples?last=N` returns the newest
  N; the TUI and the dashboard's session check ask for one.
- **Linux: a watched file replaced while anyone read it went unwatched.**
  A save by rename (`vipw`, `sed -i`, a package upgrade) gives the old
  file only an attribute change while a reader holds it open or it has
  another name, and its deletion when the last of those goes, or never:
  the watch stayed on the old file, and changes to the new one at the
  path were missed. The path is checked again on such a change: Deleted,
  Created, and the new file watched. A name of a file with another one,
  removed, is Deleted too.
- **`sudo budyk fsck --repair` could keep the service from starting.**
  On a data directory with no `budyk.lock` yet (an upgrade from 0.6, a
  restored backup) it made the lock file root's, 0600, and the service,
  running as budyk, could not lock it. The lock file is the data
  directory's owner's now, and one an earlier run left root's is given
  back.
- `budyk fsck` said "move it aside" for every ring whose header it could
  not read: for a ring it was not allowed to read (budyk's own, 0600),
  and for an empty file or a blank header, which `budyk serve` makes
  anew, counting in the records after a blank one, which moving the file
  would have thrown away. It says what each is now, and those two are
  not problems (exit 0).
- A file size limit (`ulimit -f`, `LimitFSIZE=`) under a ring's size
  killed budyk with SIGXFSZ, nothing in its log. The write fails with
  "File too large" and is reported, as any failed write is.
- A ring conversion on start that failed for room said "Input/output
  error"; it says "No space left on device". The converted ring is
  synced to disk before it replaces the old one, and the directory after
  (a power cut soon after could leave neither on some filesystems).
- **A SIGTERM could wait out the sleep, up to the L1 interval.** The
  signal goes to any of the daemon's threads; taken by the HTTP thread
  (about half the time after a `kill -HUP`), it left the collection loop
  asleep, and so did one that came during a rules reload. With the L1
  interval at 5 minutes, systemd's stop timeout ran out first and the
  daemon was killed, its open fold windows and rule state not saved. A
  signal wakes the sleep at once now, whichever thread takes it.
- A level kept by `escalate()` or a custom level's `hold` stayed on for
  as long as the clock stepped back (a day back: a day longer): its end
  was a time on the wall clock. It is moved back with the clock now,
  keeping what was left of it.
- **Linux: the disk totals counted some I/O twice.** A partition of a
  disk whose name ends in a digit is `<disk>p<N>`, and only nvme's and
  mmcblk's were known as partitions: a ZFS zvol's (`zd0p1`, every VM disk
  on a Proxmox host), `rbd0p1` and `pmem0p1` were disks of their own. And
  a zvol, bcache or drbd device is counted again on the disks under it,
  as the device mapper's and md's already were not. sysfs decides what
  a partition is where it is there. On such hosts the totals read lower.
- **FreeBSD: a ZFS host read low on available memory.** The ARC, which
  the kernel gives back under pressure, was not counted, and with a warm
  ARC available memory read under 10 % on a healthy machine (the shipped
  `memory_low` rule fired). The ARC above its minimum counts as
  available now: on a ZFS host it reads higher.
- More than 8192 processes: the newest ones get no CPU rate, so
  `proc.top` by CPU leaves them out. It is logged once, as the other
  caps are (it was not).
- Records older than codec v8 (budyk 0.5 and before) were read as
  holding every group up to file_watch: a v2 record's zeros for the
  processes and the daemon's own memory read as readings, in the rings
  converted from them too. Each version has its own groups now.
- A password with a character past U+FFFF (an emoji) never logged in
  when the browser or a script sent it escaped (`\ud83d\ude00`, as
  Python's `json.dumps` does): each half of the pair was decoded on its
  own. A pair is one character now, and a lone half U+FFFD.
- With a CPU offline (`chcpu -d`, SMT off), the dashboard's cores and
  the rules' `cpu.cores` were numbered by their place in the list, so
  every core after it had the wrong number. Each entry has its CPU's
  `id` now, and the dashboard shows it.

## [0.8.4] — 2026-10-27

Most of this release is in the config and the packages, and two of the
config fixes change what runs. A value written as Python and Ansible
write it, `web.auth.enabled: True`, left the dashboard without a
password; it turns the password on now. And `rules.exec.allow` given one
path instead of a list let `exec()` run any absolute path; it allows
that one now. A key budyk does not know, a value that does not read and
a YAML error are reported by name and line, and the rest loads. The
FreeBSD port builds and installs, and its rc.d script starts budyk (it
could not): the pidfile is `/var/run/budyk/budyk.pid`, `budyk_flags` are
budyk's options, and the log goes to syslog. The .deb restarts a running
service on upgrade; the .rpm does so from the next upgrade on, so after
this one restart it by hand. The Docker image delivers alerts and loads
its rules. On FreeBSD a jail's renamed epair no longer counts in the
network totals, which on a jail host read lower. Also fixed:
`warm_grace: 0`, which ran the tick in a loop; `suggest-rules` on a host
nobody watched; the TUI on a daemon that stopped answering and on UTF-8
process names; the dashboard after a reconnect and behind a reverse
proxy under a path. The record format does not change: the rings of
0.8.3 are used as they are.

### Fixed

- **`hot_buffer.warm_grace: 0` ran the tick in a loop while a client
  was connected.** The countdown to the reset was taken from the last
  tick with a client and capped every sleep, so with a grace of 0 the
  daemon took about 400 samples a second (half a core, the L3 ring
  overwritten in minutes, the hot buffer holding under a second), and a
  grace shorter than the level's interval added ticks. The countdown now
  starts at the first tick without a client.
- **`True`, `TRUE`, `Yes` or `ON` in the config was not a boolean.**
  Only lower case was read, and anything else was dropped without a
  word: `web.auth.enabled: True` (as Python and Ansible write it) left
  the dashboard without a password, and `persist_sessions: False` went
  on writing sessions to disk. YAML's booleans read in any case now;
  anything else is reported under its full name and the default kept.
- **One path where a list belongs emptied the exec allowlist.**
  `rules.exec.allow: /usr/local/bin/alerter` (a string, not a list) was
  dropped, and an empty allowlist lets `exec()` run any absolute path.
  One string is a list of one now; an item that is not a string, or a
  mapping, is reported. The same goes for `rules.freeze.allow`,
  `security.file_watch.paths` and `web.allowed_hosts`.
- **A typo in a key was ignored without a word.** `web.auth.enable:
  true` left the password off, and `colection:` its whole section
  unread. A key budyk does not read, one given twice (the first is
  read), a section that is not a mapping and a list where a value
  belongs are reported now under their full names; the rest loads.
- **A config that did not parse said only "YAML parse error".** The
  error now has libyaml's reason, line and column ("found unexpected end
  of stream at line 3, column 1 (while scanning a quoted scalar from
  line 2)"). An empty file, or one of comments only, is the defaults; it
  was refused.
- An alert channel with no type, or one that is not a mapping, is
  reported as it is left out.
- A setting left with no value (`interval:`, `~`) keeps its default,
  except `rules.path`: left so, it runs without rules, as `""` does, and
  the daemon says when it runs without rules.
- **FreeBSD: the rc.d script could not start budyk.** With `budyk_user`
  set, as it is by default, rc.subr runs the command as that user, so
  `daemon(8)` ran as budyk: it could write neither `/var/run/budyk.pid`
  nor switch users with `-u`, and `service budyk start` said only
  "failed to start budyk". The pidfile is in `/var/run/budyk/` now, made
  by the script for budyk, and daemon(8) takes no `-u`. `budyk_flags`,
  which the README gave for budyk's options, went to daemon(8), which
  refused them: it is taken as budyk's now, as is the new `budyk_args`.
  budyk's log went to `/dev/null`; it goes to syslog, tag `budyk`.
  `budyk_datadir` did nothing and is gone: the data_dir is the config's.
- **The FreeBSD port could not be built or packaged.** `USE_RC_SUBR`
  wanted `files/budyk.in`, the plist's `@sample` named no `.sample`, the
  man page went under `${PREFIX}/man`, which the ports tree no longer
  takes, and `/var/db/budyk` was not staged. The port builds now, passes
  `stage-qa` and `check-plist`, and installs `config.yaml` and
  `rules.lua` (the FreeBSD defaults, where the config's `rules.path`
  looks: none was installed) from samples, so changes survive an
  upgrade, with a `pkg-message`. CI builds it with the ports framework
  on 14.4 and 15.1, installs the package and starts the service: budyk
  must run as budyk, answer, log to syslog, have its rules, take
  `budyk_flags`, stop, and the package remove cleanly
  (`addons/freebsd/test-port.sh`).
- A rules file that is not there is said so, at the start and on
  SIGHUP: "rules file '...': No such file or directory; running without
  rules". The daemon ran without rules without a word.
- `cmake --install` puts the man page in `share/man/man8` (it was
  `man/man8`).
- **FreeBSD: a jail's renamed epair counted in the network totals.**
  Whether an interface is a device's was told from its name, and jib(8)
  and Bastille rename a jail's `epair0a` to `e0a_<jail>`, iocage to
  `vnet0.<jid>`: those counted, and each jail's traffic was in the totals
  twice. The kernel's driver name (`ifconfig -D`), which a rename
  leaves, decides now, and netgraph's `ngeth` is not a device's either.
  `tests/smoke/net_totals.sh` runs on FreeBSD too: a ping flood over an
  epair named as jib names it, into a VNET jail.
- The "300 disks: disk.devices lists the first 256" line was logged
  again each time the level rose (L1 reads no lists, L2 and L3 do: each
  client, each escalation). A level that does not read a list leaves
  what was found for it.
- **The Docker image delivered no alert and loaded no rules.** It had
  no `curl(1)`, which every alert channel runs, so each alert failed
  (exit 127); and the example config's `rules.path` named a file the
  image did not have. Both are in the image now, and CI checks them.
- **Under the systemd unit a separate `/home` was never measured.**
  `ProtectHome=yes` mounts an empty directory over it; `read-only` now
  (the unit sees the rest of the system read-only too).
- **`budyk fsck` and `budyk suggest-rules` gave up on a package's
  install** without `--config`: they looked for
  `/usr/local/etc/budyk/config.yaml`, and the packages put it in
  `/etc/budyk/`. On Linux that one is read when the other is not there.
  The packaged man page names the packages' paths.
- **Upgrading the .deb or the .rpm left the old binary running** until
  someone restarted the service. A running service is restarted now (for
  the .rpm, on upgrades from this version on: the old package's scripts
  run them).
- The man page has every command's options, and `watch-files`.
- "cannot watch '/etc/sudoers' (errno=13)" says "Permission denied" now,
  and `config.example.yaml` says what the service's user budyk can watch
  and signal.
- The release's FreeBSD amd64 binaries run (`budyk version`) before
  they are published; `file(1)` was all that checked them.
- **`budyk suggest-rules` found no history on a box nobody watched.**
  It read the L3 ring only, which in adaptive mode fills only while a
  dashboard is open: "Generated from 0 samples". It reads the L2 and L1
  rings now, as the spec has it, each stretch once (an L1 record folded
  from what the L2 ring still has is left out).
- `suggest-rules` said "wrote 101 bytes" and exited 0 when the output
  could not be written (a full disk); it says why and exits 1. A
  `--window` past a year is refused however it is written: a number too
  large wrapped round to some hours.
- **The TUI hung on a daemon that stopped answering** (stopped, a host
  cut off), and `q` did nothing: a request that makes no progress for
  8 s is given up now (a slow reply that keeps coming is read), and the
  screen says the connection failed. A login that times out says so,
  not "wrong password?". Its socket is close-on-exec.
- **Process names in UTF-8 came out garbled in the TUI** (`~Aе~@ве~@`)
  and shifted the columns: it uses the wide ncurses and the locale now,
  and fits a name to its columns by characters, a control character
  shown as `?`. With no sample yet it says so: it drew zeros, memory at
  100 %.
- Ctrl-C at `hash-password`'s or the TUI's password prompt left the
  terminal without echo (dash, sh); it is put back.
- **The dashboard missed the alerts raised while its WebSocket was
  down** (a network cut, a laptop asleep): it fetched `/api/alerts`
  once, when it opened. It fetches them again on every reconnect, and
  lists each alert once (a new sign-in listed them all twice); an alert
  from another day shows its date.
- **The dashboard did not work behind a reverse proxy under a path**
  (`/budyk/` to budyk's `/`): its URLs were absolute, so `/api/...` went
  to the proxy's own `/api`. They are relative now.
- The dashboard's history fetched 5000 full samples (8 MB) every minute,
  in a tab nobody looked at too, and again for each click on a metric;
  on a slow link the server cut the transfer off and the chart showed
  "error". It asks for 1000 points, skips a hidden tab, and draws
  another metric from the window it has. The window is the server's last
  hours, not the browser's clock's.
- Enter and a click on "Sign in" during the slow password check
  started the dashboard twice, with two WebSockets for good; the
  password stayed in its field for the session. There is a "sign out"
  button with a password on (`/api/health` says `auth`), and the load bar
  no longer flashes red against one core when a sample has no CPU group.

## [0.8.3] — 2026-10-26

Two fixes matter to anyone who runs budyk without a password. The
default configuration (listen on 127.0.0.1, no password: also what the
Docker image runs) could be read by any website open in the browser,
through DNS rebinding; it now answers only to its own names. And the
Docker files work again: they did not start at all. The network totals
now count only the devices' interfaces, so on a container or VM host
they read the traffic once rather than up to three times; there the
numbers, and rules on them, read lower. Also fixed: FreeBSD's swap past
the 15th device, and the lists and totals on a host with many disks or
interfaces. The record format does not change: the rings of 0.8.2 are
used as they are. A reverse proxy that passes its public name in `Host`
to a budyk without a password needs that name in `web.allowed_hosts`.

### Changed

- **The release procedure** (`CLAUDE.md`, the comment in `release.yml`):
  the usual way is a release published by hand on GitHub with a new tag
  on `main`, which the workflow completes with the files and the notes,
  as it did for 0.8.1 and 0.8.2. The note in 0.8.2 that the workflow
  cannot complete such a release was wrong; what to do when GitHub
  refuses the update (v0.6.5) is described.
- **The network totals count the devices only.** A container's packet
  goes through its veth, the bridge and the uplink, and a jail's through
  its epair, the bridge and em0: each counted it, so on a container or
  VM host `net.rx_bytes_per_sec` / `tx_bytes_per_sec` read up to three
  times the traffic. Now only a device's interface counts (a NIC, Wi-Fi,
  a VM's virtio; on Linux one with `/sys/class/net/<if>/device` and not
  enslaved to another device, as Azure's SR-IOV VF is to eth0, whose
  counters have its traffic; on FreeBSD Ethernet or 802.11 and not made
  by a cloner, wlan aside); a veth, bridge, bond, VLAN, tun/tap, epair
  or WireGuard interface does not. With no device at all, as inside a
  container, every interface counts, as before. `net.interfaces` still
  lists them all. On such hosts the totals, and rules on them, now read
  lower.

### Fixed

- **Any website could read an unprotected budyk on 127.0.0.1** by DNS
  rebinding: a page points a name of its own at 127.0.0.1 once it has
  loaded, and the browser then takes budyk for that site, so the page
  reads `/api/samples`, the alerts and the WebSocket as its own origin
  (the `Origin` check of 0.8.2 passes too). The default configuration
  (the one the Docker image runs) and an SSH tunnel to the dashboard
  were open to it. Without a password, on a loopback `listen`, a request's
  `Host` must now be an IP address, `localhost` (or `*.localhost`), the
  host's name or one in the new `web.allowed_hosts`; anything else gets
  403. A reverse proxy that passes its public name in `Host` to an
  unprotected budyk needs that name in `web.allowed_hosts`.
- **FreeBSD: swap past the 15th device was not counted.** The swap
  total and use summed the per-device entries of `kvm_getswapinfo()`,
  which fills at most one fewer than its array holds (16): a host with
  more swap devices showed only the first 15. The total of all devices,
  which libkvm adds after them, is used now.
- **A storage server's disks past the 64th were in no list.**
  `disk.devices`, `net.interfaces` and `fs.mounts` (the dashboard and
  the rules) held 64 entries each: on a host with 90 drives, or a
  container host with hundreds of interfaces, the rest were left out
  without a word. They hold 256 now.
- **The disk and network totals followed 256 devices.** Since each
  device's own delta is summed (0.8.2), a device past the 256th moved
  nothing: on a host with 300 container interfaces the network total
  missed 44 of them. They follow 1024 now, each found where the last
  one was rather than searched from the start (half a million string
  comparisons a tick at a thousand devices).
- Past either limit the log says so once, with the count:
  "budyk: 300 disks: disk.devices lists the first 256".
- **The Docker files did not work.** `docker-compose.yml` failed its
  own schema check (`dockerfile:` outside `build:`), so `docker compose
  up` started nothing; the image's build stopped on CMake not finding
  Alpine's `liblua` (in `/usr/lib/lua5.4`), or, in a tree with a local
  `build/`, on that tree's `CMakeCache.txt`; the image lacked
  `libstdc++`, so `budyk` did not start; and the compose file mounted
  `config.yaml` while the image read its example config. All four are
  fixed (`.dockerignore` keeps local build trees out), and CI now builds
  the image and runs it with `docker compose` on a config of its own.

## [0.8.2] — 2026-10-25

Fixes from a review of every module. Three of them matter most to a
packaged install. Under the systemd unit every filesystem but the data
directory's was skipped, so a full `/` never raised an alert. A ring
created on a full disk crashed the daemon (SIGBUS) and left a file that
stopped every later start. And any web page open in the browser could
read the WebSocket stream: the host name, the processes, the mounts and
the alerts. Also fixed: a rule can no longer abort the daemon or run
past its instruction limit; a client can no longer stop or hold the
HTTP thread; a WebSocket now ends with its session; and the config reads
`5m` as five minutes, not five seconds. The record format does not
change: the rings of 0.8.1 are used as they are. Behind a reverse proxy
that rewrites `Host`, the proxy must now pass `X-Forwarded-Host` (or
the original `Host`) on. Otherwise the dashboard's WebSocket is refused
with 403.

### Changed

- **A release can be published from Actions** (`release.yml`): Run
  workflow on `main` with `tag` = `vX.Y.Z` checks that `CMakeLists.txt`
  and `CHANGELOG.md` are at that version and the tag is new, builds
  everything, and publishes the release, creating the tag on the commit
  it built. No tag needs to be pushed by hand, and no release made by
  hand first (which the workflow cannot complete). A tag push still
  works, and is now checked against `CMakeLists.txt` too.

### Fixed

- **A rule could abort the daemon.** Each tick's bind of the sample ran
  outside any protected call, so a Lua error there was a panic: a rules
  file with a "strict globals" guard on `_G` (a `__newindex` that
  raises) aborted on the first tick, and so did a rule that kept the
  state at `rules.limits.memory_mb` (a history table it never trims)
  once the bind needed memory. The bind is now protected and sets the
  globals raw; when it fails the tick goes without rules, logged once.
- **`pairs()` over a sample table handed out the table behind the
  read-only proxy**: a rule could change what the next rule read, or
  give it a metatable the next bind would run. It now hands out the
  proxy.
- **`watch()` read `message` and `when` twice**: an `opts` with an
  `__index` that answered a table the second time crashed the load.
  Each field is read once. `exec()` builds its result table only after
  its C++ objects are gone, and formats a number argument itself.
- **The rule state file on a full disk**: a write that failed was
  renamed over the good file, and every cooldown reset on the next
  start. Write errors are checked (and the file synced) before the
  rename, and a failed save is logged with its reason.
- **YAML rules**: a control character before a digit in a name or
  message became another character (`\1` then `23` read as `\123`).
- **The instruction limit could be dodged, and the tick then waited
  forever.** There were three ways:
  - a `pcall()` around a loop caught the limit's error and the loop
    went on;
  - an `xpcall()` message handler and a `__gc` finalizer run with Lua's
    hooks off;
  - several library calls run in C, where the count hook sees one
    instruction for the whole call: a backtracking pattern
    (`string.find(s, "a*a*a*b")` on a long string), a plain `find` with
    a long needle, `string.rep("", n)`, `table.move` over a huge range,
    and the table functions over a `__len` or a C `__index`.

  Now:
  - past the limit every instruction raises;
  - `xpcall` calls its handler after the call;
  - `setmetatable` refuses `__gc`;
  - `find`, `match`, `gmatch` and `gsub` are Lua 5.4.7's own,
    vendored, and charge their steps to the limit;
  - `rep("")` returns at once and `table.move` is charged;
  - `table.concat`, `insert`, `remove` and `sort` refuse a table with
    `__len`, `__index` or `__newindex`.
- **The `exec()` allowlist on a multi-call binary.** It compared the
  command's realpath, and on BusyBox (the Alpine image) `/bin/sh`,
  `/usr/bin/logger` and every other applet are the same file: allowing
  one allowed them all, each run as itself. The name as written must
  now match the allowed entry's too. A link to an allowed binary under
  another name is no longer allowed.
- **The file watcher went blind after the first save by rename.**
  inotify and kqueue watch an inode, not a path. vim, visudo, `sed -i`
  and package managers write a new file and rename it over the old one,
  and after the first such save every later change to the path was
  missed, while the path still counted as watched. A path whose file is
  deleted or replaced is now watched again as soon as it exists (Deleted
  then Created, usually in the same poll). Two paths to one inode (hard
  links) both get the events, instead of the second taking the watch
  over. If inotify's queue overflows, every path is reported changed and
  each watch is checked again, with one line logged. `watched_count`
  counts the paths watched right now.
- **A line break in a rule or alert name went into a header** (ntfy's
  `Title:`, the mail's `Subject:`), adding headers of its own: a `Bcc:`,
  any ntfy header. A name can carry anyone's bytes, such as a process
  name or a mount point. Control characters in header values are now
  spaces.
- **One failed accept() stopped HTTP for good.** The HTTP thread ended
  on any accept error but EINTR: enough WebSocket clients to reach the
  descriptor limit (EMFILE, about 4 090 under the packaged unit, no
  login needed with auth off), or on FreeBSD a client that reset before
  the accept (ECONNABORTED). The loop now retries, logged once, and
  WebSocket clients are capped at 64 (503 past that).
- **A WebSocket outlived its session.** The upgrade checked the session
  once: after a logout, or once the session expired, the stream went on.
  The hub now closes (1008) a client whose session ended, on the next
  tick, and the dashboard goes back to the login form.
- **Any website could read the stream.** A WebSocket upgrade with an
  `Origin` that is not the `Host` it was sent to (or a proxy's
  `X-Forwarded-Host`) is refused with 403. A page on another site, open
  in the browser, used to get the host name, the processes, the mounts
  and the alerts, and held the daemon at L3. A reverse proxy that
  rewrites `Host` must pass `X-Forwarded-Host` on (see the README).
- **A slow reader held the HTTP thread.** The send timeout restarts with
  each send, so a client reading a little within each one kept the
  thread as long as it liked. A response now gets the I/O timeout plus
  its size at 256 KiB/s.
- **Under the packaged systemd unit, filesystems never reported full.**
  The read-only test used the mount's options in budyk's own mount
  namespace, and `ProtectSystem=strict` makes every mount read-only there
  except the data directory: `/`, `/srv`, `/var/lib/...` were skipped.
  It now reads `/proc/self/mountinfo` and goes by the filesystem's own
  options.
- **A process could hide from the counts and the top list** by putting a
  newline in its name (one `prctl()`): `/proc/PID/stat` was read up to
  the first newline, which then had no `)`. The whole file is read now.
- **The total disk and network rates jumped when a device came or went.**
  The rates were the delta of the summed counters. An interface
  arriving with its counters (a jail's vnet back on the host, a moved
  netns) showed as gigabytes per second for one tick, and one leaving (a
  container's veth) showed 0 while the others moved. Each device's own
  delta is now summed, and a new one starts from a baseline.
- **UDP over IPv6 read 0 on Linux.** IPv6's counters are kept apart, in
  `/proc/net/snmp6`, and are now added.
- **A collector that failed passed zeros off as readings**: for example
  `proc.total = 0` when `kern.proc.proc` failed during a fork storm. Its
  groups are now left out of the sample (logged when it starts failing),
  and a group read again starts from a baseline.
- **On-demand mode: the first sample after an idle gap** had CPU, disk
  and network rates averaged over the whole gap (70 % CPU on an idle
  box, from the minutes before). A tick that reads nothing now makes the
  next read a baseline.
- **A full disk crashed the daemon and blocked every later start.** A new
  ring's header was written through the mapping of the sparse file, which
  is SIGBUS once the page cannot be allocated. That left a full-size ring
  with a blank header, and every start after it failed with "bad magic".
  The header now goes in with `pwrite` (an error, and an empty file left,
  if it fails), and a ring with a blank header is made anew.
- **On a full disk the history stopped without a word.** A store that
  fails is now logged when it starts and when it stops, with the ring
  and the reason: "tier1.ring: writing a record failed: No space left on
  device".
- **After the clock stepped back further than a ring spans,** each start
  counted the records from before the step as written past the index:
  they were stamped later than the newest. The writes after them then
  overwrote the real records. Records stamped after now are no longer
  counted.
- **A query during a store could return a record out of order.** A
  query walks a full ring from the newest record to the oldest. A store
  during the walk overwrote the oldest slot before the walk read it, and
  that new record came first in the oldest-first result. The walk now
  stops where the writer has been.
- **A SIGHUP with a broken rules file dropped the working rules.** The
  engine was shut down before the new file was loaded, so a typo at rule
  200 of 300 left 199 rules running. The file is now loaded into a
  scratch engine first, and one that does not load keeps the rules as
  they were (logged).
- **A SIGHUP ended the sleep**, and the tick right after the previous one
  stored rates over a few milliseconds. The reload is now applied inside
  the sleep, which goes on.
- **Config numbers were read up to the first non-digit.** `interval: 5m`
  was 5 seconds, `1.5h` was 1, `4294967596` was 300 and `nan` made a
  threshold that never fires. Numbers are now read whole. Durations
  take a unit or none (300, 300s, 5m, 1h, 1d; 500ms for a level's
  interval), as the spec writes them. A value that does not read is
  reported under its full name, and the default is kept.

## [0.8.1] — 2026-10-22

Two fixes in the readings, found by two new tests that hold budyk to
the spec. On FreeBSD the process count was the thread count and the
thread count its square (105 and 1561 where `ps` shows 42 and 106). On
a busy host the total disk and network rates were wrong once an
interval moved more than 18.4 GB, which at the 5-minute heartbeat is
61 MB/s. CI now compares every reading with the system's own tools
(`free`, `swapinfo`, `ps`, `df`, `ss` / `netstat`, ...) on Linux and
FreeBSD amd64 and arm64, and checks the spec's resource figures: on a
CI runner the release build uses 3.5 to 4.5 MB of memory and 0.1 % of a
CPU with a dashboard open. The record format does not change: the rings
of 0.8.0 are used as they are.

### Fixed

- **FreeBSD process counts.** `proc.total` counted threads and
  `proc.threads` grew as the square of each process's thread count: the
  collector walked `kern.proc.all`, which has an entry per thread, and
  summed every entry's `ki_numthreads`. On a FreeBSD 14.4 VM that was
  105 processes and 1561 threads where `ps` shows 42 and 106, and a
  multi-threaded process reached the top-process tracker once per
  thread. It now walks `kern.proc.proc`, one entry per process, as `ps`
  without `-H` does. Found by the new cross-check below.
- **Disk and network totals on a busy host.** The total read, write,
  receive and transmit rates were computed as delta x 1e9 / ns in 64
  bits, which overflows once an interval moves more than 18.4 GB: at the
  5-minute L1 heartbeat that is 61 MB/s, so a busy server showed a wrong,
  much smaller rate. They are now computed in double, as the
  per-device rates already were (`budyk_rate_u64()`), on Linux and
  FreeBSD.

### Added

- **The readings are checked against the system's own tools**
  (`tests/smoke/crosscheck.sh`, spec M2 / M3), in CI on Linux (ASan,
  coverage), FreeBSD 14.4 and 15.1 and the emulated FreeBSD arm64: CPUs
  and per-core entries; memory and swap (`free -b`; `vm.stats.vm` and
  `swapinfo -k`); load and uptime; processes and threads (`ps -A`); TCP
  established (`ss`; `netstat -an`); each filesystem's size and use
  (`df -P -k`); the interfaces (`/sys/class/net`; `ifconfig -l`) and
  whole disks (`/sys/block`; `kern.disks`); a busy loop near 100 % of
  one CPU in the top processes and in the CPU total; a 64 MB fsync'ed
  write seen in the disk write rates.
- **The resource figures of spec §5 are tested**
  (`tests/smoke/resources.sh`, in CI on the Linux static build and on
  FreeBSD 14.4 and 15.1): idle for 60 s, RSS at most 10 MB, CPU at most
  0.5 % of one CPU, under 1 KB a minute to disk; with one client at L3
  for 30 s, RSS at most 25 MB and CPU at most 1 %; the first L3 sample
  within 2 s of the connect; the catch-up of a full hot buffer (300
  records) within 100 ms; the stripped static amd64 binary at most 5 MB.
  The release build on a CI runner: 3.5 MB idle, 0.13 % at L3, L3 after
  4 ms, the catch-up in 11 ms, 3.4 MB on disk.

## [0.8.0] — 2026-10-19

Rules work as spec §3.6 describes: `cooldown` defaults to `for_ticks`,
a `when()` that returns `nil` skips the tick without losing the streak,
`action` can be a list, and alerts reach the dashboard (a WebSocket
frame, an Alerts panel and `/api/alerts`). New readings: the top
processes by CPU and by memory (live), ICMP counters, and the host's
name. A release now carries Linux `.deb` and `.rpm` packages and
FreeBSD aarch64 binaries, and the FreeBSD builds move to 14.4 and 15.1.
budyk cross-compiles for FreeBSD on Linux, and `--target docs` builds an
API reference with Doxygen. Fixed: budyk now runs on arm64 (an
unaligned atomic in the ring header raised SIGBUS), a descriptor could
leak into an alert or `exec()` child, and a process name that is not
UTF-8 broke the dashboard. **Upgrade notes:** a record grows to 542
bytes (codec v9), and the rings of an older budyk are converted when the
daemon first starts; a 0.7 daemon does not open the converted rings, so
to go back, move them aside. A rule that relied on the old `cooldown`
default of 0 now fires once and then waits as long as it took to fire;
set `cooldown = 0` for the old behaviour. The FreeBSD tarballs are named
`freebsd14.4-amd64`, `freebsd15.1-amd64` and `freebsd14.4-aarch64`.

### Added

- **API reference** (spec §5 item 12): `cmake --build build --target docs`
  runs Doxygen over the headers in `src/` (HTML in `build/docs/html`). The
  header comments that describe a declaration are now Doxygen comments
  (`///`, `///<`, `/// @file`). Any warning fails the target. CI builds it
  and keeps the HTML as the `api-reference` artifact.
- **Cross-compiling for FreeBSD** (spec §5 item 8): on a Linux host with
  clang and lld, `cmake --toolchain cmake/toolchains/freebsd-amd64.cmake`
  (or `freebsd-aarch64.cmake`) with `-DFREEBSD_SYSROOT=DIR` builds the
  FreeBSD binary, static or shared, tests included.
  `cmake/toolchains/freebsd-sysroot.sh VERSION ARCH DIR` makes the
  sysroot from the release's `base.txz` and the `lua54`, `libyaml` and
  `libargon2` packages, and checks every download: `base.txz` against the
  release's `MANIFEST`, the package catalogue's signature against the pkg
  key in `base.txz`, each package against the catalogue. CI builds both
  for 14.4, runs clang-tidy on the FreeBSD side of the code (until now
  left out) and runs the smoke scripts with the cross-compiled amd64
  binary on FreeBSD 15.1.
- **FreeBSD aarch64 release binaries**: `budyk-<version>-freebsd14.4-aarch64`
  (and `-debug`), cross-compiled, and run through the smoke scripts in an
  emulated arm64 FreeBSD 14.4 before the release is published.
- **Linux packages** (spec M9): a `.deb` and an `.rpm` of the static
  binary in every release, built by `addons/linux/mkpkg.sh`. They install
  `/usr/bin/budyk`, `/etc/budyk/config.yaml` and `rules.lua` (conffiles,
  Linux paths: data in `/var/lib/budyk`), the systemd unit, the man page
  and the example rules; create the system user `budyk`; leave the
  service to `systemctl enable --now budyk`. CI installs both (the .rpm
  in a Fedora container), runs the daemon as `budyk`, under systemd for
  the .deb, and removes and purges them (`addons/linux/test-packages.sh`);
  the release job does the same before publishing.
- **ICMP** (spec §2.1, "TCP/UDP/ICMP counters"): messages in and out,
  errors in and destination unreachable received, per second, over
  IPv4 (Linux: the `Icmp:` pair of `/proc/net/snmp`; FreeBSD:
  `net.inet.icmp.stats`). A new group `icmp`, read with TCP and UDP, in
  the rings, the API, the rules, the dashboard and the TUI; folded
  records average it.
- **The host's name** (spec §2.1): `/api/health` gives `"hostname"`, and
  the dashboard and the TUI show it in their title.
- **The top processes, live** (spec §2.1): the
  10 that use the most CPU and the 10 largest by memory, each once,
  busiest first, with pid, name, state, threads, CPU % (of one CPU over
  the last interval) and RSS. Linux reads utime + stime from
  `/proc/<pid>/stat`, FreeBSD `ki_runtime` from `kern.proc.all`; a pid
  reused by another process (another start time) starts from 0; kernel
  threads (and FreeBSD's system processes) are left out, as `top` does.
  The dashboard has a Processes table, the TUI lists as many as fit,
  rules get `proc.top`, and the detail JSON `"processes"`. A new list for
  the metric sets, `proc.top`, is in `full`. Not stored, like the rest of
  the detail.
- **Alerts reach the dashboard** (spec §3.6.4: "alert: log + WS
  event"). Every alert, from a rule's `alert` action or from `alert()`
  in Lua, is written to the daemon log ("budyk alert: critical
  disk_full: /var at 97%"), pushed to open dashboards as a WebSocket
  frame `{"count":N,"alerts":[...]}`, and kept for the new
  `GET /api/alerts` (the last 100, in RAM). The dashboard lists the
  latest 20 under the live panel; the rule names and messages go in as
  text. An alert used to reach only the configured channels, and with
  none configured it left no trace.
- **Action lists** (spec §3.6.2): `action = { alert, escalate }` runs
  each in order; one that fails is logged and the next still runs.
  `escalate` (or `"escalate"`) as an action keeps L3 on for 60 s.
- **`exec()` as an action.** Written in the rules file itself, outside
  `when` and the actions, `exec("/path")` runs nothing: it checks the
  command (enabled, absolute, no `..`, the allowlist) and returns it as
  an action, so `action = { alert, exec("/usr/local/bin/drop-caches.sh") }`
  works as the spec writes it. A bad command fails the load. It is
  checked again when it runs.
- **`tests/unit/test_rule_files`** loads `rules/examples.lua` and
  `rules/freebsd-defaults.lua` and runs them, so the shipped examples
  keep working.

### Changed

- **FreeBSD 14.4 and 15.1** replace 14.2 and 15.0 (both past their end of
  life) in CI and in the release: the tarballs are
  `freebsd14.4-amd64` and `freebsd15.1-amd64`, built on the oldest
  supported release of each branch, so they run on every later one. With
  the aarch64 tarballs and the Linux packages a release has 20 files.
- **Records grow to 542 bytes (codec v9)** for ICMP. A ring of 0.7
  (502-byte records) or 0.6 (270) is converted when the daemon starts,
  as on the 0.7 upgrade; `tests/smoke/upgrade.sh` now runs against the
  0.7.0 release too. A 0.7 daemon does not open the converted rings.

- **`cooldown` defaults to `for_ticks`** (spec §3.6.4): a rule that keeps
  holding fires once, stays quiet as long as it took to fire, then may
  fire again. It used to default to 0 and fire on every tick. Set
  `cooldown = 0` (or `cooldown: 0` in YAML) for the old behaviour.
- **`when()` returning `nil` skips the tick** (spec §3.6.5): the streak
  toward `for_ticks` is kept, as for a group the level does not collect.
  `return d and d.busy_percent > 90` therefore waits out a device that
  is briefly gone. A `when` that returns nothing at all still counts as
  false and resets the streak, as `false` does.
- **`for_ticks` and `cooldown` must be whole numbers** (from 1 and from 0,
  up to 1 000 000); anything else fails the load with the rule's name.
  `for_ticks = 2.5` used to read as 0, that is 1, and `cooldown = "x"`
  as 0. `for_ticks = 0` still means 1.

### Fixed

- **budyk runs on arm64.** The ring file's write index sits at byte 28 of
  its header, not 8-byte aligned, and was read and advanced there with
  atomic instructions: x86 allows that, arm64 raises SIGBUS, so the
  daemon died on its first ring and the ring unit tests failed. The
  index is now an atomic in memory, copied into the header after each
  write; the file format does not change. GCC builds add
  `-Wcast-align=strict`, which turns such a cast into a build error on
  x86 too, and CI runs the unit tests and the smoke scripts on FreeBSD
  arm64.
- **No descriptor leaks into a forked child.** The Linux collectors, the
  config, rules, freeze and session files and the private temp files
  for curl were opened without close-on-exec. They are open for a moment
  only, but the alert and `exec()` workers fork from other threads, and
  a child forked in that moment kept the descriptor through `exec`
  (curl, or a rule's command, holding `/proc/<pid>/stat` or a temp
  file). They are now `fopen(..., "re")` / `mkostemp(..., O_CLOEXEC)`.
  The descriptor check in `tests/smoke/serve.sh` looked once, so it
  saw a collector's file only by luck; it now reads the descriptors
  over and over for 3 s.
- **A name that is not UTF-8 no longer breaks the dashboard.** JSON
  strings carried a process name, a mount point or a rule's message as
  bytes; one that is not UTF-8 made the WebSocket frame invalid, and a
  browser must drop the connection on such a frame. Each byte that
  starts no well-formed UTF-8 sequence is now `\ufffd`. Anyone on the
  host can name a process.

## [0.7.0] — 2026-10-17

Adaptive collection as the spec describes it. Each level reads its own
set of metrics (`collection.<level>.metrics`), `collection.mode` adds
`always` and `on-demand`, and a sustained anomaly now escalates from L2
to L3. While L3 or a custom level runs, the L2 and L1 rings keep
filling with folded summaries, so the long history has no holes. The
metric set grows to CPU time by kind, processes by state, TCP and UDP,
filesystem usage and clock sync, plus live per-core, per-disk,
per-interface and per-filesystem detail on the dashboard and in rules.
Rules skip a tick when their level does not collect what they read,
instead of seeing zeros. New: `budyk fsck`; a crash no longer loses the
last stored record; one daemon per data directory. Opening the
dashboard no longer records a false CPU spike. **Upgrade note:** the
new fields make a record 502 bytes (codec v8), and the rings of an
older budyk are converted when the daemon first starts. A 0.6 daemon
does not open the converted rings, so to go back, move them aside. The
defaults collect every metric at every level, so an unchanged config
behaves as before.

### Added

- **Per-level metric sets** (spec §3.4.4). `collection.<level>.metrics`
  (and `metrics:` on a custom level) says what a level reads: `minimal`
  (cpu, mem, swap, load, uptime: spec §3.4.1's heartbeat), `standard`
  (every group), `full` (also `cpu.cores`, `disk.devices`,
  `net.interfaces`, `fs.mounts`) or a list of names. The defaults, L1
  `standard` and the rest `full`, read every metric, as before.
  A tick reads the set of the level it slept at, or of the level a
  client or a request has raised it to since; the collectors a set
  leaves out do not run. Each sample says what it has: `groups` in the
  JSON (and in the record, since codec v8), `"collected"` in the detail,
  `metrics` and `collects` per level in `/api/levels`. The dashboard and
  the TUI mark the rest "not collected at this level", and the history
  chart leaves a gap. A rate needs two reads in a row: on the daemon's
  first tick and on a level's first tick after one that did not read it,
  its group is left out instead of reading 0.
- **Rules skip what their level does not collect** (spec §3.6.5). A
  `when` that reads a missing group or list is skipped for the tick,
  its `for_ticks` count kept; a level that does not collect it is logged
  once per rule ("rule 'io' skipped while the level does not collect
  what it reads: rules.lua:3: disk is not collected at this level"), a
  rate's first read is not. `collected("disk")` tells a rule what the
  sample has. A custom level's `when` that reads something missing is
  false.
- **`collection.mode`** (spec §3.4.4): `adaptive` (the default),
  `always` (L3 all the time; the L2 and L1 rings get folded records) or
  `on-demand` (collect only while a dashboard or TUI is connected, plus
  `grace_period`, or a custom level is active; thresholds raise
  nothing, L1 and L2 collect nothing, nothing is written to the rings).
  The new `tests/smoke/modes.sh` checks the sets and both modes on the
  daemon.

- **Each core, disk, interface and filesystem, live** (spec §2.1). The
  dashboard gets per-core bars and tables of disks (read / write rates,
  operations, busy %), interfaces (rates, packets, errors, drops, down
  ones in red) and filesystems (used, size, inodes); rules get them as
  read-only collections `cpu.cores`, `disk.devices`, `net.interfaces`
  and `fs.mounts`. Linux reads them from the same `/proc/stat`,
  `/proc/diskstats` (busy from `io_ticks`), `/proc/net/dev` and mounts
  as the totals; FreeBSD from `kern.cp_times`, devstat (busy from
  `busy_time`), `getifaddrs` and `getmntinfo`. A device that appears
  starts from a baseline; one that goes away is dropped. The detail is
  not stored in the rings: the WebSocket frame and `/api/samples` carry
  the newest sample's as `"detail"`.

- **More metrics** (spec §2.1), on Linux and FreeBSD, in the rings, the
  API, the rules, the dashboard (new rows and two history charts) and
  the TUI:
  - `cpu.user_percent`, `system_percent`, `iowait_percent`,
    `irq_percent`, `steal_percent`, `idle_percent`: where the time
    went (FreeBSD has no iowait or steal);
  - `proc.sleeping`, `blocked`, `stopped`, `zombie`, `threads` next to
    `total` and `running`;
  - `tcp`: sockets established and in TIME_WAIT, and per-second
    active and passive opens, retransmits, segments in and out, input
    errors (Linux `/proc/net/snmp` and `sockstat`, FreeBSD
    `net.inet.tcp.stats` and `.states`);
  - `udp`: datagrams in and out, to no port, input errors per second;
  - `fs`: how many local filesystems and the fullest by space and by
    inodes (network, FUSE, pseudo and read-only mounts are left out: a
    hung server must not block the collector tick);
  - `clock`: whether the kernel considers the clock synchronised, its
    offset and maximum error (`ntp_adjtime`).
  Folded L2 / L1 records average the rates and keep the maxima of the
  counts and the fullest filesystem.
- **Rings from 0.6 are converted on start.** The new fields make a
  record 502 bytes (was 270; codec v8). A ring written by an older
  budyk is rewritten at the new size when the daemon starts, the newest
  records first if the size budget now holds fewer, and the log says
  so ("tier1.ring: converted from 270-byte records (an older budyk) to
  502: 3883 record(s) kept, 0 dropped"). The rewrite goes through
  `<ring>.convert` and a rename, so a crash half-way leaves the old
  ring. A ring from a newer budyk is left alone, with an error that
  says so. `budyk fsck` reports an older ring as a note.

- **`budyk fsck [--repair] [--config FILE] [DATA_DIR]`** (spec M4).
  Checks every ring in the data directory: the header, then each record
  (CRC, level, time order), and reports per ring the records, their time
  span and any problem: damaged records (readers skip them; nothing to
  repair), records of another level, a clock that stepped back (a note:
  a query across that point may miss records). `--repair` counts in the
  records written past `write_idx` and never counted, which a crash
  between a record's `pwrite` and the index update leaves. Exit status
  as fsck(8): 0 clean, 1 repaired, 4 problems left, 8 the check could
  not run.
- **A daemon crash loses no stored record.** On start, `TierManager`
  counts in such records itself and the daemon logs it
  ("level-burst.ring: 1 record(s) written before a crash and not yet
  indexed, now counted in"). It used to lose the last record.
- **One daemon per data_dir.** `budyk serve` takes an flock on
  `<data_dir>/budyk.lock` (with its pid in it) and a second one on the
  same directory stops with "data_dir '...' is in use by another budyk
  (pid N)". Two daemons used to write into the same rings. `fsck
  --repair` takes the same lock; a plain check runs next to the daemon.

- **A sustained anomaly escalates to L3** (spec §3.4.1, "escalation
  from L2"). A crossed load, CPU or swap threshold switched on L2 and
  nothing more, however long it lasted. Now, once it has held on every
  tick for `collection.l2.escalate_after` (default 300 s; 0 turns it
  off), L3 collects at 1 Hz until the anomaly has been gone for
  `grace_period`; a dip inside that grace keeps L3. The daemon logs
  both ends ("anomaly held for 300 s (load 1m 6.10, ...): collecting
  at L3 until it clears"). The new `tests/smoke/escalate.sh` checks it
  on the daemon with a CPU threshold below zero.

- **The L2 and L1 rings keep filling while a finer level collects**
  (spec §3.4.1). While a client held L3, or a custom level ran, only
  that level's ring got records: the L1 ring, the one that keeps weeks
  of history, had a hole for every dashboard session, and once the raw
  ring wrapped nothing was left of those hours. `TierAggregator`, which
  existed but was not used, is now wired into `TierManager::store()`:
  L3 and custom-level samples are also folded into one record per L2
  interval in `tier2.ring`, and everything above L1 into one record
  per L1 interval in `tier3.ring`. Rates, load, memory and swap are
  averaged; process counts, temperature and RSS keep their maximum,
  entropy its minimum, file events their sum; counts, totals and
  cumulative fields their last value. A window ends after its
  interval, when the level drops to the ring's own (the folded record
  is written first, so every ring stays in time order), or on shutdown.
- **`"folded":true` on summary records.** The flag lives in the
  record header's spare byte (bit 0); records of older rings read as
  unfolded. `/api/range?level=L1` (or
  `L2`, `tier=2|3`) returns them flagged; `level=all` (the dashboard's
  history chart) leaves a folded record out where a finer ring still
  holds samples from its window, so a stretch is drawn once, at the
  finest level still on disk, and the summary takes over once the raw
  samples are overwritten.

### Changed

- **Folded records average each group over the samples that have it**,
  and keep every group some sample had; `budyk suggest-rules` leaves a
  sample out of a metric's statistics when it lacks that group. A
  zero from a group that was not collected no longer pulls a mean down.

- **`proc.total` counts processes on Linux too.** It came from
  `/proc/loadavg`, which counts threads; the collector now reads every
  `/proc/<pid>/stat` (for the states), and `proc.threads` has the
  thread count. FreeBSD always counted processes.

- **`budyk suggest-rules` opens `tier1.ring` read-only.** It opened it
  for writing and created it when missing: run as root before the
  daemon's first start, it left a root-owned ring the daemon could not
  open.

- **CRC32C by table.** Every record read checks a CRC32C, computed
  bit by bit until now; a 256-entry table (same polynomial, identical
  values, checked against the bitwise definition in the tests) makes it
  about eight times faster. `/api/range?level=all` over a day of L3
  went from 36 ms to 16 ms.

### Fixed

- **No CPU spike when a dashboard opens.** Its `/api/samples` poll and
  its WebSocket connect, a few ms apart, each woke the collection loop,
  and the second tick computed its rates over those few ms: a core that
  ran for 3 ms of 3 read 100%, and the spike went into the L3 ring and
  to the rules. A wake-up now cuts a sleep to no less than 250 ms after
  the tick (a level's own shorter interval still applies);
  `tests/smoke/modes.sh` checks that two wake-ups at once leave no two
  ticks closer than that.

## [0.6.5] — 2026-10-07

A maintenance release that finishes the code review. Security: the
HTTP parser is strict about the request line, the headers and
`Content-Length` (400, 431 or 501 instead of a guess), ring files are
created 0600, `suggest-rules --ai` no longer runs curl through a shell,
the `exec()` allowlist compares resolved paths, and the session cookie
is `Secure` behind a TLS proxy. Two changes rule authors may notice:
the sample tables (`cpu`, `mem`, ...) are read-only, so a rule that
assigned to them now gets an error, and a YAML rule whose `for_ticks`
or `cooldown` is not a whole number is rejected instead of half-read.
`hot_buffer.warm_grace` now takes effect, `budyk serve` creates a
missing `data_dir`, and a plain `cmake -B build` is a hardened Release
build. CI adds ThreadSanitizer, more clang-tidy checks, and the smoke
scripts on FreeBSD against the static binary. No change to the
configuration keys or the on-disk format.

### Security

- **Stricter HTTP request parsing.** The parser accepted a
  `Content-Length` with trailing garbage (`12abc` read as 12), took the
  first of two disagreeing `Content-Length` headers (a request-smuggling
  shape behind a proxy), ignored `Transfer-Encoding` and read no body,
  and closed a connection whose headers outgrew 16 KiB without a word.
  Now every `Content-Length` must be all digits and duplicates must
  agree, or the answer is 400; any `Transfer-Encoding` gets 501; an
  oversized header block gets 431. The request line must be
  `METHOD /target HTTP/1.x`, and header lines need a name without
  whitespace (no obsolete folding), or the answer is 400.
- **Ring files are created 0600.** They were 0644, so any local user
  could read the history (load, memory, process counts, file-watch
  events). Existing files keep their mode.
- **`suggest-rules --ai` runs curl without a shell.** The curl command
  line was put together as a string from the temp-file paths and run
  with `popen(3)`. Those paths come from `$TMPDIR`, so a `TMPDIR` with
  a space broke the call and one with `;`, `$(...)` or backquotes ran
  commands. curl is now started directly (fork + exec, as the alert
  channels do), the response and curl's own error message go to
  private temp files, and a failure says what went wrong ("curl(1)
  exited with status 6: Could not resolve host ...", or the API's error
  body) instead of `rc=-4`. The unit test runs it against a stand-in
  `curl` with such a `TMPDIR`.
- **Sample tables are read-only to rules.** `cpu`, `mem`, `swap`,
  `load`, `disk`, `net`, `proc`, `entropy`, `self_` and `thermal` were
  ordinary Lua tables, so a rule that wrote `cpu.total_percent = ...`
  changed what every later rule saw on that tick, although the header
  and spec §3.6 said the values were read-only. They are now proxies:
  an assignment raises "cpu.total_percent is read-only" at the rule's
  line (logged once, like any rule error), `pairs()` still iterates the
  fields, `getmetatable()` returns "read-only" and `setmetatable()`
  cannot replace it. A rule that reassigns the global or `rawset()`s a
  field affects that tick at most.
- **The session cookie is `Secure` behind a TLS proxy.** When the
  login request carries `X-Forwarded-Proto: https`, the cookie (and the
  logout cookie) get `Secure`, so the browser never sends the session
  token over plain HTTP. Plain-HTTP requests keep the old attributes,
  since a `Secure` cookie would not be sent back at all.
- **The `exec()` allowlist is compared by resolved path.** Entries
  were matched by spelling, so `/usr/bin//x` or `./` in a path slipped
  past an exact entry, and an allowed path replaced by a symlink to
  another program still matched. The list is now resolved with
  `realpath(3)` when it is set, and the command's resolved path is
  compared against it: a symlink to an allowed binary and a path with
  `//` are allowed; an allowed path later re-pointed at another binary
  is refused, because it resolved to the original when it was allowed.
- **Start-up warnings for two risky set-ups.** A config or rules file
  that group or others can write (whoever can write `rules.lua` runs
  Lua as the daemon) gets a warning with its mode; `web.auth.enabled`
  with a listen address off loopback gets one too, since budyk speaks
  plain HTTP and the password and session cookie would travel in the
  clear. The serve smoke test checks the first.

### Fixed

- **`/api/samples?x=1` is no longer a 404.** Only `/api/range` split
  the query string off the request target; every other route compared
  the whole target. The parser now splits it (`HttpRequest::query`), so
  every route matches whatever the query.
- **Bare-LF requests are accepted.** A request whose lines end in `\n`
  alone (RFC 7230 §3.5) waited out the 5 s timeout; it is parsed like
  CRLF now, mixed endings included.
- **A missing `data_dir` is created.** `budyk serve` on a fresh host
  stopped with "tier1.ring: open failed: No such file or directory"
  unless the rc.d script had made the directory. The daemon now creates
  it (one level, mode 0750, as the rc.d script does). The systemd unit
  creates `/var/db/budyk` in `ExecStartPre`, since `ProtectSystem=strict`
  with `ReadWritePaths=` refuses to start the service when it is
  missing.
- **A data race between `HttpServer::stop()` and the accept loop.**
  `stop()` closed the listening socket and wrote -1 into `listen_fd_`
  while the loop thread read the same field for every `accept4()`.
  ThreadSanitizer reported it on `test_http_server`. The field is
  atomic now and the loop reads it once. No observed misbehaviour, but
  a plain `int` shared between threads is undefined behaviour.
- **`hot_buffer.warm_grace` is applied.** The key was parsed, clamped
  and documented, and did nothing: a client connecting long after the
  last one left got a catch-up that replayed the old 1 Hz session glued
  to sparse L1 samples. Once no client (WebSocket or `/api/samples`
  poller) has been connected for `warm_grace` seconds, the hot buffer
  is now emptied (spec §3.4, M4.2). The serve loop wakes for it, so an
  L1 sleep of minutes does not delay the reset. `WarmGrace` is unit
  tested (once per idle spell, never before the first client, a
  returning client keeps the buffer, a clock step back re-anchors), and
  the new `tests/smoke/warm_grace.sh` checks it on the daemon: a client
  5 s after a 4 s session gets a 1-sample catch-up instead of 7.
- **Temp-file paths fit any `$TMPDIR`.** Alert delivery and the LLM
  client built their temp-file paths in 64-byte buffers, so a `TMPDIR`
  longer than about 45 characters made every alert fail. The buffers
  are `PATH_MAX` now, and a path that still does not fit is reported as
  `ENAMETOOLONG`.
- **Numbers are parsed whole.** `budyk tui --port`, `budyk watch-files
  --timeout` and the YAML rules' `for_ticks` and `cooldown` went
  through `atoi()`: `--port 99999` tried port 99999, `--timeout 5s`
  meant 5 ms, `for_ticks: 5s` meant 5, and `cooldown: -1` or `abc`
  dropped the field without a word. A value that is not a whole number
  in range is now an error naming it (a YAML rule with one is rejected,
  like a rule without `when`). The TUI no longer wraps an out-of-range
  level id or interval from `/api/levels` into a small number.
- **`/api/range?...&limit=1` returns the newest sample.** With a limit
  of one, each ring contributed its *oldest* record in the window, so
  `level=all&limit=1` answered with a sample from the start of the
  window. One record now means the newest, as the API documents; two
  or more still span the window end to end.

### Changed

- **Release by default, with more hardening.** A plain `cmake -B
  build` set no build type: no optimisation, no `NDEBUG`, and
  `_FORTIFY_SOURCE=2` did nothing without optimisation. The default is
  now Release (RelWithDebInfo for the sanitizer builds); a Debug build
  goes without `_FORTIFY_SOURCE`. Every build gets
  `-fstack-protector-strong` as before, plus `-fstack-clash-protection`,
  `-fcf-protection=full` and `-z relro -z now` where the compiler and
  linker take them. GCC's TSan build, now optimised, keeps
  `-Warray-bounds` as a warning rather than an error: GCC 12/13 report
  a false positive inside libstdc++'s `std::string` there.
- **No Lua tables allocated per tick.** The ten sample tables were
  created afresh twice a tick (for the custom-level conditions and for
  the rules) and left to the garbage collector (review M6). They are
  created once and updated in place now. `test_rule_perf`: median
  about 11 µs per tick (was about 13), p99 about 25 µs (was 50-70), and
  the slowest tick under 0.1 ms (was up to 1 ms) — the collector
  pauses are gone from the tail.

### CI

- **FreeBSD: the static build and the smoke scripts.** The FreeBSD
  jobs built only the port's configuration (shared) and ran the unit
  tests; the static binary the release ships was built only on a tag,
  without tests, and the smoke scripts never ran on FreeBSD. Each
  FreeBSD job now also builds the static configuration with `-Werror`,
  checks it is statically linked, runs the unit tests against it, and
  runs `serve.sh`, `crash.sh` and `warm_grace.sh` on it.
- **More clang-tidy checks.** `performance-*`, `portability-*`,
  `cert-err34-c` (string-to-number conversions that cannot report an
  error) and `cert-env33-c` (`system`/`popen`) join `bugprone-*` and
  `clang-analyzer-*`. They found the `atoi()` calls and the `popen()`
  above and one missing `reserve()`; the collectors, which `sscanf`
  kernel-formatted text and check the match count, are exempt from
  `cert-err34-c` (`src/collector/.clang-tidy`).
- **Whitespace check and `.editorconfig`.** `tests/check_whitespace.sh`
  (run by the static-analysis job) fails on trailing blanks, tabs
  outside Makefiles, carriage returns and a missing final newline;
  `.editorconfig` sets the same defaults for editors. There is no
  clang-format configuration: the code has a consistent hand-kept
  layout (aligned declarations and tables) that a formatter would
  churn, so formatting stays a review matter.
- **apt gives up on a hung mirror.** A stalled Ubuntu mirror held
  `apt-get update` until the job's `timeout-minutes` ran out, with
  apt's own `Acquire::http::Timeout` set or not. The Ubuntu jobs now
  install through `.github/scripts/apt-install.sh`, which runs
  `apt-get update` (2 min) and the package downloads (4 min) under
  `timeout(1)` with three attempts each; a repeated download keeps the
  packages already fetched. Unpacking is not timed, since stopping
  dpkg half-way breaks every later apt call.
- **One helper per unit test.** `tests/CMakeLists.txt` declares each
  test with `budyk_add_test(name LIBS ... [INCLUDES ...] [ARGS ...])`
  instead of four repeated commands; the set of tests and how they run
  is unchanged.
- **ThreadSanitizer job.** `-DENABLE_TSAN=ON` builds with
  `-fsanitize=thread`; the new `Linux TSan` job runs every unit test
  and the serve smoke test under it. The collector tick, the HTTP
  thread and the Workers share the hot buffer, the rings, the hub and
  the session store, and nothing checked those for races before. The
  smoke scripts fail on a ThreadSanitizer report as they do on ASan.
- **`-Wshadow -Wconversion -Wsign-conversion` everywhere.** The 31
  warnings they produced (implicit sign changes between `int`, `size_t`
  and `uint64_t`, `uint64_t` to `double`, one `~ECHO` into `tcflag_t`)
  are fixed with explicit casts or typed constants; none was a bug.
  Checked with GCC and with clang, which the FreeBSD jobs use with
  `-Werror`.

## [0.6.4] — 2026-10-03

A maintenance release, the rest of the code review after 0.6.3. Two
security items: failed logins are throttled per client address (HTTP
429 with `Retry-After`, no password hash computed for a blocked
attempt), and alert channel URLs — a Telegram bot token, a Discord
webhook — no longer appear in `ps` while curl runs. Start-up failures
now say what went wrong: "tier1.ring: open failed: No such file or
directory", "bind: Address already in use", "connect: Connection
refused", instead of a code. Under the hood, `main.cpp` is split into
`daemon/`, `cli/` and `web/http_util`, so every HTTP route now has a
unit test, and each helper that existed in two or three copies exists
once. `-DBUDYK_PLATFORM` is checked rather than ignored. No change to
configuration, the on-disk format or the API.

### Security

- **Failed logins are throttled.** `/api/auth/login` ran a 64 MiB
  Argon2id verification for every attempt with no limit, which made it
  both a brute-force channel and a cheap way to keep the single HTTP
  thread busy. After `web.auth.max_login_failures` failures (default
  5) from one client address within `web.auth.login_window` seconds
  (default 60), further attempts from that address get HTTP 429 with a
  `Retry-After` header until the window ends, and no hash is computed
  for them; a global window (50 failures) covers many addresses taking
  turns. A successful login clears the address. The first refusal is
  logged with the address. The dashboard shows "Too many attempts, try
  again in N s" and `budyk tui` says so instead of "wrong password?".
  `HttpRequest` now carries the client address (`peer`).
- **Alert channel secrets stay out of `ps`.** The Telegram bot token
  sits in the Bot API URL, and a Discord webhook URL is itself the
  credential; both were passed to curl as `--url` on the command line,
  readable by every local user through `ps(1)` for the duration of the
  request. Every curl run now takes its URL from a `-K` config file
  created with mode 0600 and unlinked when curl exits, the same way
  SMTP and Twilio credentials already travelled in a `--netrc-file`.
  Quotes, backslashes and control characters in the URL are escaped
  per curl's config syntax, so the URL is one value whatever it
  contains. A test runs a stand-in `curl` that records its argv and
  the files it is given: no secret or URL in argv, all of them in 0600
  files.

### Fixed

- **Start-up failures say what went wrong.** A missing or unwritable
  `data_dir` was reported as "a ring file may not match its configured
  size"; a port already in use as "HttpServer.start failed"; an
  unreadable config as "failed to load config"; the TUI printed
  "rc=-3". The modules that return small negative codes now keep the
  reason next to the code — `RingFile::describe()` and `last_errno()`,
  `TierManager::last_error()` (which ring, why, and the storage_mb hint
  only when the size really differs), `HttpServer::describe()` and
  `last_errno()`, `config_load(..., &error)` — and every message
  includes it: "tier1.ring: open failed: No such file or directory",
  "bind: Address already in use", "connect: Connection refused". The
  file-watcher messages print `strerror` instead of a number.

### Changed

- **`main.cpp` is split up; the HTTP routes have unit tests.** The
  1 300-line file held the CLI, the collector bridge, the request
  parsers, every HTTP route and the serve loop, so the daemon's most
  security-sensitive code (auth, cookies, query parsing, the login
  throttle) could only be exercised through the smoke script. It is
  now `src/web/http_util` (cookie and query parsers), `src/daemon/`
  (`router.cpp` with the routes behind an explicit `RouterDeps`,
  `serve.cpp` with the loop, signals, reload and shutdown,
  `collect.cpp` with the C → C++ bridge), `src/cli/` (the one-shot
  commands) and a `main.cpp` that only dispatches. No behaviour
  changes: the code moved as it was. `test_http_util` covers the
  parsers (cookie prefixes, saturating numbers, fallbacks) and
  `test_router` calls every route through the handler with real
  collaborators: the SPA and `/api/health`, auth disabled and enabled,
  the login flow with the throttle and the cookie, logout, the poller
  wake-up, `/api/levels`, `/api/range` parameters and the level/tier
  precedence, and the WebSocket upgrade paths.
- **One copy of each helper.** JSON escaping existed three times (alert
  payloads, LLM client, TUI login body) and unescaping twice; the
  little-endian field accessors three times (sample codec, record
  framing, ring header); `ieq`/`icontains` twice (HTTP server, WebSocket
  hub); the private temp-file writer twice (alerts, LLM), both ignoring
  `TMPDIR`; the libyaml DOM lookups twice (config loader, YAML rules
  transpiler); the realtime clock twice; the netrc builder twice inside
  `alert.cpp`; the query-string scan twice. They are now
  `core/json_text` (`json_escape`/`json_unescape`), `core/endian.h`,
  `ascii_ieq`/`ascii_icontains` in `web/http_util`, `util/tmpfile`
  (`write_private_tmp`, which honours `TMPDIR` and is 0600 from
  `mkstemp`), `util/yaml_dom`, `core/clock.h`, and one `netrc_for()`
  and one `query_find()`. The TUI's login body now escapes `\b` and `\f`
  by name instead of `\u0008`/`\u000c`, which decodes the same. Tests:
  `test_json` covers `json_escape` and a round trip, `test_codec` the
  byte layout of the endian helpers, `test_http_util` the
  case-insensitive compare, and the new `test_util` the temp file
  (`TMPDIR`, mode, failure paths) and the YAML lookups.
- **`-DBUDYK_PLATFORM` is checked, not ignored.** `cmake/platform.cmake`
  always set the platform from the host and silently shadowed the flag
  the docs and CI pass. The platform is still detected from the host
  (budyk does not cross-compile), and a flag that names a different
  platform is now a configure error. Dropped the NetBSD/OpenBSD
  branches that `src/CMakeLists.txt` rejected anyway.
- **`CLAUDE.md` describes the code as it is.** The old text promised a
  collector thread, an event loop, fully non-blocking I/O and a
  mongoose-or-libwebsockets web layer, none of which the code had. It
  now documents the real thread model (main-thread tick, one HTTP
  thread with per-connection timeouts, non-blocking WebSocket hub,
  Worker threads for alerts and `exec()`), the conventions as
  practised, the release procedure, and the known gaps against the
  spec. Removed the unused `src/web/static/index.html` stub and the
  stale "link mongoose" TODO.

## [0.6.3] — 2026-10-03

A hardening release, from a review of the code against the spec. The
theme is that nothing a rule, a client or a channel does can stop the
collector any more: a looping or memory-hungry Lua rule is cut off, an
HTTP client that stalls is closed, a dashboard that stops reading is
dropped, and alerts and `exec()` run on their own thread instead of
inside the tick. One change is visible to rule authors: `exec()` now
returns as soon as the command is queued; a rule that needs the exit
status asks for it with `exec(cmd, { timeout = 5, wait = true })`.
Also fixed: passwords containing `"` or `\` could not log in, a large
response could be cut short by a signal, child processes inherited the
daemon's sockets and ring files, and `sha256sum -c *.sha256` across a
full release download reported the Linux files as unreadable.

### Security

- **A rule can no longer stall or kill the daemon.** Until now the Lua
  engine ran rules with no limit on time or memory: a `when` with
  `while true do end` stopped collection, storage and the dashboard
  for good, and a rule that allocated without bound took the daemon
  down with an out-of-memory error — both reachable through a typo in
  `rules.lua` and a SIGHUP. The engine now counts VM instructions with
  a Lua hook (`lua_sethook`, spec §3.6) and allocates through a
  budgeted allocator (`lua_newstate`). Each call into Lua — a rule's
  `when` or action, a custom level's `when`, the rules file being
  loaded — may run at most `rules.limits.instructions` instructions
  (default 1 000 000, about 10 ms), and the whole engine may hold at
  most `rules.limits.memory_mb` (default 16). An overrun raises a Lua
  error in that call only: it is logged once like any other rule
  error, the rule is skipped on that tick, and the other rules and the
  next tick run as usual. Instructions are counted rather than time so
  the limit means the same on a slow machine or under a sanitizer.
  `test_lua_engine` cases 32–34 cover a looping `when`, a looping
  action, a loop at file level, unbounded allocation, a single huge
  `string.rep`, and a looping level condition. The hook costs nothing
  measurable in `test_rule_perf`.

- **Alerts and `exec()` no longer block collection.** Both ran inside
  the collector tick: each alert channel is a curl run of up to 20 s,
  one after another, and an `exec()` waited for its command, 30 s by
  default and up to a day. While they ran, nothing was collected,
  stored or broadcast, and the dashboard froze. A new `Worker` (one
  background thread with a bounded queue of 256 jobs) carries that
  work. `alert()` queues the alert and returns; the dispatcher's
  thread sends it and logs failures, and `AlertDispatcher::dispatch`
  now reports the number of channels queued. `exec()` queues the
  command and returns `{ queued = true }`; its outcome (exit status,
  signal, timeout) goes to the log. `exec(cmd, { timeout = 5, wait =
  true })` keeps the old inline behaviour and result table for a rule
  that needs the exit status; that timeout is capped at 60 s. A full
  queue drops the job and logs it. On shutdown the daemon gives queued
  alerts 5 s and a running command 2 s, then cancels the rest
  (`exec_command` takes a cancel flag and kills the child), so a stuck
  channel cannot hold the stop. A reload keeps both queues. Spec §3.6:
  "exec(): fork+exec, non-blocking".
- **A stalled HTTP client no longer holds the server.** The embedded
  server handles one connection at a time on one thread, and a client
  that opened a connection and sent nothing, or dripped its request a
  byte at a time, kept every other request — the login included —
  waiting for as long as it liked. Each connection now has a budget
  (`HttpServer::set_io_timeout_ms`, 5 s): socket timeouts bound each
  read and write, and a deadline bounds the whole request, so a
  stalled client is closed without a response and the next one is
  served. The listen backlog grows from 16 to 64. Tests cover the
  quiet client, the dripping client and a body that never arrives.
- **A WebSocket client that stops reading is dropped, not waited on.**
  The hub sent every frame with a blocking `send(2)` under its lock, so
  one dashboard whose machine went to sleep (a half-open connection, or
  a full socket buffer) blocked the collector tick — no samples
  collected, stored or broadcast — until TCP gave up, minutes later.
  Client sockets are now non-blocking, and a send that would block or
  writes only part of a frame drops the client (spec §3.3 item 4).
- **The hub reads from its clients.** It never did, so close frames
  and pings were ignored and a client that vanished kept the client
  count up, pinning the scheduler at L3. Once per tick the hub now
  answers pings with pongs, answers close frames and drops the client,
  drops a client that hung up or sends something that is not a
  WebSocket frame, and skips data frames. A dashboard that vanishes
  releases L3 on the next tick: measured on the daemon, the level goes
  back to L1 within the grace period after the client's connection is
  reset.
- **Child processes no longer inherit the daemon's descriptors.** Rule
  `exec()` and the alert channels fork; the listening socket, client
  connections, the ring files and the sessions file were open in every
  child. A hung child kept the port bound after a restart and could
  write into a ring the next instance had already reopened. All of
  them are now close-on-exec (`SOCK_CLOEXEC`, `accept4`, `O_CLOEXEC`),
  and the serve smoke test checks every descriptor the daemon holds
  (Linux, via `/proc/<pid>/fdinfo`).
- **`/api/health` no longer reports `data_dir`.** The endpoint is
  unauthenticated so liveness probes work; a path on the host is not
  something a probe needs.

### Fixed

- **Passwords containing `"` or `\` can log in.** The login body was
  read without decoding JSON escapes, so a password the dashboard
  sends as `pa\"ss` arrived truncated and was rejected. The body is
  now decoded (`json_get_string` / `json_unescape` in `web/json.cpp`,
  with tests), including `\uXXXX`, so a Cyrillic password sent as
  escapes works too.
- **Large responses are no longer cut off by a signal.** The HTTP
  server sent a response with one `send(2)` per part and treated a
  short write as failure. A blocking send of a multi-megabyte
  `/api/range` body waits on the client, and a signal that lands then
  (SIGHUP is routine) makes it return the partial count; the client
  got a truncated body with a full `Content-Length`. The server now
  sends until everything is written (with `MSG_NOSIGNAL`, so a client
  that hung up is a failed send, not SIGPIPE). The test reproduces the
  interruption with an interval timer aimed at the server thread.
- **Expired web sessions are purged every minute.** They were only
  dropped on the next login or request, so a quiet daemon kept every
  past login in memory and in `sessions.tsv`.
- **One source of truth for the version.** `budyk version` and
  `/api/health` take it from `project(VERSION)` in CMake
  (`BUDYK_VERSION`) instead of two string literals in `main.cpp`.
- **`sha256sum -c *.sha256` works on a full set of release assets.**
  The FreeBSD sidecars were written by `sha256 -r` (one space between
  hash and name), the Linux ones by `sha256sum` (two spaces). Given
  both in one run, GNU `sha256sum -c` misread the Linux lines and
  reported them as unreadable; each file checked on its own was fine.
  FreeBSD sidecars are now in the GNU format too, and a new
  `checksums` job in the release workflow runs `sha256sum -c` over all
  of them at once, on the dry run as well, before anything is
  published.

### Tests

- **Rule evaluation time is measured (spec §5 item 13).**
  `test_rule_perf` loads 100 `watch()` rules shaped like those in
  `rules/examples.lua` (thresholds, computed thresholds, sustain
  counters, cooldowns, a quarter of them firing now and then) and times
  2000 ticks. It fails if the median tick exceeds 1 ms; sanitizer and
  coverage builds only report the figure. Measured: median about 13 µs
  per tick, p99 about 70 µs.
- **Crash test (spec §5 item 7).** `tests/smoke/crash.sh` runs the
  daemon with a 0.2 s custom level, kills it with SIGKILL at a random
  moment while a WebSocket client reads samples, and restarts it on the
  same data directory, eight times. After each restart every sample the
  client saw before the kill must be in the ring (the last one may be
  missing: it can be pushed before it is stored), ring timestamps must
  be strictly increasing, and the log must have no sanitizer report.
  It runs in the ASan + UBSan and coverage jobs. Measured: no sample
  lost in any round. A deliberately broken `RingFile::append` (some
  `write_idx` increments skipped) fails every round.

## [0.6.2] — 2026-10-01

A small update. `budyk tui` now shows the current collection level,
including custom levels, the way the dashboard does. The dashboard no
longer logs a 404 for `/favicon.ico` on every load. CI now measures
line coverage and keeps `core/` and `storage/` at or above 85%; adding
it turned up two untested storage paths, which are now covered.

### Added

- **The TUI shows the current level,** as the dashboard does: a
  `Level  burst (every 0.5 s)` row. The names come from `/api/levels`.
  The table is fetched again (at most every 30 ticks) if a sample
  carries an unknown id, for example after the daemon is restarted
  with other custom levels.

### Fixed

- **The dashboard no longer requests `/favicon.ico`.** The browser
  asked for it on every load, got a 404, and logged an error in the
  console. The page now declares an empty icon.

### CI

- **Line coverage is measured and gated.** A new coverage job runs the
  unit tests and the serve smoke test (which covers `main.cpp`) under
  gcov/lcov. `tests/coverage_report.py` prints coverage per module,
  writes it to the job summary, and fails the job if `core/` or
  `storage/` drops below 85% (spec §5 item 10). Current figures:
  core 100%, storage 96.9%, scheduler 100%, web 93.8%, total 81%.
- **Tests for paths coverage showed were never run.** `query_all()`'s
  thinning across rings never ran in tests: each ring came back
  already within the limit, so the merge step had nothing to thin. A
  three-ring test now exercises it. So does a custom ring whose size no
  longer matches `storage_mb`: init returns -9, closes what it had
  opened, and init with the original size works again. tier_manager.cpp
  coverage went from 84.3% to 94.4%.

[0.9.3]: https://github.com/click0/budyk/releases/tag/v0.9.3
[0.9.2]: https://github.com/click0/budyk/releases/tag/v0.9.2
[0.9.1]: https://github.com/click0/budyk/releases/tag/v0.9.1
[0.9.0]: https://github.com/click0/budyk/releases/tag/v0.9.0
[0.8.23]: https://github.com/click0/budyk/releases/tag/v0.8.23
[0.8.22]: https://github.com/click0/budyk/releases/tag/v0.8.22
[0.8.21]: https://github.com/click0/budyk/releases/tag/v0.8.21
[0.8.20]: https://github.com/click0/budyk/releases/tag/v0.8.20
[0.8.19]: https://github.com/click0/budyk/releases/tag/v0.8.19
[0.8.18]: https://github.com/click0/budyk/releases/tag/v0.8.18
[0.8.17]: https://github.com/click0/budyk/releases/tag/v0.8.17
[0.8.16]: https://github.com/click0/budyk/releases/tag/v0.8.16
[0.8.15]: https://github.com/click0/budyk/releases/tag/v0.8.15
[0.8.14]: https://github.com/click0/budyk/releases/tag/v0.8.14
[0.8.13]: https://github.com/click0/budyk/releases/tag/v0.8.13
[0.8.12]: https://github.com/click0/budyk/releases/tag/v0.8.12
[0.8.11]: https://github.com/click0/budyk/releases/tag/v0.8.11
[0.8.10]: https://github.com/click0/budyk/releases/tag/v0.8.10
[0.8.9]: https://github.com/click0/budyk/releases/tag/v0.8.9
[0.8.8]: https://github.com/click0/budyk/releases/tag/v0.8.8
[0.8.7]: https://github.com/click0/budyk/releases/tag/v0.8.7
[0.8.6]: https://github.com/click0/budyk/releases/tag/v0.8.6
[0.8.5]: https://github.com/click0/budyk/releases/tag/v0.8.5
[0.8.4]: https://github.com/click0/budyk/releases/tag/v0.8.4
[0.8.3]: https://github.com/click0/budyk/releases/tag/v0.8.3
[0.8.2]: https://github.com/click0/budyk/releases/tag/v0.8.2
[0.8.1]: https://github.com/click0/budyk/releases/tag/v0.8.1
[0.8.0]: https://github.com/click0/budyk/releases/tag/v0.8.0
[0.7.0]: https://github.com/click0/budyk/releases/tag/v0.7.0
[0.6.5]: https://github.com/click0/budyk/releases/tag/v0.6.5
[0.6.4]: https://github.com/click0/budyk/releases/tag/v0.6.4
[0.6.3]: https://github.com/click0/budyk/releases/tag/v0.6.3
[0.6.2]: https://github.com/click0/budyk/releases/tag/v0.6.2

## [0.6.1] — 2026-09-30

Bug fixes for `budyk tui`, all present since the TUI was added. With a
password-protected dashboard it showed made-up zeros (0% CPU, 0 cores,
free 0B / 0B) instead of logging in; it now asks for the password once
and keeps the session alive. Its values were read from the wrong
fields: the memory total showed the process count. And the memory line
ran off the screen at every width. CI now also builds with
`-Wall -Wextra` and treats warnings as errors.

### Fixed

- **`budyk tui` didn't work with a password-protected dashboard.** It
  called the API without logging in, got 401, and drew made-up zeros
  (0% CPU, 0 cores, "free 0B / 0B") as if they were real readings. It
  now asks for the password once at startup (no echo), logs in, and
  sends the session cookie with every request. When the session
  expires, for example after a daemon restart with
  `persist_sessions: false`, it logs in again on its own. A wrong
  password exits with a clear message. Any other non-200 answer is
  shown on screen instead of zeros.
- **The TUI read the wrong numbers.** Each value came from the last
  occurrence of its key anywhere in the response. The memory total
  therefore came from `proc.total`, the process count, and "cores"
  could come from another section. Values are now looked up within
  their own section of the newest sample.
- **The TUI's memory line ran off the screen.** The bar was sized
  `COLS - 30`, but the memory line needs 40 columns besides the bar, so
  the memory total was cut off at every terminal width. That is also
  why the wrong total above was never visible.

### CI

- **Compiler warnings are on, and fatal in CI.** `-Wall -Wextra` is
  now always enabled. Before, not even `-Wall` was on. A new
  `ENABLE_WERROR` option turns warnings into errors. CI sets it on the
  Linux static/shared, sanitizer and FreeBSD lite/full builds, but not
  the release build, so a warning from a newer compiler can't block a
  release. The only warnings were `-Wmissing-field-initializers` from
  aggregate initialisation, where omitted fields took safe defaults.
  `HttpResponse` gains a (status, type, body) constructor instead of
  trailing `{}`s, and `LuaRule` initialises `last_error` explicitly.
  GCC 13 and Clang 18 build with 0 warnings.

[0.6.1]: https://github.com/click0/budyk/releases/tag/v0.6.1

## [0.6.0] — 2026-09-27

Custom collection levels: your own cadences next to L1–L3, such as
2 Hz under pressure or every 30 min on an idle box. Each one is switched
on by a Lua condition or by `escalate()` from a rule, and has its own
ring file. The active level with the highest priority wins. Also a
security fix: alert channel settings could run shell commands, because
curl ran through `system()`; curl now runs without a shell. CI now runs
ASan/UBSan, a smoke test of the live daemon, cppcheck and clang-tidy on
every change. Those runs found a crash on `hot_buffer.capacity: 0`, a
memory leak in `exec()` and an integer overflow, all fixed here.

### Added

- **Custom collection levels.** `collection.levels` defines up to 16
  levels of your own next to L1–L3, each with its own cadence, for
  example 2 Hz under pressure or every 30 min on an idle box. Each level
  has:
  - `name`, `interval` (seconds, fractions allowed, 0.1–86400) and
    `priority` (required);
  - an optional `when`, a Lua expression over the metric globals, and
    `hold`, seconds to stay active after `when` was last true;
  - an optional `storage_mb` for the level's own ring file
    `level-<name>.ring`.
  The active level with the highest priority wins, ties going to the
  shorter interval. Built-ins: L1 = 0 (always active), L2 = 20,
  L3 = 30. An invalid level is skipped with a logged reason; the rest
  load.
- **`escalate(level, seconds)` works.** It was a no-op. A rule can now
  keep a custom level, `"L2"` or `"L3"` active for `seconds` (default
  60), starting with the current sleep. An unknown level raises.
- **`GET /api/levels`** returns the level table (`id`, `name`,
  `interval_ms`, `priority`, `builtin`), so clients can name the
  `level` id every sample carries.
- **`/api/range?level=`** takes `L1`–`L3`, a custom level's name, or
  `all`. `all` merges every ring. Past the limit it's thinned by time
  across the whole window, not cut to the newest samples. Each ring is
  read with a binary search for the window bounds plus evenly spread
  reads, so the cost doesn't grow with the window.
- **Dashboard:** a "Level" row shows the current level by name and
  interval. The history chart reads `level=all`, so it covers every
  level. Before, it read only the L3 and L1 rings and ignored L2.

### Changed

- **Rule errors are logged.** A `when` or function action that raises
  used to be dropped silently by `pcall`. It's now logged as
  `budyk: rule '<name>' when|action failed: <error>`, once per distinct
  error, so a failing condition doesn't flood the log. A custom level's
  `when` condition is logged the same way.
- **Level ids 4–19 are valid** in stored records and in the sample
  codec; the on-disk format is unchanged. Before, anything but 1–3 was
  rejected.

### Security

- **Alert channel settings could run shell commands.** Alerts ran curl
  through `system()`:
  - ntfy, Discord and Telegram put the channel URL into the command
    unquoted;
  - Twilio did the same;
  - SMTP put `from` / `topic` in single quotes.
  A `;`, `$(...)` or `'` in those config fields therefore ran commands
  as the daemon user. Confirmed live: an ntfy URL of
  `http://…/;touch FILE;` created FILE. curl is now started directly
  with `fork` + `execvp` (via `exec_command`), each value one argv
  entry, and every URL passed with `--url`, so one starting with `-`
  can't become an option. The fields are config-only, so an attacker
  needed write access to the config, but a stray quote in an e-mail
  address or token also broke delivery. Checked live that ntfy (with
  its Title / Priority headers), Twilio (netrc basic auth with a `'`
  in the token) and SMTP (a fake server received `o'brien@…`
  verbatim) still deliver. `test_alert` case 14 fails against the old
  code.

### Fixed

- **`collection.hot_buffer.capacity: 0` crashed the daemon** with
  SIGFPE on the first tick (a modulo by the capacity). An interval of
  0 or less for L1–L3 would have made the collection loop spin a core.
  Out-of-range numbers in the config now fall back to their defaults
  and are logged:
  - port;
  - the L1–L3 intervals, hysteresis and grace period;
  - the hot buffer's capacity and warm grace;
  - the `tier*_max_mb` sizes.
  HotBuffer also treats capacity 0 as 1 and can no longer be copied (a
  copy would double-free its array).
- **`exec()` leaked memory on every rejected call.** It built its argv
  in C++ containers, then raised with `luaL_error`, which longjmps past
  their destructors. This hit a bad argv, a relative path, `..` and
  allowlist rejections. The error is now raised after cleanup. Found
  by the new ASan job.
- **`exec(cmd, timeout)` with a huge timeout** wrapped through `int`,
  and `timeout + 5` could overflow (undefined behaviour). The timeout
  is now capped at 86400 s, and the CPU rlimit is computed in `rlim_t`.
- **`/api/range` number parameters** wrapped around on values past
  2^64; they now saturate.
- **`HttpResponse::status` defaulted to an uninitialised value.** The
  WebSocket upgrade path never set it. It now defaults to 200.

### CI

- **ASan + UBSan job.** It runs every unit test plus
  `tests/smoke/serve.sh`, a smoke test of the running daemon: every
  endpoint, a WebSocket client, a dropped connection, garbage input,
  SIGHUP and a clean SIGTERM. Any sanitizer report fails the job. The
  new `ENABLE_SANITIZERS` CMake option makes such a build locally; it
  needs `STATIC_LINK=OFF`.
- **cppcheck + clang-tidy job.** clang-tidy uses bug-finding checks
  only (`bugprone-*`, `clang-analyzer-*`, minus the noisy ones, listed
  with reasons in `.clang-tidy`). Any finding fails the job.
- **Test asserts stay active in Release builds.** Most tests call the
  code under test inside `assert()`. With `NDEBUG` those calls were
  compiled away and the tests passed without running anything; the
  test targets now build with `-UNDEBUG`.

[0.6.0]: https://github.com/click0/budyk/releases/tag/v0.6.0

## [0.5.0] — 2026-09-26

First release shipped as fully static binaries for Linux and FreeBSD
14.2 / 15.0, a single file with no runtime library dependencies.
Operationally: rules reload on SIGHUP and can be written in a simple
YAML form, alerts go out to external channels (ntfy, Discord,
Telegram, SMTP, Twilio), and a file-change watcher plus
`freeze()` / `unfreeze()` rule actions add an incident-response
surface. On the dashboard: a history chart over
the on-disk tiers (`GET /api/range`), and web sessions that survive
a restart. On FreeBSD, the disk, running-process and self-RSS
metrics are now collected; they were placeholders before.

### Added

- **SIGHUP — rules reload without a restart**. Edit `rules.path`
  (whether `.lua` or `.yaml`), `kill -HUP $(pidof budyk)`, the new
  rule set is live within a tick. Per-rule `cooldown_remaining`,
  `consecutive_hits` and `fire_count` are preserved across the swap
  by name (via a transient state file), so rules in mid-cooldown stay
  quiet through the reload. HTTP server, scheduler, alert channels,
  storage rings, and persistent web sessions are untouched. The
  signal is latched in a `sig_atomic_t` flag and processed at the
  top of the tick loop so an in-flight `eval_tick` can't race
  `engine.shutdown()`. Documented in `budyk(8)`. Alert channels are
  registered once at startup and deliberately *not* re-registered on
  reload — the `AlertDispatcher` is a `LuaEngine` member that survives
  the `shutdown()`/`init()` swap, so re-adding would duplicate every
  channel and fire each alert N+1 times after N reloads. Regression
  guard added in `test_lua_engine` (case 24). A failed state snapshot
  during reload now warns instead of silently zeroing cooldowns.

- **Simple-YAML rule format** — the long-deferred spec §3.6.2
  YAML-to-Lua transpiler is finally real. A `.yaml` / `.yml` rules
  file is detected by extension at load time and converted to regular
  `watch()` calls; the engine sees no difference. Per-rule keys:
  `name*` / `when*` (Lua expression spliced verbatim) + optional
  `for_ticks`, `cooldown`, `severity` (info/warning/critical),
  `action` (alert/log), `message`. Top-level may be a bare sequence
  or a mapping with a `rules:` wrapper. The `when` text is guarded
  against newlines (would let the splice close `function() return …`
  early); bad severities silently fall back to `warning`; malformed
  YAML is rejected with no partial rule registered. Multi-line or
  computed thresholds still want native Lua — the engine accepts
  both transparently in the same `rules.path`.

- **SPA history chart** — the dashboard gains a "History" panel that
  consumes `GET /api/range` and draws a zoomable inline-SVG line chart
  (no JS libraries, still a single-file bundle). Metric buttons
  (CPU % / Mem % / Load 1m / Disk B/s / Net B/s) and range presets
  (1h / 6h / 24h / 7d). Short ranges query the raw L3 ring, longer ones
  the 5-min L1 ring, with an automatic fall-back to the other tier when
  the first is empty (covers the common "daemon mostly at L1" case).
  The window auto-refreshes every 60s. `since` is computed with BigInt
  so the nanosecond bound is exact despite JS float limits.
- **Persistent web sessions** — `SessionStore` now optionally flushes
  its token table to `<data_dir>/sessions.tsv` (atomic temp+rename,
  mode 0600) after every mutation, and reloads it on startup. A daemon
  restart therefore keeps logged-in admins logged in instead of
  bouncing every browser to the login screen — symmetric with the
  rule-cooldown persistence. Expired tokens are dropped on load. The
  file holds live bearer tokens, hence 0600 + a note to lock down
  `data_dir`. Toggle with `web.auth.persist_sessions` (default on).
- **`GET /api/range` — historical query over the on-disk tier rings.**
  The SPA / any client can now read hours-to-months of history, not
  just the 300-record RAM hot buffer. Params:
  `since`/`until` (timestamp_nanos bounds, `until=0` = now),
  `tier` (1 raw L3 / 2 1-min L2 / 3 5-min L1, default 1),
  `limit` (newest-kept, default + hard cap 5000). Backed by a new
  `TierManager::query()` that walks the chosen ring newest→oldest,
  stops at the `since` floor, and returns oldest-first. Reads go
  through `pread` + the atomic `write_idx`, so it's safe to call from
  the HTTP thread while the collector writes; a torn read racing the
  writer fails CRC and is silently skipped. `RingFile` gains a
  `capacity()` accessor.
- **FreeBSD: disk + proc.running + self.rss via kvm/devstat/kinfo_proc**
  — closes three long-standing FreeBSD platform gaps in one PR:
  * `collector/freebsd/disk.c` — previously a `-ENOSYS` stub. Now
    aggregates read/write bytes-per-second across whole disks via
    `devstat_getdevs(3)`, filtered to `DEVSTAT_TYPE_DIRECT` (no
    pass-through). `budyk_collector` links `-ldevstat` (base).
  * `proc.running` — was hard-coded 0. Now counts `kinfo_proc`
    entries with `ki_stat == SRUN` in the same `kern.proc.all`
    walk that yields `total`, so the second metric is essentially
    free.
  * `self.rss_bytes` — was 0 (we relied on `peak_rss_bytes` from
    getrusage). Now reads `kinfo_proc.ki_rssize × getpagesize()`
    via `sysctl(KERN_PROC_PID, getpid())`.

- **File-watch sparkline** in the SPA — the new "Files" row now also
  carries a unicode sparkline (`▁▂▃▅▇█`) over the last 30 ticks
  (~2.5 h at default L1 cadence), so an operator can see *when*
  changes happened, not just the current tick. Backfilled from the
  `/api/samples` catch-up on page load so a refresh doesn't lose
  the visible timeline.
- **File-watch history on the dashboard** — codec **v7** appends a
  `file_watch` block (`events_this_tick`, `watched_count`, `present`)
  to the `Sample`, so file-change activity is persisted to the storage
  rings, served via `/api/samples`, and rendered as a new SPA row
  (hidden unless `security.file_watch` is enabled). `events_this_tick`
  is the count of distinct watched paths that fired an event since the
  previous tick — a spike on the timeline marks exactly when tampering
  happened. Decoder still reads v1–v6 records (file_watch zero-filled);
  record size grows 240 → 256 B (storage record 270 B).

- **Persistent rule cooldown state** — `LuaEngine::save_state` /
  `load_state` serialize per-rule `cooldown_remaining`,
  `consecutive_hits` and `fire_count` to `<data_dir>/rule_state.tsv`
  (overridable via `rules.state_path`). `cmd_serve` restores on
  startup after the rules load, flushes every 60s + on graceful
  shutdown. A restart mid-cooldown therefore no longer re-fires the
  rule — prevents an alert-storm on daemon bounce. Cooldown persists
  as a tick count, so a long downtime doesn't decrement it (errs
  toward staying quiet). Toggle with `rules.persist_state` (default
  on). Writes are atomic (temp + rename).

- **File change watcher** (`src/security/file_watcher`) — cross-platform
  surface over `inotify` (Linux) and `kqueue + EVFILT_VNODE` (FreeBSD)
  for tamper-detection rules ("alert when /etc/sudoers changes"). API
  is `init` / `add(path)` / `poll(timeout_ms, &events)` / `shutdown`;
  events carry `path` + `kind` (Modified / Deleted / Created). Per-poll
  coalescing collapses a flurry of editor `write(2)`s into one
  Modified event per path. CLI: `budyk watch-files [--timeout MS]
  <path>...` for ad-hoc diagnostic. `cmd_serve` wires it into the tick
  loop when `security.file_watch.{enabled,paths}` is set, exposing
  events as the `files` Lua global with per-path `.modifies`,
  `.deletes`, and a tick-scoped `.tampered` flag (`FileWatchState::apply`
  clears the tampered set before each batch, so `when = files[p].tampered`
  fires exactly once per detected event).
- **`freeze()` / `unfreeze()` Lua actions** — incident-response surface
  for the rule engine: `freeze(pid)` sends SIGSTOP, `unfreeze(pid)`
  sends SIGCONT. Both raise an error unless the engine was started
  with `--enable-freeze` (or `rules.freeze.enabled: true`), and both
  honour `rules.freeze.allow: [...]` — a whitelist of process names
  (kernel `comm`) the bindings are permitted to signal. `proc_name_of`
  resolves the target via `/proc/<pid>/comm` on Linux and
  `kinfo_proc.ki_comm` on FreeBSD.
- **Multi-channel alert dispatcher** — `AlertChannel.type` now routes
  to **ntfy.sh / Discord / Telegram / SMTP / Twilio**. ntfy and
  Discord shipped in PR #52; Telegram, SMTP and Twilio land here.
  Each backend reuses the existing `popen(curl …)` plumbing and
  writes credentials through `curl --netrc-file` so SMTP usernames
  / Twilio Account SIDs never appear in `ps`.
- **Config schema** — `alerts.channels: [...]` block in `config.yaml`
  with per-entry `{name, type, url, topic, token, from}`. Channels
  with no `type` are silently dropped (no-op); `cmd_serve` walks the
  list and calls `engine.alerts().add_channel(...)` for each, logging
  the registered count to stderr. Documented in `config.example.yaml`.
- **Payload builders** exported for tests: `telegram_payload`,
  `smtp_message` (full RFC 5322 blob with `Date:` / `MIME-Version:` /
  `Content-Type:`), `twilio_form` (URL-encoded `From/To/Body`).

### Fixed

- **Default build (`STATIC_LINK=ON`) failed to link on Linux.** `-static`
  was passed, but every dependency (Lua, Argon2, libyaml, ncurses)
  resolved to its shared object, so the link died with "attempted static
  link of dynamic object". With `STATIC_LINK=ON`, library lookup is now
  restricted to static archives; `-static` applies to every executable,
  tests included (glibc's `libm.a`, pulled in via Lua, only links into a
  static binary); and static ncurses gets `libtinfo` appended. Result: a
  fully static `budyk`, ~3.0 MB stripped on amd64. `STATIC_LINK=OFF` is
  unchanged.
- **Opening the dashboard never switched to L3.**
  `Scheduler::client_connected()` existed but nothing called it, so
  the client count stayed 0. The level also only changed after the
  collection loop woke from `nanosleep`, which at L1 takes up to
  5 min. A connected dashboard got one sample per L1/L2 interval
  instead of 1 Hz, confirmed with a live WebSocket client. Now:
  - before every tick the loop sets the client count to the open
    WebSockets plus one for a `/api/samples` poll in the last 5 s
    (the TUI), through the new `Scheduler::set_client_count()`;
  - the loop sleeps in `poll()` on a self-pipe, and a new WebSocket
    client or a newly appearing poller wakes it at once.
  The first live L3 sample now reaches a new dashboard at once, then
  1 Hz; spec §5 asks for ≤ 2 s. After the last client leaves, the
  grace period applies and the level steps back to L1.
- **SIGHUP is applied immediately.** It used to wait for the current
  sleep to end, up to 5 min at L1. It now wakes the loop, like
  SIGTERM / SIGINT.
- **Rules without a function action sent nothing.** `watch()` stored
  `action = "alert"` / `"log"` and the default (no `action`) as a tag,
  but nothing acted on the tag. `action = alert` (the form in the
  shipped examples and the old README) called `alert()` with no
  arguments, which raised inside `pcall`. `severity` was never read.
  In all these cases the rule fired and was counted, and no
  notification went out. Now:
  - `"alert"` and the default send `message` (default: the rule name)
    with `severity` (default: warning) to every channel;
  - `"log"` writes `[budyk] <message>`;
  - `action = alert` means `"alert"`.
  An action table, an unknown action or severity, or a non-string
  message is now a load error instead of a silent no-op.
  `rules/examples.lua` and `rules/freebsd-defaults.lua`, which used
  `action = { alert, escalate }`, are rewritten and load cleanly.
- **Rule load errors are logged with their cause.** The daemon used to
  print only `failed to load (rc=-2)`. It now prints the Lua error
  (file, line, rule name) and how many rules above the error are still
  active. Before, it said "continuing without rules" even when some
  rules had loaded.
- **`cooldown` default documented correctly.** It is 0. The comment in
  `watch()` said it defaulted to `for_ticks`.
- **Missing Lua 5.4 now fails at configure time** with an install hint,
  instead of printing "will use vendored copy from third_party/" (no such
  copy exists) and failing later on a missing `lauxlib.h`.

### CI

- Linux workflow builds both link modes. The `static` leg configures
  with no `-DSTATIC_LINK` flag, so it tests the actual default, and
  asserts the binary is statically linked. Previously every job passed
  `-DSTATIC_LINK=OFF`, so the default was never built.
- **Release binaries are now fully static** on Linux and FreeBSD
  (`-DSTATIC_LINK=ON` in all four release builds, previously `OFF`).
  Each build fails unless `file` reports "statically linked", so a
  dynamic binary can't be published.
- **Release notes are the version's CHANGELOG section**, not the whole
  file. A tag whose version has no `## [X.Y.Z]` section fails the
  release instead of publishing without notes.

### Documentation

- **README rewritten, plus a Ukrainian version (`README.uk.md`).** It
  now covers installation (release binaries, build dependencies,
  services), configuration, the rule API (`watch()` options, built-in
  functions, metric globals, the YAML form), alert channels, the HTTP
  API, signals and supported platforms. Both files ship in the release
  tarballs. The old README's rule example used `action = alert` and a
  `severity` field. That form sends nothing: the action is called with
  no arguments, and `watch()` ignores `severity`. The example now uses
  a working form. See Fixed below for the engine side. A "How it works"
  section (both languages) shows the data path: one daemon per server
  serves its own dashboard, with no central collector. It also shows
  when each level applies, how the dashboard and TUI get samples, and
  that each level has its own ring file (tier 1 = L3 samples, 2 = L2,
  3 = L1; these are not aggregates).

[0.5.0]: https://github.com/click0/budyk/releases/tag/v0.5.0

## [0.4.0] — 2026-05-07

Closes the entire spec §3.3.3 metric set — the `Sample` struct now
covers every block the design ever called out: cpu / mem / swap /
load / disk / net / proc / entropy / self / thermal.

### Added

- **`ProcessStats`** — `proc.{total, running}` from `/proc/loadavg`
  field 4 on Linux, `kern.proc.all` size-only sysctl on FreeBSD.
  `running` stays at 0 on FreeBSD until a `kinfo_proc.ki_stat`
  walk lands; `total` is exact on both. (PR #46)
- **`EntropyStats`** — `entropy.{available_bits, present}` from
  `/proc/sys/kernel/random/entropy_avail` on Linux. FreeBSD has no
  semantically equivalent surface — `present == false` there. The
  SPA hides the row when `present == false`. (PR #47)
- **`SelfStats`** — `self_.{rss_bytes, peak_rss_bytes,
  cpu_user_seconds, cpu_system_seconds}`. Linux pulls current RSS
  from `/proc/self/statm`; both platforms use `getrusage(2)` for
  peak RSS and CPU time. Lets users see the daemon's own
  footprint via `/api/samples` or rule-engine alerts. (PR #48)
- **`ThermalStats`** — `thermal.{max_celsius, sensor_count,
  present}` — hottest sensor reading across `/sys/class/thermal/
  thermal_zone*/temp` on Linux and the `dev.cpu.<N>.temperature`
  sysctl chain on FreeBSD. Soft-fails to `present == false` on
  hosts without ACPI / IPMI passthrough. (PR #49)

### Changed

- **Codec versioned to v6** in four steps:
  - v3 (PR #46) — adds `proc` (8 B). 184 B per sample.
  - v4 (PR #47) — adds `entropy` (8 B). 192 B.
  - v5 (PR #48) — adds `self` (32 B). 224 B.
  - v6 (PR #49) — adds `thermal` (16 B). 240 B.
  Storage record is now `14 header + 240 = 254` bytes. `sample_decode`
  honours every prior version (v1..v5) — historical ring-file
  records remain readable, the missing tail fields read as zero.
- **Lua bindings** gained `proc`, `entropy`, `self_`, and `thermal`
  globals — rule `when()` bodies can now reference any metric in
  the spec.
- **JSON `/api/samples`** + **WebSocket** push gained the four
  matching blocks. The single-page UI (`src/web/spa.cpp`) added
  three new dashboard rows: "Processes", "Entropy" (Linux-only,
  hidden on FreeBSD), "Thermal" (hidden when no sensors), and
  "budyk RSS" for the daemon's own footprint.
- **CI** bumped `cross-platform-actions/action` from v0.32.0 to
  v1.0.0 (latest GA, April 2026). FreeBSD jobs continue to flake
  on the upstream Vagrant Cloud SSH bootstrap (`exit 8`) — that's
  an infra-side issue independent of our code; the bump just keeps
  us on a maintained release. (PR #50)

### Tests

19 ctest suites still cover every code path. The codec, JSON,
Lua-engine, and Linux/FreeBSD collector tests grew assertions
for each new metric block; new backward-compatibility cases
encode-then-patch the version byte to verify v3, v4, v5 records
decode cleanly with the missing tail fields zeroed.

[0.4.0]: https://github.com/click0/budyk/releases/tag/v0.4.0

## [0.3.1] — 2026-04-30

Patch release — paper cuts surfaced while smoke-testing the v0.3.0
release binary end-to-end.

### Fixed

- **`budyk serve`** no longer prints a misleading
  *"rules file '/usr/local/etc/budyk/rules.lua' failed to load"*
  warning on every fresh-install start. The path is now
  `::access(R_OK)`-probed first; the warning fires only when a rules
  file is present **and** `LuaEngine::load_file` fails to parse it.

### Changed

- `config.example.yaml`:
  - Real GitHub URL instead of the `USER/budyk` placeholder.
  - Added the nested `rules.exec.{enabled,allow}` block (PR #24)
    with two realistic allowlist entries.
  - Explicit comment on `web.auth.password_hash`: wrap it in quotes
    because the PHC string contains `$` / `,` / `=`, which YAML's
    flow style treats as separators / map keys.
  - Section dividers so the file scans cleanly when copied into
    `/etc`.
- `docs/budyk.8` dated 2026-04-30; `main.cpp` `version` command and
  `/api/health` JSON both report `0.3.1`.

[0.3.1]: https://github.com/click0/budyk/releases/tag/v0.3.1

## [0.3.0] — 2026-04-29

### Added

- **Live daemon: `budyk serve`** — single-thread main loop wires
  `Config` → platform collectors → `Scheduler` → `TierManager` →
  `HotBuffer` → `LuaEngine`. SIGINT/SIGTERM trigger a graceful
  shutdown; SIGPIPE ignored.
- **`TierManager`** — routes encoded samples by `Sample::level` to
  three on-disk ring buffers (250/150/50 MiB defaults).
  `init()` / `store()` / `close()` / `tier{1,2,3}_count()`.
- **CLI completion**:
  - `budyk hash-password` — interactive (TTY echo-off) or piped
    Argon2id hash, ready for `password_hash:` in `config.yaml`.
  - `budyk suggest-rules` — reads from `tier1.ring` and runs
    `ai::suggest_rules_for_samples()`. Window arg
    (`<N>{s,m,h,d}`), `--config`, `--output`, and `--ai`.
  - `budyk tui` — ncurses dashboard polling `/api/samples` once a
    second. Gauge bars for CPU / Memory / Swap / Load, text panels
    for Disk / Net / Uptime. `q` / ESC to exit.
- **Embedded HTTP/1.1 server** (`src/web/server.{h,cpp}`):
  accept-loop on a worker thread, full header + body parsing
  (`Content-Length` capped at 64 KiB → 413), `extra_headers` on the
  response (Set-Cookie / Cache-Control), `hijack` callback for
  long-lived connections.
- **Endpoints**:
  - `GET  /api/health` — public liveness JSON.
  - `GET  /api/samples` — JSON dump of the hot-buffer.
  - `POST /api/auth/login` — Argon2id verify against
    `cfg.password_hash`, sets `Set-Cookie: budyk_session=...; HttpOnly;
    SameSite=Strict`.
  - `POST /api/auth/logout` — revokes the cookie.
  - `GET  /api/ws` — RFC 6455 WebSocket upgrade. Handshake produces
    `Sec-WebSocket-Accept = base64(SHA1(key + magic))` from a
    pure-C in-tree implementation. Catch-up frame on connect; one
    text frame per collector tick.
- **`SessionStore`** — in-process token table, 24-h TTL default,
  lazy-evicting on `verify()`. Tokens are 32-byte hex from
  `web::auth::new_session_token()`.
- **AI Tier B** — `budyk suggest-rules --ai` calls Anthropic's
  `/v1/messages` via `popen("curl …")`. API key passed in a temp-file
  header bundle so it never lands on `ps`. Default model
  `claude-haiku-4-5-20251001`.
- **Single-page web UI** — self-contained HTML/CSS/JS in
  `src/web/spa.cpp` (one raw-string literal). `GET /` serves it
  verbatim. JS probes `/api/samples`, falls into a login form on 401,
  then opens `/api/ws` and live-updates with a 2 s reconnect backoff.
- **FreeBSD collector suite** — five real implementations replacing
  the ENOSYS stubs:
  - `freebsd/cpu.c`        — `kern.cp_time` deltas + `hw.ncpu`.
  - `freebsd/memory.c`     — `vm.stats.vm.*` for RAM and
    `kvm_getswapinfo` for swap (soft-fail in jails).
  - `freebsd/system.c`     — `kern.boottime` for uptime, `getloadavg(3)`.
  - `freebsd/network.c`    — `getifaddrs(3)` + `AF_LINK` byte
    counters, loopback excluded.
  - `freebsd/disk.c`       — written but not yet enabled (FreeBSD CI
    infra regression in cross-platform-actions, tracked separately).
- **CMake `BUDYK_LINUX` / `BUDYK_FREEBSD` macros** wired through
  `target_compile_definitions(budyk_core PUBLIC ...)` so source files
  can `#ifdef`-dispatch on the configured platform.
- **`tier_manager` + `storage_codec` direct test coverage** (the
  CRC32C path was previously only exercised indirectly through
  `test_ring_file`).

### Changed

- `docs/budyk.8` dated 2026-04-29; `main.cpp` `version` command and
  `/api/health` JSON both report `0.3.0`.
- `tests/CMakeLists.txt` grew six new suites:
  `test_tier_manager`, `test_storage_codec`, `test_freebsd_collector`
  (gated), `test_session`, `test_ws`, `test_http_server`,
  `test_json`, `test_llm_client`. Total ctest count: **19**.

[0.3.0]: https://github.com/click0/budyk/releases/tag/v0.3.0

## [0.2.0] — 2026-04-22

### Added

- **Linux disk throughput** via `/proc/diskstats`: aggregated
  read/write bytes per second across whole block devices only.
  Filters out `loop*`, `ram*`, `zram*`, `dm-*`, `md*`, `fd*`, `sr*`,
  `nbd*` and partitions (`sdX<N>`, `nvme<N>n<M>p<K>`, `mmcblk<N>p<K>`,
  …).
- **Linux network throughput** via `/proc/net/dev`: aggregated
  rx/tx bytes per second across non-loopback interfaces.
- **Sample codec v2** — 176-byte record layout now serialises the
  disk + net aggregates. v1 records (128 B) remain decodable; the
  codec falls back to zeroed disk/net fields for them.
- **Lua bindings for `disk` and `net`** — rule `when()` bodies can
  reference `disk.read_bytes_per_sec`, `disk.write_bytes_per_sec`,
  `disk.device_count`, `net.rx_bytes_per_sec`, `net.tx_bytes_per_sec`,
  `net.interface_count`.
- **AI Tier A rule suggestions** for the four new throughput metrics
  — `disk_read_high`, `disk_write_high`, `net_rx_high`, `net_tx_high`
  — with idle-metric skip, p99-scaled threshold, per-metric MiB/s
  floor, and B/KiB/MiB/GiB pretty-printing in rationale comments.
- **`exec()` rule action** — `fork`/`execvp` helper with a hard
  `timeout_seconds` deadline, `SIGKILL` on overrun, `RLIMIT_CPU` and
  `RLIMIT_AS` caps, and stdio redirected to `/dev/null`. Wired into
  the Lua stdlib as both `exec("/path")` and
  `exec({"/bin/sh", "-c", "..."})`; returns an `{exit_status, signal,
  timed_out, elapsed_seconds, ok, error?}` result table.
- **`exec()` hardening** — three layers of defence against adversarial
  rules: argv[0] must be an absolute path, no `..` path-segment
  traversal, and an optional `LuaEngine::set_exec_allowlist()` that
  restricts argv[0] to an exact match against the configured list.
- **YAML `rules.exec.{enabled,allow}`** block — admins can declare
  the allowlist in `config.yaml`. Legacy `rules.enable_exec` flat key
  still honoured.

### Changed

- `docs/budyk.8` dated 2026-04-22; `main.cpp` `version` command prints
  `budyk 0.2.0`.

[0.2.0]: https://github.com/click0/budyk/releases/tag/v0.2.0

## [0.1.0] — 2026-04-18

First milestone release.

### Added

- 3-level adaptive collector model (L1 heartbeat / L2 watchful / L3 active)
  with anomaly-triggered escalation and client grace period (spec §3.3).
- Tiered ring-buffer storage: 64-byte mmap'd header, `pwrite` records,
  atomically-updated `write_idx`, CRC32C (Castagnoli) per record
  (spec §3.4).
- Pure-math L3→L2/L1 tier aggregator: mean fold for percentages/load,
  last-value for totals (spec §3.5).
- 300-record in-memory hot buffer for WebSocket catch-up; RAM-only, never
  touches disk (spec §3.5.3).
- Embedded Lua 5.4 rule engine (spec §3.6):
  - Sandbox: only `_G` + `math` + `string` + `table` are opened;
    `dofile`, `loadfile`, `load`, `loadstring`, `require` are stripped.
  - `watch(name, opts)` registry with `when`, `action`, `for_ticks`,
    `cooldown` fields.
  - `for_ticks` sustain counter and `cooldown` skip window.
  - `exec()` gated behind the `--enable-exec` flag (recognised but
    fork/timeout not yet implemented).
- AI Tier A suggestions (spec §6):
  - Local `MetricBaseline` statistics — min/max/mean/stddev/p95/p99
    via nearest-rank percentiles.
  - Lua `watch()` generator with rationale comments for `high_cpu`,
    `memory_low`, `swap_pressure`, `load_high`.
- Argon2id password hashing via `libargon2` (OWASP 2024 defaults:
  t=3, m=64 MiB, p=4) and random 32-byte session tokens sourced from
  `/dev/urandom` (spec §3.7.3).
- Linux collector MVP:
  - `/proc/meminfo` → `mem.total` / `mem.available` / swap.
  - `/proc/stat` CPU delta via `budyk_cpu_ctx_c`.
  - `/proc/uptime` + `getloadavg(3)`.
- YAML configuration loader using `libyaml` DOM walk covering
  `collection.*`, `storage.*`, `rules.*`, `web.auth.*` sections
  (spec §4).
- Packaging:
  - FreeBSD port skeleton (`USE_GITHUB`, `DISTVERSIONPREFIX=v`,
    `LIB_DEPENDS` on `libargon2` and `libyaml`, `USE_RC_SUBR`
    with `daemon(8)` wrapper, `pkg-plist`, `pkg-descr`).
  - Hardened `systemd` unit (`PrivateTmp`, `ProtectKernelTunables`,
    `ProtectSystem=strict`, `MemoryDenyWriteExecute`, ...).
  - Multi-stage Alpine-based Dockerfile with dedicated `budyk` user.
- CI: `ubuntu-latest` Linux build + `cross-platform-actions` FreeBSD
  14.2 / 15.0 matrix with weekly cron; lite workflow runs FreeBSD 14.2
  smoke on non-main branches.

### Known limitations

- No HTTP server yet (M5); no WebSocket hub (M6); no TUI (M8).
- `TierManager` ring-file wiring is not yet connected.
- No `/proc/diskstats` or `/proc/net/dev` deltas; FreeBSD sysctl /
  devstat / kvm collectors are scaffolded but not implemented.
- `exec()` action is recognised but fork / timeout is not implemented.
- Signed-artefact release workflow is deferred.

[0.1.0]: https://github.com/click0/budyk/releases/tag/v0.1.0
