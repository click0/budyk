/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/linux/cgroup.c — the cgroup budyk runs in (in a container,
 * the container's): its memory and CPU limits and what it uses of them.
 * cgroup v2, or v1's memory, cpu, cpuacct and cpuset hierarchies: a
 * controller mounted as v1 is v1's, whatever the unified hierarchy
 * shows (a hybrid host's unified root has the whole host's cpu.stat). */

#include "core/sample_c.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* A v1 limit of 2^62 or more is none: "unlimited" is PAGE_COUNTER_MAX
 * pages, 9223372036854771712 with 4 KiB pages. */
#define CG_NO_LIMIT_V1 (1ULL << 62)

uint32_t budyk_cgroup_cpuset_count(const char* list) {
    if (list == NULL) return 0;
    uint32_t    n = 0;
    const char* p = list;
    for (;;) {
        while (*p == ',' || *p == ' ' || *p == '\n') ++p;
        if (*p == '\0') break;
        if (*p < '0' || *p > '9') return 0;
        char* end = NULL;
        const unsigned long a = strtoul(p, &end, 10);
        unsigned long b = a;
        p = end;
        if (*p == '-') {
            ++p;
            if (*p < '0' || *p > '9') return 0;
            b = strtoul(p, &end, 10);
            p = end;
            if (b < a) return 0;
        }
        if (*p != ',' && *p != ' ' && *p != '\n' && *p != '\0') return 0;
        if (b - a >= 1UL << 20) return 0;
        n += (uint32_t)(b - a + 1);
    }
    return n;
}

int budyk_cgroup_parse_limit(const char* text, uint64_t* out) {
    if (text == NULL || out == NULL) return -1;
    while (*text == ' ' || *text == '\t') ++text;
    if (strncmp(text, "max", 3) == 0) { *out = UINT64_MAX; return 0; }
    if (*text < '0' || *text > '9') return -1;
    char* end = NULL;
    errno = 0;
    const unsigned long long v = strtoull(text, &end, 10);
    if (errno != 0) return -1;
    *out = v >= CG_NO_LIMIT_V1 ? UINT64_MAX : (uint64_t)v;
    return 0;
}

double budyk_cgroup_parse_cpu_max(const char* text) {
    if (text == NULL) return 0.0;
    while (*text == ' ' || *text == '\t') ++text;
    if (*text < '0' || *text > '9') return 0.0;          /* "max 100000": no quota */
    char* end = NULL;
    const unsigned long long quota = strtoull(text, &end, 10);
    if (*end != ' ') return 0.0;
    const char* q = end + 1;
    if (*q < '0' || *q > '9') return 0.0;
    const unsigned long long period = strtoull(q, &end, 10);
    if (period == 0 || quota == 0) return 0.0;
    return (double)quota / (double)period;
}

/* `dir`/`name` into buf, whole (cap bytes at most), NUL-terminated; -1
 * when it cannot be read. */
static int read_small(const char* dir, const char* name, char* buf, size_t cap) {
    char path[1100];
    if ((size_t)snprintf(path, sizeof(path), "%s/%s", dir, name) >= sizeof(path)) return -1;
    FILE* f = fopen(path, "re");
    if (f == NULL) return -1;
    const size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = '\0';
    return 0;
}

static int read_u64(const char* dir, const char* name, uint64_t* out) {
    char buf[64];
    if (read_small(dir, name, buf, sizeof(buf)) != 0) return -1;
    char* end = NULL;
    errno = 0;
    if (buf[0] < '0' || buf[0] > '9') return -1;
    const unsigned long long v = strtoull(buf, &end, 10);
    if (errno != 0) return -1;
    *out = (uint64_t)v;
    return 0;
}

/* The values of `n` keys in a "key value" file (memory.stat, cpu.stat,
 * memory.events, memory.oom_control): the number found, -1 when the
 * file cannot be read. A key not found leaves its out as it was. */
static int read_keys(const char* dir, const char* name, const char* const* keys,
                     uint64_t* out, int n) {
    char path[1100];
    if ((size_t)snprintf(path, sizeof(path), "%s/%s", dir, name) >= sizeof(path)) return -1;
    FILE* f = fopen(path, "re");
    if (f == NULL) return -1;
    int  found = 0;
    char line[256];
    while (fgets(line, sizeof(line), f) != NULL) {
        char key[64];
        unsigned long long v = 0;
        if (sscanf(line, "%63s %llu", key, &v) != 2) continue;
        for (int i = 0; i < n; ++i) {
            if (strcmp(key, keys[i]) == 0) { out[i] = (uint64_t)v; ++found; }
        }
    }
    fclose(f);
    return found;
}

static int is_dir(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Whether `token` is one of the comma-separated items of `list`. */
static int has_token(const char* list, const char* token) {
    const size_t n = strlen(token);
    for (const char* p = list; p != NULL && *p != '\0'; ) {
        const char* comma = strchr(p, ',');
        const size_t len  = comma != NULL ? (size_t)(comma - p) : strlen(p);
        if (len == n && strncmp(p, token, n) == 0) return 1;
        p = comma != NULL ? comma + 1 : NULL;
    }
    return 0;
}

/* One hierarchy budyk's cgroup is in: its path there, and the mount of
 * it to read it through. */
typedef struct {
    char path[512];      /* from /proc/self/cgroup */
    char root[512];      /* the mount's root in the hierarchy */
    char mnt[512];       /* where it is mounted */
    int  have_path, have_mount, prefix;
} cg_place;

/* The directory of `pl`'s cgroup: the mount point plus the path below
 * the mount's root. A path outside it (a container's own view, mounted
 * at its root: Docker on v1) or a directory that is not there is the
 * mount point itself. */
static void place_dir(const cg_place* pl, char* out, size_t cap) {
    const size_t rl = strlen(pl->root);
    const char*  rest = "";
    if (strcmp(pl->root, "/") == 0) {
        rest = pl->path;
    } else if (strncmp(pl->path, pl->root, rl) == 0 &&
               (pl->path[rl] == '/' || pl->path[rl] == '\0')) {
        rest = pl->path + rl;
    }
    if (strcmp(rest, "/") == 0) rest = "";
    if ((size_t)snprintf(out, cap, "%s%s", pl->mnt, rest) >= cap || !is_dir(out)) {
        snprintf(out, cap, "%s", pl->mnt);
    }
}

enum { CG_V2, CG_MEM, CG_CPU, CG_ACCT, CG_CPUSET, CG_N };

static void resolve(budyk_cgroup_ctx_c* ctx) {
    static const char* const kNames[CG_N] = { "", "memory", "cpu", "cpuacct", "cpuset" };
    cg_place pl[CG_N];
    memset(pl, 0, sizeof(pl));

    char path[600];
    snprintf(path, sizeof(path), "%s/self/cgroup", budyk_linux_proc_root());
    FILE* f = fopen(path, "re");
    if (f != NULL) {
        char line[1024];
        while (fgets(line, sizeof(line), f) != NULL) {
            line[strcspn(line, "\n")] = '\0';
            char* c1 = strchr(line, ':');
            if (c1 == NULL) continue;
            char* c2 = strchr(c1 + 1, ':');
            if (c2 == NULL) continue;
            *c1 = '\0';
            *c2 = '\0';
            const char* id    = line;
            const char* ctrls = c1 + 1;
            const char* cpath = c2 + 1;
            for (int k = 0; k < CG_N; ++k) {
                const int match = k == CG_V2 ? (strcmp(id, "0") == 0 && *ctrls == '\0')
                                             : has_token(ctrls, kNames[k]);
                if (match && !pl[k].have_path) {
                    snprintf(pl[k].path, sizeof(pl[k].path), "%s", cpath);
                    pl[k].have_path = 1;
                }
            }
        }
        fclose(f);
    }

    snprintf(path, sizeof(path), "%s/self/mountinfo", budyk_linux_proc_root());
    f = fopen(path, "re");
    if (f != NULL) {
        char line[4096];
        while (fgets(line, sizeof(line), f) != NULL) {
            /* id parent major:minor root mountpoint options [optional...] - fstype source superopts */
            char* sep = strstr(line, " - ");
            if (sep == NULL) continue;
            *sep = '\0';
            char fstype[32], source[64], superopts[512];
            if (sscanf(sep + 3, "%31s %63s %511s", fstype, source, superopts) != 3) continue;
            const int v2 = strcmp(fstype, "cgroup2") == 0;
            if (!v2 && strcmp(fstype, "cgroup") != 0) continue;
            char root[512], mnt[512];
            if (sscanf(line, "%*s %*s %*s %511s %511s", root, mnt) != 2) continue;
            budyk_linux_unescape_mount(root);
            budyk_linux_unescape_mount(mnt);
            for (int k = 0; k < CG_N; ++k) {
                if ((k == CG_V2) != v2) continue;
                if (k != CG_V2 && !has_token(superopts, kNames[k])) continue;
                const size_t rl = strlen(root);
                const int prefix = strcmp(root, "/") == 0 ||
                                   (strncmp(pl[k].path, root, rl) == 0 &&
                                    (pl[k].path[rl] == '/' || pl[k].path[rl] == '\0'));
                /* The first mount, or the first whose root holds the path. */
                if (!pl[k].have_mount || (prefix && !pl[k].prefix)) {
                    snprintf(pl[k].root, sizeof(pl[k].root), "%s", root);
                    snprintf(pl[k].mnt,  sizeof(pl[k].mnt),  "%s", mnt);
                    pl[k].have_mount = 1;
                    pl[k].prefix     = prefix;
                }
            }
        }
        fclose(f);
    }

    const int v2 = pl[CG_V2].have_path && pl[CG_V2].have_mount;
    char v2dir[512] = "";
    if (v2) place_dir(&pl[CG_V2], v2dir, sizeof(v2dir));
    /* A controller mounted as v1 is read there; else in v2. */
    struct { int k; char* dir; char* top; uint8_t* is_v2; } want[] = {
        { CG_MEM,    ctx->mem_dir,    ctx->mem_top, &ctx->mem_v2 },
        { CG_CPU,    ctx->cpu_dir,    ctx->cpu_top, &ctx->cpu_v2 },
        { CG_ACCT,   ctx->acct_dir,   NULL,         NULL },
        { CG_CPUSET, ctx->cpuset_dir, NULL,         NULL },
    };
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); ++i) {
        const cg_place* p = &pl[want[i].k];
        want[i].dir[0] = '\0';
        if (want[i].top != NULL) want[i].top[0] = '\0';
        if (p->have_path && p->have_mount) {
            place_dir(p, want[i].dir, sizeof(ctx->mem_dir));
            if (want[i].top != NULL) snprintf(want[i].top, sizeof(ctx->mem_top), "%s", p->mnt);
            if (want[i].is_v2 != NULL) *want[i].is_v2 = 0;
        } else if (v2) {
            snprintf(want[i].dir, sizeof(ctx->mem_dir), "%s", v2dir);
            if (want[i].top != NULL) snprintf(want[i].top, sizeof(ctx->mem_top), "%s", pl[CG_V2].mnt);
            if (want[i].is_v2 != NULL) *want[i].is_v2 = 1;
        }
    }
    ctx->resolved = 1;
}

