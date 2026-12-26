/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/freebsd/jails.c — the jails: jail_get(2)'s walk (jid, name,
 * host.hostname, path, vnet), and kern.proc.proc's processes by
 * ki_jid for what each uses. Nothing of that needs root: jls(8) and
 * ps(1) read the same as any user, unless the system hides other users'
 * or jails' processes (then the group is left out, as the proc group
 * is). Each listed jail's RACCT, its usage and its rctl(8) limits, does:
 * rctl_get_racct(2) and rctl_get_rules(2) are EPERM for any other user,
 * and ENOSYS while RACCT is off (kern.racct.enable=0, a loader tunable).
 * So does a VNET jail's traffic: jail_net.c's helper reads it. */

#include "core/sample_c.h"

#include <sys/param.h>    /* MAXHOSTNAMELEN, MAXPATHLEN; before sys/jail.h */
#include <sys/jail.h>
#include <sys/rctl.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <sys/user.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int sysctl_int(const char* name, int dflt) {
    int v = 0;
    size_t len = sizeof(v);
    return sysctlbyname(name, &v, &len, NULL, 0) == 0 && len == sizeof(v) ? v : dflt;
}

/* The parameters' names: iov_base is not const, and the kernel only
 * reads them. */
static char p_lastjid[] = "lastjid", p_jid[] = "jid", p_name[] = "name",
            p_host[] = "host.hostname", p_path[] = "path", p_vnet[] = "vnet",
            p_errmsg[] = "errmsg";

/* The most parameters a read asks for: lastjid, jid, name,
 * host.hostname, path, vnet, errmsg; a name and a value each. */
#define JAIL_PARAMS 7

static void param(struct iovec* iov, unsigned* n, char* name, void* value, size_t len) {
    if (*n + 2 > 2 * JAIL_PARAMS) return;   /* never: a parameter added without its room */
    iov[*n].iov_base = name;
    iov[*n].iov_len  = strlen(name) + 1;
    iov[*n + 1].iov_base = value;
    iov[*n + 1].iov_len  = len;
    *n += 2;
}

/* Each jail after `lastjid`, in jid order, until there is none (ENOENT).
 * A dying jail is left out (no JAIL_DYING). */
static int read_jails(budyk_jails_c* j, budyk_detail_c* d) {
    const int vimage = sysctl_int("kern.features.vimage", 0) != 0;
    int lastjid = 0;
    for (int guard = 0; guard < 100000; ++guard) {
        int  jid = 0, vnet = 0;
        /* The kernel's own sizes: a value longer than its buffer is
         * EINVAL, not cut. */
        char name[MAXHOSTNAMELEN], host[MAXHOSTNAMELEN], path[MAXPATHLEN], errmsg[256];
        name[0] = host[0] = path[0] = errmsg[0] = '\0';
        struct iovec iov[2 * JAIL_PARAMS];
        unsigned n = 0;
        param(iov, &n, p_lastjid, &lastjid, sizeof(lastjid));
        param(iov, &n, p_jid, &jid, sizeof(jid));
        param(iov, &n, p_name, name, sizeof(name));
        param(iov, &n, p_host, host, sizeof(host));
        param(iov, &n, p_path, path, sizeof(path));
        if (vimage) param(iov, &n, p_vnet, &vnet, sizeof(vnet));
        param(iov, &n, p_errmsg, errmsg, sizeof(errmsg));
        const int got = jail_get(iov, n, 0);
        if (got < 0) return errno == ENOENT ? 0 : -errno;
        name[sizeof(name) - 1] = host[sizeof(host) - 1] = path[sizeof(path) - 1] = '\0';
        /* vnet is a jailsys parameter: 1 (JAIL_SYS_NEW) a stack of its
         * own, 2 (JAIL_SYS_INHERIT) the host's. */
        budyk_jails_add_jail(j, d, (uint32_t)got, name, host, path, vnet == JAIL_SYS_NEW);
        lastjid = got;
    }
    return 0;
}

/* The rules of every jail into ctx->racct_rules: one call, for rctl
 * walks every process for them. 0, or -errno. */
static int read_rules(budyk_jails_ctx_c* ctx) {
    static const char filter[] = "jail:";
    for (;;) {
        if (ctx->racct_cap == 0) {
            ctx->racct_rules = (char*)malloc(4096);
            if (ctx->racct_rules == NULL) return -ENOMEM;
            ctx->racct_cap = 4096;
        }
        if (rctl_get_rules(filter, sizeof(filter), ctx->racct_rules, ctx->racct_cap) == 0) {
            ctx->racct_rules[ctx->racct_cap - 1] = '\0';
            return 0;
        }
        /* The kernel allocates the buffer's size on every call: grown
         * only when the rules do not fit, at most 1 MiB. */
        if (errno != ERANGE || ctx->racct_cap >= (1u << 20)) return -errno;
        char* more = (char*)realloc(ctx->racct_rules, (size_t)ctx->racct_cap * 2);
        if (more == NULL) return -ENOMEM;
        ctx->racct_rules = more;
        ctx->racct_cap *= 2;
    }
}

/* Each listed jail's RACCT: its limits from the rules, its usage from
 * rctl_get_racct(2). ctx->racct_errno says why there is none. */
