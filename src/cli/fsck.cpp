// SPDX-License-Identifier: BSD-3-Clause
// budyk fsck [--repair] [--config FILE] [DATA_DIR]
//
// Checks every ring file in the data directory (tier1..3.ring, the
// detail rings and the level-<name>.ring files): the header, then each record write_idx
// counts (CRC, level, time order). --repair counts in the records that
// were written past write_idx but never indexed, the one thing a crash
// leaves that can be put right; it takes the data_dir lock, so the
// daemon must be stopped. Exit status, as fsck(8) has it: 0 clean,
// 1 problems found and all repaired, 4 problems left, 8 the check could
// not run (usage, config, data_dir, lock).

#include "cli/commands.h"

#include "config/config.h"
#include "core/clock.h"
#include "storage/codec.h"
#include "storage/detail_codec.h"
#include "storage/detail_store.h"
#include "storage/ring_check.h"
#include "storage/tier_manager.h"
#include "util/dir_lock.h"
#include "util/sandbox.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace budyk {

namespace {

constexpr int kExitClean    = 0;
constexpr int kExitRepaired = 1;
constexpr int kExitLeft     = 4;
constexpr int kExitFailed   = 8;

std::string utc(uint64_t ns) {
    const time_t t = static_cast<time_t>(ns / 1000000000ULL);
    struct tm tm{};
    char buf[32] = "?";
    if (::gmtime_r(&t, &tm) != nullptr) std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
    return buf;
}

const char* ring_level(uint8_t tier) {
    switch (tier) {
        case 1: return "L3";
        case 2: return "L2";
        case 3: return "L1";
        case kDetailRingTier | 2: return "L2 detail";
        case kDetailRingTier | 3: return "L1 detail";
        default: return "custom level";
    }
}

// tier1..3.ring, the detail rings that are there, then the level-*.ring
// files in name order. A directory
// that cannot be listed sets *err (errno): it was passed over without a
// word, and every ring was "missing" with exit 0 (clean).
std::vector<std::string> ring_files(const char* dir, int* err) {
    std::vector<std::string> names = {"tier1.ring", "tier2.ring", "tier3.ring"};
    std::vector<std::string> custom;
    bool detail2 = false, detail3 = false;
    *err = 0;
    if (DIR* d = ::opendir(dir)) {
        while (const dirent* e = ::readdir(d)) {
            const std::string n = e->d_name;
            if (n == DetailStore::kL2Ring) detail2 = true;
            if (n == DetailStore::kL1Ring) detail3 = true;
            if (n.size() > 11 && n.compare(0, 6, "level-") == 0 &&
                n.compare(n.size() - 5, 5, ".ring") == 0) {
                custom.push_back(n);
            }
        }
        ::closedir(d);
    } else {
        *err = errno;
    }
    std::sort(custom.begin(), custom.end());
    if (detail2) names.emplace_back(DetailStore::kL2Ring);
    if (detail3) names.emplace_back(DetailStore::kL1Ring);
    names.insert(names.end(), custom.begin(), custom.end());
    return names;
}

// Prints what check_ring() found for one ring; true if it found an error
// this run did not repair. `writer` is the pid of the budyk writing to
// the directory, or nullptr: a record past write_idx is then the one
// being written (it reaches its slot before the index moves), not one a
// crash left behind.
bool report(const std::string& name, const RingCheck& c, bool repair, const char* writer) {
    const RingFile::Header& h = c.header;
    // What to do about a header that cannot be read, by what it is: the
    // advice was "move it aside" for all, for a ring it could not read
    // (budyk's own, 0600), and for a blank header whose records budyk
    // serve counts in on start, which that would have thrown away.
    if (c.header_rc == -15 || c.header_rc == -16) {
        std::printf("%s: %s: budyk serve writes the header anew on start%s\n",
                    name.c_str(), RingFile::describe(c.header_rc),
                    c.header_rc == -16 ? " and counts in the records after it" : "");
        return false;
    }
    if ((c.header_rc == -3 || c.header_rc == -4) &&
        (c.header_errno == EACCES || c.header_errno == EPERM)) {
        std::printf("%s: %s: %s: not checked (run fsck as the user budyk runs as, or root)\n",
                    name.c_str(), RingFile::describe(c.header_rc), std::strerror(c.header_errno));
        return true;
    }
    if (c.header_rc != 0) {
        std::printf("%s: %s%s%s: not checked; move it aside and budyk serve starts a new one\n",
                    name.c_str(), RingFile::describe(c.header_rc),
                    c.header_errno != 0 ? ": " : "",
                    c.header_errno != 0 ? std::strerror(c.header_errno) : "");
        return true;
    }
    if (c.unknown_tier) {
        std::printf("%s: unknown tier byte 0x%02x in the header: not checked\n",
                    name.c_str(), h.tier);
        return true;
    }
    if (c.older_format && !is_detail_ring(h.tier)) {
        std::printf("%s: %u-byte records, from an older budyk (this one writes %zu): "
                    "budyk serve converts it on start; not checked\n",
                    name.c_str(), h.record_size, record_size_for_sample());
        return false;
    }
    if (c.older_format || c.newer_format) {
        std::printf("%s: %u-byte records, from %s budyk (this one writes %zu): "
                    "not checked%s\n", name.c_str(), h.record_size,
                    c.older_format ? "an older" : "a newer", record_size_for_ring(h.tier),
                    is_detail_ring(h.tier) ? "; budyk serve refuses it: move it aside and it "
                                             "starts a new one" : "");
        return true;
    }
    if (c.open_rc != 0) {
        std::printf("%s: %s: not checked\n", name.c_str(), RingFile::describe(c.open_rc));
        return true;
    }

    std::printf("%s: %llu record%s (%s", name.c_str(),
                static_cast<unsigned long long>(c.records), c.records == 1 ? "" : "s",
                ring_level(h.tier));
    if (c.folded > 0) std::printf(", %llu folded", static_cast<unsigned long long>(c.folded));
    std::printf(")");
    if (c.valid > 0) std::printf(", %s .. %s UTC", utc(c.first_ts).c_str(), utc(c.last_ts).c_str());
    const bool clean = !c.errors() && c.recovered == 0 && c.out_of_order == 0 && c.future == 0;
    std::printf("%s\n", clean ? ": ok" : "");

    if (c.damaged > 0) {
        std::printf("  %llu damaged record%s (slot", static_cast<unsigned long long>(c.damaged),
                    c.damaged == 1 ? "" : "s");
        for (size_t i = 0; i < c.damaged_slots.size(); ++i) {
            std::printf("%s %llu", i == 0 ? (c.damaged == 1 ? "" : "s") : ",",
                        static_cast<unsigned long long>(c.damaged_slots[i]));
        }
        std::printf("%s): skipped on read, cannot be repaired\n",
                    c.damaged > c.damaged_slots.size() ? ", ..." : "");
    }
    if (c.read_errors > 0) {
        std::printf("  %llu record%s could not be read (I/O error)\n",
                    static_cast<unsigned long long>(c.read_errors), c.read_errors == 1 ? "" : "s");
    }
    if (c.wrong_level > 0) {
        std::printf("  %llu record%s of another level than this ring's\n",
                    static_cast<unsigned long long>(c.wrong_level), c.wrong_level == 1 ? "" : "s");
    }
    if (c.out_of_order > 0) {
        std::printf("  note: %llu record%s older than one before %s (the clock stepped "
                    "back?): a query across that point may miss records\n",
                    static_cast<unsigned long long>(c.out_of_order),
                    c.out_of_order == 1 ? "" : "s", c.out_of_order == 1 ? "it" : "them");
    }
    if (c.future > 0) {
        std::printf("  note: %llu record%s more than a day ahead of this host's clock\n",
                    static_cast<unsigned long long>(c.future), c.future == 1 ? "" : "s");
    }
    if (c.unindexed > 0 && writer != nullptr && !c.errors_but_unindexed()) {
        std::printf("  note: %llu record%s past write_idx: budyk serve (pid %s) is writing "
                    "%s now, and counts %s in as its index moves\n",
                    static_cast<unsigned long long>(c.unindexed), c.unindexed == 1 ? "" : "s",
                    writer, c.unindexed == 1 ? "it" : "them", c.unindexed == 1 ? "it" : "them");
        return false;
    }
    if (c.unindexed > 0) {
        std::printf("  %llu record%s written past write_idx and never counted (a crash "
                    "before the index update): %s\n",
                    static_cast<unsigned long long>(c.unindexed), c.unindexed == 1 ? "" : "s",
                    c.recovered > 0 ? "counted in"
                                    : repair ? "could not be counted in"
                                             : "budyk fsck --repair, or the next start, counts it in");
    }
    return c.errors();
}

} // namespace

