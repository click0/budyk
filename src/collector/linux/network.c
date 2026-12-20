/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/linux/network.c — aggregate net throughput via /proc/net/dev. */

#include "core/sample_c.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* /proc/net/dev format (2 header lines, then one line per interface):
 *   ifname:  rx_bytes rx_packets rx_errs rx_drop rx_fifo rx_frame
 *            rx_compressed rx_multicast
 *            tx_bytes tx_packets tx_errs tx_drop tx_fifo tx_colls
 *            tx_carrier tx_compressed
 *
 * The loopback interface is skipped — its traffic is internal and
 * drowns out anomaly signals for real NICs.
 */

/* IFF_UP from /sys/class/net/<if>/flags (hex); 1 when it cannot be read. */
static uint8_t iface_up(const char* name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/class/net/%.64s/flags", budyk_linux_sys_root(), name);
    FILE* f = fopen(path, "re");
    if (f == NULL) return 1;
    unsigned int flags = 1;
    if (fscanf(f, "%x", &flags) != 1) flags = 1;
    fclose(f);
    return (uint8_t)((flags & 0x1u) != 0);
}

static int iface_is_device(const char* name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/class/net/%.64s/device", budyk_linux_sys_root(), name);
    return access(path, F_OK) == 0;
}

/* Whether the interface's traffic counts in the totals: it is a device
 * (a NIC, Wi-Fi, a VM's virtio: /sys/class/net/<if>/device) and not one
 * enslaved to another device, whose counters have its traffic already
 * (Azure's SR-IOV VF under hv_netvsc's eth0). A veth, bridge, bond,
 * VLAN, tun/tap or WireGuard interface has no device, and the traffic it
 * carries crosses one as well: a container's packet went through its
 * veth, docker0 and eth0, three times in the total. A bond's or a
 * bridge's ports are devices under a master that is not: they count. */
/* An interface number from /sys/class/net/<if>/<file>; -1 unreadable. */
static long iface_number(const char* name, const char* file) {
    char path[512];
    snprintf(path, sizeof(path), "%s/class/net/%.64s/%s", budyk_linux_sys_root(), name, file);
    FILE* f = fopen(path, "re");
    if (f == NULL) return -1;
    long v = -1;
    if (fscanf(f, "%ld", &v) != 1) v = -1;
    fclose(f);
    return v;
}

static int iface_physical(const char* name) {
    if (!iface_is_device(name)) return 0;
    /* A port of a switch chip (DSA: lan1..lan4 on a router board) is a
     * device whose link is another interface, its conduit (eth0): iflink
     * is the conduit's ifindex. The traffic crosses both, and counted
     * twice. */
    const long iflink = iface_number(name, "iflink");
    const long ifindex = iface_number(name, "ifindex");
    if (iflink > 0 && ifindex > 0 && iflink != ifindex) return 0;
    char path[512], target[512];
    snprintf(path, sizeof(path), "%s/class/net/%.64s/master", budyk_linux_sys_root(), name);
    const ssize_t n = readlink(path, target, sizeof(target) - 1);
    if (n <= 0) return 1;
    target[n] = '\0';
    const char* master = strrchr(target, '/');
    return !iface_is_device(master != NULL ? master + 1 : target);
}

int budyk_collect_network_linux(budyk_net_ctx_c* ctx, budyk_sample_c* s) {
    return budyk_collect_network_linux_ex(ctx, s, NULL);
}

/* Per interface: counters c[] = rx bytes, tx bytes, rx packets, tx
 * packets, rx errors, tx errors, rx drops. */
