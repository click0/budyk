#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# Make a FreeBSD sysroot on a Linux host, for the cross toolchain files
# next to this script:
#
#   cmake/toolchains/freebsd-sysroot.sh VERSION ARCH DIR
#   cmake -B build-freebsd --toolchain cmake/toolchains/freebsd-ARCH.cmake \
#         -DFREEBSD_SYSROOT=DIR
#
# VERSION is a FreeBSD release (14.4, 15.1, ...), ARCH amd64 or aarch64.
# DIR gets the release's headers and libraries (/usr/include, /usr/lib and
# /lib of base.txz), and in usr/local the static libyaml, Lua and Argon2
# budyk links: the budyk-static-deps archive for that major and machine
# (cmake/static-deps.sh), laid out as FreeBSD's packages are. Those are
# static archives only (libyaml's package has had none since 0.2.7): a
# shared cross build needs the packages' libraries put there instead.
#
# Every download is checked: base.txz against the release's MANIFEST, the
# archive against the SHA-256 cmake/static-deps.sh pins. A DIR that already
# has the same release, machine and archive is left as it is.
#
# FREEBSD_DIST overrides the release directory (a mirror, or
# https://ftp-archive.freebsd.org/pub/FreeBSD-Archive/old-releases/... for a
# release past its end of life).
#
# Needs curl, GNU tar with xz and sha256sum.

set -eu
VER=${1:?usage: freebsd-sysroot.sh VERSION ARCH DIR}
ARCH=${2:?usage: freebsd-sysroot.sh VERSION ARCH DIR}
DIR=${3:?usage: freebsd-sysroot.sh VERSION ARCH DIR}
HERE=$(cd "$(dirname "$0")" && pwd)

case "$ARCH" in
    amd64)   DISTARCH=amd64 ;;
    aarch64) DISTARCH=arm64/aarch64 ;;
    *) echo "freebsd-sysroot.sh: ARCH is amd64 or aarch64, not '$ARCH'" >&2; exit 2 ;;
esac
case "$VER" in
    [0-9]*.[0-9]*) MAJOR=${VER%%.*} ;;
    *) echo "freebsd-sysroot.sh: VERSION is a release such as 14.4, not '$VER'" >&2; exit 2 ;;
esac
DIST=${FREEBSD_DIST:-https://download.freebsd.org/releases/$DISTARCH/$VER-RELEASE}

mkdir -p "$DIR"
DIR=$(cd "$DIR" && pwd)

# --- Base: headers and libraries --------------------------------------------
if [ "$(cat "$DIR/.budyk-sysroot" 2>/dev/null)" = "$VER $ARCH" ]; then
    echo "$DIR: FreeBSD $VER $ARCH base already there"
else
    DL=$(mktemp -d)
    trap 'rm -rf "$DL"' EXIT
    echo "base.txz of FreeBSD $VER $ARCH"
    curl -fsSL --retry 3 -o "$DL/MANIFEST" "$DIST/MANIFEST"
    curl -fsSL --retry 3 -o "$DL/base.txz" "$DIST/base.txz"
    want=$(awk '$1 == "base.txz" { print $2 }' "$DL/MANIFEST")
    have=$(sha256sum "$DL/base.txz" | cut -c1-64)
    if [ -z "$want" ] || [ "$want" != "$have" ]; then
        echo "freebsd-sysroot.sh: base.txz has sha256 $have, its MANIFEST says '$want'" >&2
        exit 1
    fi
    tar --warning=no-unknown-keyword --no-same-owner -xJf "$DL/base.txz" -C "$DIR" \
        --exclude=./usr/lib/debug --exclude=./usr/lib/clang \
        ./usr/include ./usr/lib ./lib
    echo "$VER $ARCH" > "$DIR/.budyk-sysroot"
fi

# --- The static libyaml, Lua and Argon2 -------------------------------------
"$HERE/../static-deps.sh" "freebsd$MAJOR-$ARCH" "$DIR/usr/local"

echo "$DIR: FreeBSD $VER $ARCH sysroot"
