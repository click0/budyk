#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# The zfs group against ZFS's own tools. A pool of two files, mirrored,
# named with a dot in it (budyk.t<pid>: FreeBSD's kernel writes it %25 in
# the pool's sysctl node, and the collector reads it back as the dot):
#   - every imported pool is in zfs.pools with zpool(8)'s health, and the
#     counts are theirs; the ARC's limits are the kernel's;
#   - with one file offline the pool is DEGRADED, pools_unhealthy counts
#     it, and a rule on zfs.pools["budyk.t<pid>"] raises its alert; the
#     pool's history (/api/detail, the L3 ticks folded per L2 interval)
#     has it DEGRADED;
#   - online again, it is ONLINE again, in its history too; exported, it
#     is gone;
#   - a dataset of it, mounted, written 32 MiB and read back: the zfs
#     group's I/O totals, summed over the samples, are what the kernel's
#     objset kstats counted (the dataset's at least, every dataset's at
#     most), zfs.datasets has it among zfs list's, its count is the
#     kernel's, a rule on zfs.datasets["budyk.t<pid>/fs"] raises its
#     alert, and the dataset's L2 history has the write;
#   - the zpool group (collection.zpool), budyk not root where the script
#     is not: zpool.pools has every pool's space as zpool list has it, and
#     zpool.vdevs the mirror and its two files (OpenZFS 2.2 and later) with
#     zpool get's sizes; the 32 MiB went to both files; a file offline is
#     OFFLINE there, in its history too; one overwritten and scrubbed has
#     the checksum errors zpool says it has;
#   - zpool.datasets is zfs list's, number for number: a dataset with a
#     blank in its name and a quota, whose snapshot holds a deleted file,
#     and a volume; a rule on it raises its alert, its history has it.
# Needs root or sudo without a password, and ZFS: Linux's zfsutils-linux
# and zfs module, FreeBSD's zfs.ko (loaded if it is not); anywhere else
# it says so and passes.
#
#   tests/smoke/zfs.sh path/to/budyk [port]

set -eu
BIN=${1:?usage: zfs.sh path/to/budyk [port]}
PORT=${2:-18780}
PATH=$PATH:/sbin:/usr/sbin

skip() { echo "zfs smoke test: skipped ($1)"; exit 0; }
OS=$(uname -s)
[ "$OS" = Linux ] || [ "$OS" = FreeBSD ] || skip "not Linux or FreeBSD"
SUDO=
if [ "$(id -u)" -ne 0 ]; then
    if command -v sudo > /dev/null && sudo -n true 2> /dev/null; then SUDO=sudo; else skip "needs root or sudo"; fi
fi
command -v zpool > /dev/null || skip "needs zpool(8)"
if [ "$OS" = Linux ]; then
    [ -e /proc/spl/kstat/zfs/arcstats ] || $SUDO modprobe zfs 2> /dev/null || skip "no zfs module"
    i=0
    until [ -e /proc/spl/kstat/zfs/arcstats ]; do
        i=$((i + 1))
        [ "$i" -lt 50 ] || skip "the zfs module has no arcstats"
        sleep 0.1
    done
    # budyk, not root here, runs zpool(8), and OpenZFS's udev rule opens
    # /dev/zfs to every user. A module loaded in the second its package
    # was unpacked is there before udevd has read the rule (it looks for
    # new ones every 3 s): /dev/zfs stayed root's alone, until the rule is
    # applied to it once more.
    if ! { [ -r /dev/zfs ] && [ -w /dev/zfs ]; }; then
        ls -l /dev/zfs
        $SUDO udevadm trigger --action=change --settle /dev/zfs || true
    fi
    ls -l /dev/zfs
else
    kldstat -q -m zfs || $SUDO kldload zfs 2> /dev/null || skip "cannot load zfs.ko"
fi