/* The lowest limit in `dir` and its parents up to `top` (its mount
 * point, inclusive): `read` gives one directory's, or fails where it has
 * none (the hierarchy's root has no memory.max). */
typedef int (*limit_fn)(const char* dir, double* out);

static double chain_min(const char* dir, const char* top, limit_fn read) {
    char d[512];
    snprintf(d, sizeof(d), "%s", dir);
    const size_t tl = strlen(top);
    double best = 0.0;
    for (int depth = 0; depth < 64; ++depth) {
        double v = 0.0;
        if (read(d, &v) == 0 && v > 0.0 && (best == 0.0 || v < best)) best = v;
        if (strlen(d) <= tl || strncmp(d, top, tl) != 0) break;
        char* slash = strrchr(d, '/');
        if (slash == NULL || (size_t)(slash - d) < tl) break;
        *slash = '\0';
    }
    return best;
}

static int mem_max_v2(const char* dir, double* out) {
    char buf[64];
    uint64_t v = 0;
    if (read_small(dir, "memory.max", buf, sizeof(buf)) != 0 ||
        budyk_cgroup_parse_limit(buf, &v) != 0 || v == UINT64_MAX) return -1;
    *out = (double)v;
    return 0;
}

static int cpu_max_v2(const char* dir, double* out) {
    char buf[64];
    if (read_small(dir, "cpu.max", buf, sizeof(buf)) != 0) return -1;
    *out = budyk_cgroup_parse_cpu_max(buf);
    return *out > 0.0 ? 0 : -1;
}

