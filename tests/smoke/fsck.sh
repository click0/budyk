#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# budyk fsck and the data_dir lock on real rings:
#
#   - a clean data_dir checks clean (exit 0), also while the daemon
#     runs (with a note); --repair is refused then (exit 8), and so is
#     a second daemon on the same data_dir;
#   - a crash between a record's pwrite and the write_idx update, made
#     by moving write_idx back one: fsck finds the record (exit 4),
#     --repair counts it in (exit 1), and a later check is clean; done
#     again, the next `budyk serve` counts it in on start and logs it;
#   - a damaged record: reported, cannot be repaired (exit 4);
#   - a ring budyk serve would refuse (another tier's name, another size
#     than the config's) is a problem, and a FIFO or a symbolic link under
#     a ring's name is refused, not opened (a FIFO hung fsck);
#   - most of a ring lost: the queries over it still answer in time.
#
#   tests/smoke/fsck.sh path/to/budyk [port]

set -eu
BIN=${1:?usage: fsck.sh path/to/budyk [port]}
PORT=${2:-18774}
DIR=$(mktemp -d)
PID=
trap 'kill "$PID" 2>/dev/null || true; rm -rf "$DIR"' EXIT

cat > "$DIR/config.yaml" <<EOF
data_dir: $DIR/data
listen: 127.0.0.1
port: $PORT
collection:
  l1: { interval: 1 }
  levels:
    - { name: burst, interval: 0.2, priority: 40, when: "load.avg_1m >= 0", storage_mb: 1 }
EOF

start() {
    "$BIN" serve --config "$DIR/config.yaml" >> "$DIR/log" 2>&1 &
    PID=$!
    i=0
    until curl -s -o /dev/null "http://127.0.0.1:$PORT/api/health"; do
        i=$((i + 1))
        [ "$i" -lt 50 ] || { echo "daemon did not start"; cat "$DIR/log"; exit 1; }
        sleep 0.1
    done
}
stop() {
    kill -TERM "$PID"
    wait "$PID" || { echo "FAIL: daemon exited non-zero"; fail=1; }
    PID=
}
fail=0
# FreeBSD: each fsck runs under ktrace(1), and one that got to the rings
# read them in capability mode, capsicum(4): cap_enter returned 0, and
# nothing after it was refused (a CAP record: a path, a connection, a
# right its descriptor lacks).
KTRACE=
if [ "$(uname -s)" = FreeBSD ] && command -v ktrace > /dev/null 2>&1; then
    KTRACE="ktrace -f $DIR/kt -t cp"
