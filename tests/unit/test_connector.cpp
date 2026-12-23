// SPDX-License-Identifier: BSD-3-Clause
// tui/connector: the helper that makes the TUI's connections in
// capability mode. A connection it makes is the caller's to use; a port
// nobody listens on is refused; a helper gone or stopped is an error, not
// a hang; and on FreeBSD the connections still come in capability mode,
// where the caller's own connect() is refused.
#include "tui/connector.h"
#include "util/sandbox.h"

#include <cassert>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef BUDYK_FREEBSD
#include <sys/procctl.h>
#endif

using namespace budyk;

namespace {

// A listener on 127.0.0.1 at a port of the kernel's choosing.
int listener(sockaddr_in* addr) {
    const int s = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    assert(s >= 0);
    sockaddr_in sa{};
    sa.sin_family      = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(::bind(s, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) == 0);
    assert(::listen(s, 4) == 0);
    socklen_t len = sizeof(sa);
    assert(::getsockname(s, reinterpret_cast<sockaddr*>(&sa), &len) == 0);
    *addr = sa;
    return s;
}

// Waits out a connect under way: 0, or the connection's error.
int finish(int fd, int err) {
    if (err != EINPROGRESS) return err;
    struct pollfd p{fd, POLLOUT, 0};
    assert(::poll(&p, 1, 5000) == 1);
    int e = 0;
    socklen_t len = sizeof(e);
    assert(::getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &len) == 0);
    return e;
}

// A connection through `c` to the listener `l`, one byte each way.
#ifdef BUDYK_FREEBSD
// The SIGTRAPs of PROC_TRAPCAP_CTL: one for each call capability mode
// refused.
volatile sig_atomic_t g_traps = 0;
void count_trap(int) { g_traps = g_traps + 1; }
#endif

void round_trip(Connector* c, int l) {
    int err = -1;
    const int fd = c->connect(&err);
    assert(fd >= 0);
    assert(finish(fd, err) == 0);
    assert((::fcntl(fd, F_GETFL) & O_NONBLOCK) != 0);
    assert((::fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0);
    const int a = ::accept(l, nullptr, nullptr);
    assert(a >= 0);
    assert(::send(fd, "q", 1, 0) == 1);
    char b = 0;
    assert(::recv(a, &b, 1, 0) == 1 && b == 'q');
    assert(::send(a, "r", 1, 0) == 1);
    struct pollfd p{fd, POLLIN, 0};
    assert(::poll(&p, 1, 5000) == 1);
    assert(::recv(fd, &b, 1, 0) == 1 && b == 'r');
    ::close(a);
    ::close(fd);
}

} // namespace

int main() {
    ::signal(SIGPIPE, SIG_IGN);

    // 1. Connections through the helper, one after another.
    sockaddr_in addr{};
    const int l = listener(&addr);
    {
        Connector c;
        assert(c.pid() == -1);
        int err = 0;
        assert(c.connect(&err) == -EBADF && err == EBADF);   // not started
        assert(c.start(addr) == 0);
        assert(c.pid() > 0);
        assert(c.start(addr) == -EBUSY);
        for (int i = 0; i < 5; ++i) round_trip(&c, l);
        // 2. stop(): the helper is reaped, and a connect after it is an
        //    error, not a hang.
        const pid_t pid = c.pid();
        c.stop();
        assert(c.pid() == -1);
        assert(::waitpid(pid, nullptr, WNOHANG) < 0 && errno == ECHILD);
        assert(c.connect(&err) == -EBADF);
    }

    // 3. A port nobody listens on: refused, at once or once under way.
    {
        sockaddr_in closed{};
        const int s = listener(&closed);
        ::close(s);
        Connector c;
        assert(c.start(closed) == 0);
        int err = 0;
        const int fd = c.connect(&err);
        if (fd >= 0) {
            assert(finish(fd, err) == ECONNREFUSED);
            ::close(fd);
        } else {
            assert(fd == -ECONNREFUSED && err == ECONNREFUSED);
        }
    }

    // 4. A helper that is gone (killed): EPIPE or a reset, not a hang.
    {
        Connector c;
        assert(c.start(addr) == 0);
        const pid_t pid = c.pid();
        assert(::kill(pid, SIGKILL) == 0);
        int st = 0;
        assert(::waitpid(pid, &st, 0) == pid);
        int err = 0;
        const int fd = c.connect(&err);
        assert(fd < 0 && (err == EPIPE || err == ECONNRESET));
        c.stop();   // reaped already: no wait for ever
    }

#ifdef BUDYK_FREEBSD
    // 5. In capability mode: the caller's own connect() is refused, the
    //    helper's connection still comes, and stop() makes no call the
    //    mode refuses (wait4 was one). PROC_TRAPCAP_CTL, set before
    //    cap_enter (procctl is refused after it), makes each refusal a
    //    SIGTRAP, counted: the connect() alone. The helper, its socket
    //    closed, ends and init reaps it.
    std::fflush(nullptr);
    int hp[2];
    assert(::pipe2(hp, O_CLOEXEC) == 0);
    const pid_t child = ::fork();
    assert(child >= 0);
    if (child == 0) {
        ::close(hp[0]);
        struct sigaction sa{};
        sa.sa_handler = count_trap;
        ::sigemptyset(&sa.sa_mask);
        assert(::sigaction(SIGTRAP, &sa, nullptr) == 0);
        int trap = PROC_TRAPCAP_CTL_ENABLE;
        assert(::procctl(P_PID, ::getpid(), PROC_TRAPCAP_CTL, &trap) == 0);
        Connector c;
        assert(c.start(addr) == 0);
        const pid_t helper = c.pid();
        assert(::write(hp[1], &helper, sizeof(helper)) == static_cast<ssize_t>(sizeof(helper)));
        bool entered = false;
        assert(sandbox_enter(&entered) == 0 && entered);
        assert(g_traps == 0);
        const int s = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        assert(s >= 0);
        errno = 0;
        assert(::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 &&
               errno == ECAPMODE);
        assert(g_traps == 1);
        ::close(s);
        round_trip(&c, l);
        c.stop();
        assert(c.pid() == -1);
        assert(g_traps == 1);
        ::_exit(0);
    }
    ::close(hp[1]);
    pid_t helper = -1;
    assert(::read(hp[0], &helper, sizeof(helper)) == static_cast<ssize_t>(sizeof(helper)));
    ::close(hp[0]);
    int st = 0;
    assert(::waitpid(child, &st, 0) == child);
    assert(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    bool gone = false;
    for (int i = 0; i < 500 && !gone; ++i) {
        gone = ::kill(helper, 0) != 0 && errno == ESRCH;
        if (!gone) ::usleep(10 * 1000);
    }
    assert(gone);
#endif

    ::close(l);
    std::printf("test_connector: PASS\n");
    return 0;
}
