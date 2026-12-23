// SPDX-License-Identifier: BSD-3-Clause
// What the Linux and FreeBSD ZFS collectors share (src/collector/zfs_common.c):
// arcstats' lines, a pool's state kstat, the ARC's rates and the pools'
// counts. On both platforms.

#include "core/sample_c.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace {

bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

std::string state_of(const char* text) {
    char out[16];
    std::memset(out, 'x', sizeof(out));
    budyk_zfs_pool_state(text, out);
    assert(std::memchr(out, '\0', sizeof(out)) != nullptr);
    return out;
}

} // namespace

int main() {
    // 1. arcstats' lines: "name type value", the fields the group reads
    //    and nothing else; the kstat's header lines, a name that only
    //    ends in one of them, a value that is not a whole decimal
    //    uint64 are not readings.
    {
        budyk_arcstats_c a;
        std::memset(&a, 0, sizeof(a));
        assert(budyk_zfs_arcstats_line("13 1 0x01 147 39984 4413183375 1048587063591\n", &a) == 0);
        assert(budyk_zfs_arcstats_line("name                            type data\n", &a) == 0);
        assert(budyk_zfs_arcstats_line("hits                            4    1238123\n", &a) == 1);
        assert(a.hits == 1238123 && a.found == BUDYK_ARC_HITS);
        assert(budyk_zfs_arcstats_line("demand_data_hits 4 7\n", &a) == 0);
        assert(budyk_zfs_arcstats_line("iohits 4 7\n", &a) == 0);
        assert(a.hits == 1238123);
        assert(budyk_zfs_arcstats_line("misses\t4\t99", &a) == 1 && a.misses == 99);
        assert(budyk_zfs_arcstats_line("  c 4 4096 \n", &a) == 1 && a.c == 4096);
        assert(budyk_zfs_arcstats_line("c_min 4 1024\n", &a) == 1 && a.c_min == 1024);
        assert(budyk_zfs_arcstats_line("c_max 4 8192\n", &a) == 1 && a.c_max == 8192);
        assert(budyk_zfs_arcstats_line("size 4 18446744073709551615\n", &a) == 1);
        assert(a.size == UINT64_MAX);
        assert(budyk_zfs_arcstats_line("l2_size 4 5\n", &a) == 1 && a.l2_size == 5);
        assert(budyk_zfs_arcstats_line("l2_hits 4 6\n", &a) == 1 && a.l2_hits == 6);
        assert(budyk_zfs_arcstats_line("l2_misses 4 7\n", &a) == 1 && a.l2_misses == 7);
        assert(a.found == (BUDYK_ARC_SIZE | BUDYK_ARC_C | BUDYK_ARC_C_MIN | BUDYK_ARC_C_MAX |
                           BUDYK_ARC_HITS | BUDYK_ARC_MISSES | BUDYK_ARC_L2_SIZE |
                           BUDYK_ARC_L2_HITS | BUDYK_ARC_L2_MISSES));

        budyk_arcstats_c b;
        std::memset(&b, 0, sizeof(b));
        const char* bad[] = {
            "hits 4 -1\n", "hits 4 +1\n", "hits 4 12x\n", "hits 4\n", "hits x 12\n",
            "hits 4 18446744073709551616\n", "hits 4 0x10\n", "hits 4 1 2\n", "hits\n", "",
            "4 12\n", "hits4 12\n",
        };
        for (const char* line : bad) assert(budyk_zfs_arcstats_line(line, &b) == 0);
        assert(b.found == 0 && b.hits == 0);
        assert(budyk_zfs_arcstats_line(nullptr, &b) == 0);
        assert(budyk_zfs_arcstats_line("hits 4 1\n", nullptr) == 0);
    }

    // 2. A pool's state: its first word, a-z, A-Z, 0-9 and _ at most 15
    //    bytes of it; nothing readable is UNKNOWN.
    {
        assert(state_of("ONLINE\n") == "ONLINE");
        assert(state_of("  DEGRADED") == "DEGRADED");
        assert(state_of("SUSPENDED extra\n") == "SUSPENDED");
        assert(state_of("TRANSITIONING_AND_MORE") == "TRANSITIONING_A");
        assert(state_of("") == "UNKNOWN");
        assert(state_of("\n") == "UNKNOWN");
        assert(state_of("<b>ONLINE</b>") == "UNKNOWN");
        assert(state_of("ONLINE<") == "ONLINE");
        assert(state_of(nullptr) == "UNKNOWN");
    }

    // 3. The ARC's totals: the first read a baseline with no rate, then
    //    rates over the interval and the hit percentage of the lookups
    //    in it (100 with none); a counter that went back (the module
    //    loaded anew) a baseline again.
    {
        budyk_zfs_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_arcstats_c a;
        std::memset(&a, 0, sizeof(a));
        a.size = 600; a.c = 700; a.c_min = 100; a.c_max = 1200; a.l2_size = 50;
        a.hits = 1000; a.misses = 100; a.l2_hits = 10; a.l2_misses = 30;
        budyk_zfs_c z;
        std::memset(&z, 0, sizeof(z));
        budyk_zfs_arc_totals(&ctx, &a, 10000000000ULL, &z);
        assert(ctx.baseline == 1 && ctx.has_prev == 1);
        assert(z.arc_size == 600 && z.arc_target == 700 && z.arc_min == 100 && z.arc_max == 1200);
        assert(z.l2_size == 50 && z.arc_hits_per_sec == 0.0 && z.arc_hit_percent == 100.0);

        a.hits += 3000; a.misses += 1000; a.l2_hits += 20; a.l2_misses += 60;
        budyk_zfs_arc_totals(&ctx, &a, 12000000000ULL, &z);        // 2 s later
        assert(ctx.baseline == 0);
        assert(near(z.arc_hits_per_sec, 1500.0) && near(z.arc_misses_per_sec, 500.0));
        assert(near(z.arc_hit_percent, 75.0));
        assert(near(z.l2_hits_per_sec, 10.0) && near(z.l2_misses_per_sec, 30.0));

        budyk_zfs_arc_totals(&ctx, &a, 13000000000ULL, &z);        // nothing looked up
        assert(ctx.baseline == 0 && z.arc_hits_per_sec == 0.0 && z.arc_hit_percent == 100.0);

        a.hits = 5;                                                 // went back
        budyk_zfs_arc_totals(&ctx, &a, 14000000000ULL, &z);
        assert(ctx.baseline == 1 && z.arc_hits_per_sec == 0.0 && z.arc_hit_percent == 100.0);
        a.hits = 505;
        budyk_zfs_arc_totals(&ctx, &a, 15000000000ULL, &z);
        assert(ctx.baseline == 0 && near(z.arc_hits_per_sec, 500.0));

        budyk_zfs_arc_totals(&ctx, &a, 15000000000ULL, &z);        // no time passed
        assert(ctx.baseline == 1);
    }

    // 4. The pools: each counted, those not ONLINE as unhealthy; listed
    //    while the list has room, and sorted by name.
    {
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_zfs_c z;
        std::memset(&z, 0, sizeof(z));
        budyk_zfs_add_pool(&z, d.get(), "tank", "ONLINE");
        budyk_zfs_add_pool(&z, d.get(), "back.up", "DEGRADED");
        budyk_zfs_add_pool(&z, d.get(), "alpha", "UNKNOWN");
        budyk_zfs_add_pool(&z, nullptr, "nolist", "ONLINE");
        assert(z.pools == 4 && z.pools_unhealthy == 2 && d->npools == 3);
        budyk_zfs_sort_pools(d.get());
        assert(std::strcmp(d->pools[0].name, "alpha") == 0);
        assert(std::strcmp(d->pools[1].name, "back.up") == 0);
        assert(std::strcmp(d->pools[1].state, "DEGRADED") == 0);
        assert(std::strcmp(d->pools[2].name, "tank") == 0);
        budyk_zfs_sort_pools(nullptr);

        d->npools = 0;
        std::memset(&z, 0, sizeof(z));
        for (unsigned i = 0; i < BUDYK_MAX_ENTITIES + 4; ++i) {
            char name[16];
            std::snprintf(name, sizeof(name), "p%03u", i);
            budyk_zfs_add_pool(&z, d.get(), name, i % 2 == 0 ? "ONLINE" : "FAULTED");
        }
        assert(z.pools == BUDYK_MAX_ENTITIES + 4 && d->npools == BUDYK_MAX_ENTITIES);
        assert(z.pools_unhealthy == (BUDYK_MAX_ENTITIES + 4) / 2);
        // A name as long as ZFS allows (255) is kept whole.
        d->npools = 0;
        std::string longest(255, 'z');
        budyk_zfs_add_pool(&z, d.get(), longest.c_str(), "ONLINE");
        assert(longest == d->pools[0].name);
    }

    // 5. FreeBSD's sysctl node of a pool: each '.' of its name written
    //    "%25" by the kernel, turned back; a '%' not of "%25" stays (no
    //    pool has one); cut to the buffer, never past it.
    {
        char out[256];
        budyk_zfs_sysctl_unescape("budyk%25t5569", out, sizeof(out));
        assert(std::strcmp(out, "budyk.t5569") == 0);
        budyk_zfs_sysctl_unescape("%25a%25%25b%25", out, sizeof(out));
        assert(std::strcmp(out, ".a..b.") == 0);
        budyk_zfs_sysctl_unescape("tank", out, sizeof(out));
        assert(std::strcmp(out, "tank") == 0);
        budyk_zfs_sysctl_unescape("a%2", out, sizeof(out));
        assert(std::strcmp(out, "a%2") == 0);
        budyk_zfs_sysctl_unescape("50%off%2x", out, sizeof(out));
        assert(std::strcmp(out, "50%off%2x") == 0);
        char small[4];
        budyk_zfs_sysctl_unescape("ab%25cd", small, sizeof(small));
        assert(std::strcmp(small, "ab.") == 0);
        budyk_zfs_sysctl_unescape("abc", small, 1);
        assert(small[0] == '\0');
        // The longest: 255 bytes of name, every other a dot, 765 escaped.
        std::string esc, plain;
        for (int i = 0; i < 255; ++i) {
            esc += i % 2 == 0 ? "p" : "%25";
            plain += i % 2 == 0 ? 'p' : '.';
        }
        budyk_zfs_sysctl_unescape(esc.c_str(), out, sizeof(out));
        assert(plain == out);
    }

    std::printf("test_zfs_common: PASS\n");
    return 0;
}
