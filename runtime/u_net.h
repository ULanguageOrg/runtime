/* u_net.h — TCP/UDP sockets for U, integrated with the +A fiber scheduler.
 *
 * THE CORE PROBLEM this solves: U's scheduler is a ready QUEUE — it pops a
 * frame, steps it, re-queues if suspended. That works when "suspended" means
 * "more CPU work later" (GPU polling, generators). It does NOT work for a
 * socket read: the frame would spin, burning the core, because nothing tells
 * the scheduler WHEN the fd becomes readable. So sockets require a REACTOR —
 * an epoll set the scheduler blocks on when every fiber is I/O-blocked. That is
 * the new machinery here: readiness drives wakeups instead of busy-polling.
 *
 * All socket ops are non-blocking + return a PENDING FRAME (a T +A value),
 * matching the GPU dispatch shape: frame prefix = UGenericFrame
 * (header/parent/resume_point/status), step fn = UFiberRunFn.
 *
 * TARGET SCOPE (honest): this is the NATIVE backend (POSIX/Linux epoll). The
 * WASM target cannot open raw TCP — browsers forbid it — so the WASM backend
 * for these interfaces is WebSockets/fetch, and a program using raw sockets is
 * a native program. Same pattern as GPU: one interface, target-specific
 * backends, differences explicit rather than silently broken.
 */
#ifndef U_NET_H
#define U_NET_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <sys/un.h>
#include <sys/epoll.h>

/* mirrors UGenericFrame's prefix (see u_runtime.h) */
typedef struct { int32_t rc; int32_t type_id; } UNetRcHeader;

#define U_NET_SUSPENDED 0
#define U_NET_DONE      1

/* ── Errors: network ops fail constantly, so every op carries a status.
   Maps onto U's `f -> T ! NetError` catchable error returns. ── */
typedef enum {
    U_NET_OK = 0, U_NET_EAGAIN, U_NET_ECONN, U_NET_ECLOSED,
    U_NET_EADDR, U_NET_ETIMEDOUT, U_NET_EOTHER
} UNetStatus;

static inline UNetStatus u_net_errno_map(int e) {
    switch (e) {
        case 0: return U_NET_OK;
        case EAGAIN: return U_NET_EAGAIN;
        case ECONNREFUSED: case ECONNRESET: case EPIPE: return U_NET_ECONN;
        case EADDRINUSE: case EADDRNOTAVAIL: return U_NET_EADDR;
        case ETIMEDOUT: return U_NET_ETIMEDOUT;
        default: return U_NET_EOTHER;
    }
}

/* ── The reactor ────────────────────────────────────────────────────
   One epoll set per process. Fibers blocked on I/O register their fd +
   frame here; u_net_reactor_wait() blocks until something is ready and
   marks those frames runnable. The scheduler calls it when the ready
   queue is empty but I/O is outstanding — that is the whole point: the
   process SLEEPS instead of spinning. */
#define U_NET_MAX_WATCH 1024
typedef struct {
    int      fd;
    void*    frame;
    int      ready;     /* set by the reactor when the fd is ready */
    int      in_use;
} UNetWatch;

typedef struct {
    int       epfd;
    UNetWatch watch[U_NET_MAX_WATCH];
    int       n_watched;
} UNetReactor;

static UNetReactor u_net_reactor = { -1, {{0}}, 0 };

static inline void u_net_reactor_init(void) {
    if (u_net_reactor.epfd < 0) {
        u_net_reactor.epfd = epoll_create1(0);
        memset(u_net_reactor.watch, 0, sizeof(u_net_reactor.watch));
        u_net_reactor.n_watched = 0;
    }
}

/* Register interest: wake `frame` when `fd` is readable (or writable). */
static inline int u_net_watch(int fd, void* frame, int for_write) {
    u_net_reactor_init();
    int slot = -1;
    for (int i = 0; i < U_NET_MAX_WATCH; i++)
        if (!u_net_reactor.watch[i].in_use) { slot = i; break; }
    if (slot < 0) return -1;
    u_net_reactor.watch[slot].fd = fd;
    u_net_reactor.watch[slot].frame = frame;
    u_net_reactor.watch[slot].ready = 0;
    u_net_reactor.watch[slot].in_use = 1;
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = for_write ? EPOLLOUT : EPOLLIN;
    ev.data.u32 = (uint32_t)slot;
    if (epoll_ctl(u_net_reactor.epfd, EPOLL_CTL_ADD, fd, &ev) < 0) {
        /* already registered: modify instead */
        epoll_ctl(u_net_reactor.epfd, EPOLL_CTL_MOD, fd, &ev);
    }
    u_net_reactor.n_watched++;
    return slot;
}

