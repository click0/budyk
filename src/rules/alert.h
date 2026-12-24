// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "rules/worker.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace budyk {

/// Severity levels recognised by the alert dispatcher. The values are
/// chosen so a serialised int round-trips cleanly with config / Lua.
enum class AlertSeverity : int {
    Info     = 0,
    Warning  = 1,
    Critical = 2,
};

const char* severity_name(AlertSeverity s);

/// Parses "info" / "warning" / "critical" (any case). Returns false and
/// leaves *out untouched for anything else.
bool parse_severity(const char* s, AlertSeverity* out);

/// One configured destination — ntfy.sh / Discord / Telegram / SMTP /
/// Twilio / Slack / a webhook / PagerDuty. The `type` field selects the
/// dispatcher backend; the other fields are interpreted per backend:
///
///   ntfy:      url = base (https://ntfy.sh), topic = topic name
///   discord:   url = full webhook URL
///   telegram:  token = bot token, topic = chat_id
///              (url optional override; default api.telegram.org)
///   smtp:      url = smtp[s]://host:port, token = "user:pass" (basic auth,
///              may be empty for unauthenticated relays), from = sender
///              address, topic = recipient address
///   twilio:    url = full Messages.json endpoint (contains Account SID),
///              token = "AccountSID:AuthToken", from = sender phone,
///              topic = recipient phone (E.164)
///   slack:     url = the incoming webhook's URL (Mattermost's too)
///   webhook:   url = where the JSON is posted; token, when given, is
///              sent as `Authorization: Bearer <token>`
///   pagerduty: token = the integration's routing key (Events API v2);
///              url optional override (default events.pagerduty.com,
///              the EU's is events.eu.pagerduty.com)
struct AlertChannel {
    std::string name;
    std::string type;
    std::string url;
    std::string topic;
    std::string token;
    std::string from;
};

/// Lua-facing dispatcher. dispatch() queues the alert and returns at
/// once; the sends — one curl run per channel, up to 20 s each — happen
/// on the dispatcher's own thread (a Worker), so a channel that is slow
/// or down never holds the collector tick. Delivery is best-effort: a
/// failed channel is logged and the others still get the alert.
class AlertDispatcher {
public:
    void   add_channel(AlertChannel ch);
    /// This host's name, for the channels that say where an alert came
    /// from (the webhook's `host`, PagerDuty's `source` and `dedup_key`).
    /// Set before the first dispatch(); "" when unknown.
    void   set_host(std::string host);

    /// Queue the alert for every channel whose fields are complete (an
    /// incomplete or unknown channel is logged and skipped, as before).
    /// Returns the number of channels it was queued for; 0 when there
    /// are none, or when the queue is full and the alert was dropped.
    int    dispatch(AlertSeverity sev,
                    const std::string& rule_name,
                    const std::string& message);

    /// Block until every queued alert has been attempted, or timeout_ms
    /// passed; true when the queue ran dry. Tests, and shutdown.
    bool   flush(int timeout_ms);
    /// Wait up to grace_ms for queued alerts to go out, then cancel the
    /// running curl and drop the rest. The daemon calls this on stop.
    void   stop(int grace_ms);

    size_t channel_count() const;

    /// Bookkeeping over every dispatch() call, counted whether or not any
    /// channel is configured or succeeds, so callers (and tests) can see
    /// what fired without a network round-trip.
    struct Event {
        AlertSeverity severity = AlertSeverity::Warning;
        std::string   rule;
        std::string   message;
    };
    uint64_t     dispatch_calls() const;
    const Event& last_event()     const;
    /// Outcome counters, per channel attempt, updated by the worker.
    uint64_t     delivered()      const;
    uint64_t     failed()         const;
    /// Alerts dropped because the queue was full or the worker stopped.
    uint64_t     dropped()        const;

private:
    std::vector<AlertChannel> channels_;
    std::string               host_;
    uint64_t                  dispatch_calls_ = 0;
    Event                     last_event_;
    Worker                    worker_{"alerts"};
    std::atomic<uint64_t>     delivered_{0};
    std::atomic<uint64_t>     failed_{0};
};

