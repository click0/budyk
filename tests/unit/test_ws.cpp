// SPDX-License-Identifier: BSD-3-Clause
#include "web/server.h"
#include "web/sha1_base64.h"
#include "web/ws_hub.h"

#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace budyk;

// stderr into a temporary file while a block runs, to see the log lines
// the hub writes (fprintf to stderr).
struct StderrCapture {
    int   saved = -1;
    FILE* file  = nullptr;
    StderrCapture() {
        std::fflush(stderr);
        file = std::tmpfile();
        assert(file != nullptr);
        saved = ::fcntl(2, F_DUPFD_CLOEXEC, 0);
        assert(saved >= 0);
        assert(::dup2(::fileno(file), 2) == 2);
    }
    std::string done() {
        std::fflush(stderr);
        assert(::dup2(saved, 2) == 2);
        ::close(saved);
        std::string text;
        std::rewind(file);
        char   buf[512];
        size_t n;
        do {
            n = std::fread(buf, 1, sizeof(buf), file);
            text.append(buf, n);
        } while (n == sizeof(buf));
        std::fclose(file);
        return text;
    }
};

static std::string hex(const std::string& bin) {
    static const char* d = "0123456789abcdef";
    std::string out;
    out.reserve(bin.size() * 2);
    for (char ch : bin) {
        const unsigned char b = static_cast<unsigned char>(ch);
        out.push_back(d[(b >> 4) & 0xF]);
        out.push_back(d[ b       & 0xF]);
    }
    return out;
}

