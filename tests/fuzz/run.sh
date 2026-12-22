#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# Fuzz each target of a build configured with -DENABLE_FUZZING=ON for
# SECONDS (default 60), starting from its seeds in tests/fuzz/corpus/.
# The corpus it grows is kept in OUT/corpus/<target> (the repository's is
# left as it is), and a crash, a leak, a timeout or an out-of-memory input
# in OUT/<target>-<kind>-<hash>: add one that is fixed to the target's
# corpus, where ctest runs it from then on.
#
#   tests/fuzz/run.sh BUILD [SECONDS] [OUT] [TARGET...]

set -u
BUILD=${1:?usage: run.sh BUILD [SECONDS] [OUT] [TARGET...]}
SECONDS_EACH=${2:-60}
OUT=${3:-fuzz-out}
shift 3 2> /dev/null || shift $#
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$OUT/corpus"
OUT=$(cd "$OUT" && pwd)

targets=$*
[ -n "$targets" ] || targets=$(cd "$BUILD/tests/fuzz" && ls fuzz_* 2> /dev/null)
[ -n "$targets" ] || { echo "run.sh: no fuzz target in $BUILD/tests/fuzz (configure with -DENABLE_FUZZING=ON)"; exit 2; }

failed=
for t in $targets; do
    mkdir -p "$OUT/corpus/$t"
    echo "=== $t, ${SECONDS_EACH} s"
    # The config loader logs a bad value, the hub a dropped client, an
    # LLM reply's rules and a rules file their alerts, on stderr: a line
    # an input. -close_fd_mask=2 sends the target's stderr to /dev/null,
    # libFuzzer's own output and a sanitizer's report not.
    case $t in
        fuzz_config|fuzz_ws_frames|fuzz_llm_reply|fuzz_rules_lua) quiet=-close_fd_mask=2 ;;
        *) quiet= ;;
    esac
    # A target's words, where it has them (tests/fuzz/<target>.dict).
    dict=
    [ -f "$HERE/$t.dict" ] && dict=-dict="$HERE/$t.dict"
    # -timeout: an input that runs past 10 s is a hang; -rss_limit_mb:
    # past 2 GiB, a leak or an unbounded allocation.
    if "$BUILD/tests/fuzz/$t" "$OUT/corpus/$t" "$HERE/corpus/$t" \
            -max_total_time="$SECONDS_EACH" -timeout=10 -rss_limit_mb=2048 \
            -artifact_prefix="$OUT/$t-" -print_final_stats=1 $quiet ${dict:+"$dict"} > "$OUT/$t.log" 2>&1; then
        grep -E '^stat::number_of_executed_units|^#[0-9]+.*DONE' "$OUT/$t.log" | tail -1
    else
        echo "FAIL: $t (log: $OUT/$t.log)"
        grep -E 'ERROR: |SUMMARY: |Test unit written to' "$OUT/$t.log" | head -5
        failed="$failed $t"
    fi
done
if [ -n "$failed" ]; then echo "fuzz: FAIL:$failed"; exit 1; fi
echo "fuzz: PASS"
