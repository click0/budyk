#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# Smoke test for the Prometheus export (GET /metrics):
#   - the text holds to the format Prometheus reads (each family's HELP
#     and TYPE first, its samples together, the labels escaped, the
#     values numbers, no series twice), and its readings to the API's;
#   - a scraper that asks for OpenMetrics (Accept, as Prometheus does)
#     gets it, held to that format's rules, with the same series;
#   - a scrape is no client: an idle adaptive budyk scraped every second
#     stays at L1, the readings as old as the L1 interval makes them,
#     and L1's set has no lists, so neither has the text;
#   - with collection at L3 (mode: always), the lists are there: a core
#     each, the filesystems;
#   - with a password, /metrics wants web.metrics.token_file's token
#     (Authorization: Bearer), and a wrong one is refused; a token file
#     open to others is warned about; one that is too short stops serve.
#
#   tests/smoke/metrics.sh path/to/budyk [port]

set -eu
BIN=${1:?usage: metrics.sh path/to/budyk [port]}
PORT=${2:-18792}
DIR=$(mktemp -d)
PID=
# stop() first: the daemon's SIGTERM flush writes into $DIR.
trap 'stop; rm -rf "$DIR"' EXIT
URL=http://127.0.0.1:$PORT

start() {   # $1: the config
    "$BIN" serve --config "$1" > "$DIR/log" 2>&1 &
    PID=$!
    for _ in $(seq 1 50); do
        curl -fs "$URL/api/health" > /dev/null 2>&1 && return 0
        sleep 0.2
    done
    echo "FAIL: the daemon did not start"; cat "$DIR/log"; exit 1
}
stop() {
    kill "$PID" 2>/dev/null || true
    wait "$PID" 2>/dev/null || true
    PID=
}

# The format, as Prometheus parses it; prints the samples as JSON
# (name, labels, value) for the checks after it. With `openmetrics` as
# its argument, OpenMetrics 1.0.0: TYPE, UNIT and HELP, a counter's and
# an info's family named without _total and _info, `# EOF` at the end.
cat > "$DIR/parse.py" <<'EOF'
import json, math, re, sys
raw = sys.stdin.buffer.read()
text = raw.decode("utf-8")                       # not UTF-8: an exception
assert text.endswith("\n"), "the text does not end in a newline"
om = sys.argv[1:] == ["openmetrics"]
if om:
    assert text.endswith("\n# EOF\n"), "no # EOF at the end: %r" % text[-40:]
    text = text[:-len("# EOF\n")]
types = ("gauge", "counter", "info") if om else ("gauge", "counter")
tails = {"counter": "_total", "info": "_info"} if om else {}
name_re = re.compile(r"[a-zA-Z_:][a-zA-Z0-9_:]*")
lab_re = re.compile(r'([a-zA-Z_][a-zA-Z0-9_]*)="((?:[^"\\\n]|\\[\\"n])*)"')
families, series, out = {}, set(), []
current = None
for line in text.split("\n")[:-1]:
    assert line, "an empty line"
    if om and line.startswith("# TYPE "):
        name, typ = line[7:].split(" ")
        assert name_re.fullmatch(name) and name not in families and typ in types, line
        assert typ == "gauge" or not name.endswith(tails[typ]), line
        families[name] = typ
        current = name
        continue
    if om and line.startswith("# UNIT "):
        name, unit = line[7:].split(" ")
        assert name == current and name.endswith("_" + unit) and families[name] != "info", line
        continue
    if om and line.startswith("# HELP "):
        assert line[7:].split(" ", 1)[0] == current and '"' not in line and "\\" not in line, line
        continue
    if line.startswith("# HELP "):
        name = line[7:].split(" ", 1)[0]
        assert name_re.fullmatch(name) and name not in families, "family %s twice" % name
        families[name] = None
        current = name
        continue
    if line.startswith("# TYPE "):
        name, typ = line[7:].split(" ")
        assert name == current and typ in types, line
        families[name] = typ
        continue
    assert not line.startswith("#"), line
    m = name_re.match(line)
    name = m.group(0)
    assert current and families[current] is not None and \
        name == current + tails.get(families[current], ""), "%s out of its family" % name
    rest = line[m.end():]
    labels = {}
    if rest.startswith("{"):
        end = rest.index("}")
        body = rest[1:end]
        pos = 0
        while pos < len(body):
            lm = lab_re.match(body, pos)
            assert lm, "bad labels: " + line
            labels[lm.group(1)] = lm.group(2).replace('\\"', '"').replace("\\n", "\n").replace("\\\\", "\\")
            pos = lm.end()
            if pos < len(body):
                assert body[pos] == ",", line
                pos += 1
        rest = rest[end + 1:]
    assert rest.startswith(" ") and " " not in rest[1:], line
    value = float(rest[1:].replace("+Inf", "inf").replace("-Inf", "-inf"))
    key = (name, tuple(sorted(labels.items())))
    assert key not in series, "series twice: " + line
    series.add(key)
    out.append([name, labels, None if math.isnan(value) else value])
