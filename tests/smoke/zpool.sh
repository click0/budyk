#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# collection.zpool: the ZFS pools' space and their vdevs through zpool(8),
# the datasets' space through zfs(8), here stand-in scripts that print what
# OpenZFS 2.2's do (a DEGRADED mirror, each disk's counters growing with
# the clock; three datasets), on any machine; tests/smoke/zfs.sh has a real
# pool. What every program read in a thread of its own has in common,
# tests/smoke/gpu.sh checks.
#   1. off, the default, with a zpool and a zfs in PATH: neither is run,
#      the group says present false, no lists;
#   2. on: the first run is a baseline; then the totals, zpool.pools,
#      zpool.vdevs and zpool.datasets are what they printed, the rates
#      what the counters moved; rules on a vdev and on a dataset raise
#      their alerts, /metrics has the series, /api/detail the folded rows,
#      a vdev and a dataset asked for by name; the ticks are not late;
#   3. an OpenZFS without vdev properties: the pools have their space, the
#      rest is null, what it said is logged once;
#   4. zfs fails: the pools stay, the datasets are left out, what it said
#      is logged once;
#   5. zpool fails: once the last reading is too old the group is left
#      out, and what it said is logged once;
#   6. datasets: false: zfs is not run, the rest is there.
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

# standin <zpool or zfs>: what it does after noting the run, on stdin
standin() {
    { echo '#!/bin/sh'; echo "echo \"\$1\" >> $DIR/runs.$1"; cat; } > "$DIR/bin/new"
    chmod 755 "$DIR/bin/new"
    mv "$DIR/bin/new" "$DIR/bin/$1"
}
runs() { if [ -f "$DIR/runs.$1" ]; then grep -c list "$DIR/runs.$1"; else echo 0; fi; }

cat > "$DIR/rules.lua" <<'EOL'
watch("disk_errors", { severity = "warning", message = "a vdev has errors", action = "alert",
  when = function()
    local t, b = zpool.pools.tank, zpool.vdevs["tank/sdb"]
    return t.used_percent == 25 and not t.online and b.leaf and b.checksum_errors > 2
       and b.write_bytes_per_sec > 0 and zpool.disks_unhealthy == 1
  end })
