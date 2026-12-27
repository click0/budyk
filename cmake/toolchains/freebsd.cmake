# SPDX-License-Identifier: BSD-3-Clause
# cmake/toolchains/freebsd.cmake — the part freebsd-amd64.cmake and
# freebsd-aarch64.cmake share: cross-compile budyk for FreeBSD on a Linux
# host with clang and lld, against a sysroot freebsd-sysroot.sh made.
#
# FREEBSD_SYSROOT (-D or the environment) names the sysroot; the FreeBSD
# version the target triple carries comes from its sys/param.h. The
# compilers are clang-<v> / clang++-<v> for the first v of
# BUDYK_FREEBSD_CLANG_VERSIONS on PATH (18, then 21), else clang / clang++
# (-DCMAKE_C_COMPILER=... for another); llvm-ar-<v> and llvm-ranlib-<v>,
# or llvm-ar and llvm-ranlib, are the archivers when they are on PATH.

set(CMAKE_SYSTEM_NAME FreeBSD)
set(CMAKE_SYSTEM_PROCESSOR ${BUDYK_FREEBSD_PROCESSOR})

if(NOT FREEBSD_SYSROOT AND DEFINED ENV{FREEBSD_SYSROOT})
    # Cached, so a later re-run of cmake does not need the environment.
    set(FREEBSD_SYSROOT "$ENV{FREEBSD_SYSROOT}" CACHE PATH "The FreeBSD sysroot")
endif()
if(NOT FREEBSD_SYSROOT OR NOT EXISTS "${FREEBSD_SYSROOT}/usr/include/sys/param.h")
    message(FATAL_ERROR
        "FREEBSD_SYSROOT='${FREEBSD_SYSROOT}' is not a FreeBSD sysroot (no usr/include/sys/param.h). "
        "Make one with cmake/toolchains/freebsd-sysroot.sh VERSION ${BUDYK_FREEBSD_ARCH} DIR "
        "and pass -DFREEBSD_SYSROOT=DIR.")
endif()
# try_compile() projects read this file again, without the cache.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES FREEBSD_SYSROOT)

# __FreeBSD_version 1405000 is 14.5; clang takes __FreeBSD__ from the triple.
file(STRINGS "${FREEBSD_SYSROOT}/usr/include/sys/param.h" _budyk_fbsd_version
     REGEX "^#define[ \t]+__FreeBSD_version[ \t]+[0-9]+")
string(REGEX MATCH "[0-9]+$" _budyk_fbsd_version "${_budyk_fbsd_version}")
math(EXPR _budyk_fbsd_major "${_budyk_fbsd_version} / 100000")
math(EXPR _budyk_fbsd_minor "${_budyk_fbsd_version} / 1000 % 100")
set(_budyk_triple
    "${BUDYK_FREEBSD_TRIPLE_ARCH}-unknown-freebsd${_budyk_fbsd_major}.${_budyk_fbsd_minor}")

set(CMAKE_SYSROOT "${FREEBSD_SYSROOT}")

# The compilers: clang 18 (Ubuntu 24.04's, budyk's compiler until 0.8.11)
# first, clang 21 when there is no 18, else plain clang. The sysroot's C++
# library is FreeBSD's own libc++, which supports only the Clang of its own
# release and the one before: 15.1's libc++ 19 takes 18, 14.5's and 15.2's
# libc++ 21 wants 20 or later, and cmake/platform.cmake says so when the clang taken
# is older (clang-tidy 18 misread 14.5's unique_ptr; CI's FreeBSD
# clang-tidy is the libc++'s version). -DBUDYK_FREEBSD_CLANG_VERSIONS=21
# takes 21 first.
set(BUDYK_FREEBSD_CLANG_VERSIONS "18;21" CACHE STRING
    "clang versions a FreeBSD cross build tries, in order (clang-<v>), before plain clang")
file(STRINGS "${FREEBSD_SYSROOT}/usr/include/c++/v1/__config" _budyk_libcxx
     REGEX "^#[ \t]*define[ \t]+_LIBCPP_VERSION[ \t]+[0-9]+")
string(REGEX MATCH "[0-9]+$" _budyk_libcxx "${_budyk_libcxx}")
if(_budyk_libcxx)
    math(EXPR BUDYK_FREEBSD_LIBCXX_MAJOR "${_budyk_libcxx} / 10000")   # 210108 -> 21
endif()
set(_budyk_cc_names "")
set(_budyk_cxx_names "")
set(_budyk_ar_names "")
set(_budyk_ranlib_names "")
foreach(_budyk_v IN LISTS BUDYK_FREEBSD_CLANG_VERSIONS)
    list(APPEND _budyk_cc_names clang-${_budyk_v})
    list(APPEND _budyk_cxx_names clang++-${_budyk_v})
    list(APPEND _budyk_ar_names llvm-ar-${_budyk_v})
    list(APPEND _budyk_ranlib_names llvm-ranlib-${_budyk_v})
endforeach()
# Each name is looked for on the whole PATH before the next: the order of
# the list is the order of preference.
if(NOT CMAKE_C_COMPILER)
    find_program(_budyk_cc NAMES ${_budyk_cc_names} clang NO_CMAKE_FIND_ROOT_PATH NO_CACHE)
    set(CMAKE_C_COMPILER "${_budyk_cc}")
endif()
if(NOT CMAKE_CXX_COMPILER)
    find_program(_budyk_cxx NAMES ${_budyk_cxx_names} clang++ NO_CMAKE_FIND_ROOT_PATH NO_CACHE)
    set(CMAKE_CXX_COMPILER "${_budyk_cxx}")
endif()
set(CMAKE_C_COMPILER_TARGET "${_budyk_triple}")
set(CMAKE_CXX_COMPILER_TARGET "${_budyk_triple}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "-fuse-ld=lld")
find_program(BUDYK_LLVM_AR NAMES ${_budyk_ar_names} llvm-ar)
find_program(BUDYK_LLVM_RANLIB NAMES ${_budyk_ranlib_names} llvm-ranlib)
if(BUDYK_LLVM_AR AND BUDYK_LLVM_RANLIB)
    set(CMAKE_AR "${BUDYK_LLVM_AR}" CACHE FILEPATH "Archiver")
    set(CMAKE_RANLIB "${BUDYK_LLVM_RANLIB}" CACHE FILEPATH "Ranlib")
endif()

# Headers and libraries from the sysroot only; programs (xxd) from the host.
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
