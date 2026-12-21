#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# The per-entity history (storage.tier2_detail_max_mb and
# tier3_detail_max_mb, GET /api/detail, budyk fsck):
#
#   1. always, L3 every second, L2 every 2 s, L1 every 4: tier2-detail
#      holds a tick folded from the L3 ticks per L2 interval and
#      tier3-detail one per L1 interval, with the lists the live detail
#      has (as many cores, the same disks); one device by its name (a
#      mount point, percent-encoded), the processes at a time.
#   2. SIGKILL and a restart: what was stored before is served after.
#   3. SIGTERM: the open fold windows are written as the daemon stops
#      (both detail rings end at the last tick tier1.ring has), and fsck
#      reads both rings clean.
#   4. suggest-rules on those rings (spec §3.7.1): a section per disk
#      from the per-disk history, and its busy percentages in what
#      --ai sends (a stand-in curl keeps the request).
#   5. adaptive with no client, L1 every second (the `standard` set, no
#      lists): the idle ticks store no detail, and suggest-rules says
#      there is no disk in that history.
#   6. both sizes 0: said at start, no detail ring made, /api/detail
#      empty; suggest-rules says the history is off.
#
#   tests/smoke/detail.sh path/to/budyk [port]

set -eu
BIN=${1:?usage: detail.sh path/to/budyk [port]}
PORT=${2:-18779}
DIR=$(mktemp -d)
PID=
trap 'kill -9 "$PID" 2>/dev/null || true; rm -rf "$DIR"' EXIT
URL="http://127.0.0.1:$PORT"
fail=0

config() {  # config <name> <collection block> [storage block]
    cat > "$DIR/$1.yaml" <<EOF
data_dir: $DIR/$1
listen: 127.0.0.1
port: $PORT
collection:
$2
${3:-}
EOF
    mkdir -p "$DIR/$1"
}
start() {   # start <config>: log in $DIR/<config>.log (appended)
    "$BIN" serve --config "$DIR/$1.yaml" >> "$DIR/$1.log" 2>&1 &
    PID=$!
    i=0
    until curl -s -o /dev/null "$URL/api/health"; do
        i=$((i + 1))
        [ "$i" -lt 50 ] || { echo "FAIL: $1: the daemon did not start"; cat "$DIR/$1.log"; exit 1; }
        sleep 0.1
    done
}
stop() {    # stop <config>
    kill -TERM "$PID"
    wait "$PID" || { echo "FAIL: $1: the daemon exited non-zero after SIGTERM"; fail=1; }
    PID=
    if grep -qE 'ERROR: (Address|Leak)Sanitizer|ThreadSanitizer|runtime error:' "$DIR/$1.log"; then
        echo "FAIL: $1: sanitizer report"; cat "$DIR/$1.log"; fail=1
    fi
}
get() {     # get <path> <file>
    curl -s "$URL$1" > "$2"
}
# until_true <seconds> <python condition on d, /api/detail?<query>'s reply> <query>
until_true() {
    i=0
    while :; do
        if get "/api/detail?$3" "$DIR/reply.json" &&
           python3 -c 'import json, sys
d = json.load(open(sys.argv[1]))
sys.exit(0 if ('"$2"') else 1)' "$DIR/reply.json"; then
            return 0
        fi
        i=$((i + 1))
        [ "$i" -lt $(($1 * 10)) ] || return 1
        sleep 0.1
    done
}
check() {   # check <description> <python condition on d and live> <query>
    get "/api/detail?$3" "$DIR/reply.json"
    get "/api/samples?last=1" "$DIR/live.json"
    if python3 -c 'import json, sys
d = json.load(open(sys.argv[1]))
live = json.load(open(sys.argv[2])).get("detail") or {}
sys.exit(0 if ('"$2"') else 1)' "$DIR/reply.json" "$DIR/live.json"; then
        echo "ok   $1"
    else
        echo "FAIL: $1 (GET /api/detail?$3: $(cut -c1-600 "$DIR/reply.json"))"; fail=1
    fi
}
says() {    # says <file> <description> <text it must hold>
    if grep -qF -- "$3" "$1"; then
        echo "ok   $2"
    else
        echo "FAIL: $2: no '$3' in: $(head -12 "$1")"; fail=1
    fi
}
# The last time fsck gives a ring ("... .. <last> UTC").
last_of() { sed -n "s/^$1: .* \.\. \(.*\) UTC.*/\1/p" "$DIR/fsck.out"; }

# 1. always --------------------------------------------------------------
config always '  mode: always
  l1: { interval: 4 }
  l2: { interval: 2 }
  l3: { interval: 1 }'
start always
if until_true 15 'len(d["ticks"]) >= 2' "level=L2" && until_true 10 'len(d["ticks"]) >= 1' "level=L1"; then
    echo "ok   folded ticks in both detail rings"
else
    echo "FAIL: no folded ticks in the detail rings: $(cut -c1-600 "$DIR/reply.json")"; fail=1
