// SPDX-License-Identifier: BSD-3-Clause
#include "daemon/zpool_reader.h"

#include "core/clock.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace budyk {

const char* const kZpoolListColumns    = "name,size,allocated,free,fragmentation,health";
const char* const kZpoolVdevProperties =
    "state,asize,allocated,numchildren,parent,guid,read_errors,write_errors,checksum_errors,"
    "read_bytes,write_bytes,read_ops,write_ops";
const char* const kZfsListColumns      = "name,type,used,available,referenced,usedbysnapshots,quota";

namespace {

constexpr uint64_t kSec       = 1000000000ULL;
constexpr size_t   kMaxOutput = 4 * 1024 * 1024;   // some 5000 vdevs
constexpr size_t   kMaxPools  = BUDYK_MAX_COUNTED;
constexpr size_t   kMaxVdevs  = 16384;             // of one pool
constexpr size_t   kMaxZfsOutput   = 16 * 1024 * 1024;   // some 100 000 datasets
constexpr uint64_t kDatasetsRetryS = 600;                // after a zfs list that took too long

bool is_digit(char c) { return c >= '0' && c <= '9'; }

// A whole number in decimal, nothing else; false past 2^64.
bool number(const std::string& s, uint64_t* out) {
    if (s.empty() || s.size() > 20) return false;
    uint64_t v = 0;
    for (const char c : s) {
        if (!is_digit(c)) return false;
        const auto d = static_cast<uint64_t>(c - '0');
        if (v > (UINT64_MAX - d) / 10) return false;
        v = v * 10 + d;
    }
    *out = v;
    return true;
}

template <size_t N>
void copy(char (&out)[N], const std::string& s) {
    const size_t n = std::min(s.size(), N - 1);
    std::memcpy(out, s.data(), n);
    out[n] = '\0';
}

// Each line of `text` without its end; a last one cut short by the output
// limit too.
template <typename F>
void each_line(const std::string& text, const F& f) {
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        f(text.substr(at, end - at));
        at = end + 1;
    }
}

// The columns of a line, between tabs: true when there are N of them.
template <size_t N>
bool columns(const std::string& line, std::string (&f)[N]) {
    size_t n = 0, at = 0;
    for (;;) {
        const size_t tab = line.find('\t', at);
        if (n < N) f[n] = line.substr(at, tab == std::string::npos ? tab : tab - at);
        ++n;
        if (tab == std::string::npos) return n == N;
        at = tab + 1;
    }
}

// A name that a struct's field of `room` bytes holds whole: some bytes,
// none of them NUL.
bool fits(const std::string& name, size_t room) {
    return !name.empty() && name.size() < room && name.find('\0') == std::string::npos;
}

// Sorted by name, one name once.
template <typename T>
void by_name(std::vector<T>* v) {
    std::stable_sort(v->begin(), v->end(),
                     [](const T& a, const T& b) { return std::strcmp(a.name, b.name) < 0; });
    v->erase(std::unique(v->begin(), v->end(),
                         [](const T& a, const T& b) { return std::strcmp(a.name, b.name) == 0; }),
             v->end());
}

// What a run that told nothing said, with its exit status.
std::string said_of(const ProgramOutput& o) {
    std::string said = first_program_words(o.err);
    if (said.empty()) said = first_program_words(o.out);
    return (said.empty() ? "it said nothing" : said) + " (exit status " +
           std::to_string(o.res.exit_status) + ")";
}

// vdev_state_t (sys/fs/zfs.h), in the words zpool status has for them.
const char* state_name(uint64_t state) {
    switch (state) {
        case 1:             // CLOSED
        case 2:  return "OFFLINE";
        case 3:  return "REMOVED";
        case 4:  return "UNAVAIL";
        case 5:  return "FAULTED";
        case 6:  return "DEGRADED";
        case 7:  return "ONLINE";
        default: return "UNKNOWN";
    }
}

