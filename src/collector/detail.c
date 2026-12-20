/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/detail.c — helpers shared by the per-entity collectors. */

#include "core/sample_c.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const budyk_entity_prev_c* budyk_find_prev(const budyk_entity_prev_c* prev, uint32_t n,
                                           const char* name) {
    for (uint32_t i = 0; i < n; ++i) {
        if (strcmp(prev[i].name, name) == 0) return &prev[i];
    }
    return NULL;
}

int budyk_counter_moved(uint64_t now, uint64_t prev, uint64_t wrap, uint64_t* out) {
    if (now >= prev) { *out = now - prev; return 1; }
    /* Round the modulus: from its upper half to its lower half. Anything
     * else that went back was made again (a re-created device), and a
     * 64-bit kernel's counters (wrap 0) never wrap in a device's life. */
    if (wrap != 0 && prev < wrap && prev >= wrap / 2 && now < wrap / 2) {
        *out = wrap - prev + now;
        return 1;
    }
    return 0;
}

double budyk_rate_mod(uint64_t now, const uint64_t* prev, uint64_t dns, uint64_t wrap) {
    uint64_t moved = 0;
    if (prev == NULL || dns == 0 || !budyk_counter_moved(now, *prev, wrap, &moved)) return 0.0;
    return (double)moved * 1.0e9 / (double)dns;
}

double budyk_rate(uint64_t now, const uint64_t* prev, uint64_t dns) {
    return budyk_rate_mod(now, prev, dns, 0);
}

uint64_t budyk_rate_u64_mod(uint64_t now, const uint64_t* prev, uint64_t dns, uint64_t wrap) {
    const double r = budyk_rate_mod(now, prev, dns, wrap);
    return r >= 18446744073709551615.0 ? UINT64_MAX : (uint64_t)r;
}

uint64_t budyk_rate_u64(uint64_t now, const uint64_t* prev, uint64_t dns) {
    return budyk_rate_u64_mod(now, prev, dns, 0);
}

int budyk_celsius_plausible(double celsius) {
    return celsius < 127.0 && celsius > -60.0;
}

int budyk_ntp_synced(int time_error, int sta_unsync, double max_error_ms) {
    return !time_error && !sta_unsync && max_error_ms < 16000.0;
}

uint64_t budyk_inodes_used(uint64_t files, uint64_t ffree) {
    /* A filesystem reporting more free inodes than it has in total (a FUSE
     * or network mount can, and FreeBSD's signed f_ffree cast from a
     * negative value lands here) gives no usable count: 0, not the near
     * 2^64 that files - ffree underflows to. */
    return ffree > files ? 0 : files - ffree;
}

double budyk_inodes_used_percent(uint64_t files, uint64_t ffree) {
    if (files == 0 || ffree > files) return 0.0;
    return (double)(files - ffree) * 100.0 / (double)files;
}

void budyk_counted_add(const budyk_counted_c* prev, uint32_t nprev, uint32_t* pos,
                       budyk_counted_c* next, uint32_t* nnext, const char* name,
                       uint64_t a, uint64_t b, uint64_t wrap,
                       uint64_t* moved_a, uint64_t* moved_b) {
    /* The kernel lists the devices in the same order every time: from
     * where the last one was found, round the list. A thousand devices
     * searched from the start each were half a million comparisons. */
    for (uint32_t k = 0; k < nprev; ++k) {
        const uint32_t i = (*pos + k) % nprev;
        if (strcmp(prev[i].name, name) != 0) continue;
        uint64_t m = 0;
        if (budyk_counter_moved(a, prev[i].a, wrap, &m)) *moved_a += m;
        if (budyk_counter_moved(b, prev[i].b, wrap, &m)) *moved_b += m;
        *pos = i + 1;
        break;
    }
    if (*nnext < BUDYK_MAX_COUNTED) {
        budyk_counted_c* n = &next[(*nnext)++];
        snprintf(n->name, sizeof(n->name), "%.31s", name);
        n->a = a;
        n->b = b;
    }
}

/* --- The process tracker ------------------------------------------------ */

void budyk_procs_begin(budyk_detail_c* d, uint64_t now_ns) {
    d->proc_now_ns = now_ns;
    d->nproc_track[1 - d->proc_cur] = 0;
    d->ntop_cpu = d->ntop_rss = 0;
}

/* The previous read of pid `pid` started at `start`, or NULL: the
 * previous read is sorted by pid. */
static const budyk_proc_prev_c* find_proc(const budyk_detail_c* d, int32_t pid, uint64_t start) {
    const budyk_proc_prev_c* v = d->proc_track[d->proc_cur];
    uint32_t lo = 0, hi = d->nproc_track[d->proc_cur];
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (v[mid].pid < pid) lo = mid + 1; else hi = mid;
    }
    if (lo < d->nproc_track[d->proc_cur] && v[lo].pid == pid && v[lo].start == start) return &v[lo];
    return NULL;
}