static int cpu_quota_v1(const char* dir, double* out) {
    char buf[64];
    uint64_t period = 0;
    if (read_small(dir, "cpu.cfs_quota_us", buf, sizeof(buf)) != 0) return -1;
    if (buf[0] < '0' || buf[0] > '9') return -1;           /* -1: no quota */
    const double quota = strtod(buf, NULL);
    if (read_u64(dir, "cpu.cfs_period_us", &period) != 0 || period == 0 || quota <= 0.0) return -1;
    *out = quota / (double)period;
    return 0;
}

/* The cgroup's memory into cg, its OOM kills (cumulative) into *oom; -1
 * when its usage cannot be read. */
static int read_memory(const budyk_cgroup_ctx_c* ctx, uint64_t host_mem, budyk_cgroup_c* cg,
                       uint64_t* oom) {
    uint64_t current = 0, limit = UINT64_MAX;
    uint64_t stat[2] = { 0, UINT64_MAX };                  /* inactive page cache, v1's limit */
    if (ctx->mem_v2) {
        static const char* const kStat[]   = { "inactive_file" };
        static const char* const kEvents[] = { "oom_kill" };
        if (read_u64(ctx->mem_dir, "memory.current", &current) != 0) return -1;
        (void)read_keys(ctx->mem_dir, "memory.stat", kStat, stat, 1);
        (void)read_keys(ctx->mem_dir, "memory.events", kEvents, oom, 1);
        const double lim = chain_min(ctx->mem_dir, ctx->mem_top, mem_max_v2);
        if (lim > 0.0) limit = (uint64_t)lim;
    } else {
        static const char* const kStat[] = { "total_inactive_file", "hierarchical_memory_limit" };
        static const char* const kOom[]  = { "oom_kill" };
        if (read_u64(ctx->mem_dir, "memory.usage_in_bytes", &current) != 0) return -1;
        (void)read_keys(ctx->mem_dir, "memory.stat", kStat, stat, 2);
        (void)read_keys(ctx->mem_dir, "memory.oom_control", kOom, oom, 1);
        if (stat[1] < CG_NO_LIMIT_V1) {
            limit = stat[1];                               /* the parents' counted */
        } else {
            char buf[64];
            uint64_t v = 0;
            if (read_small(ctx->mem_dir, "memory.limit_in_bytes", buf, sizeof(buf)) == 0 &&
                budyk_cgroup_parse_limit(buf, &v) == 0) limit = v;
        }
    }
    const uint64_t used = current > stat[0] ? current - stat[0] : 0;
    uint64_t eff = limit;
    if (host_mem > 0 && host_mem < eff) eff = host_mem;
    if (eff == UINT64_MAX) eff = 0;                        /* no limit, and no host total read */
    cg->memory_limit     = eff;
    cg->memory_used      = used;
    cg->memory_available = eff > used ? eff - used : 0;
    cg->memory_available_percent =
        eff > 0 ? (double)cg->memory_available * 100.0 / (double)eff : 0.0;
    cg->memory_limited   = (uint8_t)(limit != UINT64_MAX && (host_mem == 0 || limit < host_mem));
    return 0;
}

