// SPDX-License-Identifier: BSD-3-Clause
#include "cli/commands.h"

#include "ai/baseline.h"
#ifdef BUDYK_LLM_ENABLED
#include "ai/llm_client.h"
#endif
#include "ai/suggest.h"
#include "config/config.h"
#include "core/clock.h"
#include "core/parse_int.h"
#include "core/sample.h"
#include "security/file_watcher.h"
#include "storage/codec.h"
#include "storage/detail_store.h"
#include "storage/ring_file.h"
#include "tui/tui.h"
#include "util/sandbox.h"
#include "web/auth.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

namespace budyk {

namespace {

// Parse "<num><unit>" duration strings (s / m / h / d) → ns. Returns 0
// on bad input or more than a year. The number is read whole and in
// range (parse_int_full): strtol() and a multiplication that wrapped took
// 213503982334602d for about 17 hours.
uint64_t parse_window_ns(const char* s) {
    if (s == nullptr || *s == '\0') return 0;
    const size_t len = std::strlen(s);
    uint64_t unit_s = 0;
    switch (s[len - 1]) {
        case 's': unit_s = 1;     break;
        case 'm': unit_s = 60;    break;
        case 'h': unit_s = 3600;  break;
        case 'd': unit_s = 86400; break;
        default: return 0;
    }
    constexpr uint64_t kMaxSec = 366ULL * 86400ULL;
    const std::string digits(s, len - 1);
    long n = 0;
    if (!parse_int_full(digits.c_str(), 1, static_cast<long>(kMaxSec / unit_s), &n)) return 0;
    return static_cast<uint64_t>(n) * unit_s * 1000000000ULL;
}

// Read up to `cap` most-recent samples from the ring `ring_name` in the
// directory `dirfd` whose timestamp_nanos is within [now - window_ns,
// now]. Records that fail to decode (CRC mismatch / version skew) are
// silently skipped. A ring that cannot be opened is -1, with why in
// `why` ("open failed: Permission denied": the rings are the service
// user's, 0600). The ring's record count, in the window or not, is
// added to *in_ring.
int load_samples_for_suggest(int dirfd, const char* ring_name,
                             uint8_t tier,
                             uint32_t record_size,
                             uint64_t cap,
                             uint64_t window_ns,
                             std::vector<budyk::Sample>* out,
                             std::string* why, uint64_t* in_ring) {
    // Read only: the daemon owns the rings (and running this as root must
    // not leave a root-owned ring behind for it).
    budyk::RingFile ring;
    if (const int rc = ring.open_read_only_at(dirfd, ring_name, tier, record_size, cap); rc != 0) {
        *why = budyk::RingFile::describe(rc);
        if (ring.last_errno() != 0) *why += std::string(": ") + std::strerror(ring.last_errno());
        return -1;
    }

    const uint64_t widx     = ring.write_index();
    const uint64_t valid    = widx < cap ? widx : cap;
    const uint64_t now      = now_realtime_ns();
    const uint64_t cutoff   = now - window_ns;
    // A record stamped past now (the clock stepped back since it was
    // written) is in no window; it was in every one.
    const uint64_t future   = now + uint64_t{60} * 1000000000ULL;

    std::vector<uint8_t> buf(record_size);
    // No reserve for the whole ring: what is in the window is pushed as it
    // is read. A full 20 GB tier2 asked for 20 GB at once, whatever
    // --window, and a bad_alloc ended the command (exit 134).
    if (in_ring != nullptr) *in_ring += valid;

    // Walk every valid slot. The ring file's slots are ring-rotated when
    // widx > cap; record_decode tolerates that by reading the framing
    // independent of slot order.
    for (uint64_t i = 0; i < valid; ++i) {
        if (ring.read_at(i, buf.data(), record_size) != 0) continue;
        budyk::Sample s{};
        if (budyk::record_decode(buf.data(), record_size, &s) != 0) continue;
        if (window_ns > 0 && s.timestamp_nanos < cutoff)              continue;
        if (s.timestamp_nanos > future)                               continue;
        out->push_back(s);
    }
    ring.close();
    return 0;
}

// The per-disk history suggest-rules reads (spec §3.7.1: a disk's
// sustained episodes of busy_percent), from the detail rings, read only:
// each disk's statistics into `disks`, the ticks read into `ticks`. With
// none, `note` says why, for the file's comment. A ring that cannot be
// read is said on stderr, with why; the other one is still read.
void load_disk_history(const budyk::Config& cfg, int dirfd, uint64_t window_ns, uint64_t l2_ns,
                       uint64_t l1_ns, std::vector<budyk::DiskBusy>* disks, size_t* ticks,
                       std::string* note) {
    if (cfg.tier2_detail_max_mb <= 0 && cfg.tier3_detail_max_mb <= 0) {
        *note = "the per-disk history is off (storage.tier2_detail_max_mb and "
                "tier3_detail_max_mb are 0)";
        return;
    }
    budyk::DetailStore ds;
    if (ds.open_read_only_at(dirfd, cfg.tier2_detail_max_mb, cfg.tier3_detail_max_mb) != 0) {
        std::fprintf(stderr, "budyk suggest-rules: cannot read the per-disk history in '%s': %s\n",
                     cfg.data_dir, ds.last_error().c_str());
    }
    if (!ds.has(budyk::Level::L2) && !ds.has(budyk::Level::L1)) {
        *note = "the per-disk history cannot be read (" + ds.last_error() + ")";
        ds.close();
        return;
    }
    ds.set_fold_windows(l2_ns, l1_ns);
    // As the samples: a tick stamped past now (the clock stepped back
    // since) is in no window.
    const uint64_t now   = now_realtime_ns();
    const uint64_t since = window_ns < now ? now - window_ns : 0;
    std::vector<budyk::DetailTick> got;
    ds.query_all(since, now + uint64_t{60} * 1000000000ULL, SIZE_MAX, budyk::kDetailDisks,
                 std::string(), &got);
    ds.close();
    *ticks = got.size();
    if (got.empty()) {
        *note = "no disk in the per-disk history of the window (L1's standard set reads "
                "no lists; L2, L3 and the folds of their ticks do)";
        return;
    }
    *disks = budyk::compute_disk_busy(got, budyk::kDiskBusyThreshold, l2_ns, l1_ns);
}

// --output, opened before capability mode (which reaches no path): a
// file that is there is opened as it is, truncated when the rules are
// written; one that is not, through its directory's descriptor, made
// when they are. A run that writes nothing leaves it as it was: no
// file made, none emptied.
struct OutputTarget {
    int         fd    = -1;   // the file that is there
    int         dirfd = -1;   // else the directory it goes in
    std::string name;         // and its name there
    OutputTarget() = default;
    OutputTarget(const OutputTarget&) = delete;
    OutputTarget& operator=(const OutputTarget&) = delete;
    ~OutputTarget() {
        if (fd >= 0) ::close(fd);
        if (dirfd >= 0) ::close(dirfd);
    }
};

// 0 or -errno.
int open_output(const char* path, OutputTarget* out) {
    out->fd = ::open(path, O_WRONLY | O_CLOEXEC);
    if (out->fd >= 0) return budyk::sandbox_limit_write(out->fd);
    if (errno != ENOENT) return -errno;
    const std::string p(path);
    const size_t slash = p.find_last_of('/');
    const std::string dir = slash == std::string::npos ? "." : slash == 0 ? "/" : p.substr(0, slash);
    out->name = slash == std::string::npos ? p : p.substr(slash + 1);
    if (out->name.empty()) return -EISDIR;
    out->dirfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (out->dirfd < 0) return -errno;
    // A link to nothing: what it names is made now, as fopen() made it,
    // out of reach of capability mode (a link out of the directory).
    struct stat lst{};
    if (::fstatat(out->dirfd, out->name.c_str(), &lst, AT_SYMLINK_NOFOLLOW) == 0) {
        out->fd = ::open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0666);
        if (out->fd < 0) return -errno;
        return budyk::sandbox_limit_write(out->fd);
    }
    return budyk::sandbox_limit_dir_create(out->dirfd);
}

// The rules into the target: 0, or -errno (-ENOSPC: a short write). `opened`
// says whether the file was opened, for the message.
int write_output(OutputTarget* out, const std::string& doc, bool* opened) {
    *opened = true;
    if (out->fd >= 0) {
        struct stat st{};
        if (::fstat(out->fd, &st) == 0 && S_ISREG(st.st_mode) && ::ftruncate(out->fd, 0) != 0) {
            return -errno;
        }
    } else {
        out->fd = ::openat(out->dirfd, out->name.c_str(),
                           O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
        if (out->fd < 0) {
            *opened = false;
            return -errno;
        }
    }
    size_t done = 0;
    while (done < doc.size()) {
        const ssize_t n = ::write(out->fd, doc.data() + done, doc.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -errno;
        if (n == 0) return -ENOSPC;
        done += static_cast<size_t>(n);
    }
    return 0;
}

#ifdef BUDYK_LLM_ENABLED
// Format a MetricBaseline as a one-line digest for the LLM prompt.
std::string fmt_baseline_line(const char* name, const budyk::MetricBaseline& b) {
    if (b.n == 0) return {};
    char buf[256];
    std::snprintf(buf, sizeof(buf),
        "%s n=%zu min=%.2f max=%.2f mean=%.2f stddev=%.2f p95=%.2f p99=%.2f\n",
        name, b.n, b.min, b.max, b.mean, b.stddev, b.p95, b.p99);
    return buf;
}

// A disk's name in the summary: the kernel's names (sda, nvme0n1, dm-0,
// cciss!c0d0); one with any other byte is left out of what is sent.
bool summary_safe_name(const std::string& name) {
    if (name.empty()) return false;
    for (const char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '-' || c == '.' || c == '!' || c == ':';
        if (!ok) return false;
    }
    return true;
}

std::string build_llm_summary(const budyk::Sample* s, size_t n, const double* w,
                              const std::vector<budyk::DiskBusy>& disks) {
    if (s == nullptr || n == 0) return "no samples available\n";
    std::string out;
    out += "samples=" + std::to_string(n) + "\n";
    out += "cpu_count=" + std::to_string(budyk::newest_cpu_count(s, n)) + "\n";
    out += fmt_baseline_line("cpu.total_percent",
                             budyk::compute_cpu_total_percent_stats(s, n, w));
    out += fmt_baseline_line("mem.available_percent",
                             budyk::compute_mem_available_percent_stats(s, n, w));
    out += fmt_baseline_line("swap.used_percent",
                             budyk::compute_swap_used_percent_stats(s, n, w));
    out += fmt_baseline_line("load.avg_1m",
                             budyk::compute_load_1m_stats(s, n, w));
    out += fmt_baseline_line("disk.read_bytes_per_sec",
                             budyk::compute_disk_read_bytes_per_sec_stats(s, n, w));
    out += fmt_baseline_line("disk.write_bytes_per_sec",
                             budyk::compute_disk_write_bytes_per_sec_stats(s, n, w));
    out += fmt_baseline_line("net.rx_bytes_per_sec",
                             budyk::compute_net_rx_bytes_per_sec_stats(s, n, w));
    out += fmt_baseline_line("net.tx_bytes_per_sec",
                             budyk::compute_net_tx_bytes_per_sec_stats(s, n, w));
    // Each disk's busy percentage (the per-disk history), the busiest
    // first, as many as Tier A writes rules for. Indices, not pointers: a
    // sort of pointers reads as one by address.
    std::vector<size_t> order;
    for (size_t i = 0; i < disks.size(); ++i) {
        if (disks[i].busy.n > 0 && summary_safe_name(disks[i].name)) order.push_back(i);
    }
    std::stable_sort(order.begin(), order.end(), [&disks](size_t a, size_t b) {
        return disks[a].busy.p99 > disks[b].busy.p99;
    });
    if (order.size() > budyk::kMaxDiskRules) order.resize(budyk::kMaxDiskRules);
    for (const size_t i : order) {
        const budyk::DiskBusy* d = &disks[i];
        std::string line = fmt_baseline_line(
            ("disk.devices[\"" + d->name + "\"].busy_percent").c_str(), d->busy);
        if (!line.empty()) line.pop_back();   // the newline, after what follows
        char buf[128];
        std::snprintf(buf, sizeof(buf), " stretches_above_%.0f=%zu longest_above_%.0f_s=%.0f\n",
                      budyk::kDiskBusyThreshold, d->stretches, budyk::kDiskBusyThreshold,
                      d->longest_above_s);
        out += line + buf;
    }
    return out;
}
#endif // BUDYK_LLM_ENABLED

} // namespace

namespace {

// The terminal as it was before read_password() turned echo off, for a
// signal that ends the program while it waits: Ctrl-C at the prompt left
// the shell typing blind (dash, sh; bash puts it back itself).
struct termios g_tty_saved;
volatile sig_atomic_t g_tty_echo_off = 0;
const int kTtySignals[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT};

// TCSANOW: a handler must not wait for the output to drain (TCSAFLUSH
// does, and a terminal nobody reads, or one stopped by ^S, never drains).
void restore_tty_and_reraise(int sig) {
    if (g_tty_echo_off) ::tcsetattr(STDIN_FILENO, TCSANOW, &g_tty_saved);
    ::signal(sig, SIG_DFL);
    ::raise(sig);
}

#ifdef BUDYK_LLM_ENABLED
// Ctrl-C (or a TERM, a HUP) while curl talks to the LLM API: the handler
// raises the flag llm_request() polls, curl is killed, its temp
// files (one holds the API key) are removed, and then the signal ends
// budyk as it would have. It used to leave the files in $TMPDIR, and
// curl, in a process group of its own, finished the request on its own.
static_assert(std::atomic<bool>::is_always_lock_free, "set from a signal handler");
std::atomic<bool>     g_llm_cancel{false};
volatile sig_atomic_t g_llm_signal = 0;

void cancel_llm(int sig) {
    g_llm_signal = sig;
    g_llm_cancel.store(true);
}

int llm_request_cancellable(const char* api_key, const std::string& summary,
                            std::string* body, std::string* why) {
    constexpr size_t kN = sizeof(kTtySignals) / sizeof(kTtySignals[0]);
    struct sigaction old_actions[kN];
    struct sigaction sa{};
    sa.sa_handler = cancel_llm;
    ::sigemptyset(&sa.sa_mask);
    for (size_t i = 0; i < kN; ++i) {
        ::sigaction(kTtySignals[i], nullptr, &old_actions[i]);
        if (old_actions[i].sa_handler != SIG_IGN) ::sigaction(kTtySignals[i], &sa, nullptr);
    }
    const int rc = budyk::llm_request(api_key, summary, body, why, &g_llm_cancel);
    for (size_t i = 0; i < kN; ++i) ::sigaction(kTtySignals[i], &old_actions[i], nullptr);
    // sig_atomic_t is a long on FreeBSD; it holds a signal number.
    if (const int sig = static_cast<int>(g_llm_signal); sig != 0) {
        std::fprintf(stderr, "budyk suggest-rules: %s: the request was cancelled\n",
                     ::strsignal(sig));
        ::signal(sig, SIG_DFL);
        ::raise(sig);
    }
    return rc;
}
#endif // BUDYK_LLM_ENABLED

} // namespace

// Read a line from stdin without echoing it. Falls back to a plain
// getline if stdin is not a tty (piped input — caller already knows
// the password is fine to be visible).
std::string read_password(const char* prompt) {
    std::fputs(prompt, stderr);
    std::fflush(stderr);

    const bool is_tty = ::isatty(STDIN_FILENO);
    struct sigaction old_actions[sizeof(kTtySignals) / sizeof(kTtySignals[0])];
    if (is_tty && ::tcgetattr(STDIN_FILENO, &g_tty_saved) == 0) {
        struct sigaction sa{};
        sa.sa_handler = restore_tty_and_reraise;
        ::sigemptyset(&sa.sa_mask);
        // A signal the caller ignores (nohup, a non-interactive shell's
        // background job) stays ignored, as readpassphrase(3) leaves it.
        for (size_t i = 0; i < sizeof(kTtySignals) / sizeof(kTtySignals[0]); ++i) {
            ::sigaction(kTtySignals[i], nullptr, &old_actions[i]);
            if (old_actions[i].sa_handler != SIG_IGN) ::sigaction(kTtySignals[i], &sa, nullptr);
        }
        struct termios noecho = g_tty_saved;
        noecho.c_lflag &= ~static_cast<tcflag_t>(ECHO);
        g_tty_echo_off = 1;
        ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &noecho);
    }

    std::string line;
    std::getline(std::cin, line);

    if (g_tty_echo_off) {
        ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_tty_saved);
        g_tty_echo_off = 0;
        for (size_t i = 0; i < sizeof(kTtySignals) / sizeof(kTtySignals[0]); ++i) {
            ::sigaction(kTtySignals[i], &old_actions[i], nullptr);
        }
        std::fputc('\n', stderr);
    }
    return line;
}