/* Keep `p` in `top` (n of at most BUDYK_TOP_EACH, largest first by
 * `key`) if it is among the largest. */
static void offer(budyk_process_c* top, uint32_t* n, const budyk_process_c* p,
                  double (*key)(const budyk_process_c*)) {
    uint32_t at = *n;
    while (at > 0 && key(&top[at - 1]) < key(p)) --at;
    if (at >= BUDYK_TOP_EACH) return;
    const uint32_t last = *n < BUDYK_TOP_EACH ? *n : BUDYK_TOP_EACH - 1;
    memmove(&top[at + 1], &top[at], (size_t)(last - at) * sizeof(*top));
    top[at] = *p;
    if (*n < BUDYK_TOP_EACH) ++*n;
}

static double by_cpu(const budyk_process_c* p) { return p->cpu_percent; }
static double by_rss(const budyk_process_c* p) { return (double)p->rss_bytes; }

void budyk_procs_add(budyk_detail_c* d, const budyk_proc_read_c* r, double cpu_per_sec) {
    budyk_process_c p;
    memset(&p, 0, sizeof(p));
    p.pid       = r->pid;
    p.state     = r->state;
    p.threads   = r->threads;
    p.rss_bytes = r->rss_bytes;
    memcpy(p.name, r->name, sizeof(p.name));
    p.name[sizeof(p.name) - 1] = '\0';

    const budyk_proc_prev_c* prev = find_proc(d, r->pid, r->start);
    if (prev != NULL && cpu_per_sec > 0.0 && d->proc_now_ns > d->proc_prev_ns) {
        p.cpu_percent = budyk_rate(r->cpu, &prev->cpu, d->proc_now_ns - d->proc_prev_ns) /
                        cpu_per_sec * 100.0;
    }

    const int next = 1 - d->proc_cur;
    if (d->nproc_track[next] < BUDYK_MAX_TRACKED_PROCS) {
        budyk_proc_prev_c* t = &d->proc_track[next][d->nproc_track[next]++];
        t->pid   = r->pid;
        t->start = r->start;
        t->cpu   = r->cpu;
    }
    /* An idle process is no "top by CPU"; it may still be one by RSS. */
    if (p.cpu_percent > 0.0) offer(d->top_cpu, &d->ntop_cpu, &p, by_cpu);
    offer(d->top_rss, &d->ntop_rss, &p, by_rss);
}

static int cmp_prev(const void* a, const void* b) {
    const int32_t x = ((const budyk_proc_prev_c*)a)->pid, y = ((const budyk_proc_prev_c*)b)->pid;
    return (x > y) - (x < y);
}

static int cmp_top(const void* a, const void* b) {
    const budyk_process_c* x = (const budyk_process_c*)a;
    const budyk_process_c* y = (const budyk_process_c*)b;
    if (x->cpu_percent != y->cpu_percent) return x->cpu_percent < y->cpu_percent ? 1 : -1;
    if (x->rss_bytes   != y->rss_bytes)   return x->rss_bytes   < y->rss_bytes   ? 1 : -1;
    return (x->pid > y->pid) - (x->pid < y->pid);
}

void budyk_procs_end(budyk_detail_c* d) {
    /* The read just made becomes the previous one, by pid (a /proc
     * listing is usually in order already). */
    const int next = 1 - d->proc_cur;
    budyk_proc_prev_c* v = d->proc_track[next];
    const uint32_t n = d->nproc_track[next];
    int sorted = 1;
    for (uint32_t i = 1; i < n && sorted; ++i) sorted = v[i - 1].pid <= v[i].pid;
    if (!sorted) qsort(v, n, sizeof(*v), cmp_prev);
    d->proc_cur     = (uint8_t)next;
    d->proc_prev_ns = d->proc_now_ns;

    /* The list: the top by CPU and by RSS, each process once. */
    d->nprocs = 0;
    for (uint32_t i = 0; i < d->ntop_cpu; ++i) d->procs[d->nprocs++] = d->top_cpu[i];
    for (uint32_t i = 0; i < d->ntop_rss; ++i) {
        int dup = 0;
        for (uint32_t k = 0; k < d->ntop_cpu && !dup; ++k) dup = d->top_cpu[k].pid == d->top_rss[i].pid;
        if (!dup) d->procs[d->nprocs++] = d->top_rss[i];
    }
    qsort(d->procs, d->nprocs, sizeof(d->procs[0]), cmp_top);
}
