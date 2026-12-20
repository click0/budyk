// SPDX-License-Identifier: BSD-3-Clause
// What a WebSocket client sends the hub: the bytes written into a socket
// the hub owns, then service() until the hub has read them all or
// dropped the client, as the daemon's tick does. The hub must answer
// pings and closes, skip data frames of any length, drop a client that
// breaks RFC 6455, and never crash or stall on the way.

#include "web/ws_hub.h"

#include <sys/socket.h>
#include <unistd.h>

#include <cassert>
#include <cstdint>

using namespace budyk;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    // A unix socket takes some 200 KiB before it would block: more than
    // that is the same frames again.
    if (size > 128 * 1024) return 0;
    int sp[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sp) != 0) return 0;
    WebSocketHub hub;
    hub.add(sp[0]);
    size_t off = 0;
    while (off < size) {
        const ssize_t w = ::send(sp[1], data + off, size - off, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w <= 0) break;
        off += static_cast<size_t>(w);
    }
    ::shutdown(sp[1], SHUT_WR);
    // kServiceReadBudget a call: enough calls for every byte, and one more
    // for the EOF.
    char sink[4096];
    for (size_t i = 0; i <= size / WebSocketHub::kServiceReadBudget + 2 && hub.size() > 0; ++i) {
        (void)hub.service();
        while (::recv(sp[1], sink, sizeof(sink), MSG_DONTWAIT) > 0) {}   // pongs, the close
    }
    // The peer hung up (SHUT_WR, then the EOF read): the hub has dropped it.
    assert(hub.size() == 0);
    ::close(sp[1]);
    return 0;
}