/* The counter's change since its previous read, none if it went back. */
static uint64_t moved(uint64_t now, uint64_t prev) { return now >= prev ? now - prev : 0; }

int budyk_collect_cgroup_linux(budyk_cgroup_ctx_c* ctx, budyk_sample_c* s) {
    if (ctx == NULL || s == NULL) return -EINVAL;
    memset(&s->cgroup, 0, sizeof(s->cgroup));
    ctx->baseline = 0;

    int fresh = 0;
    char was[4][512];
    memcpy(was[0], ctx->mem_dir, 512);
    memcpy(was[1], ctx->cpu_dir, 512);
    memcpy(was[2], ctx->acct_dir, 512);
    memcpy(was[3], ctx->cpuset_dir, 512);
    if (!ctx->resolved) { resolve(ctx); fresh = 1; }

    const uint64_t host_mem  = s->mem.total;
    const uint32_t host_cpus = s->cpu.count;
    budyk_cgroup_c* cg = &s->cgroup;

    /* Memory: once more after finding the cgroup again, if its files
     * went away (budyk moved, the hierarchy remounted). */
    uint64_t oom = 0;
    int mem_ok = ctx->mem_dir[0] != '\0' && read_memory(ctx, host_mem, cg, &oom) == 0;
    if (!mem_ok && ctx->mem_dir[0] != '\0' && !fresh) {
        resolve(ctx);
        mem_ok = ctx->mem_dir[0] != '\0' && read_memory(ctx, host_mem, cg, &oom) == 0;
    }

    /* CPU. */
    int      cpu_ok = 0;
    uint64_t usage_ns = 0, cpu_stat[3] = { 0, 0, 0 };    /* usage_usec (v2), nr_periods, nr_throttled */
    if (ctx->cpu_dir[0] != '\0') {
        double quota = 0.0;
        char   set[512];
        uint32_t ncpuset = 0;
        if (ctx->cpu_v2) {
            static const char* const kStat[] = { "usage_usec", "nr_periods", "nr_throttled" };
            if (read_keys(ctx->cpu_dir, "cpu.stat", kStat, cpu_stat, 3) > 0) {
                usage_ns = cpu_stat[0] * 1000ULL;
                cpu_ok = 1;
            }
            quota = chain_min(ctx->cpu_dir, ctx->cpu_top, cpu_max_v2);
            if (ctx->cpuset_dir[0] != '\0' &&
                read_small(ctx->cpuset_dir, "cpuset.cpus.effective", set, sizeof(set)) == 0) {
                ncpuset = budyk_cgroup_cpuset_count(set);
            }
        } else {
            static const char* const kStat[] = { "nr_periods", "nr_throttled" };
            if (ctx->acct_dir[0] != '\0' && read_u64(ctx->acct_dir, "cpuacct.usage", &usage_ns) == 0) {
                cpu_ok = 1;
            }
            (void)read_keys(ctx->cpu_dir, "cpu.stat", kStat, cpu_stat + 1, 2);
            quota = chain_min(ctx->cpu_dir, ctx->cpu_top, cpu_quota_v1);
            if (ctx->cpuset_dir[0] != '\0' &&
                (read_small(ctx->cpuset_dir, "cpuset.effective_cpus", set, sizeof(set)) == 0 ||
                 read_small(ctx->cpuset_dir, "cpuset.cpus", set, sizeof(set)) == 0)) {
                ncpuset = budyk_cgroup_cpuset_count(set);
            }
        }
        if (cpu_ok) {
            double lim = (double)host_cpus;
            if (quota > 0.0 && (lim == 0.0 || quota < lim)) lim = quota;
            if (ncpuset > 0 && (lim == 0.0 || (double)ncpuset < lim)) lim = (double)ncpuset;
            cg->cpu_limit   = lim;
            cg->cpu_limited = (uint8_t)(lim > 0.0 && (host_cpus == 0 ? (quota > 0.0 || ncpuset > 0)
                                                                     : lim < (double)host_cpus));
        }
    }

    if (!mem_ok && !cpu_ok) {
        ctx->has_prev = 0;
        return 0;                                          /* no cgroup to read: present = 0 */
    }
    cg->present = 1;

    /* The rates, against the previous read of the same cgroup. */
    const int moved_cg = memcmp(was[0], ctx->mem_dir, 512) != 0 ||
                         memcmp(was[1], ctx->cpu_dir, 512) != 0 ||
                         memcmp(was[2], ctx->acct_dir, 512) != 0 ||
                         memcmp(was[3], ctx->cpuset_dir, 512) != 0;
    const uint64_t now = s->timestamp_nanos;
    if (!ctx->has_prev || moved_cg) {
        ctx->baseline = 1;
    } else {
        const uint64_t dt = now > ctx->prev_ns ? now - ctx->prev_ns : 0;
        if (cpu_ok && dt > 0 && cg->cpu_limit > 0.0) {
            cg->cpu_percent = (double)moved(usage_ns, ctx->usage_ns) * 100.0 /
                              ((double)dt * cg->cpu_limit);
        }
        const uint64_t periods = moved(cpu_stat[1], ctx->periods);
        if (periods > 0) {
            cg->cpu_throttled_percent = (double)moved(cpu_stat[2], ctx->throttled) * 100.0 /
                                        (double)periods;
        }
        const uint64_t kills = moved(oom, ctx->oom_kills);
        cg->oom_kills = kills > UINT32_MAX ? UINT32_MAX : (uint32_t)kills;
    }
    ctx->usage_ns  = usage_ns;
    ctx->periods   = cpu_stat[1];
    ctx->throttled = cpu_stat[2];
    ctx->oom_kills = oom;
    ctx->prev_ns   = now;
    ctx->has_prev  = 1;
    return 0;
}
