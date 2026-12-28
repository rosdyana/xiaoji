/* The host backend (netback.h): a stream is a non-blocking host socket. netback_open resolves the name with getaddrinfo,
 * which blocks (acceptable for N1a: a lookup is rare, and the guest waits in its connect anyway). netback_pump polls
 * every open host socket with the scheduler's idle timeout, so arriving data ends an idle wait at once.
 *
 * The send buffer is per stream here (tx, NETBACK_TX_WINDOW): the engine hands over bytes only within the room it has,
 * and each byte that leaves for the host is credited back (inet_ev_credit).
 *
 * Under emscripten this file is only the stub below (the wasm backend is N1c): the network is off there. */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#elif defined(__linux__)
#define _DEFAULT_SOURCE 1
#endif
#define _POSIX_C_SOURCE 200809L

#include "netback.h"

#ifndef __EMSCRIPTEN__

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "inet.h"
#include "linux.h"

/* macOS has no MSG_NOSIGNAL: the socket gets SO_NOSIGPIPE instead (set_nosigpipe), so a send never raises SIGPIPE. */
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define NB_SLOT_BITS 9 /* an id is gen << 9 | (slot + 1): slot + 1 fits in 9 bits (256 streams) */
#define NB_GEN_MAX (1u << 23)
#define NB_READ_CHUNK 65536

typedef struct {
    int used;
    uint32_t gen;      /* the generation of the slot's current stream: a stale id matches nothing */
    int fd;            /* the host socket, -1 when there is none */
    int connecting;    /* the host connect has not finished */
    int pend_conn;     /* a connect that finished at once: delivered at the next pump */
    int pend_err;      /* a refused connect (LE_ value), delivered at the next pump; 0 for none */
    int wr_req, wr_done; /* the engine ended the send side; the host gets the FIN once tx is empty */
    int eof_in;        /* the host has ended its side */
    size_t credit;     /* bytes the engine can still take (NETBACK_RX_WINDOW, see netback.h) */
    uint8_t *tx;       /* bytes handed over and not yet sent, NETBACK_TX_WINDOW bytes */
    size_t tx_len;
    void *owner;       /* the inet socket */
} nb_t;

static nb_t nb[NETBACK_MAX_STREAMS];
static uint8_t read_buf[NB_READ_CHUNK];

static void set_nosigpipe(int fd)
{
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#else
    (void)fd;
#endif
}

/* The inet layer's name for a host error: the values a connect or a read reports (docs/network.md). */
static int map_errno(int e)
{
    switch (e) {
    case ECONNREFUSED: return LE_CONNREFUSED;
    case ETIMEDOUT: return LE_TIMEDOUT;
    case EHOSTUNREACH: return LE_HOSTUNREACH;
    case ECONNRESET:
    case EPIPE: return LE_CONNRESET;
    default: return LE_NETUNREACH;
    }
}

static int slot_of(uint32_t id)
{
    uint32_t sl = id & ((1u << NB_SLOT_BITS) - 1);
    if (!id || sl == 0 || sl > NETBACK_MAX_STREAMS)
        return -1;
    int i = (int)sl - 1;
    if (!nb[i].used || nb[i].gen != id >> NB_SLOT_BITS)
        return -1;
    return i;
}

static void close_fd(nb_t *s)
{
    if (s->fd >= 0)
        close(s->fd);
    s->fd = -1;
    s->connecting = 0;
    s->tx_len = 0;
}

/* Releases a stream's slot. The inet layer holds the id, but after a failure it never uses the stream again: a later
 * netback_close, grant or send on the id finds no live slot and does nothing (slot_of). Releasing at once keeps a failed
 * but unclosed socket from holding the scheduler in its polling loop (netback_active). */
static void release(nb_t *s)
{
    close_fd(s);
    free(s->tx);
    s->tx = NULL;
    s->used = 0;
}

/* The host side failed: the inet layer hears it once, and the slot is released. */
static void fail(nb_t *s, int le)
{
    void *owner = s->owner;
    release(s);
    inet_ev_failed(owner, le);
}

