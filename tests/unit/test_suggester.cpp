// SPDX-License-Identifier: BSD-3-Clause
//
// RuleSuggester: the dashboard's `budyk suggest-rules --json`, run as a
// child of the daemon. A shell script stands in for budyk: it checks the
// arguments it is given and says what a run would (JSON, a failure, too
// much, nothing in time).
#include "daemon/suggester.h"

#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace budyk;

namespace {

std::string g_dir;

// A program at `<dir>/<name>` that runs `body` under /bin/sh.
std::string script(const char* name, const std::string& body) {
    const std::string path = g_dir + "/" + name;
    FILE* f = std::fopen(path.c_str(), "we");
    assert(f != nullptr);
    std::fprintf(f, "#!/bin/sh\n%s\n", body.c_str());
    assert(std::fclose(f) == 0);
    assert(::chmod(path.c_str(), 0700) == 0);
    return path;
}

RuleSuggester::Status wait_done(const RuleSuggester& s, int max_ms = 20000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_ms);
    for (;;) {
        RuleSuggester::Status st = s.status();
        if (st.state != RuleSuggester::State::kRunning) return st;
        assert(std::chrono::steady_clock::now() < end);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

bool has(const std::string& s, const char* needle) { return s.find(needle) != std::string::npos; }

// What `budyk suggest-rules` is run with: the config's full path, the
// window, --json; anything else exits 9.
const char kArgs[] =
    "[ \"$1\" = suggest-rules ] && [ \"$2\" = --config ] && [ \"$3\" = /etc/budyk/x.yaml ] && "
    "[ \"$4\" = --window ] && [ \"$6\" = --json ] && [ $# -eq 6 ] || exit 9\n";

} // namespace

int main() {
    char tmpl[] = "/tmp/budyk_suggester_XXXXXX";
    assert(::mkdtemp(tmpl) != nullptr);
    g_dir = tmpl;

    // 1. A run: 0, then -EBUSY while it goes on; done, the child's JSON
    //    as it wrote it (the newline off), and in status_json().
    {
        const std::string exe = script("ok", std::string(kArgs) +
            "sleep 0.3\n"
            "printf '{\"window\":\"%s\",\"samples\":0,\"header\":\"\",\"items\":[]}\\n' \"$5\"");
        RuleSuggester s(exe, "/etc/budyk/x.yaml");
        assert(s.status().state == RuleSuggester::State::kNone);
        assert(s.status_json() == "{\"state\":\"none\"}\n");
        assert(s.start("7d") == 0);
        assert(s.start("1h") == -EBUSY);
        RuleSuggester::Status st = s.status();
        assert(st.state == RuleSuggester::State::kRunning && st.window == "7d");
        assert(st.started_ns != 0 && st.finished_ns == 0);
        assert(has(s.status_json(), "\"state\":\"running\",\"window\":\"7d\""));
        st = wait_done(s);
        assert(st.state == RuleSuggester::State::kDone);
        assert(st.result == "{\"window\":\"7d\",\"samples\":0,\"header\":\"\",\"items\":[]}");
        assert(st.finished_ns >= st.started_ns && st.error.empty());
        const std::string j = s.status_json();
        assert(has(j, "{\"state\":\"done\",\"window\":\"7d\",\"started\":"));
        assert(has(j, ",\"result\":{\"window\":\"7d\",\"samples\":0,"));
        assert(j.compare(j.size() - 4, 4, "]}}\n") == 0);
        // Another run replaces it; a window that does not read starts none.
        assert(s.start("30d") == 0);
        assert(wait_done(s).result.find("\"30d\"") != std::string::npos);
        assert(s.start("7w") == -EINVAL && s.start("") == -EINVAL && s.start("0d") == -EINVAL);
        assert(s.status().window == "30d");
    }

    // 2. A failure says why: the child's last words without the
    //    command's prefix; with nothing said, its status.
    {
        RuleSuggester s(script("fail", std::string(kArgs) +
            "echo 'budyk suggest-rules: no samples in the rings of the last 7d' >&2; exit 1"),
            "/etc/budyk/x.yaml");
        assert(s.start("7d") == 0);
        RuleSuggester::Status st = wait_done(s);
        assert(st.state == RuleSuggester::State::kFailed);
        assert(st.error == "no samples in the rings of the last 7d");
        assert(st.result.empty());
        assert(has(s.status_json(), ",\"error\":\"no samples in the rings of the last 7d\"}"));

        RuleSuggester q(script("quiet", "exit 3"), "/etc/budyk/x.yaml");
        assert(q.start("1h") == 0);
        assert(wait_done(q).error == "it exited with status 3");

        // Wrong arguments are exit 9 (the script's check above).
        RuleSuggester w(script("args", kArgs), "/etc/budyk/other.yaml");
        assert(w.start("1h") == 0);
        assert(wait_done(w).error == "it exited with status 9");

        // A long story: its end, from the first whole line.
        RuleSuggester l(script("long",
            "i=0; while [ $i -lt 300 ]; do echo \"budyk suggest-rules: note $i of many\" >&2; "
            "i=$((i+1)); done; echo 'budyk suggest-rules: the reason' >&2; exit 1"),
            "/etc/budyk/x.yaml");
        assert(l.start("1h") == 0);
        st = wait_done(l);
        assert(st.error.size() <= RuleSuggester::kMaxError);
        assert(st.error.compare(0, 5, "note ") == 0);          // a whole line first
        assert(st.error.compare(st.error.size() - 11, 11, "\nthe reason") == 0);
        assert(!has(st.error, "budyk suggest-rules:"));
    }

    // 3. What is not a document: nothing written, not JSON, too much.
    {
        RuleSuggester n(script("none", "exit 0"), "/etc/budyk/x.yaml");
        assert(n.start("1h") == 0);
        assert(wait_done(n).error == "it wrote no suggestions");
        RuleSuggester t(script("text", "echo hello"), "/etc/budyk/x.yaml");
        assert(t.start("1h") == 0);
        assert(wait_done(t).error == "it wrote no suggestions");
        RuleSuggester b(script("big",
            "printf '{'; head -c 9000000 /dev/zero | tr '\\000' x"), "/etc/budyk/x.yaml");
        assert(b.start("1h") == 0);
        RuleSuggester::Status st = wait_done(b);
        assert(st.state == RuleSuggester::State::kFailed && st.error == "its output is over 8 MiB");
        assert(st.result.empty());
    }

    // 4. A child that does not finish, is killed, or is not there.
    {
        RuleSuggester slow(script("slow", "exec sleep 30"), "/etc/budyk/x.yaml", 1);
        const auto t0 = std::chrono::steady_clock::now();
        assert(slow.start("1h") == 0);
        assert(wait_done(slow).error == "it did not finish in 1 s");
        assert(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10));

        RuleSuggester k(script("killed", "kill -TERM $$"), "/etc/budyk/x.yaml");
        assert(k.start("1h") == 0);
        assert(wait_done(k).error == "it was killed by signal 15");

        RuleSuggester gone(g_dir + "/no-such-budyk", "/etc/budyk/x.yaml");
        assert(gone.start("1h") == 0);
        assert(has(wait_done(gone).error, ("cannot run " + g_dir + "/no-such-budyk").c_str()));
    }