# The pool's files on a disk, not a tmpfs.
DIR=$(mktemp -d /var/tmp/budyk_pool.XXXXXX)
POOL=budyk.t$$
PID=
MADE=
cleanup() {
    # The daemon's end first: its SIGTERM flush writes into $DIR, and an
    # rm -rf beside it found the directory not empty (exit 1 after OK).
    if [ -n "$PID" ]; then kill "$PID" 2> /dev/null || true; wait "$PID" 2> /dev/null || true; fi
    if [ -n "$MADE" ]; then $SUDO zpool destroy -f "$POOL" 2> /dev/null || true; fi
    rm -rf "$DIR"
}
trap cleanup EXIT

truncate -s 128M "$DIR/a" "$DIR/b"
$SUDO zpool create -f -m none "$POOL" mirror "$DIR/a" "$DIR/b"
MADE=1

cat > "$DIR/rules.lua" <<EOF
watch('pool_degraded', { cooldown = 1000, action = alert, when = function()
  local p = zfs.pools['$POOL']
  return p ~= nil and p.state == 'DEGRADED' and not p.online and zfs.pools_unhealthy > 0
end })
watch('dataset_busy', { cooldown = 1000, action = alert, when = function()
  local d = zfs.datasets['$POOL/fs']
  return d ~= nil and d.write_bytes_per_sec > 1048576
end })
watch('snapshots', { cooldown = 1000, action = alert, when = function()
  local d = zpool.datasets['$POOL/my space']
  return d ~= nil and d.quota == 16777216 and d.used_by_snapshots >= 4194304 and d.used_percent > 20
end })
EOF
cat > "$DIR/config.yaml" <<EOF
data_dir: $DIR/data
listen: 127.0.0.1
port: $PORT
collection:
  mode: always
  zpool: { enabled: true, interval: 1 }
  l2: { interval: 2 }
  l3: { interval: 1 }
rules:
  path: $DIR/rules.lua
EOF
"$BIN" serve --config "$DIR/config.yaml" > "$DIR/log" 2>&1 &
PID=$!
i=0
until curl -s -o /dev/null "http://127.0.0.1:$PORT/api/health"; do
    i=$((i + 1))
    [ "$i" -lt 50 ] || { echo "daemon did not start"; cat "$DIR/log"; exit 1; }
    sleep 0.1
done