/* The send side ends once the bytes handed over have left (the backend keeps the order: FIN after the data). */
static void maybe_shutdown_wr(nb_t *s)
{
    if (s->wr_req && !s->wr_done && s->fd >= 0 && !s->connecting && s->tx_len == 0) {
        shutdown(s->fd, SHUT_WR);
        s->wr_done = 1;
    }
}

uint32_t netback_open(const char *host, uint16_t port, void *owner)
{
    int slot = -1;
    for (int i = 0; i < NETBACK_MAX_STREAMS && slot < 0; i++)
        if (!nb[i].used)
            slot = i;
    if (slot < 0)
        return 0;

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICSERV;
    char ps[8];
    snprintf(ps, sizeof ps, "%u", (unsigned)port);
    if (getaddrinfo(host, ps, &hints, &res) != 0)
        return 0;

    /* state: 0 none, 1 connect in progress (fd), 2 connected at once (fd). conn_err is a refused connect. */
    int fd = -1, state = 0, conn_err = 0;
    for (struct addrinfo *ai = res; ai && state == 0; ai = ai->ai_next) {
        int f = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (f < 0)
            continue;
        int fl = fcntl(f, F_GETFL, 0);
        fcntl(f, F_SETFL, fl | O_NONBLOCK);
        set_nosigpipe(f);
        if (connect(f, ai->ai_addr, ai->ai_addrlen) == 0) {
            fd = f;
            state = 2;
        } else if (errno == EINPROGRESS) {
            fd = f;
            state = 1;
        } else {
            conn_err = errno;
            close(f);
        }
    }
    freeaddrinfo(res);
    if (state == 0 && !conn_err)
        return 0; /* no address could be used: no stream */

    uint8_t *tx = malloc(NETBACK_TX_WINDOW);
    if (!tx) {
        if (fd >= 0)
            close(fd);
        return 0;
    }
    nb_t *s = &nb[slot];
    uint32_t gen = s->gen + 1;
    if (gen >= NB_GEN_MAX)
        gen = 1;
    memset(s, 0, sizeof *s);
    s->gen = gen;
    s->used = 1;
    s->fd = fd;
    s->owner = owner;
    s->credit = NETBACK_RX_WINDOW;
    s->tx = tx;
    s->connecting = state == 1;
    s->pend_conn = state == 2;
    s->pend_err = state == 0 ? map_errno(conn_err) : 0;
    return gen << NB_SLOT_BITS | (uint32_t)(slot + 1);
}

int netback_send(uint32_t id, const uint8_t *buf, size_t n)
{
    int i = slot_of(id);
    if (i < 0)
        return 0;
    nb_t *s = &nb[i];
    if (n > NETBACK_TX_WINDOW - s->tx_len) /* the engine keeps to the window: a guard only */
        n = NETBACK_TX_WINDOW - s->tx_len;
    memcpy(s->tx + s->tx_len, buf, n);
    s->tx_len += n;
    return (int)n;
}

void netback_shutdown_wr(uint32_t id)
{
    int i = slot_of(id);
    if (i >= 0)
        nb[i].wr_req = 1;
}

void netback_grant(uint32_t id, size_t n)
{
    int i = slot_of(id);
    if (i >= 0)
        nb[i].credit += n;
}

void netback_close(uint32_t id)
{
    int i = slot_of(id);
    if (i >= 0)
        release(&nb[i]);
}

int netback_active(void)
{
    for (int i = 0; i < NETBACK_MAX_STREAMS; i++)
        if (nb[i].used)
            return 1;
    return 0;
}