watch("quota", { severity = "warning", message = "a dataset is nearly full", action = "alert",
  when = function()
    local h, v = zpool.datasets["tank/my home"], zpool.datasets["tank/vol"]
    return h.used_percent == 75 and h.quota == 4 * 2^20 and not h.volume and v.volume and v.quota == nil
       and zpool.dataset_count == 3 and zpool.max_dataset_used_percent == 75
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
# The datasets: one with a blank in its name and a quota of 4 MiB, 1 of
# them left; a volume, whose quota zfs prints as "-".
tr '|' '\t' > "$DIR/datasets" <<'EOL'
tank|filesystem|1073741824|3089104896|24576|0|0
tank/my home|filesystem|3145728|1048576|2097152|1048576|4194304
tank/vol|volume|536870912|3089104896|12288|0|-
EOL
python3 -c 'import time; print(int(time.time() * 1000) - 1000000)' > "$DIR/since"
LIST="printf 'tank\\t4294967296\\t1073741824\\t3221225472\\t7\\tDEGRADED\\n'"

# 1. Off.
standin zpool <<EOL
if [ "\$1" = list ]; then $LIST; exit; fi
exec python3 -I "$DIR/vdevs.py" "$DIR/since"
EOL
standin zfs <<EOL
[ "\$*" = "list -H -p -t filesystem,volume -o name,type,used,available,referenced,usedbysnapshots,quota" ] || exit 2
exec cat "$DIR/datasets"
EOL
start off ""
check "off: the group is there, present false, no lists" \
    newest 10 '"zpool" in s["groups"] and s["zpool"]["present"] is False and d["zpools"] == [] and d["vdevs"] == [] and
    d["dataset_space"] == [] and s["zpool"]["dataset_count"] is None'
sleep 1
check "off: neither zpool nor zfs is run" [ "$(runs zpool) $(runs zfs)" = "0 0" ]
stop off

# 2. On.
start on "zpool: { enabled: true, interval: 1 }"
check "on: the totals are zpool's" newest 20 '"zpool" in s["groups"] and {k: v for k, v in s["zpool"].items()
    if not k.endswith("per_sec")} == {"count": 1, "disks": 2, "disks_unhealthy": 1, "max_used_percent": 25,
    "max_fragmentation_percent": 7, "size": 4 << 30, "allocated": 1 << 30, "free": 3 << 30, "errors": 6,
    "dataset_count": 3, "max_dataset_used_percent": 75, "used_by_snapshots": 1 << 20, "present": True}'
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
check "on: zpool.datasets has what zfs printed" newest 5 '"zpool.datasets" in d["collected"] and
    [(x["name"], x["volume"], x["used"], x["available"], x["referenced"], x["used_by_snapshots"], x["quota"])
     for x in d["dataset_space"]] == [
     ("tank", False, 1 << 30, 3089104896, 24576, 0, None),
     ("tank/my home", False, 3 << 20, 1 << 20, 2 << 20, 1 << 20, 4 << 20),
     ("tank/vol", True, 1 << 29, 3089104896, 12288, 0, None)] and d["dataset_space"][1]["used_percent"] == 75'
sleep 3
curl -s "$URL/api/alerts" > "$DIR/alerts.json"
check "on: the rule on zpool.vdevs raised its alert" grep -q '"disk_errors"' "$DIR/alerts.json"
check "on: the rule on zpool.datasets raised its alert" grep -q '"quota"' "$DIR/alerts.json"
curl -s "$URL/metrics" > "$DIR/metrics.txt"
check "on: /metrics has the pool's space" \
    grep -qx 'budyk_zpool_allocated_bytes{pool="tank"} 1073741824' "$DIR/metrics.txt"
check "on: /metrics has the disk's errors" \
    grep -qx 'budyk_zpool_vdev_checksum_errors{pool="tank",vdev="sdb"} 3' "$DIR/metrics.txt"
check "on: /metrics has the disk's state" \
    grep -qx 'budyk_zpool_vdev_state{pool="tank",vdev="sdb",state="FAULTED"} 1' "$DIR/metrics.txt"
check "on: /metrics has the dataset's quota, and none for the volume" \
    [ "$(grep '^budyk_zpool_dataset_quota_bytes{' "$DIR/metrics.txt")" = \
      'budyk_zpool_dataset_quota_bytes{dataset="tank/my home",type="filesystem"} 4194304' ]
curl -s "$URL/api/detail?kind=dataset_space&name=tank%2Fmy%20home" > "$DIR/detail.json"
check "on: the L2 history has the dataset's folded rows" python3 -c '
import json, sys
t = json.load(open(sys.argv[1]))["ticks"]
v = [x["dataset_space"] for x in t if x["dataset_space"]]
sys.exit(0 if v and all(len(x) == 1 and x[0]["name"] == "tank/my home" and x[0]["used"] == 3 << 20 and
                        x[0]["used_percent"] == 75 and x[0]["quota"] == 4 << 20 for x in v)
         and any(x.get("folded") for x in t) else 1)' "$DIR/detail.json"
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
check "on: said at start what reads them" \
    grep -q 'the ZFS pools are read by zpool and the datasets by zfs, every 1 s at most' "$DIR/on.log"
check "on: said what it read" grep -q 'zpool reads 1 ZFS pool(s), 2 disk(s), 3 dataset(s)' "$DIR/on.log"

# 3. No vdev properties: OpenZFS before 2.2.
standin zpool <<EOL
if [ "\$1" = list ]; then $LIST; exit; fi
echo "bad property list: invalid property 'state'" >&2
exit 2
EOL
check "old: the pool has its space, the rest null, no vdevs" newest 10 '"zpool" in s["groups"] and
    s["zpool"]["disks"] == 0 and s["zpool"]["max_used_percent"] == 25 and d["vdevs"] == [] and
    d["zpools"][0]["used_percent"] == 25 and d["zpools"][0]["disks"] is None and
    d["zpools"][0]["errors"] is None and s["zpool"]["dataset_count"] == 3'
sleep 2
check "old: what zpool said is logged once" \
    [ "$(grep -c "invalid property 'state' (exit status 2)" "$DIR/on.log")" -eq 1 ]

# 4. zfs fails.
standin zfs <<'EOL'
echo "internal error: out of memory" >&2
exit 1
EOL
check "no zfs: the pool stays, the datasets are left out" newest 10 '"zpool" in s["groups"] and
    s["zpool"]["dataset_count"] is None and s["zpool"]["used_by_snapshots"] is None and
    s["zpool"]["max_used_percent"] == 25 and "zpool.pools" in d["collected"] and
    "zpool.datasets" not in d["collected"] and d["dataset_space"] == []'
sleep 2
check "no zfs: what it said is logged once" \
    [ "$(grep -c "no datasets' space: zfs: internal error: out of memory (exit status 1)" "$DIR/on.log")" -eq 1 ]

# 5. zpool fails.
standin zpool <<'EOL'
echo "Permission denied the ZFS utilities must be run as root." >&2
exit 1
EOL
check "failed: the group is left out, and its lists" newest 25 '"zpool" not in s["groups"] and
    "zpool.pools" not in d["collected"] and d["zpools"] == [] and d["vdevs"] == []'
sleep 1
check "failed: what zpool said is logged once" \
    [ "$(grep -c 'the ZFS utilities must be run as root. (exit status 1)' "$DIR/on.log")" -eq 1 ]
stop on

# 6. Without the datasets.
standin zpool <<EOL
if [ "\$1" = list ]; then $LIST; exit; fi
exec python3 -I "$DIR/vdevs.py" "$DIR/since"
EOL
rm "$DIR/runs.zfs"
start without "zpool: { enabled: true, interval: 1, datasets: false }"
check "without: the pools and the disks, no datasets" newest 20 '"zpool" in s["groups"] and
    s["zpool"]["disks"] == 2 and s["zpool"]["dataset_count"] is None and d["dataset_space"] == [] and
    len(d["vdevs"]) == 3 and "zpool.datasets" not in d["collected"]'
check "without: zfs is not run" [ "$(runs zfs)" -eq 0 ]
stop without

[ "$fail" -eq 0 ] || { echo "zpool smoke test: FAILED"; exit 1; }
echo "zpool smoke test: PASS"
