#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# Install the LLVM a FreeBSD cross build uses:
#
#   .github/scripts/apt-install-llvm.sh SYSROOT [TOOL...]
#
# The compiler is clang 18, the cross toolchain's first choice
# (BUDYK_FREEBSD_CLANG_VERSIONS in cmake/toolchains/freebsd.cmake: 18,
# then 21): clang-18, lld-18 and llvm-18; where the archive has no
# clang-18 (GitHub's ubuntu-26.04 image of 2026-12-07 found none), 21,
# as the toolchain itself falls back. Each TOOL (clang-tidy, ...) is
# of the version of SYSROOT's libc++ instead, N (FreeBSD 14.5: 21), since
# it reads those headers and clang-tidy 18 misreads 14.5's libc++ 21:
# TOOL-N. In a GitHub job, BUDYK_LLVM (the compiler's: llvm-strip-18)
# and BUDYK_LIBCXX_LLVM=N (clang-tidy-N) go into its environment and
# /usr/lib/llvm-<compiler's>/bin first on its PATH for the steps after
# (the versioned packages have no plain llvm-strip, llvm-ar, ...).
set -eu
SYSROOT=${1:?usage: apt-install-llvm.sh SYSROOT [TOOL...]}
shift
# The package lists first: whether the archive has clang-18 is theirs.
"$(dirname "$0")/apt-install.sh" || exit 1
CC_LLVM=18
if ! apt-cache policy clang-18 2> /dev/null | grep -q 'Candidate: [0-9]'; then
    echo "apt-install-llvm.sh: the archive has no clang-18: LLVM 21, the toolchain's next"
    CC_LLVM=21
fi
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