    // 5. stop() (the daemon's shutdown) kills a run under way at once,
    //    not after its timeout; nothing starts afterwards.
    {
        RuleSuggester s(script("long_run", "exec sleep 30"), "/etc/budyk/x.yaml");
        assert(s.start("1h") == 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const auto t0 = std::chrono::steady_clock::now();
        s.stop();
        assert(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
        RuleSuggester::Status st = s.status();
        assert(st.state == RuleSuggester::State::kFailed);
        assert(st.error == "cancelled: budyk is stopping");
        assert(s.start("1h") == -EAGAIN);
        assert(s.status().state == RuleSuggester::State::kFailed);
        s.stop();                                              // again: nothing
    }

    // 6. No file is left behind in $TMPDIR: the output files have no name.
    {
        const std::string tmp = g_dir + "/tmp";
        assert(::mkdir(tmp.c_str(), 0700) == 0);
        assert(::setenv("TMPDIR", tmp.c_str(), 1) == 0);
        RuleSuggester s(script("ok2", "echo '{}'; echo note >&2"), "/etc/budyk/x.yaml");
        assert(s.start("1h") == 0);
        assert(wait_done(s).result == "{}");
        assert(::rmdir(tmp.c_str()) == 0);                     // empty
        ::unsetenv("TMPDIR");
    }

    // 7. The run is in the background of a monitor: at nice 10 more than
    //    the daemon's (19 at most).
    {
        errno = 0;
        const int mine = ::getpriority(PRIO_PROCESS, 0);
        assert(errno == 0);
        RuleSuggester s(script("nice", "printf '{\"nice\":%d}' $(ps -o nice= -p $$)"),
                        "/etc/budyk/x.yaml");
        assert(s.start("1h") == 0);
        const int want = mine + 10 < 19 ? mine + 10 : 19;
        assert(wait_done(s).result == "{\"nice\":" + std::to_string(want) + "}");
    }

    for (const char* f : {"ok", "fail", "quiet", "args", "long", "none", "text", "big", "slow",
                          "killed", "long_run", "ok2", "nice"}) {
        ::unlink((g_dir + "/" + f).c_str());
    }
    assert(::rmdir(g_dir.c_str()) == 0);
    std::printf("test_suggester: PASS\n");
    return 0;
}
