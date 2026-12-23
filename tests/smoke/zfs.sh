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
#     is gone.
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
EOF
cat > "$DIR/config.yaml" <<EOF
data_dir: $DIR/data
listen: 127.0.0.1
port: $PORT
collection:
  mode: always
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
sys.exit(1 if fail else 0)
EOF
}

echo "== $POOL created"
check ONLINE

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

echo "== $DIR/b online"
$SUDO zpool online "$POOL" "$DIR/b"
check ONLINE
history ONLINE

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
