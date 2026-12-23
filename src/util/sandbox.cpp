// SPDX-License-Identifier: BSD-3-Clause
#include "util/sandbox.h"

#include <cerrno>
#include <ctime>

#ifdef BUDYK_FREEBSD
#include <nl_types.h>
#include <sys/capsicum.h>
#include <sys/filio.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace budyk {

#ifdef BUDYK_FREEBSD

namespace {

// -errno of a cap_*_limit() that failed; a kernel without capsicum
// (ENOSYS) is no failure, as capsicum_helpers(3) has it.
int limit_failed() {
    return errno == ENOSYS ? 0 : -errno;
}

// A standard stream's rights, as capsicum_helpers(3)'s caph_limit_stream()
// gives them (its header is not included: it brings libcasper's, which a
// static build has no library for).
int limit_stream(int fd, bool write, bool terminal) {
    cap_rights_t rights;
    cap_rights_init(&rights, CAP_EVENT, CAP_FCNTL, CAP_FSTAT, CAP_IOCTL, CAP_SEEK);
    cap_rights_set(&rights, write ? CAP_WRITE : CAP_READ);
    if (cap_rights_limit(fd, &rights) != 0) {
        if (errno == EBADF) return 0;   // closed: left so
        return limit_failed();
    }
    // A full-screen program's too: tcsetattr(3) (TIOCSETA, -W, -F),
    // tcflush(3), tcdrain(3), and what is waiting to be read.
    static const cap_ioctl_t kRead[] = {TIOCGETA, TIOCGWINSZ, FIODTYPE};
    static const cap_ioctl_t kTerminal[] = {TIOCGETA, TIOCGWINSZ, FIODTYPE, TIOCSETA, TIOCSETAW,
                                            TIOCSETAF, TIOCFLUSH, TIOCDRAIN, FIONREAD};
    const int rc = terminal ? cap_ioctls_limit(fd, kTerminal, sizeof(kTerminal) / sizeof(kTerminal[0]))
                            : cap_ioctls_limit(fd, kRead, sizeof(kRead) / sizeof(kRead[0]));
    if (rc != 0) return limit_failed();
    if (cap_fcntls_limit(fd, CAP_FCNTL_GETFL) != 0) return limit_failed();
    return 0;
}

} // namespace

bool sandbox_supported() { return true; }

int sandbox_enter(bool* entered) {
    if (entered != nullptr) *entered = false;
    // What libc opens on first use, read while paths are reachable: the
    // time zone, GMT's among it (capsicum_helpers(3)'s
    // caph_cache_tzdata()), and the message catalogue strerror() reads.
    ::tzset();
    const time_t epoch = 0;
    struct tm tmv{};
    (void)::gmtime_r(&epoch, &tmv);
    (void)::catopen("libc", NL_CAT_LOCALE);
    if (::cap_enter() != 0) return errno == ENOSYS ? 0 : -errno;
    if (entered != nullptr) *entered = true;
    return 0;
}

bool sandbox_active() {
    unsigned mode = 0;
    return ::cap_getmode(&mode) == 0 && mode != 0;
}

int sandbox_limit_stdio(bool terminal) {
    if (const int rc = limit_stream(STDIN_FILENO, false, terminal); rc != 0) return rc;
    if (const int rc = limit_stream(STDOUT_FILENO, true, terminal); rc != 0) return rc;
    return limit_stream(STDERR_FILENO, true, terminal);
}

int sandbox_limit_dir(int dirfd, bool write) {
    cap_rights_t rights;
    // CAP_PREAD is CAP_READ and CAP_SEEK; CAP_MMAP_R a read-only mapping.
    cap_rights_init(&rights, CAP_LOOKUP, CAP_READ, CAP_SEEK, CAP_FSTAT, CAP_FSTATAT,
                    CAP_FCNTL, CAP_MMAP_R);
    if (write) cap_rights_set(&rights, CAP_WRITE, CAP_MMAP_RW, CAP_FSYNC);
    return cap_rights_limit(dirfd, &rights) != 0 ? limit_failed() : 0;
}

int sandbox_limit_write(int fd) {
    cap_rights_t rights;
    cap_rights_init(&rights, CAP_WRITE, CAP_SEEK, CAP_FSTAT, CAP_FTRUNCATE);
    return cap_rights_limit(fd, &rights) != 0 ? limit_failed() : 0;
}

int sandbox_limit_dir_create(int dirfd) {
    cap_rights_t rights;
    cap_rights_init(&rights, CAP_LOOKUP, CAP_CREATE, CAP_WRITE, CAP_SEEK, CAP_FSTAT,
                    CAP_FTRUNCATE);
    return cap_rights_limit(dirfd, &rights) != 0 ? limit_failed() : 0;
}

#else // no capability mode: nothing to do

bool sandbox_supported() { return false; }

int sandbox_enter(bool* entered) {
    if (entered != nullptr) *entered = false;
    return 0;
}

bool sandbox_active() { return false; }
int  sandbox_limit_stdio(bool) { return 0; }
int  sandbox_limit_dir(int, bool) { return 0; }
int  sandbox_limit_write(int) { return 0; }
int  sandbox_limit_dir_create(int) { return 0; }

#endif

} // namespace budyk
