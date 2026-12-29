# CLAUDE.md — project context for Claude Code

## What is this project?

budyk (Ukrainian "будик" — alarm clock) is a lightweight, self-contained server
monitoring daemon for FreeBSD and Linux. Single static binary, no external
dependencies at runtime, no database. BSD-3-Clause license.

## The spec and this file

The design is in `docs/budyk-spec-en.md` (Ukrainian: `docs/budyk-spec-uk.md`,
same section numbers): the adaptive L1/L2/L3 model (§3.4.1), the hot buffer
(§3.4.2), irregular density in the rings (§3.4.3), the `collection:` config
(§3.4.4), the ring format (§3.5), the Lua rules: syntax, sandbox, pipeline,
nil skips a tick (§3.6), AI suggestions (§3.7), the resource figures (§5).
Read it there; this file does not repeat it.

The spec was written before the code. §3.1–§3.3, §3.5 and §3.6.3 now
describe the code as built (marked "as implemented"); where the spec and
the code still differ, the code wins and this file says how.

## Architecture: beyond the spec

- **Language and build:** C++17 + plain C collectors, CMake 3.22+, static by
  default (`STATIC_LINK=ON`); spec §3.3 items 1, 7, 8. The static
  builds — FreeBSD's (the cross sysroot, CI's and the release's VMs) and
  Linux's (CI's static job, the release) — take libyaml, Lua and Argon2
  from click0/budyk-static-deps: static archives built from pinned
  sources, laid out as FreeBSD's packages, each pinned by SHA-256 in
  `cmake/static-deps.sh` (a new release there means new hashes here),
  found through `CMAKE_PREFIX_PATH` or the sysroot's `usr/local`;
  `tests/check_static_deps.sh` fails a configure that took any of the
  three from elsewhere. The shared, sanitizer and analysis builds take
  the distribution's (FreeBSD's packages). libyaml is one target
  (`budyk_yaml`) for its users; a static build that still finds no
  `libyaml.a` (FreeBSD's package has none since 0.2.7, its port
  `--disable-static`), or `-DBUNDLED_LIBYAML=ON`, builds libyaml 0.2.7
  from its release source, pinned by SHA-256, without budyk's warnings
  (`cmake/libyaml.cmake`; the configure step downloads it,
  `-DFETCHCONTENT_SOURCE_DIR_LIBYAML` takes an unpacked copy).
- **Collection:** besides L1/L2/L3, custom levels (name, interval, priority,
  Lua `when` condition, hold); each level reads its own `MetricSet`
  (`collection.<level>.metrics`: minimal / standard / full or a list;
  `collect_one()` runs only those collectors). `Sample::groups` says what a
  sample has; a rate's first read in a row is a baseline, not in `groups`
  (`Sample::baseline`). Rules skip what their sample lacks
  (`lua_bindings.cpp`: the proxies raise, the engine skips).
