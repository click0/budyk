/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/zfs_common.c — what the Linux and FreeBSD ZFS collectors
 * share: arcstats' lines (Linux), a pool's state kstat, the ARC's rates,
 * the pool counts, an objset kstat's lines (Linux) and the datasets'
 * rates. */

#include "core/sample_c.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_word(char c) {
    return is_digit(c) || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

const budyk_arc_field_c* budyk_zfs_arc_fields(size_t* n) {
#define FIELD(name, bit, member) { name, bit, offsetof(budyk_arcstats_c, member) }
    static const budyk_arc_field_c kFields[] = {
        FIELD("size",                   BUDYK_ARC_SIZE,      size),
        FIELD("c",                      BUDYK_ARC_C,         c),
        FIELD("c_min",                  BUDYK_ARC_C_MIN,     c_min),
        FIELD("c_max",                  BUDYK_ARC_C_MAX,     c_max),
        FIELD("hits",                   BUDYK_ARC_HITS,      hits),
        FIELD("misses",                 BUDYK_ARC_MISSES,    misses),
        FIELD("l2_size",                BUDYK_ARC_L2_SIZE,   l2_size),
        FIELD("l2_hits",                BUDYK_ARC_L2_HITS,   l2_hits),
        FIELD("l2_misses",              BUDYK_ARC_L2_MISSES, l2_misses),
        FIELD("data_size",              BUDYK_ARC_OTHER,     data_size),
        FIELD("metadata_size",          BUDYK_ARC_OTHER,     metadata_size),
        FIELD("compressed_size",        BUDYK_ARC_OTHER,     compressed_size),
        FIELD("uncompressed_size",      BUDYK_ARC_OTHER,     uncompressed_size),
        FIELD("demand_data_hits",       BUDYK_ARC_OTHER,     demand_data_hits),
        FIELD("demand_data_misses",     BUDYK_ARC_OTHER,     demand_data_misses),
        FIELD("demand_metadata_hits",   BUDYK_ARC_OTHER,     demand_metadata_hits),
        FIELD("demand_metadata_misses", BUDYK_ARC_OTHER,     demand_metadata_misses),
        FIELD("memory_throttle_count",  BUDYK_ARC_OTHER,     throttles),
        FIELD("l2_asize",               BUDYK_ARC_OTHER,     l2_asize),
        FIELD("l2_read_bytes",          BUDYK_ARC_OTHER,     l2_read_bytes),
        FIELD("l2_write_bytes",         BUDYK_ARC_OTHER,     l2_write_bytes),
        FIELD("l2_writes_error",        BUDYK_ARC_OTHER,     l2_writes_error),
        FIELD("l2_cksum_bad",           BUDYK_ARC_OTHER,     l2_cksum_bad),
        FIELD("l2_io_error",            BUDYK_ARC_OTHER,     l2_io_error),
    };
#undef FIELD
    *n = sizeof(kFields) / sizeof(kFields[0]);
    return kFields;
}

