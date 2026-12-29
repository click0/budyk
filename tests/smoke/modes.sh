#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# Per-level metric sets and collection.mode (spec §3.4.4), in three runs:
#
#   1. adaptive, L1 collecting `minimal` and L3 a list: the L1 records
#      hold only the minimal groups, a rule that reads disk is skipped at
#      L1 (logged once) and fires at L3; /api/levels names each set.
#   2. always: L3 with no client, its samples in the L3 ring and folded
#      into the L1 one.
#   3. on-demand: nothing collected until a client polls, then samples in
#      the hot buffer but none in the rings; collection stops again once
#      the client is gone (poller window + grace_period).
#   3c. adaptive: a busy watched file runs the rules on the files as it
#      changes, and collects and stores nothing for it (each change was a
#      tick: L1 at 4 Hz, a year of history gone in hours); a path not
#      there yet is seen as it is made (it waited for the next tick).
#   4. SIGHUP between ticks reloads the rules and does not end the sleep.
#
# A rule that logs on every tick counts the ticks collected.
#
#   tests/smoke/modes.sh path/to/budyk [port]

set -eu
BIN=${1:?usage: modes.sh path/to/budyk [port]}
PORT=${2:-18770}
DIR=$(mktemp -d)
PID=
trap 'kill "$PID" 2>/dev/null || true; rm -rf "$DIR"' EXIT
URL="http://127.0.0.1:$PORT"
fail=0

start() {   # start <run>: the daemon on $DIR/<run>.yaml, log in $DIR/<run>.log
    "$BIN" serve --config "$DIR/$1.yaml" > "$DIR/$1.log" 2>&1 &
    PID=$!
    i=0
    until curl -s -o /dev/null "$URL/api/health"; do
        i=$((i + 1))
        [ "$i" -lt 50 ] || { echo "daemon did not start"; cat "$DIR/$1.log"; exit 1; }
        sleep 0.1
    done
}
stop() {    # stop <run>
    kill -TERM "$PID"
    if ! wait "$PID"; then
        echo "FAIL: daemon exited non-zero ($1)"; fail=1
    fi
    PID=
    if grep -qE 'ERROR: (Address|Leak)Sanitizer|ThreadSanitizer|runtime error:' "$DIR/$1.log"; then
        echo "FAIL: sanitizer report ($1)"; fail=1
    fi
}
check() {   # check <description> <python condition on doc> <url path>
    # A failure says what failed: curl (its status and its error) or the
    # condition, and the reply's end too, where a cut one shows.
    got=0
    curl -sS "$URL$3" > "$DIR/check.json" 2> "$DIR/check.err" || got=$?
    if [ "$got" = 0 ] &&
       python3 -c "import json, sys; doc = json.load(open(sys.argv[1])); sys.exit(0 if ($2) else 1)" \
           "$DIR/check.json"; then
        echo "ok   $1"
    else
        echo "FAIL: $1 (GET $3: curl's status $got $(cat "$DIR/check.err"), $(($(wc -c < "$DIR/check.json"))) bytes:" \
             "$(cut -c1-600 "$DIR/check.json") ... $(tail -c 300 "$DIR/check.json"))"
        fail=1
    fi
}
ticks() { grep -c '^\[budyk\] tick$' "$DIR/$1.log" || true; }

cat > "$DIR/rules.lua" <<'EOF'
watch("tick", { when = function() return true end, action = "log", message = "tick" })
watch("io", { when = function() return disk.read_bytes_per_sec >= 0 end,
              action = "log", message = "io" })
watch("tamper", { when = function()
    for _, f in pairs(files) do if f.tampered then return true end end
    return false
end, action = "log", message = "tampered" })
EOF

# 1. adaptive with metric sets ---------------------------------------------
cat > "$DIR/sets.yaml" <<EOF
data_dir: $DIR/sets
listen: 127.0.0.1
port: $PORT
rules: { path: $DIR/rules.lua }
security: { file_watch: { enabled: true, paths: [$DIR/watched] } }
collection:
  l1: { interval: 1, metrics: minimal }
  l3: { interval: 1, grace_period: 1, metrics: [disk, net.interfaces] }
