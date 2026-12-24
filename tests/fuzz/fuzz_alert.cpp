// SPDX-License-Identifier: BSD-3-Clause
// The alert channels' payloads of a rule name and a message, anyone's
// bytes: a header value carries no line break (a header of its own, a
// Bcc: in the mail), an RFC 2047 header text no line break either and
// only ASCII, and the SMTP body's lines end in CR LF only. Every JSON
// body (Discord's, Telegram's, Slack's, a webhook's, PagerDuty's) is
// one valid JSON object of valid UTF-8, and Slack's has no `<` or `>`
// (a `<!channel>` would notify the whole channel).

#include "rules/alert.h"

#include <cassert>
#include <cstdint>
#include <string>

using namespace budyk;

namespace {

// A strict JSON reader that only says whether `s` is one JSON value
// (RFC 8259) and nothing after it. Strings: no raw control character,
// only JSON's escapes, and UTF-8 that is well formed (no overlong form,
// no surrogate, nothing past U+10FFFF).
struct Json {
    const std::string& s;
    size_t i = 0;

    bool ws() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
        return true;
    }
    bool lit(const char* w) {
        for (; *w != '\0'; ++w, ++i) {
            if (i >= s.size() || s[i] != *w) return false;
        }
        return true;
    }
    bool utf8() {                                   // one sequence at s[i], not ASCII
        const auto b = [&](size_t k) { return static_cast<unsigned char>(s[i + k]); };
        const unsigned char c = b(0);
        size_t n;
        uint32_t cp;
        if (c >= 0xC2 && c <= 0xDF)      { n = 2; cp = c & 0x1Fu; }
        else if (c >= 0xE0 && c <= 0xEF) { n = 3; cp = c & 0x0Fu; }
        else if (c >= 0xF0 && c <= 0xF4) { n = 4; cp = c & 0x07u; }
        else return false;
        if (i + n > s.size()) return false;
        for (size_t k = 1; k < n; ++k) {
            if ((b(k) & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (b(k) & 0x3Fu);
        }
        if ((n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) || cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF)) {
            return false;
        }
        i += n;
        return true;
    }
    bool str() {
        if (i >= s.size() || s[i] != '"') return false;
        ++i;
        while (i < s.size()) {
            const auto c = static_cast<unsigned char>(s[i]);
            if (c == '"') { ++i; return true; }
            if (c < 0x20) return false;
            if (c == '\\') {
                if (++i >= s.size()) return false;
                const char e = s[i++];
                if (e == 'u') {
                    for (int k = 0; k < 4; ++k, ++i) {
                        if (i >= s.size()) return false;
                        const char h = s[i];
                        if (!((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F'))) {
                            return false;
                        }
                    }
                } else if (std::string("\"\\/bfnrt").find(e) == std::string::npos) {
                    return false;
                }
            } else if (c >= 0x80) {
                if (!utf8()) return false;
            } else {
                ++i;
            }
        }
        return false;
    }
    bool num() {
        const size_t start = i;
        if (i < s.size() && s[i] == '-') ++i;
        if (i >= s.size()) return false;
        if (s[i] == '0') {
            ++i;
        } else if (s[i] >= '1' && s[i] <= '9') {
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        } else {
            return false;
        }
        if (i < s.size() && s[i] == '.') {
            if (++i >= s.size() || s[i] < '0' || s[i] > '9') return false;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        }
        return i > start;
    }
    bool value(int depth) {
        if (depth > 16 || !ws() || i >= s.size()) return false;
        bool ok;
        switch (s[i]) {
            case '{':
                ++i;
                ws();
                if (i < s.size() && s[i] == '}') { ++i; ok = true; break; }
                for (;;) {
                    if (!ws() || !str() || !ws() || i >= s.size() || s[i] != ':') return false;
                    ++i;
                    if (!value(depth + 1)) return false;
                    ws();
                    if (i < s.size() && s[i] == ',') { ++i; continue; }
                    if (i < s.size() && s[i] == '}') { ++i; break; }
                    return false;
                }
                ok = true;
                break;
            case '[':
                ++i;
                ws();
                if (i < s.size() && s[i] == ']') { ++i; ok = true; break; }
                for (;;) {
                    if (!value(depth + 1)) return false;
                    ws();
                    if (i < s.size() && s[i] == ',') { ++i; continue; }
                    if (i < s.size() && s[i] == ']') { ++i; break; }
                    return false;
                }
                ok = true;
                break;
            case '"': ok = str(); break;
            case 't': ok = lit("true"); break;
            case 'f': ok = lit("false"); break;
            case 'n': ok = lit("null"); break;
            default:  ok = num(); break;
        }
        return ok && ws();
    }
};

// One JSON object, all of `s`.
bool json_object(const std::string& s) {
    Json j{s};
    j.ws();
    if (j.i >= s.size() || s[j.i] != '{') return false;
    return j.value(0) && j.i == s.size();
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string s(reinterpret_cast<const char*>(data), size);
    const size_t half = size / 2;
    const std::string name = s.substr(0, half), message = s.substr(half);
    const auto sev = static_cast<AlertSeverity>(size % 3);

    const std::string hv = header_value(s);
    for (char c : hv) assert(c != '\r' && c != '\n');
    const std::string ht = header_text(s);
    for (char c : ht) assert(c != '\r' && c != '\n' && static_cast<unsigned char>(c) < 0x80);
    for (const std::string& h : ntfy_headers(sev, name)) {
        for (char c : h) assert(c != '\r' && c != '\n');
    }

    (void)ntfy_payload(sev, name, message);
    assert(json_object(discord_payload(sev, name, message)));
    assert(json_object(telegram_payload(sev, name, name, message)));
    const std::string slack = slack_payload(sev, name, message);
    assert(json_object(slack));
    assert(slack.find('<') == std::string::npos && slack.find('>') == std::string::npos);
    assert(json_object(webhook_payload(sev, name, static_cast<int64_t>(size) - 2, name, message)));
    assert(json_object(pagerduty_payload(sev, message, name, static_cast<int64_t>(size) * 86400,
                                         name, message)));
    (void)twilio_form("+15550001", "+15550002", name, message);
    const std::string mail = smtp_message(sev, "budyk@example.org", "ops@example.org", name, message);
    // Every line break in the mail is CR LF: a bare LF or CR in the
    // message becomes one.
    for (size_t i = 0; i < mail.size(); ++i) {
        if (mail[i] == '\n') assert(i > 0 && mail[i - 1] == '\r');
        if (mail[i] == '\r') assert(i + 1 < mail.size() && mail[i + 1] == '\n');
    }
    AlertSeverity out;
    (void)parse_severity(s.c_str(), &out);
    return 0;
}