# pools: what zpool(8) says, as "name<TAB>health" lines.
pools() { $SUDO zpool list -H -o name,health; }
# check STATE: the newest sample read after now has the pool in STATE
# (or "gone"), and the rest as zpool(8) and the kernel have them.
check() {
    pools > "$DIR/zpool"
    python3 - "$PORT" "$POOL" "$DIR/zpool" "$1" "$OS" <<'EOF'
import json, subprocess, sys, time, urllib.request

port, pool, zpool_file, want, system = sys.argv[1:6]
zpool = dict(l.split("\t", 1) for l in open(zpool_file).read().splitlines() if "\t" in l)

def kernel_arc(name):
    if system == "Linux":
        for line in open("/proc/spl/kstat/zfs/arcstats"):
            f = line.split()
            if len(f) == 3 and f[0] == name:
                return int(f[2])
        return None
    out = subprocess.run(["sysctl", "-n", "kstat.zfs.misc.arcstats." + name],
                         capture_output=True, text=True).stdout.strip()
    return int(out) if out else None

start = time.time()
last = None
while time.time() - start < 15:
    d = json.loads(urllib.request.urlopen("http://127.0.0.1:%s/api/samples" % port, timeout=5).read())
    s, det = d["samples"][-1], d.get("detail", {})
    if s["ts"] / 1e9 > start + 0.5 and "zfs" in s["groups"] and \
            "zfs.pools" in det.get("collected", []):
        z = s["zfs"]
        got = {p["name"]: p["state"] for p in det.get("pools", [])}
        last = (z, got)
        mine = got.get(pool)
        if mine == want or (want == "gone" and mine is None):
            break
    time.sleep(0.3)
else:
    print("FAIL: no sample with %s %s in 15 s; the last: %s" % (pool, want, last))
    sys.exit(1)

z, got = last
fail = False
def ok(cond, what):
    global fail
    print(("ok   " if cond else "FAIL: ") + what)
    fail = fail or not cond

ok(z["present"], "zfs.present")
ok(got == zpool, "zfs.pools %s = zpool list's %s" % (got, zpool))
bad = sum(1 for h in zpool.values() if h != "ONLINE")
ok(z["pools"] == len(zpool) and z["pools_unhealthy"] == bad,
   "zfs.pools %d, pools_unhealthy %d = zpool list's %d, %d" %
   (z["pools"], z["pools_unhealthy"], len(zpool), bad))
for field, name in (("arc_max", "c_max"), ("arc_min", "c_min")):
    k = kernel_arc(name)
    ok(k is not None and z[field] == k, "zfs.%s %d = arcstats' %s %s" % (field, z[field], name, k))
ok(z["arc_size"] > 0 and 0 <= z["arc_hit_percent"] <= 100,
   "zfs.arc_size %d, arc_hit_percent %.1f" % (z["arc_size"], z["arc_hit_percent"]))
# The sizes move between budyk's read and this one: within half of the
# kernel's. The errors are a count, and the same.
for field, name in (("arc_data_size", "data_size"), ("arc_metadata_size", "metadata_size")):
    k = kernel_arc(name)
    ok(k is not None and abs(z[field] - k) <= k / 2 + (8 << 20),
       "zfs.%s %d, arcstats' %s %s" % (field, z[field], name, k))
held, plain = kernel_arc("compressed_size"), kernel_arc("uncompressed_size")
ratio = plain / held if held else 1.0
ok(abs(z["arc_compress_ratio"] - ratio) <= ratio / 4,
   "zfs.arc_compress_ratio %.2f, arcstats' sizes give %.2f" % (z["arc_compress_ratio"], ratio))
ok(0 <= z["arc_demand_hit_percent"] <= 100 and
   z["arc_demand_hits_per_sec"] <= z["arc_hits_per_sec"] + 0.01 and z["arc_throttles_per_sec"] >= 0,
   "zfs.arc_demand_hit_percent %.1f, %.1f of %.1f hits/s" %
   (z["arc_demand_hit_percent"], z["arc_demand_hits_per_sec"], z["arc_hits_per_sec"]))
errors = sum(kernel_arc(n) or 0 for n in ("l2_writes_error", "l2_cksum_bad", "l2_io_error"))
ok(z["l2_errors"] == errors, "zfs.l2_errors %d = arcstats' %d" % (z["l2_errors"], errors))
sys.exit(1 if fail else 0)
EOF
}

