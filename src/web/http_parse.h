// SPDX-License-Identifier: BSD-3-Clause
#pragma once
/// @file
/// The HTTP/1.1 request head as HttpServer reads it, apart from the
/// socket: the server's handle_client() and the fuzz harness
/// (tests/fuzz/fuzz_http_request.cpp) run the same code on the bytes.
#include "web/server.h"

#include <cstddef>

namespace budyk {

/// The most a request head may take; past it the server answers 431.
constexpr size_t kHttpHeaderReadCap = 16 * 1024;
/// The most a request body may take; past it the server answers 413.
constexpr size_t kHttpMaxBodyBytes  = 64 * 1024;

/// Index one past the blank line that ends the header block in
/// buf[0, n), looking from `from`, or 0 if there is none yet. A line ends
/// in CRLF or a bare LF (RFC 7230 §3.5 lets a server accept the latter).
size_t http_find_header_end(const char* buf, size_t n, size_t from);

/// Parse the header block buf[0, end) (the request line, then the header
/// lines, then the blank line) into req. False on anything that is not a
/// well-formed HTTP/1.x request head:
///   - request line: `METHOD SP target SP HTTP/1.x`, the method in A-Z,
///     the target starting with '/'; the target is split into path and
///     query at the first '?';
///   - header line: `name ":" value`, the name non-empty with no
///     whitespace (RFC 7230 §3.2.4), no obsolete folding; the value
///     trimmed.
bool http_parse_head(const char* buf, size_t end, HttpRequest* req);

/// The body length a request declares. Every Content-Length must be all
/// digits (18 at most) and they must agree (RFC 7230 §3.3.2: differing
/// values are a request-smuggling vector behind a proxy): -1 when one is
/// malformed or they disagree. *present says whether any was sent; 0
/// when none was.
long long http_declared_length(const HttpRequest& req, bool* present);

/// What the server does with a request head once buf[0, n) holds it
/// whole, ending at head_end (http_find_header_end()): parse it into req
/// (req->body gets the bytes past it, up to the declared length), and
/// check the body it declares. 0 with *body_len the length to read in
/// all; else the status to answer (400, 413, 501) and *why its text.
int http_take_head(const char* buf, size_t n, size_t head_end, HttpRequest* req,
                   size_t* body_len, const char** why);

} // namespace budyk
