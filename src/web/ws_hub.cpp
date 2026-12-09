// SPDX-License-Identifier: BSD-3-Clause
#include "web/ws_hub.h"

#include "web/http_util.h"
#include "web/sha1_base64.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>

namespace budyk {

namespace {

constexpr const char kWsMagic[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

// send(2) what a non-blocking socket takes now: the bytes written (0
// when it would block), -1 when the peer is gone or the socket failed.
// The caller keeps the rest for later (queue_out): a partial write used
// to drop the client, and a frame larger than a fresh socket's buffer
// (the first tick's detail block on a host with hundreds of interfaces)
// dropped the dashboard on every reconnect.
ssize_t send_some(int fd, const void* data, size_t len) {
    for (;;) {
        const ssize_t n = ::send(fd, data, len, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n >= 0) return n;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        return -1;
    }
}

// A control frame from the server: FIN=1, opcode, no mask, payload of
// at most 125 bytes (RFC 6455 §5.5).
std::string ws_control_frame(uint8_t opcode, const std::string& payload) {
    // A longer payload is cut to 125: `size & 0x7F` wrote a length that
    // did not match what followed (no caller passes one today).
    const size_t len = payload.size() < 125 ? payload.size() : 125;
    std::string f;
    f.push_back(static_cast<char>(0x80 | (opcode & 0x0F)));
    f.push_back(static_cast<char>(len));
    f.append(payload, 0, len);
    return f;
}

constexpr uint8_t kOpClose = 0x8;
constexpr uint8_t kOpPing  = 0x9;
// Unparsed input a client may accumulate before it is dropped: a frame
// header is at most 14 bytes and a control payload at most 125, so a
// well-behaved client never comes near this.
constexpr size_t  kMaxInbuf = 1024;

} // namespace

std::string ws_accept_key(const std::string& key) {
    std::string concat = key;
    concat.append(kWsMagic);
    const std::string digest = sha1(concat.data(), concat.size());
    return base64_encode(digest.data(), digest.size());
}

std::string ws_text_frame(const std::string& payload) {
    std::string f;
    f.reserve(payload.size() + 10);

    f.push_back(static_cast<char>(0x81));   // FIN=1, opcode=1 (text)

    const size_t n = payload.size();
    if (n < 126) {
        f.push_back(static_cast<char>(n));
    } else if (n <= 0xFFFF) {
        f.push_back(static_cast<char>(126));
        f.push_back(static_cast<char>((n >> 8) & 0xFF));
        f.push_back(static_cast<char>( n       & 0xFF));
    } else {
        f.push_back(static_cast<char>(127));
        const uint64_t n64 = static_cast<uint64_t>(n);
        for (int i = 7; i >= 0; --i) {
            f.push_back(static_cast<char>((n64 >> (i * 8)) & 0xFF));
        }
    }
    f.append(payload);
    return f;
}

std::string ws_handshake_response(const std::string& sec_websocket_key) {
    std::string accept = ws_accept_key(sec_websocket_key);
    std::string out;
    out.reserve(160);
    out.append("HTTP/1.1 101 Switching Protocols\r\n");
    out.append("Upgrade: websocket\r\n");
    out.append("Connection: Upgrade\r\n");
    out.append("Sec-WebSocket-Accept: ");
    out.append(accept);
    out.append("\r\n\r\n");
    return out;
}

bool is_websocket_upgrade(const HttpRequest& req) {
    if (req.method != "GET")                            return false;
    if (!ascii_ieq(req.header("Upgrade"), "websocket"))       return false;
    if (!ascii_icontains(req.header("Connection"), "upgrade")) return false;
    if (req.header("Sec-WebSocket-Version") != "13")    return false;
    if (req.header("Sec-WebSocket-Key").empty())        return false;
    return true;
}

WebSocketHub::WebSocketHub() = default;
WebSocketHub::~WebSocketHub() { close_all(); }

void WebSocketHub::log_drop(const Client& c) {
    if (c.why == nullptr) return;                    // its own close, an ended session
    // A peer that went away is its own close too: a page closed while
    // frames were still coming resets the connection (ECONNRESET, or
    // EPIPE at the next send), each time a tab is closed on a busy host.
    if (c.err == ECONNRESET || c.err == EPIPE) return;
    if (c.err != 0) {
        std::fprintf(stderr, "budyk serve: dropped a WebSocket client: %s: %s (%zu bytes unsent)\n",
                     c.why, std::strerror(c.err), c.outbuf.size());
    } else {
        std::fprintf(stderr, "budyk serve: dropped a WebSocket client: %s (%zu bytes unsent)\n",
                     c.why, c.outbuf.size());
    }
}

void WebSocketHub::add(int fd, std::string session) {
    // Non-blocking from here on: broadcast() and service() must never
    // wait on a client. (The handshake was sent before add().)
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    std::lock_guard<std::mutex> g(mtx_);
    clients_.push_back(Client{fd, std::string(), 0, std::move(session), std::string()});
}

void WebSocketHub::add(int fd, std::string session,
                       const std::function<std::string()>& first_frame) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    std::lock_guard<std::mutex> g(mtx_);
    // The frame is made under the lock: a broadcast of the tick between
    // its snapshot and this registration waits here, and then finds the
    // client, so no tick is missed (it used to go to neither the
    // snapshot nor the client).
    clients_.push_back(Client{fd, std::string(), 0, std::move(session), first_frame()});
    Client* c = &clients_.back();
    if (!flush_out(c)) {                   // the socket failed already
        ::close(fd);
        clients_.pop_back();
    }
}

void WebSocketHub::size_send_buffer(int fd) {
    int       have = 0;
    socklen_t len  = sizeof(have);
    if (::getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &have, &len) == 0 && have >= kSendBuffer) return;
    // Best effort: past the system's cap FreeBSD refuses it (ENOBUFS,
    // kern.ipc.maxsockbuf) and Linux cuts it to the cap
    // (net.core.wmem_max); either way the client is served as before.
    const int want = kSendBuffer;
    (void)::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &want, sizeof(want));
}

