// SPDX-License-Identifier: BSD-3-Clause
// What the Linux and FreeBSD ZFS collectors share (src/collector/zfs_common.c):
// arcstats' lines, a pool's state kstat, the ARC's rates, the pools'
// counts, an objset kstat's lines and the datasets' rates. On both
// platforms.

#include "core/sample_c.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace {

bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

budyk_objset_c objset(const char* name, uint64_t reads, uint64_t nread, uint64_t writes,
                      uint64_t nwritten) {
    budyk_objset_c o;
    std::memset(&o, 0, sizeof(o));
    if (name != nullptr) {
        std::snprintf(o.name, sizeof(o.name), "%s", name);
        o.found |= BUDYK_OBJSET_NAME;
    }
    o.reads = reads;
    o.nread = nread;
    o.writes = writes;
    o.nwritten = nwritten;
    o.found |= BUDYK_OBJSET_COUNTERS;
    return o;
}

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
        assert(budyk_zfs_arcstats_line("prefetch_data_hits 4 7\n", &a) == 0);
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
        // The rest, each in its own field: a name's value is its line's.
        const struct { const char* name; uint64_t budyk_arcstats_c::*at; } more[] = {
            { "data_size",              &budyk_arcstats_c::data_size },
            { "metadata_size",          &budyk_arcstats_c::metadata_size },
            { "compressed_size",        &budyk_arcstats_c::compressed_size },
            { "uncompressed_size",      &budyk_arcstats_c::uncompressed_size },
            { "demand_data_hits",       &budyk_arcstats_c::demand_data_hits },
            { "demand_data_misses",     &budyk_arcstats_c::demand_data_misses },
            { "demand_metadata_hits",   &budyk_arcstats_c::demand_metadata_hits },
            { "demand_metadata_misses", &budyk_arcstats_c::demand_metadata_misses },
            { "memory_throttle_count",  &budyk_arcstats_c::throttles },
            { "l2_asize",               &budyk_arcstats_c::l2_asize },
            { "l2_read_bytes",          &budyk_arcstats_c::l2_read_bytes },
            { "l2_write_bytes",         &budyk_arcstats_c::l2_write_bytes },
            { "l2_writes_error",        &budyk_arcstats_c::l2_writes_error },
            { "l2_cksum_bad",           &budyk_arcstats_c::l2_cksum_bad },
            { "l2_io_error",            &budyk_arcstats_c::l2_io_error },
        };
        uint64_t v = 1000;
        for (const auto& m : more) {
            const std::string line = std::string(m.name) + " 4 " + std::to_string(++v) + "\n";
            assert(budyk_zfs_arcstats_line(line.c_str(), &a) == 1);
        }
        v = 1000;
        for (const auto& m : more) assert(a.*m.at == ++v);
        assert((a.found & BUDYK_ARC_OTHER) != 0 && a.size == UINT64_MAX && a.l2_misses == 7);
        size_t n = 0;
        assert(budyk_zfs_arc_fields(&n) != nullptr && n == 9 + sizeof(more) / sizeof(more[0]));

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

    // 3b. The rest of arcstats: what the ARC holds, as it is; the demand
    //     lookups, the throttled writes and the cache devices' bytes as
    //     rates, none on a baseline; the errors as counted. A counter of
    //     its own that went back moves nothing and is no baseline.
    {
        budyk_zfs_ctx_c ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        budyk_arcstats_c a;
        std::memset(&a, 0, sizeof(a));
        a.size = 600; a.hits = 1000; a.misses = 100;
        a.data_size = 400; a.metadata_size = 150;
        a.compressed_size = 200; a.uncompressed_size = 500;
        a.demand_data_hits = 700; a.demand_metadata_hits = 100;
        a.demand_data_misses = 10; a.demand_metadata_misses = 5;
        a.throttles = 3; a.l2_asize = 77; a.l2_read_bytes = 5000; a.l2_write_bytes = 9000;
        a.l2_writes_error = 1; a.l2_cksum_bad = 20; a.l2_io_error = 300;
        budyk_zfs_c z;
        std::memset(&z, 0, sizeof(z));
        budyk_zfs_arc_totals(&ctx, &a, 10000000000ULL, &z);
        assert(ctx.baseline == 1 && z.arc_data_size == 400 && z.arc_metadata_size == 150);
        assert(near(z.arc_compress_ratio, 2.5) && z.l2_device_size == 77 && z.l2_errors == 321);
        assert(z.arc_demand_hits_per_sec == 0.0 && z.arc_demand_misses_per_sec == 0.0);
        assert(z.arc_demand_hit_percent == 100.0 && z.arc_throttles_per_sec == 0.0);
        assert(z.l2_read_bytes_per_sec == 0 && z.l2_write_bytes_per_sec == 0);

        a.hits += 100; a.misses += 700;
        a.demand_data_hits += 60; a.demand_metadata_hits += 20;
        a.demand_data_misses += 15; a.demand_metadata_misses += 5;
        a.throttles += 4; a.l2_read_bytes += 4096; a.l2_write_bytes += 1024;
        budyk_zfs_arc_totals(&ctx, &a, 12000000000ULL, &z);        // 2 s later
        assert(ctx.baseline == 0 && near(z.arc_hit_percent, 12.5));
        assert(near(z.arc_demand_hits_per_sec, 40.0) && near(z.arc_demand_misses_per_sec, 10.0));
        assert(near(z.arc_demand_hit_percent, 80.0) && near(z.arc_throttles_per_sec, 2.0));
        assert(z.l2_read_bytes_per_sec == 2048 && z.l2_write_bytes_per_sec == 512);

        a.throttles = 1; a.demand_data_hits = 0; a.l2_read_bytes = 0;
        a.compressed_size = a.uncompressed_size = 0;
        budyk_zfs_arc_totals(&ctx, &a, 13000000000ULL, &z);
        assert(ctx.baseline == 0 && z.arc_throttles_per_sec == 0.0 && z.arc_demand_hits_per_sec == 0.0);
        assert(z.arc_demand_hit_percent == 100.0 && z.l2_read_bytes_per_sec == 0);
        assert(z.arc_compress_ratio == 1.0);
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

    // 6. An objset kstat's lines (Linux): the dataset's name, the rest of
    //    its line after the type's padding, blanks included; the four
    //    counters; the kstat's header lines, the other fields (OpenZFS
    //    2.2 has zil_* and nunlink*), a name that only starts like one, a
    //    value that is not a whole decimal uint64, a name of another type
    //    are not readings.
    {
        budyk_objset_c o;
        std::memset(&o, 0, sizeof(o));
        assert(budyk_zfs_objset_line("31 1 0x01 7 2160 5214600715 5368281209\n", &o) == 0);
        assert(budyk_zfs_objset_line("name                            type data\n", &o) == 0);
        assert(budyk_zfs_objset_line("dataset_name                    7    rpool/ROOT/ubuntu\n", &o) == 1);
        assert(std::strcmp(o.name, "rpool/ROOT/ubuntu") == 0 && o.found == BUDYK_OBJSET_NAME);
        // Blanks are a dataset's own, at the start of a component too.
        assert(budyk_zfs_objset_line("dataset_name                    7     lead/a b \n", &o) == 1);
        assert(std::strcmp(o.name, " lead/a b ") == 0);
        assert(budyk_zfs_objset_line("dataset_name 7    tank/x@snap", &o) == 1);   // no newline
        assert(std::strcmp(o.name, "tank/x@snap") == 0);
        assert(budyk_zfs_objset_line("dataset_name                    4    123\n", &o) == 0);
        assert(budyk_zfs_objset_line("dataset_name                    7    \n", &o) == 0);
        assert(budyk_zfs_objset_line("dataset_name                    7", &o) == 0);
        assert(std::strcmp(o.name, "tank/x@snap") == 0);
        assert(budyk_zfs_objset_line("writes                          4    47\n", &o) == 1);
        assert(budyk_zfs_objset_line("nwritten                        4    13424\n", &o) == 1);
        assert(budyk_zfs_objset_line("reads                           4    264\n", &o) == 1);
        assert(budyk_zfs_objset_line("nread                           4    1063552\n", &o) == 1);
        assert(o.writes == 47 && o.nwritten == 13424 && o.reads == 264 && o.nread == 1063552);
        assert(o.found == (BUDYK_OBJSET_NAME | BUDYK_OBJSET_COUNTERS));
        assert(budyk_zfs_objset_line("nunlinks                        4    4\n", &o) == 0);
        assert(budyk_zfs_objset_line("zil_commit_count                4    9\n", &o) == 0);
        assert(budyk_zfs_objset_line("readsx                          4    1\n", &o) == 0);
        assert(budyk_zfs_objset_line("reads                           4    -1\n", &o) == 0);
        assert(budyk_zfs_objset_line("reads                           4    12x\n", &o) == 0);
        assert(budyk_zfs_objset_line("reads                           4    99999999999999999999\n", &o) == 0);
        assert(budyk_zfs_objset_line("reads                           4\n", &o) == 0);
        assert(budyk_zfs_objset_line("reads                                \n", &o) == 0);
        assert(budyk_zfs_objset_line("reads x 5\n", &o) == 0);
        assert(budyk_zfs_objset_line("", &o) == 0);
        assert(budyk_zfs_objset_line(nullptr, &o) == 0 && budyk_zfs_objset_line("reads 4 1", nullptr) == 0);
        assert(o.reads == 264);
        assert(budyk_zfs_objset_line("reads                           4    18446744073709551615\n", &o) == 1);
        assert(o.reads == UINT64_MAX);
        // A name past 255 bytes (none is: ZFS's limit) is cut to fit.
        const std::string longer = "dataset_name                    7    " + std::string(300, 'n') + "\n";
        assert(budyk_zfs_objset_line(longer.c_str(), &o) == 1);
        assert(std::strlen(o.name) == 255);
    }

    // 7. An objset kstat's name: "objset-0x" and up to 16 hex digits.
    {
        uint64_t id = 7;
        assert(budyk_zfs_objset_id("objset-0x36", &id) == 1 && id == 0x36);
        assert(budyk_zfs_objset_id("objset-0xFFFFffffFFFFffff", &id) == 1 && id == UINT64_MAX);
        assert(budyk_zfs_objset_id("objset-0x0", &id) == 1 && id == 0);
        id = 7;
        assert(budyk_zfs_objset_id("objset-0x", &id) == 0);
        assert(budyk_zfs_objset_id("objset-0x1ffffffffffffffff", &id) == 0);
        assert(budyk_zfs_objset_id("objset-0x36 ", &id) == 0);
        assert(budyk_zfs_objset_id("objset-0xg", &id) == 0);
        assert(budyk_zfs_objset_id("objset-36", &id) == 0);
        assert(budyk_zfs_objset_id("state", &id) == 0);
        assert(budyk_zfs_objset_id(nullptr, &id) == 0 && budyk_zfs_objset_id("objset-0x1", nullptr) == 0);
        assert(id == 7);
    }

    // 8. The key: the pool and the number both tell datasets apart.
    {
        const uint64_t k = budyk_zfs_dataset_key("tank", 0x36);
        assert(k == budyk_zfs_dataset_key("tank", 0x36));
        assert(k != budyk_zfs_dataset_key("tank", 0x37));
        assert(k != budyk_zfs_dataset_key("tanks", 0x36));
        assert(k != budyk_zfs_dataset_key("back", 0x36));
        assert(budyk_zfs_dataset_key("", 0) != budyk_zfs_dataset_key("", 1));
        assert(budyk_zfs_dataset_key(nullptr, 5) == budyk_zfs_dataset_key("", 5));
    }

    // 9. A read of the datasets: each one's rates since the previous read
    //    of its key, the totals what each moved, summed. A first read is
    //    no rates; a dataset new since the last read, or whose counter
    //    went back (unmounted and mounted again: the kstat made anew),
    //    moves nothing; one gone is gone. The list is by name; a dataset
    //    without every counter is left out, one without its name is
    //    counted but not listed.
    {
        std::unique_ptr<budyk_zfs_ctx_c> ctx(new budyk_zfs_ctx_c());
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        budyk_zfs_c z;
        std::memset(&z, 0, sizeof(z));
        const uint64_t a = budyk_zfs_dataset_key("tank", 0x36);
        const uint64_t b = budyk_zfs_dataset_key("tank", 0x81);
        const uint64_t c = budyk_zfs_dataset_key("back", 0x36);

        budyk_zfs_datasets_begin(ctx.get(), 10000000000ULL);
        budyk_objset_c oa = objset("tank/www", 100, 1000000, 50, 2000000);
        budyk_objset_c ob = objset("tank/db", 10, 4096, 20, 8192);
        budyk_zfs_add_dataset(ctx.get(), &z, d.get(), a, &oa);
        budyk_zfs_add_dataset(ctx.get(), &z, d.get(), b, &ob);
        budyk_objset_c partial = objset("tank/half", 1, 1, 1, 1);
        partial.found &= ~BUDYK_OBJSET_NWRITTEN;
        budyk_zfs_add_dataset(ctx.get(), &z, d.get(), c, &partial);
        budyk_zfs_datasets_end(ctx.get(), &z, d.get());
        assert(z.datasets == 2 && d->ndatasets == 2);
        assert(std::strcmp(d->datasets[0].name, "tank/db") == 0);
        assert(std::strcmp(d->datasets[1].name, "tank/www") == 0);
        assert(d->datasets[1].read_bytes_per_sec == 0 && d->datasets[1].writes_per_sec == 0.0);
        assert(z.read_bytes_per_sec == 0 && z.write_bytes_per_sec == 0 && z.reads_per_sec == 0.0);
        assert(ctx->nds[ctx->ds_cur] == 2);

        // 2 s later: www read 1 MB in 100 reads, wrote 4 MB in 50 writes;
        // db is gone; back's dataset (no name: FreeBSD without the list)
        // is new; tank/db's number now has a counter that went back.
        std::memset(&z, 0, sizeof(z));
        d->ndatasets = 0;
        budyk_zfs_datasets_begin(ctx.get(), 12000000000ULL);
        oa = objset("tank/www", 200, 2000000, 100, 6000000);
        budyk_objset_c oc = objset(nullptr, 5, 5, 5, 5);
        ob = objset("tank/db", 1, 1, 30, 9000);           // reads went back
        budyk_zfs_add_dataset(ctx.get(), &z, d.get(), a, &oa);
        budyk_zfs_add_dataset(ctx.get(), &z, d.get(), c, &oc);
        budyk_zfs_add_dataset(ctx.get(), &z, d.get(), b, &ob);
        budyk_zfs_datasets_end(ctx.get(), &z, d.get());
        assert(z.datasets == 3 && d->ndatasets == 2);
        const budyk_dataset_c& db = d->datasets[0];
        const budyk_dataset_c& www = d->datasets[1];
        assert(std::strcmp(www.name, "tank/www") == 0);
        assert(www.read_bytes_per_sec == 500000 && www.write_bytes_per_sec == 2000000);
        assert(near(www.reads_per_sec, 50.0) && near(www.writes_per_sec, 25.0));
        assert(std::strcmp(db.name, "tank/db") == 0);
        assert(db.read_bytes_per_sec == 0 && near(db.reads_per_sec, 0.0));
        assert(db.write_bytes_per_sec == 404 && near(db.writes_per_sec, 5.0));
        assert(z.read_bytes_per_sec == 500000 && z.write_bytes_per_sec == 2000404);
        assert(near(z.reads_per_sec, 50.0) && near(z.writes_per_sec, 30.0));

        // A read not ended is not one: the next has the interval and the
        // counters of the last one ended.
        budyk_zfs_datasets_begin(ctx.get(), 13000000000ULL);
        budyk_objset_c junk = objset("tank/www", 999999, 999999, 999999, 999999);
        budyk_zfs_add_dataset(ctx.get(), &z, nullptr, a, &junk);
        std::memset(&z, 0, sizeof(z));
        budyk_zfs_datasets_begin(ctx.get(), 16000000000ULL);
        oa = objset("tank/www", 260, 2400000, 100, 6000000);
        budyk_zfs_add_dataset(ctx.get(), &z, nullptr, a, &oa);
        budyk_zfs_datasets_end(ctx.get(), &z, nullptr);
        assert(z.datasets == 1 && z.read_bytes_per_sec == 100000 && near(z.reads_per_sec, 15.0));
        assert(z.write_bytes_per_sec == 0 && z.writes_per_sec == 0.0);

        // A clock that went back between reads: no rates, as a first read.
        std::memset(&z, 0, sizeof(z));
        budyk_zfs_datasets_begin(ctx.get(), 15000000000ULL);
        oa = objset("tank/www", 300, 3000000, 100, 6000000);
        budyk_zfs_add_dataset(ctx.get(), &z, d.get(), a, &oa);
        budyk_zfs_datasets_end(ctx.get(), &z, d.get());
        assert(z.read_bytes_per_sec == 0 && z.reads_per_sec == 0.0);

        // Forgotten (ZFS unloaded): the next read is a first one.
        budyk_zfs_datasets_forget(ctx.get());
        std::memset(&z, 0, sizeof(z));
        budyk_zfs_datasets_begin(ctx.get(), 20000000000ULL);
        oa = objset("tank/www", 400, 4000000, 100, 6000000);
        budyk_zfs_add_dataset(ctx.get(), &z, nullptr, a, &oa);
        budyk_zfs_datasets_end(ctx.get(), &z, nullptr);
        assert(z.datasets == 1 && z.read_bytes_per_sec == 0 && z.reads_per_sec == 0.0);
    }

    // 10. More datasets than the lists hold (BUDYK_MAX_ENTITIES listed)
    //     and than the totals follow (BUDYK_MAX_COUNTED): every one is
    //     counted; past the first BUDYK_MAX_COUNTED a dataset's counters
    //     are not kept, so it moves nothing at the next read. The
    //     counters are found by key whatever the order they come in.
    {
        std::unique_ptr<budyk_zfs_ctx_c> ctx(new budyk_zfs_ctx_c());
        std::unique_ptr<budyk_detail_c> d(new budyk_detail_c());
        const uint32_t kMany = BUDYK_MAX_COUNTED + 10;
        for (int round = 0; round < 2; ++round) {
            budyk_zfs_c z;
            std::memset(&z, 0, sizeof(z));
            d->ndatasets = 0;
            budyk_zfs_datasets_begin(ctx.get(), round == 0 ? 1000000000ULL : 2000000000ULL);
            for (uint32_t k = 0; k < kMany; ++k) {
                // The second round in the other order.
                const uint32_t i = round == 0 ? k : kMany - 1 - k;
                char name[32];
                std::snprintf(name, sizeof(name), "tank/d%05u", i);
                budyk_objset_c o = objset(name, 0, (uint64_t)round * 1000, 0, 0);
                budyk_zfs_add_dataset(ctx.get(), &z, d.get(), budyk_zfs_dataset_key("tank", i), &o);
            }
            budyk_zfs_datasets_end(ctx.get(), &z, d.get());
            assert(z.datasets == kMany && d->ndatasets == BUDYK_MAX_ENTITIES);
            assert(ctx->nds[ctx->ds_cur] == BUDYK_MAX_COUNTED);
            for (uint32_t i = 1; i < d->ndatasets; ++i) {
                assert(std::strcmp(d->datasets[i - 1].name, d->datasets[i].name) < 0);
            }
            if (round == 1) {
                // The first round kept d00000 .. d01023: they move, in
                // whatever order they come; the ten past them do not.
                assert(z.read_bytes_per_sec == (uint64_t)BUDYK_MAX_COUNTED * 1000);
                // Listed: the first BUDYK_MAX_ENTITIES that came (d01033
                // down to d00778), by name.
                assert(std::strcmp(d->datasets[0].name, "tank/d00778") == 0);
                assert(d->datasets[0].read_bytes_per_sec == 1000);
                const budyk_dataset_c& last = d->datasets[BUDYK_MAX_ENTITIES - 1];
                assert(std::strcmp(last.name, "tank/d01033") == 0 && last.read_bytes_per_sec == 0);
            }
        }
    }

    std::printf("test_zfs_common: PASS\n");
    return 0;
}
