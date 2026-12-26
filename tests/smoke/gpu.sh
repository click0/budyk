#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# collection.gpu: the NVIDIA GPUs through nvidia-smi(1). No CI machine
# has one, so a stand-in script prints what the program does (the CSV of
# `--query-gpu`, two cards, the second reporting its temperature only):
#   1. off, the default, with an nvidia-smi in PATH: it is never run, the
#      group says present false, no list;
#   2. on, the stand-in taking a second to answer: the totals and
#      gpu.devices are what it printed (null for what a card does not
#      report), a rule on gpu.devices[0].celsius raises its alert,
#      /metrics has the series, the L2 history the folded rows; the
#      ticks are not late for it, and it runs no more often than the
#      interval says;
#   3. the driver goes: once the last reading is too old the group is
#      left out, and what nvidia-smi said is logged once;
#   4. an nvidia-smi that never answers: the daemon collects, and ends on
#      SIGTERM all the same, the child with it;
#   5. on, but no level reads the group: said, and nothing is run.
#
#   tests/smoke/gpu.sh path/to/budyk [port]

set -eu
BIN=${1:?usage: gpu.sh path/to/budyk [port]}
PORT=${2:-18792}
DIR=$(mktemp -d /tmp/budyk_gpu.XXXXXX)
PID=
trap 'kill "$PID" 2>/dev/null || true; rm -rf "$DIR"' EXIT
URL="http://127.0.0.1:$PORT"
fail=0
mkdir "$DIR/bin"

# standin <what it does after noting the run>
standin() {
    { echo '#!/bin/sh'; echo "echo run >> $DIR/runs"; cat; } > "$DIR/bin/new"
    chmod 755 "$DIR/bin/new"
    mv "$DIR/bin/new" "$DIR/bin/nvidia-smi"
}
runs() { if [ -f "$DIR/runs" ]; then grep -c run "$DIR/runs"; else echo 0; fi; }

cat > "$DIR/rules.lua" <<'EOL'
watch("gpu_hot", { severity = "warning", message = "a GPU is hot", action = "alert",
  when = function()
    local a, b = gpu.devices[0], gpu.devices[1]
    return gpu.count == 2 and a.celsius > 80 and b.util_percent == nil
  end })
EOL

start() {   # start <run> <the gpu: line, or nothing> [the metrics of L3]
    run=$1
    mkdir -p "$DIR/data_$run"
    cat > "$DIR/config.yaml" <<EOL
data_dir: $DIR/data_$run
listen: 127.0.0.1
port: $PORT
collection:
  mode: always
  $2
  l1: { interval: 300, metrics: ${3:-standard} }
  l2: { interval: 2, metrics: ${3:-full} }
  l3: { interval: 1, metrics: ${3:-full} }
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
sys.exit(0 if s and eval(sys.argv[2]) else 1)' "$DIR/samples.json" "$2"; then return 0; fi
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
        [ ! -f "$DIR/samples.json" ] || { head -c 3000 "$DIR/samples.json"; echo; }
    fi
}

# 1. Off.
standin <<'EOL'
echo '0, GPU-a, 97, 16384, 8192, 83, 65.25, 70.00, 30, Tesla T4'
echo '1, GPU-b, [N/A], [N/A], [N/A], 40, [N/A], [N/A], [N/A], Quadro, the old one'
EOL
start off ""
check "off: the group is there, present false, no list" \
    newest 10 '"gpu" in s["groups"] and s["gpu"]["present"] is False and d["gpus"] == []'
sleep 1
check "off: nvidia-smi is not run" [ "$(runs)" -eq 0 ]
stop off

# 2. On: a run takes a second, the interval is 3.
{ echo 'sleep 1'; sed 1,2d "$DIR/bin/nvidia-smi"; } > "$DIR/body"
standin < "$DIR/body"
start on "gpu: { enabled: true, interval: 3 }"
check "on: the totals are nvidia-smi's" newest 20 '"gpu" in s["groups"] and s["gpu"] == {
    "count": 2, "max_util_percent": 97, "max_memory_percent": 50, "max_celsius": 83,
    "power_watts": 65.25, "memory_total": 16384 << 20, "memory_used": 8192 << 20, "present": True}'
check "on: gpu.devices has each card, null for what it does not report" \
    newest 5 '"gpu.devices" in d["collected"] and d["gpus"] == [
    {"index": 0, "name": "Tesla T4", "uuid": "GPU-a", "util_percent": 97, "memory_total": 16384 << 20,
     "memory_used": 8192 << 20, "memory_percent": 50, "celsius": 83, "power_watts": 65.25,
     "power_limit_watts": 70, "fan_percent": 30},
    {"index": 1, "name": "Quadro, the old one", "uuid": "GPU-b", "util_percent": None,
     "memory_total": None, "memory_used": None, "memory_percent": None, "celsius": 40,
     "power_watts": None, "power_limit_watts": None, "fan_percent": None}]'