int cmd_fsck(int argc, char* argv[]) {
    const char* config_path = default_config_path();
    const char* dir         = nullptr;
    bool        repair      = false;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--repair") == 0) {
            repair = true;
        } else if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            config_path = argv[++i];
        } else if (argv[i][0] != '-' && dir == nullptr) {
            dir = argv[i];
        } else if (std::strcmp(argv[i], "--config") == 0) {
            std::fprintf(stderr,
                "budyk fsck: --config needs a value (the config file)\n"
                "usage: budyk fsck [--repair] [--config FILE] [DATA_DIR]\n");
            return kExitFailed;
        } else {
            std::fprintf(stderr,
                "budyk fsck: unknown arg '%s'\n"
                "usage: budyk fsck [--repair] [--config FILE] [DATA_DIR]\n", argv[i]);
            return kExitFailed;
        }
    }

    Config cfg;
    const bool have_cfg = dir == nullptr;     // the capacities are the config's
    if (dir == nullptr) {
        std::string err;
        if (config_load(config_path, &cfg, &err) != 0) {
            std::fprintf(stderr,
                "budyk fsck: failed to load config '%s': %s (or name the data_dir)\n",
                config_path, err.c_str());
            return kExitFailed;
        }
        dir = cfg.data_dir;
    }
    struct stat st{};
    if (::stat(dir, &st) != 0) {
        std::fprintf(stderr, "budyk fsck: data_dir '%s': %s\n", dir, std::strerror(errno));
        return kExitFailed;
    }
    if (!S_ISDIR(st.st_mode)) {
        std::fprintf(stderr, "budyk fsck: data_dir '%s' is not a directory\n", dir);
        return kExitFailed;
    }

    // A repair writes the headers: no daemon may be running. A check only
    // reads, as the API does, and goes ahead.
    int lock_fd = -1;
    std::string holder;
    const char* writer = nullptr;              // the running budyk's pid, when there is one
    if (repair) {
        lock_fd = lock_data_dir(dir, &holder);
        if (lock_fd == -EWOULDBLOCK) {
            std::fprintf(stderr,
                "budyk fsck: '%s' is in use by a running budyk (pid %s): stop it before "
                "--repair\n", dir, holder.empty() ? "?" : holder.c_str());
            return kExitFailed;
        }
        if (lock_fd < 0) {
            std::fprintf(stderr, "budyk fsck: cannot lock '%s/budyk.lock': %s\n", dir,
                         std::strerror(-lock_fd));
            return kExitFailed;
        }
    } else if (data_dir_locked(dir, &holder)) {
        if (holder.empty()) holder = "?";
        writer = holder.c_str();
        std::printf("note: a running budyk (pid %s) writes to %s; its newest records may "
                    "change while they are read\n", writer, dir);
    }

    const uint64_t now = now_realtime_ns();
    int list_err = 0;
    const std::vector<std::string> names = ring_files(dir, &list_err);
    if (list_err != 0) {
        std::fprintf(stderr, "budyk fsck: cannot list '%s': %s\n", dir, std::strerror(list_err));
        if (lock_fd >= 0) ::close(lock_fd);
        return kExitFailed;
    }
    // The rings are files budyk's user writes, read here as root as often
    // as not: in capability mode (FreeBSD), from here on fsck reaches them
    // through the data_dir's descriptor alone, which reads them (and for
    // --repair writes them) but makes, removes or renames nothing, and
    // no other file, connection or program.
    const int dfd = ::open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) {
        std::fprintf(stderr, "budyk fsck: cannot open '%s': %s\n", dir, std::strerror(errno));
        if (lock_fd >= 0) ::close(lock_fd);
        return kExitFailed;
    }
    int src = sandbox_limit_dir(dfd, repair);
    if (src == 0) src = sandbox_limit_stdio();
    if (src == 0) src = sandbox_enter();
    if (src != 0) {
        std::fprintf(stderr, "budyk fsck: cannot enter capability mode: %s\n", std::strerror(-src));
        ::close(dfd);
        if (lock_fd >= 0) ::close(lock_fd);
        return kExitFailed;
    }

    int checked = 0, left = 0, repaired = 0, unchecked = 0;
    for (const auto& name : names) {
        // The name's own entry: a link is the check's to refuse (a
        // dangling one was "missing", which budyk serve does not make).
        struct stat lst{};
        if (::fstatat(dfd, name.c_str(), &lst, AT_SYMLINK_NOFOLLOW) != 0) {
            // Only a ring that is not there is "missing": one that cannot
            // be reached (a data directory budyk's user alone may search)
            // was "missing" too, and the check clean, exit 0.
            if (errno == ENOENT) {
                std::printf("%s: missing (budyk serve creates it)\n", name.c_str());
            } else {
                std::printf("%s: cannot check it: %s\n", name.c_str(), std::strerror(errno));
                ++unchecked;
            }
            continue;
        }
        RingCheck c;
        const int rc = check_ring_at(dfd, name.c_str(), repair, now, &c);
        ++checked;
        if (rc != 0) {
            std::printf("%s: cannot open it for the repair: %s\n", name.c_str(), std::strerror(-rc));
            ++left;
            continue;
        }
        if (report(name, c, repair, writer)) ++left;
        if (c.recovered > 0) ++repaired;
        // What budyk serve opens the ring as: the tier its name says, and
        // with the config the capacity its size gives. fsck said "ok" for
        // a ring serve refuses (tier2 and tier3 swapped, tier1_max_mb
        // changed), and the start failed after a clean check.
        if (c.header_rc == 0) {
            uint8_t  tier = 0;
            uint64_t cap  = 0;
            bool off = false;   // a detail ring the config leaves out
            if (name == DetailStore::kL2Ring || name == DetailStore::kL1Ring) {
                const bool l2 = name == DetailStore::kL2Ring;
                tier = static_cast<uint8_t>(kDetailRingTier | (l2 ? 2 : 3));
                const int mb = l2 ? cfg.tier2_detail_max_mb : cfg.tier3_detail_max_mb;
                if (have_cfg) cap = DetailStore::capacity_for_mb(mb);
                off = have_cfg && mb == 0;
            } else if (name == "tier1.ring" || name == "tier2.ring" || name == "tier3.ring") {
                tier = static_cast<uint8_t>(name[4] - '0');
                const int mb = tier == 1 ? cfg.tier1_max_mb : tier == 2 ? cfg.tier2_max_mb
                                                            : cfg.tier3_max_mb;
                if (have_cfg) cap = TierManager::capacity_for_mb(mb);
            } else {
                tier = kCustomRingTier;
                const std::string level = name.substr(6, name.size() - 11);   // level-<name>.ring
                for (const auto& lv : cfg.scheduler.custom_levels) {
                    if (have_cfg && lv.name == level) cap = TierManager::capacity_for_mb(lv.storage_mb);
                }
            }
            if (c.header.tier != tier) {
                std::printf("%s: written for tier %u, opened as tier %u by budyk serve: it "
                            "refuses to start (a ring renamed? give it back its name)\n",
                            name.c_str(), static_cast<unsigned>(c.header.tier),
                            static_cast<unsigned>(tier));
                ++left;
            } else if (cap != 0 && c.header.capacity != cap) {
                std::printf("%s: holds %llu records, budyk serve opens it for %llu (this "
                            "config): it refuses to start (storage_mb / tierN_max_mb changed? "
                            "move the file aside or restore the old size)\n", name.c_str(),
                            static_cast<unsigned long long>(c.header.capacity),
                            static_cast<unsigned long long>(cap));
                ++left;
            } else if (off) {
                std::printf("%s: note: storage.%s is 0: budyk serve leaves it alone\n",
                            name.c_str(), name == DetailStore::kL2Ring ? "tier2_detail_max_mb"
                                                                       : "tier3_detail_max_mb");
            }
        }
    }
    ::close(dfd);
    if (lock_fd >= 0) ::close(lock_fd);

    std::printf("budyk fsck: %s: %d ring%s checked, %d repaired, %d with problems left\n",
                dir, checked, checked == 1 ? "" : "s", repaired, left);
    if (unchecked > 0) {
        std::fprintf(stderr, "budyk fsck: %d ring%s could not be checked\n",
                     unchecked, unchecked == 1 ? "" : "s");
        return kExitFailed;
    }
    if (left > 0)     return kExitLeft;
    if (repaired > 0) return kExitRepaired;
    return kExitClean;
}

} // namespace budyk
