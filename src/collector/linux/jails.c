/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/linux/jails.c — Linux has no jails: the group reads present
 * = 0 (a container's own limits are the cgroup group's). */

#include "core/sample_c.h"

#include <errno.h>
#include <string.h>

int budyk_collect_jails_linux(budyk_jails_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d) {
    if (ctx == NULL || s == NULL) return -EINVAL;
    memset(&s->jails, 0, sizeof(s->jails));
    if (d != NULL) d->njails = 0;
    ctx->baseline = 0;
    ctx->racct_errno = 0;
    return 0;
}
