#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# collection.zpool: the ZFS pools' space and their vdevs through zpool(8),
# here a stand-in script that prints what OpenZFS 2.2's does (a DEGRADED
# mirror, each disk's counters growing with the clock), on any machine;
# tests/smoke/zfs.sh has a real pool. What every program read in a thread
# of its own has in common, tests/smoke/gpu.sh checks.
#   1. off, the default, with a zpool in PATH: it is never run, the group
#      says present false, no lists;
#   2. on: the first run is a baseline; then the totals, zpool.pools and
#      zpool.vdevs are what it printed, the rates what the counters moved;
#      a rule on zpool.vdevs raises its alert, /metrics has the series,
#      /api/detail the folded rows, a vdev asked for by its name; the
#      ticks are not late for it;
#   3. an OpenZFS without vdev properties: the pools have their space, the
#      rest is null, what it said is logged once;
#   4. zpool fails: once the last reading is too old the group is left
#      out, and what it said is logged once.
#
#   tests/smoke/zpool.sh path/to/budyk [port]

set -eu
BIN=${1:?usage: zpool.sh path/to/budyk [port]}
PORT=${2:-18793}
DIR=$(mktemp -d /tmp/budyk_zpool.XXXXXX)
PID=
trap 'kill "$PID" 2>/dev/null || true; rm -rf "$DIR"' EXIT
URL="http://127.0.0.1:$PORT"
fail=0
mkdir "$DIR/bin"

# standin <what it does after noting the run>
standin() {
    { echo '#!/bin/sh'; echo "echo \"\$1\" >> $DIR/runs"; cat; } > "$DIR/bin/new"
    chmod 755 "$DIR/bin/new"
    mv "$DIR/bin/new" "$DIR/bin/zpool"
}
runs() { if [ -f "$DIR/runs" ]; then grep -c list "$DIR/runs"; else echo 0; fi; }

cat > "$DIR/rules.lua" <<'EOL'
watch("disk_errors", { severity = "warning", message = "a vdev has errors", action = "alert",
  when = function()
    local t, b = zpool.pools.tank, zpool.vdevs["tank/sdb"]
    return t.used_percent == 25 and not t.online and b.leaf and b.checksum_errors > 2
       and b.write_bytes_per_sec > 0 and zpool.disks_unhealthy == 1
  end })
EOL

start() {   # start <run> <the zpool: line, or nothing>
    run=$1
    mkdir -p "$DIR/data_$run"
    cat > "$DIR/config.yaml" <<EOL
data_dir: $DIR/data_$run
listen: 127.0.0.1
port: $PORT
collection:
  mode: always
  $2
  l2: { interval: 2 }
  l3: { interval: 1 }
rules:
  path: $DIR/rules.lua
EOL
    PATH="$DIR/bin:$PATH" "$BIN" serve --config "$DIR/config.yaml" > "$DIR/$run.log" 2>&1 &
    PID=$!
    i=0
    until curl -s -o /dev/null "$URL/api/health"; do
        i=$((i + 1))
        [ "$i" -lt 50 ] || { echo "FAIL: $run: the daemon did not start"; cat "$DIR/$run.log"; exit 1; }
        sleep 0.1
    done
}
stop() {    # stop <run>
    kill -TERM "$PID"
    wait "$PID" || { echo "FAIL: $1: the daemon exited non-zero after SIGTERM"; fail=1; }
    PID=
    if grep -qE 'ERROR: (Address|Leak)Sanitizer|ThreadSanitizer|runtime error:' "$DIR/$1.log"; then
        echo "FAIL: $1: sanitizer report"; cat "$DIR/$1.log"; fail=1
    fi
}
# newest <seconds> <python condition on s, the newest sample, and d, its
# detail>: true once it holds.
newest() {
    n=$(($1 * 5))
    while [ "$n" -gt 0 ]; do
        n=$((n - 1))
        if curl -s "$URL/api/samples?last=1" > "$DIR/samples.json" && python3 -c '
import json, sys
j = json.load(open(sys.argv[1]))
s = (j.get("samples") or [None])[-1]
d = j.get("detail") or {}
sys.exit(0 if s and eval("(" + sys.argv[2] + ")") else 1)' "$DIR/samples.json" "$2"; then return 0; fi
        sleep 0.2
    done
    return 1
}
check() {   # check <what> <command...>
    what=$1
    shift
    if "$@"; then echo "ok: $what"; else
        echo "FAIL: $what"; fail=1
        cat "$DIR/$run.log"
        [ ! -f "$DIR/samples.json" ] || { head -c 4000 "$DIR/samples.json"; echo; }
    fi
}

