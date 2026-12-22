// SPDX-License-Identifier: BSD-3-Clause
// The body `budyk suggest-rules --ai` gets back from the LLM's API, as
// curl writes it: the API's, or anyone's between it and budyk (a proxy's
// error page, a body cut short). The first byte picks how the input
// becomes the body:
//
//   even  the input is the body;
//   odd   the input is the text of a well-formed reply, JSON-escaped into
//         `{"content":[{"type":"text","text":...}],"stop_reason":...}`
//         (end_turn, or max_tokens by bit 1), so the rules are reached.
//
// llm_rules_from_reply() takes the rules or says why not, on one line
// of printable text (the error reaches the terminal). The rules then go
// through what suggest-rules does before it writes them: refused with a
// control byte in them, else loaded in the rules sandbox (their
// file-scope code runs there, under its limits, exec() and freeze()
// running nothing), giving as many rules as watch() made or the error.

#include "ai/llm_client.h"
#include "ai/suggest.h"
#include "core/json_text.h"

#include <cassert>
#include <cstdint>
#include <string>

using namespace budyk;

namespace {

bool printable_line(const std::string& s) {
    for (const char c : s) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7f) return false;
    }
    return true;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size == 0) return 0;
    const std::string rest(reinterpret_cast<const char*>(data) + 1, size - 1);
    std::string body;
    const bool wrapped = (data[0] & 1) != 0;
    const bool cut     = (data[0] & 2) != 0;
    if (wrapped) {
        body = "{\"id\":\"msg_01\",\"type\":\"message\",\"role\":\"assistant\","
               "\"content\":[{\"type\":\"text\",\"text\":\"" + json_escape(rest) + "\"}],"
               "\"stop_reason\":\"" + (cut ? "max_tokens" : "end_turn") + "\"}";
    } else {
        body = rest;
    }

    std::string rules, error;
    const int rc = llm_rules_from_reply(body, &rules, &error);
    if (rc != 0) {
        assert(rc == -5 || rc == -6);
        assert(!error.empty() && printable_line(error));
        if (wrapped) assert(rest.empty() ? rc == -5 : (cut && rc == -6));   // -5: no text
        return 0;
    }
    assert(error.empty());
    if (wrapped) assert(!cut && !rest.empty());

    if (suggestion_control_byte(rules) != std::string::npos) return 0;   // refused
    std::string why;
    const int n = check_suggested_rules(rules, &why);
    assert(n >= -1);
    if (n < 0) assert(!why.empty());
    (void)suggestion_names_exec(rules);
    return 0;
}