EOF
: > "$DIR/watched"
start sets
# Three L1 ticks (a loaded CI runner may stall a tick or two).
i=0
until [ "$(curl -s "$URL/api/range?level=L1" | grep -o '"ts":' | wc -l)" -ge 3 ]; do
    i=$((i + 1))
    [ "$i" -lt 150 ] || break
    sleep 0.1
done
MIN='["cpu", "mem", "swap", "load", "uptime"]'
check "/api/levels: L1 collects the minimal set" \
      "doc[0]['name'] == 'L1' and doc[0]['metrics'] == $MIN and doc[0]['collects']" /api/levels
check "/api/levels: L3 the list, with its groups" \
      "doc[2]['metrics'] == ['cpu', 'mem', 'swap', 'load', 'disk', 'net', 'uptime', 'net.interfaces']" \
      /api/levels
# file_watch, when enabled, is in every sample whatever the level.
MINFW='["cpu", "mem", "swap", "load", "file_watch", "uptime"]'
check "the L1 records hold the minimal groups (and file_watch) only" \
      "len(doc['samples']) >= 2 and all(set(s['groups']) <= set($MINFW) for s in doc['samples']) \
       and doc['samples'][-1]['groups'] == $MINFW" "/api/range?level=L1"
n=$(grep -c "rule 'io' skipped while the level does not collect what it reads: .*disk is not collected at this level" "$DIR/sets.log" || true)
if [ "$n" = 1 ] && ! grep -q '^\[budyk\] io$' "$DIR/sets.log"; then
    echo "ok   the rule reading disk is skipped at L1, logged once"
else
    echo "FAIL: expected one skip line and no fire at L1, got $n skip line(s)"; fail=1
fi
# A dashboard polls /api/samples and opens a WebSocket a moment later:
# two wake-ups, but no two ticks closer than the minimum gap (a rate over
# a few ms read 100% for a core).
python3 - "$PORT" <<'EOF2'
import base64, os, socket, sys, time, urllib.request
port = int(sys.argv[1])
urllib.request.urlopen("http://127.0.0.1:%d/api/samples" % port).read()
s = socket.create_connection(("127.0.0.1", port))
s.send(("GET /api/ws HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n"
        % base64.b64encode(os.urandom(16)).decode()).encode())
time.sleep(2)
s.close()
EOF2
ts=$(for l in L1 L3; do curl -s "$URL/api/range?level=$l"; echo; done)
if echo "$ts" | python3 -c '
import json, sys
t = sorted(int(s["ts"]) for line in sys.stdin if line.strip()
           for s in json.loads(line)["samples"] if not s.get("folded"))
gaps = [b - a for a, b in zip(t, t[1:])]
sys.exit(0 if len(t) >= 4 and min(gaps) >= 200000000 else ("gaps (ns): %s" % gaps))'; then
    echo "ok   two wake-ups at once: no ticks closer than the minimum gap"
else
    echo "FAIL: ticks too close together"; fail=1
fi
# The tick a client woke collected L3's set, not that of the L1 it slept
# at: its disk and net are a baseline.
check "the first L3 sample has L3's set, disk and net as a baseline" \
      "[s.get('baseline') for s in doc['samples'] if s['level'] == 3][:1] == [['disk', 'net']]" \
      /api/samples
# A poller holds L3; its second tick has disk (the first read is a baseline).
for _ in 1 2 3; do curl -s -o /dev/null "$URL/api/samples"; sleep 1; done
check "at L3 the samples have the L3 list's groups, the detail its list" \
      "doc['samples'][-1]['level'] == 3 and \
       doc['samples'][-1]['groups'] == ['cpu', 'mem', 'swap', 'load', 'disk', 'net', 'file_watch', 'uptime'] and \
       doc['detail']['collected'] == ['net.interfaces'] and doc['detail']['cores'] == []" /api/samples
if grep -q '^\[budyk\] io$' "$DIR/sets.log"; then
    echo "ok   the rule fires at L3"
