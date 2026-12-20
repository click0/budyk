/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/linux/disk.c — aggregate disk throughput via /proc/diskstats. */

#include "core/sample_c.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* /proc/diskstats line layout (kernel ≥ 4.18, 14+ whitespace-separated cols):
 *   major minor name
 *   reads reads_merged sectors_read  ms_reading
 *   writes writes_merged sectors_written ms_writing
 *   ios_in_progress  ms_doing_ios  weighted_ms
 *   [ + discards, flushes on newer kernels — ignored ]
 *
 * Sector size is a hard-coded 512 in the kernel stats layer regardless of
 * the device's physical sector size (see block/genhd.c).
 */

/* Devices stacked on others (device mapper, md, a ZFS zvol, bcache, drbd)
 * are left out like the virtual ones: their I/O is counted again on the
 * disks under them. A zvol on a Proxmox host doubled the totals. */
static int is_noise_name(const char* name) {
    static const char* kSkip[] = {
        "loop", "ram", "zram", "dm-", "md", "fd", "sr", "nbd",
        "zd", "bcache", "drbd"
    };
    for (size_t i = 0; i < sizeof(kSkip) / sizeof(kSkip[0]); ++i) {
        size_t n = strlen(kSkip[i]);
        if (strncmp(name, kSkip[i], n) == 0) return 1;
    }
    return 0;
}

/* Returns 1 if the name looks like a partition rather than a whole disk.
 * /sys/class/block/<name>/partition says so where sysfs is there;
 * otherwise the kernel's naming:
 *   - <disk ending in a digit>p<K> → partition: nvme0n1p1, mmcblk0p1,
 *     and zd0p1 (a zvol's), rbd0p1, pmem0p1, which were counted as disks
 *   - sd<letters><N>    → partition (e.g. sda1, sdb12)
 *   - hd<letters><N>    → partition
 *   - vd<letters><N>    → partition
 *   - xvd<letters><N>   → partition
 * Everything else is treated as whole disk.
 */
static int ends_with_digit_p_digits(const char* name) {
    size_t len = strlen(name);
    size_t i = len;
    while (i > 0 && isdigit((unsigned char)name[i - 1])) --i;
    return i > 1 && i < len && name[i - 1] == 'p' && isdigit((unsigned char)name[i - 2]);
}

static int sd_family_partition(const char* name, const char* prefix) {
    size_t plen = strlen(prefix);
    if (strncmp(name, prefix, plen) != 0) return 0;
    size_t len = strlen(name);
    if (len <= plen) return 0;
    if (!isdigit((unsigned char)name[len - 1])) return 0;
    /* Need at least one letter between prefix and trailing digits. */
    size_t i = plen;
    while (i < len && isalpha((unsigned char)name[i])) ++i;
    return (i > plen && i < len && isdigit((unsigned char)name[i]));
}

static int is_partition_name(const char* name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/class/block/%.64s", budyk_linux_sys_root(), name);
    if (access(path, F_OK) == 0) {
        snprintf(path, sizeof(path), "%s/class/block/%.64s/partition", budyk_linux_sys_root(), name);
        return access(path, F_OK) == 0;
    }
    if (ends_with_digit_p_digits(name)) return 1;
    return sd_family_partition(name, "sd")
        || sd_family_partition(name, "hd")
        || sd_family_partition(name, "vd")
        || sd_family_partition(name, "xvd");
}

/* A disk the kernel hides (/sys/class/block/<name>/hidden is 1): with
 * NVMe native multipath, each path of a namespace (nvme0c0n1) is a hidden
 * disk of its own next to the head (nvme0n1), and both count every I/O
 * in /proc/diskstats: the totals read twice what moved. Without sysfs, a
 * name of the paths' form, nvme<N>c<N>n<N>. */
static int is_hidden_disk(const char* name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/class/block/%.64s/hidden", budyk_linux_sys_root(), name);
    FILE* f = fopen(path, "re");
    if (f != NULL) {
        int hidden = 0;
        if (fscanf(f, "%d", &hidden) != 1) hidden = 0;
        fclose(f);
        return hidden == 1;
    }
    snprintf(path, sizeof(path), "%s/class/block/%.64s", budyk_linux_sys_root(), name);
    if (access(path, F_OK) == 0) return 0;      /* sysfs is there, without the file */
    if (strncmp(name, "nvme", 4) != 0) return 0;
    const char* p = name + 4;
    int parts = 0;
    for (const char* sep = "cn"; *sep != '\0'; ++sep) {
        if (!isdigit((unsigned char)*p)) return 0;
        while (isdigit((unsigned char)*p)) ++p;
        if (*p != *sep) return 0;
        ++p;
        ++parts;
    }
    if (!isdigit((unsigned char)*p)) return 0;
    while (isdigit((unsigned char)*p)) ++p;
    return parts == 2 && *p == '\0';
}

int budyk_collect_disk_linux(budyk_disk_ctx_c* ctx, budyk_sample_c* s) {
    return budyk_collect_disk_linux_ex(ctx, s, NULL);
}

