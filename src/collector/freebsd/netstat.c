/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/freebsd/netstat.c — TCP / UDP / ICMP counters from
 * net.inet.tcp.stats (struct tcpstat), net.inet.tcp.states (sockets per
 * TCP state), net.inet.udp.stats (struct udpstat) and net.inet.icmp.stats
 * (struct icmpstat), as netstat -s reads them. TCP and UDP cover IPv4 and
 * IPv6 (the stacks share these counters); ICMP is IPv4's. */

#include "core/sample_c.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <netinet/tcp_fsm.h>
#include <netinet/tcp_var.h>
#include <netinet/udp.h>
#include <netinet/udp_var.h>
#include <netinet/in_systm.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>
#include <netinet/icmp_var.h>

#include <errno.h>
#include <stddef.h>
#include <string.h>

/* Per-second rate of a cumulative counter; 0 when it went backwards. */
static double rate(uint64_t now, uint64_t prev, uint64_t dns) {
    if (now < prev || dns == 0) return 0.0;
    return (double)(now - prev) * 1.0e9 / (double)dns;
}

/* Where field `f` of `type` ends. */
#define FIELD_END(type, f) (offsetof(type, f) + sizeof(((type*)0)->f))

int budyk_freebsd_read_stats(const char* name, void* out, size_t size, size_t need) {
    if (name == NULL || out == NULL) return -EINVAL;
    memset(out, 0, size);
    uint64_t raw[512];   /* struct tcpstat has 123 to 125 */
    size_t   len = sizeof(raw);
    if (sysctlbyname(name, raw, &len, NULL, 0) != 0) return -errno;
    if (len < need) return -EPROTO;
    memcpy(out, raw, len < size ? len : size);
    return 0;
}

/* struct icmpstat's fields by their place among its u_longs. */
#define ICMP_FIELD(f) (offsetof(struct icmpstat, f) / sizeof(u_long))
#define ICMP_FIELDS   (sizeof(struct icmpstat) / sizeof(u_long))

/* Whether a 32-bit kernel's pairs of fields are the ones
 * budyk_freebsd_icmp_totals() reads: each run of fields it sums starts
 * a pair and ends one, and the three that do not (the suppressed errors
 * beside the echo replies sent, the replies sent beside the echo replies
 * received) are where it takes them. A struct icmpstat of another
 * layout leaves the group out on such a kernel, as before. */
static int icmp_pairs_known(void) {
    const size_t out0 = ICMP_FIELD(icps_outhist), in0 = ICMP_FIELD(icps_inhist);
    return ICMP_FIELDS % 2 == 0 && out0 % 2 == 1 && in0 % 2 == 1 &&
           (out0 + ICMP_MAXTYPE) % 2 == 1 && (in0 + ICMP_MAXTYPE) % 2 == 1 &&
           ICMP_FIELD(icps_oldicmp) + 1 == out0 && ICMP_FIELD(icps_reflect) + 1 == in0 &&
           ICMP_FIELD(icps_badcode) % 2 == 0 &&
           ICMP_FIELD(icps_tooshort) == ICMP_FIELD(icps_badcode) + 1 &&
           ICMP_FIELD(icps_checksum) == ICMP_FIELD(icps_badcode) + 2 &&
           ICMP_FIELD(icps_badlen) == ICMP_FIELD(icps_badcode) + 3 &&
           (in0 + ICMP_UNREACH) % 2 == 0 && ICMP_ECHOREPLY == 0 &&
           (out0 + ICMP_TSTAMPREPLY) % 2 == 1 && (out0 + ICMP_MASKREPLY) % 2 == 1;
}

