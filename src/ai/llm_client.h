// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <atomic>
#include <cstddef>
#include <string>

namespace budyk {

/// Tier B AI rule suggestions (spec §3.7.1). User-initiated, opt-in via
/// `budyk suggest-rules --ai --api-key <KEY>`. The implementation runs
/// curl(1) under the hood — see llm_client.cpp — so the daemon adds no
/// link-time dependency on TLS / HTTP libraries.
///
/// Returns 0 on success and writes the LLM-produced Lua rules to `out`.
/// Negative on the various failure paths, with what went wrong in
/// `error` (optional) for the operator:
///   -1  invalid args (empty key / null out)
///   -2  could not write a temp file
///   -3  curl could not be started (fork failed, not on PATH)
///   -4  curl failed (network / TLS / timeout; curl's message in error)
///   -5  the response has no text field (an API error; its body in error)
///   -6  the reply was cut off (`stop_reason` other than end_turn)
///   -7  `cancel` was raised: curl was killed and reaped
///
/// `cancel` (optional) is polled while curl runs, as exec_command() does:
/// the caller's signal handler raises it, and the temp files, the one
/// with the API key among them, are gone when this returns. curl runs in
/// a process group of its own, so the terminal's Ctrl-C never reached it:
/// it finished the request after budyk had died, and the files stayed.
int suggest_rules_llm(const std::string& api_key,
                      const std::string& summary,
                      std::string*       out,
                      std::string*       error = nullptr,
                      const std::atomic<bool>* cancel = nullptr);

/// The request suggest_rules_llm() makes, and the API's reply as it came:
/// `body` is the response body, not yet read for its rules
/// (llm_rules_from_reply() does that). For a caller that reads the reply
/// elsewhere than it makes the request: `budyk suggest-rules` enters
/// capability mode (FreeBSD) between the two. Returns 0, or -1 to -4
/// and -7 as suggest_rules_llm() does (-1: an empty key or a null
/// `body`), with why in `error` (optional).
int llm_request(const std::string& api_key,
                const std::string& summary,
                std::string*       body,
                std::string*       error = nullptr,
                const std::atomic<bool>* cancel = nullptr);

/// Helpers reused by the test surface — exported so we can verify the
/// JSON escape / unescape round-trip without touching the network.
std::string llm_escape_json (const std::string& s);
std::string llm_unescape_json(const std::string& s);

/// Extract the first `"text": "..."` value from an Anthropic
/// /v1/messages response body, JSON-unescaped. Returns empty on parse
/// failure.
std::string llm_extract_response_text(const std::string& body);

/// The `"stop_reason"` of a /v1/messages response body: "end_turn",
/// "max_tokens", ...; empty when there is none (or it is null).
std::string llm_extract_stop_reason(const std::string& body);

/// The rules in a /v1/messages response body, as suggest_rules_llm()
/// takes them from curl's output: the first text block, a code fence
/// around it ("```lua" ... "```") taken off. Returns 0, or as
/// suggest_rules_llm() does, with why in `error` (optional): -5 when the
/// body has no text (an API error: the body, on one line), -6 when the
/// reply was cut off (`stop_reason` other than end_turn). The API's
/// reply is anyone's between it and budyk: tests/fuzz/fuzz_llm_reply.cpp.
int llm_rules_from_reply(const std::string& body, std::string* rules,
                         std::string* error = nullptr);

} // namespace budyk