else
    echo "FAIL: the rule reading disk never fired at L3"; fail=1
fi
stop sets

# 2. always -----------------------------------------------------------------
cat > "$DIR/always.yaml" <<EOF
data_dir: $DIR/always
listen: 127.0.0.1
port: $PORT
rules: { path: $DIR/rules.lua }
collection:
  mode: always
  l1: { interval: 2 }
  l3: { interval: 1 }
EOF
start always
i=0
until curl -s "$URL/api/range?level=L1" | grep -q '"folded":true'; do
    i=$((i + 1))
    [ "$i" -lt 60 ] || break
    sleep 0.1
done
check "always: L3 samples with no client" \
      "len(doc['samples']) >= 2 and all(s['level'] == 3 for s in doc['samples'])" "/api/range?level=L3"
check "always: folded into the L1 ring" \
      "len(doc['samples']) >= 1 and all(s.get('folded') for s in doc['samples'])" "/api/range?level=L1"
grep -q "collection.mode always: collecting at L3 all the time" "$DIR/always.log" ||
    { echo "FAIL: the mode is not logged"; fail=1; }
stop always

# 3. on-demand --------------------------------------------------------------
# The rules above, and one that escalates on a watched file's second
# change (the first is for the checks before, with nothing collected).
{ cat "$DIR/rules.lua"; cat <<'EOF'
watch("tamper_escalate", { when = function()
    for _, f in pairs(files) do if f.tampered and f.modifies >= 2 then return true end end
    return false
end, action = function() escalate("L3", 3) end })
EOF
} > "$DIR/rules_od.lua"
cat > "$DIR/ondemand.yaml" <<EOF
data_dir: $DIR/ondemand
listen: 127.0.0.1
port: $PORT
rules: { path: $DIR/rules_od.lua }
security: { file_watch: { enabled: true, paths: [$DIR/watched_od] } }
collection:
  mode: on-demand
  l1: { interval: 3 }                        # longer than the rule's escalate() below
  l3: { interval: 1, grace_period: 1 }
EOF
: > "$DIR/watched_od"
start ondemand
sleep 2
if [ "$(ticks ondemand)" = 0 ]; then
    echo "ok   on-demand: nothing collected without a client"
else
    echo "FAIL: on-demand collected $(ticks ondemand) tick(s) with no client"; fail=1
fi
# A watched file's change is reported with no client connected: the
# watcher was read only on a collecting tick, so it waited for a
# dashboard (and the kernel's event queue filled meanwhile).
echo changed >> "$DIR/watched_od"
sleep 4                                      # the idle tick is every 3 s
if grep -q '^\[budyk\] tampered$' "$DIR/ondemand.log"; then
    echo "ok   on-demand: a watched file's change is reported with no client"
else
    echo "FAIL: on-demand: a watched file's change waited for a client"; fail=1
fi
check "on-demand: L1 and L2 do not collect" \
      "[l['collects'] for l in doc[:3]] == [False, False, True]" /api/levels
# The poll wakes the loop as it is answered: a tick may just make it in.
check "on-demand: the first poll finds at most the tick it woke" "doc['count'] <= 1" /api/samples
for _ in 1 2 3; do sleep 1; curl -s -o /dev/null "$URL/api/samples"; done
check "on-demand: a poller gets L3 samples" \
      "doc['count'] >= 2 and doc['samples'][-1]['level'] == 3" /api/samples
check "on-demand: nothing in the rings" "doc['count'] == 0" "/api/range?level=all"
# The poller window (5 s) and grace_period (1 s) after the last poll.
sleep 8
before=$(ticks ondemand)
sleep 2.5
after=$(ticks ondemand)
if [ "$before" -ge 3 ] && [ "$before" = "$after" ]; then
    echo "ok   on-demand: collection stops once the client is gone ($before ticks)"
else
    echo "FAIL: on-demand ticks: $before, then $after 2.5 s later"; fail=1