fi
check "tier2-detail: L2 ticks folded from L3, the live lists' cores and disks" \
    'd["ticks"] and all(t["level"] == 2 and t.get("folded") for t in d["ticks"]) and
     len(d["ticks"][-1]["cores"]) == len(live["cores"]) and
     sorted(x["name"] for x in d["ticks"][-1]["disks"]) == sorted(x["name"] for x in live["disks"])' \
    "level=L2"
check "tier3-detail: L1 ticks folded" \
    'd["ticks"] and all(t["level"] == 1 and t.get("folded") for t in d["ticks"])' "level=L1"
check "level=all: both levels, in time order" \
    '{t["level"] for t in d["ticks"]} == {1, 2} and
     [t["ts"] for t in d["ticks"]] == sorted(t["ts"] for t in d["ticks"])' "level=all&limit=2000"
get "/api/samples?last=1" "$DIR/live.json"
mount=$(python3 -c 'import json, sys, urllib.parse
d = json.load(open(sys.argv[1])).get("detail") or {}
fs = d.get("filesystems") or [{"mount": "/"}]
print(urllib.parse.quote(fs[-1]["mount"], safe=""))' "$DIR/live.json")
check "one filesystem by its mount point" \
    'd["ticks"] and all(len(t["filesystems"]) == 1 and not t["cores"] for t in d["ticks"]) and
     d["ticks"][0]["filesystems"][0]["mount"] == (live.get("filesystems") or [{"mount": "/"}])[-1]["mount"]' \
    "kind=filesystems&name=$mount"
newest=$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["ticks"][-1]["ts"])' "$DIR/reply.json")
check "the processes at a time: one tick at or before it" \
    'len(d["ticks"]) == 1 and d["ticks"][0]["ts"] <= '"$newest"' and
     (bool(d["ticks"][0]["processes"]) or not live.get("processes"))' \
    "kind=processes&until=$newest&limit=1"
code=$(curl -s -o "$DIR/reply.json" -w '%{http_code}' "$URL/api/detail?level=L3")
if [ "$code" = 400 ]; then echo "ok   level=L3: 400"; else echo "FAIL: level=L3: $code"; fail=1; fi
get "/api/detail?level=L2&limit=2000" "$DIR/before.json"

# 2. SIGKILL and a restart -----------------------------------------------
kill -9 "$PID"
wait "$PID" 2> /dev/null || true
PID=
start always
oldest=$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["ticks"][0]["ts"])' "$DIR/before.json")
count=$(python3 -c 'import json, sys; print(len(json.load(open(sys.argv[1]))["ticks"]))' "$DIR/before.json")
check "after SIGKILL: the ticks stored before are served" \
    'len([t for t in d["ticks"] if t["ts"] <= '"$newest"']) >= '"$count"' - 1 and
     d["ticks"][0]["ts"] == '"$oldest" "level=L2&limit=2000"
sleep 3

# 3. SIGTERM: the open windows written ------------------------------------
stop always
"$BIN" fsck --config "$DIR/always.yaml" > "$DIR/fsck.out" 2>&1 && st=0 || st=$?
if [ "$st" = 0 ]; then echo "ok   fsck: clean"; else echo "FAIL: fsck exit $st: $(cat "$DIR/fsck.out")"; fail=1; fi
says "$DIR/fsck.out" "fsck reads tier2-detail.ring" "tier2-detail.ring: "
says "$DIR/fsck.out" "fsck reads tier3-detail.ring" "tier3-detail.ring: "
says "$DIR/fsck.out" "tier2-detail.ring holds L2 detail" "folded), "
t1=$(last_of tier1.ring)
t2=$(last_of tier2-detail.ring)
t3=$(last_of tier3-detail.ring)
if [ -n "$t1" ] && [ "$t1" = "$t2" ] && [ "$t1" = "$t3" ]; then
    echo "ok   SIGTERM wrote the open windows: both detail rings end at $t1"
else
    echo "FAIL: the detail rings end at '$t2' and '$t3', tier1.ring at '$t1'"; fail=1
fi