- **Metrics:** fixed totals in `Sample` (persisted); per-entity detail
  (`budyk_detail_c`: each core, disk, interface, filesystem, and the top
  processes from the tracker in `src/collector/detail.c`) collected by
  the same C collectors through their `_ex` variants, served live (the
  `"detail"` block of a WebSocket frame and of `/api/samples`, the rules'
  `cpu.cores` / `disk.devices` / `net.interfaces` / `fs.mounts` /
  `proc.top`) and kept in the detail rings (Storage below,
  `/api/detail`). JSON strings are made valid UTF-8
  (`json_escape`): process names and mount points are anyone's bytes.
  The disk and network totals are each device's own delta summed
  (`budyk_counted_add()`): a device that comes or goes moves nothing.
  A 32-bit kernel's device counters (`/proc/net/dev`, diskstats' I/Os
  and sectors: 2^32 sectors) wrap at 2^32; one that went from the upper
  half below the modulus to the lower half went round
  (`budyk_counter_moved()`), on a kernel uname(2) says is 32-bit only
  (`budyk_linux_counter_wrap()`): on a 64-bit one a counter that went
  back was made again, and reading it as a wrap gave a spike of up to
  4 GiB. diskstats' io_ticks, 32-bit on every kernel, is left as it was.
  The network totals count only the devices' interfaces (Linux: one
  with `/sys/class/net/<if>/device`, not enslaved to another device as
  an SR-IOV VF is; FreeBSD: Ethernet or 802.11 and its driver, which a
  rename leaves, not a cloner's, `budyk_freebsd_iface_physical()`), or
  every one when there is none (budyk in a container): a veth's,
  bridge's or epair's traffic crosses a device too.
  The lists hold `BUDYK_MAX_ENTITIES` (256) of each, the totals follow
  `BUDYK_MAX_COUNTED` (1024) devices of each kind; past either,
  `collect_one()` logs it once (`CollectContext::cut`).
  The `cgroup` group is the cgroup budyk runs in (in a container, the
  container's; `src/collector/linux/cgroup.c`): found from
  `/proc/self/cgroup` and `mountinfo`, a controller mounted as v1 read
  there (a hybrid host's unified root has the whole host's cpu.stat),
  else in v2; each limit the lowest of its own and its parents' up to
  the mount point (v1's memory: `hierarchical_memory_limit`) and no more
  than the host's `mem.total` / `cpu.count`, which is why it runs after
  them. `mem` and `cpu` stay the host's: the compose file runs budyk as
  the host's monitor (`pid: host`), where a limit on its own container
  is not the host's. FreeBSD has none (present = false).
  The `zfs` group is the ARC, the L2ARC, the pools' health and the
  datasets' I/O (`src/collector/zfs_common.c`, `linux/zfs.c`,
  `freebsd/zfs.c`): Linux reads `/proc/spl/kstat/zfs` (arcstats; a pool
  is a directory with a `state`, its datasets' objset kstats beside it),
  FreeBSD `kstat.zfs.misc.arcstats.*`, each pool's
  `kstat.zfs.<pool>.misc.state`, a raw kstat hidden from `sysctl -a`
  (CTLFLAG_SKIP) and found by walking the OIDs with
  `CTL_SYSCTL_NEXTNOSKIP`, and its `dataset.objset-0x<id>` nodes; the
  kernel writes each dot of a node's name as `%25`
  (`sysctl_escape_name()`), turned back into the pool's name
  (`budyk_zfs_sysctl_unescape()`). The arcstats fields both platforms read
  are one table (`budyk_zfs_arc_fields()`). No ZFS loaded is present = false; the
  ARC's first read and a read after its counters went back (the
  module loaded anew) are a baseline, and the `zfs.pools` list (each
  pool and its state, by name) goes with its group. A dataset with an
  objset kstat (mounted, a volume, a mounted snapshot) has its logical
  I/O there (`budyk_zfs_objset_line()`: `dataset_name`, a string, may
  have blanks): its rates are the change since the last read of its key
  (the pool's name and the objset's number, `budyk_zfs_dataset_key()`;
  the previous counters double-buffered in the zfs context, on the
  heap), the totals what each moved, so a dataset new or mounted anew
  (its counters back at 0) moves nothing; the counters are kept
  whenever the group is read, so the `zfs.datasets` list (by name) is a
  baseline only when the group is.
  The `jails` group is FreeBSD's jails and what their processes use
  (`src/collector/jails_common.c`, `freebsd/jails.c`; Linux:
  present = false): `jail_get(2)` walked by `lastjid` (a dying jail left
  out, `vnet` asked only where `kern.features.vimage` says the kernel
  has it), `kern.proc.proc`'s processes by `ki_jid`. A jail's CPU % is
  the change in each of its processes' `ki_runtime` since the last read
  (by pid and start; one started since counts whole), of the host's
  CPUs, in a context of its own (`budyk_jails_ctx_c`, on the heap);
  the first read is a baseline and the `jails.list` list (by jid) goes
  with its group. A budyk not root where other users' or jails'
  processes are hidden gets -EACCES, as the process group does.
  Each jail's RACCT (`budyk_jail_c::has_racct`, `racct[]`,
  `racct_limit[]`: 11 resources, `budyk_racct_name()` in
  `core/sample.cpp`, which is why `budyk_collector` links `budyk_core`)
  is its usage from `rctl_get_racct(2)` (`jail:<name>:`, a name with a
  `:` skipped) and its limits from one `rctl_get_rules(2)` of every
  jail's (`jail:`: the kernel walks every process for it), the lowest
  amount of the jail's own rules that enforce (`log`, `devctl` and a
  `/process` rule are no limit; none is `BUDYK_RACCT_NO_LIMIT`, Lua's
  `math.huge`), parsed by `budyk_racct_parse_usage()` and
  `budyk_racct_apply_rules()` (`fuzz_racct`). RACCT off (ENOSYS,
  `kern.racct.enable`, a loader tunable) or budyk not root (EPERM)
  leaves every jail without it, the group as it was, and is logged once
  (`budyk_jails_ctx_c::racct_errno`, `CollectContext::jails_racct`); CI
  reboots 15.x's VMs with it on, 14.5's has it off. The detail row
  appends it (an older row has none); its fold is the rates' mean, the
  amounts' most, the last limits.
  A VNET jail's traffic (`has_net`, four rates; per jail only, no total)
  is its own network stack's counters, which only a process attached to
  the jail reads (`jail_attach(2)`, root, no way back):
  `src/collector/freebsd/jail_net.c`, a helper process (Threads and I/O
  below). `budyk_freebsd_net_sum()` sums the links
  (`budyk_freebsd_iface_jail_link()`: a device's, an epair's, an
  ngeth's; with none, all but the loopback) and hashes their indexes
  and epochs; `budyk_jails_net_apply()` makes the rates between two
  reads by jid, none across a changed hash, a counter gone back, a
  failed read or ticks without the list
  (`budyk_jails_net_forget()`). A jail on the host's stack has none.
  The detail row has it after RACCT. Why none is logged once per change
  (`log_jails_net()`: EPERM not root, which the rc.d service's default
  user is; ESRCH no helper left).
  The `gpu` group is the NVIDIA GPUs (`collection.gpu`, off by default;
  off is present = false): `nvidia-smi --query-gpu=BUDYK_GPU_QUERY
  --format=csv,noheader,nounits` (a static binary cannot load NVML),
  a line per card, parsed by `budyk_gpu_line()` (`src/collector/gpu.c`;
  the name last, as it may hold a comma; a value a card does not report
  is words, left out of `budyk_gpu_c::found`: nil in Lua, null in JSON,
  no series), summed by `budyk_gpus_add()`. `GpuReader`
  (`src/daemon/gpu_reader.*`, Threads and I/O below) runs it;
  `collect_one()` takes its last reading: `Waiting` is a baseline,
  `Failed` leaves the group out (the reader logs why itself). A card is
  named by its index (`gpu.devices[0]`, `/api/detail?kind=gpus&name=0`).
  The `zpool` group is the pools' space and their vdevs' state, I/O and
  errors (`collection.zpool`, off by default; `src/daemon/zpool_reader.*`),
  in no kstat and no sysctl, read as the GPUs are: `zpool list`, then
  `zpool get kZpoolVdevProperties <pool> all-vdevs` for each pool (one
  before OpenZFS 2.2 refuses the properties: the pools have their space
  alone, `Outcome::warning`). The total of pools is `count`: `pools` is
  the list, as `vdevs` is. The kernel sums a mirror's or a raidz's
  counters up anew at each `zpool` run, not atomically, so only the
  leaves' are read, by guid, and the rest summed here
  (`zpool_vdev_rates()`), a dRAID's distributed spare left out;
  `asize`, not `size`, is what `allocated` is of. `parent` is the
  kernel's name (`raidz-0` for `raidz1-0`: `kernel_name()`), and a
  `replacing-N` or `spare-N`, a cache device and an idle spare have no
  properties: a disk in one goes under the outermost vdev. The first
  run, and the first after ticks that did not read the group, is a
  baseline (`Outcome::baseline`: the next run within 2 s). A vdev's name
  is `pool/vdev` (`tank/sda`; a path too long keeps its end).
  The datasets' space comes in the same run, after the pools
  (`Job::read_datasets()`: `zfs list -H -p -t filesystem,volume -o
  kZfsListColumns`, `zfs_parse_list()`; `collection.zpool.datasets`,
  `zfs_path`): the list is `zpool.datasets` to the rules, but
  `dataset_space` in the JSON and `/api/detail` (`datasets` there is the
  `zfs` group's I/O), `DetailKind::Space`, `budyk_detail_c::spaces`. A
  `zfs` that fails is a warning: the pools stay, the totals
  (`ZpoolStats::datasets_read` false) are null, nil, no series, and
  `kDetailSpaces` is left out of `collected`; one that took longer than
  the run may is not run again for 10 minutes.
  A collector that fails leaves its groups out of the sample (logged when
  it starts failing), and a tick that reads nothing makes the next read
  a baseline. Filesystems are read from `/proc/self/mountinfo`, read-only
  by the filesystem's own options (systemd's ProtectSystem=strict makes
  every mount look read-only); a mount point budyk cannot reach (EACCES
  as the service user) is counted in `budyk_fs_c::unreadable` and logged
  when the count changes; a filesystem hidden under another mount on the
  same point is left out, and every mount under it (Linux: by the mount
  tree, ids and parents, not the lines' order; the second read looks
  each line's verdict up by mount id; FreeBSD too:
  `budyk_freebsd_mount_hidden()`, or `statfs()` of the point asked the
  covering NFS server every tick). In a container, `collection.host_root`
  (`serve --host-root`; the compose file mounts the host's / at /host)
  makes them the host's: `<host_root>/proc/1/mountinfo`, each point's
  `statvfs()` under the root, named as the host names it
  (`budyk_linux_set_host_root()`; serve checks the table is there, and
  says why when not, FreeBSD's included).
  `/proc` mounted `hidepid` leaves the process group out (pid 1
  unreadable means the rest are hidden), and so do FreeBSD's
  `security.bsd.see_other_uids` / `see_other_gids` at 0 and
  mac_seeotheruids for a budyk not root. A disk the kernel hides (an
  NVMe multipath path, `nvme0c0n1`), a DSA switch port (its `iflink`
  another interface's), a filesystem automounted on autofs and the
  network-like types (virtiofs, ocfs2, gfs2, ...) are left out of the
  totals; drivetemp's sensors are not read. FreeBSD's kernel processes
  (P_SYSTEM) count as sleeping whatever their state, as Linux's kernel
  threads do (`budyk_freebsd_proc_counted_state()`). A core taken
  offline or back makes the CPU group's read a baseline
  (`budyk_cpu_ctx_c::baseline`: the aggregate counts an offline core's
  idle by another counter). A temperature of 127 °C or more, -60 °C or
  less is no reading (`budyk_celsius_plausible()`, both platforms), and
  the clock is synchronised only with a maximum error under 16 s
  (`budyk_ntp_synced()`: FreeBSD's kernel never says otherwise). The rates are
  changes over the wall-clock interval between reads: a tick across a
  clock step (the wall and the monotonic clock disagree by over a second,
  `CollectContext::mono_now_ns`) is a baseline for the rate groups.
- **Storage:** one ring file per level, records in a codec of our own. A
  new ring's header goes in with `pwrite` before it is mapped (a store
  through the mapping into the sparse file's hole is SIGBUS on a full
  disk); a ring of the right size with an all-zero header is made anew; a
  store that fails is logged once with its reason, per ring until that
  ring stores again (`TierManager::store_error()`). A ring is opened as a
  regular file of one name, no symbolic link (`RingFile`: root running
  serve or `fsck --repair` on the service's data_dir wrote through
  whatever budyk's user had put there), and the temp files of a
  write-then-rename are made anew (`open_fresh_private()`). The folds of
  spec §3.4.1 are `TierAggregator`, called from `TierManager::store()`
  while a level faster than the ring's collects (L3 or a custom level
  into the L2 and L1 rings, L2 into the L1 ring): one L2 record per L2
  interval, one L1 record per L1 interval, flagged `folded`;
  `query_all()` (`/api/range?level=all`) shows
  each stretch once, at the finest level still on disk (a folded record
  is dropped only where a finer ring reaches back to its window's
  start). A ring is in
  write order, which a clock step back or a power loss (a previous lap's
  records under the write index) can leave out of time order: a `query()`
  walks newest-first from the record `until` names (a binary search) and
  looks past a stretch of older records (`kDisorderLookback`, 1024)
  before it stops. The header keeps the newest step back
  (`RingFile::step_back_index()`, +36: kept by `append()`, found among
  the newest 1024 records on open); while it is in the ring, the walk
  starts at the newest record instead. `query_all()`'s binary searches
  do not look at it. A search steps forward past records that do not
  read; a reader keeps the long stretches of them for as long as its
  query lasts (`ReadGaps`, both stores), so that a damaged stretch is
  read once, not at every step of every search (`query_all()` makes one
  for each folded record). A conversion
  of an older ring copies the record a crash left unindexed too.
  The per-entity history is `DetailStore` (`src/storage/detail_*`, spec
  §3.5): `tier2-detail.ring` (tier 0x42) and `tier3-detail.ring` (0x43),
  `storage.tier2_detail_max_mb` / `tier3_detail_max_mb` (0: not opened),
  1024-byte records of rows (kind, length, body; a tick takes as many
  records as it needs, all with its timestamp, so equal timestamps are
  in order there: `count_unindexed()` and the reader allow them). An L2
  or L1 tick stores the lists it collected (L1's `standard`: none, so an
  idle host writes nothing); finer ticks are folded by
  `DetailAggregator` (means, the fullest filesystem and dataset, a pool's and a
  vdev's worst state, a jail's means and most processes, the top processes by mean
  CPU and largest RSS), driven in `DetailStore::store()` as
  `TierManager::store()` drives its folds, right after it in the tick;
  raw L3 lists are not kept. `/api/detail` (kind, name percent-decoded,
  level L2 / L1 / all) keeps to some 10 000 rows: the newest tick's rows
  cap the ticks asked for, and wider ticks before it are halved.
  `suggest-rules` reads the rings read-only
  (`DetailStore::open_read_only()`) for a rule per disk
  (`compute_disk_busy()`, `suggest_rules_for_disks()`).
- **Web:** hand-written HTTP/1.1 + WebSocket (RFC 6455) server in `src/web`;
  a request's head is read by `http_take_head()` (`src/web/http_parse.h`),
  apart from the socket, so a fuzz target reaches it; the SPA is a string
  literal in `src/web/spa.cpp`. `GET /metrics` is the Prometheus text
  format, or OpenMetrics 1.0.0 where the Accept header asks for it
  (`metrics_format()`; the samples are the same lines in both: `Out`
  writes only the families' headers and `# EOF` otherwise)
  (`src/web/prometheus.cpp`) of `MetricsSnapshot`: each group's
  and list's newest reading (`copy_groups()`, the top processes left
  out), updated by the tick under the hot buffer's lock and copied for
  a scrape, which collects nothing, wakes nothing and is no client.
  `budyk_last_read_timestamp_seconds` says when each was read; one not
  read for twice the slowest level's interval is left out
  (`metrics_max_age_ns()`). A scraper sends `web.metrics.token_file`'s
  token (`bearer_matches()`, constant time), read once at start (16
  bytes at least, or serve stops); without one, /metrics is open where
  the API is and refused with a password on; a session is let in.
  `/api/suggest` is the dashboard's rule suggestions (spec §3.7.2,
  Tier A only): `RuleSuggester` (`src/daemon/suggester.*`) runs
  `<self_exe> suggest-rules --config <config's full path> --window W
  --json` as a child on a Worker of its own (one run at a time, nice
  10, 2 minutes, killed on shutdown; `self_exe_path()`,
  `src/util/self_exe.*`: none found, no route), its output in unnamed
  temp files, and passes the JSON on as it is; POST from the page's
  own origin only. The page
  offers each rule to accept or reject and the accepted ones to copy or
  download: nothing is written to the rules file.
- **TUI:** ncurses; polls `/api/samples` once a second.
- **Capability mode (FreeBSD, `src/util/sandbox.*`):** `fsck`,
  `suggest-rules` and `tui` read what comes from outside in capsicum's
  capability mode. Each opens what it needs first, limits it
  (`sandbox_limit_dir()`: the data_dir to reading its files, writing
  them for `fsck --repair`; `sandbox_limit_stdio()`: no TIOCSTI;
  `sandbox_limit_write()`, `sandbox_limit_dir_create()`: the
  `--output` that is there, or its directory), and enters it
  (`sandbox_enter()`, the time zone and strerror()'s catalogue read
  first); a failure there is said and exits. The rings are then reached
  through the data_dir's descriptor (`RingFile::open_read_only_at()`,
  `open_existing_at()`: no O_CREAT, `check_ring_at()`,
  `DetailStore::open_read_only_at()`); `suggest-rules --ai` enters only
  once the reply is in (curl is a program), and writes its `--output`
  as before: made or emptied only when the rules are written. The TUI
  makes its screen first (`newterm()`, then `endwin()` until it is
  drawn) and its connections through `Connector` (`src/tui/connector.*`):
  a helper forked before, which connects to the one address and hands
  each socket over (SCM_RIGHTS). The daemon is not in it: its
  collectors read sysctls, jails and mount points by name. On Linux
  every call is 0 and does nothing (`sandbox_supported()`).
- **Alerts:** every alert is logged, queued by `LuaEngine::raise_alert()`
  for the serve loop (WebSocket frame `{"alerts":[...]}`, the last 100 for
  `/api/alerts`) and sent to ntfy / Discord / Telegram / SMTP / Twilio /
  Slack / a webhook / PagerDuty through `curl(1)` from a worker thread
  (a URL, token or routing key in 0600 files, never in curl's argv). The
  webhook's `host` and PagerDuty's `source` are `AlertDispatcher::set_host()`'s,
  gethostname() at start; Slack's text has `&`, `<`, `>` escaped
  (`slack_escape()`: a `<!channel>` in a process name).
- **Rules (on top of spec §3.6):** `cooldown` defaults to `for_ticks`
  ticks; `when()` returning nothing is false (nil skips, as in §3.6.5);
  `action` may be a list (`{ alert, escalate, exec(...) }`); `exec()` in the
  rules file itself returns the command as an action instead of running it
  (`LuaEngine::loading()`). `exec()` is in the binary with `ENABLE_EXEC`
  (on by default, `BUDYK_EXEC_BUILT`); `-DENABLE_EXEC=OFF` leaves a stub
  that raises `kExecNotBuilt` whatever the config says, and serve says so
  at start when `--enable-exec` or `rules.exec.enabled` asks for it. The
  alert senders' curl runs either way (`exec_command()` stays).

## Threads and I/O (how it actually runs)

There is no event-loop library (no libuv, kqueue or epoll). The daemon is:

- **Main thread:** the collector tick: collect → store → hot buffer → Lua
  rules → WebSocket broadcast → sleep until the next tick: the interval
  from the tick's start, not from its end (`sleep_left_ms()`). The
  sleep is a `poll()` on a wake pipe and the file watcher's descriptor,
  so an escalation (a client connecting, a rule calling `escalate()`)
  or a watched file's change cuts it short, though to no less than 250
  ms after the tick (`kMinWakeGapMs`: a rate over a few ms is noise).
  A SIGHUP is
  applied inside the sleep, which goes on. The new rules file is loaded
  into a scratch engine first, and one that does not load leaves the
  rules as they were. In on-demand mode a tick whose level is L1 or L2
  only sleeps, and nothing is stored; such an idle tick still reads the
  watched files and runs the rules on them, and re-selects the level
  after they ran (an `escalate()` there collects at once). The
  scheduler's timers are on the samples' wall clock: a step back is
  seen by `Scheduler::tick()`, a step forward (the wall interval over a
  second longer than the monotonic one) by the loop, which calls
  `clock_stepped_forward()`.
- **HTTP thread:** one blocking accept-handle-close loop. Every connection
  is bounded by `HttpServer::set_io_timeout_ms` (5 s) so a stalled client
  cannot hold it for longer: the request by that (one that has sent
  nothing at all by `kFirstByteMs`, 1 s), the response by that plus its
  size at `set_min_send_rate` (256 KiB/s), so a slow reader is cut off;
  connections queue behind the one served (the listen backlog is 64),
  and `stop()` shuts the served one down. An accept() that fails
  (EMFILE, ECONNABORTED) is retried, logged once, never the end of the
  loop. A WebSocket upgrade hands the fd to the hub: same origin only
  (Origin against Host / X-Forwarded-Host), at most
  `WebSocketHub::kMaxClients` (64); the login too, with a JSON body. On
  loopback, every request's Host must be one of budyk's names (an
  address, localhost, the hostname, `web.allowed_hosts`), or 403: DNS
  rebinding (`own_host()` in `router.cpp`); with a password on, the
  login's alone. The session cookie is named per budyk
  (`session_cookie_name()`: the hostname and the port), and the
  sessions file carries a fingerprint of the password hash
  (`SessionStore::set_credential()`): a password change drops them.
- **WebSocket hub:** client fds are non-blocking. A client is added with
  its catch-up frame (the newest `kCatchupSamples`, 300, of the hot
  buffer), made under the hub's lock as the client is registered, so a
  tick broadcast meanwhile reaches it; the frame is sent as the socket
  takes it, the HTTP thread waiting for the socket within the bounds a
  response has (`flush_owed()`), what is left past them owed to the
  ticks. `broadcast()` sends
  what each client's socket takes and keeps the rest for the next call
  (`WebSocketHub::kMaxBacklog`, 1 MiB, behind: dropped); `service()`,
  called by the main thread once per tick, sends what is owed, reads at
  most `kServiceReadBudget` (4 KiB) from each client, answers pings,
  honours close frames and drops clients that hung up; with auth on,
  `drop_sessions()` then closes (1008) every client whose session ended
  (logout, expiry). A vanished client releases L3 on the next tick.
  The hub writes to a client once a tick, so its socket gets a send
  buffer of two ticks' alerts frames on the upgrade
  (`WebSocketHub::size_send_buffer()`, `kSendBuffer`, 512 KiB): FreeBSD's
  32 KiB, which its autosizing leaves for a peer with a small window,
  took a fraction of a tick's 256 KiB, and a client that read all it
  was sent fell behind until it was dropped. A client dropped for
  anything but its own close or an ended session is logged with why
  (`log_drop()`).
- **Worker threads** (`src/rules/worker.*`): one for alerts, one for
  `exec()`. Bounded FIFO of 256 jobs, started on first use, cancelled on
  shutdown after a grace period. Both survive a SIGHUP rules reload.
  A third, `suggest` (one job), runs the dashboard's rule suggestions.
- **The program readers** (`ProgramReader`, `src/daemon/program_reader.*`:
  `GpuReader`'s and `ZpoolReader`'s, each only with its `collection`
  section on and a level that reads the group): a thread each, which runs
  the program (`nvidia-smi`; `zpool`, then `zfs`), 20 s a run at most, through
  `exec_command()`, its output taken off a pipe as it comes
  (`ExecOptions::on_wait`). Before each sleep the loop tells it
  when the next tick that reads the group is (`expect()`, 0 for none);
  the run starts 1.5 times the last one's length and 0.25 s before that,
  no sooner than `interval` after the last began, 60 s after one that
  failed. A tick takes the last reading, one older than two intervals
  (and 2 s and a run) being none, and never waits. Its state is a
  `shared_ptr` the thread holds too: a child no signal ends (a driver
  that hangs, a pool whose disks are gone) leaves the thread behind when `stop()`'s grace is over,
  not budyk.
- **Children:** `exec_command()` forks with `/dev/null` stdio, a new
  process group, rlimits, a timeout, a cancel flag and a minimal
  environment (PATH, HOME, LANG, LC_*, TZ, TMPDIR, the proxy and the CA
  variables: nothing else of the daemon's reaches an `exec()` command or
  curl). `ExecOptions` gives a child of budyk's own (the rule
  suggestions) its stdout and stderr to the caller's descriptors, no
  RLIMIT_AS (a year's rings; a sanitizer's shadow memory) and a higher
  nice value. An inline
  `exec()` (`wait = true`) on the main thread is
  cancelled by the stop flag (`LuaEngine::set_stop_flag`), and the
  tick runs no further rule once it is set. Every descriptor the daemon
  opens is close-on-exec; `tests/smoke/serve.sh` checks that.
- **The jail traffic helper (FreeBSD, root, VIMAGE):** `serve` forks it
  (`start_jail_traffic()`, pdfork(2)) before `config_load()`, so it holds
  no secret, and before any thread; `stop_jail_traffic()` ends it when no
  level reads `jails.list`. The tick sends it the VNET jails' jids over a
  socketpair and waits 100 ms at most for the counters; a later reply is
  the next tick's, and one that took longer than that has the next read
  asked at once. For each jail it forks a child (1 s, then SIGKILL; at
  most 16 left behind) which sets PROC_TRACE_CTL_DISABLE, so that the
  jail's root cannot trace it, attaches, sums and exits: nothing of
  budyk's stays in a jail (one left there would keep a removed jail
  dying). The process descriptors end them all with budyk, SIGKILL
  included (`tests/smoke/jails.sh`).
- **Shared state:** the hot buffer under a mutex; the ring files via
  `pread`/`pwrite` plus the write index, an atomic in `RingFile` (`widx_`)
  that the writer also copies into the mmap'd header after each `pwrite`
  (the header's field is not 8-byte aligned: an atomic there is SIGBUS on
  arm64); the hub and the session store under their own mutexes.

## Directory structure

```
src/core/          — Sample struct, codec, metric_set, json_text, endian.h, clock.h
                     (C++, no I/O)
src/util/          — shared helpers that need I/O or a library: the data_dir
                     lock (dir_lock), private temp files (tmpfile), libyaml
                     DOM lookups (yaml_dom), capability mode (sandbox), the
                     running program's path (self_exe)
src/collector/     — platform metric collection (plain C)
  freebsd/         — sysctl, devstat, kvm, getifaddrs
  linux/           — /proc, /sys parsers
src/scheduler/     — L1↔L2↔L3 (+ custom levels) tick scheduler, anomaly detection
src/hot_buffer/    — in-memory ring for WS catch-up (RAM-only)
src/storage/       — ring files (mmap header, pwrite, CRC32C), TierManager,
                     TierAggregator (the L2/L1 folds), ring_check (fsck and
                     the start-up recovery of unindexed records), DetailStore
                     (the per-entity history: detail_codec, detail_aggregator)
src/rules/         — Lua 5.4 engine, sandbox, bindings, alerts, exec, freeze, Worker;
                     lua_pattern.c: Lua's own string patterns, step-counted (MIT)
src/security/      — file watcher (inotify / kqueue) feeding the `files` Lua global
src/ai/            — rule suggestions (Tier A: local stats; Tier B: LLM via curl)
src/web/           — HTTP + WebSocket server, auth (Argon2id), sessions, login
                     throttle, JSON, embedded SPA, the Prometheus text (prometheus)
src/tui/           — ncurses terminal UI; its connection helper (connector)
src/config/        — YAML config loader (libyaml)
src/daemon/        — the daemon: serve.cpp (loop, signals, reload, shutdown),
                     router.cpp (HTTP routes behind RouterDeps, testable without
                     a socket), collect.cpp (C collectors → Sample),
                     suggester.cpp (the dashboard's suggest-rules child),
                     program_reader.cpp (a thread that runs a program for a
                     group), gpu_reader.cpp and zpool_reader.cpp (nvidia-smi,
                     zpool and zfs on it)
src/cli/           — the one-shot commands: hash-password, suggest-rules,
                     watch-files, tui, fsck (fsck.cpp)
src/main.cpp       — dispatch only
tests/unit/        — one assert()-based executable per module (ctest)
tests/smoke/       — daemon-level scripts, one per line in the commands below
tests/fuzz/        — libFuzzer targets (fuzz_*.cpp) for what budyk reads from
                     outside, their seeds in corpus/ (ctest runs each once),
                     run.sh to fuzz them
addons/            — FreeBSD port + rc.d (files/budyk.in; test-port.sh builds,
                     installs and starts it), systemd unit, Docker; the .deb
                     and .rpm (addons/linux/mkpkg.sh, test-packages.sh)
cmake/toolchains/  — cross-compiling for FreeBSD on Linux: freebsd-sysroot.sh
                     (base.txz + budyk-static-deps, checked), freebsd-{amd64,aarch64}.cmake
                     (clang 18 first, 21 when there is no 18:
                     BUDYK_FREEBSD_CLANG_VERSIONS; cmake/platform.cmake warns
                     when the sysroot's libc++ does not support the clang)
cmake/static-deps.sh — the budyk-static-deps archive of a target, SHA-256 pinned
cmake/docs.cmake   — the `docs` target: Doxygen over the headers in src/
cmake/libyaml.cmake — libyaml from its pinned source, for a static build
                     with no libyaml.a
docs/              — spec (en/uk), man page
```

## Build and test commands

```sh
cmake -B build                           # Release unless -DCMAKE_BUILD_TYPE says otherwise;
                                         # the platform is CMAKE_SYSTEM_NAME (host or toolchain),
                                         # -DBUDYK_PLATFORM=linux|freebsd only checks it matches
cmake --build build -j
ctest --test-dir build                   # unit tests
tests/smoke/serve.sh build/src/budyk     # HTTP, WS, SIGHUP, close-on-exec (fds watched 3 s),
                                         # /api/suggest's child on the daemon's rings, the
                                         # alerts sent to a webhook, Slack and PagerDuty stand-in
tests/smoke/crash.sh build/src/budyk     # SIGKILL + restart, at most one record lost
tests/smoke/warm_grace.sh build/src/budyk  # hot buffer emptied after warm_grace
tests/smoke/escalate.sh build/src/budyk  # a sustained anomaly escalates L2 to L3
tests/smoke/fsck.sh build/src/budyk      # fsck, recovery after a crash, the data_dir lock,
                                         # queries with most of a ring lost
tests/smoke/upgrade.sh build/src/budyk OLD/budyk  # rings of an older release converted;
                                         # of the same record format (OLD = build/src/budyk)
                                         # used as they are
tests/smoke/modes.sh build/src/budyk     # metric sets per level, always / on-demand
tests/smoke/auth.sh build/src/budyk      # login, the WebSocket ends with its session,
                                         # a cross-origin WebSocket refused
tests/smoke/exec.sh build/src/budyk [off]  # a rule's exec() by the config and --enable-exec;
                                         # off: a -DENABLE_EXEC=OFF build says so, runs nothing
tests/smoke/host_root.sh build/src/budyk # collection.host_root, --host-root over it: a
                                         # fixture root's filesystems, or why not (FreeBSD)
tests/smoke/detail.sh build/src/budyk    # the detail rings: folds, /api/detail, SIGKILL,
                                         # SIGTERM's flush, fsck, idle and off
tests/smoke/resources.sh build/src/budyk # spec §5 items 2-6: RSS, CPU, disk, L1 -> L3,
                                         # catch-up, binary size (release builds; ~2 min)
tests/smoke/crosscheck.sh build/src/budyk  # readings against free, swapinfo, uptime, ps,
                                         # ss / netstat, df, /sys or ifconfig, kern.disks,
                                         # a busy loop and a 64 MB write
tests/smoke/swap_devices.sh build/src/budyk  # FreeBSD, root or sudo: 17 swap devices
                                         # against swapinfo
tests/smoke/net_totals.sh build/src/budyk    # root or sudo: a ping flood over a veth into
                                         # a netns (FreeBSD: an epair renamed as jib names
                                         # it, into a VNET jail) left out of the totals
tests/smoke/cgroup.sh build/src/budyk    # root or sudo: budyk in a cgroup of 256 MiB and
                                         # 1.5 CPUs (v2 or v1), two busy loops, an OOM
                                         # kill; FreeBSD: present false
tests/smoke/zfs.sh build/src/budyk       # root or sudo and ZFS: a mirror of two files
                                         # named budyk.t<pid> against zpool(8), DEGRADED
                                         # with a file offline, a rule's alert, exported;
                                         # a dataset's 32 MiB written and read against
                                         # its objset kstat, a rule's alert, its history;
                                         # the zpool group against zpool list and get, a
                                         # file overwritten and scrubbed for its errors;
                                         # zpool.datasets against zfs list
tests/smoke/jails.sh build/src/budyk     # FreeBSD, root or sudo: two jails (one VNET)
                                         # against jls(8) and ps(1), a busy loop's CPU,
                                         # a rule's alert, the history; RACCT: why none,
                                         # or (on) rctl(8)'s rules and usage as root; the
                                         # VNET one's traffic (a ping flood) against its
                                         # netstat(1), the helper's end with budyk;
                                         # Linux: present false
tests/smoke/gpu.sh build/src/budyk       # collection.gpu against a stand-in nvidia-smi: its
                                         # values everywhere, the ticks on time, a driver
                                         # gone, one that hangs, off and unread
tests/smoke/zpool.sh build/src/budyk     # collection.zpool against a stand-in zpool and zfs:
                                         # values, rates, history, no vdev properties, zfs's
                                         # failure and zpool's, no datasets
tests/smoke/metrics.sh build/src/budyk   # /metrics: the format Prometheus reads, against
                                         # the API, and OpenMetrics with the same series;
                                         # scrapes leave an idle budyk at L1;
                                         # the token with a password, too short a token
tests/smoke/cli.sh build/src/budyk       # suggest-rules on the L1 / L2 rings, --json, its
                                         # write errors and --window; the TUI against a silent
                                         # daemon, behind an idle client, a slow reply
tests/check_whitespace.sh                # trailing blanks, tabs, CR, final newline
cmake/static-deps.sh linux-amd64 DEPS    # the release's static libyaml, Lua, Argon2
                                         # (FreeBSD: host); then -DCMAKE_PREFIX_PATH=DEPS,
tests/check_static_deps.sh build DEPS    # and check the configure took them
cmake --build build --target docs        # API reference (Doxygen), any warning fails it
cmake -B build-asan -DSTATIC_LINK=OFF -DENABLE_SANITIZERS=ON   # as CI: ASan + UBSan
cmake -B build-tsan -DSTATIC_LINK=OFF -DENABLE_TSAN=ON         # as CI: ThreadSanitizer
cmake -B build-fuzz -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
      -DSTATIC_LINK=OFF -DENABLE_FUZZING=ON  # as CI: libFuzzer, ASan + UBSan (libclang-rt-dev)
tests/fuzz/run.sh build-fuzz 60 fuzz-out # each target 60 s from its seeds (CI: 30 s);
                                         # a failing input in fuzz-out/
cmake/toolchains/freebsd-sysroot.sh 14.5 amd64 SYSROOT   # then, on Linux, with clang-18
                                         # (or 21; .github/scripts/apt-install-llvm.sh):
cmake -B build-fbsd --toolchain cmake/toolchains/freebsd-amd64.cmake -DFREEBSD_SYSROOT=SYSROOT
```

CI is `linux-build.yml` (Linux builds, the .deb and .rpm, ASan + UBSan and
TSan with the smoke scripts, the fuzz targets, cppcheck, clang-tidy, Doxygen, whitespace,
Docker, coverage, the FreeBSD cross builds and an emulated arm64 FreeBSD)
and `freebsd-build.yml` (14.5, 15.1 and 15.2: the port and the static
configuration, the smoke scripts, the port installed and started); each
file's header says what it runs. Everything must be green before a merge.
The FreeBSD releases there (14.5, 15.1 and 15.2: CI and the release's
files; the cross sysroot is 14.5's, budyk-static-deps' targets are built
on 14.5 and 15.1) are the oldest supported 14.x and the supported 15.x:
when one nears its end of life (FreeBSD's security page lists the dates;
15.1's is 31 March 2027, 14.5's 30 June 2027, 15.2's 30 September 2027),
move them all on, budyk-static-deps first, before its `base.txz` leaves
download.freebsd.org. A release added or dropped changes the number of
the release's files too (`release.yml`'s `checksums` job counts them). The
VMs are cross-platform-actions': a new FreeBSD needs a version of the
action that has its image.
The gates a local build does not show:

- `-DENABLE_WERROR=ON`: `-Wall -Wextra -Wshadow -Wconversion
  -Wsign-conversion` on every target, plus `-Wcast-align=strict` with GCC.
  A new implicit sign or width change, or a cast to a more strictly aligned
  pointer, fails the build.
- Line coverage of `core/` and `storage/` at least 85%
  (`tests/coverage_report.py`).
- The static builds held to the spec §5 figures (`tests/smoke/resources.sh`).

## Coding conventions

- SPDX license header in every file
- In a header, the comment that documents a declaration is Doxygen's:
  `///` above it, `///<` after a member on its line (`/** */`, `/**< */` in
  the C header `sample_c.h`), a file's own description under `/// @file`.
  Comments in `.c`/`.cpp` files and inside function bodies stay `//`. Put
  `<placeholders>`, `\n` and the like in backticks: Doxygen otherwise reads
  them as HTML tags and commands, and its warnings fail CI.
- No exceptions, no RTTI, collectors plain C (spec §3.3 items 1, 7). Lua
  raises errors with `luaL_error` (a longjmp): never hold a C++ object with
  a destructor across a call that may raise — see the pattern in
  `src/rules/lua_stdlib.cpp`.
- Errors via return codes. Two conventions exist today: `-errno` (collectors,
  file watcher, freeze, state files) and small negative ordinals (ring file,
  tier manager, HTTP server, exec, alerts, TUI client). The ordinal modules
  keep the reason alongside the code: `RingFile::describe(rc)` +
  `last_errno()`, `TierManager::last_error()`, `HttpServer::describe(rc)` +
  `last_errno()`, `config_load(..., &error)`. New code uses `-errno`. Every
  operator-facing message says what failed and includes `strerror`; never
  print a bare `rc=-3`.
- **Never block the collector tick.** No network I/O, no waiting on a child,
  no blocking send from the main thread: post the work to a `Worker` or use
  non-blocking I/O. Per-tick allocation of small strings and vectors is
  tolerated; unbounded growth is not.
- Numbers from a user (command line, config, rules) go through
  `parse_int_full()` (`src/core/parse_int.h`): whole string, in range, or
  an error that names the value. No `atoi()`; clang-tidy (`cert-err34-c`)
  rejects it outside the collectors. In the config, durations take a unit
  or none (`apply_seconds`: 300, 300s, 5m, 1h, 1d), booleans any case
  (`True`), a list one string too, and a value that does not read is
  reported under its full name with the default kept. A new key goes in
  `kRootKeys` and its sections in `config.cpp` as well: one it does not
  list is reported as unknown (a typo used to be ignored without a
  word); `test_config` loads `config.example.yaml` and expects silence.
- A FreeBSD kernel struct read by sysctl may be longer on the kernel
  budyk runs on than in the headers it was built with (the release's
  14.5 files, amd64 and aarch64, on 15.x): a counters' struct goes through
  `budyk_freebsd_read_stats()`, which takes any length with the fields
  read, not `sysctlbyname()` into the struct (ENOMEM). CI runs
  `test_freebsd_collector` built for 14.5 on 15.x.
- Every descriptor is close-on-exec, short-lived ones too: `fopen(path,
  "re")` / `"we"`, `O_CLOEXEC`, `SOCK_CLOEXEC`, `mkostemp(..., O_CLOEXEC)`
  (worker threads fork while the main thread has a file open).
- Other programs run through `exec_command()` with an argv, never a shell
  (`system`/`popen` are rejected by `cert-env33-c`); secrets go in 0600
  temp files from `write_private_tmp()`, not on the command line.
- Platform branching only through `#ifdef BUDYK_FREEBSD` / `#ifdef BUDYK_LINUX`
- Tests are `assert()`-based and built with `-UNDEBUG`, one
  `budyk_add_test()` line each in `tests/CMakeLists.txt`. New behaviour
  gets a unit test; a change in the daemon's behaviour gets a check in
  `tests/smoke/` too. When a test guards a fix, break the fix on purpose once
  and confirm the test fails — and confirm the broken build actually
  compiled under `-Werror`, or the old binary runs and the check proves
  nothing. A parser of what comes from outside (a request, a frame, a
  file under `/proc`, the config, a rules file, Lua or YAML, a ring, a
  state file in the data_dir, the LLM's reply) has a fuzz target in
  `tests/fuzz/`; an input a fuzzer found goes in the target's `corpus/`
  once fixed, with a unit test of the fix.
- Squash-merge; after the merge, confirm the tree on `main` is identical to
  the commit that was tested.

## Key design decisions (where the code goes past the spec)

1. Lua sandbox (spec §3.6.3) as built: the sample tables are read-only
   proxies, created once and updated in place
   (`src/rules/lua_bindings.cpp`), bound in a protected call with raw sets
   (a failed bind skips the tick's rules; nothing after a failed call may
   allocate on the Lua heap outside one). Instead of a time limit, every
   call into Lua is limited to `rules.limits.instructions` (default
   1 000 000) and the engine to `rules.limits.memory_mb` (default 16);
   only work the count cannot see (a comparison of long strings, one VM
   instruction) meets a time limit, the thread's CPU time, 1 us an
   instruction of the limit and 1 s at least, ten times that in a
   sanitizer build (`BUDYK_SANITIZED`: its allocator is instrumented)
   (`LuaEngine::cpu_limit_ns()`; the hook's interval shrinks while
   instructions are slow, to some 0.5 ms of CPU, and grows back to 1000
   when they are not).
   Library work in C is charged to the instruction limit too
   (`LuaEngine::charge()`): `src/rules/lua_pattern.c` is Lua 5.4.7's
   own pattern matcher (MIT, kept as Lua writes it, the changes marked
   "budyk") with a step count, `table.move` and `table.concat`,
   `insert`, `remove`, `sort` by what they visit (`sort` with no
   comparator compares strings in C, so its elements' bytes are charged
   too), `print()` and
   `alert()` by the bytes they write and `collectgarbage()` by the heap
   it walks
   ("stop" and the tuning options are refused), past the limit the hook
   raises on every instruction (no `pcall` carries on), `xpcall` runs
   its handler after the call and `setmetatable` refuses `__gc` (Lua
   runs both with hooks off). A rules file is loaded as text only (Lua
   does not verify bytecode; `string.dump` is gone with it). What
   leaves the Lua heap is bounded too: an alert's name and message are
   cut (`kMaxAlertNameBytes`, `kMaxAlertMessageBytes`), `exec()`'s
   arguments together to 64 KiB, and `files` is a read-only proxy as
   the sample tables are; what a rule assigns of the globals the bind
   sets (the sample tables, `files`, `uptime_seconds`) is set back
   once the rule ran and is its error (`budyk_lua_restore_bound()`
   against the bind's snapshot; a file-scope assignment fails the
   load). `exec()` is gated by `--enable-exec` or
   `rules.exec.enabled` plus an allowlist, and is in the binary only
   with `ENABLE_EXEC`. A runaway rule gets an
   error, not the daemon. The reload's check of a new rules file runs
   in a probe engine (`LuaEngine::set_probe()`), which knows the level
   names and whose `alert()` and `freeze()` do nothing.
2. The hot buffer (spec §3.4.2) is emptied once no client has been
   connected, and no fast level (L3, a custom level: an escalation's
   burst) has run, for `hot_buffer.warm_grace` (`WarmGrace`); the sleep
   is capped at the time left to that, no lower than `kMinWakeGapMs`
   (`WarmGrace::cap_sleep_ms()`).
3. Storage records (spec §3.4.3, §3.5) also carry a flags byte (bit 0:
   folded); `write_idx` is advanced only after the `pwrite`. A codec
   version only appends fields; a ring of smaller (older) records is
   converted on start (`convert_ring()`, tests/smoke/upgrade.sh against
   v0.6.4, v0.7.0, v0.8.12, v0.8.17, v0.8.18, v0.8.20, v0.8.22 and v0.8.23, and against the
   build itself: rings of the same record format are used as they are;
   codec v17, 1038-byte records, since the datasets' space). On start
   `TierManager::init()` also counts in a record that reached its slot but
   not the index (`count_unindexed()`), so a daemon crash loses no stored
   record (`tests/smoke/crash.sh`, `fsck.sh`). `budyk serve` holds an
   flock on `<data_dir>/budyk.lock`, a plain file with one name (a link
   is refused: root ran `fsck --repair` on it): one daemon per data_dir. A fold
   window ends after its interval, when the level drops to the ring's
   own, or on shutdown — a SIGKILL loses the open windows, not the raw
   samples.
4. `exec()` is asynchronous: it returns `{ queued = true }` and the outcome
   is logged. `exec(cmd, { timeout = s, wait = true })` is the inline form,
   capped at 60 s.
5. Failed logins are throttled per client address (429 + `Retry-After`);
   no password hash is computed for a throttled attempt.
6. The version string comes from `project(VERSION)` only (`BUDYK_VERSION`).

## Release procedure

1. Bump the version in `project(budyk VERSION x.y.z)` in `CMakeLists.txt`,
   the `.TH` line of `docs/budyk.8` (date too) and `DISTVERSION` in
   `addons/freebsd/Makefile`.
2. In `CHANGELOG.md`, `[Unreleased]` becomes `[x.y.z] — YYYY-MM-DD` with a
   summary paragraph, the tag link goes at the bottom, and a new empty
   `[Unreleased]` opens. That section is the release notes.
3. Open the PR, start a `release.yml` dry run from its branch, no `tag`
   (`gh api -X POST repos/click0/budyk/actions/workflows/release.yml/dispatches
   -f ref=BRANCH`), and merge when it and every check are green.
4. The session publishes. Once `main`'s head is the merged release commit
   and its tree the one tested (the release is cut from the head: nothing
   may be merged in between), it runs `release.yml` on `main` with `tag`:

   ```sh
   gh api -X POST repos/click0/budyk/actions/workflows/release.yml/dispatches \
     -f ref=main -f 'inputs[tag]=vx.y.z'
   ```

   The workflow checks that `CMakeLists.txt` and `CHANGELOG.md` are at that
   version and that the tag is new, builds, and creates the tag on the
   commit it built and the release: the CHANGELOG section as the body, the
   24 files, about 10 minutes later. The release's author is
   github-actions[bot]; a tag made with the workflow's token starts no run
   of its own. Every release up to 0.8.9 was published by hand
   (**Releases → Draft a new release**, tag created on publish, target
   `main`, body empty): that still works, its tag push runs the same build,
   and it is the way back if the publish job fails. The other ways in and
   what to do when the publish job gets a 403 are in the header of
   `release.yml`.
5. Verify the published release: tag → commit, the body, 24 assets,
   checksums, `file` on every binary, `budyk version`, and the smoke scripts
   against the published Linux binary.

## Known gaps against the spec

- The per-entity history keeps no raw L3 ticks (each L2 interval's are
  folded into one), and none at all while only L1 at its default
  `standard` set collects: a stretch is there at the finest of L2 and
  L1 that read its lists.
- The GPUs are NVIDIA's only, read through `nvidia-smi` and tested
  against a stand-in that prints its documented output: neither CI nor
  the development machine has a GPU. The Docker image cannot run it
  (glibc's, on Alpine).
- FreeBSD 13, among the spec's targets, is neither built nor tested: its
  last release, 13.5, reached its end of life on 30 April 2026.
- A 32-bit FreeBSD kernel (i386, armv7) counts `struct icmpstat`'s
  `u_long` fields in pairs, a `uint64_t` for each 8 bytes: the ICMP
  messages in and out are off by `icps_oldicmp`, the errors not sent
  about an ICMP error (`budyk_freebsd_icmp_totals()`).

### Kept on purpose for later milestones (do not remove as dead code)

- `src/core/metric_source.h`, `src/collector/collector.h`
  (`MetricSource`, `create_collector()`): the collector interface, unused.
  Per-level metric sets did not need it: `collect_one()` calls the C
  collectors directly and leaves out those the level's `MetricSet` does
  not ask for.
