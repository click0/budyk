#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# The jails group against jail(8)'s own tools. Two jails on the host's
# root, one with a network stack of its own (VNET, where the kernel has
# VIMAGE), a busy loop in the first and a sleep in the second:
#   - every jail is in jails.list with jls(8)'s jid, hostname, path and
#     VNET flag, the counts are theirs, and each jail's processes are
#     ps(1)'s;
#   - the busy loop's jail uses about a CPU (of the host's: 100 % over
#     hw.ncpu), the totals at least that, and a rule on
#     jails.list["<name>"] raises its alert; the jail's history
#     (/api/detail, the L3 ticks folded per L2 interval) has it busy;
#   - the second jail removed, it is gone.
# RACCT: budyk run as this user says why the jails have none (RACCT off,
# kern.racct.enable=0; or not root) and every jail's is null. Where it
# is on, budyk run as root again, with rctl(8) rules on both jails:
#   - each jail's usage is rctl -u's (its processes, threads, memory),
#     its limits the lowest of its own rules that enforce (not a log
#     rule, not one per process), a rule removed gone from its limits;
#   - a rule on jails.list["<name>"].memoryuse_limit and math.huge for
#     none raises its alert, /metrics has the limits, the L2 history has
#     the RACCT.
# On Linux the group is there with present false and no list. FreeBSD
# needs root or sudo without a password; without it, it says so and
# passes.
#
#   tests/smoke/jails.sh path/to/budyk [port]

set -eu
BIN=${1:?usage: jails.sh path/to/budyk [port]}
PORT=${2:-18790}
PATH=$PATH:/sbin:/usr/sbin

skip() { echo "jails smoke test: skipped ($1)"; exit 0; }
OS=$(uname -s)
[ "$OS" = Linux ] || [ "$OS" = FreeBSD ] || skip "not Linux or FreeBSD"
SUDO=
if [ "$OS" = FreeBSD ] && [ "$(id -u)" -ne 0 ]; then
    if command -v sudo > /dev/null && sudo -n true 2> /dev/null; then SUDO=sudo; else skip "needs root or sudo"; fi
fi

DIR=$(mktemp -d /tmp/budyk_jails.XXXXXX)
A=budyk_t$$_a
B=budyk_t$$_b
PID=
DSUDO=
LOOP=
MADE=
RULES=
stop() {
    if [ -n "$PID" ]; then
        $DSUDO kill "$PID" 2> /dev/null || true
        wait "$PID" 2> /dev/null || true
        PID=
    fi
}
cleanup() {
    # The daemon's end first: its SIGTERM flush writes into $DIR, and an
    # rm -rf beside it found the directory not empty (exit 1 after OK).
    stop
    # A jail's rules outlive it (they are kept by its name).
    if [ -n "$RULES" ]; then
        $SUDO rctl -r "jail:$A:" 2> /dev/null || true
        $SUDO rctl -r "jail:$B:" 2> /dev/null || true
    fi
    if [ -n "$MADE" ]; then
        $SUDO jail -r "$A" 2> /dev/null || true
        $SUDO jail -r "$B" 2> /dev/null || true
    fi
    if [ -n "$LOOP" ]; then $SUDO kill "$LOOP" 2> /dev/null || true; fi
    $SUDO rm -rf "$DIR"
}
trap cleanup EXIT

