#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# The cgroup group is the cgroup budyk runs in. With root (or sudo
# without a password) on Linux, budyk runs in a cgroup of its own made
# here (v2, or v1's memory, cpu, cpuacct and cpuset hierarchies), limited
# to 256 MiB and 1.5 CPUs: the group must have those limits, the host's
# memory still in mem; two busy loops in it must read as the quota used
# and its periods throttled; a process it OOM-kills must be counted, as
# many as the kernel counted. Without root, budyk's own cgroup must be
# read; on FreeBSD, which has no cgroups, the group must say so
# (present false).
#
#   tests/smoke/cgroup.sh path/to/budyk [port]

set -eu
BIN=${1:?usage: cgroup.sh path/to/budyk [port]}
PORT=${2:-18771}

OS=$(uname -s)
DIR=$(mktemp -d)
PID=
CG=
SUDO=
cleanup() {
    [ -n "$PID" ] && { $SUDO kill "$PID" 2> /dev/null || true; }
    # The daemon itself, by its config (under sudo, $PID is sudo's).
    pkill -f "serve --config $DIR/config.yaml" 2> /dev/null || true
    for d in $CG; do
        # Its processes are gone (the daemon killed, the loops ended):
        # an empty cgroup can be removed.
        i=0
        while ! $SUDO rmdir "$d" 2> /dev/null && [ "$i" -lt 50 ]; do i=$((i + 1)); sleep 0.1; done
    done
    rm -rf "$DIR"
}
trap cleanup EXIT
trap 'exit 1' INT TERM
fail=0

cat > "$DIR/config.yaml" <<EOF
data_dir: $DIR/data
listen: 127.0.0.1
port: $PORT
collection: { mode: always, l1: { interval: 1 }, l3: { interval: 1 } }
EOF

# The newest sample's cgroup group, through python3: one line of
# key=value, or "uncollected" while the group is a baseline.
sample() {
    curl -s "http://127.0.0.1:$PORT/api/samples?last=1" | python3 -c '
import json, sys
try:
    s = json.load(sys.stdin)["samples"][-1]
except Exception:
    print("none"); sys.exit(0)
if "cgroup" not in s.get("groups", []):
    print("uncollected"); sys.exit(0)
c = s["cgroup"]
print(" ".join("%s=%s" % (k, json.dumps(v)) for k, v in c.items()), "host_mem=%d" % s["mem"]["total"],
      "host_cpus=%d" % s["cpu"]["count"])'
}
field() { echo "$1" | tr ' ' '\n' | sed -n "s/^$2=//p"; }

wait_up() {
    i=0
    until curl -s -o /dev/null "http://127.0.0.1:$PORT/api/health"; do
        i=$((i + 1)); [ "$i" -lt 100 ] || { echo "FAIL: budyk did not start"; cat "$DIR/log"; exit 1; }
        sleep 0.1
    done
    # The group is a rate's: collected from the second tick.
    i=0
    while [ "$(sample)" = uncollected ] || [ "$(sample)" = none ]; do
        i=$((i + 1)); [ "$i" -lt 50 ] || { echo "FAIL: the cgroup group was never collected"; exit 1; }
        sleep 0.2
    done
}

if [ "$OS" = FreeBSD ]; then
    "$BIN" serve --config "$DIR/config.yaml" > "$DIR/log" 2>&1 &
    PID=$!
    wait_up
    s=$(sample)
    if [ "$(field "$s" present)" = false ]; then echo "ok   FreeBSD: no cgroup, present false"
    else echo "FAIL: FreeBSD's cgroup group: $s"; fail=1; fi
    [ "$fail" -eq 0 ] && echo "cgroup smoke test: PASS" || echo "cgroup smoke test: FAIL"
    exit "$fail"
fi
[ "$OS" = Linux ] || { echo "cgroup smoke test: skipped (not Linux or FreeBSD)"; exit 0; }
command -v python3 > /dev/null || { echo "cgroup smoke test: skipped (needs python3)"; exit 0; }

if [ "$(id -u)" -ne 0 ]; then
    if command -v sudo > /dev/null && sudo -n true 2> /dev/null; then SUDO=sudo; fi
fi
if [ "$(id -u)" -ne 0 ] && [ -z "$SUDO" ]; then
    # budyk's own cgroup, whatever its limits.
    "$BIN" serve --config "$DIR/config.yaml" > "$DIR/log" 2>&1 &
    PID=$!
    wait_up
    s=$(sample)
    if [ "$(field "$s" present)" = true ] && [ "$(field "$s" memory_limit)" -gt 0 ]; then
        echo "ok   budyk's own cgroup read (no root: no cgroup of its own made)"
        echo "cgroup smoke test: PASS"; exit 0
    fi
    echo "FAIL: budyk's own cgroup: $s"; echo "cgroup smoke test: FAIL"; exit 1
fi

# A cgroup of budyk's own: v2 where the unified hierarchy has the memory
# controller, else v1's.
NAME=budyk$$
LIMIT=$((256 * 1024 * 1024))
if [ -f /sys/fs/cgroup/cgroup.controllers ] && grep -qw memory /sys/fs/cgroup/cgroup.controllers; then
    for c in memory cpu; do
        grep -qw "$c" /sys/fs/cgroup/cgroup.subtree_control ||
            echo "+$c" | $SUDO tee /sys/fs/cgroup/cgroup.subtree_control > /dev/null
    done
    D=/sys/fs/cgroup/$NAME
    $SUDO mkdir "$D"
    CG=$D
    echo "$LIMIT" | $SUDO tee "$D/memory.max" > /dev/null
    [ -f "$D/memory.swap.max" ] && echo 0 | $SUDO tee "$D/memory.swap.max" > /dev/null
    echo "150000 100000" | $SUDO tee "$D/cpu.max" > /dev/null
    PROCS="$D/cgroup.procs"
    EVENTS() { $SUDO sed -n 's/^oom_kill //p' "$D/memory.events"; }
    echo "cgroup v2: $D"