int budyk_freebsd_icmp_totals(const uint64_t* c, size_t n, budyk_icmp_totals_c* t) {
    if (c == NULL || t == NULL) return -EINVAL;
    memset(t, 0, sizeof(*t));
    const size_t out0 = ICMP_FIELD(icps_outhist), in0 = ICMP_FIELD(icps_inhist);
    if (n >= ICMP_FIELDS) {
        /* A 64-bit kernel's: a counter a field. Errors in: what
         * icmp_input() dropped as malformed; messages in: those it took,
         * by type, and the errors, as Linux counts InMsgs. */
        t->in_errors = c[ICMP_FIELD(icps_badcode)] + c[ICMP_FIELD(icps_tooshort)] +
                       c[ICMP_FIELD(icps_checksum)] + c[ICMP_FIELD(icps_badlen)];
        t->in = t->in_errors;
        for (size_t i = 0; i <= ICMP_MAXTYPE; ++i) {
            t->in  += c[in0 + i];
            t->out += c[out0 + i];
        }
        t->in_unreach = c[in0 + ICMP_UNREACH];
        return 0;
    }
    if (n != (ICMP_FIELDS + 1) / 2 || !icmp_pairs_known()) return -EPROTO;
    /* A 32-bit kernel's: it keeps a uint64_t counter for each 8 bytes of
     * struct icmpstat (VNET_PCPUSTAT_ADD: offsetof / 8), where a u_long
     * is 4, so each counter is two neighbouring fields. The errors in
     * are two pairs of their own, and destination unreachable is paired
     * with source quench, which no one sends (RFC 6633). The messages
     * sent are the pairs of outhist, the first of them with icps_oldicmp
     * (an error not sent, about an ICMP error: rare). The messages taken
     * are the pairs of inhist less icps_reflect, the first of them: the
     * echo, timestamp and mask replies the kernel sent, counted in
     * outhist with them (icmp_input()), in pairs with the suppressed
     * errors and the timestamp and mask requests, which it never sends.
     * Both are off by icps_oldicmp. */
    t->in_errors  = c[ICMP_FIELD(icps_badcode) / 2] + c[ICMP_FIELD(icps_checksum) / 2];
    t->in_unreach = c[(in0 + ICMP_UNREACH) / 2];
    uint64_t in = 0;
    for (size_t k = out0 / 2; k <= (out0 + ICMP_MAXTYPE) / 2; ++k) t->out += c[k];
    for (size_t k = in0 / 2; k <= (in0 + ICMP_MAXTYPE) / 2; ++k) in += c[k];
    const uint64_t replies = c[(out0 + ICMP_ECHOREPLY) / 2] + c[(out0 + ICMP_TSTAMPREPLY) / 2] +
                             c[(out0 + ICMP_MASKREPLY) / 2];
    t->in = t->in_errors + (in > replies ? in - replies : 0);
    return 0;
}