static inline void u_net_unwatch(int slot) {
    if (slot < 0 || slot >= U_NET_MAX_WATCH) return;
    if (!u_net_reactor.watch[slot].in_use) return;
    epoll_ctl(u_net_reactor.epfd, EPOLL_CTL_DEL,
              u_net_reactor.watch[slot].fd, NULL);
    u_net_reactor.watch[slot].in_use = 0;
    u_net_reactor.n_watched--;
}

/* Block until at least one watched fd is ready (or timeout_ms elapses).
   Returns the number of fds that became ready. This is what lets a U program
   with only I/O-blocked fibers SLEEP rather than spin. */
static inline int u_net_reactor_wait(int timeout_ms) {
    u_net_reactor_init();
    if (u_net_reactor.n_watched == 0) return 0;
    struct epoll_event evs[64];
    int n = epoll_wait(u_net_reactor.epfd, evs, 64, timeout_ms);
    for (int i = 0; i < n; i++) {
        uint32_t slot = evs[i].data.u32;
        if (slot < U_NET_MAX_WATCH && u_net_reactor.watch[slot].in_use)
            u_net_reactor.watch[slot].ready = 1;
    }
    return n < 0 ? 0 : n;
}

static inline int u_net_slot_ready(int slot) {
    return (slot >= 0 && slot < U_NET_MAX_WATCH
            && u_net_reactor.watch[slot].in_use
            && u_net_reactor.watch[slot].ready);
}

/* ── Socket helpers ─────────────────────────────────────────────── */
static inline int u_net_set_nonblocking(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0) return -1;
    return fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

/* TCP listener bound to port; returns fd or -1. */
static inline int u_tcp_listen(uint16_t port, int backlog) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    if (bind(fd, (struct sockaddr*)&a, sizeof(a)) < 0) { close(fd); return -1; }
    if (listen(fd, backlog) < 0) { close(fd); return -1; }
    u_net_set_nonblocking(fd);
    return fd;
}

/* TCP connect (non-blocking); returns fd with connection in progress. */
static inline int u_tcp_connect(const char* host, uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    u_net_set_nonblocking(fd);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET; a.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1) { close(fd); return -1; }
    int r = connect(fd, (struct sockaddr*)&a, sizeof(a));
    if (r < 0 && errno != EINPROGRESS) { close(fd); return -1; }
    return fd;
}

static inline void u_tcp_close(int fd) { if (fd >= 0) close(fd); }

/* ── Unix domain sockets ─────────────────────────────────────────
 * Same API shape as TCP, different address family. Worth having for real
 * reasons, not completeness: local database connections go over a unix socket
 * by default (both Postgres and MySQL), it skips the whole TCP stack, and the
 * filesystem permissions on the socket path ARE the access control — no port
 * exposed to the network at all. */
static inline int u_unix_connect(const char* path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(a.sun_path)) { close(fd); return -1; }
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr*)&a, sizeof(a)) < 0) { close(fd); return -1; }
    u_net_set_nonblocking(fd);
    return fd;
}
static inline int u_unix_listen(const char* path, int backlog) {
    unlink(path);                         /* a stale socket file blocks bind */
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(a.sun_path)) { close(fd); return -1; }
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
    if (bind(fd, (struct sockaddr*)&a, sizeof(a)) < 0) { close(fd); return -1; }
    if (listen(fd, backlog) < 0) { close(fd); return -1; }
    u_net_set_nonblocking(fd);
    return fd;
}

/* ── Pending frames (T +A) ──────────────────────────────────────── */
/* A read that suspends until the socket is readable, then fills buf. */
typedef struct {
    UNetRcHeader header;
    void*   parent;
    int32_t resume_point;
    int32_t status;        /* U_NET_SUSPENDED / U_NET_DONE */
    int     fd;
    int     slot;          /* reactor registration */
    char*   buf;
    size_t  cap;
    ssize_t n;             /* bytes read (result) */
    UNetStatus err;
} UNetReadFrame;