int cmd_hash_password(int argc, char* argv[]) {
    if (argc > 2) {
        std::fprintf(stderr, "budyk hash-password: unknown arg '%s' (it takes none: "
                             "the password is read from the standard input)\n", argv[2]);
        return 1;
    }
    const std::string p1 = read_password("Password: ");
    if (p1.empty()) {
        std::fprintf(stderr, "budyk hash-password: empty password\n");
        return 1;
    }

    // Skip confirmation when stdin is piped — the caller is presumably a
    // script, and asking for the same line twice would block forever.
    if (::isatty(STDIN_FILENO)) {
        const std::string p2 = read_password("Confirm:  ");
        if (p1 != p2) {
            std::fprintf(stderr, "budyk hash-password: passwords do not match\n");
            return 1;
        }
    }

    std::string encoded;
    const int rc = budyk::argon2_hash(p1, budyk::Argon2Params{}, &encoded);
    if (rc != 0) {
        std::fprintf(stderr, "budyk hash-password: argon2 hashing failed (rc=%d)\n", rc);
        return 1;
    }

    // A hash that could not be written is said so: `> /dev/full` (a full
    // disk) wrote nothing and exited 0.
    if (std::printf("%s\n", encoded.c_str()) < 0 || std::fflush(stdout) != 0) {
        std::fprintf(stderr, "budyk hash-password: writing the standard output: %s\n",
                     std::strerror(errno));
        return 1;
    }
    return 0;
}