# The pool. The counters are the time's (ms since the script was made):
# sda reads 1000 B/ms and both write 2000 B/ms, one operation each 4096
# bytes; the mirror's own row says nonsense, which is not read.
cat > "$DIR/vdevs.py" <<'EOL'
import sys, time
ms = int(time.time() * 1000) - int(open(sys.argv[1]).read())
def vdev(name, parent, guid, children, state, size, allocated, errors, moved):
    for prop, value in zip(("state", "asize", "allocated", "numchildren", "parent", "guid", "read_errors",
                            "write_errors", "checksum_errors", "read_bytes", "write_bytes", "read_ops", "write_ops"),
                           (state, size, allocated, children, parent, guid) + errors + moved):
        print(name, prop, value, sep="\t")
vdev("root-0", "-", 1, 1, 6, 0, 0, (0, 0, 0), (0, 0, 0, 0))
vdev("mirror-0", "tank", 2, 2, 6, 4 << 30, 1 << 30, (0, 0, 0), (ms % 7, ms % 5, 0, 0))
vdev("sda", "mirror-0", 3, 0, 7, 4 << 30, 0, (0, 0, 0), (ms * 1000, ms * 2000, ms * 1000 // 4096, ms * 2000 // 4096))
vdev("sdb", "mirror-0", 4, 0, 5, 4 << 30, 0, (1, 2, 3), (0, ms * 2000, 0, ms * 2000 // 4096))
EOL
python3 -c 'import time; print(int(time.time() * 1000) - 1000000)' > "$DIR/since"
LIST="printf 'tank\\t4294967296\\t1073741824\\t3221225472\\t7\\tDEGRADED\\n'"

# 1. Off.
standin <<EOL
if [ "\$1" = list ]; then $LIST; exit; fi
exec python3 -I "$DIR/vdevs.py" "$DIR/since"
EOL
start off ""
check "off: the group is there, present false, no lists" \
    newest 10 '"zpool" in s["groups"] and s["zpool"]["present"] is False and d["zpools"] == [] and d["vdevs"] == []'
sleep 1
check "off: zpool is not run" [ "$(runs)" -eq 0 ]
stop off

# 2. On.
start on "zpool: { enabled: true, interval: 1 }"
check "on: the totals are zpool's" newest 20 '"zpool" in s["groups"] and {k: v for k, v in s["zpool"].items()
    if not k.endswith("per_sec")} == {"count": 1, "disks": 2, "disks_unhealthy": 1, "max_used_percent": 25,
    "max_fragmentation_percent": 7, "size": 4 << 30, "allocated": 1 << 30, "free": 3 << 30, "errors": 6,
    "present": True}'
# A run of the stand-in reads the clock a little sooner or later than
# budyk does: within a third.
check "on: the rates are what the counters moved" newest 5 '(lambda z, near:
    near(z["read_bytes_per_sec"], 1e6) and near(z["write_bytes_per_sec"], 4e6) and
    near(z["reads_per_sec"], 1e6 / 4096) and near(z["writes_per_sec"], 4e6 / 4096))(
    s["zpool"], lambda v, want: 0.67 * want < v < 1.5 * want)'
check "on: zpool.pools has the pool" newest 5 '"zpool.pools" in d["collected"] and len(d["zpools"]) == 1 and
    (lambda p: p["name"] == "tank" and p["state"] == "DEGRADED" and p["used_percent"] == 25 and p["disks"] == 2 and
     p["write_bytes_per_sec"] == s["zpool"]["write_bytes_per_sec"])(d["zpools"][0])'
check "on: zpool.vdevs has the mirror and, in it, its disks" newest 5 '"zpool.vdevs" in d["collected"] and
    [(v["name"], v["state"], v["depth"], v["leaf"], v["allocated"], v["read_errors"], v["write_errors"],
      v["checksum_errors"]) for v in d["vdevs"]] == [
     ("tank/mirror-0", "DEGRADED", 0, False, 1 << 30, 0, 0, 0), ("tank/sda", "ONLINE", 1, True, None, 0, 0, 0),
     ("tank/sdb", "FAULTED", 1, True, None, 1, 2, 3)] and
    abs(d["vdevs"][0]["write_bytes_per_sec"] - d["vdevs"][1]["write_bytes_per_sec"] -
        d["vdevs"][2]["write_bytes_per_sec"]) <= 2 and d["vdevs"][2]["read_bytes_per_sec"] == 0'
sleep 3
curl -s "$URL/api/alerts" > "$DIR/alerts.json"
check "on: the rule on zpool.vdevs raised its alert" grep -q '"disk_errors"' "$DIR/alerts.json"
curl -s "$URL/metrics" > "$DIR/metrics.txt"
check "on: /metrics has the pool's space" \
    grep -qx 'budyk_zpool_allocated_bytes{pool="tank"} 1073741824' "$DIR/metrics.txt"
check "on: /metrics has the disk's errors" \
    grep -qx 'budyk_zpool_vdev_checksum_errors{pool="tank",vdev="sdb"} 3' "$DIR/metrics.txt"
check "on: /metrics has the disk's state" \
    grep -qx 'budyk_zpool_vdev_state{pool="tank",vdev="sdb",state="FAULTED"} 1' "$DIR/metrics.txt"
curl -s "$URL/api/detail?kind=vdevs&name=tank%2Fsdb" > "$DIR/detail.json"
check "on: the L2 history has the disk's folded rows" python3 -c '
import json, sys
t = json.load(open(sys.argv[1]))["ticks"]
v = [x["vdevs"] for x in t if x["vdevs"]]
sys.exit(0 if v and all(len(x) == 1 and x[0]["name"] == "tank/sdb" and x[0]["state"] == "FAULTED" and
                        x[0]["checksum_errors"] == 3 and x[0]["write_bytes_per_sec"] > 1e6 for x in v)
         and any(x.get("folded") for x in t) else 1)' "$DIR/detail.json"
curl -s "$URL/api/samples" > "$DIR/ticks.json"
check "on: no sample has the group before its rates" python3 -c '
import json, sys
s = json.load(open(sys.argv[1]))["samples"]
z = [x["zpool"] for x in s if "zpool" in x["groups"]]
sys.exit(0 if z and all(x["present"] and x["write_bytes_per_sec"] > 0 for x in z) and
         any("zpool" in x.get("baseline", []) for x in s) else 1)' "$DIR/ticks.json"
check "on: the ticks are a second apart" python3 -c '
import json, sys
t = [int(s["ts"]) / 1e9 for s in json.load(open(sys.argv[1]))["samples"]]
gaps = [b - a for a, b in zip(t, t[1:])]
print("   gaps:", " ".join("%.2f" % g for g in gaps))
sys.exit(0 if len(gaps) >= 4 and sorted(gaps)[len(gaps) // 2] < 1.4 else 1)' "$DIR/ticks.json"
check "on: said at start what reads them" grep -q 'the ZFS pools are read by zpool, every 1 s at most' "$DIR/on.log"
check "on: said what it read" grep -q 'zpool reads 1 ZFS pool(s), 2 disk(s)' "$DIR/on.log"

# 3. No vdev properties: OpenZFS before 2.2.
standin <<EOL
if [ "\$1" = list ]; then $LIST; exit; fi
echo "bad property list: invalid property 'state'" >&2
exit 2
EOL
check "old: the pool has its space, the rest null, no vdevs" newest 10 '"zpool" in s["groups"] and
    s["zpool"]["disks"] == 0 and s["zpool"]["max_used_percent"] == 25 and d["vdevs"] == [] and
    d["zpools"][0]["used_percent"] == 25 and d["zpools"][0]["disks"] is None and
    d["zpools"][0]["errors"] is None'
sleep 2
check "old: what zpool said is logged once" \
    [ "$(grep -c "invalid property 'state' (exit status 2)" "$DIR/on.log")" -eq 1 ]

# 4. It fails.
standin <<'EOL'
echo "Permission denied the ZFS utilities must be run as root." >&2
exit 1
EOL
check "failed: the group is left out, and its lists" newest 25 '"zpool" not in s["groups"] and
    "zpool.pools" not in d["collected"] and d["zpools"] == [] and d["vdevs"] == []'
sleep 1
check "failed: what zpool said is logged once" \
    [ "$(grep -c 'the ZFS utilities must be run as root. (exit status 1)' "$DIR/on.log")" -eq 1 ]
stop on

[ "$fail" -eq 0 ] || { echo "zpool smoke test: FAILED"; exit 1; }
echo "zpool smoke test: PASS"
