/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/gpu.c — the NVIDIA GPUs from what nvidia-smi(1) prints for
 * BUDYK_GPU_QUERY (`--format=csv,noheader,nounits`): a line for each
 * GPU, its values separated by commas. The program is the driver's, the
 * same on Linux and FreeBSD; daemon/gpu_reader.cpp runs it. A value the
 * GPU or the driver does not have is words: `[N/A]`, `[Not Supported]`,
 * `[Unknown Error]`. */

#include "core/sample_c.h"

#include <stddef.h>
#include <string.h>

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }

/* The next field of a line: [*b, *e) without the blanks around it, and
 * *p past its comma. 0 at the line's end. */
static int next_field(const char** p, const char** b, const char** e) {
    const char* s = *p;
    if (s == NULL) return 0;
    const char* c = strchr(s, ',');
    const char* end = c != NULL ? c : s + strlen(s);
    *p = c != NULL ? c + 1 : NULL;
    while (s < end && is_space(*s)) ++s;
    while (end > s && is_space(end[-1])) --end;
    *b = s;
    *e = end;
    return 1;
}

/* A number of 0 to `max`, digits and at most one point, the whole field:
 * by hand, as strtod() takes the point from the locale, and "nan" and
 * "1e9" too. 1 and *v, or 0 (words, a sign, out of range). */
static int number(const char* b, const char* e, double max, double* v) {
    double x = 0.0, scale = 1.0;
    int digits = 0, point = 0;
    if (e - b > 32) return 0;
    for (; b < e; ++b) {
        if (is_digit(*b)) {
            ++digits;
            x = x * 10.0 + (*b - '0');
            if (point) scale *= 10.0;
        } else if (*b == '.' && !point) {
            point = 1;
        } else {
            return 0;
        }
    }
    x /= scale;
    if (digits == 0 || x > max) return 0;
    *v = x;
    return 1;
}

static void copy_text(char* out, size_t cap, const char* b, const char* e) {
    size_t n = (size_t)(e - b);
    if (n > cap - 1) n = cap - 1;
    memcpy(out, b, n);
    out[n] = '\0';
}

int budyk_gpu_line(const char* line, budyk_gpu_c* g) {
    if (line == NULL || g == NULL) return 0;
    memset(g, 0, sizeof(*g));
    const char *p = line, *b = NULL, *e = NULL;
    double v = 0.0;
    /* The index first: without one it is not a GPU's line but a word of
     * the driver's ("No devices were found"). */
    if (!next_field(&p, &b, &e) || !number(b, e, 65535.0, &v)) return 0;
    g->index = (uint32_t)v;
    if (!next_field(&p, &b, &e)) return 0;
    if (b < e && *b != '[') copy_text(g->uuid, sizeof(g->uuid), b, e);

    double total = 0.0, used = 0.0;
    int has_total = 0, has_used = 0;
    if (!next_field(&p, &b, &e)) return 0;
    if (number(b, e, 100.0, &g->util_percent)) g->found |= BUDYK_GPU_UTIL;
    if (!next_field(&p, &b, &e)) return 0;
    has_total = number(b, e, 1e9, &total);           /* MiB */
    if (!next_field(&p, &b, &e)) return 0;
    has_used = number(b, e, 1e9, &used);
    if (has_total && has_used && total > 0.0) {
        g->memory_total = (uint64_t)(total * 1048576.0);
        g->memory_used  = (uint64_t)((used < total ? used : total) * 1048576.0);
        g->found |= BUDYK_GPU_MEMORY;
    }
    if (!next_field(&p, &b, &e)) return 0;
    if (number(b, e, 1000.0, &v) && budyk_celsius_plausible(v)) {
        g->celsius = v;
        g->found |= BUDYK_GPU_CELSIUS;
    }
    if (!next_field(&p, &b, &e)) return 0;
    if (number(b, e, 1e6, &g->power_watts)) g->found |= BUDYK_GPU_POWER;
    if (!next_field(&p, &b, &e)) return 0;
    if (number(b, e, 1e6, &g->power_limit_watts)) g->found |= BUDYK_GPU_POWER_LIMIT;
    if (!next_field(&p, &b, &e)) return 0;
    if (number(b, e, 1000.0, &g->fan_percent)) g->found |= BUDYK_GPU_FAN;
    /* The name is the rest of the line: it may hold a comma. */
    if (p == NULL) return 0;
    e = p + strlen(p);
    while (*p != '\0' && is_space(*p)) ++p;
    while (e > p && is_space(e[-1])) --e;
    copy_text(g->name, sizeof(g->name), p, e);
    return 1;
}

void budyk_gpus_add(budyk_gpus_c* t, const budyk_gpu_c* g) {
    if (t == NULL || g == NULL) return;
    ++t->count;
    if ((g->found & BUDYK_GPU_UTIL) != 0 && g->util_percent > t->max_util_percent) {
        t->max_util_percent = g->util_percent;
    }
    if ((g->found & BUDYK_GPU_MEMORY) != 0) {
        const double pct = budyk_gpu_memory_percent(g);
        if (pct > t->max_memory_percent) t->max_memory_percent = pct;
        t->memory_total += g->memory_total;
        t->memory_used  += g->memory_used;
    }
    if ((g->found & BUDYK_GPU_CELSIUS) != 0 && g->celsius > t->max_celsius) {
        t->max_celsius = g->celsius;
    }
    if ((g->found & BUDYK_GPU_POWER) != 0) t->power_watts += g->power_watts;
}
