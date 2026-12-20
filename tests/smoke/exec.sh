#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# A rule's exec() on the running daemon, turned on by rules.exec.enabled
# and then by --enable-exec: it runs its command (a file appears), or in
# a build without exec() (-DENABLE_EXEC=OFF, the second argument "off")
# the daemon says so at start, naming what asked for it, the rule gets
# the same error, nothing runs and the daemon serves all the same.
#
#   tests/smoke/exec.sh path/to/budyk [on|off] [port]

set -eu
BIN=${1:?usage: exec.sh path/to/budyk [on|off] [port]}
WANT=${2:-on}
PORT=${3:-18771}
case $WANT in on|off) ;; *) echo "exec.sh: on or off, not '$WANT'"; exit 2 ;; esac
DIR=$(mktemp -d)
PID=
trap 'kill "$PID" 2>/dev/null || true; rm -rf "$DIR"' EXIT

fail=0
# run <name> <exec.enabled> <serve flags...>: a daemon of its own for 3 s
# with a rule that touches $DIR/<name> through exec() every tick.
run() {
    name=$1 enabled=$2
    shift 2
    rm -rf "$DIR/data"
    mkdir "$DIR/data"
    cat > "$DIR/rules.lua" <<EOF
watch('touch', { cooldown = 0, when = function()
  return exec({ '/bin/sh', '-c', 'touch $DIR/$name' }, { timeout = 5, wait = true }).ok
end })
EOF
    cat > "$DIR/config.yaml" <<EOF
data_dir: $DIR/data
listen: 127.0.0.1
port: $PORT
collection:
  mode: always
  l3: { interval: 1 }
rules:
  path: $DIR/rules.lua
  exec: { enabled: $enabled }
EOF
    : > "$DIR/$name.log"
    "$BIN" serve --config "$DIR/config.yaml" "$@" >> "$DIR/$name.log" 2>&1 &
    PID=$!
    i=0
    until curl -s -o /dev/null "http://127.0.0.1:$PORT/api/health"; do
        i=$((i + 1))
        [ "$i" -lt 50 ] || { echo "FAIL: $name: the daemon did not start"; cat "$DIR/$name.log"; exit 1; }
        sleep 0.1
    done
    sleep 3
    code=$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$PORT/api/health")
    [ "$code" = 200 ] || { echo "FAIL: $name: /api/health $code after 3 s"; fail=1; }
    kill -TERM "$PID"
    wait "$PID" || { echo "FAIL: $name: the daemon exited non-zero after SIGTERM"; fail=1; }
    PID=
    cat "$DIR/$name.log" >> "$DIR/log"
}

# check <name> <what asked for it>
check() {
    name=$1 asked=$2
    if [ "$WANT" = on ]; then
        if [ -e "$DIR/$name" ] && ! grep -q "ENABLE_EXEC=OFF" "$DIR/$name.log"; then
            echo "ok   $asked: the rule's exec() ran its command"
        else
            echo "FAIL: $asked: exec() did not run: $(grep -i exec "$DIR/$name.log" | head -3)"; fail=1
        fi
        return
    fi
    if [ -e "$DIR/$name" ]; then
        echo "FAIL: $asked: a build without exec() ran the rule's command"; fail=1
    elif ! grep -q "budyk serve: $asked asks for exec(), but exec is not in this budyk: it was built with -DENABLE_EXEC=OFF" "$DIR/$name.log"; then
        echo "FAIL: $asked: no word at start that exec() is not built: $(head -3 "$DIR/$name.log")"; fail=1
    elif [ "$(grep -c "ENABLE_EXEC=OFF" "$DIR/$name.log")" -lt 2 ]; then
        echo "FAIL: $asked: the rule's exec() error is not logged: $(grep -i exec "$DIR/$name.log" | head -3)"; fail=1
    else
        echo "ok   $asked: said at start, the rule's exec() fails, nothing ran, the daemon serves"
    fi
}

run config true
check config rules.exec.enabled
run flag false --enable-exec
check flag --enable-exec

if grep -E "ERROR: (Address|Leak)Sanitizer|ThreadSanitizer|runtime error:" "$DIR/log"; then
    echo "FAIL: sanitizer report in the daemon log"; fail=1
fi

if [ "$fail" -eq 0 ]; then
    echo "exec smoke test ($WANT): PASS"
else
    echo "exec smoke test ($WANT): FAIL"; tail -20 "$DIR/log"
fi
exit "$fail"