int budyk_zfs_arcstats_line(const char* line, budyk_arcstats_c* a) {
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

    size_t n = 0;
    const budyk_arc_field_c* f = budyk_zfs_arc_fields(&n);
    for (size_t i = 0; i < n; ++i) {
        if (strlen(f[i].name) != name_len || memcmp(f[i].name, name, name_len) != 0) continue;
        const uint64_t value = (uint64_t)v;
        memcpy((char*)a + f[i].off, &value, sizeof(value));
        a->found |= f[i].bit;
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
    z->arc_data_size      = a->data_size;
    z->arc_metadata_size  = a->metadata_size;
    z->arc_compress_ratio = a->compressed_size > 0 && a->uncompressed_size > 0
                          ? (double)a->uncompressed_size / (double)a->compressed_size : 1.0;
    z->l2_device_size     = a->l2_asize;
    z->l2_errors          = a->l2_writes_error + a->l2_cksum_bad + a->l2_io_error;
    z->arc_demand_hits_per_sec   = 0.0;
    z->arc_demand_misses_per_sec = 0.0;
    z->arc_demand_hit_percent    = 100.0;
    z->arc_throttles_per_sec     = 0.0;
    z->l2_read_bytes_per_sec     = 0;
    z->l2_write_bytes_per_sec    = 0;
    const uint64_t demand_hits   = a->demand_data_hits + a->demand_metadata_hits;
    const uint64_t demand_misses = a->demand_data_misses + a->demand_metadata_misses;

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
        const uint64_t dns = now_ns - ctx->prev_ns;
        const double demand_h = budyk_rate(demand_hits, &ctx->demand_hits, dns);
        const double demand_m = budyk_rate(demand_misses, &ctx->demand_misses, dns);
        z->arc_demand_hits_per_sec   = demand_h;
        z->arc_demand_misses_per_sec = demand_m;
        if (demand_h + demand_m > 0.0) {
            z->arc_demand_hit_percent = 100.0 * demand_h / (demand_h + demand_m);
        }
        z->arc_throttles_per_sec  = budyk_rate(a->throttles, &ctx->throttles, dns);
        z->l2_read_bytes_per_sec  = budyk_rate_u64(a->l2_read_bytes, &ctx->l2_read_bytes, dns);
        z->l2_write_bytes_per_sec = budyk_rate_u64(a->l2_write_bytes, &ctx->l2_write_bytes, dns);
        ctx->baseline = 0;
    }
    ctx->hits      = a->hits;
    ctx->misses    = a->misses;
    ctx->l2_hits   = a->l2_hits;
    ctx->l2_misses = a->l2_misses;
    ctx->demand_hits    = demand_hits;
    ctx->demand_misses  = demand_misses;
    ctx->throttles      = a->throttles;
    ctx->l2_read_bytes  = a->l2_read_bytes;
    ctx->l2_write_bytes = a->l2_write_bytes;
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

/* --- The datasets' I/O ---------------------------------------------------- */

static int field_is(const char* name, size_t len, const char* field) {
    return strlen(field) == len && memcmp(name, field, len) == 0;
}

int budyk_zfs_objset_line(const char* line, budyk_objset_c* o) {
    if (line == NULL || o == NULL) return 0;

    /* "name type value", as the SPL prints a named kstat: "%-31s %-4d "
     * then the value (spl-kstat.c, kstat_seq_show_named()). The kstat's
     * own header lines match no field. */
    const char* p = line;
    while (is_space(*p)) ++p;
    const char* name = p;
    while (*p != '\0' && !is_space(*p)) ++p;
    const size_t name_len = (size_t)(p - name);
    while (*p == ' ' || *p == '\t') ++p;
    const char* type = p;
    while (is_digit(*p)) ++p;
    const size_t type_len = (size_t)(p - type);
    if (type_len == 0 || (*p != ' ' && *p != '\t')) return 0;

    if (field_is(name, name_len, "dataset_name")) {
        /* A string (KSTAT_DATA_STRING, 7): the rest of the line, after the
         * type's padding to 4 columns and its blank. A dataset's name may
         * have blanks, at its start too, so no more is skipped. */
        if (type_len != 1 || type[0] != '7') return 0;
        for (size_t k = 0; k < 4 && *p == ' '; ++k) ++p;
        size_t len = strcspn(p, "\n");
        if (len == 0) return 0;
        if (len > sizeof(o->name) - 1) len = sizeof(o->name) - 1;
        memcpy(o->name, p, len);
        o->name[len] = '\0';
        o->found |= BUDYK_OBJSET_NAME;
        return 1;
    }

    while (is_space(*p)) ++p;
    if (!is_digit(*p)) return 0;          /* strtoull would take "-1" */
    errno = 0;
    char* end = NULL;
    const unsigned long long v = strtoull(p, &end, 10);
    if (errno != 0 || end == p) return 0;
    while (is_space(*end)) ++end;
    if (*end != '\0') return 0;
    const uint64_t value = (uint64_t)v;
    if (field_is(name, name_len, "reads")) {
        o->reads = value;
        o->found |= BUDYK_OBJSET_READS;
    } else if (field_is(name, name_len, "nread")) {
        o->nread = value;
        o->found |= BUDYK_OBJSET_NREAD;
    } else if (field_is(name, name_len, "writes")) {
        o->writes = value;
        o->found |= BUDYK_OBJSET_WRITES;
    } else if (field_is(name, name_len, "nwritten")) {
        o->nwritten = value;
        o->found |= BUDYK_OBJSET_NWRITTEN;
    } else {
        return 0;
    }
    return 1;
}

int budyk_zfs_objset_id(const char* name, uint64_t* id) {
    /* "objset-0x%llx" of the objset's number (dataset_kstats.c). */
    if (name == NULL || id == NULL || strncmp(name, "objset-0x", 9) != 0) return 0;
    const char* p = name + 9;
    uint64_t v = 0;
    size_t n = 0;
    for (; p[n] != '\0'; ++n) {
        const char c = p[n];
        int digit;
        if (c >= '0' && c <= '9')      digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        else return 0;
        if (n >= 16) return 0;            /* past 64 bits */
        v = (v << 4) | (uint64_t)digit;
    }
    if (n == 0) return 0;
    *id = v;
    return 1;
}

uint64_t budyk_zfs_dataset_key(const char* pool, uint64_t objset) {
    /* FNV-1a over the pool's name, a NUL, and the number's 8 bytes. */
    uint64_t h = 14695981039346656037ULL;
    for (const char* c = pool != NULL ? pool : ""; *c != '\0'; ++c) {
        h ^= (uint8_t)*c;
        h *= 1099511628211ULL;
    }
    h *= 1099511628211ULL;
    for (int i = 0; i < 8; ++i) {
        h ^= (objset >> (8 * i)) & 0xFFu;
        h *= 1099511628211ULL;
    }
    return h;
}

void budyk_zfs_datasets_begin(budyk_zfs_ctx_c* ctx, uint64_t now_ns) {
    ctx->nds[1 - ctx->ds_cur] = 0;
    ctx->ds_now_ns = now_ns;
    ctx->moved_reads = ctx->moved_nread = ctx->moved_writes = ctx->moved_nwritten = 0;
}

/* The previous read of key `key`, or NULL: that read is sorted by key. */
static const budyk_dataset_prev_c* find_dataset(const budyk_zfs_ctx_c* ctx, uint64_t key) {
    const budyk_dataset_prev_c* v = ctx->ds[ctx->ds_cur];
    uint32_t lo = 0, hi = ctx->nds[ctx->ds_cur];
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (v[mid].key < key) lo = mid + 1; else hi = mid;
    }
    return lo < ctx->nds[ctx->ds_cur] && v[lo].key == key ? &v[lo] : NULL;
}