# vdevs WHAT: the zpool group against zpool(8)'s own answers, once a
# sample read after now has it so:
#   sizes     the pools' space, the mirror and its files
#   offline   the file b OFFLINE, one disk of the pool not ONLINE
#   errors    b's checksum errors, some
VDEVS=
if zpool get -H -p -o value state "$POOL" mirror-0 > /dev/null 2>&1; then VDEVS=1; fi
vdevs() {
    python3 - "$PORT" "$POOL" "$DIR" "$1" "$VDEVS" <<'EOF' && return 0
import json, subprocess, sys, time, urllib.parse, urllib.request

port, pool, top, what, vdevs = sys.argv[1:6]
a, b = "%s/%s/a" % (pool, top), "%s/%s/b" % (pool, top)

def out(*cmd):
    return subprocess.run(cmd, capture_output=True, text=True).stdout.rstrip("\n")

def get(vdev, prop):
    v = out("zpool", "get", "-H", "-p", "-o", "value", prop, pool, vdev)
    return int(v) if v.isdigit() else v

def fetch(path):
    return json.loads(urllib.request.urlopen("http://127.0.0.1:%s%s" % (port, path), timeout=5).read())

def look():
    # (what is wrong, or nothing; what is right)
    d = fetch("/api/samples?last=1")
    s, det = d["samples"][-1], d.get("detail", {})
    if s["ts"] / 1e9 < start + 1 or "zpool" not in s["groups"]:
        return "no reading of zpool's yet", ""
    z = s["zpool"]
    pools = {p["name"]: p for p in det["zpools"]}
    if what == "sizes":
        want = {}
        for line in out("zpool", "list", "-H", "-p", "-o", "name,size,allocated,free,fragmentation,health").split("\n"):
            f = line.split("\t")
            want[f[0]] = f[1:]
        if sorted(pools) != sorted(want) or z["count"] != len(want):
            return "zpool.pools %s, zpool list's %s" % (sorted(pools), sorted(want)), ""
        for n, f in want.items():
            p = pools[n]
            # The space moves with every transaction group: within 1% of the pool.
            if p["size"] != int(f[0]) or abs(p["allocated"] - int(f[1])) > int(f[0]) / 100 or \
                    p["allocated"] + p["free"] != p["size"] or p["state"] != f[4] or \
                    (f[3].isdigit() and abs(p["fragmentation_percent"] - int(f[3])) > 5):
                return "zpool.pools has %s, zpool list %s" % (p, f), ""
        if z["size"] != sum(int(f[0]) for f in want.values()):
            return "zpool.size %d is not the pools' summed" % z["size"], ""
    if not vdevs:
        return "", "zpool.pools has zpool list's space (OpenZFS before 2.2: no vdevs)"
    v = {x["name"]: x for x in det["vdevs"] if x["name"].startswith(pool + "/")}
    if sorted(v) != sorted([pool + "/mirror-0", a, b]):
        return "the vdevs are %s" % sorted(v), ""
    p = pools[pool]
    if what == "sizes":
        m = v[pool + "/mirror-0"]
        bad = [x["name"] for x in v.values() if x["state"] != "ONLINE" or
               x["size"] != get(x["name"][len(pool) + 1:], "asize")]
        if bad or m["leaf"] or m["depth"] != 0 or not v[a]["leaf"] or v[a]["depth"] != 1 or v[a]["allocated"] is not None:
            return "not as zpool get has them: %s" % list(v.values()), ""
        if abs(m["allocated"] - get("mirror-0", "allocated")) > m["size"] / 100 or p["disks"] != 2 or p["disks_unhealthy"]:
            return "the mirror %s, the pool %s" % (m, p), ""
        return "", "zpool.pools has zpool list's space, zpool.vdevs the mirror and its files with zpool get's sizes"
    if what == "offline":
        if v[b]["state"] != "OFFLINE" or v[a]["state"] != "ONLINE" or p["state"] != "DEGRADED" or \
                p["disks_unhealthy"] != 1 or z["disks_unhealthy"] < 1:
            return "the files are %s and %s, the pool %s" % (v[a]["state"], v[b]["state"], p), ""
        h = fetch("/api/detail?level=L2&kind=vdevs&name=%s" % urllib.parse.quote(b, safe=""))
        if not any(t.get("folded") and [x["state"] for x in t["vdevs"]] == ["OFFLINE"] for t in h["ticks"]):
            return "no folded L2 tick has it OFFLINE", ""
        return "", "the file taken offline is OFFLINE in zpool.vdevs and in its L2 history, disks_unhealthy 1"
    said, mirror = get(top + "/b", "checksum_errors"), get("mirror-0", "checksum_errors")
    if not said or v[b]["checksum_errors"] != said or v[a]["checksum_errors"] != 0 or p["errors"] != said + mirror:
        return "zpool says %s, budyk %d, the pool's %s" % (said, v[b]["checksum_errors"], p["errors"]), ""
    return "", "the overwritten file has zpool's %d checksum errors, the pool errors %d" % (said, p["errors"])

start = time.time()
while True:
    wrong, right = look()
    if not wrong:
        print("ok   " + right)
        sys.exit(0)
    if time.time() - start > 20:
        print("FAIL: %s, after 20 s: %s" % (what, wrong))
        sys.exit(1)
    time.sleep(0.5)
EOF
    echo "budyk's log:"
    tail -n 30 "$DIR/log"
    exit 1
}

