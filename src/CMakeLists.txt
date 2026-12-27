# SPDX-License-Identifier: BSD-3-Clause

# Core library (C++17, no I/O)
add_library(budyk_core STATIC
    core/json_text.cpp
    core/metric_set.cpp
    core/sample.cpp
    core/codec.cpp
)
target_include_directories(budyk_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# Platform compile-time guard. Source files (notably src/main.cpp) use
# BUDYK_LINUX / BUDYK_FREEBSD to pick the right collector ABI.
if(BUDYK_PLATFORM STREQUAL "linux")
    target_compile_definitions(budyk_core PUBLIC BUDYK_LINUX)
elseif(BUDYK_PLATFORM STREQUAL "freebsd")
    target_compile_definitions(budyk_core PUBLIC BUDYK_FREEBSD)
endif()

# Platform collector (C)
if(BUDYK_PLATFORM STREQUAL "freebsd")
    add_library(budyk_collector STATIC
        collector/freebsd/cpu.c
        collector/freebsd/memory.c
        collector/freebsd/network.c
        collector/freebsd/disk.c
        collector/freebsd/system.c
        collector/freebsd/netstat.c
        collector/freebsd/fs.c
        collector/freebsd/zfs.c
        collector/freebsd/jails.c
        collector/freebsd/jail_net.c
        collector/detail.c
        collector/zfs_common.c
        collector/jails_common.c
        collector/gpu.c
    )
    # libkvm + libdevstat both in base. kvm for swap accounting,
    # devstat for aggregate disk I/O in collector/freebsd/disk.c.
    # Listed in dependency order (devstat uses kvm) — it matters for .a.
    target_link_libraries(budyk_collector PUBLIC devstat kvm)
    if(STATIC_LINK)
        # libkvm.a calls into libelf (kvm_open → elf_begin, gelf_getehdr,
        # ...). libkvm.so pulls it in via DT_NEEDED; the archive doesn't.
        target_link_libraries(budyk_collector PUBLIC elf)
    endif()
elseif(BUDYK_PLATFORM STREQUAL "linux")
    add_library(budyk_collector STATIC
        collector/linux/cgroup.c
        collector/linux/cpu.c
        collector/linux/memory.c
        collector/linux/network.c
        collector/linux/disk.c
        collector/linux/system.c
        collector/linux/netstat.c
        collector/linux/fs.c
        collector/linux/proc_root.c
        collector/linux/zfs.c
        collector/linux/jails.c
        collector/detail.c
        collector/zfs_common.c
        collector/jails_common.c
        collector/gpu.c
    )
else()
    message(FATAL_ERROR "No collector for platform: ${BUDYK_PLATFORM}")
endif()
target_include_directories(budyk_collector PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# budyk_racct_name(): the names are core's, shared with the rules and the web.
target_link_libraries(budyk_collector PUBLIC budyk_core)

# Scheduler
# Small shared helpers with I/O or a library behind them, which core/
# (pure) must not carry: the data_dir lock, private temp files, libyaml
# DOM lookups. libyaml is budyk_yaml (the top-level CMakeLists.txt).
add_library(budyk_util STATIC
    util/dir_lock.cpp
    util/sandbox.cpp
    util/self_exe.cpp
    util/text_file.cpp
    util/tmpfile.cpp
    util/yaml_dom.cpp
)
target_link_libraries(budyk_util PUBLIC budyk_yaml)
target_include_directories(budyk_util PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_library(budyk_scheduler STATIC
    scheduler/scheduler.cpp
)
target_link_libraries(budyk_scheduler PRIVATE budyk_core)

# Hot buffer
add_library(budyk_hot_buffer STATIC
    hot_buffer/hot_buffer.cpp
)
target_link_libraries(budyk_hot_buffer PRIVATE budyk_core)

# Storage engine
add_library(budyk_storage STATIC
    storage/ring_file.cpp
    storage/tier_manager.cpp
    storage/tier_aggregator.cpp
    storage/ring_check.cpp
    storage/codec.cpp
    storage/detail_codec.cpp
    storage/detail_aggregator.cpp
    storage/detail_store.cpp
)
target_link_libraries(budyk_storage PRIVATE budyk_core)

# Lua rule engine
add_library(budyk_rules STATIC
    rules/lua_engine.cpp
    rules/lua_bindings.cpp
    rules/lua_stdlib.cpp
    rules/lua_pattern.c
    rules/exec_action.cpp
    rules/alert.cpp
    rules/worker.cpp
    rules/freeze.cpp
    rules/yaml_compat.cpp
)
# Lua's own pattern matcher (from lstrlib.c), kept as Lua writes it: its
# int / size_t / ptrdiff_t mixing is Lua's, not ours to rewrite.
set_source_files_properties(rules/lua_pattern.c PROPERTIES
    COMPILE_OPTIONS "-Wno-conversion;-Wno-sign-conversion")
find_package(Threads REQUIRED)
target_link_libraries(budyk_rules PRIVATE budyk_core budyk_util ${LUA_LIBRARIES})
target_link_libraries(budyk_rules PUBLIC Threads::Threads)   # Worker threads
target_include_directories(budyk_rules PRIVATE ${LUA_INCLUDE_DIR})
# libyaml for the simple-YAML → Lua transpiler in rules/yaml_compat.cpp.
target_link_libraries(budyk_rules PRIVATE budyk_yaml)

# AI suggestions. Tier B, the LLM client, is in the binary only with
# ENABLE_LLM (spec §3.7.3 item 3): without it `suggest-rules --ai` says
# so, and nothing that talks to an LLM API is compiled.
set(_budyk_ai_sources ai/baseline.cpp ai/suggest.cpp)
if(ENABLE_LLM)
    list(APPEND _budyk_ai_sources ai/llm_client.cpp)
endif()
add_library(budyk_ai STATIC ${_budyk_ai_sources})
# budyk_rules for check_suggested_rules() (a scratch LuaEngine) and for
# exec_command(): llm_client runs curl(1) through it.
target_link_libraries(budyk_ai PRIVATE budyk_core budyk_util budyk_storage budyk_rules)
if(ENABLE_LLM)
    # PUBLIC: cli/commands.cpp (budyk_app) has the --ai path under it.
    target_compile_definitions(budyk_ai PUBLIC BUDYK_LLM_ENABLED)
endif()

# Web server
add_library(budyk_web STATIC
    web/server.cpp
    web/ws_hub.cpp
    web/auth.cpp
    web/json.cpp
    web/prometheus.cpp
    web/http_util.cpp
    web/session.cpp
    web/login_limiter.cpp
    web/sha1_base64.cpp
    web/spa.cpp
)
target_link_libraries(budyk_web PRIVATE budyk_core budyk_util)
# pthreads — HttpServer runs its accept loop on a thread of its own
# (pthread_create: std::thread's constructor throws when it fails).
find_package(Threads REQUIRED)
target_link_libraries(budyk_web PUBLIC Threads::Threads)
# Argon2id for password hashing (spec §3.2). Required at v1.0.
find_library(ARGON2_LIB argon2 REQUIRED)
find_path(ARGON2_INCLUDE_DIR argon2.h REQUIRED)
target_link_libraries(budyk_web PRIVATE ${ARGON2_LIB})
target_include_directories(budyk_web PRIVATE ${ARGON2_INCLUDE_DIR})
# The HTTP/1.1 and WebSocket server is hand-written (web/server.cpp,
# web/ws_hub.cpp); no third-party web library.

# TUI
add_library(budyk_tui STATIC
    tui/connector.cpp
    tui/tui.cpp
)
target_link_libraries(budyk_tui PRIVATE budyk_core budyk_util)
# ncurses from FreeBSD base, the wide library: with the narrow one a
# process name in UTF-8 came out as `~Aе~@ве~@`. FindCurses's own wide
# search wants the header under ncursesw/, which FreeBSD does not have, so
# the plain search finds the header (the same for both) and the library's
# directory, and libncursesw from there takes the narrow one's place,
# with its terminfo half for a static link: libtinfow on FreeBSD,
# libtinfo on Debian and Ubuntu.
find_package(Curses QUIET)
if(CURSES_FOUND)
    set(_budyk_curses_dirs "")
    foreach(_l IN ITEMS ${CURSES_NCURSES_LIBRARY} ${CURSES_CURSES_LIBRARY})
        get_filename_component(_d "${_l}" DIRECTORY)
        list(APPEND _budyk_curses_dirs "${_d}")
    endforeach()
    find_library(BUDYK_NCURSESW_LIBRARY NAMES ncursesw HINTS ${_budyk_curses_dirs})
    if(BUDYK_NCURSESW_LIBRARY)
        set(CURSES_LIBRARIES ${BUDYK_NCURSESW_LIBRARY})
        if(STATIC_LINK)
            find_library(BUDYK_TINFO_LIBRARY NAMES tinfow tinfo HINTS ${_budyk_curses_dirs})
            if(BUDYK_TINFO_LIBRARY)
                list(APPEND CURSES_LIBRARIES ${BUDYK_TINFO_LIBRARY})
            endif()
        endif()
    endif()
endif()
if(CURSES_FOUND)
    target_link_libraries(budyk_tui PRIVATE ${CURSES_LIBRARIES})
    target_include_directories(budyk_tui PRIVATE ${CURSES_INCLUDE_DIRS})
    target_compile_definitions(budyk_tui PRIVATE BUDYK_HAVE_CURSES)
endif()

# Security — file change watcher (PanicMode-inspired)
add_library(budyk_security STATIC
    security/file_watcher.cpp
)
target_link_libraries(budyk_security PRIVATE budyk_core)

# Config
add_library(budyk_config STATIC
    config/config.cpp
)
target_link_libraries(budyk_config PRIVATE budyk_core budyk_util budyk_yaml)

# Main binary
# The daemon (serve loop, HTTP routes, collector bridge) and the one-shot
# commands, as a library so the routes can be unit-tested without a
# socket (tests/unit/test_router.cpp). main.cpp only dispatches.
add_library(budyk_app STATIC
    daemon/collect.cpp
    daemon/router.cpp
    daemon/serve.cpp
    daemon/suggester.cpp
    daemon/gpu_reader.cpp
    daemon/program_reader.cpp
    daemon/zpool_reader.cpp
    cli/commands.cpp
    cli/fsck.cpp
)
target_link_libraries(budyk_app PUBLIC
    budyk_core
    budyk_util
    budyk_collector
    budyk_scheduler
    budyk_hot_buffer
    budyk_storage
    budyk_rules
    budyk_ai
    budyk_web
    budyk_tui
    budyk_config
    budyk_security
    ${BUDYK_PLATFORM_LIBS}
    ${LUA_LIBRARIES}
)

add_executable(budyk main.cpp)
# One source of truth for the version string (`budyk version`,
# /api/health): project(VERSION) in the top-level CMakeLists.txt.
target_compile_definitions(budyk PRIVATE BUDYK_VERSION="${PROJECT_VERSION}")
target_link_libraries(budyk PRIVATE budyk_app)
# STATIC_LINK's -static is applied to all executables in the top-level
# CMakeLists.txt, next to the static-archive lookup it depends on.