fi
caprun=0
cap_check() {   # cap_check <what> <its output>: after a run under $KTRACE
    [ -n "$KTRACE" ] || return 0
    grep -q "ring.* checked" "$2" || return 0   # it stopped before the rings
    why=$(kdump -f "$DIR/kt" | awk '
        $3 == "RET" && $4 == "cap_enter" && $5 == "0" { on[$1] = 1; any = 1; next }
        ($1 in on) && $3 == "CAP" { print; bad = 1; exit }
        END { if (!any && !bad) print "no cap_enter that returned 0" }')
    if [ -n "$why" ]; then
        echo "FAIL: $1: not in capability mode, or refused there: $why"; fail=1
    else
        caprun=$((caprun + 1))
    fi
}
expect_fsck() {   # expect_fsck <exit status> <text in the output> <args...>
    want=$1; text=$2; shift 2
    set +e
    $KTRACE "$BIN" fsck "$@" > "$DIR/fsck.out" 2>&1
    got=$?
    set -e
    if [ "$got" -ne "$want" ] || ! grep -qF -- "$text" "$DIR/fsck.out"; then
        echo "FAIL: budyk fsck $*: exit $got (want $want), output:"; cat "$DIR/fsck.out"; fail=1
    else
        echo "ok   budyk fsck $* -> $got ($text)"
    fi
    cap_check "budyk fsck $*" "$DIR/fsck.out"
}
# write_idx is the little-endian u64 at offset 28 of a ring's header.
widx() {   # widx <ring> [new value]: print it, or set it
    python3 - "$@" <<'EOF'
import struct, sys
with open(sys.argv[1], "r+b") as f:
    f.seek(28)
    if len(sys.argv) > 2:
        f.write(struct.pack("<Q", int(sys.argv[2])))
    else:
        print(struct.unpack("<Q", f.read(8))[0])
EOF
}

start
sleep 1.5
expect_fsck 0 "note: a running budyk (pid $PID)" --config "$DIR/config.yaml"
expect_fsck 8 "in use by a running budyk (pid $PID): stop it before --repair" --repair "$DIR/data"
if "$BIN" serve --config "$DIR/config.yaml" > "$DIR/second.log" 2>&1; then
    echo "FAIL: a second daemon started on the same data_dir"; fail=1
elif grep -qF "is in use by another budyk (pid $PID" "$DIR/second.log"; then
    echo "ok   a second daemon on the same data_dir is refused"
else
    echo "FAIL: second daemon: $(cat "$DIR/second.log")"; fail=1
fi
stop
expect_fsck 0 "0 with problems left" "$DIR/data"

# Next to a running budyk a record past write_idx is the one being
# written (it reaches its slot before the index moves): a check in that
# moment said "a crash before the index update", exit 4 (the emulated
# arm64 CI, slow, saw it). This daemon ticks every 30 s, so the record
# crafted past write_idx stays there for the check.
cat > "$DIR/slow.yaml" <<EOF
data_dir: $DIR/data_slow
listen: 127.0.0.1
port: $PORT
collection:
  l1: { interval: 30 }
EOF
"$BIN" serve --config "$DIR/slow.yaml" >> "$DIR/slow.log" 2>&1 &
PID=$!
i=0
until curl -s -o /dev/null "http://127.0.0.1:$PORT/api/health"; do
    i=$((i + 1))
    [ "$i" -lt 50 ] || { echo "daemon did not start (slow.yaml)"; cat "$DIR/slow.log"; exit 1; }
    sleep 0.1
done
sleep 0.5
SLOW="$DIR/data_slow/tier3.ring"
n=$(widx "$SLOW")
if [ "$n" -ge 1 ]; then
    widx "$SLOW" $((n - 1))
    expect_fsck 0 "past write_idx: budyk serve (pid $PID) is writing it now" "$DIR/data_slow"
    widx "$SLOW" "$n"
else
    echo "FAIL: the slow daemon stored nothing in 0.5 s"; fail=1
fi
stop

RING="$DIR/data/level-burst.ring"
n=$(widx "$RING")
widx "$RING" $((n - 1))
expect_fsck 4 "1 record written past write_idx and never counted" "$DIR/data"
expect_fsck 1 "counted in" --repair "$DIR/data"
if [ "$(widx "$RING")" = "$n" ]; then echo "ok   write_idx is back at $n"; else echo "FAIL: write_idx $(widx "$RING"), want $n"; fail=1; fi
expect_fsck 0 "0 repaired, 0 with problems left" "$DIR/data"

widx "$RING" $((n - 1))
start
if grep -q "level-burst.ring: 1 record(s) written before a crash and not yet indexed, now counted in" "$DIR/log"; then
    echo "ok   budyk serve counts the record in on start"
else
    echo "FAIL: no start-up recovery in the log"; fail=1
fi
stop
expect_fsck 0 "0 with problems left" "$DIR/data"

# A damaged record: one byte of a payload in the middle of the ring.
python3 - "$RING" <<'EOF'
import struct, sys
with open(sys.argv[1], "r+b") as f:
    f.seek(16)
    rsize = struct.unpack("<I", f.read(4))[0]   # record size, from the header
    f.seek(64 + 2 * rsize + 40)                 # slot 2, inside the payload
    b = f.read(1)
    f.seek(-1, 1)
    f.write(bytes([b[0] ^ 0x5A]))
EOF
expect_fsck 4 "1 damaged record (slot 2): skipped on read, cannot be repaired" "$DIR/data"
expect_fsck 4 "1 with problems left" --repair "$DIR/data"
expect_fsck 8 "not a directory" "$DIR/config.yaml"

# A data directory the caller cannot list, or cannot reach the rings
# in (budyk's own, 0750, checked by another user): the check could not
# run (exit 8), not "every ring missing" and clean (exit 0). Root reaches
# everything: not checked as root.
if [ "$(id -u)" -ne 0 ]; then
    mkdir "$DIR/shut"
    chmod 0 "$DIR/shut"
    expect_fsck 8 "cannot list" "$DIR/shut"
    chmod 400 "$DIR/shut"                     # listed, its entries out of reach
    expect_fsck 8 "tier1.ring: cannot check it: Permission denied" "$DIR/shut"
    chmod 700 "$DIR/shut"
fi

# A header of zero bytes (the L1 ring's) and an empty file (the L2 ring):
# budyk serve makes both anew and counts in the records after the blank
# header, so fsck says so, not "move it aside" (which threw them away).
python3 - "$DIR/data/tier3.ring" <<'EOF'
import sys
with open(sys.argv[1], "r+b") as f:
    f.write(bytes(64))
EOF
: > "$DIR/data/tier2.ring"
expect_fsck 4 "tier3.ring: blank header (all zero bytes): budyk serve writes the header anew on start and counts in the records after it" "$DIR/data"
expect_fsck 4 "tier2.ring: empty file: budyk serve writes the header anew on start" "$DIR/data"
if grep -q "move it aside" "$DIR/fsck.out"; then
    echo "FAIL: fsck still says to move a ring aside:"; cat "$DIR/fsck.out"; fail=1
fi
start
stop
if grep -qE "tier3.ring: [1-9][0-9]* record\(s\) written before a crash and not yet indexed, now counted in" "$DIR/log"; then
    echo "ok   budyk serve counts in the records after a blank header"
else
    echo "FAIL: the records after the blank header were not counted in"; fail=1
fi

# A file size limit under the rings' sizes (ulimit -f, LimitFSIZE=): the
# start fails and says why. SIGXFSZ ended budyk, nothing in its log.
mkdir "$DIR/small"
sed "s|^data_dir: .*|data_dir: $DIR/small|" "$DIR/config.yaml" > "$DIR/small.yaml"
set +e
sh -c 'ulimit -f 2048; exec "$0" serve --config "$1"' "$BIN" "$DIR/small.yaml" > "$DIR/small.log" 2>&1
st=$?
set -e
if [ "$st" -gt 128 ]; then
    echo "FAIL: under ulimit -f, budyk serve was killed by signal $((st - 128))"; fail=1
elif [ "$st" -ne 0 ] && grep -q "File too large" "$DIR/small.log"; then
    echo "ok   a file size limit under the rings' sizes is reported (exit $st)"
else
    echo "FAIL: under ulimit -f: exit $st: $(cat "$DIR/small.log")"; fail=1
fi

# fsck holds a ring to what budyk serve opens: the tier its name says,
# and with the config the capacity its size gives (it said "ok" for rings
# serve refused: tier2 and tier3 swapped, tier1_max_mb changed). A FIFO
# under a ring's name is refused, not waited on (fsck hung in open()),
# and so is a symbolic link (root's fsck --repair sized and wrote what
# budyk's user had linked there).
cp -r "$DIR/data" "$DIR/agree"
mv "$DIR/agree/tier2.ring" "$DIR/agree/swap"
mv "$DIR/agree/tier3.ring" "$DIR/agree/tier2.ring"
mv "$DIR/agree/swap" "$DIR/agree/tier3.ring"
st=0
$KTRACE "$BIN" fsck "$DIR/agree" > "$DIR/agree.out" 2>&1 || st=$?
cap_check "budyk fsck (a ring the daemon would refuse)" "$DIR/agree.out"
if [ "$st" = 4 ] && grep -q "tier2.ring: written for tier 3, opened as tier 2" "$DIR/agree.out"; then
    echo "ok   fsck: a ring under another tier's name is a problem (exit 4)"
else
    echo "FAIL: fsck on swapped rings: exit $st: $(cat "$DIR/agree.out")"; fail=1
fi
cp "$DIR/config.yaml" "$DIR/size.yaml"
printf 'storage: { tier1_max_mb: 7 }\n' >> "$DIR/size.yaml"
st=0
$KTRACE "$BIN" fsck --config "$DIR/size.yaml" > "$DIR/size.out" 2>&1 || st=$?
cap_check "budyk fsck --config (another size)" "$DIR/size.out"
if [ "$st" = 4 ] && grep -q "tier1.ring: holds .* records, budyk serve opens it for .* (this config)" "$DIR/size.out"; then
    echo "ok   fsck --config: a ring of another size than the config's is a problem (exit 4)"
else
    echo "FAIL: fsck with tier1_max_mb changed: exit $st: $(cat "$DIR/size.out")"; fail=1
fi
mkdir "$DIR/fifo"
mkfifo "$DIR/fifo/tier1.ring"
ln -s "$DIR/data/tier2.ring" "$DIR/fifo/tier2.ring"
st=0
timeout 10 $KTRACE "$BIN" fsck "$DIR/fifo" > "$DIR/fifo.out" 2>&1 || st=$?
cap_check "budyk fsck (a FIFO and a link)" "$DIR/fifo.out"
if [ "$st" = 4 ] && grep -q "tier1.ring: .*not a regular file" "$DIR/fifo.out" &&
   grep -q "tier2.ring: .*symbolic link" "$DIR/fifo.out"; then
    echo "ok   fsck: a FIFO and a symbolic link under a ring's name are refused, not opened"
else
    echo "FAIL: fsck on a FIFO and a link: exit $st: $(cat "$DIR/fifo.out")"; fail=1
fi

# Most of tier1.ring lost (its blocks read as zeros), and 200 folded L2
# records from the time before it: /api/range?level=all looks tier1
# through for each of them, and read the lost stretch to its end at every
# step of every search: minutes for this request, the HTTP thread's only
# one meanwhile. It is read once now: the reply has every folded record.
cat > "$DIR/lost.yaml" <<EOF
data_dir: $DIR/data_lost
listen: 127.0.0.1
port: $PORT
storage: { tier1_max_mb: 10 }
collection:
  l1: { interval: 30 }
  l2: { interval: 1 }
  levels:
    - { name: burst, interval: 0.2, priority: 40, when: "load.avg_1m >= 0", storage_mb: 1 }
EOF
serve_lost() {
    "$BIN" serve --config "$DIR/lost.yaml" >> "$DIR/log" 2>&1 &
    PID=$!
    i=0
    until curl -s -o /dev/null "http://127.0.0.1:$PORT/api/health"; do
        i=$((i + 1))
        [ "$i" -lt 50 ] || { echo "daemon did not start (lost.yaml)"; cat "$DIR/log"; exit 1; }
        sleep 0.1
    done
}
serve_lost
sleep 2.5
stop
first=$(python3 - "$DIR/data_lost" <<'EOF'
import struct, sys
table = []
for n in range(256):
    for _ in range(8):
        n = (n >> 1) ^ (0x82F63B78 if n & 1 else 0)
    table.append(n)
def crc32c(data):
    c = 0xFFFFFFFF
    for b in data:
        c = (c >> 8) ^ table[(c ^ b) & 0xFF]
    return c ^ 0xFFFFFFFF
with open(sys.argv[1] + "/tier2.ring", "r+b") as f:
    head = f.read(64)
    size, n = struct.unpack_from("<I", head, 16)[0], struct.unpack_from("<Q", head, 28)[0]
    recs = [f.read(size) for _ in range(n)]
    r = recs[0]
    assert struct.unpack_from("<I", r, 10)[0] == crc32c(r[:10] + r[14:]), "the record's CRC is not where this script has it"
    t0 = struct.unpack_from("<Q", r, 0)[0]
    old = []
    for i in range(200):    # an hour before, a second apart
        h = struct.pack("<Q", t0 - (3600 - i) * 10**9) + r[8:10]
        old.append(h + struct.pack("<I", crc32c(h + r[14:])) + r[14:])
    f.seek(64)
    f.write(b"".join(old + recs))
    f.seek(28)
    f.write(struct.pack("<Q", n + 200))
with open(sys.argv[1] + "/tier1.ring", "r+b") as f:
    cap = struct.unpack_from("<Q", f.read(64), 20)[0]
    f.seek(28)
    f.write(struct.pack("<Q", cap - 100))
print(t0 - 3600 * 10**9)
EOF
) || { echo "FAIL: the lost tier1.ring could not be made"; fail=1; first=0; }
serve_lost
until=$((first + 200000000000))
if ! curl -s -m 20 -o "$DIR/lost.json" "http://127.0.0.1:$PORT/api/range?level=all&until=$until"; then
    echo "FAIL: /api/range?level=all with most of tier1.ring lost: no reply in 20 s"; fail=1
elif got=$(python3 -c '
import json, sys
d = json.load(open(sys.argv[1]))
s = d["samples"] if isinstance(d, dict) else d
print(len(s))' "$DIR/lost.json") && [ "$got" = 200 ]; then
    echo "ok   most of tier1.ring lost: /api/range?level=all still answers, with the 200 folded records"
else
    echo "FAIL: /api/range?level=all with most of tier1.ring lost: $got sample(s), want 200"; fail=1
fi
stop

if [ -n "$KTRACE" ]; then
    if [ "$caprun" -ge 10 ]; then
        echo "ok   $caprun fsck runs read the rings in capability mode, nothing refused there"
    else
        echo "FAIL: only $caprun fsck runs were seen in capability mode"; fail=1
    fi
fi
if grep -qE 'ERROR: (Address|Leak)Sanitizer|ThreadSanitizer|runtime error:' "$DIR/log" "$DIR/fsck.out"; then
    echo "FAIL: sanitizer report"; fail=1
fi
if [ "$fail" -ne 0 ]; then
    echo "--- daemon log ---"; cat "$DIR/log"
    exit 1
fi
echo "fsck smoke test: PASS"