echo "== $POOL created"
check ONLINE
vdevs sizes

# The datasets' I/O: a file system of the pool mounted under $DIR, 32 MiB
# written and read back (from the ARC: a logical read is what the kstat
# counts), against the kernel's counters before and after.
echo "== $POOL/fs written and read"
$SUDO zfs create -o mountpoint="$DIR/mnt" "$POOL/fs"
$SUDO zfs list -H -o name -t all > "$DIR/zfs_list"
python3 - "$PORT" "$POOL" "$DIR" "$OS" "$SUDO" <<'EOF'
import json, re, subprocess, sys, time, urllib.parse, urllib.request

port, pool, top, system, sudo = sys.argv[1:6]
mine = pool + "/fs"
names = set(open(top + "/zfs_list").read().split("\n")) - {""}

def kernel():
    # Each dataset's counters: {name: {field: value}}, from the objset
    # kstats (Linux: a file each; FreeBSD: sysctl nodes, the pool's dots
    # written %25).
    out = {}
    if system == "Linux":
        import glob
        for path in glob.glob("/proc/spl/kstat/zfs/*/objset-0x*"):
            f = {}
            for line in open(path):
                parts = line.rstrip("\n").split(None, 2)
                if len(parts) == 3 and parts[0] in ("dataset_name", "reads", "nread", "writes", "nwritten"):
                    f[parts[0]] = parts[2] if parts[0] == "dataset_name" else int(parts[2])
            if "dataset_name" in f:
                out[f.pop("dataset_name")] = f
        return out
    text = subprocess.run(["sysctl", "kstat.zfs"], capture_output=True, text=True).stdout
    nodes = {}
    for line in text.splitlines():
        m = re.match(r"(kstat\.zfs\..*\.dataset\.objset-0x[0-9a-fA-F]+)\.(\w+): (.*)$", line)
        if m:
            nodes.setdefault(m.group(1), {})[m.group(2)] = m.group(3)
    for f in nodes.values():
        if "dataset_name" in f:
            out[f["dataset_name"]] = {k: int(f[k]) for k in ("reads", "nread", "writes", "nwritten") if k in f}
    return out

def samples():
    return json.loads(urllib.request.urlopen("http://127.0.0.1:%s/api/samples" % port, timeout=5).read())

def run(cmd):
    subprocess.run(([sudo] if sudo else []) + cmd, check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL)

fail = False
def ok(cond, what):
    global fail
    print(("ok   " if cond else "FAIL: ") + what)
    fail = fail or not cond

def window(t0, t1, field):
    # The rate integrated over the samples read in (t0, t1 + 1.5 s]: each
    # is a rate since the zfs group's read before it, so rate times the
    # interval is what moved in it.
    got, moved, prev = samples()["samples"], 0.0, None
    for s in got:
        if "zfs" not in s["groups"]:
            continue
        ts = s["ts"] / 1e9
        if prev is not None and ts > t0 and ts <= t1 + 1.5:
            moved += s["zfs"][field] * (ts - prev)
        prev = ts
    return moved

# The collector has the new dataset's counters (its first read moves
# nothing) before the I/O starts.
start = time.time()
while mine not in [x["name"] for x in samples().get("detail", {}).get("datasets", [])]:
    if time.time() - start > 15:
        print("FAIL: %s not in zfs.datasets in 15 s" % mine)
        sys.exit(1)
    time.sleep(0.3)

