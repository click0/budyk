#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# Smoke test for `budyk serve`: the part of the daemon unit tests don't
# reach (HTTP server, WebSocket hub, collection loop, signals). Starts the
# daemon with a custom level and a rule, exercises every endpoint plus a
# WebSocket client and SIGHUP, then stops it with SIGTERM.
#
# Fails if any request gets an unexpected status, the daemon doesn't exit
# 0, or its log has a sanitizer report — so run it against an
# ENABLE_SANITIZERS=ON build to catch memory errors and UB in main.cpp.
#
#   tests/smoke/serve.sh path/to/budyk [port]

set -eu
BIN=${1:?usage: serve.sh path/to/budyk [port]}
PORT=${2:-18765}
DIR=$(mktemp -d)
BUSY_PID=
HOOK_PID=
trap 'kill "$PID" $BUSY_PID $HOOK_PID 2>/dev/null || true; rm -rf "$DIR"' EXIT

# The alert channels' far end: a stand-in for a webhook, Slack and
# PagerDuty on a port of its own, each request it gets a line of JSON in
# hooks.jsonl (its path, Authorization and body).
python3 - "$DIR/hooks.jsonl" "$DIR/hooks.port" > "$DIR/hooks.log" 2>&1 <<'EOF' &
import http.server, json, os, sys
rec, portfile = sys.argv[1], sys.argv[2]
class H(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
        with open(rec, "a") as f:
            f.write(json.dumps({"path": self.path, "auth": self.headers.get("Authorization", ""),
                                "body": body.decode("utf-8", "replace")}) + "\n")
        self.send_response(202 if self.path == "/v2/enqueue" else 200)   # PagerDuty's 202
        self.send_header("Content-Length", "0")
        self.end_headers()
    def log_message(self, *args):
        pass
srv = http.server.HTTPServer(("127.0.0.1", 0), H)
with open(portfile + ".tmp", "w") as f:
    f.write(str(srv.server_address[1]))
os.rename(portfile + ".tmp", portfile)
srv.serve_forever()
EOF
HOOK_PID=$!
i=0
until [ -s "$DIR/hooks.port" ]; do
    i=$((i + 1))
    [ "$i" -lt 50 ] || { echo "the alert channels' stand-in did not start: $(cat "$DIR/hooks.log")"; exit 1; }
    sleep 0.1
done
HOOKS=http://127.0.0.1:$(cat "$DIR/hooks.port")

# data_dir does not exist yet: the daemon creates it (mode 0750).
cat > "$DIR/config.yaml" <<EOF
data_dir: $DIR/data
listen: 127.0.0.1
port: $PORT
rules: { path: $DIR/rules.lua }
collection:
  l1: { interval: 2 }
  l3: { interval: 1, grace_period: 2 }
  levels:
    - { name: burst, interval: 0.3, priority: 40, when: "load.avg_1m >= 0", hold: 1, storage_mb: 1 }
alerts:
  channels:
    - { name: hook, type: webhook, url: "$HOOKS/hook", token: "smoke token" }
    - { name: chat, type: slack, url: "$HOOKS/services/T0/B0/X" }
    - { name: pd, type: PagerDuty, url: "$HOOKS/v2/enqueue", token: R0UT1NG }
EOF
cat > "$DIR/rules.lua" <<'EOF'
n = 0
watch("tick", { when = function() n = n + 1; return true end, action = "log", message = "tick", cooldown = 2 })
watch("esc",  { when = function() return n == 3 end, action = function() escalate("L3", 2) end })
beats = 0
watch("beat", { when = function() beats = beats + 1; return beats % 2 == 0 end,
                severity = "critical", message = "every other tick", cooldown = 0 })
EOF

# The rules file is left group/world-writable on purpose: the daemon
# must warn about it (whoever can write it runs Lua as the daemon).
chmod 666 "$DIR/rules.lua"

# stdout apart: the rules' log lines (print(), the "log" action) are the
# daemon's log, stderr; on stdout, `serve 2>>budyk.log` lost them.
"$BIN" serve --config "$DIR/config.yaml" > "$DIR/stdout" 2> "$DIR/log" &
PID=$!

# Wait for the HTTP server.
i=0
until curl -s -o /dev/null "http://127.0.0.1:$PORT/api/health"; do
    i=$((i + 1))
    [ "$i" -lt 50 ] || { echo "daemon did not start"; cat "$DIR/log"; exit 1; }
    sleep 0.1
done

fail=0
if grep -q "rules file '$DIR/rules.lua' is writable by group or others" "$DIR/log"; then
    echo "ok   warned about the world-writable rules file"
else
    echo "FAIL: no warning about the world-writable rules file"; fail=1
fi
if grep -q "created data_dir '$DIR/data'" "$DIR/log" && [ -d "$DIR/data" ] &&
   [ "$(stat -c %a "$DIR/data" 2>/dev/null || stat -f %Lp "$DIR/data")" = 750 ]; then
    echo "ok   created the missing data_dir, mode 0750"
else
    echo "FAIL: data_dir was not created (or not 0750)"; fail=1
fi
ring_mode=$(stat -c %a "$DIR/data/tier1.ring" 2>/dev/null || stat -f %Lp "$DIR/data/tier1.ring")
if [ "$ring_mode" = 600 ]; then
    echo "ok   ring files are 0600"
else
    echo "FAIL: tier1.ring has mode $ring_mode, expected 600"; fail=1
fi
# Numbers on the command line are parsed whole (atoi() read "99999" as
# a port and "5s" as 5 ms): a bad one is an error that names it.
cli_rejects() {   # cli_rejects <expected message> <args...>
    msg=$1; shift
    # In the background with a bound: a `serve` that is wrongly taken
    # runs as a daemon for ever.
    "$BIN" "$@" > /dev/null 2> "$DIR/cli.err" < /dev/null &
    cpid=$!
    i=0
    while kill -0 "$cpid" 2>/dev/null && [ "$i" -lt 50 ]; do i=$((i + 1)); sleep 0.1; done
    if kill -0 "$cpid" 2>/dev/null; then
        kill "$cpid"; wait "$cpid" 2>/dev/null
        echo "FAIL: budyk $* kept running"; fail=1
    elif wait "$cpid"; then
        echo "FAIL: budyk $* succeeded"; fail=1
    elif ! grep -qF -- "$msg" "$DIR/cli.err"; then
        echo "FAIL: budyk $*: no '$msg' in: $(cat "$DIR/cli.err")"; fail=1
    else
        echo "ok   budyk $* -> rejected"
    fi
}
cli_rejects "--port wants a number from 1 to 65535, got '99999'" tui --port 99999
cli_rejects "--timeout wants milliseconds (-1 for none), got '5s'" watch-files --timeout 5s "$DIR"
# A flag without its value was "unknown arg '--config'"; a key for a
# request that is not made was taken in silence.
cli_rejects "--config needs a value" serve --config
cli_rejects "--port needs a value" tui --port
cli_rejects "--config needs a value" fsck --config
cli_rejects "--api-key goes with --ai" suggest-rules --config "$DIR/config.yaml" --api-key x
# A password required with no hash started a dashboard nobody could log
# in to; a data_dir whose parent is missing was "cannot lock budyk.lock".
printf 'data_dir: %s/d2\nport: %d\nweb: { auth: { enabled: true } }\n' "$DIR" "$PORT" > "$DIR/nohash.yaml"
cli_rejects "web.auth.password_hash is empty: nobody could log in" serve --config "$DIR/nohash.yaml"
printf 'data_dir: %s/no/parent\nport: %d\n' "$DIR" "$PORT" > "$DIR/noparent.yaml"
cli_rejects "its parent directory does not exist" serve --config "$DIR/noparent.yaml"
# help and the version under their usual spellings (they were "unknown
# command", exit 1).
for a in help --help -h; do
    if "$BIN" "$a" 2>/dev/null | grep -q '^Usage:'; then echo "ok   budyk $a -> usage, exit 0"
    else echo "FAIL: budyk $a"; fail=1; fi
done
if [ "$("$BIN" --version)" = "$("$BIN" version)" ]; then echo "ok   budyk --version = budyk version"
else echo "FAIL: budyk --version"; fail=1; fi

expect() {   # expect <status> <path>
    got=$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$PORT$2")
    if [ "$got" != "$1" ]; then
        echo "FAIL $2: expected $1, got $got"; fail=1
    else
        echo "ok   $2 -> $got"
    fi
}
expect 200 /
expect 200 /api/health
expect 200 /api/samples
expect 200 /api/levels
expect 200 /api/alerts
expect 200 "/api/range?level=all"
expect 200 "/api/range?level=burst"
expect 404 "/api/range?level=nope"
expect 200 "/api/range?tier=2&since=1&until=99999999999999999999999&limit=0"
expect 404 /nope
# DNS rebinding: listening on loopback without a password, a request sent
# to a name budyk does not answer to (a page that pointed its own name at
# 127.0.0.1) is refused; localhost and the address are its own.
for h in "evil.example:$PORT" "localhost:$PORT" "127.0.0.1:$PORT"; do
    got=$(curl -s -o /dev/null -w '%{http_code}' -H "Host: $h" "http://127.0.0.1:$PORT/api/samples")
    want=200; [ "$h" = "evil.example:$PORT" ] && want=403
    if [ "$got" = "$want" ]; then
        echo "ok   /api/samples with Host $h -> $got"
    else
        echo "FAIL /api/samples with Host $h: expected $want, got $got"; fail=1
    fi
done
if curl -s "http://127.0.0.1:$PORT/api/health" |
   python3 -c 'import json, socket, sys; sys.exit(json.load(sys.stdin)["hostname"] != socket.gethostname())'; then
    echo "ok   /api/health names the host"
else
    echo "FAIL: /api/health has no or another hostname"; fail=1
fi

# A WebSocket client that reads frames for a while, and one that drops
# mid-way. The frames carry samples and, from the "beat" rule, alerts
# (spec §3.6.4: an alert is a WS event).
python3 - "$PORT" > "$DIR/ws.out" 2>&1 <<'EOF' || { echo "FAIL: websocket client: $(cat "$DIR/ws.out")"; fail=1; }
import base64, os, socket, sys, time
port = int(sys.argv[1])
def connect():
    s = socket.create_connection(("127.0.0.1", port))
    key = base64.b64encode(os.urandom(16)).decode()
    s.send(("GET /api/ws HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\n"
            "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n" % key).encode())
    return s
s = connect()
s.settimeout(0.2)
buf = b""
while b"\r\n\r\n" not in buf:
    buf += s.recv(4096)
head, buf = buf.split(b"\r\n\r\n", 1)
if not head.startswith(b"HTTP/1.1 101"):
    sys.exit("websocket handshake failed")
frames, end = [], time.time() + 2.5
while time.time() < end:
    try:
        chunk = s.recv(65536)
        if not chunk:
            break
        buf += chunk
    except socket.timeout:
        pass
    while len(buf) >= 2:            # server frames: unmasked
        n, off = buf[1] & 0x7f, 2
        if n == 126:
            if len(buf) < 4: break
            n, off = int.from_bytes(buf[2:4], "big"), 4
        elif n == 127:
            if len(buf) < 10: break
            n, off = int.from_bytes(buf[2:10], "big"), 10
        if len(buf) < off + n: break
        frames.append(buf[off:off + n].decode())
        buf = buf[off + n:]
s.close()
connect().close()
junk = socket.create_connection(("127.0.0.1", port))
junk.send(b"\x00\xff not http\r\n\r\n")
junk.close()
alerts = [f for f in frames if f.startswith('{"count":') and '"alerts":[' in f]
if not any('"samples":[' in f for f in frames) or not alerts:
    sys.exit("frames: %d, with alerts: %d" % (len(frames), len(alerts)))
if '"rule":"beat"' not in alerts[0] or '"severity":"critical"' not in alerts[0]:
    sys.exit("alert frame: " + alerts[0])
print("ok   the WebSocket carries samples and alert events")
EOF
cat "$DIR/ws.out"
if curl -s "http://127.0.0.1:$PORT/api/alerts" | grep -q '"rule":"beat","message":"every other tick"' &&
   grep -q 'budyk alert: critical beat: every other tick' "$DIR/log"; then
    echo "ok   alerts are logged and kept for /api/alerts"
else
    echo "FAIL: no beat alert in /api/alerts or in the log"; fail=1
fi
# The alert channels: the webhook with its token, Slack and PagerDuty,
# each sent the beat alert, with this host's name where the channel says
# where an alert came from. Their sends run on the alerts' thread, so
# the stand-in's record is waited for.
if grep -q 'registered 3 alert channel(s)' "$DIR/log" &&
   python3 - "$DIR/hooks.jsonl" > "$DIR/hooks.out" 2>&1 <<'EOF'; then
import json, socket, sys, time
host = socket.gethostname()
def check(r):
    b = json.loads(r["body"])
    if r["path"] == "/hook":
        return (r["auth"] == "Bearer smoke token" and b["source"] == "budyk" and
                b["host"] == host and b["rule"] == "beat" and b["severity"] == "critical" and
                b["message"] == "every other tick" and abs(b["time"] - time.time()) < 600)
    if r["path"] == "/services/T0/B0/X":
        return (b["text"] == "[critical] beat" and
                b["attachments"][0]["text"] == "every other tick")
    if r["path"] == "/v2/enqueue":
        p = b["payload"]
        return (b["routing_key"] == "R0UT1NG" and b["event_action"] == "trigger" and
                b["dedup_key"] == "budyk:%s:beat" % host and p["source"] == host and
                p["severity"] == "critical" and p["summary"] == "[critical] beat: every other tick")
    return False
end = time.time() + 15
seen, bad = set(), []
while time.time() < end and (len(seen) < 3 or bad):
    seen, bad = set(), []
    try:
        lines = open(sys.argv[1]).read().splitlines()
    except OSError:
        lines = []
    for line in lines:
        r = json.loads(line)
        (seen.add(r["path"]) if check(r) else bad.append(line))
    if len(seen) == 3 and not bad:
        break
    time.sleep(0.2)
if len(seen) < 3 or bad:
    sys.exit("got %s; wrong: %s" % (sorted(seen), bad[:2]))
EOF
    echo "ok   the beat alert reached the webhook, Slack and PagerDuty, with the host's name"
else
    echo "FAIL: alert channels: $(cat "$DIR/hooks.out")"; grep "budyk alert: channel" "$DIR/log" | head -3; fail=1
fi
if grep -q "budyk alert: channel '\(hook\|chat\|pd\)'" "$DIR/log"; then
    echo "FAIL: a channel's send failed: $(grep -m1 "budyk alert: channel" "$DIR/log")"; fail=1
fi
if grep -q '^\[budyk\] tick$' "$DIR/log" && [ ! -s "$DIR/stdout" ]; then
    echo "ok   the rules' log lines go to the daemon's log (stderr)"
else
    echo "FAIL: the \"log\" action's line not on stderr alone: $(head -c 300 "$DIR/stdout")"; fail=1
fi

# The dashboard's rule suggestions: POST starts `budyk suggest-rules
# --json` over the daemon's own rings, a child of the daemon (the
# sanitizers' build too: no address-space cap on it), GET says how it
# went. The L1 ring has a record every 2 s by now; one try more if not.
sugg_try=0
while :; do
    sugg_try=$((sugg_try + 1))
    code=$(curl -s -o "$DIR/sugg" -w '%{http_code}' -X POST \
        "http://127.0.0.1:$PORT/api/suggest?window=1h")
    i=0
    while [ "$code" = 202 ] && [ "$i" -lt 600 ] &&
          curl -s -o "$DIR/sugg" "http://127.0.0.1:$PORT/api/suggest" &&
          grep -q '"state":"running"' "$DIR/sugg"; do
        i=$((i + 1)); sleep 0.1
    done
    if [ "$sugg_try" -lt 3 ] && grep -q '"error":"no samples' "$DIR/sugg"; then sleep 3; continue; fi
    break
done
if [ "$code" = 202 ] && python3 - "$DIR/sugg" > "$DIR/sugg.out" 2>&1 <<'EOF'
import json, sys
d = json.load(open(sys.argv[1]))
if d.get("state") != "done":
    sys.exit("state %s: %s" % (d.get("state"), d.get("error")))
r = d["result"]
rules = [i for i in r["items"] if i["rule"]]
if r["window"] != "1h" or r["samples"] < 1 or not rules:
    sys.exit("result: %s" % json.dumps(r)[:300])
if not r["header"].startswith("-- AI-suggested rules (Tier A") or \
   any("watch(" not in i["text"] or not i["about"] for i in rules):
    sys.exit("items: %s" % json.dumps(r)[:300])
print("ok   /api/suggest: %d rules from %d samples, run by the daemon" % (len(rules), r["samples"]))
EOF
then
    cat "$DIR/sugg.out"
else
    echo "FAIL: /api/suggest ($code): $(cat "$DIR/sugg.out" 2>/dev/null) $(head -c 300 "$DIR/sugg")"; fail=1
fi
if pgrep -f "suggest-rules --config $DIR" > /dev/null 2>&1; then
    echo "FAIL: the suggestions' child is still running"; fail=1
fi

# The per-entity detail (cores, disks, interfaces, filesystems) rides
# along with /api/samples: one core at least, the filesystems the totals
# counted.
if curl -s "http://127.0.0.1:$PORT/api/samples" | python3 -c '
import json, sys
doc = json.load(sys.stdin)
d, s = doc["detail"], doc["samples"][-1]
assert len(d["cores"]) >= 1 and len(d["cores"]) == s["cpu"]["count"], d["cores"]
assert len(d["filesystems"]) == s["fs"]["count"], (d["filesystems"], s["fs"])
assert all(m["mount"].startswith("/") for m in d["filesystems"])
assert isinstance(d["disks"], list) and isinstance(d["interfaces"], list)
'; then
    echo "ok   /api/samples carries the per-entity detail"
else
    echo "FAIL: no or inconsistent detail in /api/samples"; fail=1
fi

# The top processes: a busy one named with a byte that is not UTF-8 (any
# user can name a process so) is listed first, its name with U+FFFD, and
# the JSON, a WebSocket text frame's too, stays valid UTF-8. A copy, not
# a symlink: FreeBSD names a process after the file it runs.
BUSY="$DIR/$(printf 'busy\377x')"
cp /bin/sh "$BUSY"
"$BUSY" -c 'while :; do :; done' &
BUSY_PID=$!
sleep 1.5
if curl -s "http://127.0.0.1:$PORT/api/samples" | python3 -c '
import json, sys
doc = json.loads(sys.stdin.buffer.read().decode("utf-8"))   # strict UTF-8
p = doc["detail"]["processes"]
assert 1 <= len(p) <= 20, len(p)
assert all(x["pid"] > 0 and x["name"] for x in p)
assert all(a["cpu_percent"] >= b["cpu_percent"] for a, b in zip(p, p[1:]))
busy = [x for x in p if x["pid"] == int(sys.argv[1])]
assert busy and busy[0]["name"] == "busy�x" and busy[0]["cpu_percent"] > 20, (busy, p[:3])
' "$BUSY_PID"; then
    echo "ok   the top processes, a name that is not UTF-8 included"
else
    echo "FAIL: no or wrong top processes in /api/samples"; fail=1
fi
kill "$BUSY_PID" 2>/dev/null || true
wait "$BUSY_PID" 2>/dev/null || true
BUSY_PID=

# The burst level holds throughout, yet the L1 ring still gets a record
# per L1 interval (2 s here), folded from the burst samples; level=all
# shows those samples once, from the burst ring, without the folded copy.
i=0
until curl -s "http://127.0.0.1:$PORT/api/range?level=L1" | grep -q '"folded":true'; do
    i=$((i + 1))
    [ "$i" -lt 50 ] || break
    sleep 0.1
done
if curl -s "http://127.0.0.1:$PORT/api/range?level=L1" | grep -q '"folded":true'; then
    echo "ok   the L1 ring gets folded records while the burst level runs"
else
    echo "FAIL: no folded record in the L1 ring"; fail=1
fi
all=$(curl -s "http://127.0.0.1:$PORT/api/range?level=all")
if echo "$all" | grep -q '"folded"'; then
    echo "FAIL: level=all repeats folded records"; fail=1
elif ! echo "$all" | grep -q "\"level\":4,"; then
    echo "FAIL: level=all has no burst samples"; fail=1
else
    echo "ok   level=all shows the burst samples, not their folded copies"
fi

# Every descriptor the daemon holds must be close-on-exec (rule exec()
# and the alert channels fork from other threads): the listening socket,
# the WS client above, the ring files, the wake pipe, and the files a
# collector has open for a moment each tick (/proc/<pid>/stat for every
# process), which is why the descriptors are read over and over for 3 s
# rather than once. Linux only — FreeBSD has no fdinfo; the flags are set
# with the same calls on both.
if [ -d "/proc/$PID/fdinfo" ]; then
    python3 - "$PID" <<'EOF' || fail=1
import os, sys, time
pid = sys.argv[1]
# Descriptors the daemon inherited from this shell (a CI runner keeps
# a few pipes open in every child) are not its to set CLOEXEC on. This
# script inherited the same ones, so anything it holds itself is
# excluded by identity ("pipe:[123]", "/path").
def targets(p):
    out = {}
    for fd in os.listdir("/proc/%s/fd" % p):
        try:
            out[fd] = os.readlink("/proc/%s/fd/%s" % (p, fd))
        except OSError:
            pass
    return out
inherited = set(targets("self").values())
bad = {}
rounds = 0
end = time.time() + 3
# The flags first and the name only for a descriptor without CLOEXEC:
# a collector's file is open for microseconds.
fdinfo = "/proc/%s/fdinfo" % pid
while time.time() < end:
    rounds += 1
    for fd in os.listdir(fdinfo):
        if int(fd) < 3:
            continue
        try:
            with open("%s/%s" % (fdinfo, fd)) as f:
                flags = [l.split()[1] for l in f if l.startswith("flags:")][0]
            if int(flags, 8) & 0o2000000:
                continue
            target = os.readlink("/proc/%s/fd/%s" % (pid, fd))
        except (OSError, IndexError):
            continue   # closed in between
        if target not in inherited:
            bad.setdefault(target, "fd %s -> %s (flags %s)" % (fd, target, flags))
if bad:
    shown = sorted(bad.values())
    print("FAIL: descriptors without O_CLOEXEC (%d seen in %d looks):\n  %s"
          % (len(shown), rounds, "\n  ".join(shown[:10])))
    sys.exit(1)
print("ok   all descriptors are close-on-exec (%d looks over 3 s)" % rounds)
EOF
fi

kill -HUP "$PID"
sleep 1.5

# A SIGHUP with a rules file that does not load keeps the rules loaded
# before. (It used to keep only the ones above the error, here none.)
printf 'watch("cut", {  -- the file ends mid-rule\n' >> "$DIR/rules.lua"
kill -HUP "$PID"
sleep 1
beats=$(grep -c 'budyk alert: critical beat' "$DIR/log" || true)
sleep 1.5
if grep -q "failed to load: .*; keeping the 3 rule(s) loaded before" "$DIR/log" &&
   [ "$(grep -c 'budyk alert: critical beat' "$DIR/log")" -gt "$beats" ]; then
    echo "ok   a rules file that does not load keeps the rules running"
else
    echo "FAIL: a broken rules file on SIGHUP replaced the working rules"; fail=1
fi

# A SIGHUP while the rules file is not there (a deploy's `mv rules.lua
# rules.lua.bak` and a HUP in between, a mount briefly gone) keeps the
# rules loaded before, and names the file: it dropped every rule, in the
# words of a start without rules ("running without rules").
mv "$DIR/rules.lua" "$DIR/rules.lua.gone"
kill -HUP "$PID"
sleep 1
beats=$(grep -c 'budyk alert: critical beat' "$DIR/log" || true)
sleep 1.5
if grep -q "SIGHUP — rules file '$DIR/rules.lua' failed to load: No such file or directory; keeping the 3 rule(s) loaded before" "$DIR/log" &&
   [ "$(grep -c 'budyk alert: critical beat' "$DIR/log")" -gt "$beats" ]; then
    echo "ok   a SIGHUP with the rules file gone keeps the rules running"
else
    echo "FAIL: a SIGHUP with the rules file gone dropped the rules, or said nothing"; fail=1
fi

# A directory, or a FIFO, where the rules file was: the reload refuses
# it in words and keeps the rules (a directory named rules.yaml was read
# as a file of 2^63 bytes, and the daemon aborted; a FIFO held it until
# something wrote to it: here the reload would hang the daemon, and the
# next SIGHUP never be seen).
mkdir "$DIR/rules.lua"
kill -HUP "$PID"
sleep 1.5
if grep -q "SIGHUP — rules file '$DIR/rules.lua' failed to load: Is a directory; keeping the 3 rule(s) loaded before" "$DIR/log"; then
    echo "ok   a SIGHUP with a directory where the rules file was keeps the rules"
else
    echo "FAIL: a SIGHUP with a directory where the rules file was: $(grep 'SIGHUP' "$DIR/log" | tail -1)"; fail=1
fi
rmdir "$DIR/rules.lua"
mkfifo "$DIR/rules.lua"
kill -HUP "$PID"
sleep 1.5
if grep -q "SIGHUP — rules file '$DIR/rules.lua' failed to load: not a regular file; keeping the 3 rule(s) loaded before" "$DIR/log" &&
   kill -0 "$PID" 2>/dev/null; then
    echo "ok   a SIGHUP with a FIFO where the rules file was keeps the rules, at once"
else
    echo "FAIL: a SIGHUP with a FIFO where the rules file was: $(grep 'SIGHUP' "$DIR/log" | tail -1)"; fail=1
fi
rm -f "$DIR/rules.lua"
mv "$DIR/rules.lua.gone" "$DIR/rules.lua"

# A rules file with escalate() at file scope loads at start, and loaded
# at a SIGHUP only once the check engine knew the level names (every
# SIGHUP was "unknown level 'L3'", so no edit of such a file could be
# applied without a restart). The file-scope alert() reaches the log
# once, from the live engine, not from the check as well.
cat > "$DIR/rules.lua" <<'EOF'
escalate("L3", 5)
alert("reloaded", "info", "file-scope alert")
watch("after_hup", { when = function() return false end })
EOF
kill -HUP "$PID"
sleep 1.5
if grep -q "SIGHUP — rules reloaded (1 rule(s))" "$DIR/log" &&
   [ "$(grep -c 'budyk alert: info reloaded: file-scope alert' "$DIR/log")" -eq 1 ]; then
    echo "ok   a SIGHUP takes a rules file with escalate() at file scope, its alert() once"
else
    echo "FAIL: a SIGHUP with escalate() at file scope: $(grep -c 'info reloaded' "$DIR/log") alert line(s); $(grep 'SIGHUP' "$DIR/log" | tail -1)"; fail=1
fi

kill -TERM "$PID"
if ! wait "$PID"; then
    echo "FAIL: daemon exited non-zero"; fail=1
fi
PID=

if grep -qE 'ERROR: (Address|Leak)Sanitizer|ThreadSanitizer|runtime error:' "$DIR/log"; then
    echo "FAIL: sanitizer report"; fail=1
fi
grep -q 'rules reloaded' "$DIR/log" || { echo "FAIL: SIGHUP reload not logged"; fail=1; }

# A SIGTERM ends a daemon asleep at L1 (120 s here) within moments,
# whichever of its threads takes the signal, and one that comes while a
# SIGHUP reload runs too, once the reload is done. The HTTP thread, in
# accept(), took it in about half the runs of `kill -HUP; kill -TERM`, and
# the main thread slept on; a SIGTERM during a reload was left to wait
# out the sleep. The reload takes about half a second here and many
# times that in an emulated arm64 VM: up to 60 s is allowed, half the
# sleep that the bug waited out.
cat > "$DIR/slow.lua" <<'EOF'
local x = 0
for i = 1, 20000000 do x = x + i end   -- a load that takes a while
watch('noop', { when = function() return false end })
EOF
cat > "$DIR/sig.yaml" <<EOF
data_dir: $DIR/sigdata
listen: 127.0.0.1
port: $PORT
collection:
  l1: { interval: 120 }
rules:
  path: $DIR/slow.lua
  limits: { instructions: 1000000000 }
EOF
slow=
for run in 1 2 3 4 5 6; do
    "$BIN" serve --config "$DIR/sig.yaml" >> "$DIR/sig.log" 2>&1 &
    PID=$!
    i=0
    until curl -s -o /dev/null "http://127.0.0.1:$PORT/api/health"; do
        i=$((i + 1)); [ "$i" -lt 100 ] || break; sleep 0.1
    done
    # A daemon that never started "ended at once" (kill -0 was false)
    # and its exit status, a sanitizer's among them, was not looked at.
    if [ "$i" -ge 100 ]; then echo "FAIL: run $run: the daemon did not start"; fail=1; fi
    sleep 0.5                              # into the L1 sleep
    if [ "$run" -le 4 ]; then
        kill -HUP "$PID"; kill -TERM "$PID"
    else
        kill -HUP "$PID"; sleep 0.1; kill -TERM "$PID"   # during the reload
    fi
    i=0
    while kill -0 "$PID" 2>/dev/null && [ "$i" -lt 600 ]; do i=$((i + 1)); sleep 0.1; done
    if kill -0 "$PID" 2>/dev/null; then
        slow="$slow $run"; kill -KILL "$PID"
    fi
    if ! wait "$PID"; then echo "FAIL: run $run: the daemon exited non-zero"; fail=1; fi
    PID=
done
if [ -z "$slow" ]; then echo "ok   SIGTERM ends an L1 sleep at once, during a reload too (6 runs)"
else echo "FAIL: SIGTERM waited out the L1 sleep in run(s)$slow"; fail=1; fi
if grep -qE 'ERROR: (Address|Leak)Sanitizer|ThreadSanitizer|runtime error:' "$DIR/sig.log"; then
    echo "FAIL: sanitizer report in the signal runs"; cat "$DIR/sig.log"; fail=1
fi

# A SIGTERM during an inline exec() (wait = true) ends the command and
# the tick: two rules each waiting on a hung command (60 s) held the
# shutdown for 120 s, past systemd's 90, and the SIGKILL lost the rule
# state and the open fold windows. The daemon must be gone within 5 s.
cat > "$DIR/hang.lua" <<'EOF'
watch('hang1', { when = function() exec({'/bin/sleep', '100'}, { timeout = 60, wait = true }) return false end })
watch('hang2', { when = function() exec({'/bin/sleep', '100'}, { timeout = 60, wait = true }) return false end })
EOF
cat > "$DIR/hang.yaml" <<EOF
data_dir: $DIR/hangdata
listen: 127.0.0.1
port: $PORT
collection: { mode: always, l1: { interval: 1 } }
rules:
  path: $DIR/hang.lua
  exec: { enabled: true, allow: [/bin/sleep] }
EOF
"$BIN" serve --config "$DIR/hang.yaml" > "$DIR/hang.log" 2>&1 &
PID=$!
i=0
until curl -s -o /dev/null "http://127.0.0.1:$PORT/api/health"; do
    i=$((i + 1)); [ "$i" -lt 100 ] || break; sleep 0.1
done
sleep 2                                    # into the first rule's sleep
kill -TERM "$PID"
i=0
while kill -0 "$PID" 2>/dev/null && [ "$i" -lt 50 ]; do i=$((i + 1)); sleep 0.1; done
if kill -0 "$PID" 2>/dev/null; then
    echo "FAIL: a SIGTERM during an inline exec() waited: still up after 5 s"; fail=1; kill -KILL "$PID"
else
    echo "ok   a SIGTERM during an inline exec() ends the daemon in $((i / 10)).$((i % 10)) s"
fi
wait "$PID" || { echo "FAIL: the daemon exited non-zero after the inline exec"; fail=1; }
PID=
if pgrep -f "^/bin/sleep 100$" > /dev/null 2>&1; then
    echo "FAIL: the inline exec's command outlived the daemon"; fail=1; pkill -f "^/bin/sleep 100$"
fi

# A tick of 256 alerts of 4 KiB messages of control bytes (6 MiB
# escaped, in one frame) dropped every WebSocket client that had not
# read it all at once: one that looked away for half a second got EOF.
# The frame holds the newest that fit in 256 KiB and says how many it
# left out, and the client stays.
# For five such ticks, read as a busy page reads, every 10 ms: not while
# the hub writes. The hub writes once a tick, and FreeBSD's socket takes
# then only what its send buffer holds, 32 KiB (its autosizing grows the
# buffer only for a peer whose window is near as large, and this one's is
# 16 KiB): a client that read every byte it was sent fell some 200 KiB
# further behind each tick and was dropped at 1 MiB, within six ticks
# (FreeBSD 14.5 in CI, whenever the reader was not on a CPU as the hub
# wrote). The socket of a WebSocket client now holds two ticks' frames.
# The client must read faster than a tick sends, or its drop is right:
# with its 16 KiB window, a read every 50 ms took some 160 KiB/s, less
# than the 260 KiB a tick sends, and FreeBSD 15.1 dropped it once.
cat > "$DIR/flood.lua" <<'EOF'
n = 0
watch('flood', { cooldown = 0, when = function()
  n = n + 1
  if n >= 2 then
    for i = 1, 300 do alert('flood', 'info', string.rep('\1', 4096)) end
  end
  return false
end })
EOF
cat > "$DIR/flood.yaml" <<EOF
data_dir: $DIR/flooddata
listen: 127.0.0.1
port: $PORT
collection: { mode: always, l1: { interval: 1 }, l3: { interval: 1 } }
rules: { path: $DIR/flood.lua }
EOF
"$BIN" serve --config "$DIR/flood.yaml" > "$DIR/flood.log" 2>&1 &
PID=$!
i=0
until curl -s -o /dev/null "http://127.0.0.1:$PORT/api/health"; do
    i=$((i + 1)); [ "$i" -lt 100 ] || break; sleep 0.1
done
python3 - "$PORT" > "$DIR/flood.out" 2>&1 <<'EOF' || { echo "FAIL: $(cat "$DIR/flood.out")"; echo "--- the flood daemon's log, its alerts left out ---"; grep -v '^budyk alert: ' "$DIR/flood.log" | tail -n 20; fail=1; }
import base64, os, socket, sys, time
port = int(sys.argv[1])
s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 16384)   # the window the handshake offers
s.connect(("127.0.0.1", port))
key = base64.b64encode(os.urandom(16)).decode()
s.send(("GET /api/ws HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\n"
        "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n" % key).encode())
