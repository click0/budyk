/* SPDX-License-Identifier: BSD-3-Clause */
/* collector/freebsd/jail_net.c — the VNET jails' traffic. A jail with a
 * network stack of its own has its interfaces' counters there, and only
 * a process attached to the jail can read them; jail_attach(2) has no
 * way back, so a helper process forks a child for each jail at each
 * read (as ifconfig -j and netstat -j attach themselves).
 *
 * What runs in the jail, whose root is not to be trusted, is that child
 * alone, for the two or three sysctls it makes:
 *   - it cannot be debugged there, nor its memory or environment read:
 *     PROC_TRACE_CTL_DISABLE, which a jail's root has no privilege to
 *     pass (PRIV_DEBUG_DENIED). Without it, no attach;
 *   - it has no descriptor but /dev/null and its end of a pipe;
 *   - its memory is the helper's, forked before budyk read its config:
 *     no password hash, no token;
 *   - stopped by the jail's root, it is given up after CHILD_MS and
 *     killed.
 * The helper is behind a process descriptor (pdfork(2)): it ends with
 * budyk however budyk ends, and so do its children with it. Each is
 * reaped with waitpid(2) too: up to FreeBSD 15.1 closing the descriptor
 * did, from 15.2 on the zombie stays until its parent has asked. */

#include "core/sample_c.h"

#include <sys/param.h>
#include <sys/jail.h>
#include <sys/procctl.h>
#include <sys/procdesc.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* A child's time: attaching waits for the lock of the jail's root
 * directory, on whatever file system that is. */
#define CHILD_MS 1000
/* Children given up on that have not ended yet; as many, and no other
 * is made until one does. */
#define MAX_STUCK 16

typedef struct {
    uint32_t seq;
    uint32_t n;
    uint32_t jid[BUDYK_MAX_ENTITIES];
} request_c;

/* Followed by `n` budyk_jail_net_c, in the request's order. */
typedef struct {
    uint32_t seq;
    uint32_t n;
    uint32_t took_ms;   /* the reads of them all */
    uint32_t zero;
} reply_c;

#define REPLY_MAX (sizeof(reply_c) + BUDYK_MAX_ENTITIES * sizeof(budyk_jail_net_c))

typedef struct {
    uint32_t jid;
    int      pd;
    pid_t    pid;
} stuck_c;

static int64_t mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)ts.tv_nsec / 1000000;
}

static int no_trace(void) {
    int v = PROC_TRACE_CTL_DISABLE;
    return procctl(P_PID, (id_t)getpid(), PROC_TRACE_CTL, &v) == 0 ? 0 : -errno;
}