MiB = 1 << 20
for what, field, cmd, count in (
        ("written", "write_bytes_per_sec",
         ["dd", "if=/dev/zero", "of=%s/mnt/f" % top, "bs=1048576", "count=32"], "nwritten"),
        ("read", "read_bytes_per_sec",
         ["dd", "if=%s/mnt/f" % top, "of=/dev/null", "bs=1048576"], "nread")):
    k0, t0 = kernel(), time.time()
    time.sleep(1.5)                       # a sample after t0 before the I/O
    run(cmd)
    time.sleep(3)                         # and two after it
    k1, t1 = kernel(), time.time()
    time.sleep(2)                         # the sample that covers t1
    ok(mine in k0 and mine in k1, "%s has an objset kstat" % mine)
    if fail:
        break
    own = k1[mine][count] - k0[mine][count]
    every = sum(v.get(count, 0) - k0.get(n, {}).get(count, 0) for n, v in k1.items())
    moved = window(t0, t1, field)
    ok(own >= 32 * MiB if what == "written" else own > 0,
       "the kernel counted %d bytes %s of %s" % (own, what, mine))
    ok(0.95 * own <= moved <= 1.05 * every + 4 * MiB,
       "zfs.%s summed over the samples: %d bytes, between %s's %d and every dataset's %d"
       % (field, moved, mine, own, every))

d = samples()
det, z = d.get("detail", {}), d["samples"][-1]["zfs"]
listed = [x["name"] for x in det.get("datasets", [])]
k = kernel()
ok("zfs.datasets" in det.get("collected", []), "zfs.datasets collected")
ok(mine in listed, "%s in zfs.datasets %s" % (mine, listed))
ok(set(listed) <= names, "zfs.datasets' names are zfs list's")
ok(z["datasets"] == len(k), "zfs.datasets %d = the kernel's objset kstats %d" % (z["datasets"], len(k)))
ok(listed == sorted(listed), "zfs.datasets by name")

# The history: a folded L2 tick of the dataset with the write in it.
url = "http://127.0.0.1:%s/api/detail?level=L2&kind=datasets&name=%s" % (
    port, urllib.parse.quote(mine, safe=""))
h = json.loads(urllib.request.urlopen(url, timeout=5).read())
seen = [x for t in h["ticks"] if t.get("folded") for x in t["datasets"]]
ok(seen and all(x["name"] == mine for x in seen) and
   max(x["write_bytes_per_sec"] for x in seen) > MiB,
   "the dataset's L2 history has the write (%d folded ticks)" % len(seen))
sys.exit(1 if fail else 0)
EOF
# The write went to both files of the mirror, once the pool's transaction
# group is out: the disks' I/O, summed over the samples, against what
# zpool counted for each file. A sample may take a reading twice (one in a
# second at most, and so many ticks), or miss a short one: within half and
# twice.
if [ -n "$VDEVS" ]; then
    echo "== the disks' I/O"
    python3 - "$PORT" "$POOL" "$DIR" "$SUDO" <<'EOF'
import json, subprocess, sys, time, urllib.request

port, pool, top, sudo = sys.argv[1:5]

def written():
    # The two files' write_bytes, as zpool has them: one asked for at a
    # time, as OpenZFS 2.2's `zpool get` reads past its list of several.
    return [int(subprocess.run(["zpool", "get", "-H", "-p", "-o", "value", "write_bytes", pool, top + f],
                               capture_output=True, text=True, check=True).stdout) for f in ("/a", "/b")]

def run(*cmd):
    subprocess.run(([sudo] if sudo else []) + list(cmd), check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL)