void budyk_zfs_add_dataset(budyk_zfs_ctx_c* ctx, budyk_zfs_c* z, budyk_detail_c* d,
                           uint64_t key, const budyk_objset_c* o) {
    if ((o->found & BUDYK_OBJSET_COUNTERS) != BUDYK_OBJSET_COUNTERS) return;
    ++z->datasets;

    const uint64_t dns = ctx->ds_has_prev && ctx->ds_now_ns > ctx->ds_prev_ns
                       ? ctx->ds_now_ns - ctx->ds_prev_ns : 0;
    const budyk_dataset_prev_c* p = dns > 0 ? find_dataset(ctx, key) : NULL;
    if (p != NULL) {
        uint64_t m = 0;
        if (budyk_counter_moved(o->reads,    p->reads,    0, &m)) ctx->moved_reads    += m;
        if (budyk_counter_moved(o->nread,    p->nread,    0, &m)) ctx->moved_nread    += m;
        if (budyk_counter_moved(o->writes,   p->writes,   0, &m)) ctx->moved_writes   += m;
        if (budyk_counter_moved(o->nwritten, p->nwritten, 0, &m)) ctx->moved_nwritten += m;
    }
    if (d != NULL && d->ndatasets < BUDYK_MAX_ENTITIES && (o->found & BUDYK_OBJSET_NAME) != 0) {
        budyk_dataset_c* x = &d->datasets[d->ndatasets++];
        memset(x, 0, sizeof(*x));
        snprintf(x->name, sizeof(x->name), "%s", o->name);
        if (p != NULL) {
            x->read_bytes_per_sec  = budyk_rate_u64(o->nread,    &p->nread,    dns);
            x->write_bytes_per_sec = budyk_rate_u64(o->nwritten, &p->nwritten, dns);
            x->reads_per_sec       = budyk_rate(o->reads,  &p->reads,  dns);
            x->writes_per_sec      = budyk_rate(o->writes, &p->writes, dns);
        }
    }
    const uint32_t next = 1 - ctx->ds_cur;
    if (ctx->nds[next] < BUDYK_MAX_COUNTED) {
        budyk_dataset_prev_c* n = &ctx->ds[next][ctx->nds[next]++];
        n->key      = key;
        n->reads    = o->reads;
        n->nread    = o->nread;
        n->writes   = o->writes;
        n->nwritten = o->nwritten;
    }
}