// A vdev's name as its children's `parent` has it, which is the kernel's:
// "raidz1-0" is its "raidz-0", "draid2:4d:11c:1s-0" its "draid-0".
std::string kernel_name(const std::string& name) {
    const size_t dash = name.rfind('-');
    if (dash == std::string::npos) return name;
    size_t type = 0;
    while (type < dash && name[type] >= 'a' && name[type] <= 'z') ++type;
    return name.substr(0, type) + name.substr(dash);
}

// `pool/vdev` as budyk_vdev_c::name holds it: a path too long keeps its
// end, which tells two files of one directory apart.
std::string full_name(const std::string& pool, const std::string& vdev) {
    constexpr size_t kRoom = sizeof(budyk_vdev_c::name) - 1;
    const size_t head = pool.size() + 1;
    if (head + vdev.size() <= kRoom || head + 16 > kRoom) return pool + "/" + vdev;
    return pool + "/..." + vdev.substr(vdev.size() - (kRoom - head - 3));
}

} // namespace

std::vector<budyk_zpool_c> zpool_parse_list(const std::string& text) {
    std::vector<budyk_zpool_c> pools;
    each_line(text, [&](const std::string& line) {
        std::string f[6];
        // A pool's name begins with a letter; its state is in capitals.
        const auto upper = [](char c) { return (c >= 'A' && c <= 'Z') || c == '_'; };
        if (!columns(line, f) || !fits(f[0], sizeof(budyk_zpool_c::name)) || f[5].empty() ||
            !std::all_of(f[5].begin(), f[5].end(), upper) || pools.size() >= kMaxPools) {
            return;
        }
        budyk_zpool_c p{};
        copy(p.name, f[0]);
        copy(p.state, f[5]);
        if (number(f[1], &p.size) && number(f[2], &p.allocated) && number(f[3], &p.free) &&
            p.size > 0 && p.allocated <= p.size) {
            p.found |= BUDYK_ZPOOL_SPACE;
        } else {
            p.size = p.allocated = p.free = 0;
        }
        if (!f[4].empty() && f[4].back() == '%') f[4].pop_back();
        uint64_t frag = 0;
        if (number(f[4], &frag) && frag <= 100) {
            p.fragmentation_percent = static_cast<double>(frag);
            p.found |= BUDYK_ZPOOL_FRAG;
        }
        pools.push_back(p);
    });
    by_name(&pools);
    return pools;
}

std::vector<budyk_dataset_space_c> zfs_parse_list(const std::string& text) {
    std::vector<budyk_dataset_space_c> all;
    each_line(text, [&](const std::string& line) {
        std::string f[7];
        if (!columns(line, f) || !fits(f[0], sizeof(budyk_dataset_space_c::name))) return;
        budyk_dataset_space_c d{};
        copy(d.name, f[0]);
        d.volume = f[1] == "volume" ? 1 : 0;
        if ((d.volume == 0 && f[1] != "filesystem") || !number(f[2], &d.used) ||
            !number(f[3], &d.available) || !number(f[4], &d.referenced)) {
            return;
        }
        // "-": a pool too old to break `used` down, a volume's quota.
        if (!number(f[5], &d.used_by_snapshots)) d.used_by_snapshots = 0;
        if (!number(f[6], &d.quota)) d.quota = 0;
        all.push_back(d);
    });
    by_name(&all);
    return all;
}

