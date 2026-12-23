/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/zfs_common.c — what the Linux and FreeBSD ZFS collectors
 * share: arcstats' lines (Linux), a pool's state kstat, the ARC's rates
 * and the pool counts. */

#include "core/sample_c.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_word(char c) {
    return is_digit(c) || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

int budyk_zfs_arcstats_line(const char* line, budyk_arcstats_c* a) {
    static const struct {
        const char* name;
        uint32_t    bit;
    } kFields[] = {
        { "size",      BUDYK_ARC_SIZE },
        { "c",         BUDYK_ARC_C },
        { "c_min",     BUDYK_ARC_C_MIN },
        { "c_max",     BUDYK_ARC_C_MAX },
        { "hits",      BUDYK_ARC_HITS },
        { "misses",    BUDYK_ARC_MISSES },
        { "l2_size",   BUDYK_ARC_L2_SIZE },
        { "l2_hits",   BUDYK_ARC_L2_HITS },
        { "l2_misses", BUDYK_ARC_L2_MISSES },
    };
    if (line == NULL || a == NULL) return 0;

    /* "name type value": the name, a kstat data type (4 is uint64), the
     * value in decimal. The kstat's own header lines ("13 1 0x01 ...",
     * "name type data") match no field. */
    const char* p = line;
    while (is_space(*p)) ++p;
    const char* name = p;
    while (*p != '\0' && !is_space(*p)) ++p;
    const size_t name_len = (size_t)(p - name);
    while (is_space(*p)) ++p;
    if (!is_digit(*p)) return 0;
    while (is_digit(*p)) ++p;
    if (!is_space(*p)) return 0;
    while (is_space(*p)) ++p;
    if (!is_digit(*p)) return 0;          /* strtoull would take "-1" */
    errno = 0;
    char* end = NULL;
    const unsigned long long v = strtoull(p, &end, 10);
    if (errno != 0 || end == p) return 0;
    while (is_space(*end)) ++end;
    if (*end != '\0') return 0;

    for (size_t i = 0; i < sizeof(kFields) / sizeof(kFields[0]); ++i) {
        if (strlen(kFields[i].name) != name_len ||
            memcmp(kFields[i].name, name, name_len) != 0) {
            continue;
        }
        const uint64_t value = (uint64_t)v;
        switch (kFields[i].bit) {
        case BUDYK_ARC_SIZE:      a->size      = value; break;
        case BUDYK_ARC_C:         a->c         = value; break;
        case BUDYK_ARC_C_MIN:     a->c_min     = value; break;
        case BUDYK_ARC_C_MAX:     a->c_max     = value; break;
        case BUDYK_ARC_HITS:      a->hits      = value; break;
        case BUDYK_ARC_MISSES:    a->misses    = value; break;
        case BUDYK_ARC_L2_SIZE:   a->l2_size   = value; break;
        case BUDYK_ARC_L2_HITS:   a->l2_hits   = value; break;
        default:                  a->l2_misses = value; break;
        }
        a->found |= kFields[i].bit;
        return 1;
    }
    return 0;
}

void budyk_zfs_pool_state(const char* text, char out[16]) {
    size_t n = 0;
    if (text != NULL) {
        while (is_space(*text)) ++text;
        while (n < 15 && is_word(text[n])) {
            out[n] = text[n];
            ++n;
        }
    }
    if (n == 0) {
        memcpy(out, "UNKNOWN", sizeof("UNKNOWN"));
        return;
    }
    out[n] = '\0';
}

void budyk_zfs_arc_totals(budyk_zfs_ctx_c* ctx, const budyk_arcstats_c* a,
                          uint64_t now_ns, budyk_zfs_c* z) {
    z->arc_size   = a->size;
    z->arc_target = a->c;
    z->arc_min    = a->c_min;
    z->arc_max    = a->c_max;
    z->l2_size    = a->l2_size;
    z->arc_hits_per_sec   = 0.0;
    z->arc_misses_per_sec = 0.0;
    z->l2_hits_per_sec    = 0.0;
    z->l2_misses_per_sec  = 0.0;
    z->arc_hit_percent    = 100.0;

    /* A counter that went back: the module was unloaded and loaded again
     * between the reads (its counters start over). The same as a first
     * read: a baseline. */
    ctx->baseline = 1;
    if (ctx->has_prev && now_ns > ctx->prev_ns &&
        a->hits >= ctx->hits && a->misses >= ctx->misses &&
        a->l2_hits >= ctx->l2_hits && a->l2_misses >= ctx->l2_misses) {
        const double dt = (double)(now_ns - ctx->prev_ns) / 1e9;
        const double dh = (double)(a->hits - ctx->hits);
        const double dm = (double)(a->misses - ctx->misses);
        z->arc_hits_per_sec   = dh / dt;
        z->arc_misses_per_sec = dm / dt;
        z->l2_hits_per_sec    = (double)(a->l2_hits - ctx->l2_hits) / dt;
        z->l2_misses_per_sec  = (double)(a->l2_misses - ctx->l2_misses) / dt;
        if (dh + dm > 0.0) z->arc_hit_percent = 100.0 * dh / (dh + dm);
        ctx->baseline = 0;
    }
    ctx->hits      = a->hits;
    ctx->misses    = a->misses;
    ctx->l2_hits   = a->l2_hits;
    ctx->l2_misses = a->l2_misses;
    ctx->prev_ns   = now_ns;
    ctx->has_prev  = 1;
}

void budyk_zfs_add_pool(budyk_zfs_c* z, budyk_detail_c* d, const char* name, const char* state) {
    ++z->pools;
    if (strcmp(state, "ONLINE") != 0) ++z->pools_unhealthy;
    if (d == NULL || d->npools >= BUDYK_MAX_ENTITIES) return;
    budyk_pool_c* p = &d->pools[d->npools++];
    snprintf(p->name, sizeof(p->name), "%s", name);
    snprintf(p->state, sizeof(p->state), "%s", state);
}

static int by_name(const void* x, const void* y) {
    return strcmp(((const budyk_pool_c*)x)->name, ((const budyk_pool_c*)y)->name);
}

void budyk_zfs_sort_pools(budyk_detail_c* d) {
    if (d == NULL || d->npools < 2) return;
    qsort(d->pools, d->npools, sizeof(d->pools[0]), by_name);
}

void budyk_zfs_sysctl_unescape(const char* in, char* out, size_t cap) {
    if (out == NULL || cap == 0) return;
    size_t o = 0;
    for (size_t i = 0; in != NULL && in[i] != '\0' && o + 1 < cap;) {
        if (in[i] == '%' && in[i + 1] == '2' && in[i + 2] == '5') {
            out[o++] = '.';
            i += 3;
        } else {
            out[o++] = in[i++];
        }
    }
    out[o] = '\0';
}
