/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/jails_common.c — the jails' sums, whatever lists them: each
 * jail, and what the processes in it use; the kernel's RACCT text read
 * into each jail's usage and limits. FreeBSD's collector drives it
 * (collector/freebsd/jails.c); the tests drive it with their own. */

#include "core/sample_c.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void budyk_jails_begin(budyk_jails_ctx_c* ctx, budyk_jails_c* j, budyk_detail_c* d,
                       uint64_t now_ns, uint64_t up_us) {
    memset(j, 0, sizeof(*j));
    if (d != NULL) d->njails = 0;
    ctx->now_ns    = now_ns;
    ctx->now_up_us = up_us;
    ctx->cpu_us    = 0;
    ctx->nprocs[1 - ctx->cur] = 0;
}

void budyk_jails_add_jail(budyk_jails_c* j, budyk_detail_c* d, uint32_t jid, const char* name,
                          const char* hostname, const char* path, int vnet) {
    ++j->count;
    if (vnet) ++j->vnet;
    if (d == NULL || d->njails >= BUDYK_MAX_ENTITIES) return;
    /* By jid: jail_get(2)'s walk gives them so; kept so whatever comes. */
    uint32_t at = d->njails;
    while (at > 0 && d->jails[at - 1].jid > jid) --at;
    memmove(&d->jails[at + 1], &d->jails[at], (size_t)(d->njails - at) * sizeof(d->jails[0]));
    ++d->njails;
    budyk_jail_c* x = &d->jails[at];
    memset(x, 0, sizeof(*x));
    x->jid  = jid;
    x->vnet = vnet ? 1 : 0;
    snprintf(x->name, sizeof(x->name), "%s", name != NULL ? name : "");
    snprintf(x->hostname, sizeof(x->hostname), "%s", hostname != NULL ? hostname : "");
    snprintf(x->path, sizeof(x->path), "%s", path != NULL ? path : "");
    for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) x->racct_limit[r] = BUDYK_RACCT_NO_LIMIT;
}

/* The jail `jid` in d's list, or NULL. */
static budyk_jail_c* find_jail(budyk_detail_c* d, uint32_t jid) {
    if (d == NULL) return NULL;
    uint32_t lo = 0, hi = d->njails;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (d->jails[mid].jid < jid) lo = mid + 1; else hi = mid;
    }
    return lo < d->njails && d->jails[lo].jid == jid ? &d->jails[lo] : NULL;
}

/* Room for more processes in both reads: twice as many, from 64, at
 * most BUDYK_MAX_TRACKED_PROCS. Past that, or without the memory, a
 * process is not followed (no CPU % for it next time). */
static void grow(budyk_jails_ctx_c* ctx) {
    if (ctx->cap >= BUDYK_MAX_TRACKED_PROCS) return;
    uint32_t cap = ctx->cap == 0 ? 64 : ctx->cap * 2;
    if (cap > BUDYK_MAX_TRACKED_PROCS) cap = BUDYK_MAX_TRACKED_PROCS;
    for (int k = 0; k < 2; ++k) {
        budyk_jail_proc_c* p = (budyk_jail_proc_c*)realloc(ctx->procs[k], (size_t)cap * sizeof(*p));
        if (p == NULL) return;   /* the other keeps its size: cap is the smaller */
        ctx->procs[k] = p;
    }
    ctx->cap = cap;
}

void budyk_jails_ctx_free(budyk_jails_ctx_c* ctx) {
    if (ctx == NULL) return;
    free(ctx->procs[0]);
    free(ctx->procs[1]);
    free(ctx->racct_rules);
    free(ctx->net_prev);
#ifdef BUDYK_FREEBSD
    budyk_jail_net_stop(ctx);
#endif
    memset(ctx, 0, sizeof(*ctx));
}

void budyk_jails_net_forget(budyk_jails_ctx_c* ctx) {
    ctx->nnet_prev = 0;
    ctx->net_drop  = ctx->net_owed;
}

/* The rate of a counter that went from `prev` to `now` in `dns` ns. */
static double net_rate(uint64_t now, uint64_t prev, uint64_t dns) {
    return (double)(now - prev) * 1e9 / (double)dns;
}

