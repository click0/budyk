/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/jails_common.c — the jails' sums, whatever lists them: each
 * jail, and what the processes in it use. FreeBSD's collector drives it
 * (collector/freebsd/jails.c); the tests drive it with their own. */

#include "core/sample_c.h"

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
    memset(ctx, 0, sizeof(*ctx));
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