int main() {
    // 1. SHA-1 — RFC 3174 / NIST FIPS-180 vectors.
    {
        // "abc"
        assert(hex(sha1("abc", 3)) == "a9993e364706816aba3e25717850c26c9cd0d89d");
        // empty
        assert(hex(sha1("", 0))    == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
        // "The quick brown fox jumps over the lazy dog"
        const char* s = "The quick brown fox jumps over the lazy dog";
        assert(hex(sha1(s, std::strlen(s))) ==
               "2fd4e1c67a2d28fced849ee1bb76e7391b93eb12");
        // 56-byte boundary triggers the second block:
        // "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"
        const char* sp = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        assert(hex(sha1(sp, std::strlen(sp))) ==
               "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    }

    // 2. base64 — RFC 4648 vectors.
    {
        assert(base64_encode("",      0)  == "");
        assert(base64_encode("f",     1)  == "Zg==");
        assert(base64_encode("fo",    2)  == "Zm8=");
        assert(base64_encode("foo",   3)  == "Zm9v");
        assert(base64_encode("foob",  4)  == "Zm9vYg==");
        assert(base64_encode("fooba", 5)  == "Zm9vYmE=");
        assert(base64_encode("foobar",6)  == "Zm9vYmFy");
    }

    // 3. ws_accept_key — RFC 6455 §1.3 worked example: the client key
    //    "dGhlIHNhbXBsZSBub25jZQ==" must yield exactly
    //    "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=".
    {
        assert(ws_accept_key("dGhlIHNhbXBsZSBub25jZQ==") ==
               "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    }

    // 4. ws_handshake_response — 101 Switching Protocols + Accept hash.
    {
        const std::string resp = ws_handshake_response("dGhlIHNhbXBsZSBub25jZQ==");
        assert(resp.find("HTTP/1.1 101 Switching Protocols\r\n") == 0);
        assert(resp.find("Upgrade: websocket\r\n")               != std::string::npos);
        assert(resp.find("Connection: Upgrade\r\n")              != std::string::npos);
        assert(resp.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n") !=
               std::string::npos);
        assert(resp.size() >= 4 &&
               resp.compare(resp.size() - 4, 4, "\r\n\r\n") == 0);
    }

    // 5. ws_text_frame — three length-encoding regimes.
    {
        // 7-bit length: payload < 126 bytes
        const std::string p1(5, 'a');
        const std::string f1 = ws_text_frame(p1);
        assert(f1.size() == 2 + 5);
        assert(static_cast<unsigned char>(f1[0]) == 0x81);
        assert(static_cast<unsigned char>(f1[1]) == 5);
        assert(f1.compare(2, 5, p1) == 0);

        // 16-bit length: payload 200 bytes -> length byte 126, then 0x00 0xC8
        const std::string p2(200, 'b');
        const std::string f2 = ws_text_frame(p2);
        assert(f2.size() == 2 + 2 + 200);
        assert(static_cast<unsigned char>(f2[0]) == 0x81);
        assert(static_cast<unsigned char>(f2[1]) == 126);
        assert(static_cast<unsigned char>(f2[2]) == 0x00);
        assert(static_cast<unsigned char>(f2[3]) == 0xC8);

        // 64-bit length: payload 70_000 bytes -> length byte 127, then 8 bytes BE
        const size_t big = 70000;
        const std::string p3(big, 'c');
        const std::string f3 = ws_text_frame(p3);
        assert(f3.size() == 2 + 8 + big);
        assert(static_cast<unsigned char>(f3[0]) == 0x81);
        assert(static_cast<unsigned char>(f3[1]) == 127);
        // Big-endian 64-bit length, expect 0x00 0x00 0x00 0x00 0x00 0x01 0x11 0x70
        assert(static_cast<unsigned char>(f3[2 + 5]) == 0x01);
        assert(static_cast<unsigned char>(f3[2 + 6]) == 0x11);
        assert(static_cast<unsigned char>(f3[2 + 7]) == 0x70);
    }

    // 6. is_websocket_upgrade — only accepts a fully-formed upgrade request.
    {
        HttpRequest req;
        req.method = "GET";
        req.headers.push_back({"Upgrade",                "websocket"});
        req.headers.push_back({"Connection",             "keep-alive, Upgrade"});
        req.headers.push_back({"Sec-WebSocket-Version",  "13"});
        req.headers.push_back({"Sec-WebSocket-Key",      "dGhlIHNhbXBsZSBub25jZQ=="});
        assert(is_websocket_upgrade(req));

        // Missing Connection: Upgrade
        HttpRequest bad1 = req;
        bad1.headers.clear();
        bad1.headers.push_back({"Upgrade",               "websocket"});
        bad1.headers.push_back({"Sec-WebSocket-Version", "13"});
        bad1.headers.push_back({"Sec-WebSocket-Key",     "x"});
        assert(!is_websocket_upgrade(bad1));

        // Wrong version
        HttpRequest bad2 = req;
        for (auto& kv : bad2.headers) {
            if (kv.first == "Sec-WebSocket-Version") kv.second = "8";
        }
        assert(!is_websocket_upgrade(bad2));

        // Wrong method
        HttpRequest bad3 = req;
        bad3.method = "POST";
        assert(!is_websocket_upgrade(bad3));

        // Empty key
        HttpRequest bad4 = req;
        for (auto& kv : bad4.headers) {
            if (kv.first == "Sec-WebSocket-Key") kv.second = "";
        }
        assert(!is_websocket_upgrade(bad4));
    }

    // 7. WebSocketHub bookkeeping — add / size / close_all release fds.
    //    No real network here; we use a socketpair so the fds are
    //    valid and close_all can close them safely.
    {
        WebSocketHub hub;
        assert(hub.size() == 0);

        int sp1[2], sp2[2];
        assert(::pipe(sp1) == 0);
        assert(::pipe(sp2) == 0);
        hub.add(sp1[0]);
        hub.add(sp2[0]);
        assert(hub.size() == 2);

        hub.close_all();
        assert(hub.size() == 0);
        // Write ends are still ours; close them.
        ::close(sp1[1]);
        ::close(sp2[1]);
    }

    // A client-to-server frame: FIN=1, the opcode, MASK=1, length in
    // the 7/16-bit forms, a fixed mask key, masked payload (RFC 6455
    // §5.2-5.3). What a browser sends.
    auto masked = [](uint8_t opcode, const std::string& payload) {
        std::string f;
        f.push_back(static_cast<char>(0x80 | opcode));
        if (payload.size() < 126) {
            f.push_back(static_cast<char>(0x80 | payload.size()));
        } else {
            f.push_back(static_cast<char>(0x80 | 126));
            f.push_back(static_cast<char>((payload.size() >> 8) & 0xFF));
            f.push_back(static_cast<char>(payload.size() & 0xFF));
        }
        const char key[4] = {0x12, 0x34, 0x56, 0x78};
        f.append(key, 4);
        for (size_t i = 0; i < payload.size(); ++i) {
            f.push_back(static_cast<char>(payload[i] ^ key[i % 4]));
        }
        return f;
    };
    // Read what the hub sent to the peer end, non-blocking.
    auto drain = [](int fd) {
        std::string out;
        char buf[4096];
        for (;;) {
            const ssize_t n = ::recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
            if (n <= 0) break;
            out.append(buf, static_cast<size_t>(n));
        }
        return out;
    };
    auto pair = [](int* hub_end, int* peer) {
        int sp[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
        *hub_end = sp[0];
        *peer    = sp[1];
    };

    // 8. service(): a ping gets a pong with the same payload; a 300-byte
    //    text frame (16-bit length) is skipped; a close frame is
    //    answered with a close echoing the status code, and the client
    //    is dropped; a peer that just hangs up is dropped too.
    {
        WebSocketHub hub;
        int a, a_peer, b, b_peer;
        pair(&a, &a_peer);
        pair(&b, &b_peer);
        hub.add(a);
        hub.add(b);
        assert(hub.size() == 2);
        assert(hub.service() == 0);                 // idle clients stay

        const std::string ping = masked(0x9, "hello");
        assert(::send(a_peer, ping.data(), ping.size(), 0) == static_cast<ssize_t>(ping.size()));
        assert(hub.service() == 0);
        assert(drain(a_peer) == std::string("\x8A\x05hello", 7));   // pong, unmasked

        const std::string text = masked(0x1, std::string(300, 'x'));
        assert(::send(a_peer, text.data(), text.size(), 0) == static_cast<ssize_t>(text.size()));
        assert(hub.service() == 0);
        assert(drain(a_peer).empty());              // data frames get no answer
        assert(::send(a_peer, ping.data(), ping.size(), 0) > 0);
        assert(hub.service() == 0);
        assert(drain(a_peer).size() == 7);          // framing still in sync

        const std::string close = masked(0x8, std::string("\x03\xE8", 2));   // 1000 normal
        assert(::send(a_peer, close.data(), close.size(), 0) > 0);
        assert(hub.service() == 1);
        assert(hub.size() == 1);
        const std::string reply = drain(a_peer);
        assert(reply.compare(0, 4, std::string("\x88\x02\x03\xE8", 4)) == 0);
        char one;
        assert(::recv(a_peer, &one, 1, 0) == 0);    // hub closed its end

        ::close(b_peer);                            // peer hangs up
        assert(hub.service() == 1);
        assert(hub.size() == 0);
        ::close(a_peer);
    }

    // 9. A frame split across two reads is handled once complete; bytes
    //    that are not a frame (unmasked, or RSV bits set) drop the
    //    client.
    {
        WebSocketHub hub;
        int a, a_peer, b, b_peer;
        pair(&a, &a_peer);
        pair(&b, &b_peer);
        hub.add(a);
        hub.add(b);

        const std::string ping = masked(0x9, "split");
        assert(::send(a_peer, ping.data(), 3, 0) == 3);          // header + part of key
        assert(hub.service() == 0);
        assert(drain(a_peer).empty());
        assert(::send(a_peer, ping.data() + 3, ping.size() - 3, 0) > 0);
        assert(hub.service() == 0);
        assert(drain(a_peer) == std::string("\x8A\x05split", 7));

        assert(::send(b_peer, "GET / HTTP/1.1\r\n", 16, 0) == 16);   // not a frame
        assert(hub.service() == 1);
        assert(hub.size() == 1);
        ::close(a_peer);
        ::close(b_peer);
    }

    // 10. A client that stops reading is dropped by broadcast() instead
    //     of stalling it: once its socket buffer is full the hub keeps
    //     what it owes, and drops the client once that passes
    //     kMaxBacklog; it never waits. The other client still gets
    //     every frame.
    {
        WebSocketHub hub;
        int slow, slow_peer, fast, fast_peer;
        pair(&slow, &slow_peer);
        pair(&fast, &fast_peer);
        // Pin the buffer (FreeBSD's unix-socket buffer is 8 KiB by
        // default, Linux's about 200 KiB) and keep frames small so the
        // slow peer fills up after a bounded number of frames on either.
        const int sndbuf = 16 * 1024;
        assert(::setsockopt(slow, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf)) == 0);
        assert(::setsockopt(fast, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf)) == 0);
        hub.add(slow);
        hub.add(fast);

        const std::string payload(1024, 'p');
        int frames = 0;
        const auto t0 = std::chrono::steady_clock::now();
        StderrCapture log;
        while (hub.size() == 2 && frames < 10000) {
            hub.broadcast(payload);
            ++frames;
            drain(fast_peer);                       // the fast client keeps up
        }
        const std::string logged = log.done();
        const double secs = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - t0).count();
        assert(hub.size() == 1);                    // slow one gone, fast one kept
        // The drop is logged, and why: a dashboard that vanished used to
        // leave nothing to tell an operator (or CI) what happened.
        assert(logged.find("budyk serve: dropped a WebSocket client: "
                           "it fell more than 1 MiB behind") != std::string::npos);
        assert(frames < 10000);
        // Dropped once more than kMaxBacklog was owed, not at the first
        // full buffer (16 KiB: 16 frames); the slow peer never read.
        assert(static_cast<size_t>(frames) * payload.size() > WebSocketHub::kMaxBacklog);
        assert(secs < 2.0);                         // no blocking on the slow peer
        char one;
        // The hub's end of the slow pair is closed; the peer sees EOF
        // once it drains what was buffered.
        drain(slow_peer);
        assert(::recv(slow_peer, &one, 1, MSG_DONTWAIT) == 0);

        hub.broadcast("still here");
        assert(drain(fast_peer) == std::string("\x81\x0Astill here", 12));
        ::close(slow_peer);
        ::close(fast_peer);
    }

    // 10c. A frame larger than kMaxBacklog alone is not a dropped client:
    //      what was owed before it decides. 256 alerts of long messages
    //      (6 MiB escaped) dropped every remote dashboard each such tick,
    //      though each read all it was sent; the next frame, while that
    //      one is still owed, drops it as before.
    {
        WebSocketHub hub;
        int a, a_peer;
        pair(&a, &a_peer);
        const int sndbuf = 16 * 1024;
        assert(::setsockopt(a, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf)) == 0);
        hub.add(a);
        const std::string huge(WebSocketHub::kMaxBacklog + 512 * 1024, 'h');
        hub.broadcast(huge);
        assert(hub.size() == 1);                    // kept, the tail owed
        const std::string want = ws_text_frame(huge);
        std::string got;
        for (int i = 0; i < 100000 && got.size() < want.size(); ++i) {
            got += drain(a_peer);
            assert(hub.service() == 0);
        }
        assert(got == want);
        hub.broadcast(huge);                        // owed again, the peer stops reading
        assert(hub.size() == 1);
        hub.broadcast("next");                      // over kMaxBacklog behind: dropped
        assert(hub.size() == 0);
        ::close(a_peer);
    }

    // 10b. A frame larger than what the socket takes at once is not a
    //      dropped client: the rest is kept and goes out as the peer
    //      reads, before the next frame, whole and in order. A
    //      dashboard's first frame on a fresh connection (256 interfaces:
    //      ~60 KB of detail) was a partial write and a drop, on every
    //      reconnect, for as long as the hot buffer stayed small.
    {
        WebSocketHub hub;
        int a, a_peer;
        pair(&a, &a_peer);
        const int sndbuf = 16 * 1024;
        assert(::setsockopt(a, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf)) == 0);
        hub.add(a);
        const std::string big(200 * 1024, 'b');
        hub.broadcast(big);                         // partial: the tail is owed
        assert(hub.size() == 1);
        hub.broadcast("next");                      // queued behind it
        assert(hub.size() == 1);
        const std::string want = ws_text_frame(big) + ws_text_frame("next");
        std::string got;
        for (int i = 0; i < 2000 && got.size() < want.size(); ++i) {
            got += drain(a_peer);                   // the peer makes room...
            assert(hub.service() == 0);             // ...and the hub fills it
        }
        assert(got == want);
        hub.broadcast("after");                     // nothing owed: straight out
        assert(drain(a_peer) == ws_text_frame("after"));
        ::close(a_peer);
    }

    // 10d. size_send_buffer() gives a client's socket room for a tick's
    //      frames. The hub writes once a tick, and FreeBSD's TCP buffer
    //      stayed at 32 KiB for a reader with a small window: under a
    //      256 KiB alerts frame a tick, a client that read every byte it
    //      was sent fell 1 MiB behind within six ticks and was dropped.
    {
        int a, a_peer;
        pair(&a, &a_peer);
        const int small = 8 * 1024;
        assert(::setsockopt(a, SOL_SOCKET, SO_SNDBUF, &small, sizeof(small)) == 0);
        auto sndbuf = [a]() {
            int v = 0;
            socklen_t len = sizeof(v);
            assert(::getsockopt(a, SOL_SOCKET, SO_SNDBUF, &v, &len) == 0);
            return v;
        };
        const int before = sndbuf();
        WebSocketHub::size_send_buffer(a);
        const int after = sndbuf();
        assert(after > before);
        // A tick's alerts frame, at least (Linux's default cap,
        // net.core.wmem_max, is 208 KiB, doubled: under kSendBuffer).
        assert(after >= 256 * 1024);
        WebSocketHub::size_send_buffer(a);          // large enough: left as it is
        assert(sndbuf() == after);
        ::close(a);
        ::close(a_peer);
    }

    // 10e. A peer that went away is dropped without a word in the log: a
    //      page closed while frames were still coming resets the
    //      connection (ECONNRESET, EPIPE at the next send), and every tab
    //      closed on a busy host logged "the socket failed".
    {
        WebSocketHub hub;
        int a, a_peer, b, b_peer;
        pair(&a, &a_peer);
        pair(&b, &b_peer);
        hub.add(a);
        hub.add(b);
        hub.broadcast("unread");                    // left in both peers' buffers
        ::close(a_peer);                            // closed with it unread
        ::close(b_peer);
        StderrCapture log;
        hub.broadcast("next");                      // EPIPE, or ECONNRESET
        hub.service();
        const std::string logged = log.done();
        assert(hub.size() == 0);
        assert(logged.empty());
    }

    // 12. service() reads at most kServiceReadBudget from a client per
    //     call: one that kept sending (a data frame of any length, which
    //     the hub discards as it arrives) held the collector tick for as
    //     long as it sent. The rest waits in the socket, and the client
    //     is kept.
    {
        WebSocketHub hub;
        int a, a_peer;
        pair(&a, &a_peer);
        hub.add(a);
        // A masked data frame with a 2^40-byte payload, then payload
        // from another thread for 400 ms.
        std::string hdr;
        hdr.push_back(static_cast<char>(0x81));
        hdr.push_back(static_cast<char>(0x80 | 127));
        for (int i = 7; i >= 0; --i) {
            hdr.push_back(static_cast<char>(((uint64_t{1} << 40) >> (i * 8)) & 0xFF));
        }
        hdr.append("\x12\x34\x56\x78", 4);
        assert(::send(a_peer, hdr.data(), hdr.size(), 0) == static_cast<ssize_t>(hdr.size()));
        std::atomic<bool> stop{false};
        std::thread writer([&] {
            const std::string chunk(4096, 'z');
            while (!stop) {
                if (::send(a_peer, chunk.data(), chunk.size(), MSG_NOSIGNAL | MSG_DONTWAIT) < 0 &&
                    errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    break;
                }
            }
        });
        const auto t0 = std::chrono::steady_clock::now();
        double longest = 0;
        int    calls   = 0;
        while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 0.4) {
            const auto c0 = std::chrono::steady_clock::now();
            assert(hub.service() == 0);
            const double took = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - c0).count();
            if (took > longest) longest = took;
            ++calls;
        }
        stop = true;
        writer.join();
        assert(hub.size() == 1);                    // kept: nothing wrong with it
        assert(longest < 0.1);                      // each call bounded, not the writer's 400 ms
        assert(calls > 10);
        ::close(a_peer);
    }

    // 11. drop_sessions(): a client whose session ended (logout, expiry)
    //     is dropped with a close frame (1008) and its fd closed; one
    //     still valid, and one let in without a session (auth off), stay.
    //     The upgrade checked the session once, and the stream used to
    //     outlive it.
    {
        WebSocketHub hub;
        int a, a_peer, b, b_peer, c, c_peer;
        pair(&a, &a_peer);
        pair(&b, &b_peer);
        pair(&c, &c_peer);
        hub.add(a, "tok-a");
        hub.add(b, "tok-b");
        hub.add(c);
        assert(hub.size() == 3);
        std::vector<std::string> asked;
        const size_t dropped = hub.drop_sessions([&asked](const std::string& t) {
            asked.push_back(t);
            return t == "tok-a";
        });
        assert(dropped == 1 && hub.size() == 2);
        assert(asked.size() == 2);                       // not for the one without a session
        const std::string got = drain(b_peer);
        assert(got == std::string("\x88\x02\x03\xf0", 4));   // close, 1008
        char x;
        assert(::recv(b_peer, &x, 1, 0) == 0);           // and the fd is closed
        assert(drain(a_peer).empty() && drain(c_peer).empty());
        assert(hub.drop_sessions([](const std::string&) { return true; }) == 0);
        hub.close_all();
        ::close(a_peer);
        ::close(b_peer);
        ::close(c_peer);
    }

    // 13. add() with a first frame: the client is owed it before any
    //     broadcast (the catch-up on connect), made under the hub's lock
    //     as the client is registered, sent as the socket takes it. The
    //     peer reads the first frame, then a broadcast's, in that order;
    //     a first frame larger than the socket holds is finished by
    //     service(), with the broadcast after it; a peer that closed before
    //     the first send is not kept.
    {
        WebSocketHub hub;
        int sv[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        int made = 0;
        hub.add(sv[0], "", [&made] { ++made; return ws_text_frame("first"); });
        assert(made == 1 && hub.size() == 1);
        hub.broadcast("second");
        char buf[256];
        std::string got;
        for (int i = 0; i < 20 && got.size() < 2 + 5 + 2 + 6; ++i) {
            const ssize_t n = ::recv(sv[1], buf, sizeof(buf), MSG_DONTWAIT);
            if (n > 0) got.append(buf, static_cast<size_t>(n));
            else ::usleep(10000);
        }
        assert(got == ws_text_frame("first") + ws_text_frame("second"));
        hub.close_all();
        ::close(sv[1]);

        // Larger than the socket takes at once: the rest waits in the
        // client's outbuf and service() sends it, the broadcast behind it.
        int big[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, big) == 0);
        const int small = 8192;
        ::setsockopt(big[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof(small));
        ::setsockopt(big[1], SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));
        const std::string payload(200000, 'x');
        hub.add(big[0], "", [&payload] { return ws_text_frame(payload); });
        hub.broadcast("after");
        std::string all;
        const std::string want = ws_text_frame(payload) + ws_text_frame("after");
        for (int i = 0; i < 2000 && all.size() < want.size(); ++i) {
            const ssize_t n = ::recv(big[1], buf, sizeof(buf), MSG_DONTWAIT);
            if (n > 0) { all.append(buf, static_cast<size_t>(n)); continue; }
            hub.service();
            ::usleep(1000);
        }
        assert(all == want);
        assert(hub.size() == 1);
        hub.close_all();
        ::close(big[1]);

        // The peer is gone before the frame is sent: not kept.
        int gone[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, gone) == 0);
        ::close(gone[1]);
        hub.add(gone[0], "", [] { return ws_text_frame("nobody"); });
        assert(hub.size() == 0);

        // flush_owed(): the HTTP thread waits for the socket within a
        // bound. A peer that reads nothing: back once the bound is up (50
        // ms here), the rest still owed, the client kept. A peer that
        // reads: the whole frame goes out, no service() needed. A fd not
        // in the hub: nothing owed.
        int fo[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, fo) == 0);
        ::setsockopt(fo[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof(small));
        ::setsockopt(fo[1], SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));
        const std::string frame = ws_text_frame(payload);
        hub.add(fo[0], "", [&frame] { return frame; });
        assert(hub.size() == 1);
        const auto t0 = std::chrono::steady_clock::now();
        const size_t owed = hub.flush_owed(fo[0], 50, 0);
        const auto took = std::chrono::steady_clock::now() - t0;
        assert(owed > 0 && owed < frame.size());
        assert(took >= std::chrono::milliseconds(40) && took < std::chrono::seconds(2));
        assert(hub.size() == 1);
        assert(hub.flush_owed(fo[1], 50, 0) == 0);           // not a client
        std::string drained;
        std::thread reader([&] {
            char b[4096];
            while (drained.size() < frame.size()) {
                const ssize_t k = ::read(fo[1], b, sizeof(b));
                if (k <= 0) break;
                drained.append(b, static_cast<size_t>(k));
            }
        });
        assert(hub.flush_owed(fo[0], 2000, 0) == 0);
        reader.join();
        assert(drained == frame);
        assert(hub.size() == 1);
        hub.close_all();
        ::close(fo[1]);
    }

    // 14. A client dropped while a frame is still owed (drop_sessions(),
    //     a close frame from the peer) gets no close frame of its own:
    //     sent behind the part the socket had taken, its bytes landed
    //     inside that frame, and the browser saw 1006 or 1007, not 1008.
    //     What the peer reads is a prefix of the frame, then the end.
    {
        WebSocketHub hub;
        int sv[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        const int small = 8192;
        ::setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof(small));
        ::setsockopt(sv[1], SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));
        hub.add(sv[0], "ended");
        const std::string big = ws_text_frame(std::string(200000, 'y'));
        hub.broadcast(std::string(200000, 'y'));   // part taken, the rest owed
        // The peer reads what the socket holds, so it has room again for
        // a close frame: it went into that room, in the middle of the frame.
        std::string got;
        char buf[4096];
        ::fcntl(sv[1], F_SETFL, ::fcntl(sv[1], F_GETFL, 0) | O_NONBLOCK);
        ssize_t n;
        while ((n = ::read(sv[1], buf, sizeof(buf))) > 0) got.append(buf, static_cast<size_t>(n));
        assert(n < 0 && errno == EAGAIN && !got.empty());
        assert(hub.drop_sessions([](const std::string&) { return false; }) == 1);
        while ((n = ::read(sv[1], buf, sizeof(buf))) > 0) got.append(buf, static_cast<size_t>(n));
        assert(n == 0);                                   // the end, nothing more
        assert(got.size() < big.size());
        assert(big.compare(0, got.size(), got) == 0);   // a prefix: no close frame inside
        ::close(sv[1]);

        // Nothing owed: the close frame (1008) comes, as before.
        int cv[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, cv) == 0);
        hub.add(cv[0], "ended");
        assert(hub.drop_sessions([](const std::string&) { return false; }) == 1);
        const ssize_t m = ::read(cv[1], buf, sizeof(buf));
        assert(m == 4 && static_cast<uint8_t>(buf[0]) == 0x88 && buf[1] == 2 &&
               buf[2] == '\x03' && buf[3] == '\xf0');
        ::close(cv[1]);
    }

    // 15. drop_sessions() finds the client it drops by fd and token both:
    //     `valid` runs without the hub's lock, and meanwhile the HTTP
    //     thread can drop a client whose socket failed, accept a new
    //     connection with the same fd number and add() it (here, from
    //     inside `valid`); by the fd alone that new, valid client was
    //     the one closed.
    {
        WebSocketHub hub;
        int a, a_peer, n = -1, n_peer = -1;
        pair(&a, &a_peer);
        hub.add(a, "tok-old");
        ::close(a_peer);                         // the old client hung up
        const size_t dropped = hub.drop_sessions([&](const std::string& t) {
            if (t != "tok-old") return true;
            assert(hub.service() == 1);          // the hub drops it: fd a is free
            pair(&n, &n_peer);                   // the next connection takes that number
            hub.add(n, "tok-new");
            return false;
        });
        if (n == a) {
            assert(dropped == 0 && hub.size() == 1);
            assert(drain(n_peer).empty());       // no close frame to the new client
            hub.broadcast("x");
            assert(!drain(n_peer).empty());      // still served
        } else {
            std::printf("test_ws: 15 proves nothing here (fd %d reused as %d)\n", a, n);
        }
        hub.close_all();
        ::close(n_peer);
    }

    std::printf("test_ws: PASS\n");
    return 0;
}
