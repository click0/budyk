# SPDX-License-Identifier: BSD-3-Clause
# cmake/platform.cmake — detect the target OS and set platform flags.
#
# The target is CMAKE_SYSTEM_NAME: the host, or the system a toolchain file
# names (cmake/toolchains/freebsd-*.cmake cross-compiles for FreeBSD).
# -DBUDYK_PLATFORM=linux|freebsd is accepted (CI and the docs pass it) but
# only checked against that: a mismatch is an error rather than a silently
# ignored flag.

if(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
    set(_budyk_host "freebsd")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(_budyk_host "linux")
else()
    set(_budyk_host "unknown")
endif()

if(DEFINED BUDYK_PLATFORM AND NOT BUDYK_PLATFORM STREQUAL _budyk_host)
    message(FATAL_ERROR
        "BUDYK_PLATFORM=${BUDYK_PLATFORM} but this build is for ${_budyk_host} "
        "(${CMAKE_SYSTEM_NAME}). Drop the flag or pass -DBUDYK_PLATFORM=${_budyk_host}; "
        "for FreeBSD on a Linux host, --toolchain cmake/toolchains/freebsd-amd64.cmake "
        "(or freebsd-aarch64.cmake).")
endif()
set(BUDYK_PLATFORM "${_budyk_host}" CACHE STRING
    "Target platform (from CMAKE_SYSTEM_NAME; linux or freebsd)" FORCE)

if(BUDYK_PLATFORM STREQUAL "freebsd")
    add_definitions(-DBUDYK_FREEBSD)
    # __FreeBSD_version comes from the system headers.
    set(BUDYK_PLATFORM_LIBS kvm devstat util)
elseif(BUDYK_PLATFORM STREQUAL "linux")
    add_definitions(-DBUDYK_LINUX)
    set(BUDYK_PLATFORM_LIBS "")
else()
    message(WARNING "Unsupported platform: ${CMAKE_SYSTEM_NAME}")
endif()

# A cross build for FreeBSD reads the sysroot's libc++ headers
# (cmake/toolchains/freebsd.cmake sets BUDYK_FREEBSD_LIBCXX_MAJOR). libc++
# supports the Clang of its own release and the one before; the toolchain
# takes clang 18 first all the same (14.5's libc++ 21 wants 20 or later),
# so an older clang is said, not refused: clang-tidy 18 misread 14.5's
# unique_ptr, and a libc++ that leans on a newer Clang may not build.
if(BUDYK_FREEBSD_LIBCXX_MAJOR AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    string(REGEX MATCH "^[0-9]+" _budyk_clang_major "${CMAKE_CXX_COMPILER_VERSION}")
    math(EXPR _budyk_clang_min "${BUDYK_FREEBSD_LIBCXX_MAJOR} - 1")
    if(_budyk_clang_major LESS _budyk_clang_min)
        message(WARNING
            "The FreeBSD sysroot's libc++ is ${BUDYK_FREEBSD_LIBCXX_MAJOR}, which supports "
            "Clang ${_budyk_clang_min} and later; this build uses Clang "
            "${CMAKE_CXX_COMPILER_VERSION} (${CMAKE_CXX_COMPILER}), which it does not "
            "support. -DBUDYK_FREEBSD_CLANG_VERSIONS=${BUDYK_FREEBSD_LIBCXX_MAJOR} (with "
            "clang-${BUDYK_FREEBSD_LIBCXX_MAJOR} installed) builds with a Clang it does.")
    endif()
    message(STATUS "FreeBSD sysroot's libc++ ${BUDYK_FREEBSD_LIBCXX_MAJOR}, Clang ${CMAKE_CXX_COMPILER_VERSION}")
endif()
