# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 budyk contributors

cmake_minimum_required(VERSION 3.22)
project(budyk VERSION 0.8.21 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# No exceptions, no RTTI — minimal footprint
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>)
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>)

# A plain `cmake -B build` used to produce an unoptimised binary with
# no NDEBUG, and _FORTIFY_SOURCE did nothing in it. Default to Release,
# as a build to install should be; pass -DCMAKE_BUILD_TYPE=Debug (or
# RelWithDebInfo) for debugging. Multi-config generators choose at build
# time and are left alone.
# Sanitizer builds default to RelWithDebInfo instead: optimised, with
# the debug info their reports need.
get_property(BUDYK_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT BUDYK_MULTI_CONFIG AND NOT CMAKE_BUILD_TYPE)
    if(ENABLE_SANITIZERS OR ENABLE_TSAN)
        set(BUDYK_DEFAULT_BUILD_TYPE RelWithDebInfo)
    else()
        set(BUDYK_DEFAULT_BUILD_TYPE Release)
    endif()
    set(CMAKE_BUILD_TYPE ${BUDYK_DEFAULT_BUILD_TYPE} CACHE STRING
        "Build type: Release (default), RelWithDebInfo, Debug, MinSizeRel" FORCE)
endif()

# Security hardening.
# _FORTIFY_SOURCE needs optimisation; Debug builds go without it. Some
# toolchains (Ubuntu's GCC) already define it, at another level: undefine
# first, so the command line decides and no redefinition warning trips
# -Werror.
add_compile_options("$<$<NOT:$<CONFIG:Debug>>:-U_FORTIFY_SOURCE;-D_FORTIFY_SOURCE=2>")
add_compile_options(-fstack-protector-strong)
# Stack-clash and control-flow protection where the compiler has them
# (GCC 8+ / clang 11+; -fcf-protection on x86 only), and a read-only GOT
# with eager binding where the linker supports it.
include(CheckCCompilerFlag)
include(CheckLinkerFlag)
check_c_compiler_flag(-fstack-clash-protection BUDYK_HAVE_STACK_CLASH)
if(BUDYK_HAVE_STACK_CLASH)
    add_compile_options(-fstack-clash-protection)
endif()
check_c_compiler_flag(-fcf-protection=full BUDYK_HAVE_CF_PROTECTION)
if(BUDYK_HAVE_CF_PROTECTION)
    add_compile_options(-fcf-protection=full)
endif()
check_linker_flag(C "LINKER:-z,relro,-z,now" BUDYK_HAVE_RELRO_NOW)
if(BUDYK_HAVE_RELRO_NOW)
    add_link_options("LINKER:-z,relro,-z,now")
endif()

# Warnings are always on. CI adds -DENABLE_WERROR=ON so a new warning
# fails the build; a local or distro build with a newer compiler that
# warns about something new still builds.
add_compile_options(-Wall -Wextra -Wshadow -Wconversion -Wsign-conversion)
# A cast to a pointer that needs more alignment (uint8_t* to uint64_t*):
# x86 forgives the unaligned access, arm64 raises SIGBUS. GCC only, since
# clang's -Wcast-align leaves reinterpret_cast alone.
add_compile_options("$<$<COMPILE_LANG_AND_ID:C,GNU>:-Wcast-align=strict>"
                    "$<$<COMPILE_LANG_AND_ID:CXX,GNU>:-Wcast-align=strict>")
option(ENABLE_WERROR "Treat compiler warnings as errors (used by CI)" OFF)
if(ENABLE_WERROR)
    add_compile_options(-Werror)
endif()

# Platform detection
include(cmake/platform.cmake)

# A 64-bit off_t on a 32-bit glibc too: a ring over 2 GiB (tier1_max_mb)
# failed its ftruncate there. FreeBSD's off_t is 64 bits always.
add_compile_definitions(_FILE_OFFSET_BITS=64)

# Options
option(ENABLE_LLM "Build the LLM client of suggest-rules --ai (Tier B); OFF leaves it out of the binary" ON)
# The rules' exec() (spec §3.6): built in, off until --enable-exec or
# rules.exec.enabled turns it on. OFF leaves it out of the binary, for a
# host where no rule may run a program whatever the config says; the
# alert senders still run curl(1). Up to 0.8.14 the option was OFF and
# read by nothing (its help "Enable exec() action ...", from 0.8.6
# "Reserved, not wired yet ..."): a build directory that cached that OFF
# takes the new default.
get_property(_budyk_exec_help CACHE ENABLE_EXEC PROPERTY HELPSTRING)
if(_budyk_exec_help MATCHES "^(Reserved, not wired yet|Enable exec\\(\\) action in Lua rules)")
    unset(ENABLE_EXEC CACHE)