MiB = 1 << 20
run("zpool", "sync", pool)
time.sleep(2.5)
k0, t0 = written(), time.time()
run("dd", "if=/dev/urandom", "of=%s/mnt/g" % top, "bs=1048576", "count=32")
run("zpool", "sync", pool)
k1 = written()
time.sleep(4)
d = json.loads(urllib.request.urlopen("http://127.0.0.1:%s/api/samples" % port, timeout=5).read())
moved, prev = 0.0, None
for s in d["samples"]:
    if "zpool" not in s["groups"]:
        continue
    ts = s["ts"] / 1e9
    if prev is not None and ts > t0:
        moved += s["zpool"]["write_bytes_per_sec"] * (ts - prev)
    prev = ts
own = [b - a for a, b in zip(k0, k1)]
ok = min(own) >= 32 * MiB and 0.5 * sum(own) <= moved <= 2 * sum(own) + 8 * MiB
print("%szpool.write_bytes_per_sec summed over the samples: %d bytes; zpool counted %s on the two files" %
      ("ok   " if ok else "FAIL: ", moved, own))
sys.exit(0 if ok else 1)
EOF
fi
i=0
until curl -s "http://127.0.0.1:$PORT/api/alerts" | grep -q '"rule":"dataset_busy"'; do
    i=$((i + 1))
    [ "$i" -lt 30 ] || { echo "FAIL: no dataset_busy alert"; cat "$DIR/log"; exit 1; }
    sleep 0.2
done
echo "ok   the rule on zfs.datasets['$POOL/fs'] raised its alert"

# The datasets' space: 4 MiB written, kept by a snapshot and deleted; a
# sparse volume. zpool.datasets is what zfs list says, as it says it to
# this user, for this pool's; another pool's may move meanwhile.
echo "== $POOL's datasets' space"
$SUDO zfs create -o mountpoint="$DIR/mnt2" -o quota=16M "$POOL/my space"
$SUDO zfs create -s -V 16M "$POOL/vol"
$SUDO dd if=/dev/urandom of="$DIR/mnt2/f" bs=1048576 count=4 2> /dev/null
$SUDO zfs snapshot "$POOL/my space@before"
$SUDO rm "$DIR/mnt2/f"
$SUDO zpool sync "$POOL"
python3 - "$PORT" "$POOL" <<'EOF' || { echo "budyk's log:"; tail -n 30 "$DIR/log"; exit 1; }
import json, subprocess, sys, time, urllib.parse, urllib.request

port, pool = sys.argv[1:3]
mine = pool + "/my space"
fields = ("used", "available", "referenced", "used_by_snapshots", "quota")

def fetch(path):
    return json.loads(urllib.request.urlopen("http://127.0.0.1:%s%s" % (port, path), timeout=5).read())

def look():
    # (what is wrong, or nothing; what is right)
    d = fetch("/api/samples?last=1")
    s, det = d["samples"][-1], d.get("detail", {})
    if s["ts"] / 1e9 < start + 1 or "zpool" not in s["groups"] or "zpool.datasets" not in det.get("collected", []):
        return "no reading of the datasets yet", ""
    want = {}
    for line in subprocess.run(["zfs", "list", "-H", "-p", "-t", "filesystem,volume", "-o",
                                "name,type,used,available,referenced,usedbysnapshots,quota"],
                               capture_output=True, text=True, check=True).stdout.splitlines():
        f = line.split("\t")
        want[f[0]] = (f[1] == "volume",) + tuple(int(x) if x.isdigit() and x != "0" else 0 for x in f[2:])
    got = {x["name"]: (x["volume"],) + tuple(x[k] or 0 for k in fields) for x in det["dataset_space"]}
    if list(got) != list(want)[:256]:
        return "zpool.datasets %s, zfs list's %s" % (list(got), list(want)), ""
    for n, w in want.items():
        if n.split("/")[0] == pool and got[n] != w:
            return "zpool.datasets has %s %s, zfs list %s" % (n, got[n], w), ""
    m, v = got[mine], got[pool + "/vol"]
    if m[5] != 16 << 20 or m[4] < 4 << 20 or m[1] < m[4] or not v[0] or v[5] or m[0]:
        return "%s is %s, the volume %s" % (mine, m, v), ""
    z = s["zpool"]
    if z["dataset_count"] != len(want) or z["used_by_snapshots"] < m[4] or not z["max_dataset_used_percent"] > 20:
        return "the totals are %s" % z, ""
    if "snapshots" not in [a["rule"] for a in fetch("/api/alerts")["alerts"]]:
        return "the rule on zpool.datasets['%s'] raised no alert" % mine, ""
    h = fetch("/api/detail?level=L2&kind=dataset_space&name=%s" % urllib.parse.quote(mine, safe=""))
    if not any(t.get("folded") and [x["used_by_snapshots"] for x in t["dataset_space"]] == [m[4]] for t in h["ticks"]):
        return "no folded L2 tick has the snapshot's %d bytes" % m[4], ""
    return "", "zpool.datasets has zfs list's %d datasets, the snapshot's %d bytes in the history too" % (len(want), m[4])