std::vector<ZpoolVdev> zpool_parse_vdevs(const std::string& pool, const std::string& text) {
    enum : uint32_t { kState = 1, kChildren = 2, kGuid = 4, kNeeded = 7 };
    struct Row {
        std::string name, parent;
        ZpoolVdev   x;
        uint64_t    children = 0;
        uint32_t    seen = 0;
    };
    std::vector<Row> rows;
    std::string first;           // the property each vdev begins with
    each_line(text, [&](const std::string& line) {
        // name, property, value: the last two hold no tab, a name (a
        // file's path) might.
        const size_t t2 = line.rfind('\t');
        if (t2 == std::string::npos || t2 == 0) return;
        const size_t t1 = line.rfind('\t', t2 - 1);
        if (t1 == std::string::npos || t1 == 0) return;
        const std::string name = line.substr(0, t1), prop = line.substr(t1 + 1, t2 - t1 - 1),
                          value = line.substr(t2 + 1);
        if (first.empty()) first = prop;
        // Two vdevs one after the other may have one name ("replacing-0"
        // in each of two mirrors).
        if (rows.empty() || rows.back().name != name || prop == first) {
            if (rows.size() >= kMaxVdevs) { return; }
            rows.emplace_back();
            rows.back().name = name;
        }
        Row& r = rows.back();
        uint64_t v = 0;
        if (prop == "parent") { r.parent = value; return; }
        if (!number(value, &v)) return;
        budyk_vdev_c& d = r.x.v;
        if      (prop == "state")           { copy(d.state, state_name(v)); r.seen |= kState; }
        else if (prop == "numchildren")     { r.children = v; r.seen |= kChildren; }
        else if (prop == "guid")            { r.x.guid = v; r.seen |= kGuid; }
        else if (prop == "asize")           d.size = v;
        else if (prop == "allocated")       d.allocated = v;
        else if (prop == "read_errors")     d.read_errors = v;
        else if (prop == "write_errors")    d.write_errors = v;
        else if (prop == "checksum_errors") d.checksum_errors = v;
        else if (prop == "read_bytes")      r.x.c[0] = v;
        else if (prop == "write_bytes")     r.x.c[1] = v;
        else if (prop == "read_ops")        r.x.c[2] = v;
        else if (prop == "write_ops")       r.x.c[3] = v;
    });

    std::vector<ZpoolVdev> out;
    struct Open { std::string name; int at; };
    std::vector<Open> open;      // the vdevs the next row may be in, the outermost first
    std::unordered_set<uint64_t> guids;
    for (Row& r : rows) {
        if ((r.seen & kNeeded) != kNeeded || r.name == "root-0") continue;
        if (!guids.insert(r.x.guid).second) continue;
        // The kernel cuts a pool's name to 63 bytes there.
        const bool top = r.parent.empty() || r.parent == pool ||
                         (r.parent.size() >= 63 && pool.compare(0, r.parent.size(), r.parent) == 0);
        budyk_vdev_c& d = r.x.v;
        if (top) {
            open.clear();
        } else {
            size_t k = open.size();
            while (k > 0 && open[k - 1].name != r.parent) --k;
            // A vdev with no properties of its own (a disk being replaced
            // and its replacement are in one) is not listed: those in it
            // are in the outermost.
            if (k > 0) open.resize(k);
            else if (!open.empty()) open.resize(1);
        }
        if (!open.empty()) {
            r.x.parent = open.back().at;
            d.depth    = out[static_cast<size_t>(r.x.parent)].v.depth + 1;
        }
        d.leaf = r.children == 0 ? 1 : 0;
        if (d.leaf == 0) for (uint64_t& c : r.x.c) c = 0;
        // Only one the pool stripes over allocates space.
        if (d.depth != 0) d.allocated = 0;
        r.x.virtual_spare = d.leaf != 0 && r.name.size() > 5 && r.name.compare(0, 5, "draid") == 0 &&
                            is_digit(r.name[5]);
        copy(d.name, full_name(pool, r.name));
        if (d.leaf == 0) open.push_back({kernel_name(r.name), static_cast<int>(out.size())});
        out.push_back(r.x);
    }
    return out;
}