endif()
option(ENABLE_EXEC "Build the rules' exec(); OFF leaves it out of the binary (alerts still run curl)" ON)
if(ENABLE_EXEC)
    # Every target: the rules library, serve.cpp and the tests agree.
    add_compile_definitions(BUDYK_EXEC_BUILT)
endif()
option(BUILD_TESTS "Build test suite" ON)
option(STATIC_LINK "Static linking for single-binary deployment" ON)

# -static on the final link only works if every dependency resolves to a
# static archive. By default find_library / find_package prefer the shared
# object (liblua5.4.so, libargon2.so, ...), and the link dies with
# "attempted static link of dynamic object". Restrict the search to .a
# before any find_* runs; the setting is inherited by src/ and tests/.
#
# -static applies to every executable, tests included: once dependencies
# are archives, a dynamic test binary can't take them (glibc's libm.a,
# pulled in via LUA_LIBRARIES, only links into a static executable), and
# the tests then exercise the same link mode that ships.
if(STATIC_LINK)
    set(CMAKE_FIND_LIBRARY_SUFFIXES ".a")
    add_link_options(-static)
    # Static ncurses on Debian/Ubuntu (and FreeBSD) is split into
    # libncurses + libtinfo; the shared lib pulls tinfo in via DT_NEEDED,
    # the archive does not. With NEED_NCURSES, FindCurses probes the
    # ncurses archive for cbreak() and appends libtinfo when it's missing.
    set(CURSES_NEED_NCURSES TRUE)
    message(STATUS "STATIC_LINK=ON: resolving dependencies to static archives (.a) only; "
                   "pass -DSTATIC_LINK=OFF to link against shared libraries")
endif()

# AddressSanitizer + UndefinedBehaviorSanitizer, for CI and debugging. Any
# report aborts the process (-fno-sanitize-recover), so a test that hits
# UB or a memory error fails instead of printing and passing. vptr is left
# out because the project builds with -fno-rtti, which it needs.
option(ENABLE_SANITIZERS "Build with ASan + UBSan (needs STATIC_LINK=OFF)" OFF)
if(ENABLE_SANITIZERS)
    if(STATIC_LINK)
        message(FATAL_ERROR "ENABLE_SANITIZERS needs -DSTATIC_LINK=OFF: "
                            "ASan can't be linked into a static binary")
    endif()
    add_compile_options(-fsanitize=address,undefined -fno-sanitize=vptr
                        -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address,undefined)
    # Instrumented allocations and hooks: the rules' CPU time limit is
    # scaled for it (src/rules/lua_engine.cpp).
    add_compile_definitions(BUDYK_SANITIZED=1)
    message(STATUS "Sanitizers: address, undefined")
endif()

# ThreadSanitizer, for CI: two threads (collector tick, HTTP) plus the
# Workers share the hot buffer, the rings, the hub and the session
# store. Not combinable with ASan; -fno-sanitize-recover so a report
# fails the test.
# The fuzz targets in tests/fuzz as libFuzzer binaries (tests/fuzz/run.sh
# fuzzes them), everything else with ASan + UBSan and libFuzzer's
# coverage. Without it they are built with a driver that runs their
# seeds once, in ctest.
option(ENABLE_FUZZING "Build the fuzz targets with libFuzzer, ASan + UBSan (clang, STATIC_LINK=OFF)" OFF)
if(ENABLE_FUZZING)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "ENABLE_FUZZING needs clang (libFuzzer): "
                            "-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++")
    endif()
    if(STATIC_LINK OR ENABLE_SANITIZERS OR ENABLE_TSAN)
        message(FATAL_ERROR "ENABLE_FUZZING needs -DSTATIC_LINK=OFF, and brings its own sanitizers")
    endif()
    add_compile_options(-fsanitize=fuzzer-no-link,address,undefined -fno-sanitize=vptr
                        -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address,undefined)
    add_compile_definitions(BUDYK_SANITIZED=1)
endif()