static void read_racct(budyk_jails_ctx_c* ctx, budyk_detail_c* d) {
    ctx->racct_errno = 0;
    if (d == NULL || d->njails == 0) return;
    const int rc = read_rules(ctx);
    if (rc != 0) {
        ctx->racct_errno = -rc;
        return;
    }
    budyk_racct_apply_rules(d, ctx->racct_rules);
    for (uint32_t i = 0; i < d->njails; ++i) {
        budyk_jail_c* x = &d->jails[i];
        /* A name with a colon is not one rctl can be asked about: the
         * filter would name another jail, or a resource. */
        if (strchr(x->name, ':') != NULL || x->name[0] == '\0') continue;
        char filter[sizeof(x->name) + 8];
        char out[2048];   /* some 400 bytes: 25 resources */
        const int n = snprintf(filter, sizeof(filter), "jail:%s:", x->name);
        if (n < 0 || (size_t)n >= sizeof(filter)) continue;
        if (rctl_get_racct(filter, (size_t)n + 1, out, sizeof(out)) != 0) {
            if (errno == ENOSYS || errno == EPERM) {
                ctx->racct_errno = errno;
                return;
            }
            continue;   /* this jail's: gone since the walk */
        }
        out[sizeof(out) - 1] = '\0';
        if (budyk_racct_parse_usage(out, x->racct) > 0) x->has_racct = 1;
    }
}

int budyk_collect_jails_freebsd(budyk_jails_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d) {
    if (ctx == NULL || s == NULL) return -EINVAL;
    memset(&s->jails, 0, sizeof(s->jails));
    if (d != NULL) d->njails = 0;
    ctx->racct_errno = 0;
    ctx->net_errno   = 0;

    /* Other users' processes, or the jails', hidden from budyk's user:
     * the sums would be of what it may see. */
    if (geteuid() != 0 &&
        (sysctl_int("security.bsd.see_other_uids", 1) == 0 ||
         sysctl_int("security.bsd.see_other_gids", 1) == 0 ||
         sysctl_int("security.bsd.see_jail_proc", 1) == 0 ||
         sysctl_int("security.mac.seeotheruids.enabled", 0) == 1)) {
        return -EACCES;
    }

    /* A process's start as time since boot (ki_start is p_start plus the
     * boot time, as system.c reads it), against CLOCK_UPTIME's now. */
    struct timeval bt;
    size_t bt_len = sizeof(bt);
    if (sysctlbyname("kern.boottime", &bt, &bt_len, NULL, 0) != 0) bt_len = 0;
    const uint64_t boot_us = bt_len == sizeof(bt)
        ? (uint64_t)bt.tv_sec * 1000000u + (uint64_t)bt.tv_usec : 0;
    struct timespec up;
    if (clock_gettime(CLOCK_UPTIME, &up) != 0) return -errno;
    const uint64_t up_us = (uint64_t)up.tv_sec * 1000000u + (uint64_t)up.tv_nsec / 1000u;

    budyk_jails_begin(ctx, &s->jails, d, s->timestamp_nanos, up_us);
    int rc = read_jails(&s->jails, d);
    if (rc != 0) return rc;

    /* No jail, no jailed process: the process table is not read again
     * (the proc group has read it), the common host's case. */
    struct kinfo_proc* procs = NULL;
    size_t bytes = 0;
    for (int attempt = 0; attempt < 2 && s->jails.count > 0; ++attempt) {
        bytes = 0;
        if (sysctlbyname("kern.proc.proc", NULL, &bytes, NULL, 0) != 0) return -errno;
        if (bytes == 0) break;
        bytes += bytes / 8;
        procs = (struct kinfo_proc*)malloc(bytes);
        if (procs == NULL) return -ENOMEM;
        if (sysctlbyname("kern.proc.proc", procs, &bytes, NULL, 0) == 0) break;
        const int e = errno;
        free(procs);
        procs = NULL;
        if (e != ENOMEM) return -e;
    }
    const uint64_t page = (uint64_t)getpagesize();
    const size_t n = procs != NULL ? bytes / sizeof(struct kinfo_proc) : 0;
    for (size_t i = 0; i < n; ++i) {
        const struct kinfo_proc* kp = &procs[i];
        if (kp->ki_jid <= 0) continue;
        const uint64_t start_us = (uint64_t)kp->ki_start.tv_sec * 1000000u +
                                  (uint64_t)kp->ki_start.tv_usec;
        budyk_jails_add_proc(ctx, &s->jails, d, (uint32_t)kp->ki_jid, kp->ki_pid,
                             start_us > boot_us ? start_us - boot_us : 0,
                             (uint64_t)kp->ki_runtime, (uint64_t)kp->ki_rssize * page);
    }
    free(procs);

    read_racct(ctx, d);
    /* After the processes and RACCT: the helper's children are in the
     * jails while they read. */
    const int net = budyk_jail_net_read(ctx, d, 100);
    if (net != 0) ctx->net_errno = -net;

    const int ncpu = sysctl_int("hw.ncpu", 1);
    budyk_jails_end(ctx, &s->jails, d, ncpu > 0 ? (uint32_t)ncpu : 1u);
    s->jails.present = 1;
    return 0;
}
