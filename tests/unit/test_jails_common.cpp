// SPDX-License-Identifier: BSD-3-Clause
// The jails' sums (src/collector/jails_common.c), driven as FreeBSD's
// collector drives them: each jail, each jailed process, the CPU % from
// the change in each process's CPU time. On both platforms.

#include "core/sample_c.h"

#include <cassert>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

constexpr uint64_t kSec = 1000000000ULL;   // ns
constexpr uint64_t kUs  = 1000000ULL;      // µs in a second

} // namespace

int main() {
    auto ctx = std::make_unique<budyk_jails_ctx_c>();
    auto d   = std::make_unique<budyk_detail_c>();
    std::memset(ctx.get(), 0, sizeof(*ctx));
    std::memset(d.get(), 0, sizeof(*d));
    budyk_jails_c j{};

    // 1. The first read: the jails by jid whatever order they come in,
    //    their processes and memory, and no CPU % yet (a baseline). A
    //    process of a jail not in the list (jid 99) counts in the totals.
    {
        budyk_jails_begin(ctx.get(), &j, d.get(), 1 * kSec, 10 * kUs);
        budyk_jails_add_jail(&j, d.get(), 3, "www", "www.example", "/jails/www", 1);
        budyk_jails_add_jail(&j, d.get(), 1, "db", "db.example", "/jails/db", 0);
        // pids in descending order: the read is sorted for the next one.
        budyk_jails_add_proc(ctx.get(), &j, d.get(), 1, 100, 2 * kUs, 5 * kUs, 1u << 20);
        budyk_jails_add_proc(ctx.get(), &j, d.get(), 3, 50, 3 * kUs, 1 * kUs, 2u << 20);
        budyk_jails_add_proc(ctx.get(), &j, d.get(), 99, 7, 4 * kUs, 1 * kUs, 4u << 20);
        budyk_jails_end(ctx.get(), &j, d.get(), 2);
        assert(ctx->baseline == 1);
        assert(j.count == 2 && j.vnet == 1 && j.processes == 3);
        assert(j.rss_bytes == (7u << 20) && j.cpu_percent == 0.0);
        assert(d->njails == 2);
        assert(d->jails[0].jid == 1 && std::strcmp(d->jails[0].name, "db") == 0);
        assert(std::strcmp(d->jails[0].hostname, "db.example") == 0 && d->jails[0].vnet == 0);
        assert(d->jails[0].processes == 1 && d->jails[0].rss_bytes == (1u << 20));
        assert(d->jails[1].jid == 3 && std::strcmp(d->jails[1].path, "/jails/www") == 0);
        assert(d->jails[1].vnet == 1 && d->jails[1].processes == 1);
        assert(d->jails[0].cpu_percent == 0.0 && d->jails[1].cpu_percent == 0.0);
    }

    // 2. Two seconds later, on two CPUs (4 s of CPU time in all): pid
    //    100 used 1 s more (25 %); pid 50 ended (nothing); pid 60 started
    //    since the last read, all its 0.4 s counts (10 %); pid 7 was
    //    reused by a process started since (its 0.2 s, 5 %); pid 200 was
    //    there before the last read but not in a jail then (jail_attach
    //    since, or past the tracker): nothing this time.
    {
        budyk_jails_begin(ctx.get(), &j, d.get(), 3 * kSec, 12 * kUs);
        budyk_jails_add_jail(&j, d.get(), 1, "db", "db.example", "/jails/db", 0);
        budyk_jails_add_jail(&j, d.get(), 3, "www", "www.example", "/jails/www", 1);
        budyk_jails_add_proc(ctx.get(), &j, d.get(), 1, 100, 2 * kUs, 6 * kUs, 1u << 20);
        budyk_jails_add_proc(ctx.get(), &j, d.get(), 3, 60, 11 * kUs, 400000, 1u << 20);
        budyk_jails_add_proc(ctx.get(), &j, d.get(), 99, 7, 11 * kUs + 500000, 200000, 0);
        budyk_jails_add_proc(ctx.get(), &j, d.get(), 3, 200, 5 * kUs, 3 * kUs, 0);
        budyk_jails_end(ctx.get(), &j, d.get(), 2);
        assert(ctx->baseline == 0);
        assert(j.processes == 4 && j.rss_bytes == (2u << 20));
        assert(near(j.cpu_percent, 40.0));
        assert(near(d->jails[0].cpu_percent, 25.0));
        assert(near(d->jails[1].cpu_percent, 10.0));
        assert(d->jails[1].processes == 2);
    }

    // 3. A second later: pid 200 is followed now (0.5 s more: 25 % of 2
    //    CPUs over 1 s), pid 100's time went back (another process with
    //    the same pid and start cannot be: nothing, not a wrap); more
    //    than all the CPUs is cut to 100 %.
    {
        budyk_jails_begin(ctx.get(), &j, d.get(), 4 * kSec, 13 * kUs);
        budyk_jails_add_jail(&j, d.get(), 3, "www", "", "", 1);
        budyk_jails_add_jail(&j, d.get(), 1, "db", "", "", 0);
        budyk_jails_add_proc(ctx.get(), &j, d.get(), 3, 200, 5 * kUs, 3 * kUs + 500000, 0);
        budyk_jails_add_proc(ctx.get(), &j, d.get(), 1, 100, 2 * kUs, 1 * kUs, 0);
        budyk_jails_end(ctx.get(), &j, d.get(), 2);
        assert(near(j.cpu_percent, 25.0) && near(d->jails[1].cpu_percent, 25.0));
        assert(d->jails[0].cpu_percent == 0.0);

        budyk_jails_begin(ctx.get(), &j, d.get(), 5 * kSec, 14 * kUs);
        budyk_jails_add_jail(&j, d.get(), 3, "www", "", "", 1);
        budyk_jails_add_proc(ctx.get(), &j, d.get(), 3, 200, 5 * kUs, 10 * kUs, 0);
        budyk_jails_end(ctx.get(), &j, d.get(), 2);
        assert(j.cpu_percent == 100.0 && d->jails[0].cpu_percent == 100.0);
    }

    // 4. A read at the same time as the last (or before it: the clock
    //    stepped back) has no interval: a baseline again, no CPU %.
    {
        budyk_jails_begin(ctx.get(), &j, d.get(), 5 * kSec, 15 * kUs);
        budyk_jails_add_jail(&j, d.get(), 3, "www", "", "", 1);
        budyk_jails_add_proc(ctx.get(), &j, d.get(), 3, 200, 5 * kUs, 11 * kUs, 0);
        budyk_jails_end(ctx.get(), &j, d.get(), 2);
        assert(ctx->baseline == 1 && j.cpu_percent == 0.0 && d->jails[0].cpu_percent == 0.0);
    }

    // 5. No list (d NULL: jails.list not asked for): the totals alone.
    {
        budyk_jails_begin(ctx.get(), &j, nullptr, 6 * kSec, 16 * kUs);
        budyk_jails_add_jail(&j, nullptr, 3, "www", "", "", 1);
        budyk_jails_add_proc(ctx.get(), &j, nullptr, 3, 200, 5 * kUs, 11 * kUs + 250000, 8);
        budyk_jails_end(ctx.get(), &j, nullptr, 1);
        assert(ctx->baseline == 0 && j.count == 1 && j.processes == 1 && j.rss_bytes == 8);
        assert(near(j.cpu_percent, 25.0));
    }

    // 6. More jails than a list holds: all counted, BUDYK_MAX_ENTITIES
    //    listed (the lowest jids), a process of one past them in the
    //    totals only. A name past 255 bytes is cut.
    {
        const std::string longname(300, 'n');
        budyk_jails_begin(ctx.get(), &j, d.get(), 7 * kSec, 17 * kUs);
        for (uint32_t k = BUDYK_MAX_ENTITIES + 10; k >= 1; --k) {
            char name[16];
            std::snprintf(name, sizeof(name), "j%u", k);
            budyk_jails_add_jail(&j, d.get(), k, k == 1 ? longname.c_str() : name, "", "", 0);
        }
        budyk_jails_add_proc(ctx.get(), &j, d.get(), BUDYK_MAX_ENTITIES + 5, 300, 17 * kUs, 0, 1);
        budyk_jails_add_proc(ctx.get(), &j, d.get(), 2, 301, 17 * kUs, 0, 2);
        budyk_jails_end(ctx.get(), &j, d.get(), 1);
        assert(j.count == BUDYK_MAX_ENTITIES + 10 && d->njails == BUDYK_MAX_ENTITIES);
        assert(j.processes == 2 && j.rss_bytes == 3);
        // The list holds the first BUDYK_MAX_ENTITIES that came (FreeBSD's
        // walk gives the lowest jids first), in jid order.
        for (uint32_t k = 1; k < d->njails; ++k) assert(d->jails[k - 1].jid < d->jails[k].jid);
        assert(d->jails[0].jid == 11 && d->jails[d->njails - 1].jid == BUDYK_MAX_ENTITIES + 10);
        // jid 2 came past the list: its process counts in the totals only.
        uint32_t listed = 0;
        for (uint32_t k = 0; k < d->njails; ++k) listed += d->jails[k].processes;
        assert(listed == 1);

        budyk_jails_begin(ctx.get(), &j, d.get(), 8 * kSec, 18 * kUs);
        budyk_jails_add_jail(&j, d.get(), 1, longname.c_str(), longname.c_str(), longname.c_str(), 0);
        budyk_jails_end(ctx.get(), &j, d.get(), 1);
        assert(d->njails == 1 && std::strlen(d->jails[0].name) == 255);
        assert(std::strlen(d->jails[0].hostname) == 255 && std::strlen(d->jails[0].path) == 255);
    }

    // 7. The reads grow as jailed processes come, to
    //    BUDYK_MAX_TRACKED_PROCS: past that a process is not followed (no
    //    CPU % for it the next time); a context freed is a first read
    //    again. A host without jails allocates nothing.
    {
        budyk_jails_ctx_free(ctx.get());
        assert(ctx->procs[0] == nullptr && ctx->procs[1] == nullptr && ctx->cap == 0);
        budyk_jails_begin(ctx.get(), &j, d.get(), 10 * kSec, 20 * kUs);
        budyk_jails_add_jail(&j, d.get(), 1, "big", "", "", 0);
        budyk_jails_end(ctx.get(), &j, d.get(), 1);
        assert(ctx->cap == 0 && ctx->procs[0] == nullptr);

        const int32_t many = BUDYK_MAX_TRACKED_PROCS + 100;
        auto read = [&](uint64_t s, uint64_t cpu) {
            budyk_jails_begin(ctx.get(), &j, d.get(), s * kSec, (s + 10) * kUs);
            budyk_jails_add_jail(&j, d.get(), 1, "big", "", "", 0);
            for (int32_t pid = many; pid >= 1; --pid) {   // the last ones past the cap
                budyk_jails_add_proc(ctx.get(), &j, d.get(), 1, pid, 1 * kUs, cpu, 0);
            }
            budyk_jails_end(ctx.get(), &j, d.get(), BUDYK_MAX_TRACKED_PROCS + 100);
        };
        read(11, 0);
        assert(ctx->baseline == 0 && ctx->cap == BUDYK_MAX_TRACKED_PROCS);
        assert(ctx->nprocs[ctx->cur] == BUDYK_MAX_TRACKED_PROCS && j.processes == uint32_t(many));
        // A second later each used 1 s of CPU: the followed ones count,
        // on as many CPUs as processes: 8192 of 8292 CPUs busy.
        read(12, 1 * kUs);
        assert(near(j.cpu_percent, 100.0 * BUDYK_MAX_TRACKED_PROCS / (BUDYK_MAX_TRACKED_PROCS + 100)));
        // The ones followed are the first that came (pids many down to 101).
        assert(ctx->procs[ctx->cur][0].pid == 101);
        budyk_jails_ctx_free(ctx.get());
    }

    // 9. The names: rctl(8)'s, and each limit's.
    {
        assert(std::strcmp(budyk_racct_name(BUDYK_RACCT_MEMORYUSE), "memoryuse") == 0);
        assert(std::strcmp(budyk_racct_name(BUDYK_RACCT_WRITEIOPS), "writeiops") == 0);
        assert(std::strcmp(budyk_racct_limit_name(BUDYK_RACCT_PCPU), "pcpu_limit") == 0);
        assert(budyk_racct_name(BUDYK_RACCT_COUNT) == nullptr && budyk_racct_name(-1) == nullptr);
        assert(budyk_racct_limit_name(BUDYK_RACCT_COUNT) == nullptr);
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
            const std::string lim = std::string(budyk_racct_name(r)) + "_limit";
            assert(lim == budyk_racct_limit_name(r));
        }
    }

    // 10. A jail's usage as rctl_get_racct(2) writes it (FreeBSD 14.5's,
    //     a jail with two sleeps): the resources budyk reads, the rest
    //     skipped; a negative amount 0; text not of that form refused,
    //     the usage as it was.
    {
        uint64_t u[BUDYK_RACCT_COUNT];
        for (auto& x : u) x = 7;
        const char* text =
            "cputime=0,datasize=8192,stacksize=0,coredumpsize=0,memoryuse=4251648,memorylocked=0,"
            "maxproc=2,openfiles=0,vmemoryuse=28131328,pseudoterminals=0,swapuse=12029952,nthr=2,"
            "msgqqueued=0,msgqsize=0,nmsgq=0,nsem=0,nsemop=0,nshm=0,shmsize=0,wallclock=3,pcpu=-1,"
            "readbps=1048576,writebps=9223372036854775807,readiops=3,writeiops=4";
        assert(budyk_racct_parse_usage(text, u) == BUDYK_RACCT_COUNT);
        assert(u[BUDYK_RACCT_MEMORYUSE] == 4251648 && u[BUDYK_RACCT_VMEMORYUSE] == 28131328);
        assert(u[BUDYK_RACCT_SWAPUSE] == 12029952 && u[BUDYK_RACCT_MAXPROC] == 2);
        assert(u[BUDYK_RACCT_NTHR] == 2 && u[BUDYK_RACCT_OPENFILES] == 0 && u[BUDYK_RACCT_PCPU] == 0);
        assert(u[BUDYK_RACCT_READBPS] == 1048576 && u[BUDYK_RACCT_WRITEBPS] == 9223372036854775807ULL);
        assert(u[BUDYK_RACCT_READIOPS] == 3 && u[BUDYK_RACCT_WRITEIOPS] == 4);
        // Some of them (an older kernel's, a later one's order): those.
        for (auto& x : u) x = 7;
        assert(budyk_racct_parse_usage("newthing=5,memoryuse=10,memoryuse=11", u) == 1);
        assert(u[BUDYK_RACCT_MEMORYUSE] == 11 && u[BUDYK_RACCT_NTHR] == 7);
        assert(budyk_racct_parse_usage("cputime=1", u) == 0);
        for (const char* bad : {"", "memoryuse", "memoryuse=", "=5", "memoryuse=1x", "memoryuse=1,",
                                "memoryuse=--1", "memoryuse=-", "memoryuse=1,,nthr=2",
                                "memoryuse=9223372036854775808", "memoryuse=1 "}) {
            for (auto& x : u) x = 7;
            assert(budyk_racct_parse_usage(bad, u) == -EINVAL);
            for (const auto& x : u) assert(x == 7);
        }
        assert(budyk_racct_parse_usage(nullptr, u) == -EINVAL);
        assert(budyk_racct_parse_usage("memoryuse=1", nullptr) == -EINVAL);
    }

    // 11. The rules of every jail, as rctl_get_rules(2) writes them for
    //     `jail:` (FreeBSD 14.5's, and more): each jail's own that
    //     enforce, the lowest of each resource; log and devctl, per
    //     process, another jail's, a resource budyk does not read and
    //     what is not a rule skipped; a jail without any has none.
    {
        d->njails = 0;
        budyk_jails_c j2{};
        budyk_jails_add_jail(&j2, d.get(), 1, "probe1", "", "/", 0);
        budyk_jails_add_jail(&j2, d.get(), 2, "probe_two", "", "/", 0);
        budyk_jails_add_jail(&j2, d.get(), 3, "a,b", "", "/", 0);
        budyk_jails_add_jail(&j2, d.get(), 4, "quiet", "", "/", 0);
        budyk_jails_add_jail(&j2, d.get(), 5, "probe", "", "/", 0);
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
            assert(d->jails[0].racct_limit[r] == BUDYK_RACCT_NO_LIMIT);   // none until read
        }
        const char* rules =
            "jail:probe_two:vmemoryuse:deny=2147483648,"
            "jail:probe1:readbps:throttle=10485760,"
            "jail:probe1:openfiles:sigterm=5000,"
            "jail:probe1:memoryuse:log=134217728,"
            "jail:probe1:maxproc:deny=40,"
            "jail:probe1:pcpu:deny=50,"
            "jail:probe1:memoryuse:deny=1073741824/process,"
            "jail:probe1:openfiles:deny=10/process,"     // lower, but each process's
            "jail:probe1:memoryuse:deny=268435456,"
            "jail:probe1:memoryuse:sigkill=536870912,"   // higher: the deny stays
            "jail:probe1:nthr:devctl=10,"
            "jail:probe1:shmsize:deny=1,"
            "jail:probe1:maxproc:deny=-1,"
            "jail:probe1:maxproc:deny=x,"
            "jail:probe1:maxproc:=3,"
            "jail:probe1:maxproc,"
            "jail:probe1:maxproc:deny=3:more,"
            "jail:nosuch:maxproc:deny=1,"
            "user:root:maxproc:deny=10,"
            "jail::maxproc:deny=2,"
            "jail:a,b:maxproc:deny=2,"
            "jail:probe1:writeiops:deny=0";
        assert(budyk_racct_apply_rules(d.get(), rules) == 8);
        const budyk_jail_c& p1 = d->jails[0];
        assert(std::strcmp(p1.name, "probe1") == 0);
        assert(p1.racct_limit[BUDYK_RACCT_MEMORYUSE] == 268435456);
        assert(p1.racct_limit[BUDYK_RACCT_MAXPROC] == 40);
        assert(p1.racct_limit[BUDYK_RACCT_PCPU] == 50);
        assert(p1.racct_limit[BUDYK_RACCT_OPENFILES] == 5000);
        assert(p1.racct_limit[BUDYK_RACCT_READBPS] == 10485760);
        assert(p1.racct_limit[BUDYK_RACCT_WRITEIOPS] == 0);
        assert(p1.racct_limit[BUDYK_RACCT_NTHR] == BUDYK_RACCT_NO_LIMIT);
        assert(p1.racct_limit[BUDYK_RACCT_VMEMORYUSE] == BUDYK_RACCT_NO_LIMIT);
        assert(d->jails[1].racct_limit[BUDYK_RACCT_VMEMORYUSE] == 2147483648ULL);
        assert(d->jails[1].racct_limit[BUDYK_RACCT_MEMORYUSE] == BUDYK_RACCT_NO_LIMIT);
        for (uint32_t i = 2; i < 5; ++i) {   // a,b (cannot be told apart), quiet, probe
            for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
                assert(d->jails[i].racct_limit[r] == BUDYK_RACCT_NO_LIMIT);
            }
        }
        // Read again: the limits are this read's, a rule removed gone.
        assert(budyk_racct_apply_rules(d.get(), "jail:probe1:pcpu:deny=75") == 1);
        assert(p1.racct_limit[BUDYK_RACCT_PCPU] == 75);
        assert(p1.racct_limit[BUDYK_RACCT_MEMORYUSE] == BUDYK_RACCT_NO_LIMIT);
        assert(d->jails[1].racct_limit[BUDYK_RACCT_VMEMORYUSE] == BUDYK_RACCT_NO_LIMIT);
        assert(budyk_racct_apply_rules(d.get(), "") == 0);
        assert(p1.racct_limit[BUDYK_RACCT_PCPU] == BUDYK_RACCT_NO_LIMIT);
        assert(budyk_racct_apply_rules(d.get(), nullptr) == 0);
        assert(budyk_racct_apply_rules(nullptr, rules) == 0);
        // A full list: each jail by name, whichever order they came in.
        d->njails = 0;
        char name[32];
        for (uint32_t i = 0; i < BUDYK_MAX_ENTITIES; ++i) {
            std::snprintf(name, sizeof(name), "j%03u", (BUDYK_MAX_ENTITIES - 1 - i) * 7 % BUDYK_MAX_ENTITIES);
            budyk_jails_add_jail(&j2, d.get(), i + 1, name, "", "/", 0);
        }
        std::string all;
        for (uint32_t i = 0; i < BUDYK_MAX_ENTITIES; ++i) {
            std::snprintf(name, sizeof(name), "j%03u", i);
            all += std::string(all.empty() ? "" : ",") + "jail:" + name + ":maxproc:deny=" +
                   std::to_string(1000 + i);
        }
        assert(budyk_racct_apply_rules(d.get(), all.c_str()) == int(BUDYK_MAX_ENTITIES));
        for (uint32_t i = 0; i < BUDYK_MAX_ENTITIES; ++i) {
            const unsigned long k = std::strtoul(d->jails[i].name + 1, nullptr, 10);
            assert(d->jails[i].racct_limit[BUDYK_RACCT_MAXPROC] == 1000 + k);
        }
        d->njails = 0;
    }

    // 8. The VNET jails' traffic: rates between two reads of a jail's
    //    counters, by jid; none on the first, nor when its interfaces
    //    changed, a counter went back, the read failed or the jail is not
    //    a VNET one; the next read goes on from this one.
    {
        d->njails = 0;
        budyk_jails_c j3{};
        budyk_jails_add_jail(&j3, d.get(), 2, "a", "", "/", 1);
        budyk_jails_add_jail(&j3, d.get(), 5, "b", "", "/", 1);
        budyk_jails_add_jail(&j3, d.get(), 9, "host", "", "/", 0);
        auto rd = [](uint32_t jid, uint64_t at, uint64_t id, uint64_t rx, uint64_t tx,
                     uint64_t rxp, uint64_t txp, int32_t err) {
            budyk_jail_net_c v{};
            v.jid = jid; v.at_ns = at; v.ifaces_id = id; v.rx_bytes = rx; v.tx_bytes = tx;
            v.rx_packets = rxp; v.tx_packets = txp; v.err = err;
            return v;
        };
        const budyk_jail_c& a = d->jails[0];
        const budyk_jail_c& b = d->jails[1];
        const budyk_jail_c& h = d->jails[2];
        budyk_jail_net_c r1[] = {rd(2, 10 * kSec, 7, 1000, 2000, 10, 20, 0),
                                 rd(5, 10 * kSec, 8, 500, 500, 5, 5, 0),
                                 rd(9, 10 * kSec, 9, 1, 1, 1, 1, 0)};
        d->jails[0].has_net = 1;                // stale: cleared
        d->jails[0].rx_bytes_per_sec = 77;
        budyk_jails_net_apply(ctx.get(), d.get(), r1, 3);
        assert(a.has_net == 0 && a.rx_bytes_per_sec == 0 && b.has_net == 0);

        // Two seconds on; 5's interfaces are others; 9 is no VNET jail.
        budyk_jail_net_c r2[] = {rd(2, 12 * kSec, 7, 5000, 3000, 15, 23, 0),
                                 rd(5, 12 * kSec, 80, 900, 900, 9, 9, 0),
                                 rd(9, 12 * kSec, 9, 9000, 9000, 9, 9, 0)};
        budyk_jails_net_apply(ctx.get(), d.get(), r2, 3);
        assert(a.has_net == 1 && a.rx_bytes_per_sec == 2000 && a.tx_bytes_per_sec == 500);
        assert(near(a.rx_packets_per_sec, 2.5) && near(a.tx_packets_per_sec, 1.5));
        assert(b.has_net == 0 && b.rx_bytes_per_sec == 0);
        assert(h.has_net == 0 && h.rx_bytes_per_sec == 0);

        // 2's counter went back (a driver's reset); 5 goes on from r2,
        // with no traffic: a reading of 0, not none.
        budyk_jail_net_c r3[] = {rd(2, 13 * kSec, 7, 4000, 3100, 16, 24, 0),
                                 rd(5, 13 * kSec, 80, 900, 900, 9, 9, 0)};
        budyk_jails_net_apply(ctx.get(), d.get(), r3, 2);
        assert(a.has_net == 0 && b.has_net == 1 && b.rx_bytes_per_sec == 0);

        // 2 did not read, and then does: a first read again.
        budyk_jail_net_c r4[] = {rd(2, 14 * kSec, 0, 0, 0, 0, 0, ETIMEDOUT),
                                 rd(5, 14 * kSec, 80, 1900, 900, 9, 9, 0)};
        budyk_jails_net_apply(ctx.get(), d.get(), r4, 2);
        assert(a.has_net == 0 && b.has_net == 1 && b.rx_bytes_per_sec == 1000);
        budyk_jail_net_c r5[] = {rd(2, 15 * kSec, 7, 4100, 3100, 16, 24, 0)};
        budyk_jails_net_apply(ctx.get(), d.get(), r5, 1);
        assert(a.has_net == 0 && b.has_net == 0);
        budyk_jail_net_c r6[] = {rd(2, 15 * kSec + kSec / 2, 7, 4150, 3100, 16, 24, 0)};
        budyk_jails_net_apply(ctx.get(), d.get(), r6, 1);
        assert(a.has_net == 1 && a.rx_bytes_per_sec == 100);

        // The same instant twice: no interval, no rate.
        budyk_jails_net_apply(ctx.get(), d.get(), r6, 1);
        assert(a.has_net == 0);

        // Ticks without the list between: the next read is a first one,
        // and the reply owed from before them is not used.
        ctx->net_owed = 1;
        budyk_jails_net_forget(ctx.get());
        assert(ctx->net_drop == 1);
        ctx->net_owed = 0;
        budyk_jails_net_forget(ctx.get());
        assert(ctx->net_drop == 0);
        budyk_jail_net_c r7[] = {rd(2, 60 * kSec, 7, 90000, 3100, 16, 24, 0)};
        budyk_jails_net_apply(ctx.get(), d.get(), r7, 1);
        assert(a.has_net == 0);

        // No reads clear the rates; a full list and one past it.
        budyk_jail_net_c r8[] = {rd(2, 61 * kSec, 7, 90100, 3100, 16, 24, 0)};
        budyk_jails_net_apply(ctx.get(), d.get(), r8, 1);
        assert(a.has_net == 1);
        budyk_jails_net_apply(ctx.get(), d.get(), nullptr, 5);
        assert(a.has_net == 0);
        d->njails = 0;
        std::vector<budyk_jail_net_c> all;
        for (uint32_t i = 0; i < BUDYK_MAX_ENTITIES + 1; ++i) {
            budyk_jails_add_jail(&j3, d.get(), i + 1, "x", "", "/", 1);
            all.push_back(rd(i + 1, 70 * kSec, 1, i, 0, 0, 0, 0));
        }
        budyk_jails_net_apply(ctx.get(), d.get(), all.data(), BUDYK_MAX_ENTITIES + 1);
        for (uint32_t i = 0; i < all.size(); ++i) { all[i].at_ns = 71 * kSec; all[i].rx_bytes += i; }
        budyk_jails_net_apply(ctx.get(), d.get(), all.data(), BUDYK_MAX_ENTITIES + 1);
        for (uint32_t i = 0; i < BUDYK_MAX_ENTITIES; ++i) {
            assert(d->jails[i].has_net == 1 && d->jails[i].rx_bytes_per_sec == i);
        }
        budyk_jails_net_apply(ctx.get(), nullptr, all.data(), 3);
        budyk_jails_net_apply(nullptr, d.get(), all.data(), 3);
        d->njails = 0;
    }

#if defined(BUDYK_LINUX)
    // 9. Linux has no jails: present 0 and zeros, no list, never a
    //    baseline (the group is a rate's only on FreeBSD).
    {
        budyk_sample_c s;
        std::memset(&s, 0xAB, sizeof(s));
        d->njails = 5;
        ctx->baseline = 1;
        assert(budyk_collect_jails_linux(ctx.get(), &s, d.get()) == 0);
        assert(s.jails.present == 0 && s.jails.count == 0 && s.jails.cpu_percent == 0.0);
        assert(d->njails == 0 && ctx->baseline == 0);
        assert(budyk_collect_jails_linux(nullptr, &s, d.get()) < 0);
    }
#endif

    budyk_jails_ctx_free(ctx.get());
    budyk_jails_ctx_free(nullptr);
    std::printf("test_jails_common: PASS\n");
    return 0;
}