option(ENABLE_TSAN "Build with ThreadSanitizer (needs STATIC_LINK=OFF)" OFF)
if(ENABLE_TSAN)
    if(STATIC_LINK)
        message(FATAL_ERROR "ENABLE_TSAN needs -DSTATIC_LINK=OFF")
    endif()
    if(ENABLE_SANITIZERS)
        message(FATAL_ERROR "ENABLE_TSAN and ENABLE_SANITIZERS cannot be combined")
    endif()
    add_compile_options(-fsanitize=thread -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=thread)
    add_compile_definitions(BUDYK_SANITIZED=1)   # see ENABLE_SANITIZERS
    # GCC 12/13 report -Warray-bounds inside libstdc++'s std::string when
    # TSan instrumentation meets optimisation (a vector<string> growing
    # in alert.cpp, for one); the code is fine and other builds keep the
    # warning fatal. Leave it visible here, not an error.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-Wno-error=array-bounds)
    endif()
    message(STATUS "Sanitizers: thread")
endif()

# Find dependencies
find_package(PkgConfig QUIET)

# Lua 5.4 — rule engine. No vendored copy is shipped, so a missing Lua must
# fail here rather than surface later as a missing lauxlib.h.
find_package(Lua 5.4 QUIET)
if(NOT LUA_FOUND)
    message(FATAL_ERROR "Lua 5.4 not found (install liblua5.4-dev on Debian/Ubuntu, "
                        "lua54 on FreeBSD; with STATIC_LINK=ON its static archive is required)")
endif()

# libyaml — the config, the rules' simple YAML, the yaml_dom helpers; one
# target, budyk_yaml, for all of them. The system's library when there is
# one; a static build that finds no libyaml.a (FreeBSD's package has none
# since 0.2.7), or -DBUNDLED_LIBYAML=ON, builds it from its pinned release
# source instead (cmake/libyaml.cmake).
option(BUNDLED_LIBYAML "Build libyaml from its pinned release source, not the system's" OFF)
if(NOT BUNDLED_LIBYAML)
    find_library(YAML_LIBRARY yaml)
    find_path(YAML_INCLUDE_DIR yaml.h)
endif()
if(NOT BUNDLED_LIBYAML AND YAML_LIBRARY AND YAML_INCLUDE_DIR)
    add_library(budyk_yaml INTERFACE)
    target_link_libraries(budyk_yaml INTERFACE ${YAML_LIBRARY})
    target_include_directories(budyk_yaml INTERFACE ${YAML_INCLUDE_DIR})
    message(STATUS "libyaml: ${YAML_LIBRARY}")
elseif(BUNDLED_LIBYAML OR STATIC_LINK)
    if(NOT BUNDLED_LIBYAML)
        message(STATUS "libyaml: no static libyaml.a found; building it from source")
    endif()
    include(cmake/libyaml.cmake)
else()
    message(FATAL_ERROR "libyaml not found (install libyaml-dev on Debian/Ubuntu, "
                        "libyaml on FreeBSD), or pass -DBUNDLED_LIBYAML=ON")
endif()

# Sources
add_subdirectory(src)

# Tests
if(BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# API reference: the `docs` target, when doxygen is installed
include(cmake/docs.cmake)

# Install. The man page under share/man (CMAKE_INSTALL_MANDIR): the
# ports tree no longer takes ${PREFIX}/man, and man(1) finds both.
include(GNUInstallDirs)
install(TARGETS budyk DESTINATION bin)
# CMAKE_INSTALL_FULL_SYSCONFDIR: `etc` under the prefix
# (/usr/local/etc/budyk), but /etc/budyk for a prefix of /usr. The
# relative CMAKE_INSTALL_SYSCONFDIR stays `etc` there, under the prefix:
# /usr/etc/budyk. The prefix is the one configured: `cmake --install
# --prefix` does not move this file (tests/check_install.sh).
install(FILES config.example.yaml DESTINATION ${CMAKE_INSTALL_FULL_SYSCONFDIR}/budyk)
install(DIRECTORY rules/ DESTINATION share/budyk/rules)
install(FILES docs/budyk.8 DESTINATION ${CMAKE_INSTALL_MANDIR}/man8)

message(STATUS "")
message(STATUS "  budyk ${PROJECT_VERSION}")
message(STATUS "  Platform:    ${BUDYK_PLATFORM}")
message(STATUS "  LLM:         ${ENABLE_LLM}")
if(ENABLE_EXEC)
    message(STATUS "  exec():      built in, off until --enable-exec or rules.exec.enabled")
else()
    message(STATUS "  exec():      left out (ENABLE_EXEC=OFF)")
endif()
message(STATUS "  Static:      ${STATIC_LINK}")
message(STATUS "")
