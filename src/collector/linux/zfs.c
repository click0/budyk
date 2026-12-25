/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/linux/zfs.c — ZFS on Linux: the ARC and the L2ARC from
 * /proc/spl/kstat/zfs/arcstats, each imported pool's state from
 * /proc/spl/kstat/zfs/<pool>/state (OpenZFS 0.8 and later), each
 * dataset's I/O from /proc/spl/kstat/zfs/<pool>/objset-0x<id> (a mounted
 * filesystem's, a volume's). /proc/spl is the module's, not a
 * namespace's: a container sees the host's. */

#include "core/sample_c.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* Each objset kstat in the pool's directory: a dataset's counters. One
 * unmounted since the directory was read is gone, and left out. */
static void read_datasets(budyk_zfs_ctx_c* ctx, budyk_zfs_c* z, budyk_detail_c* d,
                          const char* pool) {
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/spl/kstat/zfs/%s", budyk_linux_proc_root(), pool);
    if (n < 0 || (size_t)n >= sizeof(path)) return;
    DIR* dir = opendir(path);
    if (dir == NULL) return;
    struct dirent* ent;
    while ((ent = readdir(dir)) != NULL) {
        uint64_t id = 0;
        if (!budyk_zfs_objset_id(ent->d_name, &id)) continue;
        n = snprintf(path, sizeof(path), "%s/spl/kstat/zfs/%s/%s", budyk_linux_proc_root(),
                     pool, ent->d_name);
        if (n < 0 || (size_t)n >= sizeof(path)) continue;
        FILE* f = fopen(path, "re");
        if (f == NULL) continue;
        budyk_objset_c o;
        memset(&o, 0, sizeof(o));
        char line[512];
        while (fgets(line, sizeof(line), f) != NULL) budyk_zfs_objset_line(line, &o);
        const int failed = ferror(f);
        fclose(f);
        if (failed) continue;
        budyk_zfs_add_dataset(ctx, z, d, budyk_zfs_dataset_key(pool, id), &o);
    }
    closedir(dir);
}

int budyk_collect_zfs_linux(budyk_zfs_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d) {
    if (ctx == NULL || s == NULL) return -EINVAL;
    memset(&s->zfs, 0, sizeof(s->zfs));
    if (d != NULL) d->npools = d->ndatasets = 0;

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
        budyk_zfs_datasets_forget(ctx);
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
     * "zfs/<pool>"); its state is one word, its datasets' kstats beside
     * it. An entry with no state under it (a file: arcstats, dbufstats
     * ...) is not one, and a pool exported meanwhile is gone. */
    budyk_zfs_datasets_begin(ctx, s->timestamp_nanos);
    snprintf(path, sizeof(path), "%s/spl/kstat/zfs", budyk_linux_proc_root());
    DIR* dir = opendir(path);
    if (dir != NULL) {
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
            read_datasets(ctx, &s->zfs, d, ent->d_name);
        }
        closedir(dir);
    }
    budyk_zfs_datasets_end(ctx, &s->zfs, d);
    budyk_zfs_sort_pools(d);
    return 0;
}