static uint64_t net_bytes(uint64_t now, uint64_t prev, uint64_t dns) {
    const double v = net_rate(now, prev, dns);
    return v >= 1.8e19 ? UINT64_MAX : (uint64_t)v;
}

void budyk_jails_net_apply(budyk_jails_ctx_c* ctx, budyk_detail_c* d,
                           const budyk_jail_net_c* v, uint32_t n) {
    if (ctx == NULL) return;
    if (v == NULL) n = 0;
    if (n > BUDYK_MAX_ENTITIES) n = BUDYK_MAX_ENTITIES;
    for (uint32_t i = 0; d != NULL && i < d->njails; ++i) {
        budyk_jail_c* x = &d->jails[i];
        x->has_net = 0;
        x->rx_bytes_per_sec   = x->tx_bytes_per_sec   = 0;
        x->rx_packets_per_sec = x->tx_packets_per_sec = 0;
    }
    if (ctx->net_prev == NULL && n > 0) {
        ctx->net_prev = (budyk_jail_net_c*)malloc(BUDYK_MAX_ENTITIES * sizeof(*ctx->net_prev));
        ctx->nnet_prev = 0;
        if (ctx->net_prev == NULL) return;   /* no rates without a previous read */
    }
    uint32_t p = 0;                          /* both by jid */
    for (uint32_t i = 0; i < n; ++i) {
        const budyk_jail_net_c* now = &v[i];
        if (now->err != 0) continue;
        while (p < ctx->nnet_prev && ctx->net_prev[p].jid < now->jid) ++p;
        if (p == ctx->nnet_prev || ctx->net_prev[p].jid != now->jid) continue;
        const budyk_jail_net_c* was = &ctx->net_prev[p];
        if (now->ifaces_id != was->ifaces_id || now->at_ns <= was->at_ns ||
            now->rx_bytes < was->rx_bytes || now->tx_bytes < was->tx_bytes ||
            now->rx_packets < was->rx_packets || now->tx_packets < was->tx_packets) continue;
        budyk_jail_c* x = find_jail(d, now->jid);
        if (x == NULL || x->vnet == 0) continue;
        const uint64_t dns = now->at_ns - was->at_ns;
        x->has_net = 1;
        x->rx_bytes_per_sec   = net_bytes(now->rx_bytes, was->rx_bytes, dns);
        x->tx_bytes_per_sec   = net_bytes(now->tx_bytes, was->tx_bytes, dns);
        x->rx_packets_per_sec = net_rate(now->rx_packets, was->rx_packets, dns);
        x->tx_packets_per_sec = net_rate(now->tx_packets, was->tx_packets, dns);
    }
    /* This read is the next one's previous: those that read, by jid. */
    uint32_t kept = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (v[i].err != 0 || (kept > 0 && ctx->net_prev[kept - 1].jid >= v[i].jid)) continue;
        ctx->net_prev[kept++] = v[i];
    }
    ctx->nnet_prev = kept;
}

/* The previous read of pid `pid` started at `start`, or NULL. */
static const budyk_jail_proc_c* find_prev(const budyk_jails_ctx_c* ctx, int32_t pid, uint64_t start) {
    const budyk_jail_proc_c* v = ctx->procs[ctx->cur];
    uint32_t lo = 0, hi = ctx->nprocs[ctx->cur];
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (v[mid].pid < pid) lo = mid + 1; else hi = mid;
    }
    if (lo < ctx->nprocs[ctx->cur] && v[lo].pid == pid && v[lo].start == start) return &v[lo];
    return NULL;
}

void budyk_jails_add_proc(budyk_jails_ctx_c* ctx, budyk_jails_c* j, budyk_detail_c* d, uint32_t jid,
                          int32_t pid, uint64_t start_us, uint64_t cpu_us, uint64_t rss_bytes) {
    ++j->processes;
    j->rss_bytes += rss_bytes;
    budyk_jail_c* x = find_jail(d, jid);
    if (x != NULL) {
        ++x->processes;
        x->rss_bytes += rss_bytes;
    }

    /* Its CPU time since the previous read: the change, or all of it
     * for a process started since. */
    uint64_t used = 0;
    if (ctx->has_prev) {
        const budyk_jail_proc_c* prev = find_prev(ctx, pid, start_us);
        if (prev != NULL) used = cpu_us > prev->cpu ? cpu_us - prev->cpu : 0;
        else if (start_us >= ctx->prev_up_us) used = cpu_us;
    }
    ctx->cpu_us += used;
    if (x != NULL) x->cpu_percent += (double)used;   /* µs until budyk_jails_end() */

    const int next = 1 - ctx->cur;
    if (ctx->nprocs[next] == ctx->cap) grow(ctx);
    if (ctx->nprocs[next] < ctx->cap) {
        budyk_jail_proc_c* t = &ctx->procs[next][ctx->nprocs[next]++];
        t->pid   = pid;
        t->jid   = jid;
        t->start = start_us;
        t->cpu   = cpu_us;
    }
}