void netback_pump(uint64_t timeout_ns)
{
    /* A result delivered here is for the engine to act on now, so the poll below does not wait. */
    int immediate = 0;
    /* Events the engine has not seen yet, and a send side that can end now. */
    for (int i = 0; i < NETBACK_MAX_STREAMS; i++) {
        nb_t *s = &nb[i];
        if (!s->used)
            continue;
        if (s->pend_conn) {
            s->pend_conn = 0;
            immediate = 1;
            inet_ev_connected(s->owner);
        }
        if (s->pend_err) {
            int le = s->pend_err;
            void *owner = s->owner;
            s->pend_err = 0;
            immediate = 1;
            release(s);
            inet_ev_failed(owner, le);
        }
        maybe_shutdown_wr(s);
    }

    /* Interest: a connecting stream waits for writability (the connect's end); a connected one for data to read while
     * the engine has credit, and for room to send while it holds bytes. A stream with no interest is not polled, so an
     * idle stream never ends the wait early. */
    struct pollfd pf[NETBACK_MAX_STREAMS];
    int who[NETBACK_MAX_STREAMS];
    int n = 0;
    for (int i = 0; i < NETBACK_MAX_STREAMS; i++) {
        nb_t *s = &nb[i];
        if (!s->used || s->fd < 0)
            continue;
        short ev = 0;
        if (s->connecting) {
            ev = POLLOUT;
        } else {
            if (!s->eof_in && s->credit > 0)
                ev |= POLLIN;
            if (s->tx_len > 0)
                ev |= POLLOUT;
        }
        if (!ev)
            continue;
        pf[n].fd = s->fd;
        pf[n].events = ev;
        pf[n].revents = 0;
        who[n] = i;
        n++;
    }
    int ms = 0;
    if (!immediate && timeout_ns > 0) {
        uint64_t m = (timeout_ns + 999999u) / 1000000u;
        ms = m > 1000 ? 1000 : (int)m;
    }
    if (immediate)
        ms = 0;
    if (n == 0 && ms == 0)
        return;
    int r = poll(pf, (nfds_t)n, ms);
    if (r <= 0)
        return;

    for (int k = 0; k < n; k++) {
        if (!pf[k].revents)
            continue;
        nb_t *s = &nb[who[k]];
        if (!s->used || s->fd < 0)
            continue;
        if (s->connecting) {
            if (!(pf[k].revents & (POLLOUT | POLLERR | POLLHUP)))
                continue;
            int e = 0;
            socklen_t el = sizeof e;
            if (getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &e, &el) < 0)
                e = errno;
            if (e == 0) {
                s->connecting = 0;
                inet_ev_connected(s->owner);
            } else {
                fail(s, map_errno(e));
            }
            continue;
        }
        if ((pf[k].revents & POLLIN) && !s->eof_in && s->credit > 0) {
            size_t want = s->credit < NB_READ_CHUNK ? s->credit : NB_READ_CHUNK;
            ssize_t got = recv(s->fd, read_buf, want, 0);
            if (got > 0) {
                s->credit -= (size_t)got;
                inet_ev_data(s->owner, read_buf, (size_t)got);
            } else if (got == 0) {
                s->eof_in = 1;
                inet_ev_eof(s->owner);
            } else if (errno != EAGAIN && errno != EINTR) {
                fail(s, map_errno(errno));
                continue;
            }
        }
        if (s->fd >= 0 && s->tx_len > 0 && (pf[k].revents & POLLOUT)) {
            ssize_t w = send(s->fd, s->tx, s->tx_len, MSG_NOSIGNAL);
            if (w > 0) {
                memmove(s->tx, s->tx + w, s->tx_len - (size_t)w);
                s->tx_len -= (size_t)w;
                inet_ev_credit(s->owner, (size_t)w);
            } else if (w < 0 && errno != EAGAIN && errno != EINTR) {
                fail(s, map_errno(errno));
                continue;
            }
            maybe_shutdown_wr(s);
        }
    }
}

#else /* __EMSCRIPTEN__: the wasm backend is N1c; until it exists the network is off, so nothing reaches these */

uint32_t netback_open(const char *host, uint16_t port, void *owner)
{
    (void)host;
    (void)port;
    (void)owner;
    return 0;
}

int netback_send(uint32_t id, const uint8_t *buf, size_t n)
{
    (void)id;
    (void)buf;
    (void)n;
    return 0;
}

void netback_shutdown_wr(uint32_t id) { (void)id; }
void netback_grant(uint32_t id, size_t n)
{
    (void)id;
    (void)n;
}
void netback_close(uint32_t id) { (void)id; }
int netback_active(void) { return 0; }
void netback_pump(uint64_t timeout_ns) { (void)timeout_ns; }

#endif
