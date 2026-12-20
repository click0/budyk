// SPDX-License-Identifier: BSD-3-Clause
// The alert channels' payloads of a rule name and a message, anyone's
// bytes: a header value carries no line break (a header of its own, a
// Bcc: in the mail), an RFC 2047 header text no line break either and
// only ASCII, and the SMTP body's lines end in CR LF only.

#include "rules/alert.h"

#include <cassert>
#include <cstdint>
#include <string>

using namespace budyk;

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
    (void)discord_payload(sev, name, message);
    (void)telegram_payload(sev, "12345", name, message);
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
