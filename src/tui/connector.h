// SPDX-License-Identifier: BSD-3-Clause
#pragma once
/// @file
/// The TUI's connections in capability mode, where connect(2) is
/// refused: a helper process, forked before the TUI enters it, makes
/// each connection to the one address it was given and hands the socket
/// over (SCM_RIGHTS). The helper reads nothing the daemon sends; the
/// TUI, which does, can open no connection of its own choosing.
#include <netinet/in.h>
#include <sys/types.h>

namespace budyk {

/// The helper and the TUI's end of the socket it answers on.
class Connector {
public:
    Connector() = default;
    ~Connector();
    Connector(const Connector&)            = delete;
    Connector& operator=(const Connector&) = delete;

    /// Forks the helper that connects to `addr`. 0, or -errno.
    int start(const sockaddr_in& addr);

    /// A new non-blocking, close-on-exec socket whose connect() to the
    /// address the helper began: its descriptor, with the connect's errno
    /// in `*err` (0 connected, EINPROGRESS under way: wait for the socket
    /// to be writable and read SO_ERROR, as after a connect() of one's
    /// own). -errno with no socket: the connect failed at once (its errno
    /// in `*err` too), or the helper is gone (EPIPE) or not started (EBADF).
    int connect(int* err);

    /// The helper's pid, -1 when there is none.
    pid_t pid() const { return pid_; }

    /// Ends the helper (it exits when its socket closes) and waits for it;
    /// in capability mode, where wait4(2) is refused, it is left to init,
    /// which reaps it once this process has ended.
    void stop();

private:
    int   sock_ = -1;
    pid_t pid_  = -1;
};

} // namespace budyk
