// SPDX-License-Identifier: BSD-3-Clause
#include "util/self_exe.h"

#include <cerrno>
#include <climits>
#include <cstring>

#ifdef BUDYK_FREEBSD
#include <sys/types.h>
#include <sys/sysctl.h>
#else
#include <unistd.h>
#endif

namespace budyk {

std::string self_exe_path(int* err) {
    if (err != nullptr) *err = 0;
    char buf[PATH_MAX + 1] = {};
#ifdef BUDYK_FREEBSD
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1};
    size_t len = sizeof(buf);
    if (::sysctl(mib, 4, buf, &len, nullptr, 0) != 0 || len == 0) {
        if (err != nullptr) *err = errno != 0 ? errno : ENOENT;
        return {};
    }
    std::string path(buf, ::strnlen(buf, len));
#else
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) {
        if (err != nullptr) *err = n < 0 ? errno : ENOENT;
        return {};
    }
    std::string path(buf, static_cast<size_t>(n));
    static const char kDeleted[] = " (deleted)";
    constexpr size_t kDeletedLen = sizeof(kDeleted) - 1;
    if (path.size() > kDeletedLen &&
        path.compare(path.size() - kDeletedLen, kDeletedLen, kDeleted) == 0) {
        path.resize(path.size() - kDeletedLen);
    }
#endif
    if (path.empty() || path[0] != '/') {
        if (err != nullptr) *err = ENOENT;
        return {};
    }
    return path;
}

} // namespace budyk