void zpool_vdev_rates(const std::vector<ZpoolVdev>& prev, uint64_t dt_ns,
                      std::vector<ZpoolVdev>* vdevs, budyk_zpool_c* p) {
    std::unordered_map<uint64_t, const ZpoolVdev*> before;
    for (const ZpoolVdev& x : prev) before.emplace(x.guid, &x);
    const double s = static_cast<double>(dt_ns) / static_cast<double>(kSec);

    p->found |= BUDYK_ZPOOL_VDEVS;
    p->disks = p->disks_unhealthy = 0;
    p->errors = 0;
    double pool[4] = {0, 0, 0, 0};
    std::vector<double> rate(vdevs->size() * 4, 0.0);
    // From the last to the first: a vdev's own come after it.
    for (size_t i = vdevs->size(); i-- > 0;) {
        ZpoolVdev& x = (*vdevs)[i];
        double* r = &rate[i * 4];
        if (x.v.leaf != 0) {
            const auto it = before.find(x.guid);
            // A pool imported anew counts from 0 again: every counter is
            // then in doubt, not the ones that went back alone.
            bool back = it == before.end() || dt_ns == 0;
            for (int k = 0; !back && k < 4; ++k) back = x.c[k] < it->second->c[k];
            for (int k = 0; !back && k < 4; ++k) {
                r[k] = static_cast<double>(x.c[k] - it->second->c[k]) / s;
            }
            if (!x.virtual_spare) {
                ++p->disks;
                if (std::strcmp(x.v.state, "ONLINE") != 0) ++p->disks_unhealthy;
            }
        }
        const auto whole = [](double v) {
            return v >= 18446744073709549568.0 ? UINT64_MAX : static_cast<uint64_t>(std::round(v));
        };
        x.v.read_bytes_per_sec  = whole(r[0]);
        x.v.write_bytes_per_sec = whole(r[1]);
        x.v.reads_per_sec       = r[2];
        x.v.writes_per_sec      = r[3];
        for (const uint64_t e : {x.v.read_errors, x.v.write_errors, x.v.checksum_errors}) {
            p->errors = e > UINT64_MAX - p->errors ? UINT64_MAX : p->errors + e;
        }
        if (!x.virtual_spare) {
            double* to = x.parent >= 0 ? &rate[static_cast<size_t>(x.parent) * 4] : pool;
            for (int k = 0; k < 4; ++k) to[k] += r[k];
        }
        if (i == 0) {
            p->read_bytes_per_sec  = whole(pool[0]);
            p->write_bytes_per_sec = whole(pool[1]);
            p->reads_per_sec       = pool[2];
            p->writes_per_sec      = pool[3];
        }
    }
}

void zpool_totals_add(ZpoolStats* t, const budyk_zpool_c& p) {
    ++t->count;
    t->max_used_percent          = std::max(t->max_used_percent, budyk_zpool_used_percent(&p));
    t->max_fragmentation_percent = std::max(t->max_fragmentation_percent, p.fragmentation_percent);
    t->size                += p.size;
    t->allocated           += p.allocated;
    t->free                += p.free;
    t->disks               += p.disks;
    t->disks_unhealthy     += p.disks_unhealthy;
    t->read_bytes_per_sec  += p.read_bytes_per_sec;
    t->write_bytes_per_sec += p.write_bytes_per_sec;
    t->reads_per_sec       += p.reads_per_sec;
    t->writes_per_sec      += p.writes_per_sec;
    t->errors              += p.errors;
}

void zfs_totals_add(ZpoolStats* t, const budyk_dataset_space_c& d) {
    ++t->dataset_count;
    t->max_dataset_used_percent = std::max(t->max_dataset_used_percent, budyk_dataset_used_percent(&d));
    t->used_by_snapshots       += d.used_by_snapshots;
}

class ZpoolReader::Job : public ProgramReader::Job {
public:
    Job(std::string zpool, std::string zfs, int timeout_s)
        : program_(std::move(zpool)), zfs_(std::move(zfs)), timeout_s_(timeout_s) {}

    ProgramReader::Outcome run(const std::atomic<bool>& cancel, bool resumed) override;
    void publish() override {
        totals = read_totals_;
        pools  = std::move(read_pools_);
        vdevs  = std::move(read_vdevs_);
        spaces = std::move(read_spaces_);
    }

    // The reading, under the reader's lock.
    ZpoolStats                 totals{};
    std::vector<budyk_zpool_c> pools;
    std::vector<budyk_vdev_c>  vdevs;
    std::vector<budyk_dataset_space_c> spaces;

private:
    struct Counted {
        std::vector<ZpoolVdev> vdevs;
        uint64_t               at_ns = 0;
    };

    std::string read_datasets(const std::atomic<bool>& cancel, uint64_t begun, bool* cancelled);

