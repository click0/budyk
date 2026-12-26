// SPDX-License-Identifier: BSD-3-Clause
// The terminal-free parts of the TUI: HTTP reply parsing, the session
// cookie, password quoting for the login body, and field lookup in an
// /api/samples body.
#include "tui/tui.h"

#include <cassert>
#include <climits>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <string>

using namespace budyk::tui_detail;

int main() {
    // 1. parse_http_reply: status, headers and body are split out.
    {
        HttpReply r;
        assert(parse_http_reply(
            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
            "Content-Length: 2\r\n\r\n{}", &r));
        assert(r.status == 200);
        assert(r.headers.find("Content-Type: application/json") != std::string::npos);
        assert(r.body == "{}");

        assert(parse_http_reply("HTTP/1.1 401 Unauthorized\r\n\r\n", &r));
        assert(r.status == 401 && r.body.empty());

        assert(!parse_http_reply("", &r));
        assert(!parse_http_reply("HTTP/1.1 200 OK\r\nno end of headers", &r));
        assert(!parse_http_reply("garbage\r\n\r\n", &r));
        assert(!parse_http_reply("HTTP/1.1 abc\r\n\r\n", &r));
        assert(!parse_http_reply("HTTP/1.1 999 Nope\r\n\r\n", &r));
    }

    // 2. session_cookie: the value the daemon's login handler sets, with
    //    its attributes dropped; the header name is case-insensitive;
    //    other cookies and an empty value are ignored.
    {
        assert(session_cookie(
            "Content-Type: application/json\r\n"
            "Set-Cookie: budyk_session=abc123; HttpOnly; Path=/; SameSite=Strict")
               == "budyk_session=abc123");
        assert(session_cookie("set-cookie: budyk_session=xyz") == "budyk_session=xyz");
        assert(session_cookie("Set-Cookie: other=1\r\nSet-Cookie: budyk_session=t2; Path=/")
               == "budyk_session=t2");
        assert(session_cookie("Set-Cookie: budyk_session=; Max-Age=0").empty());
        assert(session_cookie("X-Set-Cookie: budyk_session=no").empty());
        // One cookie name per budyk: `budyk_session_<tag>`.
        assert(session_cookie("Set-Cookie: budyk_session_1a2b3c4d=t3; HttpOnly; Path=/")
               == "budyk_session_1a2b3c4d=t3");
        assert(session_cookie("Set-Cookie: budyk_session_1a2b3c4d=; Max-Age=0").empty());
        assert(session_cookie("Set-Cookie: budyk_sessions=t4").empty());
        assert(session_cookie("").empty());
    }

    // 3. json_quote: a password with quotes, backslashes or control
    //    characters still makes a valid JSON string.
    {
        assert(json_quote("pw") == "\"pw\"");
        assert(json_quote("a\"b\\c") == "\"a\\\"b\\\\c\"");
        assert(json_quote("t\ta\nb") == "\"t\\ta\\nb\"");
        assert(json_quote(std::string("\x01", 1)) == "\"\\u0001\"");
        assert(json_quote("пароль") == "\"пароль\"");      // UTF-8 passes through
    }

    // 4. sample_number reads the newest sample, within the named section.
    //    Regression: the TUI used to take the last "total" in the body,
    //    which is proc.total, and showed the process count as the memory
    //    total.
    {
        const std::string body =
            "{\"count\":2,\"samples\":["
            "{\"ts\":1,\"level\":1,\"cpu\":{\"total_percent\":10.0,\"count\":4},"
            "\"mem\":{\"total\":1000,\"available\":500,\"available_percent\":50.0},"
            "\"proc\":{\"total\":11,\"running\":1},\"uptime_seconds\":100.0},"
            "{\"ts\":2,\"level\":3,\"cpu\":{\"total_percent\":55.5,\"count\":8},"
            "\"mem\":{\"total\":16877547520,\"available\":4000,\"available_percent\":25.0},"
            "\"swap\":{\"total\":0,\"used\":0,\"used_percent\":0.0},"
            "\"proc\":{\"total\":105,\"running\":2},\"uptime_seconds\":200.5}"
            "]}";
        assert(sample_number(body, "mem", "total") == 16877547520.0);   // not 105
        assert(sample_number(body, "proc", "total") == 105.0);
        assert(sample_number(body, "cpu", "count") == 8.0);             // not top-level count
        assert(sample_number(body, "cpu", "total_percent") == 55.5);    // newest sample
        assert(sample_number(body, nullptr, "uptime_seconds") == 200.5);
        // Missing section / key → fallback, never a value from a neighbour.
        assert(sample_number(body, "thermal", "max_celsius", -1.0) == -1.0);
        assert(sample_number(body, "swap", "available", -1.0) == -1.0);
        assert(sample_number("{\"error\":\"unauthenticated\"}", "mem", "total", -1.0) == -1.0);
        assert(sample_number("", "mem", "total", -1.0) == -1.0);
        // A flag reads 1 or 0: the TUI's cgroup row asks whether it is limited.
        const std::string flags =
            "{\"ts\":3,\"cgroup\":{\"memory_limit\":512,\"memory_limited\":true,"
            "\"cpu_limited\":false,\"present\":true}}";
        assert(sample_number(flags, "cgroup", "memory_limited", -1.0) == 1.0);
        assert(sample_number(flags, "cgroup", "cpu_limited", -1.0) == 0.0);
        assert(sample_number(flags, "cgroup", "memory_limit") == 512.0);
    }

    // 5. parse_levels / level_label: the /api/levels table and the
    //    dashboard's wording for it.
    {
        const auto lv = parse_levels(
            "[{\"id\":1,\"name\":\"L1\",\"interval_ms\":300000,\"priority\":0,\"builtin\":true},"
            "{\"id\":3,\"name\":\"L3\",\"interval_ms\":1000,\"priority\":30,\"builtin\":true},"
            "{\"id\":4,\"name\":\"burst\",\"interval_ms\":500,\"priority\":40,\"builtin\":false},"
            "{\"id\":0,\"name\":\"bad\"},{\"id\":9,\"name\":\"\"}]\n");
        assert(lv.size() == 3);
        assert(lv[2].id == 4 && lv[2].name == "burst" && lv[2].interval_ms == 500);
        assert(level_label(lv, 4) == "burst (every 0.5 s)");
        assert(level_label(lv, 1) == "L1 (every 5 min)");
        assert(level_label(lv, 3) == "L3 (every 1 s)");
        assert(level_label(lv, 7) == "level 7");          // unknown id
        assert(parse_levels("").empty());
        assert(parse_levels("{\"error\":\"unauthenticated\"}").empty());

        // An id past int (or not a number) is no id; an interval past
        // int reads as 0 instead of a truncated value.
        const auto odd = parse_levels(
            "[{\"id\":4294967300,\"name\":\"wrap\"},{\"id\":x,\"name\":\"nan\"},"
            "{\"id\":5,\"name\":\"big\",\"interval_ms\":99999999999}]");
        assert(odd.size() == 1 && odd[0].id == 5 && odd[0].interval_ms == 0);
    }

    // 6. sample_has_group: the newest sample's "groups"; none listed
    //    (an older daemon) means all. /api/levels rows with "collects" and
    //    "metrics" still parse.
    {
        const std::string body =
            "{\"count\":2,\"samples\":["
            "{\"ts\":1,\"level\":3,\"groups\":[\"cpu\",\"disk\"],\"cpu\":{}},"
            "{\"ts\":2,\"level\":1,\"groups\":[\"cpu\",\"mem\"],\"cpu\":{},\"disk\":{}}"
            "],\"detail\":{\"collected\":[\"disk.devices\"]}}";
        assert(sample_has_group(body, "cpu") && sample_has_group(body, "mem"));
        assert(!sample_has_group(body, "disk"));    // the older sample had it; "disk": is a key
        assert(!sample_has_group(body, "tcp"));
        assert(sample_has_group("{\"samples\":[{\"ts\":1,\"cpu\":{}}]}", "tcp"));
        assert(sample_has_group("{\"samples\":[{\"ts\":1,\"groups\":[\"cpu\"", "tcp"));
        const std::string first =
            "{\"samples\":[{\"ts\":1,\"baseline\":[\"disk\"],\"groups\":[\"cpu\",\"disk\"]},"
            "{\"ts\":2,\"groups\":[\"cpu\"],\"baseline\":[\"net\",\"tcp\"]}]}";
        assert(sample_in_list(first, "baseline", "tcp") == 1);
        assert(sample_in_list(first, "baseline", "disk") == 0);   // the older sample's
        assert(sample_in_list(first, "groups", "disk") == 0);
        assert(sample_in_list(body, "baseline", "cpu") == -1);
        const auto lv = parse_levels(
            "[{\"id\":1,\"name\":\"L1\",\"interval_ms\":300000,\"priority\":0,\"builtin\":true,"
            "\"collects\":false,\"metrics\":[\"cpu\",\"mem\",\"swap\",\"load\",\"uptime\"]},"
            "{\"id\":4,\"name\":\"burst\",\"interval_ms\":500,\"priority\":40,\"builtin\":false,"
            "\"collects\":true,\"metrics\":[\"cpu\",\"disk.devices\"]}]\n");
        assert(lv.size() == 2 && lv[0].name == "L1" && lv[1].name == "burst");
        assert(lv[1].id == 4 && lv[1].interval_ms == 500);
    }

    // 7. parse_processes: the "processes" of the detail, in order, names
    //    unescaped (quotes, braces and \ufffd in them); a list cut off or
    //    missing is empty.
    {
        const std::string body =
            "{\"count\":1,\"samples\":[{\"ts\":1,\"proc\":{\"total\":3}}],"
            "\"detail\":{\"collected\":[\"proc.top\"],\"cores\":[],"
            "\"processes\":[{\"pid\":42,\"name\":\"a \\\"q\\\" {x}\",\"state\":\"R\","
            "\"threads\":2,\"cpu_percent\":97.5,\"rss_bytes\":1048576},"
            "{\"pid\":7,\"name\":\"bad\\ufffd\",\"state\":\"S\",\"threads\":1,"
            "\"cpu_percent\":0,\"rss_bytes\":4096}]}}";
        const auto p = parse_processes(body);
        assert(p.size() == 2);
        assert(p[0].pid == 42 && p[0].name == "a \"q\" {x}" && p[0].state == "R");
        assert(p[0].cpu_percent == 97.5 && p[0].rss_bytes == 1048576.0);
        assert(p[1].pid == 7 && p[1].name == "bad\xEF\xBF\xBD" && p[1].cpu_percent == 0.0);
        assert(parse_processes(body.substr(0, body.size() - 40)).empty());
        assert(parse_processes("{\"count\":0,\"samples\":[]}").empty());
        assert(parse_processes("{\"processes\":[]}").empty());
        assert(parse_processes("{\"processes\":[{\"pid\":x}]}").empty());
        // A pid that is no count (the reply is anyone's): 0, or long's
        // largest past it. "pid":1e300 was cast to long, undefined
        // behaviour (the fuzz target found it; GCC's UBSan does not check).
        const auto odd = parse_processes(
            "{\"processes\":[{\"pid\":1e300},{\"pid\":-5},{\"pid\":nan},{\"pid\":inf}]}");
        assert(odd.size() == 4);
        assert(odd[0].pid == LONG_MAX && odd[1].pid == 0 && odd[2].pid == 0 && odd[3].pid == LONG_MAX);
    }

    // 7b. nearest_jail_limit: of the jails with RACCT, the resource whose
    //     usage is the largest share of its limit; a jail without RACCT
    //     (null) or without limits does not count; the sample's "jails"
    //     group (an object) is not the list; a list cut off or
    //     malformed is none.
    {
        const std::string body =
            "{\"count\":1,\"samples\":[{\"ts\":1,\"jails\":{\"count\":3,\"present\":true}}],"
            "\"detail\":{\"collected\":[\"jails.list\"],\"processes\":[],"
            "\"jails\":[{\"jid\":1,\"name\":\"off\",\"vnet\":false,\"racct\":null},"
            "{\"jid\":2,\"name\":\"w \\\"x\\\"\",\"hostname\":\"a{b}\",\"vnet\":true,"
            "\"racct\":{\"memoryuse\":200,\"pcpu\":45,\"maxproc\":3,"
            "\"limits\":{\"memoryuse\":1000,\"pcpu\":50}}},"
            "{\"jid\":3,\"name\":\"free\",\"racct\":{\"memoryuse\":999999,\"limits\":{}}}],"
            "\"datasets\":[]}}";
        JailLimit l;
        assert(nearest_jail_limit(body, &l));
        assert(l.jail == "w \"x\"" && l.resource == "pcpu" && l.used == 45.0 && l.limit == 50.0);
        // No jail with a limit: none.
        const std::string free_only =
            "{\"detail\":{\"jails\":[{\"name\":\"a\",\"racct\":{\"nthr\":4,\"limits\":{}}},"
            "{\"name\":\"b\",\"racct\":null}]}}";
        assert(!nearest_jail_limit(free_only, &l));
        // A limit of 0 is no share (a deny=0 rule): skipped.
        assert(!nearest_jail_limit(
            "{\"jails\":[{\"name\":\"z\",\"racct\":{\"maxproc\":0,\"limits\":{\"maxproc\":0}}}]}", &l));
        assert(!nearest_jail_limit(body.substr(0, body.size() - 30), &l));
        assert(!nearest_jail_limit("{\"jails\":{\"count\":1}}", &l));
        assert(!nearest_jail_limit("{\"jails\":[]}", &l));
        assert(!nearest_jail_limit("{\"jails\":[{\"name\":\"a\",\"racct\":{\"nthr\":x}}]}", &l));
        assert(!nearest_jail_limit("{\"jails\":[{\"name\":\"a\"" , &l));
        assert(!nearest_jail_limit(std::string("{\"jails\":[{\"x\":") + std::string(100, '[') + "]", &l));
        assert(!nearest_jail_limit(body, nullptr));
    }

    // 7c. busiest_jail_net: the VNET jail with the most in and out
    //     together; a jail without its traffic (null) does not count.
    {
        const std::string body =
            "{\"count\":1,\"samples\":[{\"ts\":1,\"jails\":{\"count\":4,\"present\":true}}],"
            "\"detail\":{\"jails\":[{\"jid\":1,\"name\":\"off\",\"racct\":null,\"net\":null},"
            "{\"jid\":2,\"name\":\"in\",\"net\":{\"rx_bytes_per_sec\":900,\"tx_bytes_per_sec\":50,"
            "\"rx_packets_per_sec\":99999.5,\"tx_packets_per_sec\":1}},"
            "{\"jid\":3,\"name\":\"o\\\"t\",\"racct\":{\"limits\":{}},"
            "\"net\":{\"rx_bytes_per_sec\":100,\"tx_bytes_per_sec\":2000}},"
            "{\"jid\":4,\"name\":\"z\",\"net\":{\"rx_bytes_per_sec\":0,\"tx_bytes_per_sec\":0}}],"
            "\"datasets\":[]}}";
        JailTraffic t;
        assert(busiest_jail_net(body, &t));
        assert(t.jail == "o\"t" && t.rx == 100.0 && t.tx == 2000.0);
        // One with none at all is still a reading.
        assert(busiest_jail_net("{\"jails\":[{\"name\":\"z\",\"net\":{\"rx_bytes_per_sec\":0}}]}", &t));
        assert(t.jail == "z" && t.rx == 0.0 && t.tx == 0.0);
        assert(!busiest_jail_net("{\"jails\":[{\"name\":\"a\",\"net\":null}]}", &t));
        assert(!busiest_jail_net("{\"jails\":[{\"name\":\"a\",\"racct\":null}]}", &t));   // 0.8.21's
        assert(!busiest_jail_net("{\"jails\":[]}", &t));
        assert(!busiest_jail_net("{\"jails\":{\"count\":1}}", &t));
        assert(!busiest_jail_net(body.substr(0, body.size() - 30), &t));
        assert(!busiest_jail_net("{\"jails\":[{\"name\":\"a\",\"net\":{\"rx_bytes_per_sec\":x}}]}", &t));
        assert(!busiest_jail_net(body, nullptr));
    }

    // 8. health_hostname: the name /api/health gives, unescaped.
    {
        assert(health_hostname("{\"status\":\"ok\",\"version\":\"1\",\"hostname\":\"db-1\"}\n") == "db-1");
        assert(health_hostname("{\"hostname\":\"a\\\"b\"}") == "a\"b");
        assert(health_hostname("{\"status\":\"ok\"}").empty());
        assert(health_hostname("{\"hostname\":\"cut").empty());
    }

    // 9. fit_columns: a process name in so many columns of the terminal,
    //    cut and padded by the characters' widths, not by bytes ("%-24.24s"
    //    cut a UTF-8 name inside a character and shifted the columns); a
    //    byte that is no character, or a control character, is '?'.
    {
        assert(fit_columns("init", 6) == "init  ");
        assert(fit_columns("abcdefgh", 4) == "abcd");
        assert(fit_columns("a\nb\x1b", 6) == "a?b?  ");
        assert(fit_columns("", 2) == "  ");
        if (std::setlocale(LC_CTYPE, "C.UTF-8") != nullptr ||
            std::setlocale(LC_CTYPE, "en_US.UTF-8") != nullptr) {
            const std::string name = "сервер-будик";            // 12 characters, 23 bytes
            assert(fit_columns(name, 24) == name + std::string(12, ' '));
            assert(fit_columns(name, 8) == "сервер-б");
            assert(fit_columns("日本語", 5) == "日本 ");         // two columns each
            assert(fit_columns("a\xff" "b", 4) == "a?b ");
        } else {
            std::printf("test_tui: no UTF-8 locale here, its part skipped\n");
        }
        std::setlocale(LC_CTYPE, "C");
    }

    // 10. has_sample: an empty /api/samples (before the first tick, after
    //     the hot buffer was emptied) has none; it was drawn as zeros.
    {
        assert(!has_sample("{\"count\":0,\"samples\":[]}"));
        assert(has_sample("{\"count\":1,\"samples\":[{\"ts\":1,\"cpu\":{}}]}"));
    }

    // 11. retry_after_seconds: a 429's Retry-After in seconds, any case,
    //     with or without a space; none, a date or an absurd value is 0.
    {
        assert(retry_after_seconds("Content-Type: text/plain\r\nRetry-After: 37\r\n") == 37);
        assert(retry_after_seconds("retry-after:5\r\n") == 5);
        assert(retry_after_seconds("Retry-After: Wed, 21 Oct 2015 07:28:00 GMT\r\n") == 0);
        assert(retry_after_seconds("Retry-After: 999999\r\n") == 0);
        assert(retry_after_seconds("Retry-After-Not: 5\r\nX-Retry-After: 5\r\n") == 0);
        assert(retry_after_seconds("") == 0);
    }

    std::printf("test_tui: PASS\n");
    return 0;
}
