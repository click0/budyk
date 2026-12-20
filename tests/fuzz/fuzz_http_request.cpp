// SPDX-License-Identifier: BSD-3-Clause
// The bytes of an HTTP request as the server takes them: the head looked
// for in the first kHttpHeaderReadCap bytes, then parsed and its body
// checked (http_take_head(), what HttpServer::handle_client() runs), and
// what the router asks of a parsed request: the WebSocket upgrade, the
// cookie, the query.

#include "web/http_parse.h"
#include "web/http_util.h"
#include "web/ws_hub.h"

#include <cassert>
#include <cstdint>
#include <string>

using namespace budyk;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const char* buf = reinterpret_cast<const char*>(data);
    const size_t window = size < kHttpHeaderReadCap ? size : kHttpHeaderReadCap;
    const size_t end = http_find_header_end(buf, window, 0);
    if (end == 0) return 0;
    assert(end <= window);

    HttpRequest req;
    size_t      len = 0;
    const char* why = nullptr;
    const int status = http_take_head(buf, size, end, &req, &len, &why);
    if (status != 0) {
        assert(why != nullptr && (status == 400 || status == 413 || status == 501));
        return 0;
    }
    assert(len <= kHttpMaxBodyBytes && req.body.size() <= len);
    assert(!req.method.empty());
    for (char c : req.method) assert(c >= 'A' && c <= 'Z');
    assert(!req.path.empty() && req.path[0] == '/');

    (void)is_websocket_upgrade(req);
    (void)cookie_value(req.header("Cookie"), "budyk_session");
    (void)query_u64(req.query, "since", 0);
    (void)query_u64(req.query, "last", 7);
    (void)query_str(req.query, "level");
    std::string path, query;
    split_target(req.path + (req.query.empty() ? "" : "?" + req.query), &path, &query);
    assert(path == req.path);
    return 0;
}
