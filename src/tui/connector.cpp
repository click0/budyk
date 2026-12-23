// SPDX-License-Identifier: BSD-3-Clause
#include "tui/connector.h"

#include "util/sandbox.h"

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstring>

#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

namespace budyk {

namespace {

// The helper's answer: the connect's errno, and the socket when there is
// one (connected or under way).
void answer(int sock, int32_t err, int fd) {
    struct iovec iov{};
    iov.iov_base = &err;
    iov.iov_len  = sizeof(err);
    struct msghdr msg{};
    msg.msg_iov    = &iov;
    msg.msg_iovlen = 1;
    alignas(struct cmsghdr) unsigned char cbuf[CMSG_SPACE(sizeof(int))] = {};
    if (fd >= 0) {
        msg.msg_control    = cbuf;
        msg.msg_controllen = sizeof(cbuf);
        struct cmsghdr* c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type  = SCM_RIGHTS;
        c->cmsg_len   = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(c), &fd, sizeof(fd));
    }
    while (::sendmsg(sock, &msg, MSG_NOSIGNAL) < 0 && errno == EINTR) {}
}

// The helper: a connection for each byte read, until the TUI's end of
// the socket closes. Ctrl-C is the TUI's to handle (the helper is in its
// process group, and a helper gone made every request fail).
[[noreturn]] void serve(int sock, const sockaddr_in& addr) {
    ::signal(SIGINT, SIG_IGN);
    ::signal(SIGPIPE, SIG_IGN);
    // The terminal is the TUI's: the helper holds none of it, nor keeps
    // it open once the TUI is gone.
    ::close(STDIN_FILENO);
    ::close(STDOUT_FILENO);
    ::close(STDERR_FILENO);
    for (;;) {
        char c = 0;
        const ssize_t n = ::read(sock, &c, 1);
        if (n == 0) ::_exit(0);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::_exit(1);
        }
        const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        const bool failed =
            fd < 0 || ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0;
        const int32_t err = failed ? errno : 0;
        answer(sock, err, fd >= 0 && (err == 0 || err == EINPROGRESS) ? fd : -1);
        if (fd >= 0) ::close(fd);
    }
}

} // namespace

Connector::~Connector() { stop(); }

int Connector::start(const sockaddr_in& addr) {
    if (pid_ >= 0) return -EBUSY;
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) return -errno;
    const pid_t pid = ::fork();
    if (pid < 0) {
        const int e = errno;
        ::close(sv[0]);
        ::close(sv[1]);
        return -e;
    }
    if (pid == 0) {
        ::close(sv[0]);
        serve(sv[1], addr);
    }
    ::close(sv[1]);
    sock_ = sv[0];
    pid_  = pid;
    return 0;
}

int Connector::connect(int* err) {
    *err = EBADF;
    if (sock_ < 0) return -EBADF;
    const char c = 'c';
    ssize_t n = 0;
    do {
        n = ::send(sock_, &c, 1, MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    if (n != 1) {
        *err = n < 0 ? errno : EPIPE;
        return -*err;
    }
    int32_t e = 0;
    struct iovec iov{};
    iov.iov_base = &e;
    iov.iov_len  = sizeof(e);
    alignas(struct cmsghdr) unsigned char cbuf[CMSG_SPACE(sizeof(int))] = {};
    struct msghdr msg{};
    msg.msg_iov        = &iov;
    msg.msg_iovlen     = 1;
    msg.msg_control    = cbuf;
    msg.msg_controllen = sizeof(cbuf);
    do {
        n = ::recvmsg(sock_, &msg, MSG_CMSG_CLOEXEC);
    } while (n < 0 && errno == EINTR);
    if (n != static_cast<ssize_t>(sizeof(e))) {
        *err = n < 0 ? errno : EPIPE;   // 0: the helper is gone
        return -*err;
    }
    int fd = -1;
    for (struct cmsghdr* h = CMSG_FIRSTHDR(&msg); h != nullptr; h = CMSG_NXTHDR(&msg, h)) {
        if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) {
            std::memcpy(&fd, CMSG_DATA(h), sizeof(fd));
        }
    }
    *err = e;
    if (fd >= 0) return fd;
    if (*err == 0) *err = EPROTO;   // no socket and no reason: not the helper's answer
    return -*err;
}

void Connector::stop() {
    if (sock_ >= 0) {
        ::close(sock_);
        sock_ = -1;
    }
    // wait4(2) is refused in capability mode (FreeBSD): the helper, its
    // socket closed, ends on its own, and init reaps it after the TUI.
    if (pid_ > 0 && !sandbox_active()) {
        while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {}
    }
    pid_ = -1;
}

} // namespace budyk
