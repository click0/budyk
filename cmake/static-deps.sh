#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# Unpack the static libyaml, Lua and Argon2 budyk links into DIR, from the
# budyk-static-deps release pinned here
# (https://github.com/click0/budyk-static-deps):
#
#   cmake/static-deps.sh TARGET DIR
#
# TARGET is freebsd14-amd64, freebsd14-aarch64, freebsd15-amd64,
# freebsd15-aarch64 or linux-amd64; `host` takes the one of the FreeBSD
# it runs on (freebsd<major>-<uname -p>). The archive is laid out as
# FreeBSD's packages are under /usr/local (include/lua54/,
# lib/liblua-5.4.a, lib/libyaml.a, lib/libargon2.a): unpack it into a
# sysroot's usr/local (freebsd-sysroot.sh does), or into a directory
# given to cmake as -DCMAKE_PREFIX_PATH, which is searched before
# /usr/local.
#
# Each archive's SHA-256 is pinned below; a download with another is
# refused. BUDYK_STATIC_DEPS_ARCHIVE=FILE takes a copy already on disk
# instead of downloading it (checked the same). A DIR that already has
# this archive is left as it is.
#
# Needs curl or fetch(1), sha256sum or sha256(1), and tar.

set -eu
TARGET=${1:?usage: static-deps.sh TARGET DIR}
DIR=${2:?usage: static-deps.sh TARGET DIR}

# The budyk-static-deps release the archives below are from: that
# repository's own version, not budyk's (which is project(VERSION) in
# CMakeLists.txt). A new release there means this and the hashes here.
DEPS_VERSION=1.0.1
if [ "$TARGET" = host ]; then
    [ "$(uname -s)" = FreeBSD ] || { echo "static-deps.sh: 'host' is for FreeBSD, this is $(uname -s)" >&2; exit 2; }
    TARGET=freebsd$(uname -r | cut -d. -f1)-$(uname -p)
fi
case "$TARGET" in
    freebsd14-amd64)   SHA=dc3c80ff00d10f350727dd9366ab9a12e5ffa44e98712b66ecaa83a7a7c56a08 ;;
    freebsd14-aarch64) SHA=886c16cc5cf260869ea8c013aba8bb695e55114109e99f0e60c0d1360c0baf79 ;;
    freebsd15-amd64)   SHA=17b57e67cb022a6e9691600640b4c686d30e407ecb01f99ae66a1653f9d1a34f ;;
    freebsd15-aarch64) SHA=29378ad2b5a9c731e8a60798ec9662864ddfa08d5c05641ac6a7b36bd40131ac ;;
    linux-amd64)       SHA=4cab5bd7cab4c6a02d91370293364967c7af4fcd6e2a52a2f2a426730d43dd29 ;;
    *)
        echo "static-deps.sh: no budyk-static-deps $DEPS_VERSION archive for '$TARGET'" \
             "(freebsd14|freebsd15-amd64|aarch64, linux-amd64)" >&2
        exit 2 ;;
esac
NAME=budyk-static-deps-$DEPS_VERSION-$TARGET
URL=https://github.com/click0/budyk-static-deps/releases/download/v$DEPS_VERSION/$NAME.tar.gz

mkdir -p "$DIR"
DIR=$(cd "$DIR" && pwd)
if [ "$(cat "$DIR/.budyk-static-deps" 2>/dev/null)" = "$NAME $SHA" ]; then
    echo "$DIR: $NAME already there"
    exit 0
fi
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

if [ -n "${BUDYK_STATIC_DEPS_ARCHIVE:-}" ]; then
    cp "$BUDYK_STATIC_DEPS_ARCHIVE" "$TMP/deps.tar.gz"
elif command -v curl > /dev/null 2>&1; then
    curl -fsSL --retry 3 -o "$TMP/deps.tar.gz" "$URL"
else
    fetch -q -o "$TMP/deps.tar.gz" "$URL"
fi
if command -v sha256sum > /dev/null 2>&1; then
    have=$(sha256sum "$TMP/deps.tar.gz" | cut -c1-64)
else
    have=$(sha256 -q "$TMP/deps.tar.gz")
fi
if [ "$have" != "$SHA" ]; then
    echo "static-deps.sh: $NAME.tar.gz has sha256 $have, budyk expects $SHA" >&2
    exit 1
fi
tar -xzf "$TMP/deps.tar.gz" -C "$DIR" --strip-components=1
echo "$NAME $SHA" > "$DIR/.budyk-static-deps"
echo "$DIR: $NAME"