static int by_key(const void* x, const void* y) {
    const uint64_t a = ((const budyk_dataset_prev_c*)x)->key;
    const uint64_t b = ((const budyk_dataset_prev_c*)y)->key;
    return a < b ? -1 : a > b ? 1 : 0;
}

static int by_dataset_name(const void* x, const void* y) {
    return strcmp(((const budyk_dataset_c*)x)->name, ((const budyk_dataset_c*)y)->name);
}

/* What a counter moved over dns, per second: in double, as
 * budyk_rate_u64() (a delta x 1e9 overflows 64 bits). */
static uint64_t per_sec_u64(uint64_t moved, uint64_t dns) {
    if (dns == 0) return 0;
    const double r = (double)moved * 1.0e9 / (double)dns;
    return r >= 18446744073709551615.0 ? UINT64_MAX : (uint64_t)r;
}

void budyk_zfs_datasets_end(budyk_zfs_ctx_c* ctx, budyk_zfs_c* z, budyk_detail_c* d) {
    const uint64_t dns = ctx->ds_has_prev && ctx->ds_now_ns > ctx->ds_prev_ns
                       ? ctx->ds_now_ns - ctx->ds_prev_ns : 0;
    z->read_bytes_per_sec  = per_sec_u64(ctx->moved_nread, dns);
    z->write_bytes_per_sec = per_sec_u64(ctx->moved_nwritten, dns);
    z->reads_per_sec  = dns > 0 ? (double)ctx->moved_reads  * 1.0e9 / (double)dns : 0.0;
    z->writes_per_sec = dns > 0 ? (double)ctx->moved_writes * 1.0e9 / (double)dns : 0.0;

    const uint32_t next = 1 - ctx->ds_cur;
    if (ctx->nds[next] > 1) qsort(ctx->ds[next], ctx->nds[next], sizeof(ctx->ds[next][0]), by_key);
    ctx->ds_cur      = next;
    ctx->ds_prev_ns  = ctx->ds_now_ns;
    ctx->ds_has_prev = 1;
    if (d != NULL && d->ndatasets > 1) {
        qsort(d->datasets, d->ndatasets, sizeof(d->datasets[0]), by_dataset_name);
    }
}

void budyk_zfs_datasets_forget(budyk_zfs_ctx_c* ctx) {
    ctx->nds[0] = ctx->nds[1] = 0;
    ctx->ds_has_prev = 0;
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