/* `len` bytes, whole: 0, or -errno (-EPIPE: the other end is closed). */
static int read_full(int fd, void* buf, size_t len) {
    char* p = (char*)buf;
    while (len > 0) {
        const ssize_t n = read(fd, p, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n == 0 ? -EPIPE : -errno;
        p   += n;
        len -= (size_t)n;
    }
    return 0;
}

static int write_full(int fd, const void* buf, size_t len) {
    const char* p = (const char*)buf;
    while (len > 0) {
        const ssize_t n = write(fd, p, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n == 0 ? -EPIPE : -errno;
        p   += n;
        len -= (size_t)n;
    }
    return 0;
}

/* The child `pid` behind `pd`, once it has ended, by `end` (mono_ms) at
 * the latest: reaped and `pd` closed (1), or neither (0). The descriptor
 * says so when only the zombie is left, so waitpid(2) does not wait. */
static int reap(pid_t pid, int pd, int64_t end) {
    for (;;) {
        struct pollfd p = { .fd = pd, .events = 0, .revents = 0 };
        const int64_t left = end - mono_ms();
        const int rc = poll(&p, 1, left > 0 ? (int)left : 0);
        if (rc > 0 && (p.revents & POLLHUP) != 0) break;
        if (rc >= 0 || errno != EINTR || left <= 0) return 0;
    }
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    close(pd);
    return 1;
}

/* In the child, single-threaded, its own copy of the helper's memory:
 * into the jail, and what its interfaces counted down the pipe. */
static _Noreturn void child(uint32_t jid, int out) {
    budyk_jail_net_c v;
    memset(&v, 0, sizeof(v));
    v.jid = jid;
    /* Nothing of the helper's goes along: its socket (3) is budyk's. */
    if (dup2(out, 3) < 0) _exit(1);
    closefrom(4);
    int rc = no_trace();
    if (rc == 0 && jail_attach((int)jid) != 0) rc = -errno;
    if (rc == 0) rc = budyk_freebsd_net_sum(&v);
    v.err = -rc;
    _exit(write_full(3, &v, sizeof(v)) == 0 ? 0 : 1);
}

/* Drops the children given up on that have ended; whether `jid` still
 * has one, or there is no room for another. */
static int is_stuck(stuck_c* stuck, uint32_t* nstuck, uint32_t jid) {
    int has = 0;
    for (uint32_t i = 0; i < *nstuck;) {
        if (reap(stuck[i].pid, stuck[i].pd, 0)) {
            stuck[i] = stuck[--*nstuck];
            continue;
        }
        if (stuck[i].jid == jid) has = 1;
        ++i;
    }
    return has || *nstuck >= MAX_STUCK;
}

static void read_jail(stuck_c* stuck, uint32_t* nstuck, uint32_t jid, budyk_jail_net_c* v) {
    memset(v, 0, sizeof(*v));
    v->jid = jid;
    v->err = ETIMEDOUT;
    if (is_stuck(stuck, nstuck, jid)) return;
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) {
        v->err = errno;
        return;
    }
    int pd = -1;
    const pid_t pid = pdfork(&pd, PD_CLOEXEC);
    if (pid < 0) {
        v->err = errno;
        close(p[0]);
        close(p[1]);
        return;
    }
    if (pid == 0) child(jid, p[1]);
    close(p[1]);
    /* One write of less than PIPE_BUF: whole, or nothing (killed with
     * its jail). */
    const int64_t end = mono_ms() + CHILD_MS;
    struct pollfd pf = { .fd = p[0], .events = POLLIN, .revents = 0 };
    int ready = 0;
    for (;;) {
        const int64_t left = end - mono_ms();
        ready = poll(&pf, 1, left > 0 ? (int)left : 0);
        if (ready >= 0 || errno != EINTR) break;
    }
    if (ready > 0) {
        budyk_jail_net_c got;
        const int rc = read_full(p[0], &got, sizeof(got));
        if (rc != 0) v->err = -rc;
        else if (got.jid != jid) v->err = EPROTO;
        else *v = got;
    }
    close(p[0]);
    /* Its answer given, it has ended or is about to: killed if not (the
     * jail's root may have stopped it), and gone before the reply is. */
    (void)pdkill(pd, SIGKILL);
    if (reap(pid, pd, end)) return;
    stuck[*nstuck].jid = jid;
    stuck[*nstuck].pd  = pd;
    stuck[*nstuck].pid = pid;
    ++*nstuck;
}

/* The helper: a reply to each request, until budyk's end of the socket
 * closes. The signals of budyk's process group (Ctrl-C, a service
 * stopped) are budyk's to act on. */
static _Noreturn void helper(int sock) {
    signal(SIGINT,  SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    signal(SIGHUP,  SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    setproctitle("jail traffic");
    /* budyk's log is not held open, nor its directory; the socket is
     * moved off 0-2 first, where a budyk started without them has it. */
    int32_t err = 0;
    sock = fcntl(sock, F_DUPFD_CLOEXEC, 4);
    if (sock < 0) _exit(1);
    const int null = open("/dev/null", O_RDWR);
    if (null < 0 || dup2(null, 0) < 0 || dup2(null, 1) < 0 || dup2(null, 2) < 0 ||
        chdir("/") != 0) {
        err = errno;
    }
    if (dup2(sock, 3) < 0) _exit(1);
    sock = 3;
    closefrom(4);
    if (err == 0) err = -no_trace();
    if (write_full(sock, &err, sizeof(err)) != 0 || err != 0) _exit(1);

    static request_c req;
    static union { reply_c head; char bytes[REPLY_MAX]; } out;
    stuck_c  stuck[MAX_STUCK];
    uint32_t nstuck = 0;
    for (;;) {
        if (read_full(sock, &req, sizeof(req)) != 0) _exit(0);
        if (req.n > BUDYK_MAX_ENTITIES) _exit(1);
        const int64_t start = mono_ms();
        for (uint32_t i = 0; i < req.n; ++i) {
            budyk_jail_net_c v;
            read_jail(stuck, &nstuck, req.jid[i], &v);
            memcpy(out.bytes + sizeof(reply_c) + i * sizeof(v), &v, sizeof(v));
        }
        out.head.seq     = req.seq;
        out.head.n       = req.n;
        out.head.took_ms = (uint32_t)(mono_ms() - start);
        out.head.zero    = 0;
        if (write_full(sock, out.bytes, sizeof(reply_c) + req.n * sizeof(budyk_jail_net_c)) != 0) {
            _exit(0);
        }
    }
}

/* Whether `fd` has something to read, or its end, before `end` (mono_ms). */
static int wait_readable(int fd, int64_t end) {
    for (;;) {
        struct pollfd p = { .fd = fd, .events = POLLIN, .revents = 0 };
        const int64_t left = end - mono_ms();
        const int rc = poll(&p, 1, left > 0 ? (int)left : 0);
        if (rc >= 0 || errno != EINTR) return rc > 0;
        if (left <= 0) return 0;
    }
}

int budyk_jail_net_start(budyk_jails_ctx_c* ctx) {
    if (ctx == NULL) return -EINVAL;
    if (ctx->net_on) return -EBUSY;
    if (geteuid() != 0) return -EPERM;
    int vimage = 0;
    size_t len = sizeof(vimage);
    if (sysctlbyname("kern.features.vimage", &vimage, &len, NULL, 0) != 0 || vimage == 0) {
        return -ENOTSUP;
    }
    if (ctx->net_buf == NULL) ctx->net_buf = (char*)malloc(REPLY_MAX);
    if (ctx->net_buf == NULL) return -ENOMEM;
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) return -errno;
    int pd = -1;
    const pid_t pid = pdfork(&pd, PD_CLOEXEC);
    if (pid < 0) {
        const int e = errno;
        close(sv[0]);
        close(sv[1]);
        return -e;
    }
    if (pid == 0) helper(sv[1]);
    close(sv[1]);
    ctx->net_on   = 1;
    ctx->net_pd   = pd;
    ctx->net_pid  = (int)pid;
    ctx->net_sock = sv[0];
    ctx->net_owed = 0;
    ctx->net_seq  = 0;
    /* It says it is ready, or why not. */
    int32_t err = ETIMEDOUT;
    if (wait_readable(sv[0], mono_ms() + 5000)) {
        const int rc = read_full(sv[0], &err, sizeof(err));
        if (rc != 0) err = -rc;
    }
    if (err != 0) budyk_jail_net_stop(ctx);
    return -err;
}

void budyk_jail_net_stop(budyk_jails_ctx_c* ctx) {
    if (ctx == NULL) return;
    if (ctx->net_on) {
        close(ctx->net_sock);
        (void)pdkill(ctx->net_pd, SIGKILL);   /* should it still run */
        if (!reap((pid_t)ctx->net_pid, ctx->net_pd, mono_ms() + 100)) close(ctx->net_pd);
    }
    free(ctx->net_buf);
    ctx->net_buf  = NULL;
    ctx->net_on   = 0;
    ctx->net_owed = 0;
}

/* A request for the jails of `req`: 0, or -errno (the helper is gone).
 * The helper waits for it, so the socket is empty and takes it whole. */
static int ask(budyk_jails_ctx_c* ctx, request_c* req) {
    req->seq = ++ctx->net_seq;
    ctx->net_got  = 0;
    ctx->net_owed = 1;
    ctx->net_drop = 0;
    const ssize_t n = send(ctx->net_sock, req, sizeof(*req), MSG_NOSIGNAL | MSG_DONTWAIT);
    return n == (ssize_t)sizeof(*req) ? 0 : n < 0 ? -errno : -EPROTO;
}

/* The reply owed, whole into ctx->net_buf before `end`: 0, -ETIMEDOUT
 * (what came is kept for the next call), or another -errno: no helper
 * to go on with. */
static int take_reply(budyk_jails_ctx_c* ctx, int64_t end) {
    size_t want = sizeof(reply_c);
    for (;;) {
        reply_c head;
        if (ctx->net_got >= sizeof(head)) {
            memcpy(&head, ctx->net_buf, sizeof(head));
            if (head.seq != ctx->net_seq || head.n > BUDYK_MAX_ENTITIES) return -EPROTO;
            want = sizeof(head) + head.n * sizeof(budyk_jail_net_c);
            if (ctx->net_got == want) {
                ctx->net_owed = 0;
                return 0;
            }
        }
        if (!wait_readable(ctx->net_sock, end)) return -ETIMEDOUT;
        const ssize_t n = recv(ctx->net_sock, ctx->net_buf + ctx->net_got, want - ctx->net_got,
                               MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) return n == 0 ? -EPIPE : -errno;
        ctx->net_got += (uint32_t)n;
    }
}

int budyk_jail_net_read(budyk_jails_ctx_c* ctx, budyk_detail_c* d, int timeout_ms) {
    if (ctx == NULL) return -EINVAL;
    request_c req;
    memset(&req, 0, sizeof(req));
    for (uint32_t i = 0; d != NULL && i < d->njails; ++i) {
        if (d->jails[i].vnet != 0) req.jid[req.n++] = d->jails[i].jid;
    }
    if (req.n == 0) return 0;
    if (!ctx->net_on) return geteuid() != 0 ? -EPERM : -ESRCH;

    const int64_t end = mono_ms() + timeout_ms;
    int rc = 0;
    /* One of before a gap in the reads is taken off the socket only. */
    if (ctx->net_owed && ctx->net_drop) rc = take_reply(ctx, end);
    const int late = ctx->net_owed;
    if (rc == 0 && !late) rc = ask(ctx, &req);
    if (rc == 0) rc = take_reply(ctx, end);
    if (rc == -ETIMEDOUT) return rc;
    if (rc != 0) {
        budyk_jail_net_stop(ctx);
        return rc;
    }
    reply_c head;
    memcpy(&head, ctx->net_buf, sizeof(head));
    budyk_jail_net_c* v = (budyk_jail_net_c*)malloc(BUDYK_MAX_ENTITIES * sizeof(*v));
    if (v == NULL) return -ENOMEM;
    memcpy(v, ctx->net_buf + sizeof(head), head.n * sizeof(*v));
    budyk_jails_net_apply(ctx, d, v, head.n);
    /* The first jail that did not read, for the log: not one gone since
     * the list was read (EINVAL), nor one ended meanwhile (EPIPE). */
    ctx->net_jail_errno = 0;
    for (uint32_t i = 0; i < head.n && ctx->net_jail_errno == 0; ++i) {
        if (v[i].err == 0 || v[i].err == EINVAL || v[i].err == EPIPE) continue;
        ctx->net_jail       = v[i].jid;
        ctx->net_jail_errno = v[i].err;
    }
    free(v);
    if (late && timeout_ms >= 0 && head.took_ms >= (uint32_t)timeout_ms) {
        /* So many jails that a read takes longer than a tick may wait:
         * the next one starts now, for the next tick to take. */
        rc = ask(ctx, &req);
        if (rc != 0) budyk_jail_net_stop(ctx);
    }
    return rc;
}