size_t WebSocketHub::flush_owed(int fd, int timeout_ms, size_t min_rate) {
    using Clock = std::chrono::steady_clock;
    auto find = [this, fd]() -> std::vector<Client>::iterator {
        return std::find_if(clients_.begin(), clients_.end(),
                            [fd](const Client& c) { return c.fd == fd; });
    };
    size_t owed = 0;
    {
        std::lock_guard<std::mutex> g(mtx_);
        const auto it = find();
        if (it == clients_.end()) return 0;
        owed = it->outbuf.size();
    }
    if (owed == 0) return 0;
    // The bound a response has (send_bounded): the timeout, plus the
    // bytes at the minimum rate a reader must keep.
    const auto extra = min_rate > 0 ? std::chrono::milliseconds(owed * 1000 / min_rate)
                                    : std::chrono::milliseconds(0);
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms) + extra;
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now()).count();
        if (left <= 0) return owed;
        // Without the lock: a tick's broadcast and service() go on
        // meanwhile (they may send what is owed, or drop the client).
        struct pollfd pfd{fd, POLLOUT, 0};
        const int pr = ::poll(&pfd, 1, static_cast<int>(left < INT_MAX ? left : INT_MAX));
        if (pr < 0 && errno == EINTR) continue;
        if (pr <= 0) return owed;                  // the deadline, or poll failed
        std::lock_guard<std::mutex> g(mtx_);
        const auto it = find();
        if (it == clients_.end()) return 0;        // dropped meanwhile
        if (!flush_out(&*it)) {                    // the socket failed
            ::close(it->fd);
            clients_.erase(it);
            return 0;
        }
        owed = it->outbuf.size();
        if (owed == 0) return 0;
    }
}

