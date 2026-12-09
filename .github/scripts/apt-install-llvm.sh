#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# Install the LLVM a FreeBSD cross build uses:
#
#   .github/scripts/apt-install-llvm.sh SYSROOT [TOOL...]
#
# The compiler is clang 18, the cross toolchain's first choice
# (BUDYK_FREEBSD_CLANG_VERSIONS in cmake/toolchains/freebsd.cmake: 18,
# then 21): clang-18, lld-18 and llvm-18. Each TOOL (clang-tidy, ...) is
# of the version of SYSROOT's libc++ instead, N (FreeBSD 14.5: 21), since
# it reads those headers and clang-tidy 18 misreads 14.5's libc++ 21:
# TOOL-N. In a GitHub job, BUDYK_LLVM=18 (the compiler's: llvm-strip-18)
# and BUDYK_LIBCXX_LLVM=N (clang-tidy-N) go into its environment and
# /usr/lib/llvm-18/bin first on its PATH for the steps after (the
# versioned packages have no plain llvm-strip, llvm-ar, ...).
set -eu
SYSROOT=${1:?usage: apt-install-llvm.sh SYSROOT [TOOL...]}
shift
CC_LLVM=18
config=$SYSROOT/usr/include/c++/v1/__config
v=$(sed -nE 's/^#[[:space:]]*define[[:space:]]+_LIBCPP_VERSION[[:space:]]+([0-9]+).*/\1/p' "$config" | head -1)
[ -n "$v" ] || { echo "apt-install-llvm.sh: no _LIBCPP_VERSION in $config" >&2; exit 1; }
n=$((v / 10000))
pkgs="clang-$CC_LLVM lld-$CC_LLVM llvm-$CC_LLVM"
for t in "$@"; do pkgs="$pkgs $t-$n"; done
echo "compiler: LLVM $CC_LLVM; FreeBSD sysroot's libc++ $v: tools of LLVM $n ($pkgs)"
# shellcheck disable=SC2086 # one word per package
"$(dirname "$0")/apt-install.sh" $pkgs
clang-$CC_LLVM --version | head -1
if [ -n "${GITHUB_ENV:-}" ]; then
    echo "BUDYK_LLVM=$CC_LLVM" >> "$GITHUB_ENV"
    echo "BUDYK_LIBCXX_LLVM=$n" >> "$GITHUB_ENV"
fi
[ -z "${GITHUB_PATH:-}" ] || echo "/usr/lib/llvm-$CC_LLVM/bin" >> "$GITHUB_PATH"