fi
# Back after the gap: the first read is a baseline, not CPU, disk and net
# rates averaged over the idle minutes. The poll wakes the loop; the gap
# is looked for in the samples themselves, over 3 s with a tick a second:
# the woken tick may make it into that poll's own answer, and the sample
# after "the newest before it" was then the second one.
curl -s -o /dev/null "$URL/api/samples"
sleep 1.5
check "on-demand: the first sample after a gap is a baseline" \
      "[s.get('baseline', []).count('cpu') for p, s in zip(doc['samples'], doc['samples'][1:]) if s['ts'] - p['ts'] > 3e9] == [1]" /api/samples
grep -q "collection.mode on-demand: collecting only while a client is connected" "$DIR/ondemand.log" ||
    { echo "FAIL: the mode is not logged"; fail=1; }
# An escalate() from a file-watch rule, with no client: the idle tick
# chose its L1 sleep before the rules ran and never looked again, so the
# request (3 s here, 60 s for `{ alert, escalate }`, both under the L1
# interval) had expired when it woke, and nothing was collected. The
# "io" rule reads a disk rate: it fires on a collected L3 sample with
# the rates in, not on the idle tick's file-watch sample (the "tick"
# rule fires on that one too).
io_lines() { grep -c '^\[budyk\] io$' "$DIR/ondemand.log" || true; }
sleep 8                                      # past the poller window and the grace: idle again
before=$(io_lines)
echo changed >> "$DIR/watched_od"
sleep 7                                      # an idle tick sees it within 3 s, then 3 s of L3
after=$(io_lines)
if [ "$after" -gt "$before" ]; then
    echo "ok   on-demand: escalate() from a file-watch rule collects with no client ($((after - before)) L3 sample(s) with rates)"
else
    echo "FAIL: on-demand: escalate() from a file-watch rule collected nothing ($before io line(s) before and after)"; fail=1
fi
stop ondemand

# 3b. on-demand: a watched file's change wakes the sleep --------------------
# The watcher's descriptor is in the sleep's poll(). The change was seen
# at the next tick: in on-demand mode with no client up to the L1
# interval later (5 minutes by default), while the changelog said
# "reported when it happens". The idle tick here is every 20 s.
cat > "$DIR/odwake.yaml" <<EOF
data_dir: $DIR/odwake
listen: 127.0.0.1
port: $PORT
rules: { path: $DIR/rules.lua }
security: { file_watch: { enabled: true, paths: [$DIR/watched_w] } }
collection:
  mode: on-demand
  l1: { interval: 20 }
EOF
: > "$DIR/watched_w"
start odwake
sleep 1
echo changed >> "$DIR/watched_w"
i=0
until grep -q '^\[budyk\] tampered$' "$DIR/odwake.log"; do
    i=$((i + 1))
    [ "$i" -lt 30 ] || break
    sleep 0.1
done
if grep -q '^\[budyk\] tampered$' "$DIR/odwake.log"; then
    echo "ok   on-demand: a watched file's change wakes the sleep (seen within $((i / 10)).$((i % 10)) s, the idle tick every 20 s)"
else
    echo "FAIL: on-demand: a watched file's change waited for the idle tick (not seen in 3 s)"; fail=1
fi
stop odwake

# 3d. on-demand: a file-watch escalate() counts each cooldown once -----------
# An escalate() off the watched files makes the idle tick collect at once.
# That collecting tick counts the rules' cooldowns down; the idle tick used
# to count them a second time (its own count_down before it escalated), so a
# rule in cooldown aged two of its for_ticks for the one escalation. A rule R
# with cooldown 2 fires about every third collecting tick when the count is
# right; the double-count fired it every other one. Six changes, each its own
# escalation back from idle, and R must not have fired more than the collects
# allow. The default metric sets (a full L3 sample), so the tick is as long as
# the bug needed to leave a change waiting at the idle tick's read.
cat > "$DIR/rules_cd.lua" <<EOF
watch("tick", { when = function() return true end, action = "log", message = "tick", cooldown = 0 })
watch("R",    { when = function() return true end, action = "log", message = "RFIRE", cooldown = 2 })
watch("esc",  { when = function() return files["$DIR/watched_cd"].tampered end,
                action = function() escalate("L3", 1) end })
