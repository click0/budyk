// SPDX-License-Identifier: BSD-3-Clause
//
// self_exe_path(): the running program's own path, the one argv[0]
// names (the dashboard's suggestions run budyk by it).
#include "util/self_exe.h"

#include <cassert>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace budyk;

int main(int, char* argv[]) {
    int err = -1;
    const std::string self = self_exe_path(&err);
    assert(err == 0);
    assert(!self.empty() && self[0] == '/');
    char real[PATH_MAX];
    assert(::realpath(argv[0], real) != nullptr);
    assert(self == real);
    assert(self_exe_path() == self);   // err is optional
    std::printf("test_self_exe: PASS\n");
    return 0;
}
