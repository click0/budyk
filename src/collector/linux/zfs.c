/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/linux/zfs.c — ZFS on Linux: the ARC and the L2ARC from
 * /proc/spl/kstat/zfs/arcstats, each imported pool's state from
 * /proc/spl/kstat/zfs/<pool>/state (OpenZFS 0.8 and later). /proc/spl
 * is the module's, not a namespace's: a container sees the host's. */

#include "core/sample_c.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

int budyk_collect_zfs_linux(budyk_zfs_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d) {
    if (ctx == NULL || s == NULL) return -EINVAL;
    memset(&s->zfs, 0, sizeof(s->zfs));
    if (d != NULL) d->npools = 0;

    char path[1024];
    snprintf(path, sizeof(path), "%s/spl/kstat/zfs/arcstats", budyk_linux_proc_root());
    FILE* f = fopen(path, "re");
    if (f == NULL) {
        const int e = errno;
        if (e != ENOENT && e != ENOTDIR) return -e;
        /* No ZFS module: nothing to read, and the next read once it is
         * loaded is a first one. */
        ctx->has_prev = 0;
        ctx->baseline = 0;
        return 0;
    }
    budyk_arcstats_c a;
    memset(&a, 0, sizeof(a));
    char line[256];
    while (fgets(line, sizeof(line), f) != NULL) budyk_zfs_arcstats_line(line, &a);
    const int failed = ferror(f);
    fclose(f);
    if (failed) return -EIO;
    if ((a.found & BUDYK_ARC_NEEDED) != BUDYK_ARC_NEEDED) return -EPROTO;
    budyk_zfs_arc_totals(ctx, &a, s->timestamp_nanos, &s->zfs);
    s->zfs.present = 1;

    /* Each directory beside arcstats is a pool (the kstats of module
     * "zfs/<pool>"); its state is one word. An entry with no state under
     * it (a file: arcstats, dbufstats ...) is not one, and a pool
     * exported meanwhile is gone. */
    snprintf(path, sizeof(path), "%s/spl/kstat/zfs", budyk_linux_proc_root());
    DIR* dir = opendir(path);
    if (dir == NULL) return 0;
    struct dirent* ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/spl/kstat/zfs/%s/state", budyk_linux_proc_root(),
                 ent->d_name);
        FILE* sf = fopen(path, "re");
        if (sf == NULL) continue;
        char text[64];
        if (fgets(text, sizeof(text), sf) == NULL) text[0] = '\0';
        fclose(sf);
        char state[16];
        budyk_zfs_pool_state(text, state);
        budyk_zfs_add_pool(&s->zfs, d, ent->d_name, state);
    }
    closedir(dir);
    budyk_zfs_sort_pools(d);
    return 0;
}