before=$(runs)
sleep 7
after=$(runs)
check "on: at most a run every 3 s ($before, then $after 7 s later)" [ $((after - before)) -le 3 ]
check "on: and at least one" [ "$after" -gt "$before" ]
curl -s "$URL/api/alerts" > "$DIR/alerts.json"
check "on: the rule on gpu.devices[0].celsius raised its alert" grep -q '"gpu_hot"' "$DIR/alerts.json"
curl -s "$URL/metrics" > "$DIR/metrics.txt"
check "on: /metrics has the card's temperature" \
    grep -qx 'budyk_gpu_temperature_celsius{gpu="0"} 83' "$DIR/metrics.txt"
check "on: /metrics has the card's name" \
    grep -qx 'budyk_gpu_info{gpu="1",name="Quadro, the old one",uuid="GPU-b"} 1' "$DIR/metrics.txt"
check "on: /metrics has no utilisation of a card that reports none" \
    sh -c '! grep -q "budyk_gpu_utilization_percent{gpu=\"1\"}" "$1"' - "$DIR/metrics.txt"
curl -s "$URL/api/detail?kind=gpus&name=0" > "$DIR/detail.json"
check "on: the L2 history has the card's folded rows" python3 -c '
import json, sys
t = json.load(open(sys.argv[1]))["ticks"]
g = [x["gpus"] for x in t if x["gpus"]]
sys.exit(0 if g and all(len(x) == 1 and x[0]["index"] == 0 and x[0]["celsius"] == 83 for x in g)
         and any(x.get("folded") for x in t) else 1)' "$DIR/detail.json"
curl -s "$URL/api/samples?last=8" > "$DIR/ticks.json"
check "on: the ticks are a second apart, a run of a second or not" python3 -c '
import json, sys
t = [int(s["ts"]) / 1e9 for s in json.load(open(sys.argv[1]))["samples"]]
gaps = [b - a for a, b in zip(t, t[1:])]
print("   gaps:", " ".join("%.2f" % g for g in gaps))
sys.exit(0 if len(gaps) >= 6 and sorted(gaps)[len(gaps) // 2] < 1.4 else 1)' "$DIR/ticks.json"
check "on: said at start what reads them" grep -q 'the GPUs are read by nvidia-smi, every 3 s at most' "$DIR/on.log"

# 3. The driver goes: 2 x 3 s and what a run takes, then no group.
standin <<'EOL'
echo "NVIDIA-SMI has failed because it couldn't communicate with the NVIDIA driver."
exit 9
EOL
check "gone: the group is left out, and its list" \
    newest 25 '"gpu" not in s["groups"] and "gpu.devices" not in d["collected"] and d["gpus"] == []'
sleep 2
check "gone: what nvidia-smi said is logged once" \
    [ "$(grep -c 'communicate with the NVIDIA driver. (exit status 9)' "$DIR/on.log")" -eq 1 ]
stop on

# 4. It never answers.
standin <<EOL
echo \$\$ > "$DIR/hung"
exec sleep 300
EOL
start hung "gpu: { enabled: true, interval: 1, nvidia_smi: $DIR/bin/nvidia-smi }"
check "hung: the ticks go on, without the group" \
    newest 10 '"cpu" in s["groups"] and "gpu" not in s["groups"] and "gpu" in s.get("baseline", [])'
i=0
while [ ! -s "$DIR/hung" ] && [ "$i" -lt 100 ]; do i=$((i + 1)); sleep 0.1; done
begun=$(date +%s)
stop hung
took=$(($(date +%s) - begun))
check "hung: SIGTERM ends the daemon ($took s)" [ "$took" -le 6 ]
sleep 0.5
check "hung: and the child with it" sh -c '! kill -0 "$(cat "$1")" 2>/dev/null' - "$DIR/hung"

# 5. No level reads it.
rm -f "$DIR/runs"
start unread "gpu: { enabled: true }" "[disk, net]"
check "unread: said at start" grep -q "no level's metrics have gpu" "$DIR/unread.log"
sleep 2
check "unread: nvidia-smi is not run" [ "$(runs)" -eq 0 ]
stop unread

[ "$fail" -eq 0 ] || { echo "gpu smoke test: FAILED"; exit 1; }
echo "gpu smoke test: PASS"
