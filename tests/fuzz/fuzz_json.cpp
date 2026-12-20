// SPDX-License-Identifier: BSD-3-Clause
// The JSON text helpers: what json_escape() writes is valid UTF-8 and
// json_unescape() gives back the sanitised text; json_get_string() (the
// login's password) on any body; an alerts frame of fuzzed alerts within
// its byte limit.

#include "core/alert_event.h"
#include "core/json_text.h"
#include "web/json.h"

#include <cassert>
#include <cstdint>
#include <string>

using namespace budyk;

namespace {

// Well-formed UTF-8 (RFC 3629): no overlong form, no surrogate, at most
// U+10FFFF.
bool valid_utf8(const std::string& s) {
    size_t i = 0;
    while (i < s.size()) {
        const auto c = static_cast<unsigned char>(s[i]);
        size_t n = 0;
        uint32_t cp = 0;
        if (c < 0x80)              { ++i; continue; }
        else if ((c & 0xE0) == 0xC0) { n = 1; cp = c & 0x1Fu; }
        else if ((c & 0xF0) == 0xE0) { n = 2; cp = c & 0x0Fu; }
        else if ((c & 0xF8) == 0xF0) { n = 3; cp = c & 0x07u; }
        else return false;
        for (size_t k = 1; k <= n; ++k) {
            if (i + k >= s.size()) return false;
            const auto cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        if ((n == 1 && cp < 0x80) || (n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000)) return false;
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += n + 1;
    }
    return true;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string s(reinterpret_cast<const char*>(data), size);

    const std::string clean = utf8_sanitize(s);
    assert(valid_utf8(clean));
    assert(utf8_sanitize(clean) == clean);
    const std::string esc = json_escape(s);
    assert(valid_utf8(esc));
    for (char c : esc) assert(static_cast<unsigned char>(c) >= 0x20);   // no raw control byte
    assert(json_unescape(esc) == clean);

    std::string out;
    if (json_get_string(s, "password", &out)) assert(out.size() <= s.size());

    // The input split into alerts; the frame within its limit.
    AlertEvent a[4];
    const size_t q = size / 4;
    for (size_t i = 0; i < 4; ++i) {
        a[i].ts_ns    = i;
        a[i].severity = i % 2 ? "warning" : "info";
        a[i].rule     = s.substr(i * q, q / 2);
        a[i].message  = s.substr(i * q + q / 2, q - q / 2);
    }
    const size_t limit = 64 + size;
    const std::string frame = alerts_to_json(a, 4, limit);
    assert(frame.size() <= limit);                      // the newest that fit
    assert(valid_utf8(frame));
    return 0;
}
