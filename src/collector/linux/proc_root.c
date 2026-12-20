/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/linux/proc_root.c — where the CPU, disk, network,
 * netstat, process and filesystem collectors find /proc. Tests point it at a fixture tree. */

#include "core/sample_c.h"

#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>

static char g_root[256] = "/proc";

void budyk_linux_set_proc_root(const char* root) {
    snprintf(g_root, sizeof(g_root), "%s", root != NULL ? root : "/proc");
}

const char* budyk_linux_proc_root(void) {
    return g_root;
}

static char g_sys_root[256] = "/sys";

void budyk_linux_set_sys_root(const char* root) {
    snprintf(g_sys_root, sizeof(g_sys_root), "%s", root != NULL ? root : "/sys");
}

const char* budyk_linux_sys_root(void) {
    return g_sys_root;
}

/* "" for none; never ends in '/', so a mount point is appended as it is. */
static char g_host_root[256] = "";

void budyk_linux_set_host_root(const char* root) {
    snprintf(g_host_root, sizeof(g_host_root), "%s", root != NULL ? root : "");
    size_t n = strlen(g_host_root);
    while (n > 0 && g_host_root[n - 1] == '/') g_host_root[--n] = '\0';
}

const char* budyk_linux_host_root(void) {
    return g_host_root;
}

/* -1: not known yet, from uname(2) on first use; 0 or 1 once known. */
static int g_kernel_32bit = -1;

void budyk_linux_set_kernel_32bit(int on) {
    g_kernel_32bit = on < 0 ? -1 : (on != 0);
}

uint64_t budyk_linux_counter_wrap(void) {
    if (g_kernel_32bit < 0) {
        /* A 64-bit kernel says so in its machine name (x86_64, aarch64,
         * ppc64le, riscv64, ...), but s390x. */
        struct utsname u;
        g_kernel_32bit = uname(&u) == 0 && strstr(u.machine, "64") == NULL &&
                         strcmp(u.machine, "s390x") != 0;
    }
    return g_kernel_32bit ? (1ULL << 32) : 0;
}