int budyk_collect_netstat_freebsd(budyk_netstat_ctx_c* ctx, budyk_sample_c* s) {
    if (ctx == NULL || s == NULL) return -EINVAL;
    memset(&s->tcp, 0, sizeof(s->tcp));
    memset(&s->udp, 0, sizeof(s->udp));
    memset(&s->icmp, 0, sizeof(s->icmp));

    /* tcps_rcvshort and udps_opackets: the last of the fields read. */
    struct tcpstat tcps;
    const int tcp_rc = budyk_freebsd_read_stats("net.inet.tcp.stats", &tcps, sizeof(tcps),
                                                FIELD_END(struct tcpstat, tcps_rcvshort));
    const int tcp_ok = tcp_rc == 0;

    uint64_t states[TCP_NSTATES];
    size_t   slen = sizeof(states);
    memset(states, 0, sizeof(states));
    const int states_ok = sysctlbyname("net.inet.tcp.states", states, &slen, NULL, 0) == 0;

    struct udpstat udps;
    const int udp_ok = budyk_freebsd_read_stats("net.inet.udp.stats", &udps, sizeof(udps),
                                                FIELD_END(struct udpstat, udps_opackets)) == 0;

    /* The kernel copies out a uint64_t counter for each u_long of a
     * 64-bit kernel's struct icmpstat, which is room for all of them:
     * where u_long is 4 bytes (i386, armv7), struct icmpstat itself is
     * half that, and the sysctl failed on a 64-bit kernel (ENOMEM) and
     * gave a 32-bit one's pairs of fields as single fields.
     * budyk_freebsd_icmp_totals() reads either. */
    uint64_t icmpc[ICMP_FIELDS];
    size_t   len = sizeof(icmpc);
    memset(icmpc, 0, sizeof(icmpc));
    budyk_icmp_totals_c icmpt;
    memset(&icmpt, 0, sizeof(icmpt));
    const int icmp_ok = sysctlbyname("net.inet.icmp.stats", icmpc, &len, NULL, 0) == 0 &&
                        budyk_freebsd_icmp_totals(icmpc, len / sizeof(uint64_t), &icmpt) == 0;
    const uint64_t ierr = icmpt.in_errors;
    const uint64_t iin  = icmpt.in;
    const uint64_t iout = icmpt.out;
    const uint64_t iunr = icmpt.in_unreach;

    const uint64_t act   = (uint64_t)tcps.tcps_connattempt;
    const uint64_t pas   = (uint64_t)tcps.tcps_accepts;
    const uint64_t retr  = (uint64_t)tcps.tcps_sndrexmitpack;
    const uint64_t in    = (uint64_t)tcps.tcps_rcvtotal;
    const uint64_t out   = (uint64_t)tcps.tcps_sndtotal;
    const uint64_t inerr = (uint64_t)tcps.tcps_rcvbadsum + (uint64_t)tcps.tcps_rcvbadoff +
                           (uint64_t)tcps.tcps_rcvshort;
    const uint64_t uin   = (uint64_t)udps.udps_ipackets;
    const uint64_t uout  = (uint64_t)udps.udps_opackets;
    const uint64_t unop  = (uint64_t)udps.udps_noport;
    const uint64_t uerr  = (uint64_t)udps.udps_hdrops + (uint64_t)udps.udps_badsum +
                           (uint64_t)udps.udps_badlen + (uint64_t)udps.udps_fullsock;

    const int      have_prev = ctx->has_prev && s->timestamp_nanos > ctx->prev_ns;
    const uint64_t dns       = have_prev ? s->timestamp_nanos - ctx->prev_ns : 0;
    if (tcp_ok) {
        s->tcp.present = 1;
        if (states_ok) {
            s->tcp.established = (uint32_t)states[TCPS_ESTABLISHED];
            s->tcp.time_wait   = (uint32_t)states[TCPS_TIME_WAIT];
        }
        if (have_prev) {
            s->tcp.active_opens_per_sec  = rate(act,   ctx->tcp_active_opens,  dns);
            s->tcp.passive_opens_per_sec = rate(pas,   ctx->tcp_passive_opens, dns);
            s->tcp.retransmits_per_sec   = rate(retr,  ctx->tcp_retransmits,   dns);
            s->tcp.in_segments_per_sec   = rate(in,    ctx->tcp_in_segments,   dns);
            s->tcp.out_segments_per_sec  = rate(out,   ctx->tcp_out_segments,  dns);
            s->tcp.in_errors_per_sec     = rate(inerr, ctx->tcp_in_errors,     dns);
        }
    }
    if (udp_ok) {
        s->udp.present = 1;
        if (have_prev) {
            s->udp.in_datagrams_per_sec  = rate(uin,  ctx->udp_in,        dns);
            s->udp.out_datagrams_per_sec = rate(uout, ctx->udp_out,       dns);
            s->udp.no_port_per_sec       = rate(unop, ctx->udp_no_port,   dns);
            s->udp.in_errors_per_sec     = rate(uerr, ctx->udp_in_errors, dns);
        }
    }

    if (icmp_ok) {
        s->icmp.present = 1;
        if (have_prev) {
            s->icmp.in_msgs_per_sec          = rate(iin,  ctx->icmp_in,         dns);
            s->icmp.out_msgs_per_sec         = rate(iout, ctx->icmp_out,        dns);
            s->icmp.in_errors_per_sec        = rate(ierr, ctx->icmp_in_errors,  dns);
            s->icmp.in_dest_unreachs_per_sec = rate(iunr, ctx->icmp_in_unreach, dns);
        }
    }

    ctx->tcp_active_opens  = act;
    ctx->tcp_passive_opens = pas;
    ctx->tcp_retransmits   = retr;
    ctx->tcp_in_segments   = in;
    ctx->tcp_out_segments  = out;
    ctx->tcp_in_errors     = inerr;
    ctx->udp_in            = uin;
    ctx->udp_out           = uout;
    ctx->udp_no_port       = unop;
    ctx->udp_in_errors     = uerr;
    ctx->icmp_in           = iin;
    ctx->icmp_out          = iout;
    ctx->icmp_in_errors    = ierr;
    ctx->icmp_in_unreach   = iunr;
    ctx->prev_ns           = s->timestamp_nanos;
    ctx->has_prev          = 1;
    return tcp_ok || udp_ok || icmp_ok ? 0 : tcp_rc;
}
