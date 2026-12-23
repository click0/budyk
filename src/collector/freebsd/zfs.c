/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/freebsd/zfs.c — ZFS on FreeBSD: the ARC and the L2ARC from
 * kstat.zfs.misc.arcstats, each imported pool's state from
 * kstat.zfs.<pool>.misc.state. OpenZFS's kstats are sysctls there
 * (kstat.<module>[.<pool>].<class>.<name>, the SPL's spl_kstat.c). */

#include "core/sample_c.h"

#include <sys/types.h>
#include <sys/sysctl.h>

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* The OID after `mib`, nodes included and those CTLFLAG_SKIP hides (a
 * pool's state is a raw kstat, which the SPL marks so): what
 * CTL_SYSCTL_NEXTNOSKIP walks. Past a node's whole subtree, ask for the
 * node's OID with INT_MAX appended: no child is past that, so the walk
 * goes on at the node's next sibling (kern_sysctl.c,
 * sysctl_sysctl_next_action()). */
static int oid_next(const int* mib, u_int len, int* out, u_int* out_len) {
    int q[CTL_MAXNAME + 2];
    if (len + 2 > CTL_MAXNAME + 2) return -EINVAL;
    q[0] = CTL_SYSCTL;
    q[1] = CTL_SYSCTL_NEXTNOSKIP;
    memcpy(q + 2, mib, len * sizeof(int));
    size_t sz = CTL_MAXNAME * sizeof(int);
    if (sysctl(q, len + 2, out, &sz, NULL, 0) != 0) return -errno;
    *out_len = (u_int)(sz / sizeof(int));
    return 0;
}

/* An OID's name, its components joined with dots. */
static int oid_name(const int* mib, u_int len, char* buf, size_t cap) {
    int q[CTL_MAXNAME + 2];
    if (len + 2 > CTL_MAXNAME + 2 || cap < 2) return -EINVAL;
    q[0] = CTL_SYSCTL;
    q[1] = CTL_SYSCTL_NAME;
    memcpy(q + 2, mib, len * sizeof(int));
    size_t sz = cap - 1;
    if (sysctl(q, len + 2, buf, &sz, NULL, 0) != 0) return -errno;
    buf[sz < cap ? sz : cap - 1] = '\0';
    return 0;
}

static int under(const int* mib, u_int len, const int* node, u_int node_len) {
    return len > node_len && memcmp(mib, node, node_len * sizeof(int)) == 0;
}

/* The state of the pool whose node is `node` (named `name`, "kstat.zfs.<pool>",
 * the pool's name as the kernel has it: each '.' in it written "%25"):
 * its child "misc", that one's child "state", found child by child (the
 * state is hidden from the plain walk). 1 when found. */
static int pool_state(const int* node, u_int len, const char* name, char out[16]) {
    char misc[1040], state[1040], seen[1040];   /* name: under 1024 */
    snprintf(misc, sizeof(misc), "%s.misc", name);
    snprintf(state, sizeof(state), "%s.misc.state", name);
    if (len + 3 > CTL_MAXNAME) return 0;

    int cur[CTL_MAXNAME];
    u_int cur_len = 0;
    if (oid_next(node, len, cur, &cur_len) != 0) return 0;
    for (int guard = 0; guard < 256 && under(cur, cur_len, node, len); ++guard) {
        int cls[CTL_MAXNAME];
        memcpy(cls, cur, (len + 1) * sizeof(int));
        if (oid_name(cls, len + 1, seen, sizeof(seen)) == 0 && strcmp(seen, misc) == 0) {
            int leaf[CTL_MAXNAME];
            u_int leaf_len = 0;
            if (oid_next(cls, len + 1, leaf, &leaf_len) != 0) return 0;
            for (int g = 0; g < 256 && under(leaf, leaf_len, cls, len + 1); ++g) {
                int at[CTL_MAXNAME];
                memcpy(at, leaf, (len + 2) * sizeof(int));
                if (oid_name(at, len + 2, seen, sizeof(seen)) == 0 && strcmp(seen, state) == 0) {
                    char text[256];
                    size_t sz = sizeof(text) - 1;
                    if (sysctl(at, len + 2, text, &sz, NULL, 0) != 0) return 0;
                    text[sz < sizeof(text) ? sz : sizeof(text) - 1] = '\0';
                    budyk_zfs_pool_state(text, out);
                    return 1;
                }
                at[len + 2] = INT_MAX;
                if (oid_next(at, len + 3, leaf, &leaf_len) != 0) return 0;
            }
            return 0;
        }
        cls[len + 1] = INT_MAX;
        if (oid_next(cls, len + 2, cur, &cur_len) != 0) return 0;
    }
    return 0;
}

/* Each child of kstat.zfs with a misc.state under it is a pool; the
 * others are the module's own classes (misc: arcstats, ...). A pool's
 * node has the pool's name with each '.' written "%25" by the kernel
 * (sysctl_escape_name()): a name of 255 bytes is up to 765 there. */
static void read_pools(budyk_zfs_c* z, budyk_detail_c* d) {
    int top[CTL_MAXNAME];
    size_t top_size = CTL_MAXNAME;
    if (sysctlnametomib("kstat.zfs", top, &top_size) != 0) return;
    const u_int top_len = (u_int)top_size;
    if (top_len + 2 > CTL_MAXNAME) return;

    int cur[CTL_MAXNAME];
    u_int cur_len = 0;
    if (oid_next(top, top_len, cur, &cur_len) != 0) return;
    for (int guard = 0; guard < 4096 && under(cur, cur_len, top, top_len); ++guard) {
        int node[CTL_MAXNAME];
        memcpy(node, cur, (top_len + 1) * sizeof(int));
        char name[1024];
        char state[16];
        if (oid_name(node, top_len + 1, name, sizeof(name)) == 0 &&
            strncmp(name, "kstat.zfs.", 10) == 0 && name[10] != '\0' &&
            pool_state(node, top_len + 1, name, state)) {
            char pool[256];
            budyk_zfs_sysctl_unescape(name + 10, pool, sizeof(pool));
            budyk_zfs_add_pool(z, d, pool, state);
        }
        node[top_len + 1] = INT_MAX;
        if (oid_next(node, top_len + 2, cur, &cur_len) != 0) break;
    }
}

int budyk_collect_zfs_freebsd(budyk_zfs_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d) {
    static const struct {
        const char* name;
        uint32_t    bit;
        size_t      off;
    } kFields[] = {
        { "kstat.zfs.misc.arcstats.size",      BUDYK_ARC_SIZE,      offsetof(budyk_arcstats_c, size) },
        { "kstat.zfs.misc.arcstats.c",         BUDYK_ARC_C,         offsetof(budyk_arcstats_c, c) },
        { "kstat.zfs.misc.arcstats.c_min",     BUDYK_ARC_C_MIN,     offsetof(budyk_arcstats_c, c_min) },
        { "kstat.zfs.misc.arcstats.c_max",     BUDYK_ARC_C_MAX,     offsetof(budyk_arcstats_c, c_max) },
        { "kstat.zfs.misc.arcstats.hits",      BUDYK_ARC_HITS,      offsetof(budyk_arcstats_c, hits) },
        { "kstat.zfs.misc.arcstats.misses",    BUDYK_ARC_MISSES,    offsetof(budyk_arcstats_c, misses) },
        { "kstat.zfs.misc.arcstats.l2_size",   BUDYK_ARC_L2_SIZE,   offsetof(budyk_arcstats_c, l2_size) },
        { "kstat.zfs.misc.arcstats.l2_hits",   BUDYK_ARC_L2_HITS,   offsetof(budyk_arcstats_c, l2_hits) },
        { "kstat.zfs.misc.arcstats.l2_misses", BUDYK_ARC_L2_MISSES, offsetof(budyk_arcstats_c, l2_misses) },
    };
    if (ctx == NULL || s == NULL) return -EINVAL;
    memset(&s->zfs, 0, sizeof(s->zfs));
    if (d != NULL) d->npools = 0;

    budyk_arcstats_c a;
    memset(&a, 0, sizeof(a));
    for (size_t i = 0; i < sizeof(kFields) / sizeof(kFields[0]); ++i) {
        uint64_t v = 0;
        size_t sz = sizeof(v);
        if (sysctlbyname(kFields[i].name, &v, &sz, NULL, 0) != 0) {
            if (i == 0 && errno == ENOENT) {
                /* zfs.ko not loaded: nothing to read, and the next read
                 * once it is loaded is a first one. */
                ctx->has_prev = 0;
                ctx->baseline = 0;
                return 0;
            }
            continue;
        }
        if (sz != sizeof(v)) continue;
        memcpy((char*)&a + kFields[i].off, &v, sizeof(v));
        a.found |= kFields[i].bit;
    }
    if ((a.found & BUDYK_ARC_NEEDED) != BUDYK_ARC_NEEDED) return -EPROTO;
    budyk_zfs_arc_totals(ctx, &a, s->timestamp_nanos, &s->zfs);
    s->zfs.present = 1;
    read_pools(&s->zfs, d);
    budyk_zfs_sort_pools(d);
    return 0;
}