static int cmp_pid(const void* a, const void* b) {
    const int32_t x = ((const budyk_jail_proc_c*)a)->pid, y = ((const budyk_jail_proc_c*)b)->pid;
    return (x > y) - (x < y);
}

/* µs of CPU over `span` µs of `ncpu` CPUs, in %, at most 100. */
static double share(double used_us, double span_us, uint32_t ncpu) {
    if (!(span_us > 0) || ncpu == 0) return 0;
    const double pct = used_us / (span_us * (double)ncpu) * 100.0;
    return pct < 0 ? 0 : pct > 100 ? 100 : pct;
}

void budyk_jails_end(budyk_jails_ctx_c* ctx, budyk_jails_c* j, budyk_detail_c* d, uint32_t ncpu) {
    ctx->baseline = !ctx->has_prev || ctx->now_ns <= ctx->prev_ns;
    const double span_us = ctx->baseline ? 0 : (double)(ctx->now_ns - ctx->prev_ns) / 1000.0;
    j->cpu_percent = share((double)ctx->cpu_us, span_us, ncpu);
    for (uint32_t i = 0; d != NULL && i < d->njails; ++i) {
        d->jails[i].cpu_percent = share(d->jails[i].cpu_percent, span_us, ncpu);
    }

    /* This read becomes the previous one, by pid. */
    const int next = 1 - ctx->cur;
    budyk_jail_proc_c* v = ctx->procs[next];
    const uint32_t n = ctx->nprocs[next];
    int sorted = 1;
    for (uint32_t i = 1; i < n && sorted; ++i) sorted = v[i - 1].pid <= v[i].pid;
    if (!sorted) qsort(v, n, sizeof(*v), cmp_pid);   /* n > 1: v is not NULL */
    ctx->cur        = next;
    ctx->prev_ns    = ctx->now_ns;
    ctx->prev_up_us = ctx->now_up_us;
    ctx->has_prev   = 1;
}

/* The resource named by the `len` bytes at p, or -1. */
static int racct_index(const char* p, size_t len) {
    for (int i = 0; i < BUDYK_RACCT_COUNT; ++i) {
        const char* name = budyk_racct_name(i);   /* core/sample.cpp */
        if (strlen(name) == len && memcmp(name, p, len) == 0) return i;
    }
    return -1;
}

/* The decimal amount in the `len` bytes at p, a leading '-' allowed:
 * 0 and *v, or -1 (no digits, another byte, past INT64_MAX). */
static int racct_amount(const char* p, size_t len, int64_t* v) {
    size_t i = 0;
    const int neg = len > 0 && p[0] == '-';
    if (neg) ++i;
    if (i == len) return -1;
    uint64_t x = 0;
    for (; i < len; ++i) {
        if (p[i] < '0' || p[i] > '9') return -1;
        const uint64_t digit = (uint64_t)(p[i] - '0');
        if (x > (UINT64_C(0x7fffffffffffffff) - digit) / 10) return -1;
        x = x * 10 + digit;
    }
    *v = neg ? -(int64_t)x : (int64_t)x;
    return 0;
}

