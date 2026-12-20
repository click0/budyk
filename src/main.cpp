// SPDX-License-Identifier: BSD-3-Clause
// budyk — lightweight server monitoring with adaptive collection
//
// Usage:
//   budyk serve [--config config.yaml] [--host-root DIR] [--enable-exec] [--enable-freeze]
//   budyk tui [--host H] [--port P]
//   budyk hash-password
//   budyk suggest-rules [--config PATH] [--window 7d] [--output rules.lua] [--ai --api-key KEY]
//   budyk watch-files [--timeout MS] <path> [<path>...]
//   budyk fsck [--repair] [--config FILE] [DATA_DIR]
//   budyk version
//
// This file only dispatches. The daemon is src/daemon/ (serve loop,
// routes, collector bridge); the one-shot commands are src/cli/.

#include "cli/commands.h"
#include "daemon/serve.h"

#include <csignal>
#include <cstdio>
#include <cstring>

// Set by src/CMakeLists.txt from project(VERSION). The fallback keeps
// a build that bypasses CMake (and cppcheck, which sees no -D) going.
#ifndef BUDYK_VERSION
#define BUDYK_VERSION "0.0.0-unknown"
#endif

int main(int argc, char* argv[]) {
    // A write past the file size limit (`ulimit -f`, LimitFSIZE=) fails
    // with EFBIG and is reported as any failed write is: SIGXFSZ ended
    // budyk at once, with nothing in the log (a ring's ftruncate on start).
    std::signal(SIGXFSZ, SIG_IGN);

    static const char kUsage[] =
        "budyk — lightweight server monitoring with adaptive collection\n"
        "\n"
        "Usage:\n"
        "  budyk serve           Start monitoring daemon + web server\n"
        "  budyk tui             Start terminal UI\n"
        "  budyk hash-password   Generate Argon2id password hash\n"
        "  budyk suggest-rules   Generate rule suggestions from history\n"
        "  budyk watch-files     Print file change events (diagnostic)\n"
        "  budyk fsck            Check (--repair: fix) the ring files\n"
        "  budyk version         Show version\n"
        "  budyk help            Show this\n"
        "\n"
        "See budyk(8) for each command's options.\n";
    if (argc < 2) {
        std::fputs(kUsage, stderr);
        return 1;
    }

    const char* cmd = argv[1];

    // The usual spellings too: they were "unknown command", exit 1.
    if (std::strcmp(cmd, "help") == 0 || std::strcmp(cmd, "--help") == 0 ||
        std::strcmp(cmd, "-h") == 0) {
        std::fputs(kUsage, stdout);
        return 0;
    }
    if (std::strcmp(cmd, "version") == 0 || std::strcmp(cmd, "--version") == 0 ||
        std::strcmp(cmd, "-V") == 0) {
        std::printf("budyk " BUDYK_VERSION "\n");
        return 0;
    }
    if (std::strcmp(cmd, "serve") == 0)         return budyk::cmd_serve(argc, argv, BUDYK_VERSION);
    if (std::strcmp(cmd, "tui") == 0)           return budyk::cmd_tui(argc, argv);
    if (std::strcmp(cmd, "hash-password") == 0) return budyk::cmd_hash_password(argc, argv);
    if (std::strcmp(cmd, "suggest-rules") == 0) return budyk::cmd_suggest_rules(argc, argv);
    if (std::strcmp(cmd, "watch-files") == 0)   return budyk::cmd_watch_files(argc, argv);
    if (std::strcmp(cmd, "fsck") == 0)          return budyk::cmd_fsck(argc, argv);

    std::fprintf(stderr, "budyk: unknown command '%s'\n", cmd);
    return 1;
}