else
    PROCS=
    for h in memory cpu cpuacct; do
        [ -d "/sys/fs/cgroup/$h" ] || { echo "cgroup smoke test: skipped (no $h hierarchy)"; exit 0; }
        d=/sys/fs/cgroup/$h/$NAME
        [ -d "$d" ] || $SUDO mkdir "$d"
        CG="$d $CG"
        PROCS="$PROCS $d/cgroup.procs"
    done
    M=/sys/fs/cgroup/memory/$NAME
    echo "$LIMIT" | $SUDO tee "$M/memory.limit_in_bytes" > /dev/null
    [ -f "$M/memory.memsw.limit_in_bytes" ] &&
        echo "$LIMIT" | $SUDO tee "$M/memory.memsw.limit_in_bytes" > /dev/null
    echo 100000 | $SUDO tee "/sys/fs/cgroup/cpu/$NAME/cpu.cfs_period_us" > /dev/null
    echo 150000 | $SUDO tee "/sys/fs/cgroup/cpu/$NAME/cpu.cfs_quota_us" > /dev/null
    EVENTS() { $SUDO sed -n 's/^oom_kill //p' "$M/memory.oom_control"; }
    echo "cgroup v1: $CG"
fi
# Run a command in the cgroup: its shell joins it, then execs it. Not a
# function: one run in the background is a subshell, and its $! was not
# the daemon's (the kill missed it, and its cgroup stayed).
# With sudo, it goes back to this user once in (setpriv(1) keeps the
# cgroup): the daemon as root left root's files in a data_dir this
# user removes, and its coverage counters for the next scripts to fail
# to write.
DROP=
if [ -n "$SUDO" ]; then
    command -v setpriv > /dev/null || { echo "cgroup smoke test: skipped (needs setpriv)"; exit 0; }
    DROP="setpriv --reuid=$(id -u) --regid=$(id -g) --clear-groups"
fi
JOIN="for p in $PROCS; do echo \$\$ > \$p; done; exec $DROP \"\$@\""

$SUDO sh -c "$JOIN" in_cg "$BIN" serve --config "$DIR/config.yaml" > "$DIR/log" 2>&1 &
PID=$!
wait_up

# 1. The limits, and the host's memory in mem.
s=$(sample)
ncpu=$(field "$s" host_cpus)
want_cpu=1.5
[ "$ncpu" -lt 2 ] && want_cpu=$ncpu
if [ "$(field "$s" present)" = true ] && [ "$(field "$s" memory_limit)" -eq "$LIMIT" ] &&
   [ "$(field "$s" memory_limited)" = true ] &&
   python3 -c "import sys; sys.exit(abs($(field "$s" cpu_limit) - $want_cpu) > 1e-9)" &&
   [ "$(field "$s" host_mem)" -gt "$LIMIT" ]; then
    echo "ok   256 MiB and $want_cpu CPUs read as the cgroup's limits, the host's memory in mem"
else
    echo "FAIL: the limits: $s"; fail=1
fi

# 2. Two busy loops in it: the quota used, its periods throttled.
$SUDO sh -c "$JOIN" in_cg timeout 4 sh -c 'while :; do :; done' &
L1=$!
$SUDO sh -c "$JOIN" in_cg timeout 4 sh -c 'while :; do :; done' &
L2=$!
best_cpu=0
best_thr=0
for _ in 1 2 3 4 5 6; do
    sleep 0.6
    s=$(sample)
    [ "$s" = uncollected ] && continue
    best_cpu=$(python3 -c "print(max($best_cpu, $(field "$s" cpu_percent)))")
    best_thr=$(python3 -c "print(max($best_thr, $(field "$s" cpu_throttled_percent)))")
done
wait "$L1" "$L2" || true
if python3 -c "import sys; sys.exit(not ($best_cpu > 60 and ($ncpu < 2 or $best_thr > 10)))"; then
    echo "ok   two busy loops: up to $best_cpu% of the limit, $best_thr% of the periods throttled"
else
    echo "FAIL: two busy loops read $best_cpu% of the limit, $best_thr% throttled"; fail=1
fi

# 3. A process over the limit OOM-killed: counted, as many as the kernel
#    counted (swap, where the kernel has it and could not be turned off,
#    can spare it: then there is nothing to count).
before=$(EVENTS)
$SUDO sh -c "$JOIN" in_cg python3 -c 'b = bytearray(400 << 20)
for i in range(0, len(b), 4096): b[i] = 1' > /dev/null 2>&1 || true
after=$(EVENTS)
killed=$((after - before))
seen=0
for _ in 1 2 3; do
    sleep 1.1
    s=$(sample)
    [ "$s" = uncollected ] && continue
    seen=$((seen + $(field "$s" oom_kills)))
done
if [ "$killed" -eq 0 ]; then
    echo "ok   (nothing OOM-killed: swapped instead; not checked)"
elif [ "$seen" -eq "$killed" ]; then
    echo "ok   $killed OOM kill(s) counted"
else
    echo "FAIL: the kernel counted $killed OOM kill(s), budyk $seen"; fail=1
fi
if ! kill -0 "$PID" 2> /dev/null; then
    echo "FAIL: budyk itself was killed"; cat "$DIR/log"; fail=1
fi

if [ "$fail" -eq 0 ]; then echo "cgroup smoke test: PASS"; else echo "cgroup smoke test: FAIL"; fi
exit "$fail"