static inline int32_t u_net_read_step(void* raw) {
    UNetReadFrame* f = (UNetReadFrame*)raw;
    if (f->status == U_NET_DONE) return U_NET_DONE;
    ssize_t n = recv(f->fd, f->buf, f->cap, 0);
    if (n >= 0) {
        f->n = n; f->err = U_NET_OK;
        if (f->slot >= 0) { u_net_unwatch(f->slot); f->slot = -1; }
        f->status = U_NET_DONE;
        return U_NET_DONE;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
        if (f->slot < 0) f->slot = u_net_watch(f->fd, f, 0);
        return U_NET_SUSPENDED;          /* reactor will wake us */
    }
    f->n = -1; f->err = u_net_errno_map(errno);
    if (f->slot >= 0) { u_net_unwatch(f->slot); f->slot = -1; }
    f->status = U_NET_DONE;
    return U_NET_DONE;
}

static inline UNetReadFrame* u_net_read_async(int fd, char* buf, size_t cap) {
    UNetReadFrame* f = (UNetReadFrame*)calloc(1, sizeof(UNetReadFrame));
    f->header.rc = 1; f->fd = fd; f->buf = buf; f->cap = cap;
    f->slot = -1; f->status = U_NET_SUSPENDED; f->n = -1;
    return f;
}

/* An accept that suspends until a client arrives. */
typedef struct {
    UNetRcHeader header;
    void*   parent;
    int32_t resume_point;
    int32_t status;
    int     listen_fd;
    int     slot;
    int     client_fd;     /* result */
    UNetStatus err;
} UNetAcceptFrame;

static inline int32_t u_net_accept_step(void* raw) {
    UNetAcceptFrame* f = (UNetAcceptFrame*)raw;
    if (f->status == U_NET_DONE) return U_NET_DONE;
    int c = accept(f->listen_fd, NULL, NULL);
    if (c >= 0) {
        u_net_set_nonblocking(c);
        f->client_fd = c; f->err = U_NET_OK;
        if (f->slot >= 0) { u_net_unwatch(f->slot); f->slot = -1; }
        f->status = U_NET_DONE;
        return U_NET_DONE;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
        if (f->slot < 0) f->slot = u_net_watch(f->listen_fd, f, 0);
        return U_NET_SUSPENDED;
    }
    f->client_fd = -1; f->err = u_net_errno_map(errno);
    if (f->slot >= 0) { u_net_unwatch(f->slot); f->slot = -1; }
    f->status = U_NET_DONE;
    return U_NET_DONE;
}

static inline UNetAcceptFrame* u_net_accept_async(int listen_fd) {
    UNetAcceptFrame* f = (UNetAcceptFrame*)calloc(1, sizeof(UNetAcceptFrame));
    f->header.rc = 1; f->listen_fd = listen_fd; f->slot = -1;
    f->status = U_NET_SUSPENDED; f->client_fd = -1;
    return f;
}

/* Writes are usually immediately acceptable into the socket buffer; a partial
   write loops. Kept synchronous-with-retry for simplicity; a full async write
   frame follows the same shape as read. */
static inline ssize_t u_net_write_all(int fd, const char* buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
        if (n > 0) { off += (size_t)n; continue; }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            u_net_reactor_wait(50);   /* brief wait for writability */
            continue;
        }
        return -1;
    }
    return (ssize_t)off;
}

/* ── UDP datagrams ──────────────────────────────────────────────── */
static inline int u_udp_bind(uint16_t port) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    if (bind(fd, (struct sockaddr*)&a, sizeof(a)) < 0) { close(fd); return -1; }
    u_net_set_nonblocking(fd);
    return fd;
}

static inline int u_udp_socket(void) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd >= 0) u_net_set_nonblocking(fd);
    return fd;
}

static inline ssize_t u_udp_sendto(int fd, const char* host, uint16_t port,
                                   const char* buf, size_t len) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET; a.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1) return -1;
    return sendto(fd, buf, len, 0, (struct sockaddr*)&a, sizeof(a));
}