int budyk_collect_network_linux_ex(budyk_net_ctx_c* ctx, budyk_sample_c* s, budyk_detail_c* d) {
    if (ctx == NULL || s == NULL) return -EINVAL;
    budyk_entity_prev_c next[BUDYK_MAX_ENTITIES];
    uint32_t nnext = 0;
    const uint64_t ddns = d != NULL && d->iface_prev_ns != 0 && s->timestamp_nanos > d->iface_prev_ns
                       ? s->timestamp_nanos - d->iface_prev_ns : 0;
    if (d != NULL) d->nifaces = 0;

    char path[512];
    snprintf(path, sizeof(path), "%s/net/dev", budyk_linux_proc_root());
    FILE* f = fopen(path, "re");
    if (f == NULL) return -errno;

    budyk_counted_c counted[BUDYK_MAX_COUNTED] = {{"", 0, 0}};
    const uint64_t  wrap = budyk_linux_counter_wrap();   /* 2^32 on a 32-bit kernel, else 0 */
    uint32_t ncounted    = 0;
    uint32_t counted_pos = 0;
    uint64_t rx_moved    = 0;
    uint64_t tx_moved    = 0;
    uint64_t rx_physical = 0;
    uint64_t tx_physical = 0;
    uint32_t physical    = 0;
    uint32_t iface_count = 0;

    char line[512];
    /* Discard the 2 header lines. */
    if (fgets(line, sizeof(line), f) == NULL) { fclose(f); return -ENODATA; }
    if (fgets(line, sizeof(line), f) == NULL) { fclose(f); return -ENODATA; }

    while (fgets(line, sizeof(line), f) != NULL) {
        char* colon = strchr(line, ':');
        if (colon == NULL) continue;
        *colon = '\0';

        /* Trim leading whitespace from the interface name. */
        char* name = line;
        while (*name == ' ' || *name == '\t') ++name;
        if (*name == '\0')             continue;
        if (strcmp(name, "lo") == 0)   continue;

        unsigned long long rxb, rxp, rxe, rxd, rxf, rxfr, rxc, rxm;
        unsigned long long txb, txp, txe, txd, txfi, txco, txca, txcm;
        int parsed = sscanf(colon + 1,
                            " %llu %llu %llu %llu %llu %llu %llu %llu"
                            " %llu %llu %llu %llu %llu %llu %llu %llu",
                            &rxb, &rxp, &rxe, &rxd, &rxf, &rxfr, &rxc, &rxm,
                            &txb, &txp, &txe, &txd, &txfi, &txco, &txca, &txcm);
        if (parsed < 16) continue;

        uint64_t rx = 0, tx = 0;
        budyk_counted_add(ctx->dev, ctx->ndev, &counted_pos, counted, &ncounted, name, rxb, txb,
                          wrap, &rx, &tx);
        rx_moved += rx;
        tx_moved += tx;
        if (iface_physical(name)) {
            rx_physical += rx;
            tx_physical += tx;
            ++physical;
        }
        ++iface_count;

        if (d != NULL && d->nifaces < BUDYK_MAX_ENTITIES) {
            const uint64_t now[7] = { rxb, txb, rxp, txp, rxe, txe, rxd };
            const budyk_entity_prev_c* p = budyk_find_prev(d->iface_prev, d->niface_prev, name);
            budyk_iface_c* ifc = &d->ifaces[d->nifaces++];
            memset(ifc, 0, sizeof(*ifc));
            snprintf(ifc->name, sizeof(ifc->name), "%.31s", name);
            ifc->up = iface_up(name);
            if (p != NULL && ddns > 0) {
                ifc->rx_bytes_per_sec   = budyk_rate_u64_mod(now[0], &p->c[0], ddns, wrap);
                ifc->tx_bytes_per_sec   = budyk_rate_u64_mod(now[1], &p->c[1], ddns, wrap);
                ifc->rx_packets_per_sec = budyk_rate_mod(now[2], &p->c[2], ddns, wrap);
                ifc->tx_packets_per_sec = budyk_rate_mod(now[3], &p->c[3], ddns, wrap);
                ifc->rx_errors_per_sec  = budyk_rate_mod(now[4], &p->c[4], ddns, wrap);
                ifc->tx_errors_per_sec  = budyk_rate_mod(now[5], &p->c[5], ddns, wrap);
                ifc->rx_drops_per_sec   = budyk_rate_mod(now[6], &p->c[6], ddns, wrap);
            }
            budyk_entity_prev_c* n = &next[nnext++];
            memset(n, 0, sizeof(*n));
            snprintf(n->name, sizeof(n->name), "%.31s", name);
            memcpy(n->c, now, sizeof(now));
        }
    }
    fclose(f);

    s->net.interface_count = iface_count;
    /* The totals are the devices' traffic; with none (budyk in a
     * container, whose eth0 is a veth), every interface's. */
    if (physical > 0) {
        rx_moved = rx_physical;
        tx_moved = tx_physical;
    }

    if (!ctx->has_prev || s->timestamp_nanos <= ctx->prev_ns) {
        s->net.rx_bytes_per_sec = 0;
        s->net.tx_bytes_per_sec = 0;
    } else {
        const uint64_t dns  = s->timestamp_nanos - ctx->prev_ns;
        const uint64_t zero = 0;
        s->net.rx_bytes_per_sec = budyk_rate_u64(rx_moved, &zero, dns);
        s->net.tx_bytes_per_sec = budyk_rate_u64(tx_moved, &zero, dns);
    }

    if (d != NULL) {
        memcpy(d->iface_prev, next, sizeof(next[0]) * nnext);
        d->niface_prev   = nnext;
        d->iface_prev_ns = s->timestamp_nanos;
    }
    memcpy(ctx->dev, counted, sizeof(counted[0]) * ncounted);
    ctx->ndev          = ncounted;
    ctx->prev_ns       = s->timestamp_nanos;
    ctx->has_prev      = 1;
    return 0;
}