int cmd_suggest_rules(int argc, char* argv[]) {
    const char* config_path = budyk::default_config_path();
    const char* window_arg  = "7d";
    const char* output_path = nullptr;       // nullptr → stdout
    const char* api_key     = nullptr;
    bool ai = false;

    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            config_path = argv[++i];
        } else if (std::strcmp(argv[i], "--window") == 0 && i + 1 < argc) {
            window_arg = argv[++i];
        } else if (std::strcmp(argv[i], "--output") == 0 && i + 1 < argc) {
            output_path = argv[++i];
        } else if (std::strcmp(argv[i], "--ai") == 0) {
            ai = true;
        } else if (std::strcmp(argv[i], "--api-key") == 0 && i + 1 < argc) {
            api_key = argv[++i];
        } else if (std::strcmp(argv[i], "--config") == 0 || std::strcmp(argv[i], "--window") == 0 ||
                   std::strcmp(argv[i], "--output") == 0 || std::strcmp(argv[i], "--api-key") == 0) {
            std::fprintf(stderr, "budyk suggest-rules: %s needs a value\n", argv[i]);
            return 1;
        } else {
            std::fprintf(stderr, "budyk suggest-rules: unknown arg '%s'\n", argv[i]);
            return 1;
        }
    }
    // A key given for a request that is not made was taken in silence.
    if (api_key != nullptr && !ai) {
        std::fprintf(stderr, "budyk suggest-rules: --api-key goes with --ai\n");
        return 1;
    }