# 4. suggest-rules on the per-disk history -----------------------------
# The disks the stored ticks have (a host with none: the file says so).
disks=$(python3 -c 'import json, sys
d = json.load(open(sys.argv[1]))
print(len({x["name"] for t in d["ticks"] for x in t.get("disks", [])}))' "$DIR/before.json")
if "$BIN" suggest-rules --config "$DIR/always.yaml" --window 1h > "$DIR/rules.lua" 2> "$DIR/err"; then
    if python3 -c 'import re, sys
text = open(sys.argv[1]).read()
if int(sys.argv[2]) == 0:
    sys.exit(0 if "-- No per-disk rules: no disk in the per-disk history" in text else 1)
m = re.search(r"^-- Per disk: (\d+) disks? in (\d+) ticks of the per-disk history\.$", text, re.M)
sys.exit(0 if m and int(m.group(1)) >= int(sys.argv[2]) and int(m.group(2)) >= 2 else 1)' \
            "$DIR/rules.lua" "$disks"; then
        echo "ok   suggest-rules: $(grep -E '^-- (Per disk|No per-disk)' "$DIR/rules.lua")"
    else
        echo "FAIL: suggest-rules wrote no per-disk section: $(tail -12 "$DIR/rules.lua")"; fail=1
    fi
else
    echo "FAIL: suggest-rules: $(cat "$DIR/err")"; fail=1
fi
# What --ai sends: each disk's busy percentage, the field named. A
# stand-in curl keeps the request's body and answers with a canned reply.
mkdir -p "$DIR/bin"
# shellcheck disable=SC2016 # the stand-in's own $1 and $2
printf '%s\n' '#!/bin/sh' \
    'while [ $# -gt 1 ]; do' \
    '    case "$1" in' \
    "        -d) cp \"\${2#@}\" '$DIR/body.json' ;;" \
    "        -o) cp '$DIR/ai_reply.json' \"\$2\" ;;" \
    '    esac' \
    '    shift' \
    'done' > "$DIR/bin/curl"
chmod +x "$DIR/bin/curl"
# shellcheck disable=SC2016 # a Markdown code block, not a command
printf '%s\n' '{"content":[{"type":"text","text":"```lua\nwatch(\"a\", { when = function() return cpu.total_percent > 95 end })\n```"}],"stop_reason":"end_turn"}' \
    > "$DIR/ai_reply.json"
if PATH="$DIR/bin:$PATH" ANTHROPIC_API_KEY=sk-smoke-not-a-key \
   "$BIN" suggest-rules --config "$DIR/always.yaml" --window 1h --ai > /dev/null 2> "$DIR/err"; then
    if python3 -c 'import json, sys
c = json.load(open(sys.argv[1]))["messages"][0]["content"]
sent = ".busy_percent n=" in c and "longest_above_90_s=" in c
sys.exit(0 if "disk.devices[\"<name>\"].busy_percent" in c and
         sent == (int(sys.argv[2]) > 0) else 1)' "$DIR/body.json" "$disks"; then
        echo "ok   suggest-rules --ai sends each disk's busy percentage"
    else
        echo "FAIL: suggest-rules --ai sent no disk: $(cut -c1-600 "$DIR/body.json")"; fail=1
    fi
elif grep -q "built without the LLM client" "$DIR/err"; then
    echo "ok   suggest-rules --ai: not in this build (ENABLE_LLM=OFF)"
else
    echo "FAIL: suggest-rules --ai: $(cat "$DIR/err")"; fail=1
fi

# 5. adaptive, idle: no detail stored -------------------------------------
config idle '  l1: { interval: 1 }'
start idle
sleep 3
stop idle
"$BIN" fsck --config "$DIR/idle.yaml" > "$DIR/fsck.out" 2>&1 || true
says "$DIR/fsck.out" "idle L1 ticks store no detail (tier3-detail)" "tier3-detail.ring: 0 records (L1 detail): ok"
says "$DIR/fsck.out" "idle L1 ticks store no detail (tier2-detail)" "tier2-detail.ring: 0 records (L2 detail): ok"
says "$DIR/fsck.out" "while tier3.ring has the L1 samples" "tier3.ring: "
"$BIN" suggest-rules --config "$DIR/idle.yaml" --window 1h > "$DIR/rules.lua" 2> "$DIR/err" || true
says "$DIR/rules.lua" "suggest-rules: no disk in the history of L1 ticks" \
    "-- No per-disk rules: no disk in the per-disk history of the window"

# 6. off ------------------------------------------------------------------
config off '  mode: always
  l3: { interval: 1 }' 'storage: { tier2_detail_max_mb: 0, tier3_detail_max_mb: 0 }'
start off
sleep 1.5
says "$DIR/off.log" "both sizes 0: said at start" \
    "budyk serve: the detail history is off (storage.tier2_detail_max_mb and tier3_detail_max_mb are 0)"
get "/api/detail" "$DIR/reply.json"
if [ "$(cat "$DIR/reply.json")" = '{"count":0,"ticks":[]}' ]; then
    echo "ok   /api/detail empty"
else
    echo "FAIL: /api/detail: $(cut -c1-300 "$DIR/reply.json")"; fail=1
fi
stop off
if [ -e "$DIR/off/tier2-detail.ring" ] || [ -e "$DIR/off/tier3-detail.ring" ]; then
    echo "FAIL: a detail ring was made with both sizes 0"; fail=1
else
    echo "ok   no detail ring made"
fi
"$BIN" suggest-rules --config "$DIR/off.yaml" --window 1h > "$DIR/rules.lua" 2> "$DIR/err" || true
says "$DIR/rules.lua" "suggest-rules: the per-disk history is off" \
    "-- No per-disk rules: the per-disk history is off"

if [ "$fail" = 0 ]; then
    echo "detail smoke test: PASS"
else
    echo "detail smoke test: FAIL"
fi
exit "$fail"