cat > "$DIR/rules.lua" <<EOF
watch('jail_busy', { cooldown = 1000, action = alert, when = function()
  local j = jails.list['$A']
  return j ~= nil and j.cpu_percent > 0 and j.processes >= 1 and jails.cpu_percent >= j.cpu_percent
end })
watch('jail_limit', { cooldown = 1000, action = alert, when = function()
  local a, b = jails.list['$A'], jails.list['$B']
  return a ~= nil and b ~= nil and a.racct and a.memoryuse > 0
     and a.memoryuse < 0.9 * a.memoryuse_limit and a.memoryuse_limit == 1073741824
     and a.nthr_limit == math.huge and b.pcpu_limit == 400 and b.memoryuse_limit == math.huge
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
# start [sudo]: the daemon, as this user or (sudo) as root, into
# $DIR/log, its data in $DIR/data or (as root) $DIR/data_root.
start() {
    DSUDO=${1:-}
    if [ -n "$DSUDO" ] || [ "$(id -u)" -eq 0 ]; then
        sed "s|^data_dir: .*|data_dir: $DIR/data_root|" "$DIR/config.yaml" > "$DIR/config_root.yaml"
        CONF=$DIR/config_root.yaml
    else
        CONF=$DIR/config.yaml
    fi
    $DSUDO "$BIN" serve --config "$CONF" > "$DIR/log" 2>&1 &
    PID=$!
    i=0
    until curl -s -o /dev/null "http://127.0.0.1:$PORT/api/health"; do
        i=$((i + 1))
        [ "$i" -lt 50 ] || { echo "daemon did not start"; cat "$DIR/log"; exit 1; }
        sleep 0.1
    done
}

if [ "$OS" = Linux ]; then
    start
    python3 - "$PORT" <<'EOF'
import json, sys, time, urllib.request

port = sys.argv[1]
start = time.time()
while time.time() - start < 10:
    d = json.loads(urllib.request.urlopen("http://127.0.0.1:%s/api/samples" % port, timeout=5).read())
    s, det = d["samples"][-1], d.get("detail", {})
    if "jails" in s["groups"] and "jails.list" in det.get("collected", []):
        j = s["jails"]
        if j["present"] or j["count"] or j["processes"] or det.get("jails"):
            print("FAIL: Linux has jails: %s %s" % (j, det.get("jails")))
            sys.exit(1)
        print("ok   jails.present false, no jails.list on Linux")
        sys.exit(0)
    time.sleep(0.3)
print("FAIL: no sample with the jails group in 10 s")
sys.exit(1)
EOF
    echo "jails smoke test: OK"
    exit 0
fi

VNET=
if [ "$(sysctl -n kern.features.vimage 2> /dev/null || echo 0)" = 1 ]; then VNET=vnet; fi
$SUDO jail -c name="$A" path=/ host.hostname=a.budyk.test persist
MADE=1
$SUDO jail -c name="$B" path=/ host.hostname=b.budyk.test $VNET persist
# jexec attaches and execs: the shell's loop runs in the jail.
$SUDO jexec "$A" /bin/sh -c 'while :; do :; done' &
LOOP=$!
$SUDO jexec "$B" /bin/sleep 600 > /dev/null 2>&1 &
start

# check present|gone racct|none: the newest sample read after now has
# the jails jls(8) lists (and B or not, as $1 says), each with ps(1)'s
# processes, and RACCT or none, as $2 says; $A busy.
check() {
    # vnet is a parameter only a kernel with VIMAGE knows.
    $SUDO jls -n jid name host.hostname path ${VNET:+vnet} > "$DIR/jls"
    python3 - "$PORT" "$A" "$B" "$1" "$DIR/jls" "$(sysctl -n hw.ncpu)" "$SUDO" "$2" <<'EOF'
import json, subprocess, sys, time, urllib.request

port, a, b, want_b, jls_file, ncpu, sudo, racct = sys.argv[1:9]
ncpu = int(ncpu)
jls = {}
for line in open(jls_file).read().splitlines():
    kv = dict(f.split("=", 1) for f in line.split() if "=" in f)
    jls[kv["name"]] = (int(kv["jid"]), kv.get("host.hostname", ""), kv.get("path", ""),
                       kv.get("vnet", "inherit") == "new")

def ps_jids():
    cmd = ([sudo] if sudo else []) + ["ps", "-ax", "-o", "jid="]
    out = subprocess.run(cmd, capture_output=True, text=True).stdout.split()
    n = {}
    for j in out:
        if j != "0":
            n[int(j)] = n.get(int(j), 0) + 1
    return n

start = time.time()
last = None
while time.time() - start < 20:
    d = json.loads(urllib.request.urlopen("http://127.0.0.1:%s/api/samples" % port, timeout=5).read())
    s, det = d["samples"][-1], d.get("detail", {})
    if s["ts"] / 1e9 > start + 0.5 and "jails" in s["groups"] and \
            "jails.list" in det.get("collected", []):
        got = {x["name"]: x for x in det.get("jails", [])}
        last = (s["jails"], got)
        if (b in got) == (want_b == "present") and a in got and got[a]["cpu_percent"] > 0 and \
                all((x.get("racct") is not None) == (racct == "racct") for x in got.values()):
            break
    time.sleep(0.3)
else:
    print("FAIL: no sample with %s busy and %s %s in 20 s; the last: %s" % (a, b, want_b, last))
    sys.exit(1)

j, got = last
procs = ps_jids()
fail = False
def ok(cond, what):
    global fail
    print(("ok   " if cond else "FAIL: ") + what)
    fail = fail or not cond

ok(j["present"], "jails.present")
mine = {n: (x["jid"], x["hostname"], x["path"], x["vnet"]) for n, x in got.items()}
ok(mine == jls, "jails.list %s = jls's %s" % (mine, jls))
ok(j["count"] == len(jls) and j["vnet"] == sum(1 for v in jls.values() if v[3]),
   "jails.count %d, vnet %d = jls's %d, %d" %
   (j["count"], j["vnet"], len(jls), sum(1 for v in jls.values() if v[3])))
for n, x in got.items():
    ok(x["processes"] == procs.get(x["jid"], 0),
       "%s: %d processes = ps's %d" % (n, x["processes"], procs.get(x["jid"], 0)))
ok(j["processes"] == sum(procs.values()),
   "jails.processes %d = ps's %d" % (j["processes"], sum(procs.values())))
# One busy loop: a CPU of ncpu, give or take the VM's scheduling.
cpu = got[a]["cpu_percent"]
ok(cpu >= 50.0 / ncpu and cpu <= 100.0, "%s: CPU %.1f%% of %d CPUs (a busy loop)" % (a, cpu, ncpu))
ok(j["cpu_percent"] >= cpu - 0.01, "jails.cpu_percent %.1f >= %s's" % (j["cpu_percent"], a))
ok(got[a]["rss_bytes"] > 0 and j["rss_bytes"] >= got[a]["rss_bytes"],
   "%s: RSS %d, the jails' %d" % (a, got[a]["rss_bytes"], j["rss_bytes"]))
ok(all((x.get("racct") is not None) == (racct == "racct") for x in got.values()),
   "every jail's RACCT: %s" % ("read" if racct == "racct" else "null"))
sys.exit(1 if fail else 0)
EOF
}

RACCT=$(sysctl -n kern.racct.enable 2> /dev/null || echo 0)
# What the first daemon, run as this user, reads of RACCT, and says.
if [ "$RACCT" != 1 ]; then
    FIRST=none; WHY="the jails' RACCT is off"
elif [ "$(id -u)" -eq 0 ]; then
    FIRST=racct; WHY=
else
    FIRST=none; WHY="the jails' RACCT is root's"
fi

echo "== $A (a busy loop) and $B ($VNET${VNET:+, }a sleep) made"
check present "$FIRST"
if [ -n "$WHY" ]; then
    if grep -q "$WHY" "$DIR/log"; then
        echo "ok   the daemon says: $(grep "$WHY" "$DIR/log" | head -1)"
    else
        echo "FAIL: the daemon did not say \"$WHY\":"
        cat "$DIR/log"
        exit 1
    fi
fi
i=0
until curl -s "http://127.0.0.1:$PORT/api/alerts" | grep -q '"rule":"jail_busy"'; do
    i=$((i + 1))
    [ "$i" -lt 30 ] || { echo "FAIL: no jail_busy alert"; cat "$DIR/log"; exit 1; }
    sleep 0.2
done
echo "ok   the rule on jails.list['$A'] raised its alert"

# The busy jail's history: a folded L2 tick from after now has it, alone,
# with its CPU.
python3 - "$PORT" "$A" <<'EOF'
import json, sys, time, urllib.parse, urllib.request

port, name = sys.argv[1:3]
url = "http://127.0.0.1:%s/api/detail?level=L2&kind=jails&name=%s&since=%d" % (
    port, urllib.parse.quote(name, safe=""), int(time.time() * 1e9))
start = time.time()
last = None
while time.time() - start < 15:
    d = json.loads(urllib.request.urlopen(url, timeout=5).read())
    for t in d["ticks"]:
        if t.get("folded") and [x["name"] for x in t["jails"]] == [name]:
            last = t["jails"][0]
            if last["cpu_percent"] > 0 and last["processes"] >= 1:
                print("ok   the jail's L2 history has it busy: CPU %.1f%%" % last["cpu_percent"])
                sys.exit(0)
    time.sleep(0.5)
print("FAIL: no folded L2 tick of %s busy in 15 s; the last: %s" % (name, last))
sys.exit(1)
EOF

if [ "$RACCT" = 1 ]; then
    echo "== RACCT: rctl rules on $A and $B, budyk as root"
    stop
    RULES=1
    $SUDO rctl -a "jail:$A:memoryuse:deny=1g"
    $SUDO rctl -a "jail:$A:memoryuse:log=64m"           # tells: no limit
    $SUDO rctl -a "jail:$A:openfiles:deny=50000/process"   # lower, but each process's
    $SUDO rctl -a "jail:$A:maxproc:deny=200"
    $SUDO rctl -a "jail:$A:openfiles:sigterm=100000"
    $SUDO rctl -a "jail:$B:vmemoryuse:deny=8g"
    $SUDO rctl -a "jail:$B:pcpu:deny=400"
    start "$SUDO"
    check present racct
    python3 - "$PORT" "$A" "$B" "$SUDO" <<'EOF'
import json, subprocess, sys, time, urllib.parse, urllib.request

port, a, b, sudo = sys.argv[1:5]
fail = False
def ok(cond, what):
    global fail
    print(("ok   " if cond else "FAIL: ") + what)
    fail = fail or not cond

def detail():
    d = json.loads(urllib.request.urlopen("http://127.0.0.1:%s/api/samples" % port, timeout=5).read())
    return {x["name"]: x for x in d.get("detail", {}).get("jails", [])}

def rctl_u(name):
    out = subprocess.run(([sudo] if sudo else []) + ["rctl", "-u", "jail:%s" % name],
                         capture_output=True, text=True).stdout
    return {k: int(v) for k, v in (l.split("=", 1) for l in out.split())}

got = detail()
ka, kb = rctl_u(a), rctl_u(b)
ra, rb = got[a]["racct"], got[b]["racct"]
ok(ra["limits"] == {"memoryuse": 1073741824, "maxproc": 200, "openfiles": 100000},
   "%s's limits %s: the deny and the sigterm, not the log or the per-process rule" % (a, ra["limits"]))
ok(rb["limits"] == {"vmemoryuse": 8589934592, "pcpu": 400}, "%s's limits %s" % (b, rb["limits"]))
for name, r, k in ((a, ra, ka), (b, rb, kb)):
    ok(r["maxproc"] == k["maxproc"] == got[name]["processes"],
       "%s: maxproc %d = rctl's %d = its processes %d" % (name, r["maxproc"], k["maxproc"],
                                                          got[name]["processes"]))
    ok(r["nthr"] >= r["maxproc"] and abs(r["nthr"] - k["nthr"]) <= 1,
       "%s: nthr %d, rctl's %d" % (name, r["nthr"], k["nthr"]))
    ok(0.5 * k["memoryuse"] <= r["memoryuse"] <= 2 * k["memoryuse"] + 4096,
       "%s: memoryuse %d, rctl's %d" % (name, r["memoryuse"], k["memoryuse"]))
    ok(set(r) == {"memoryuse", "vmemoryuse", "swapuse", "maxproc", "nthr", "openfiles", "pcpu",
                  "readbps", "writebps", "readiops", "writeiops", "limits"},
       "%s: every resource" % name)
# The busy loop's pcpu, the kernel's decaying average: up within 10 s.
start = time.time()
while time.time() - start < 10 and detail()[a]["racct"]["pcpu"] < 20:
    time.sleep(0.5)
pa = detail()[a]["racct"]["pcpu"]
ok(pa >= 20, "%s: pcpu %d%% of a CPU (a busy loop)" % (a, pa))

# A rule removed: gone from the limits at the next read.
subprocess.run(([sudo] if sudo else []) + ["rctl", "-r", "jail:%s:maxproc" % a], check=True)
start = time.time()
while time.time() - start < 10 and "maxproc" in detail()[a]["racct"]["limits"]:
    time.sleep(0.3)
ok("maxproc" not in detail()[a]["racct"]["limits"], "%s's maxproc rule removed: no maxproc limit" % a)

m = urllib.request.urlopen("http://127.0.0.1:%s/metrics" % port, timeout=5).read().decode()
want = 'budyk_jail_racct_limit{jail="%s",resource="memoryuse"} 1073741824' % a
ok(want in m.splitlines(), "/metrics: " + want)
ok(any(l.startswith('budyk_jail_racct{jail="%s",resource="maxproc"} ' % a) for l in m.splitlines()),
   "/metrics: %s's usage" % a)

# The history: a folded L2 tick from after now has the RACCT and limits.
url = "http://127.0.0.1:%s/api/detail?level=L2&kind=jails&name=%s&since=%d" % (
    port, urllib.parse.quote(a, safe=""), int(time.time() * 1e9))
start = time.time()
last = None
while time.time() - start < 15:
    for t in json.loads(urllib.request.urlopen(url, timeout=5).read())["ticks"]:
        if t.get("folded") and t["jails"] and t["jails"][0].get("racct"):
            last = t["jails"][0]["racct"]
    if last is not None:
        break
    time.sleep(0.5)
ok(last is not None and last["limits"].get("memoryuse") == 1073741824 and last["maxproc"] >= 1,
   "the L2 history has %s's RACCT: %s" % (a, last))
sys.exit(1 if fail else 0)
EOF
    i=0
    until curl -s "http://127.0.0.1:$PORT/api/alerts" | grep -q '"rule":"jail_limit"'; do
        i=$((i + 1))
        [ "$i" -lt 30 ] || { echo "FAIL: no jail_limit alert"; cat "$DIR/log"; exit 1; }
        sleep 0.2
    done
    echo "ok   the rule on $A's memoryuse_limit and math.huge raised its alert"
    if grep -q "the jails' RACCT" "$DIR/log"; then
        echo "FAIL: budyk as root says:"
        grep "the jails' RACCT" "$DIR/log"
        exit 1
    fi
    NEXT=racct
else
    NEXT=none
fi

echo "== $B removed"
$SUDO jail -r "$B"
check gone "$NEXT"

if grep -q "collecting jails failed" "$DIR/log"; then
    echo "FAIL: the jails collector failed:"
    grep "collecting jails" "$DIR/log"
    exit 1
fi
echo "jails smoke test: OK"