#ifndef BUDYK_LLM_ENABLED
    // Spec §3.7.3 item 3: a build with ENABLE_LLM=OFF has no LLM client.
    if (ai) {
        std::fprintf(stderr,
            "budyk suggest-rules: this budyk was built without the LLM client "
            "(ENABLE_LLM=OFF): --ai is not available, the local suggestions are\n");
        return 1;
    }
#endif
    if (ai && (api_key == nullptr || *api_key == '\0')) {
        const char* env = std::getenv("ANTHROPIC_API_KEY");
        if (env != nullptr && *env != '\0') {
            api_key = env;
        } else {
            std::fprintf(stderr,
                "budyk suggest-rules: --ai requires --api-key or "
                "ANTHROPIC_API_KEY env var\n");
            return 1;
        }
    }

    const uint64_t window_ns = parse_window_ns(window_arg);
    if (window_ns == 0) {
        std::fprintf(stderr,
            "budyk suggest-rules: invalid --window '%s' "
            "(expected <N>{s,m,h,d}, max ~1y)\n", window_arg);
        return 1;
    }

    budyk::Config cfg;
    std::string cfg_err;
    if (budyk::config_load(config_path, &cfg, &cfg_err) != 0) {
        std::fprintf(stderr,
            "budyk suggest-rules: failed to load config '%s': %s\n", config_path,
            cfg_err.c_str());
        return 1;
    }

    // What capability mode (FreeBSD) leaves this command: the output,
    // and the data_dir's descriptor, which reads the rings in it and
    // writes nothing. Without --ai it enters now, before the rings are
    // read; with --ai once the LLM's reply is in, before it is checked
    // (curl is a program, and a request a connection: neither is made
    // in capability mode).
    OutputTarget out;
    if (output_path != nullptr) {
        if (const int rc = open_output(output_path, &out); rc != 0) {
            std::fprintf(stderr, "budyk suggest-rules: open '%s': %s\n", output_path,
                         std::strerror(-rc));
            return 1;
        }
    }
    const int dfd = ::open(cfg.data_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) {
        std::fprintf(stderr,
            "budyk suggest-rules: cannot read '%s': %s (the rings are made by `budyk serve`, "
            "in the data_dir of '%s')\n", cfg.data_dir, std::strerror(errno), config_path);
        return 1;
    }
    struct DirClose {
        int fd;
        ~DirClose() { ::close(fd); }
    } dfd_close{dfd};
    const auto sandbox = [] (int rc) {
        if (rc != 0) {
            std::fprintf(stderr, "budyk suggest-rules: cannot enter capability mode: %s\n",
                         std::strerror(-rc));
        }
        return rc == 0;
    };
    if (!sandbox(budyk::sandbox_limit_dir(dfd, false)) || !sandbox(budyk::sandbox_limit_stdio())) {
        return 1;
    }
    if (!ai && !sandbox(budyk::sandbox_enter())) return 1;

    // The L2 and L1 rings (spec §3.7.1: Tier 2 / Tier 3): the L1 ring has
    // a record each L1 interval whatever ran (raw, or folded from a finer
    // level), the L2 ring one each L2 interval while L2 or finer ran. The
    // L3 ring alone, read before, holds only what was collected while a
    // dashboard was open: in adaptive mode, often nothing at all.
    const uint32_t record_size = static_cast<uint32_t>(budyk::record_size_for_sample());
    constexpr uint64_t kMiB = 1024 * 1024;
    // A ring that cannot be read is said so, with why: "cannot read"
    // alone, and "run `budyk serve` first", was all an admin got for
    // rings the service user owns, while the daemon had collected for weeks.
    uint64_t in_rings = 0;                 // records in the rings, in the window or not
    auto load = [&](const char* file, uint8_t tier, int max_mb, std::vector<budyk::Sample>* got) {
        const std::string path = std::string(cfg.data_dir) + "/" + file;
        uint64_t cap = (static_cast<uint64_t>(max_mb) * kMiB) / record_size;
        if (cap == 0) cap = 1;
        std::string why;
        const int rc = load_samples_for_suggest(dfd, file, tier, record_size, cap,
                                                window_ns, got, &why, &in_rings);
        if (rc != 0) {
            std::fprintf(stderr, "budyk suggest-rules: cannot read '%s': %s\n",
                         path.c_str(), why.c_str());
        }
        return rc;
    };
    std::vector<budyk::Sample> l2, l1;
    const int rc2 = load("tier2.ring", 2, cfg.tier2_max_mb, &l2);
    const int rc1 = load("tier3.ring", 3, cfg.tier3_max_mb, &l1);
    if (rc2 != 0 && rc1 != 0) {
        std::fprintf(stderr,
            "budyk suggest-rules: no history to read (the rings are made by `budyk serve`, "
            "with the sizes in '%s')\n", config_path);
        return 1;
    }
    // Each stretch once, at the finer level.
    const uint64_t l1_ns = static_cast<uint64_t>(cfg.scheduler.l1_interval_sec) * uint64_t{1000000000};
    const std::vector<budyk::Sample> samples = budyk::merge_l2_l1(std::move(l2), l1, l1_ns);
    l1 = {};
    // Nothing in the window is nothing to suggest from: --ai sent "no
    // samples available" (a paid request) and wrote the rules it got back
    // as "Generated from 0 samples"; Tier A wrote a header alone over
    // --output. Said so, exit 1, before any request or write.
    if (samples.empty()) {
        std::fprintf(stderr,
            "budyk suggest-rules: no samples in the last %s (the rings hold %zu older "
            "records); nothing written\n", window_arg, static_cast<size_t>(in_rings));
        return 1;
    }
    // Each sample weighs the time it stands for: an L2 stretch (30 s
    // records) counted ten times what the same time at L1 did.
    const std::vector<double> weights = budyk::sample_weights(samples.data(), samples.size(), l1_ns);

    // Each disk's busy percentage over the window (spec §3.7.1), from the
    // per-disk history; without it, why, in the file.
    const uint64_t l2_ns = static_cast<uint64_t>(cfg.scheduler.l2_interval_sec) * uint64_t{1000000000};
    std::vector<budyk::DiskBusy> disks;
    size_t      disk_ticks = 0;
    std::string disk_note;
    load_disk_history(cfg, dfd, window_ns, l2_ns, l1_ns, &disks, &disk_ticks, &disk_note);

    // The check engine as `budyk serve` sets its own up from this config:
    // exec on or off, its allowlist, the limits, the level names. A reply
    // that called exec() passed a check with exec on, and the daemon
    // (exec off) refused the file: "exec is disabled", rules=0.
    budyk::CheckOptions check;
    check.enable_exec = cfg.rules_enable_exec;
    check.exec_allow  = cfg.rules_exec_allow;
    check.instruction_limit = static_cast<uint64_t>(cfg.rules_instruction_limit);
    check.memory_bytes      = static_cast<size_t>(cfg.rules_memory_mb) << 20;
    for (const auto& lv : cfg.scheduler.custom_levels) check.level_names.push_back(lv.name);

    std::string doc;
    if (ai) {
#ifdef BUDYK_LLM_ENABLED
        const std::string summary = build_llm_summary(samples.data(), samples.size(),
                                                      weights.data(), disks);
        std::string why, body;
        if (llm_request_cancellable(api_key, summary, &body, &why) != 0) {
            std::fprintf(stderr, "budyk suggest-rules: LLM call failed: %s\n", why.c_str());
            return 1;
        }
        // The reply is in: what reads it, from here on, in capability mode.
        if (!sandbox(budyk::sandbox_enter())) return 1;
        if (budyk::llm_rules_from_reply(body, &doc, &why) != 0) {
            std::fprintf(stderr, "budyk suggest-rules: LLM call failed: %s\n", why.c_str());
            return 1;
        }
        // A control byte in the reply: a NUL in a `--` comment hid the
        // code after it from the check (which read a C string) while
        // Lua's lexer skipped it and loaded that code.
        if (const size_t at = budyk::suggestion_control_byte(doc); at != std::string::npos) {
            std::fprintf(stderr,
                "budyk suggest-rules: the LLM's reply holds a control byte (0x%02x at offset "
                "%zu); nothing written\n", static_cast<unsigned char>(doc[at]), at);
            return 1;
        }
        // Spec §3.7.1 step 6: the reply is checked before it is written.
        // A cut-off or malformed one was written out, and exit 0.
        const int n = budyk::check_suggested_rules(doc, &why, &check);
        if (n <= 0) {
            std::fprintf(stderr,
                "budyk suggest-rules: the LLM's reply is not a rules file budyk loads (%s); "
                "nothing written\n", n == 0 ? "no watch() rule in it" : why.c_str());
            return 1;
        }
        if (budyk::suggestion_names_exec(doc)) {
            std::fprintf(stderr,
                "budyk suggest-rules: note: the suggestion calls exec(): read what it "
                "would run before you use it\n");
        }
        // Prefix the doc with a header so the user knows it's Tier B.
        doc = "-- AI-suggested rules (Tier B, LLM-generated). Review before using.\n"
              "-- Generated from " + std::to_string(samples.size()) +
              " samples in window " + window_arg + ".\n\n" + doc;
#endif // BUDYK_LLM_ENABLED: --ai was refused above
    } else {
        doc = budyk::suggest_rules_for_samples(samples.data(), samples.size(), weights.data());
        if (disks.empty()) {
            doc += "-- No per-disk rules: " + disk_note + ".\n";
        } else {
            doc += budyk::suggest_rules_for_disks(disks, disk_ticks,
                                                  static_cast<double>(cfg.scheduler.l2_interval_sec));
        }
        // The templates' own output, checked as the daemon would load it:
        // a comment in a condition once made every such file fail to load.
        std::string why;
        if (budyk::check_suggested_rules(doc, &why, &check) < 0) {
            std::fprintf(stderr,
                "budyk suggest-rules: the suggested rules do not load (%s); nothing written\n",
                why.c_str());
            return 1;
        }
    }

    if (output_path != nullptr) {
        // A write that fails (a full disk) is said so: it reported the
        // bytes written and exit 0.
        bool opened = false;
        if (const int rc = write_output(&out, doc, &opened); rc != 0) {
            std::fprintf(stderr, "budyk suggest-rules: %s '%s': %s\n",
                         opened ? "writing" : "open", output_path, std::strerror(-rc));
            return 1;
        }
        std::fprintf(stderr,
            "budyk suggest-rules: wrote %zu bytes to %s "
            "(%zu samples in window %s)\n",
            doc.size(), output_path, samples.size(), window_arg);
    } else if (std::fwrite(doc.data(), 1, doc.size(), stdout) != doc.size() ||
               std::fflush(stdout) != 0) {
        std::fprintf(stderr, "budyk suggest-rules: writing the standard output: %s\n",
                     std::strerror(errno));
        return 1;
    }
    return 0;
}