/* UDP receive as a pending frame — same +A shape. */
typedef struct {
    UNetRcHeader header;
    void*   parent;
    int32_t resume_point;
    int32_t status;
    int     fd;
    int     slot;
    char*   buf;
    size_t  cap;
    ssize_t n;
    UNetStatus err;
} UNetRecvFrame;

static inline int32_t u_udp_recv_step(void* raw) {
    UNetRecvFrame* f = (UNetRecvFrame*)raw;
    if (f->status == U_NET_DONE) return U_NET_DONE;
    ssize_t n = recvfrom(f->fd, f->buf, f->cap, 0, NULL, NULL);
    if (n >= 0) {
        f->n = n; f->err = U_NET_OK;
        if (f->slot >= 0) { u_net_unwatch(f->slot); f->slot = -1; }
        f->status = U_NET_DONE;
        return U_NET_DONE;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
        if (f->slot < 0) f->slot = u_net_watch(f->fd, f, 0);
        return U_NET_SUSPENDED;
    }
    f->n = -1; f->err = u_net_errno_map(errno);
    if (f->slot >= 0) { u_net_unwatch(f->slot); f->slot = -1; }
    f->status = U_NET_DONE;
    return U_NET_DONE;
}

static inline UNetRecvFrame* u_udp_recv_async(int fd, char* buf, size_t cap) {
    UNetRecvFrame* f = (UNetRecvFrame*)calloc(1, sizeof(UNetRecvFrame));
    f->header.rc = 1; f->fd = fd; f->buf = buf; f->cap = cap;
    f->slot = -1; f->status = U_NET_SUSPENDED; f->n = -1;
    return f;
}


/* ── Multiplexing: the stream_select() equivalent ───────────────────
 * PHP's stream_select / select(2) reports which of N streams are ready.
 * U's version is deliberately NOT select(2)-shaped, for a portability reason
 * that bit the PHP-on-WASM port hard: select() uses fd_set BITSETS indexed by
 * fd value and cannot see any fd >= FD_SETSIZE (1024). WASI randomizes fds
 * across [3, 2^31), so a bitset-based select silently DROPS most sockets, and
 * loops of `for (fd = 0; fd <= max_fd; fd++)` become billions of iterations.
 * So this API is fd-VALUE-AGNOSTIC: callers pass an explicit array of fds and
 * get back an explicit array of ready flags. No bitsets, no 0..max_fd loops —
 * it works unchanged whether fds are 3,4,5 (POSIX) or 918273645 (WASI).
 * Backend here is epoll; a WASI build maps the same surface onto poll()/
 * wasi:io/poll. */

#define U_SEL_READ  0x1
#define U_SEL_WRITE 0x2

/* Wait until at least one of `fds[0..n)` is ready (or timeout_ms elapses).
   `events[i]` is the U_SEL_* mask to watch for fds[i]; `ready[i]` receives the
   mask that actually fired (0 = not ready). Returns the count of ready fds,
   or -1 on error. timeout_ms < 0 blocks indefinitely. */
static inline int u_net_select(const int* fds, const int* events,
                               int* ready, int n, int timeout_ms) {
    if (n <= 0) return 0;
    int ep = epoll_create1(0);
    if (ep < 0) return -1;
    for (int i = 0; i < n; i++) {
        struct epoll_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.events = 0;
        if (events[i] & U_SEL_READ)  ev.events |= EPOLLIN;
        if (events[i] & U_SEL_WRITE) ev.events |= EPOLLOUT;
        ev.data.u32 = (uint32_t)i;          /* INDEX, never the fd value */
        epoll_ctl(ep, EPOLL_CTL_ADD, fds[i], &ev);
        ready[i] = 0;
    }
    struct epoll_event evs[64];
    int got = epoll_wait(ep, evs, 64, timeout_ms);
    int count = 0;
    for (int i = 0; i < got; i++) {
        uint32_t idx = evs[i].data.u32;
        if ((int)idx >= n) continue;
        int m = 0;
        if (evs[i].events & EPOLLIN)  m |= U_SEL_READ;
        if (evs[i].events & EPOLLOUT) m |= U_SEL_WRITE;
        if (evs[i].events & (EPOLLHUP | EPOLLERR)) m |= U_SEL_READ;
        if (m && !ready[idx]) count++;
        ready[idx] |= m;
    }
    close(ep);
    return got < 0 ? -1 : count;
}

#endif /* U_NET_H */
