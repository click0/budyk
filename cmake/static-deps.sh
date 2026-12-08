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

VERSION=1.0.0
if [ "$TARGET" = host ]; then
    [ "$(uname -s)" = FreeBSD ] || { echo "static-deps.sh: 'host' is for FreeBSD, this is $(uname -s)" >&2; exit 2; }
    TARGET=freebsd$(uname -r | cut -d. -f1)-$(uname -p)
fi
case "$TARGET" in
    freebsd14-amd64)   SHA=41eef35aa054dc407097b2fc99017cf6d14c063765b2fdc96517c8560b1b11ba ;;
    freebsd14-aarch64) SHA=b08c83b3961a7743b3d53035c6d7f4b88fa4749bea70205cbd68536342a4a5f9 ;;
    freebsd15-amd64)   SHA=dad7a7951ddb980fb4688043edada7e75e2c6f90525b536126a1be068719820b ;;
    freebsd15-aarch64) SHA=d3dd9b276d965fe1fee17115ba25d687955b6a72e651e59676b5aa169356ce86 ;;
    linux-amd64)       SHA=930638a03451bb92498807bb8414d51ec783440946866584c6c2422ad294f02c ;;
    *)
        echo "static-deps.sh: no budyk-static-deps $VERSION archive for '$TARGET'" \
             "(freebsd14|freebsd15-amd64|aarch64, linux-amd64)" >&2
        exit 2 ;;
esac
NAME=budyk-static-deps-$VERSION-$TARGET
URL=https://github.com/click0/budyk-static-deps/releases/download/v$VERSION/$NAME.tar.gz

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