s.settimeout(1.0)
buf = b""
while b"\r\n\r\n" not in buf:
    buf += s.recv(4096)
buf = buf.split(b"\r\n\r\n", 1)[1]
# Until five flood frames and a sample after the first are seen, or a
# generous deadline (the ticks are slow on an emulated CPU). Look away
# once, so the 256 KiB frame goes out over several writes, not one; then
# read every 10 ms: 16 KiB a read at most, 1.6 MiB/s, six times what a
# tick sends.
sample_after, end, flood, floods, eof = False, time.time() + 60, None, 0, False
time.sleep(0.5)                         # not reading, while a flood tick goes out
while time.time() < end and not (floods >= 5 and sample_after):
    time.sleep(0.01)
    try:
        chunk = s.recv(65536)
        if not chunk:
            eof = True
            break
        buf += chunk
    except socket.timeout:
        pass
    while len(buf) >= 2:
        n, off = buf[1] & 0x7f, 2
        if n == 126:
            if len(buf) < 4: break
            n, off = int.from_bytes(buf[2:4], "big"), 4
        elif n == 127:
            if len(buf) < 10: break
            n, off = int.from_bytes(buf[2:10], "big"), 10
        if len(buf) < off + n: break
        f = buf[off:off + n].decode()
        buf = buf[off + n:]
        if '"rule":"flood"' in f:
            flood = f
            floods += 1
        elif flood is not None and '"samples":[' in f:
            sample_after = True
s.close()
if eof:
    sys.exit("the WebSocket client was dropped (EOF) after %d flood frame(s)" % floods)
if flood is None:
    sys.exit("no flood alerts frame")
if len(flood) > 256 * 1024 or '"omitted":' not in flood:
    sys.exit("flood frame: %d bytes, %s" % (len(flood), flood[:80]))
if not sample_after:
    sys.exit("no samples after the flood frame")
if floods < 5:
    sys.exit("%d flood frame(s) in 60 s, not 5" % floods)
print("ok   ticks of 6 MiB of alerts go out in 256 KiB, a client reading every 10 ms kept")
EOF
cat "$DIR/flood.out"
kill -TERM "$PID"; wait "$PID" || true
PID=

if [ "$fail" -ne 0 ]; then
    echo "--- daemon log ---"; cat "$DIR/log"
    exit 1
fi
echo "serve smoke test: PASS"