EOF
cat > "$DIR/cd.yaml" <<EOF
data_dir: $DIR/cd
listen: 127.0.0.1
port: $PORT
rules: { path: $DIR/rules_cd.lua }
security: { file_watch: { enabled: true, paths: [$DIR/watched_cd] } }
collection:
  mode: on-demand
  l1: { interval: 2 }
  l3: { interval: 1, grace_period: 1 }
EOF
: > "$DIR/watched_cd"
start cd
sleep 1
n=0
while [ "$n" -lt 6 ]; do printf 'x%s' "$n" >> "$DIR/watched_cd"; n=$((n + 1)); sleep 4; done
sleep 1
cd_collects=$(grep -c '^\[budyk\] tick$' "$DIR/cd.log" || true)
cd_rfires=$(grep -c '^\[budyk\] RFIRE$' "$DIR/cd.log" || true)
# Counted once per tick, R fires about every third collect (cooldown 2), so
# 2*fires stays below the collects; the double-count ages the cooldown twice
# as fast and fires reach collects/2 (2*fires == collects). The fix can only
# count once per tick, so it never reaches that ratio whatever the timing.
if [ "$cd_collects" -ge 6 ] && [ "$((2 * cd_rfires))" -lt "$cd_collects" ]; then
    echo "ok   on-demand: a file-watch escalate() counts each cooldown once ($cd_rfires fire(s), $cd_collects collect(s))"
else
    echo "FAIL: on-demand: cooldown double-counted on a file-watch escalate() ($cd_rfires fire(s), $cd_collects collect(s))"; fail=1
fi
stop cd

# 3c. adaptive: a watched file's change between ticks -------------------------
# L1 every 300 s: the first tick, then a write every 0.3 s for 3.6 s. The
# rules on the files see the writes (`seen`), `tick` (return true) and
# the L1 ring do not: one tick, one record. A path under a directory not
# there yet is made after: `made` within 2 s (its entry is in `files`
# from the start, so the rule reads it before it exists).
mkdir -p "$DIR/fw"
cat > "$DIR/rules_fw.lua" <<EOF
watch("tick", { when = function() return true end, action = "log", message = "tick", cooldown = 0 })
watch("seen", { when = function() return files["$DIR/fw/busy"].tampered end,
                action = "log", message = "seen", cooldown = 0 })
watch("made", { when = function() return files["$DIR/fw/later/file"].tampered end,
                action = "log", message = "made", cooldown = 0 })
EOF
cat > "$DIR/busy.yaml" <<EOF
data_dir: $DIR/busy
listen: 127.0.0.1
port: $PORT
rules: { path: $DIR/rules_fw.lua }
security: { file_watch: { enabled: true, paths: [$DIR/fw/busy, $DIR/fw/later/file] } }
collection:
  l1: { interval: 300 }
EOF
: > "$DIR/fw/busy"
start busy
i=0
until [ "$(ticks busy)" -ge 1 ]; do
    i=$((i + 1))
    [ "$i" -lt 50 ] || break
    sleep 0.1
done
n=0
while [ "$n" -lt 12 ]; do
    echo "write $n" >> "$DIR/fw/busy"
    sleep 0.3
    n=$((n + 1))
done
sleep 0.5
seen=$(grep -c '^\[budyk\] seen$' "$DIR/busy.log" || true)
if [ "$(ticks busy)" = 1 ] && [ "$seen" -ge 5 ]; then
    echo "ok   adaptive: 12 writes to a watched file: $seen rule pass(es) on the files, 1 tick"
else
    echo "FAIL: adaptive: 12 writes to a watched file: $(ticks busy) tick(s), $seen pass(es) of the files rule"; fail=1
fi
check "adaptive: the writes stored nothing (one L1 record)" "doc['count'] == 1" "/api/range?level=L1"
grep -q "file_watch active on 1 path(s), 1 not there yet" "$DIR/busy.log" ||
    { echo "FAIL: the start-up line does not count the path not there yet"; fail=1; }