size_t WebSocketHub::drop_sessions(const std::function<bool(const std::string&)>& valid) {
    std::vector<std::pair<int, std::string>> tokens;
    {
        std::lock_guard<std::mutex> g(mtx_);
        for (const auto& c : clients_) {
            if (!c.session.empty()) tokens.emplace_back(c.fd, c.session);
        }
    }
    // By fd and token both: `valid` runs without the lock (it may save
    // the sessions file, with an fsync), and in that time the HTTP
    // thread can close the client, accept a new connection with the
    // same fd number and add() it; by the fd alone that new client was
    // the one closed.
    std::vector<std::pair<int, std::string>> gone;
    for (const auto& t : tokens) {
        if (!valid(t.second)) gone.push_back(t);
    }
    if (gone.empty()) return 0;
    size_t dropped = 0;
    std::lock_guard<std::mutex> g(mtx_);
    for (auto it = clients_.begin(); it != clients_.end(); ) {
        if (std::find(gone.begin(), gone.end(), std::make_pair(it->fd, it->session)) != gone.end()) {
            // A close frame first (1008, policy violation), as far as the
            // socket takes it: the page can tell a session that ended
            // from a dropped connection. Only when nothing is owed: sent
            // behind a frame the socket had taken part of, its bytes
            // landed inside that frame (the browser saw 1006 or 1007).
            if (it->outbuf.empty()) {
                const std::string frame = ws_control_frame(kOpClose, std::string("\x03\xf0", 2));
                send_some(it->fd, frame.data(), frame.size());
            }
            ::close(it->fd);
            it = clients_.erase(it);
            ++dropped;
        } else {
            ++it;
        }
    }
    return dropped;
}

bool WebSocketHub::flush_out(Client* c) {
    while (!c->outbuf.empty()) {
        const ssize_t n = send_some(c->fd, c->outbuf.data(), c->outbuf.size());
        if (n < 0) { c->why = "the socket failed"; c->err = errno; return false; }
        if (n == 0) break;                           // no room now: next time
        c->outbuf.erase(0, static_cast<size_t>(n));
    }
    return true;
}

bool WebSocketHub::queue_out(Client* c, const std::string& frame) {
    if (!flush_out(c)) return false;
    // Behind by more than kMaxBacklog before this frame: the peer is not
    // reading. Counted after it, one frame over kMaxBacklog alone (256
    // alerts of long messages escaped, 6 MiB) dropped every remote
    // dashboard, though each read all it was sent.
    if (c->outbuf.size() > kMaxBacklog) { c->why = "it fell more than 1 MiB behind"; return false; }
    size_t sent = 0;
    if (c->outbuf.empty()) {                         // in order: nothing owed first
        const ssize_t n = send_some(c->fd, frame.data(), frame.size());
        if (n < 0) { c->why = "the socket failed"; c->err = errno; return false; }
        sent = static_cast<size_t>(n);
    }
    if (sent < frame.size()) c->outbuf.append(frame, sent, std::string::npos);
    return true;
}

void WebSocketHub::broadcast(const std::string& payload) {
    const std::string frame = ws_text_frame(payload);
    std::lock_guard<std::mutex> g(mtx_);
    auto it = clients_.begin();
    while (it != clients_.end()) {
        if (!queue_out(&*it, frame)) {
            log_drop(*it);
            ::close(it->fd);
            it = clients_.erase(it);
        } else {
            ++it;
        }
    }
}