start = time.time()
while True:
    wrong, right = look()
    if not wrong:
        print("ok   " + right)
        sys.exit(0)
    if time.time() - start > 25:
        print("FAIL: the datasets, after 25 s: " + wrong)
        sys.exit(1)
    time.sleep(0.5)
EOF

# history STATE: a folded L2 tick of the pool's history from after now
# has it in STATE, and only the pool asked for.
history() {
    python3 - "$PORT" "$POOL" "$1" <<'EOF'
import json, sys, time, urllib.parse, urllib.request

port, pool, want = sys.argv[1:4]
url = "http://127.0.0.1:%s/api/detail?level=L2&kind=pools&name=%s&since=%d" % (
    port, urllib.parse.quote(pool, safe=""), int(time.time() * 1e9))
start = time.time()
last = None
while time.time() - start < 15:
    d = json.loads(urllib.request.urlopen(url, timeout=5).read())
    for t in d["ticks"]:
        if t.get("folded") and [p["name"] for p in t["pools"]] == [pool]:
            last = t["pools"][0]["state"]
            if last == want:
                print("ok   the pool's L2 history has it %s" % want)
                sys.exit(0)
    time.sleep(0.5)
print("FAIL: no folded L2 tick of %s %s in 15 s; the last: %s" % (pool, want, last))
sys.exit(1)
EOF
}

echo "== $DIR/b offline"
$SUDO zpool offline "$POOL" "$DIR/b"
check DEGRADED
i=0
until curl -s "http://127.0.0.1:$PORT/api/alerts" | grep -q '"rule":"pool_degraded"'; do
    i=$((i + 1))
    [ "$i" -lt 30 ] || { echo "FAIL: no pool_degraded alert"; cat "$DIR/log"; exit 1; }
    sleep 0.2
done
echo "ok   the rule on zfs.pools['$POOL'] raised its alert"
history DEGRADED
if [ -n "$VDEVS" ]; then vdevs offline; fi

echo "== $DIR/b online"
$SUDO zpool online "$POOL" "$DIR/b"
check ONLINE
history ONLINE

# The file b's blocks overwritten beside ZFS's back, its labels (the first
# 4.5 MiB, the last half) left alone: the scrub finds them wrong and
# writes them anew from a. The errors stay counted.
if [ -n "$VDEVS" ]; then
    echo "== $DIR/b overwritten, $POOL scrubbed"
    dd if=/dev/urandom of="$DIR/b" bs=1048576 seek=5 count=120 conv=notrunc 2> /dev/null
    $SUDO zpool scrub -w "$POOL"
    vdevs errors
fi

echo "== $POOL exported"
$SUDO zpool export "$POOL"
MADE=
check gone

if grep -q "collecting zfs failed" "$DIR/log"; then
    echo "FAIL: the zfs collector failed:"
    grep "collecting zfs" "$DIR/log"
    exit 1
fi
echo "zfs smoke test: OK"