mkdir "$DIR/fw/later"
sleep 0.3
: > "$DIR/fw/later/file"
i=0
until grep -q '^\[budyk\] made$' "$DIR/busy.log"; do
    i=$((i + 1))
    [ "$i" -lt 20 ] || break
    sleep 0.1
done
if grep -q '^\[budyk\] made$' "$DIR/busy.log"; then
    echo "ok   adaptive: a path not there yet is seen as it is made ($((i / 10)).$((i % 10)) s; the tick is every 300 s)"
else
    echo "FAIL: adaptive: a path made under a new directory not seen in 2 s"; fail=1
fi
if grep -q "when failed" "$DIR/busy.log"; then
    echo "FAIL: a rule on files failed: $(grep -m1 'when failed' "$DIR/busy.log")"; fail=1
fi
stop busy

# 4. SIGHUP between ticks ---------------------------------------------------
# The rules are reloaded at once, and the sleep goes on: SIGHUP used to end
# it, and the tick right after the last one stored rates over a few ms.
cat > "$DIR/hup.yaml" <<EOF
data_dir: $DIR/hup
listen: 127.0.0.1
port: $PORT
rules: { path: $DIR/hup.lua }
collection:
  l1: { interval: 4 }
EOF
echo 'watch("tick", { when = function() return true end, action = "log", message = "tick", cooldown = 0 })' \
    > "$DIR/hup.lua"
start hup
sleep 1                                      # the first L1 tick is in
before=$(ticks hup)
kill -HUP "$PID"
sleep 1.5
after=$(ticks hup)
if grep -q 'rules reloaded' "$DIR/hup.log" && [ "$before" -ge 1 ] && [ "$after" = "$before" ]; then
    echo "ok   SIGHUP reloads the rules without an extra tick ($before tick(s))"
else
    echo "FAIL: SIGHUP: $before tick(s) before, $after 1.5 s after (or no reload)"; fail=1
fi
stop hup

# 5. A tick longer than its level's interval is said -------------------------
# The period is the tick's length then, and the rates are over it: a CI
# host ticked a 100 ms level at 2 Hz for a minute, with nothing to tell
# why. 120 rules that each spend most of the instruction limit make a
# tick of some 200 ms against a 100 ms level.
: > "$DIR/slow.lua"
i=0
while [ "$i" -lt 120 ]; do
    echo "watch('burn$i', { when = function() local x = 0 for k = 1, 250000 do x = x + k end return false end, cooldown = 0 })" >> "$DIR/slow.lua"
    i=$((i + 1))
done
cat > "$DIR/slow.yaml" <<EOF
data_dir: $DIR/slow
listen: 127.0.0.1
port: $PORT
rules: { path: $DIR/slow.lua }
collection:
  l1: { interval: 1 }
  levels:
    - { name: fast, interval: 0.1, priority: 40, when: "true", storage_mb: 1 }
EOF
start slow
# The line comes once the first such tick is over: 7 s on the emulated
# arm64 CI, 0.2 s here.
i=0
until grep -q "a tick took [0-9]* ms .*longer than the level's interval (fast: 100 ms)" "$DIR/slow.log"; do
    i=$((i + 1))
    [ "$i" -lt 200 ] || break
    sleep 0.1
done
if grep -q "a tick took [0-9]* ms .*longer than the level's interval (fast: 100 ms)" "$DIR/slow.log"; then
    echo "ok   a tick longer than its level's interval is said: $(grep -o 'a tick took [0-9]* ms (collecting [0-9]* ms' "$DIR/slow.log" | head -1)"
else
    echo "FAIL: a tick longer than its level's interval was not said in 20 s"; fail=1
fi
stop slow

if [ "$fail" -ne 0 ]; then
    for f in sets always ondemand odwake busy hup slow; do
        [ -f "$DIR/$f.log" ] && { echo "--- $f.log ---"; cat "$DIR/$f.log"; }
    done
    exit 1
fi
echo "modes smoke test: PASS"