int budyk_racct_parse_usage(const char* text, uint64_t usage[BUDYK_RACCT_COUNT]) {
    if (text == NULL || usage == NULL || text[0] == '\0') return -EINVAL;
    uint64_t got[BUDYK_RACCT_COUNT];
    memcpy(got, usage, sizeof(got));
    int found = 0;
    unsigned seen = 0;
    for (const char* p = text; ; ) {
        const char* end = strchr(p, ',');
        const size_t len = end != NULL ? (size_t)(end - p) : strlen(p);
        const char* eq = memchr(p, '=', len);
        if (eq == NULL || eq == p) return -EINVAL;
        int64_t v = 0;
        if (racct_amount(eq + 1, len - (size_t)(eq + 1 - p), &v) != 0) return -EINVAL;
        const int i = racct_index(p, (size_t)(eq - p));
        if (i >= 0) {
            got[i] = v > 0 ? (uint64_t)v : 0;
            if ((seen & (1u << i)) == 0) ++found;
            seen |= 1u << i;
        }
        if (end == NULL) break;
        p = end + 1;
    }
    memcpy(usage, got, sizeof(got));
    return found;
}

/* A jail of d by name, for the rules. */
typedef struct {
    const char*   name;
    budyk_jail_c* jail;
} jail_by_name;

static int cmp_jail_name(const void* a, const void* b) {
    return strcmp(((const jail_by_name*)a)->name, ((const jail_by_name*)b)->name);
}

/* The jail named by the `len` bytes at name, among `n` sorted by name,
 * or NULL. */
static budyk_jail_c* jail_named(const jail_by_name* by_name, uint32_t n, const char* name,
                                size_t len) {
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        const char* m = by_name[mid].name;
        int c = strncmp(m, name, len);
        if (c == 0 && m[len] != '\0') c = 1;   /* m is longer: after name */
        if (c == 0) return by_name[mid].jail;
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

int budyk_racct_apply_rules(budyk_detail_c* d, const char* text) {
    if (d == NULL) return 0;
    for (uint32_t i = 0; i < d->njails; ++i) {
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) d->jails[i].racct_limit[r] = BUDYK_RACCT_NO_LIMIT;
    }
    if (text == NULL || d->njails == 0) return 0;
    jail_by_name by_name[BUDYK_MAX_ENTITIES] = {{NULL, NULL}};
    const uint32_t n = d->njails <= BUDYK_MAX_ENTITIES ? d->njails : BUDYK_MAX_ENTITIES;
    for (uint32_t i = 0; i < n; ++i) {
        by_name[i].name = d->jails[i].name;
        by_name[i].jail = &d->jails[i];
    }
    qsort(by_name, n, sizeof(by_name[0]), cmp_jail_name);

    int applied = 0;
    for (const char* p = text; *p != '\0'; ) {
        const char* end = strchr(p, ',');
        const size_t len = end != NULL ? (size_t)(end - p) : strlen(p);
        /* jail:<name>:<resource>:<action>=<amount>, and no /<per>: a
         * name has no colon (rctl(8) could not name it). */
        const char* f[4];
        size_t flen[4];
        unsigned nf = 0;
        const char* q = p;
        const char* const stop = p + len;
        while (nf < 4) {
            const char* colon = nf < 3 ? memchr(q, ':', (size_t)(stop - q)) : NULL;
            f[nf] = q;
            flen[nf] = colon != NULL ? (size_t)(colon - q) : (size_t)(stop - q);
            ++nf;
            if (colon == NULL) break;
            q = colon + 1;
        }
        if (nf == 4 && flen[0] == 4 && memcmp(f[0], "jail", 4) == 0 && flen[1] > 0) {
            const char* eq = memchr(f[3], '=', flen[3]);
            const int r = racct_index(f[2], flen[2]);
            int64_t amount = 0;
            if (eq != NULL && r >= 0 && memchr(f[3], '/', flen[3]) == NULL &&
                racct_amount(eq + 1, flen[3] - (size_t)(eq + 1 - f[3]), &amount) == 0 &&
                amount >= 0) {
                const size_t alen = (size_t)(eq - f[3]);
                /* log and devctl tell; the rest enforce. */
                const int tells = (alen == 3 && memcmp(f[3], "log", 3) == 0) ||
                                  (alen == 6 && memcmp(f[3], "devctl", 6) == 0);
                budyk_jail_c* x = alen > 0 && !tells ? jail_named(by_name, n, f[1], flen[1]) : NULL;
                if (x != NULL) {
                    if ((uint64_t)amount < x->racct_limit[r]) x->racct_limit[r] = (uint64_t)amount;
                    ++applied;
                }
            }
        }
        if (end == NULL) break;
        p = end + 1;
    }
    return applied;
}