// Watch one or more file paths for content / metadata changes and
// print events as they arrive. Useful for one-shot diagnostic, for
// example "is something silently touching /etc/sudoers?".
//
//   budyk watch-files [--timeout MS] <path> [<path>...]
//
// Default timeout is 30s; pass --timeout -1 to block indefinitely.
// Every change in that time is printed as it comes (it was the first
// batch alone), and a path not there yet as it is made. Exits 0 when the
// timeout is up or SIGTERM / SIGINT arrives.
namespace {
volatile sig_atomic_t g_watch_stop = 0;
void watch_files_stop(int) { g_watch_stop = 1; }
} // namespace

int cmd_watch_files(int argc, char* argv[]) {
    int                       timeout_ms = 30000;
    std::vector<std::string>  paths;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            long ms = 0;
            if (!parse_int_full(argv[++i], -1, INT_MAX, &ms)) {
                std::fprintf(stderr,
                    "budyk watch-files: --timeout wants milliseconds "
                    "(-1 for none), got '%s'\n", argv[i]);
                return 1;
            }
            timeout_ms = static_cast<int>(ms);
        } else if (std::strcmp(argv[i], "--timeout") == 0) {
            std::fprintf(stderr, "budyk watch-files: --timeout needs a value (milliseconds)\n");
            return 1;
        } else if (argv[i][0] == '-') {
            std::fprintf(stderr,
                "budyk watch-files: unknown arg '%s'\n", argv[i]);
            return 1;
        } else {
            paths.emplace_back(argv[i]);
        }
    }
    if (paths.empty()) {
        std::fprintf(stderr,
            "usage: budyk watch-files [--timeout MS] <path> [<path>...]\n");
        return 1;
    }

    budyk::FileWatcher fw;
    if (const int rc = fw.init(); rc != 0) {
        std::fprintf(stderr,
            "budyk watch-files: the file watcher cannot start: %s\n", std::strerror(-rc));
        return 1;
    }
    for (const auto& p : paths) {
        const int rc = fw.add(p);
        if (rc < 0) {
            std::fprintf(stderr,
                "budyk watch-files: cannot watch '%s': %s\n",
                p.c_str(), std::strerror(-rc));
        } else if (rc == 0) {
            // Not there yet: watched as the daemon's security.file_watch
            // watches it, and reported as created once it exists. It was
            // "none of the paths can be watched" alone, yet watched next
            // to a path that existed.
            std::fprintf(stderr,
                "budyk watch-files: '%s' does not exist yet: reported as created when it does\n",
                p.c_str());
        }
    }
    // Nothing to watch is a failure: it said "watching 0 file(s)", waited
    // out the timeout (for ever with -1) and exited 0.
    if (fw.count() + fw.pending() == 0) {
        std::fprintf(stderr, "budyk watch-files: none of the paths can be watched\n");
        return 1;
    }
    std::printf("watching %zu file(s)", static_cast<std::size_t>(fw.count()));
    if (fw.pending() > 0) {
        std::printf(", %zu not there yet", static_cast<std::size_t>(fw.pending()));
    }
    std::printf("; timeout=%dms\n", timeout_ms);
    std::fflush(stdout);   // piped (`| tee log`), it waited for the exit

    // SIGINT / SIGTERM end the wait (poll() returns EINTR), exit 0.
    struct sigaction sa{};
    sa.sa_handler = watch_files_stop;
    sigemptyset(&sa.sa_mask);
    ::sigaction(SIGINT, &sa, nullptr);
    ::sigaction(SIGTERM, &sa, nullptr);

    struct timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    const long long start_ms = static_cast<long long>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
    size_t seen = 0;
    while (g_watch_stop == 0) {
        int wait_ms = -1;
        if (timeout_ms >= 0) {
            ::clock_gettime(CLOCK_MONOTONIC, &ts);
            const long long now_ms = static_cast<long long>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
            const long long left   = start_ms + timeout_ms - now_ms;
            if (left <= 0) break;
            wait_ms = static_cast<int>(left);
        }
        std::vector<budyk::FileChangeEvent> events;
        const int n = fw.poll(wait_ms, &events);
        if (n == -EINTR) continue;   // a signal: g_watch_stop says which
        if (n < 0) {
            std::fprintf(stderr,
                "budyk watch-files: poll failed: %s\n", std::strerror(-n));
            return 1;
        }
        for (const auto& ev : events) {
            const char* kind =
                ev.kind == budyk::FileChangeKind::Deleted  ? "deleted"  :
                ev.kind == budyk::FileChangeKind::Created  ? "created"  :
                                                             "modified";
            std::printf("%-8s  %s\n", kind, ev.path.c_str());
        }
        std::fflush(stdout);
        seen += events.size();
    }
    if (seen == 0) std::printf("(no events within timeout)\n");
    return 0;
}

int cmd_tui(int argc, char* argv[]) {
        const char* host = nullptr;
        int         port = 0;
        for (int i = 2; i < argc; ++i) {
            if (std::strcmp(argv[i], "--host") == 0 && i + 1 < argc) {
                host = argv[++i];
            } else if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
                long p = 0;
                if (!parse_int_full(argv[++i], 1, 65535, &p)) {
                    std::fprintf(stderr,
                        "budyk tui: --port wants a number from 1 to 65535, got '%s'\n",
                        argv[i]);
                    return 1;
                }
                port = static_cast<int>(p);
            } else if (std::strcmp(argv[i], "--host") == 0 || std::strcmp(argv[i], "--port") == 0) {
                std::fprintf(stderr, "budyk tui: %s needs a value\n", argv[i]);
                return 1;
            } else {
                std::fprintf(stderr, "budyk tui: unknown arg '%s'\n", argv[i]);
                return 1;
            }
        }
        // Asked only if the daemon answers 401 (web.auth.enabled).
        return tui_run(host, port, [] {
            return read_password("budyk password: ");
        }) == 0 ? 0 : 1;
}

} // namespace budyk
