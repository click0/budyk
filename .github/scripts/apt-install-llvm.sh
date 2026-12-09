#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# Install the LLVM a FreeBSD cross build needs: the version of the
# sysroot's libc++, which FreeBSD's base clang built and which supports
# only the Clang of its own release and the one before (cmake/platform.cmake
# refuses an older one):
#
#   .github/scripts/apt-install-llvm.sh SYSROOT [TOOL...]
#
# Installs clang-N, lld-N, llvm-N and each TOOL-N (clang-tidy, ...) with
# apt-install.sh, N being the libc++ major of SYSROOT (FreeBSD 14.5: 21;
# Ubuntu 26.04 has 20 to 22), prints it, and in a GitHub job puts
# BUDYK_LLVM=N in its environment and /usr/lib/llvm-N/bin first on its
# PATH for the steps after (the versioned packages have no plain
# llvm-strip, llvm-ar, ...). The toolchain file takes clang-N and
# llvm-ar-N by itself.
set -eu
SYSROOT=${1:?usage: apt-install-llvm.sh SYSROOT [TOOL...]}
shift
config=$SYSROOT/usr/include/c++/v1/__config
v=$(sed -nE 's/^#[[:space:]]*define[[:space:]]+_LIBCPP_VERSION[[:space:]]+([0-9]+).*/\1/p' "$config" | head -1)
[ -n "$v" ] || { echo "apt-install-llvm.sh: no _LIBCPP_VERSION in $config" >&2; exit 1; }
n=$((v / 10000))
pkgs="clang-$n lld-$n llvm-$n"
for t in "$@"; do pkgs="$pkgs $t-$n"; done
echo "FreeBSD sysroot's libc++ $v: LLVM $n ($pkgs)"
# shellcheck disable=SC2086 # one word per package
"$(dirname "$0")/apt-install.sh" $pkgs
clang-$n --version | head -1
[ -z "${GITHUB_ENV:-}" ] || echo "BUDYK_LLVM=$n" >> "$GITHUB_ENV"
[ -z "${GITHUB_PATH:-}" ] || echo "/usr/lib/llvm-$n/bin" >> "$GITHUB_PATH"