json.dump(out, sys.stdout)
EOF

scrape() {   # $1: where the JSON goes; further: curl's arguments
    out=$1; shift
    code=$(curl -s -o "$DIR/metrics.txt" -w '%{http_code} %{content_type}' "$@" "$URL/metrics")
    [ "${code%% *}" = 200 ] || { echo "FAIL: /metrics: $code"; cat "$DIR/metrics.txt"; exit 1; }
    case "$code" in
        *"text/plain; version=0.0.4; charset=utf-8") ;;
        *) echo "FAIL: /metrics content type: $code"; exit 1 ;;
    esac
    python3 "$DIR/parse.py" < "$DIR/metrics.txt" > "$out" ||
        { echo "FAIL: /metrics is not the format Prometheus reads"; exit 1; }
}

# --- 1. Idle and adaptive: L1 every 2 s, a scrape every second. --------
cat > "$DIR/idle.yaml" <<EOF
data_dir: $DIR/data-idle
listen: 127.0.0.1
port: $PORT
collection:
  l1: { interval: 2 }
EOF
start "$DIR/idle.yaml"
sleep 3   # the first read of a rate (cpu) is a baseline: the second, at 2 s
for i in 1 2 3 4 5 6; do
    scrape "$DIR/idle$i.json"
    sleep 1
done
python3 - "$DIR" <<'EOF'
import json, sys, time
d = sys.argv[1]
reads = [json.load(open("%s/idle%d.json" % (d, i))) for i in range(1, 7)]
def one(rows, name, **labels):
    v = [r[2] for r in rows if r[0] == name and all(r[1].get(k) == x for k, x in labels.items())]
    return v[0] if v else None
for rows in reads:
    assert one(rows, "budyk_collection_level") == 1, "a scrape took the level above L1"
    assert not [r for r in rows if r[0].startswith("budyk_cpu_core_") or r[0].startswith("budyk_filesystem_size")], \
        "lists at L1's standard set"
    assert one(rows, "budyk_cpu_usage_percent") is not None and one(rows, "budyk_memory_total_bytes") > 0
ts = [one(rows, "budyk_last_read_timestamp_seconds", group="cpu") for rows in reads]
# The cpu group's reading changed with L1's ticks, not the scrapes:
# six scrapes a second apart see three or four readings, each at most
# the interval (and a tick's length) old.
assert 2 <= len(set(ts)) <= 4, "readings of cpu: %s" % ts
assert time.time() - ts[-1] < 4, "the newest reading is %.1f s old" % (time.time() - ts[-1])
print("ok   six scrapes in 6 s: L1 throughout, %d readings, no lists" % len(set(ts)))
EOF
stop

# --- 2. Collecting at L3: the lists, against the API. ------------------
cat > "$DIR/always.yaml" <<EOF
data_dir: $DIR/data-always
listen: 127.0.0.1
port: $PORT
collection:
  mode: always
  l3: { interval: 1 }
EOF
start "$DIR/always.yaml"
sleep 3
scrape "$DIR/always.json"
curl -fs "$URL/api/samples?last=1" > "$DIR/samples.json"
code=$(curl -s -o "$DIR/om.txt" -w '%{http_code} %{content_type}' -H "Accept: application/openmetrics-text;version=1.0.0;escaping=allow-utf-8;q=0.5,text/plain;version=0.0.4;q=0.2,*/*;q=0.1" "$URL/metrics")
[ "$code" = "200 application/openmetrics-text; version=1.0.0; charset=utf-8" ] ||
    { echo "FAIL: /metrics as OpenMetrics: $code"; exit 1; }
python3 "$DIR/parse.py" openmetrics < "$DIR/om.txt" > "$DIR/om.json" ||
    { echo "FAIL: /metrics is not OpenMetrics"; exit 1; }
python3 - "$DIR" <<'EOF'
import json, sys
d = sys.argv[1]
rows = json.load(open(d + "/always.json"))
s = json.load(open(d + "/samples.json"))
sample, detail = s["samples"][-1], s["detail"]
def one(name, **labels):
    v = [r[2] for r in rows if r[0] == name and all(r[1].get(k) == x for k, x in labels.items())]
    return v[0] if v else None
