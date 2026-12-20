// SPDX-License-Identifier: BSD-3-Clause
// A fuzz target's scratch directory: made once a process, under
// $TMPDIR (or /tmp), and removed with all it holds when the process
// exits, so ctest, run over and over, leaves nothing behind. A crash
// leaves it: what was in it may be the crash's.
#pragma once

#include <ftw.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace budyk_fuzz {

inline std::string& tmpdir_path() {
    static std::string p;
    return p;
}

inline int tmpdir_remove_one(const char* path, const struct stat*, int, struct FTW*) {
    (void)::remove(path);   // one that stays leaves the rest to go
    return 0;
}

inline void tmpdir_remove() {
    if (!tmpdir_path().empty()) {
        (void)::nftw(tmpdir_path().c_str(), tmpdir_remove_one, 16, FTW_DEPTH | FTW_PHYS);
    }
}

/// The directory, made on the first call; `tag` names it.
inline const std::string& tmpdir(const char* tag) {
    if (tmpdir_path().empty()) {
        const char* base = std::getenv("TMPDIR");
        std::string tmpl = std::string(base != nullptr && *base != '\0' ? base : "/tmp") +
                           "/budyk_fuzz_" + tag + "XXXXXX";
        const char* d = ::mkdtemp(&tmpl[0]);
        assert(d != nullptr);
        tmpdir_path() = d;
        std::atexit(tmpdir_remove);
    }
    return tmpdir_path();
}

} // namespace budyk_fuzz
