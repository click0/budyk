#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# collection.host_root and serve --host-root: budyk in a container with
# the host's / mounted (the compose file's /host) reads the filesystems
# from <root>/proc/1/mountinfo, statvfs() under the root, named as the
# host names them. A fixture root stands in for /host: a mount table
# naming "/" and a point the root does not have.
#
#   1. collection.host_root (with a trailing '/'): the daemon says so at
#      start, and the filesystems served are the root's "/" alone, its
#      device as the table names it, of the size of the filesystem the
#      root is on; the point it does not have is skipped.
#   2. --host-root over the config's, at a directory with no mount table:
#      said at start, naming the flag and why, and the filesystems are
#      budyk's own mounts; the daemon serves all the same.
#
# FreeBSD: either is said to be Linux only, and the daemon serves.
#
#   tests/smoke/host_root.sh path/to/budyk [port]

set -eu
BIN=${1:?usage: host_root.sh path/to/budyk [port]}
PORT=${2:-18778}
DIR=$(mktemp -d)
PID=
trap 'kill "$PID" 2>/dev/null || true; rm -rf "$DIR"' EXIT
URL="http://127.0.0.1:$PORT"
fail=0
linux=0
[ "$(uname -s)" = Linux ] && linux=1

mkdir -p "$DIR/host/proc/1" "$DIR/data"
printf '%s\n' \
    "1 0 8:1 / / rw,relatime - ext4 /dev/budyk_host_root rw" \
    "2 1 8:3 / /budyk_not_under_the_root rw,relatime - ext4 /dev/budyk_absent rw" \
    "3 1 0:5 / /proc rw - proc proc rw" > "$DIR/host/proc/1/mountinfo"
cat > "$DIR/config.yaml" <<EOF
data_dir: $DIR/data
listen: 127.0.0.1
port: $PORT
collection:
  mode: always
  host_root: $DIR/host/
  l3: { interval: 1 }
EOF

start() {   # start <run> <serve flags...>: log in $DIR/<run>.log
    run=$1
    shift
    "$BIN" serve --config "$DIR/config.yaml" "$@" > "$DIR/$run.log" 2>&1 &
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
# filesystems <python condition on fs, the served list, and size, the
# root's filesystem's size>: true once a sample with the list is served,
# within 5 s.
filesystems() {
    i=0
    while :; do
        if curl -s "$URL/api/samples?last=1" > "$DIR/samples.json" &&
           python3 -c '
import json, os, sys
d = json.load(open(sys.argv[1])).get("detail") or {}
fs = d.get("filesystems")
v = os.statvfs(sys.argv[2])
size = v.f_blocks * v.f_frsize
sys.exit(0 if fs is not None and ('"$1"') else 1)' "$DIR/samples.json" "$DIR/host"; then
            return 0
        fi
        i=$((i + 1))
        [ "$i" -lt 50 ] || return 1
        sleep 0.1
    done
}
says() {    # says <run> <description> <text the log must hold>
    if grep -qF -- "$3" "$DIR/$1.log"; then
        echo "ok   $2"
    else
        echo "FAIL: $2: no '$3' in the log: $(head -5 "$DIR/$1.log")"; fail=1
    fi
}

# 1. collection.host_root.
start config
if [ "$linux" = 1 ]; then
    says config "collection.host_root is said at start" \
        "budyk serve: the filesystems are the host's, under $DIR/host/"
    if filesystems 'len(fs) == 1 and fs[0]["mount"] == "/" and fs[0]["device"] == "/dev/budyk_host_root" and fs[0]["total_bytes"] == size'; then
        echo "ok   the filesystems are the root's: \"/\" alone, its device, its size"
    else
        echo "FAIL: the filesystems are not the root's: $(cut -c1-800 "$DIR/samples.json")"; fail=1
    fi
else
    says config "collection.host_root is said to be Linux only" \
        "budyk serve: collection.host_root $DIR/host/: the host's filesystems from a container are read on Linux only; the filesystems are budyk's own mounts"
fi
stop config

# 2. --host-root over it, with no mount table there.
start flag --host-root "$DIR/data"
if [ "$linux" = 1 ]; then
    says flag "--host-root without a mount table is said, the flag named" \
        "budyk serve: --host-root $DIR/data: cannot read $DIR/data/proc/1/mountinfo: No such file or directory; the filesystems are budyk's own mounts"
else
    says flag "--host-root is said to be Linux only, the flag named" \
        "budyk serve: --host-root $DIR/data: the host's filesystems from a container are read on Linux only"
fi
if filesystems 'not any(f["device"] == "/dev/budyk_host_root" for f in fs)'; then
    echo "ok   the filesystems are budyk's own mounts"
else
    echo "FAIL: the filesystems are not budyk's own: $(cut -c1-800 "$DIR/samples.json")"; fail=1
fi
code=$(curl -s -o /dev/null -w '%{http_code}' "$URL/api/health")
if [ "$code" = 200 ]; then
    echo "ok   the daemon serves"
else
    echo "FAIL: /api/health $code"; fail=1
fi
stop flag

if [ "$fail" = 0 ]; then
    echo "host_root smoke test: PASS"
else
    echo "host_root smoke test: FAIL"
fi
exit "$fail"
