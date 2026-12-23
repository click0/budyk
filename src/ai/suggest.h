// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "ai/baseline.h"
#include "core/sample.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace budyk {

/// Tier A rule suggestions — turn MetricBaseline statistics into Lua
/// `watch()` calls (spec §3.7.1 step 3). Arithmetic + templates, no
/// ML, no network.
///
/// Per-metric generators return either an empty string (no rule
/// warranted — insufficient data, or metric never active), a complete
/// Lua snippet with rationale comments, or a comment alone when the
/// template's threshold lands inside what the host does every day (a
/// CPU p99 at or above the 95 % cap, swap at 96 %, memory under the 5 %
/// floor): such a rule held all the time, and was written.
std::string suggest_rule_cpu_total_percent       (const MetricBaseline& b);
std::string suggest_rule_mem_available_percent   (const MetricBaseline& b);
std::string suggest_rule_swap_used_percent       (const MetricBaseline& b);
std::string suggest_rule_load_1m                 (const MetricBaseline& b, double cpu_count);
std::string suggest_rule_disk_read_bytes_per_sec (const MetricBaseline& b);
std::string suggest_rule_disk_write_bytes_per_sec(const MetricBaseline& b);
std::string suggest_rule_net_rx_bytes_per_sec    (const MetricBaseline& b);
std::string suggest_rule_net_tx_bytes_per_sec    (const MetricBaseline& b);

/// The busy percentage spec §3.7.1 names for a disk's sustained
/// episodes: the threshold of compute_disk_busy() and of the rules.
constexpr double kDiskBusyThreshold = 90.0;

/// At most this many disks get a rule, the busiest (p99, then max); the
/// rest are named in a comment.
constexpr size_t kMaxDiskRules = 32;

/// A rule for one disk (spec §3.7.1): busy above kDiskBusyThreshold for
/// longer than the longest stretch the history has, in ticks of `l2_s`
/// seconds (the lists are read at L2 and L3; L1's `standard` set reads
/// none, and the rule skips those ticks), at least 10 ticks. Empty for a
/// disk never busy (max under 1 %); a comment alone for one above the
/// threshold at p95 or for over 6 hours at a stretch: it runs that way.
std::string suggest_rule_disk_busy(const DiskBusy& d, double l2_s);

/// The per-disk section of suggested-rules.lua: a header naming the
/// ticks read and each warranted rule (suggest_rule_disk_busy()), the
/// busiest kMaxDiskRules disks. Empty for no disk.
std::string suggest_rules_for_disks(const std::vector<DiskBusy>& disks, size_t ticks,
                                    double l2_s);

/// Extracts baselines from a Sample array and returns the full
/// suggested-rules.lua document (header + each warranted rule). With
/// `weights` (`n` of them, sample_weights()) the statistics weigh each
/// sample by the time it stands for.
std::string suggest_rules_for_samples(const Sample* s, size_t n, const double* weights = nullptr);

/// One piece of suggested-rules.lua, as the dashboard offers it (spec
/// §3.7.2: each to accept or reject): a rule with the comments that say
/// why, or comments alone (no rule warranted, a section's header).
struct Suggestion {
    std::string about;          ///< what it is about: `cpu.total_percent`, `disk sda`; empty for a header
    std::string text;           ///< the Lua, ending in a blank line
    bool        rule = false;   ///< it holds a watch() call
};

/// The rules and comments of suggest_rules_for_samples() after its
/// header, one each, in the same order (a metric with no data has none).
std::vector<Suggestion> suggestions_for_samples(const Sample* s, size_t n,
                                                const double* weights = nullptr);

/// The pieces of suggest_rules_for_disks(), in the same order: its
/// header, each disk's rule or comment, the disks left out. Empty for
/// no disk.
std::vector<Suggestion> suggestions_for_disks(const std::vector<DiskBusy>& disks, size_t ticks,
                                              double l2_s);

/// The text of `items`, one after the other: the document they are
/// pieces of, past its header.
std::string suggestions_text(const std::vector<Suggestion>& items);

/// `budyk suggest-rules --json`, what the dashboard reads: `{"window":`
/// the window as given, `"samples":` how many were read, `"header":`
/// the document's header, `"items":[{"about","rule","text"}...]}`. Every
/// string made valid UTF-8 (json_escape): a disk is named as the kernel
/// names it.
std::string suggestions_json(const std::string& window, size_t samples,
                             const std::string& header,
                             const std::vector<Suggestion>& items);

/// The header suggest_rules_for_samples() starts with, for `n` samples.
std::string suggestions_header(size_t n);

/// A suggest-rules window, `<N>{s,m,h,d}` up to a year, in ns; 0 when
/// it is not one (`--window`, the dashboard's `window=`).
uint64_t suggest_window_ns(const char* s);

/// What the check engine is set up with: what `budyk serve` reads from
/// the config (serve.cpp's init_engine). Without one the check ran with
/// exec() on, no allowlist, the default limits and the built-in levels
/// alone, so a reply that called exec() passed and then failed to load
/// in a daemon with exec off ("exec is disabled ... rules=0").
struct CheckOptions {
    bool                     enable_exec       = true;
    std::vector<std::string> exec_allow;                     ///< empty: any
    uint64_t                 instruction_limit = 0;          ///< 0: the engine's default
    size_t                   memory_bytes      = 0;          ///< 0: the engine's default
    std::vector<std::string> level_names = {"L1", "L2", "L3"};
};

/// Loads `lua` as `budyk serve` loads a rules file, in a scratch engine
/// (the rules sandbox and its limits, from `opt` when given), and
/// returns how many watch() rules it registers, or -1 with the Lua error
/// in `error` (spec §3.7.1: a suggestion is checked before it is
/// written). exec() may be named in an action: while a file loads it
/// runs nothing. freeze() stays off: a call to it while the file loads
/// would stop the process. The text is loaded whole: a NUL byte in it
/// is Lua's error, not the end of what is checked.
int check_suggested_rules(const std::string& lua, std::string* error,
                          const CheckOptions* opt = nullptr);

/// The offset of the first byte of `doc` that is a control character
/// other than tab, LF and CR, or std::string::npos. A reply with one is
/// refused: a NUL in a `--` comment hid the code after it from the check
/// (the check read a C string) while Lua's lexer skipped it and loaded
/// that code; what else such a byte does to a text is anyone's guess.
size_t suggestion_control_byte(const std::string& doc);

/// True when `doc` names `exec` as a token (not part of a longer name:
/// `execute`, `my_exec`), whatever follows it: `exec(`, `exec {`,
/// `exec "..."`, `exec[[...]]`, `local run = exec`. The note that a
/// suggestion calls exec() matched `exec(` and `exec (` alone.
bool suggestion_names_exec(const std::string& doc);

/// The samples suggest-rules reads (spec §3.7.1: Tier 2 and Tier 3): the
/// L2 ring's records and the L1 ring's, oldest first, each stretch once.
/// A folded L1 record (`Sample::folded`) whose window, the `l1_ns` up to
/// its timestamp, has an L2 record is left out, as `TierManager::query_all`
/// does; a raw one is kept, the tick after an L2 stretch too (its window
/// ends that stretch, and no other record has it). `l2` is moved into
/// the result (a year's rings were held three times over).
std::vector<Sample> merge_l2_l1(std::vector<Sample> l2, const std::vector<Sample>& l1,
                                uint64_t l1_ns);

} // namespace budyk
