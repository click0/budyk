// SPDX-License-Identifier: BSD-3-Clause
#include "daemon/suggester.h"

#include "ai/suggest.h"
#include "core/clock.h"
#include "core/json_text.h"
#include "rules/exec_action.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace budyk {

namespace {

// A file with no name for a child's output: made private (mkostemp) in
// $TMPDIR and unlinked at once, so a run that dies leaves nothing. -errno.
int anonymous_tmp() {
    const char* dir = std::getenv("TMPDIR");
    std::string tmpl = (dir != nullptr && *dir != '\0') ? dir : "/tmp";
    tmpl += "/budyk_suggest_XXXXXX";
    const int fd = ::mkostemp(&tmpl[0], O_CLOEXEC);
    if (fd < 0) return -errno;
    ::unlink(tmpl.c_str());
    return fd;
}

// What the child wrote to `fd`: the first `cap` bytes, or with `tail`
// the last. *cut says whether there was more.
std::string read_back(int fd, size_t cap, bool tail, bool* cut) {
    *cut = false;
    struct stat st{};
    if (::fstat(fd, &st) != 0 || st.st_size <= 0) return {};
    const size_t size = static_cast<size_t>(st.st_size);
    size_t want = size;
    off_t  at   = 0;
    if (size > cap) {
        *cut = true;
        want = cap;
        if (tail) at = static_cast<off_t>(size - cap);
    }
    std::string s(want, '\0');
    size_t got = 0;
    while (got < want) {
        const ssize_t n = ::pread(fd, &s[got], want - got, at + static_cast<off_t>(got));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += static_cast<size_t>(n);
    }
    s.resize(got);
    return s;
}

// Why the child failed, from what it said: its lines without the
// command's prefix, one after the other.
std::string reason(const std::string& said) {
    static const char kPrefix[] = "budyk suggest-rules: ";
    std::string out;
    size_t at = 0;
    while (at < said.size()) {
        size_t end = said.find('\n', at);
        if (end == std::string::npos) end = said.size();
        std::string line = said.substr(at, end - at);
        at = end + 1;
        if (line.compare(0, sizeof(kPrefix) - 1, kPrefix) == 0) line.erase(0, sizeof(kPrefix) - 1);
        if (line.empty()) continue;
        if (!out.empty()) out += '\n';
        out += line;
    }
    return out;
}

const char* state_name(RuleSuggester::State s) {
    switch (s) {
        case RuleSuggester::State::kRunning: return "running";
        case RuleSuggester::State::kDone:    return "done";
        case RuleSuggester::State::kFailed:  return "failed";
        case RuleSuggester::State::kNone:    break;
    }
    return "none";
}

} // namespace

RuleSuggester::RuleSuggester(std::string exe, std::string config, int timeout_s)
    : exe_(std::move(exe)), config_(std::move(config)), timeout_s_(timeout_s) {}

RuleSuggester::~RuleSuggester() { stop(); }

int RuleSuggester::start(const std::string& window) {
    if (suggest_window_ns(window.c_str()) == 0) return -EINVAL;
    {
        std::lock_guard<std::mutex> g(mtx_);
        if (st_.state == State::kRunning) return -EBUSY;
        st_ = Status{};
        st_.state      = State::kRunning;
        st_.window     = window;
        st_.started_ns = now_realtime_ns();
    }
    if (!worker_.post([this, window](const std::atomic<bool>& cancel) { run(window, cancel); })) {
        std::lock_guard<std::mutex> g(mtx_);
        st_.state       = State::kFailed;
        st_.finished_ns = now_realtime_ns();
        st_.error       = "the suggestions' thread is not running";
        return -EAGAIN;
    }
    return 0;
}

void RuleSuggester::run(const std::string& window, const std::atomic<bool>& cancel) {
    std::string result, error;
    const int out = anonymous_tmp();
    const int err = out >= 0 ? anonymous_tmp() : out;
    if (out < 0 || err < 0) {
        error = std::string("cannot make a temp file for its output: ") +
                std::strerror(-(out < 0 ? out : err));
    } else {
        const char* const argv[] = {exe_.c_str(), "suggest-rules", "--config", config_.c_str(),
                                    "--window", window.c_str(), "--json", nullptr};
        ExecOptions opt;
        opt.stdout_fd           = out;
        opt.stderr_fd           = err;
        opt.limit_address_space = false;
        opt.nice                = 10;
        ExecResult res{};
        const int rc = exec_command(argv, timeout_s_, &res, &cancel, &opt);
        bool cut = false;
        if (rc != 0) {
            error = "cannot run " + exe_ + ": " + exec_describe(rc) + ": " + std::strerror(res.err);
        } else if (res.cancelled) {
            error = "cancelled: budyk is stopping";
        } else if (res.timed_out) {
            error = "it did not finish in " + std::to_string(timeout_s_) + " s";
        } else if (res.signal != 0) {
            error = "it was killed by signal " + std::to_string(res.signal);
        } else if (res.exit_status == 127) {
            error = "cannot run " + exe_ + " (replaced or removed since budyk started?)";
        } else if (res.exit_status != 0) {
            // The end of what it said (the reason is its last line), from
            // the first whole line.
            std::string said = read_back(err, kMaxError, true, &cut);
            if (cut) {
                const size_t nl = said.find('\n');
                said.erase(0, nl == std::string::npos ? 0 : nl + 1);
            }
            error = reason(said);
            if (error.empty()) error = "it exited with status " + std::to_string(res.exit_status);
        } else {
            result = read_back(out, kMaxResult, false, &cut);
            if (cut) {
                error = "its output is over " + std::to_string(kMaxResult >> 20) + " MiB";
                result.clear();
            } else if (result.empty() || result[0] != '{') {
                error = "it wrote no suggestions";
                result.clear();
            }
        }
    }
    if (out >= 0) ::close(out);
    if (err >= 0) ::close(err);
    while (!result.empty() && (result.back() == '\n' || result.back() == '\r')) result.pop_back();

    std::lock_guard<std::mutex> g(mtx_);
    st_.finished_ns = now_realtime_ns();
    if (error.empty()) {
        st_.state  = State::kDone;
        st_.result = std::move(result);
    } else {
        st_.state = State::kFailed;
        st_.error = std::move(error);
    }
}

RuleSuggester::Status RuleSuggester::status() const {
    std::lock_guard<std::mutex> g(mtx_);
    return st_;
}

std::string RuleSuggester::status_json() const {
    const Status s = status();
    std::string j = "{\"state\":\"";
    j += state_name(s.state);
    j += '"';
    if (s.state != State::kNone) {
        j += ",\"window\":\"" + json_escape(s.window) + "\",\"started\":" +
             std::to_string(s.started_ns) + ",\"finished\":" + std::to_string(s.finished_ns);
    }
    if (s.state == State::kDone)   j += ",\"result\":" + s.result;
    if (s.state == State::kFailed) j += ",\"error\":\"" + json_escape(s.error) + "\"";
    j += "}\n";
    return j;
}

void RuleSuggester::stop() { worker_.stop(0); }

} // namespace budyk