/* Per device: counters c[] = bytes read, bytes written, reads, writes,
 * ms with I/O in flight (io_ticks, field 13). busy_percent is that
 * time's share of the interval. */
int budyk_collect_disk_linux_ex(budyk_disk_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d) {
    if (ctx == NULL || s == NULL) return -EINVAL;
    budyk_entity_prev_c next[BUDYK_MAX_ENTITIES];
    uint32_t nnext = 0;
    const uint64_t ddns = d != NULL && d->disk_prev_ns != 0 && s->timestamp_nanos > d->disk_prev_ns
                       ? s->timestamp_nanos - d->disk_prev_ns : 0;
    if (d != NULL) d->ndisks = 0;

    char path[512];
    snprintf(path, sizeof(path), "%s/diskstats", budyk_linux_proc_root());
    FILE* f = fopen(path, "re");
    if (f == NULL) return -errno;

    budyk_counted_c counted[BUDYK_MAX_COUNTED] = {{"", 0, 0}};
    const uint64_t  wrap = budyk_linux_counter_wrap();   /* 2^32 on a 32-bit kernel, else 0 */
    uint32_t ncounted     = 0;
    uint32_t counted_pos  = 0;
    uint64_t read_moved   = 0;
    uint64_t write_moved  = 0;
    uint32_t device_count = 0;

    char line[512];
    while (fgets(line, sizeof(line), f) != NULL) {
        unsigned int maj, min_;
        char name[64];
        unsigned long long r, rm, rs, rms, w, wm, ws, wms, inflight = 0, ticks = 0;
        int parsed = sscanf(line, " %u %u %63s %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
                            &maj, &min_, name, &r, &rm, &rs, &rms, &w, &wm, &ws, &wms,
                            &inflight, &ticks);
        if (parsed < 11) continue;
        if (is_noise_name(name))     continue;
        if (is_partition_name(name)) continue;
        if (is_hidden_disk(name))    continue;

        /* Sectors of 512 bytes: a 32-bit kernel's sector counts wrap at
         * 2^32 sectors, 2^41 bytes; its I/O counts at 2^32. io_ticks
         * is printed 32-bit on every kernel and left as it was. */
        budyk_counted_add(ctx->dev, ctx->ndev, &counted_pos, counted, &ncounted, name,
                          rs * 512ULL, ws * 512ULL, wrap * 512ULL, &read_moved, &write_moved);
        ++device_count;

        if (d != NULL && d->ndisks < BUDYK_MAX_ENTITIES) {
            const uint64_t now[5] = { rs * 512ULL, ws * 512ULL, r, w, ticks };
            const budyk_entity_prev_c* p = budyk_find_prev(d->disk_prev, d->ndisk_prev, name);
            budyk_disk_dev_c* dev = &d->disks[d->ndisks++];
            memset(dev, 0, sizeof(*dev));
            snprintf(dev->name, sizeof(dev->name), "%.31s", name);
            if (p != NULL && ddns > 0) {
                dev->read_bytes_per_sec  = budyk_rate_u64_mod(now[0], &p->c[0], ddns, wrap * 512ULL);
                dev->write_bytes_per_sec = budyk_rate_u64_mod(now[1], &p->c[1], ddns, wrap * 512ULL);
                dev->reads_per_sec       = budyk_rate_mod(now[2], &p->c[2], ddns, wrap);
                dev->writes_per_sec      = budyk_rate_mod(now[3], &p->c[3], ddns, wrap);
                /* io_ticks is in ms: ms per s / 10 = percent */
                dev->busy_percent        = budyk_rate(now[4], &p->c[4], ddns) / 10.0;
                if (dev->busy_percent > 100.0) dev->busy_percent = 100.0;
            }
            budyk_entity_prev_c* n = &next[nnext++];
            memset(n, 0, sizeof(*n));
            snprintf(n->name, sizeof(n->name), "%.31s", name);
            memcpy(n->c, now, sizeof(now));
        }
    }
    fclose(f);

    s->disk.device_count = device_count;

    if (!ctx->has_prev || s->timestamp_nanos <= ctx->prev_ns) {
        s->disk.read_bytes_per_sec  = 0;
        s->disk.write_bytes_per_sec = 0;
    } else {
        const uint64_t dns  = s->timestamp_nanos - ctx->prev_ns;
        const uint64_t zero = 0;
        s->disk.read_bytes_per_sec  = budyk_rate_u64(read_moved,  &zero, dns);
        s->disk.write_bytes_per_sec = budyk_rate_u64(write_moved, &zero, dns);
    }

    if (d != NULL) {
        memcpy(d->disk_prev, next, sizeof(next[0]) * nnext);
        d->ndisk_prev   = nnext;
        d->disk_prev_ns = s->timestamp_nanos;
    }
    memcpy(ctx->dev, counted, sizeof(counted[0]) * ncounted);
    ctx->ndev               = ncounted;
    ctx->prev_ns            = s->timestamp_nanos;
    ctx->has_prev           = 1;
    return 0;
}