    const std::string program_;
    const std::string zfs_;          // empty: no datasets
    const int         timeout_s_;
    // The run's.
    ZpoolStats                 read_totals_{};
    std::vector<budyk_zpool_c> read_pools_;
    std::vector<budyk_vdev_c>  read_vdevs_;
    std::vector<budyk_dataset_space_c> read_spaces_;
    uint64_t                   datasets_after_ns_ = 0;   // no zfs list before this
    std::string                datasets_slow_;           // and why
    std::map<std::string, Counted> prev_;   // each pool's vdevs, as last read
};

// The datasets, into read_spaces_ and the totals: what there is to say of
// it, "" for nothing.
std::string ZpoolReader::Job::read_datasets(const std::atomic<bool>& cancel, uint64_t begun,
                                            bool* cancelled) {
    const uint64_t now = now_monotonic_ns();
    if (now < datasets_after_ns_) return datasets_slow_;
    const std::string none = "no datasets' space: " + zfs_ + ": ";
    const int left = std::max(1, timeout_s_ - static_cast<int>((now - begun) / kSec));
    const char* const list[] = {zfs_.c_str(), "list", "-H", "-p", "-t", "filesystem,volume",
                                "-o", kZfsListColumns, nullptr};
    ProgramOutput o;
    const std::string why = run_program(list, left, cancel, kMaxZfsOutput, &o);
    *cancelled = o.res.cancelled;
    if (o.res.timed_out) {
        // Thousands of datasets, or disks that do not answer: not a run
        // cut short every interval.
        datasets_after_ns_ = now_monotonic_ns() + kDatasetsRetryS * kSec;
        datasets_slow_ = none + why + "; tried again every " + std::to_string(kDatasetsRetryS / 60) +
                         " min (collection.zpool.datasets: false does without)";
        return datasets_slow_;
    }
    if (!why.empty()) return none + why;
    if (o.out.size() >= kMaxZfsOutput) return none + "too many of them";
    read_spaces_ = zfs_parse_list(o.out);
    if (o.res.exit_status == 127 && o.out.empty() && o.err.empty()) {
        return none + "it cannot be run (not installed, or not in PATH: collection.zpool.zfs_path "
                      "takes its full path)";
    }
    if (read_spaces_.empty() && (o.res.exit_status != 0 || !o.out.empty())) return none + said_of(o);
    for (const budyk_dataset_space_c& d : read_spaces_) zfs_totals_add(&read_totals_, d);
    read_totals_.datasets_read = true;
    if (read_spaces_.size() > BUDYK_MAX_ENTITIES) read_spaces_.resize(BUDYK_MAX_ENTITIES);
    // It lists those it can: a pool out of reach is an error, the rest there.
    return o.res.exit_status != 0 ? zfs_ + ": " + said_of(o) : "";
}