// --- Payload builders (exported for tests; no network) ---------------
/// `s` as one header line's value: CR, LF and the other control
/// characters become spaces. A rule or alert name can carry anyone's
/// bytes (a process name, a mount point), and a line break in it would
/// add a header of its own (ntfy's, or a Bcc: in the mail).
std::string header_value    (const std::string& s);
/// `s` as a header's text as a mail or ntfy carries it: header_value(),
/// and when a byte is not ASCII, RFC 2047 encoded words (UTF-8,
/// base64, 75 characters each at most). A mail's Subject and ntfy's
/// Title are header lines, and a rule's name is anyone's text.
std::string header_text     (const std::string& s);
/// ntfy's headers: Title (from the rule name), Priority, Tags.
std::vector<std::string> ntfy_headers(AlertSeverity sev, const std::string& rule_name);
std::string ntfy_payload    (AlertSeverity sev, const std::string& rule_name,
                             const std::string& message);
std::string discord_payload (AlertSeverity sev, const std::string& rule_name,
                             const std::string& message);
std::string telegram_payload(AlertSeverity sev, const std::string& chat_id,
                             const std::string& rule_name,
                             const std::string& message);
/// SMTP DATA section — full RFC 5322-ish blob: From/To/Subject/Date
/// headers, blank line, then the body with CR LF line ends (a bare LF
/// or CR in the message becomes one). No folding, no MIME.
std::string smtp_message    (AlertSeverity sev, const std::string& from,
                             const std::string& to,
                             const std::string& rule_name,
                             const std::string& message);
/// Twilio /Messages.json POST body — application/x-www-form-urlencoded
/// with three fields: From, To, Body.
std::string twilio_form     (const std::string& from, const std::string& to,
                             const std::string& rule_name,
                             const std::string& message);
/// `s` as Slack's text: `&`, `<` and `>` as `&amp;`, `&lt;` and `&gt;`,
/// as Slack asks of text that is not markup. A `<!channel>`, a
/// `<@U123>` or a `<https://...|link>` in a rule's message (a process
/// name, a mount point: anyone's bytes) would otherwise notify the
/// whole channel, a person, or show a link of someone else's.
std::string slack_escape    (const std::string& s);
/// Slack's incoming webhook body (Mattermost reads it too):
/// `{"text":"[<severity>] <rule>","attachments":[{"color":"#rrggbb","text":"<message>"}]}`,
/// the attachment left out when there is no message; the colours are
/// Discord's (blue, orange, red). Both texts through slack_escape().
std::string slack_payload   (AlertSeverity sev, const std::string& rule_name,
                             const std::string& message);
/// The webhook channel's body, one JSON object:
/// `{"source":"budyk","host":...,"time":<unix seconds>,"severity":...,"rule":...,"message":...}`.
/// `time` is when the alert was raised, not when it was sent.
std::string webhook_payload (AlertSeverity sev, const std::string& host, int64_t time_s,
                             const std::string& rule_name,
                             const std::string& message);
/// A PagerDuty Events API v2 `trigger` event: the routing key, a
/// `dedup_key` of `budyk:<host>:<rule>` (one rule's alerts on one host
/// are one incident until it is resolved; 255 bytes at most), and a
/// `payload` of `summary` (`[<severity>] <rule>: <message>`, 1024
/// bytes at most, cut between characters), `source` (the host, or
/// "budyk" when unknown), `severity` (info, warning, critical),
/// `timestamp` (ISO 8601, UTC), `class` (the rule) and
/// `custom_details` (the rule and the whole message).
std::string pagerduty_payload(AlertSeverity sev, const std::string& routing_key,
                              const std::string& host, int64_t time_s,
                              const std::string& rule_name,
                              const std::string& message);
/// Whether curl must be told to require a TLS upgrade (`--ssl-reqd`)
/// before it sends SMTP AUTH: true whenever a password is sent, unless the
/// URL is `smtps://` (implicit TLS from the start). curl otherwise connects
/// in cleartext and sends AUTH, the password in it, in clear — and it does
/// so for a scheme-less host it guesses as SMTP (`smtp.example.com`) too,
/// which a check for the literal `smtp://` prefix misses. A relay with no
/// password has nothing to protect and is left as it was.
bool smtp_requires_starttls (const char* url, bool have_password);

} // namespace budyk