bool WebSocketHub::consume_frames(Client* c) {
    std::string& b = c->inbuf;
    for (;;) {
        // Finish discarding a data frame's payload first.
        if (c->skip > 0) {
            const size_t take = b.size() < c->skip ? b.size() : static_cast<size_t>(c->skip);
            b.erase(0, take);
            c->skip -= take;
            if (c->skip > 0) return true;        // need more bytes
        }
        if (b.size() < 2) return true;

        const uint8_t  b0     = static_cast<uint8_t>(b[0]);
        const uint8_t  b1     = static_cast<uint8_t>(b[1]);
        const uint8_t  opcode = b0 & 0x0F;
        const bool     masked = (b1 & 0x80) != 0;
        uint64_t       len    = b1 & 0x7F;
        size_t         hdr    = 2;

        // RSV bits must be zero, client frames must be masked (§5.1),
        // and the opcode must be one RFC 6455 defines. Anything else is
        // not a WebSocket peer.
        if (((b0 & 0x70) != 0 || !masked) ||
            (opcode > 0x2 && (opcode < 0x8 || opcode > 0xA))) {
            c->why = "it sent a frame RFC 6455 does not allow";
            return false;
        }

        if (len == 126)      hdr += 2;
        else if (len == 127) hdr += 8;
        if (b.size() < hdr) return true;
        if (len == 126) {
            len = (static_cast<uint64_t>(static_cast<uint8_t>(b[2])) << 8) |
                   static_cast<uint64_t>(static_cast<uint8_t>(b[3]));
        } else if (len == 127) {
            len = 0;
            for (size_t i = 0; i < 8; ++i) {
                len = (len << 8) | static_cast<uint8_t>(b[2 + i]);
            }
        }
        const size_t mask_at = hdr;
        hdr += 4;
        if (b.size() < hdr) return true;

        if (opcode >= 0x8) {
            // Control frame: at most 125 bytes, never fragmented (§5.5).
            if (len > 125 || (b0 & 0x80) == 0) {
                c->why = "it sent a control frame RFC 6455 does not allow";
                return false;
            }
            if (b.size() < hdr + len) return true;
            std::string payload(b, hdr, static_cast<size_t>(len));
            for (size_t i = 0; i < payload.size(); ++i) {
                payload[i] = static_cast<char>(
                    static_cast<uint8_t>(payload[i]) ^
                    static_cast<uint8_t>(b[mask_at + (i % 4)]));
            }
            b.erase(0, hdr + static_cast<size_t>(len));
            if (opcode == kOpClose) {
                // Echo the status code (first two bytes), if any, and
                // let the peer see the close before the fd goes; not
                // into the middle of a frame still owed (then the peer,
                // which asked to close, just sees the connection end).
                if (c->outbuf.empty()) {
                    const std::string reply = ws_control_frame(
                        kOpClose, payload.size() >= 2 ? payload.substr(0, 2) : std::string());
                    send_some(c->fd, reply.data(), reply.size());
                }
                return false;
            }
            if (opcode == kOpPing) {
                if (!queue_out(c, ws_control_frame(0xA, payload))) return false;
            }
            // A pong needs no answer.
            continue;
        }

        // Data frame: the hub has no use for client data. Drop the
        // header now and the payload as it arrives.
        b.erase(0, hdr);
        c->skip = len;
    }
}

size_t WebSocketHub::service() {
    std::lock_guard<std::mutex> g(mtx_);
    size_t dropped = 0;
    auto it = clients_.begin();
    while (it != clients_.end()) {
        bool   keep   = flush_out(&*it);             // what it is owed since the last tick
        size_t budget = kServiceReadBudget;
        char   tmp[512];
        while (keep && budget > 0) {
            const size_t  want = budget < sizeof(tmp) ? budget : sizeof(tmp);
            // MSG_DONTWAIT on an O_NONBLOCK socket: recv() does not block,
            // under the hub's lock or not (the analyzer takes no flags).
            // NOLINTNEXTLINE(clang-analyzer-unix.BlockInCriticalSection)
            const ssize_t n    = ::recv(it->fd, tmp, want, MSG_DONTWAIT);
            if (n > 0) {
                budget -= static_cast<size_t>(n);
                it->inbuf.append(tmp, static_cast<size_t>(n));
                if (!consume_frames(&*it)) { keep = false; break; }
                if (it->inbuf.size() > kMaxInbuf) {
                    it->why = "it sent over 1 KiB that is not a WebSocket frame";
                    keep = false;
                    break;
                }
                continue;
            }
            if (n == 0) { keep = false; break; }            // peer closed
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) {               // reset etc.
                it->why = "the socket failed";
                it->err = errno;
                keep = false;
            }
            break;
        }
        if (keep) {
            ++it;
        } else {
            log_drop(*it);
            ::close(it->fd);
            it = clients_.erase(it);
            ++dropped;
        }
    }
    return dropped;
}

void WebSocketHub::close_all() {
    std::lock_guard<std::mutex> g(mtx_);
    for (const auto& c : clients_) ::close(c.fd);
    clients_.clear();
}

size_t WebSocketHub::size() const {
    std::lock_guard<std::mutex> g(mtx_);
    return clients_.size();
}

} // namespace budyk
