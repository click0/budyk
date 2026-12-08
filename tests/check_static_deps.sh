#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# Check that a static build took libyaml, Lua and Argon2 from the
# budyk-static-deps archive unpacked in DIR (cmake/static-deps.sh), not
# from the system's packages, which may be installed beside it, nor
# libyaml's source fallback (cmake/libyaml.cmake):
#
#   tests/check_static_deps.sh BUILD DIR
#
# BUILD is a configured build directory: what its CMakeCache.txt found for
# each library and its headers must be under DIR.

set -eu
BUILD=${1:?usage: check_static_deps.sh BUILD DIR}
DIR=${2:?usage: check_static_deps.sh BUILD DIR}
DIR=$(cd "$DIR" && pwd)
cache=$BUILD/CMakeCache.txt
[ -f "$cache" ] || { echo "check_static_deps.sh: no $cache" >&2; exit 2; }

fail=0
for var in YAML_LIBRARY YAML_INCLUDE_DIR LUA_LIBRARY LUA_INCLUDE_DIR ARGON2_LIB ARGON2_INCLUDE_DIR; do
    val=$(sed -n "s/^$var:[A-Z]*=//p" "$cache")
    case "$val" in
        "$DIR"/*) echo "ok   $var=$val" ;;
        *) echo "FAIL $var=${val:-(not set)}: not from $DIR" >&2; fail=1 ;;
    esac
done
exit "$fail"