assert one("budyk_collection_level") == 3
assert one("budyk_memory_total_bytes") == sample["mem"]["total"], "mem.total differs from the API's"
assert one("budyk_cpus") == sample["cpu"]["count"]
cores = {r[1]["cpu"] for r in rows if r[0] == "budyk_cpu_core_usage_percent"}
assert cores == {str(c["id"]) for c in detail["cores"]}, "cores: %s" % sorted(cores)
mounts = {r[1]["mountpoint"] for r in rows if r[0] == "budyk_filesystem_size_bytes"}
assert mounts == {f["mount"] for f in detail["filesystems"]}, "filesystems: %s" % sorted(mounts)
ifaces = {r[1]["interface"] for r in rows if r[0] == "budyk_network_interface_up"}
assert ifaces == {i["name"] for i in detail["interfaces"]}, "interfaces: %s" % sorted(ifaces)
assert not [r for r in rows if r[0].startswith("budyk_process_") or "pid" in r[1]], "the top processes"
assert one("budyk_build_info") == 1
present = {r[1]["group"]: r[2] for r in rows if r[0] == "budyk_group_present"}
assert present.get("jails") == (1 if sample["jails"]["present"] else 0)
print("ok   at L3: %d cores, %d filesystems, %d interfaces, as the API has them; %d series"
      % (len(cores), len(mounts), len(ifaces), len(rows)))
om = json.load(open(d + "/om.json"))
key = lambda r: (r[0], tuple(sorted(r[1].items())))
odd = sorted({key(r) for r in rows} ^ {key(r) for r in om})
assert not odd, "series in one format alone: %s" % odd[:5]
print("ok   OpenMetrics to a scraper that asks for it: the same %d series" % len(om))
EOF
stop

# --- 3. A password and a token. ----------------------------------------
HASH=$(printf 'smoke-pass\n' | "$BIN" hash-password 2>/dev/null)
TOKEN=metrics-token-0123456789abcdef
printf '%s\n' "$TOKEN" > "$DIR/token"
chmod 600 "$DIR/token"
cat > "$DIR/auth.yaml" <<EOF
data_dir: $DIR/data-auth
listen: 127.0.0.1
port: $PORT
web:
  auth:
    enabled: true
    password_hash: "$HASH"
  metrics:
    token_file: $DIR/token
EOF
start "$DIR/auth.yaml"
code=$(curl -s -o /dev/null -D "$DIR/h401" -w '%{http_code}' "$URL/metrics")
[ "$code" = 401 ] || { echo "FAIL: /metrics without the token: $code"; exit 1; }
grep -qi '^www-authenticate: Bearer realm="budyk"' "$DIR/h401" ||
    { echo "FAIL: no WWW-Authenticate: Bearer"; cat "$DIR/h401"; exit 1; }
code=$(curl -s -o /dev/null -w '%{http_code}' -H "Authorization: Bearer ${TOKEN}x" "$URL/metrics")
[ "$code" = 401 ] || { echo "FAIL: /metrics with a wrong token: $code"; exit 1; }
scrape "$DIR/auth.json" -H "Authorization: Bearer $TOKEN"
code=$(curl -s -o /dev/null -w '%{http_code}' -H "Authorization: Bearer $TOKEN" "$URL/api/samples")
[ "$code" = 401 ] || { echo "FAIL: the token opened /api/samples: $code"; exit 1; }
grep -q "token_file.*open to group or others" "$DIR/log" &&
    { echo "FAIL: a 0600 token file warned about"; exit 1; }
echo "ok   a password: the token's bearer scrapes, none or a wrong one gets 401"
stop

chmod 644 "$DIR/token"
start "$DIR/auth.yaml"
grep -q "web.metrics.token_file '$DIR/token' is open to group or others (mode 0644)" "$DIR/log" ||
    { echo "FAIL: a token file open to others, not warned about"; cat "$DIR/log"; exit 1; }
stop
echo "ok   a token file open to others is warned about"

printf 'short\n' > "$DIR/token"
chmod 600 "$DIR/token"
rc=0
timeout 10 "$BIN" serve --config "$DIR/auth.yaml" > "$DIR/log" 2>&1 || rc=$?
[ "$rc" = 1 ] || { echo "FAIL: serve with a 5-byte token: rc $rc"; cat "$DIR/log"; exit 1; }
grep -q "web.metrics.token_file $DIR/token: the token is 5 bytes; it takes 16 or more" "$DIR/log" ||
    { echo "FAIL: serve did not say why"; cat "$DIR/log"; exit 1; }
echo "ok   a token too short stops serve, saying why"

echo "metrics smoke test: OK"
