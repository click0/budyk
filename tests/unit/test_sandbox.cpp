// SPDX-License-Identifier: BSD-3-Clause
// util/sandbox: capability mode for the one-shot commands. On FreeBSD each
// case runs in a child (capability mode is for good): what a limited
// descriptor still does, what it no longer does, and what no path,
// connection or program reaches. On Linux every call is 0 and changes
// nothing.
#include "util/sandbox.h"

#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace budyk;

namespace {

std::string g_dir;

void write_file(const std::string& path, const char* text) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    assert(fd >= 0);
    const size_t n = std::strlen(text);
    assert(::write(fd, text, n) == static_cast<ssize_t>(n));
    ::close(fd);
}

#ifdef BUDYK_FREEBSD

// Runs `body` in a child and asserts that it exited 0 (an assert in it
// is an abort, a signal).
template <typename F>
void in_child(const char* what, F body) {
    std::fflush(nullptr);
    const pid_t pid = ::fork();
    assert(pid >= 0);
    if (pid == 0) {
        body();
        ::_exit(0);
    }
    int st = 0;
    assert(::waitpid(pid, &st, 0) == pid);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        std::fprintf(stderr, "test_sandbox: %s: the child ended with status %d\n", what, st);
        std::abort();
    }
}

int open_dir() {
    const int dfd = ::open(g_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    assert(dfd >= 0);
    return dfd;
}

void enter() {
    bool entered = false;
    assert(sandbox_enter(&entered) == 0);
    assert(entered);
    assert(sandbox_active());
}

// What capability mode itself refuses: any path, a connection, a program.
void no_global_namespace() {
    errno = 0;
    assert(::open("/etc/passwd", O_RDONLY | O_CLOEXEC) < 0 && errno == ECAPMODE);
    errno = 0;
    assert(::open((g_dir + "/a").c_str(), O_RDONLY | O_CLOEXEC) < 0 && errno == ECAPMODE);
    const int s = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    assert(s >= 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port   = htons(9);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    errno = 0;
    assert(::connect(s, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0 && errno == ECAPMODE);
    ::close(s);
    errno = 0;
    char* const argv[] = {const_cast<char*>("/bin/echo"), nullptr};
    assert(::execv("/bin/echo", argv) != 0 && errno == ECAPMODE);
    // strerror() still words a code (its catalogue was read before).
    assert(std::strcmp(std::strerror(ENOENT), "No such file or directory") == 0);
}

#endif

} // namespace

int main() {
    char tmpl[] = "/tmp/budyk_sandbox_XXXXXX";
    assert(::mkdtemp(tmpl) != nullptr);
    g_dir = tmpl;
    write_file(g_dir + "/a", "abc");

#ifndef BUDYK_FREEBSD
    // 1. Linux: nothing to enter, nothing changed.
    assert(!sandbox_supported());
    bool entered = true;
    assert(sandbox_enter(&entered) == 0 && !entered);
    assert(!sandbox_active());
    const int dfd = ::open(g_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    assert(dfd >= 0);
    assert(sandbox_limit_dir(dfd, false) == 0);
    assert(sandbox_limit_dir_create(dfd) == 0);
    assert(sandbox_limit_stdio() == 0 && sandbox_limit_stdio(true) == 0);
    const int fd = ::openat(dfd, "a", O_RDWR | O_CLOEXEC);   // still writable
    assert(fd >= 0);
    assert(sandbox_limit_write(fd) == 0);
    char b[4] = {};
    assert(::pread(fd, b, 3, 0) == 3 && std::strcmp(b, "abc") == 0);
    ::close(fd);
    ::close(dfd);
    const int any = ::open("/etc/passwd", O_RDONLY | O_CLOEXEC);
    assert(any >= 0);
    ::close(any);
#else
    assert(sandbox_supported());
    assert(!sandbox_active());

    // 1. A directory limited to reading: its files are read, mapped and
    //    stat'ed through it; not written, made, or left by "..".
    in_child("read-only directory", [] {
        const int dfd = open_dir();
        assert(sandbox_limit_dir(dfd, false) == 0);
        assert(sandbox_limit_stdio() == 0);
        enter();
        no_global_namespace();
        const int fd = ::openat(dfd, "a", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        assert(fd >= 0);
        char b[4] = {};
        assert(::pread(fd, b, 3, 0) == 3 && std::strcmp(b, "abc") == 0);
        struct stat st{};
        assert(::fstat(fd, &st) == 0 && st.st_size == 3);
        assert(::fstatat(dfd, "a", &st, AT_SYMLINK_NOFOLLOW) == 0);
        void* m = ::mmap(nullptr, 3, PROT_READ, MAP_SHARED, fd, 0);
        assert(m != MAP_FAILED);
        ::munmap(m, 3);
        // The file has the directory's rights, no more.
        errno = 0;
        assert(::fchmod(fd, 0600) != 0 && errno == ENOTCAPABLE);
        ::close(fd);
        errno = 0;
        assert(::openat(dfd, "a", O_RDWR | O_CLOEXEC) < 0 && errno == ENOTCAPABLE);
        errno = 0;
        assert(::openat(dfd, "new", O_RDONLY | O_CREAT | O_CLOEXEC, 0600) < 0 && errno == ENOTCAPABLE);
        errno = 0;
        assert(::openat(dfd, "../a", O_RDONLY | O_CLOEXEC) < 0 && errno == ENOTCAPABLE);
        errno = 0;
        assert(::unlinkat(dfd, "a", 0) != 0 && errno == ENOTCAPABLE);
    });

    // 2. With `write`: its files are written in place (what fsck --repair
    //    does), still none made or removed.
    in_child("writable directory", [] {
        const int dfd = open_dir();
        assert(sandbox_limit_dir(dfd, true) == 0);
        enter();
        const int fd = ::openat(dfd, "a", O_RDWR | O_CLOEXEC | O_NOFOLLOW);
        assert(fd >= 0);
        assert(::pwrite(fd, "A", 1, 0) == 1);
        ::close(fd);
        errno = 0;
        assert(::openat(dfd, "new", O_RDWR | O_CREAT | O_CLOEXEC, 0600) < 0 && errno == ENOTCAPABLE);
        errno = 0;
        assert(::unlinkat(dfd, "a", 0) != 0 && errno == ENOTCAPABLE);
        errno = 0;
        assert(::renameat(dfd, "a", dfd, "b") != 0 && errno == ENOTCAPABLE);
    });
    write_file(g_dir + "/a", "abc");

    // 3. A directory to make the output in (suggest-rules --output): a file
    //    is made and written; what is there is not read.
    in_child("output directory", [] {
        const int dfd = open_dir();
        assert(sandbox_limit_dir_create(dfd) == 0);
        enter();
        const int fd = ::openat(dfd, "out", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        assert(fd >= 0);
        assert(::write(fd, "rules", 5) == 5);
        ::close(fd);
        errno = 0;
        assert(::openat(dfd, "a", O_RDONLY | O_CLOEXEC) < 0 && errno == ENOTCAPABLE);
    });
    {
        struct stat st{};
        assert(::stat((g_dir + "/out").c_str(), &st) == 0 && st.st_size == 5);
    }

    // 4. A file limited to writing: written and truncated, not read.
    in_child("write-only file", [] {
        const int fd = ::open((g_dir + "/out").c_str(), O_RDWR | O_CLOEXEC);
        assert(fd >= 0);
        assert(sandbox_limit_write(fd) == 0);
        enter();
        assert(::ftruncate(fd, 0) == 0);
        assert(::write(fd, "r", 1) == 1);
        char b[2];
        errno = 0;
        assert(::pread(fd, b, 1, 0) < 0 && errno == ENOTCAPABLE);
    });

    // 5. Standard streams: written, their mode read; TIOCSTI (a character
    //    into the terminal's input) refused whatever they are.
    in_child("stdio", [] {
        assert(sandbox_limit_stdio(true) == 0);
        enter();
        assert(::write(STDERR_FILENO, "", 0) == 0);
        char c = 'x';
        errno = 0;
        assert(::ioctl(STDERR_FILENO, TIOCSTI, &c) != 0 && errno == ENOTCAPABLE);
    });
#endif

    ::unlink((g_dir + "/a").c_str());
    ::unlink((g_dir + "/out").c_str());
    ::rmdir(g_dir.c_str());
    std::printf("test_sandbox: PASS\n");
    return 0;
}