ProgramReader::Outcome ZpoolReader::Job::run(const std::atomic<bool>& cancel, bool resumed) {
    ProgramReader::Outcome r;
    ProgramOutput o;
    const uint64_t begun = now_monotonic_ns();
    if (resumed) prev_.clear();
    read_totals_ = ZpoolStats{};
    read_vdevs_.clear();
    read_spaces_.clear();

    const char* const list[] = {program_.c_str(), "list", "-H", "-p", "-o", kZpoolListColumns, nullptr};
    r.why       = run_program(list, timeout_s_, cancel, kMaxOutput, &o);
    r.cancelled = o.res.cancelled;
    if (!r.why.empty() || r.cancelled) return r;
    read_pools_ = zpool_parse_list(o.out);
    if (read_pools_.empty() && (o.res.exit_status != 0 || !o.out.empty())) {
        r.why = o.res.exit_status == 127 && o.out.empty() && o.err.empty()
              ? "it cannot be run (not installed, or not in PATH: collection.zpool.zpool_path "
                "takes its full path)"
              : said_of(o);
        return r;
    }

    std::map<std::string, Counted> next;
    bool compared = false, counted = false;
    for (budyk_zpool_c& p : read_pools_) {
        const std::string name = p.name;
        const auto left = static_cast<int>(timeout_s_ - static_cast<int64_t>((now_monotonic_ns() - begun) / kSec));
        if (left <= 0) {
            r.why = "it did not finish in " + std::to_string(timeout_s_) + " s";
            return r;
        }
        const char* const get[] = {program_.c_str(), "get", "-H", "-p", "-o", "name,property,value",
                                   kZpoolVdevProperties, name.c_str(), "all-vdevs", nullptr};
        r.why       = run_program(get, left, cancel, kMaxOutput, &o);
        r.cancelled = o.res.cancelled;
        if (!r.why.empty() || r.cancelled) return r;
        Counted c;
        c.at_ns = now_monotonic_ns();
        c.vdevs = zpool_parse_vdevs(name, o.out);
        if (c.vdevs.empty()) {
            // An older OpenZFS, or a pool exported since the list; what it
            // says of cache devices and spares comes with the others' rows.
            if (r.warning.empty()) {
                const std::string said = first_program_words(o.err);
                r.warning = "no vdevs of " + name + " (OpenZFS 2.2 and later tell them): " +
                            (said.empty() ? "nothing said" : said) + " (exit status " +
                            std::to_string(o.res.exit_status) + ")";
            }
            continue;
        }
        counted = true;
        const auto before = prev_.find(name);
        if (before != prev_.end()) {
            compared = true;
            zpool_vdev_rates(before->second.vdevs, c.at_ns - before->second.at_ns, &c.vdevs, &p);
        } else {
            zpool_vdev_rates({}, 0, &c.vdevs, &p);
        }
        for (const ZpoolVdev& x : c.vdevs) {
            if (read_vdevs_.size() < BUDYK_MAX_ENTITIES) read_vdevs_.push_back(x.v);
        }
        next.emplace(name, std::move(c));
    }
    prev_ = std::move(next);
    for (const budyk_zpool_c& p : read_pools_) zpool_totals_add(&read_totals_, p);
    read_totals_.present = true;
    r.baseline = counted && !compared;
    r.read     = std::to_string(read_pools_.size()) + " ZFS pool(s), " +
                 std::to_string(read_totals_.disks) + " disk(s)";
    if (!zfs_.empty()) {
        const std::string said = read_datasets(cancel, begun, &r.cancelled);
        if (r.cancelled) return r;
        if (!said.empty()) r.warning += (r.warning.empty() ? "" : "; ") + said;
        if (read_totals_.datasets_read) {
            r.read += ", " + std::to_string(read_totals_.dataset_count) + " dataset(s)";
        }
    }
    return r;
}

ZpoolReader::ZpoolReader(const std::string& zpool, const std::string& zfs, int interval_s,
                         int timeout_s, int retry_s)
    : job_(new Job(zpool, zfs, timeout_s > 0 ? timeout_s : 1)),
      reader_(job_, {zpool, "the ZFS pools", "a pool's disks do not answer; no zpool group until they do"},
              interval_s, timeout_s, retry_s) {}

ZpoolReader::~ZpoolReader() = default;

ZpoolReader::Result ZpoolReader::take(uint64_t now_ns, ZpoolStats* t, budyk_detail_c* pools,
                                      budyk_detail_c* vdevs, budyk_detail_c* spaces) {
    *t = ZpoolStats{};
    if (pools != nullptr) pools->nzpools = 0;
    if (vdevs != nullptr) vdevs->nvdevs = 0;
    if (spaces != nullptr) spaces->nspaces = 0;
    return reader_.take(now_ns, [&] {
        *t = job_->totals;
        if (pools != nullptr) {
            for (const budyk_zpool_c& p : job_->pools) {
                if (pools->nzpools < BUDYK_MAX_ENTITIES) pools->zpools[pools->nzpools++] = p;
            }
        }
        if (vdevs != nullptr) {
            for (const budyk_vdev_c& v : job_->vdevs) vdevs->vdevs[vdevs->nvdevs++] = v;
        }
        if (spaces != nullptr) {
            for (const budyk_dataset_space_c& x : job_->spaces) spaces->spaces[spaces->nspaces++] = x;
        }
    });
}

} // namespace budyk
