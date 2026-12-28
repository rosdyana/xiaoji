/* Inet sockets (inet.h): the engine's side of an AF_INET or AF_INET6 stream, carried by the network backend (netback.h).
 * docs/network.md, "Sockets".
 *
 * States. NEW (created), CONNECTING (a backend stream is open, its result not yet known), CONNECTED, FAILED (the connect
 * failed, or the stream was reset: err holds the error for SO_ERROR), CLOSED (released). A datagram socket has no
 * stream: its sends fail with ENETUNREACH and its receives wait forever (nothing can arrive).
 *
 * Buffering. The receive ring is the engine's: the backend delivers only the credit the engine has granted, and a read
 * grants back what it consumed, so a slow reader never makes the engine buffer without bound. The send side buffers
 * in one place, the backend's send buffer: inet_send hands the backend only the room it has (tx_pending counts the
 * bytes handed over and not yet credited back), so netback_send always takes all of its bytes.
 *
 * Names. The device's address is 10.0.2.15 (the address the Wi-Fi service reports too, N3). A connect to a loopback
 * address is refused (in-guest loopback TCP is a later item). A destination in the fake range (198.18.0.0/15,
 * dnsproxy.h) is opened by the name it stands for, and a fake address with no live name is ENETUNREACH (never sent
 * out).
 *
 * XIAOJI_NET_MAP=GUEST:HOST[,GUEST:HOST...] is a test hook (read once). GUEST is an IPv4 address, or a host name:
 *   - an address: a connect to that address is opened as HOST (the guest's own address for the echo server, as the
 *     tests use it: 10.0.2.2:127.0.0.1);
 *   - a name: a connect to a fake address that stands for the name is opened as HOST (echo.test:127.0.0.1).
 * The loopback rule applies to the destination the guest named, so a mapping may point at 127.0.0.1. */
#include "inet.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dnsproxy.h"
#include "linux.h"
#include "netback.h"
#include "poll.h"
#include "sched.h"
#include "sock.h"

/* Linux values, as the guest passes them (the arm64 ABI is the generic one for all of these). */
#define AF_INET_V 2
#define AF_INET6_V 10
#define SOCK_DGRAM_V 2
#define SOL_SOCKET_V 1
#define SO_ERROR_V 4
#define SO_TYPE_V 3
#define SO_SNDBUF_V 7
#define SO_RCVBUF_V 8
#define SO_LINGER_V 13
#define SO_RCVTIMEO_V 20
#define SO_SNDTIMEO_V 21
#define SO_BINDTODEVICE_V 25
#define SO_PROTOCOL_V 38
#define SO_DOMAIN_V 39
#define IPPROTO_UDP_V 17
#define IPPROTO_TCP_V 6
#define MSG_WAITALL_V 0x100
#define NS_PER_SEC 1000000000ull
#define SA4_LEN 16
#define SA6_LEN 28
#define EPHEMERAL_BASE 32768u
#define EPHEMERAL_SPAN 28232u /* 32768 to 60999, the default ip_local_port_range */

/* The options the engine stores (accepted and read back, not applied: the exit owns the real TCP connection). The table
 * maps (level, option) to a slot. */
enum { OPT_REUSE, OPT_KEEPALIVE, OPT_MARK, OPT_NODELAY, OPT_KIDLE, OPT_KINTVL, OPT_KCNT, OPT_UTMO, OPT_TOS, OPT_V6ONLY,
       OPT_TCLASS, OPT_N };
static const struct {
    int level, opt, idx;
} opt_tab[] = {
    {1, 2, OPT_REUSE},     /* SO_REUSEADDR */
    {1, 9, OPT_KEEPALIVE}, /* SO_KEEPALIVE */
    {1, 36, OPT_MARK},     /* SO_MARK */
    {6, 1, OPT_NODELAY},   /* TCP_NODELAY */
    {6, 4, OPT_KIDLE},     /* TCP_KEEPIDLE */
    {6, 5, OPT_KINTVL},    /* TCP_KEEPINTVL */
    {6, 6, OPT_KCNT},      /* TCP_KEEPCNT */
    {6, 18, OPT_UTMO},     /* TCP_USER_TIMEOUT */
    {0, 1, OPT_TOS},       /* IP_TOS */
    {41, 26, OPT_V6ONLY},  /* IPV6_V6ONLY */
    {41, 67, OPT_TCLASS},  /* IPV6_TCLASS */
};

typedef enum { IN_NEW, IN_CONNECTING, IN_CONNECTED, IN_FAILED, IN_CLOSED } inet_state;

struct inet {
    int refs;
    int family, type, proto;
    inet_state st;
    int err;               /* SO_ERROR: a pending error (a positive LE_ value), 0 for none */
    int reset;             /* the stream was reset: the reader gets -LE_CONNRESET once, then end of stream */
    int was_conn;          /* the stream was connected (a failed connect reads as ENOTCONN, a reset one as EOF) */
    int connect_reported;  /* a connect call has returned 0 for this connection */
    int rd_shut, wr_shut, wr_sent;
    int eof;               /* the backend's side has ended */
    uint8_t peer[SA6_LEN];
    size_t peerlen;
    uint16_t lport;        /* the ephemeral local port, 0 before connect */
    uint32_t sid;          /* the backend stream, 0 for none */
    uint8_t *rx;           /* the receive ring, NETBACK_RX_WINDOW bytes (streams only) */
    size_t rx_head, rx_len;
    size_t tx_pending;     /* bytes handed to the backend and not yet credited back */
    uint64_t rcvtmo, sndtmo; /* SO_RCVTIMEO and SO_SNDTIMEO in ns, 0 for none */
    int32_t opt[OPT_N];
    uint8_t linger[8];
};

static int net_enabled;
static uint32_t eph_next;

/* ---------- the network switch ---------- */

void net_set(int on) { net_enabled = on != 0; }

/* The wasm backend is N1c: until it exists the network is off in every emscripten build. */
#ifdef __EMSCRIPTEN__
#define NET_BUILD_HAS_BACKEND 0
#else
#define NET_BUILD_HAS_BACKEND 1
#endif

int net_on(void) { return NET_BUILD_HAS_BACKEND && net_enabled; }

/* ---------- helpers ---------- */

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t get64(const uint8_t *p)
{
    return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32;
}

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void put64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* A struct timeval (64-bit seconds and microseconds, arm64). */
static void put_tv(uint8_t *p, uint64_t ns)
{
    put64(p, ns / NS_PER_SEC);
    put64(p + 8, (ns % NS_PER_SEC) / 1000);
}

/* Something changed (state, data, credit): the parked calls on s re-check, and the pollers too. */
static void wake(const inet_t *s)
{
    sched_wake_key((uint64_t)(uintptr_t)s);
    poll_notify();
}

static int opt_index(int level, int opt)
{
    for (size_t i = 0; i < sizeof opt_tab / sizeof opt_tab[0]; i++)
        if (opt_tab[i].level == level && opt_tab[i].opt == opt)
            return opt_tab[i].idx;
    return -1;
}

/* ---------- addresses ---------- */

/* A destination, decoded from a sockaddr_in or sockaddr_in6. An IPv4-mapped address (::ffff:a.b.c.d) is IPv4. */
typedef struct {
    int v4;
    uint8_t ip[16]; /* 4 bytes when v4, else 16 */
    uint16_t port;
    int loopback;
} dest_t;

/* The address of a sockaddr for a socket of family fam. Short lengths are EINVAL, another family EAFNOSUPPORT. */
static int dest_parse(int fam, const uint8_t *sa, size_t len, dest_t *d)
{
    if (len < 2)
        return -LE_INVAL;
    int af = sa[0] | sa[1] << 8;
    if (af != fam)
        return -LE_AFNOSUPPORT;
    if (len < (fam == AF_INET_V ? SA4_LEN : SA6_LEN))
        return -LE_INVAL;
    d->port = (uint16_t)(sa[2] << 8 | sa[3]);
    if (fam == AF_INET_V) {
        d->v4 = 1;
        memcpy(d->ip, sa + 4, 4);
    } else {
        const uint8_t *a = sa + 8;
        int mapped = a[10] == 0xff && a[11] == 0xff;
        for (int i = 0; i < 10 && mapped; i++)
            mapped = a[i] == 0;
        d->v4 = mapped;
        memcpy(d->ip, mapped ? a + 12 : a, mapped ? 4 : 16);
    }
    if (d->v4) {
        d->loopback = d->ip[0] == 127;
    } else {
        int lo = d->ip[15] == 1;
        for (int i = 0; i < 15 && lo; i++)
            lo = d->ip[i] == 0;
        d->loopback = lo;
    }
    return 0;
}

/* The literal text of an address: dotted quad, or the full lowercase hex form (getaddrinfo takes both). */
static void text_of(const dest_t *d, char *out, size_t cap)
{
    if (d->v4) {
        snprintf(out, cap, "%u.%u.%u.%u", d->ip[0], d->ip[1], d->ip[2], d->ip[3]);
        return;
    }
    size_t o = 0;
    for (int i = 0; i < 8 && o < cap; i++)
        o += (size_t)snprintf(out + o, cap - o, "%s%x", i ? ":" : "", (unsigned)(d->ip[2 * i] << 8 | d->ip[2 * i + 1]));
}

/* The device's address: 10.0.2.15. */
static const uint8_t guest_ip[4] = {10, 0, 2, 15};

/* The name a fake address stands for (dnsproxy.c): NULL when no live name has it. */
static const char *inet_fake_name(uint32_t ipv4)
{
    return dnsproxy_name_for(ipv4);
}

/* XIAOJI_NET_MAP entries (the comment at the top). The name keys are as dnsproxy.c keeps names: lower case, no dot. */
#define MAP_MAX 8
#define MAP_TEXT 256 /* a host name is at most 253 bytes */
typedef struct {
    int is_ip;
    uint32_t ip;
    char guest[MAP_TEXT];
    char host[MAP_TEXT];
} map_t;
static int map_state; /* 0 not read, 1 read */
static int map_count;
static map_t maps[MAP_MAX];

static void map_load(void)
{
    if (map_state)
        return;
    map_state = 1;
    const char *e = getenv("XIAOJI_NET_MAP");
    while (e && *e && map_count < MAP_MAX) {
        const char *end = strchr(e, ',');
        size_t len = end ? (size_t)(end - e) : strlen(e);
        const char *colon = memchr(e, ':', len);
        size_t gl = colon ? (size_t)(colon - e) : 0;
        size_t hl = colon ? len - gl - 1 : 0;
        if (colon && gl > 0 && gl < MAP_TEXT && hl > 0 && hl < MAP_TEXT) {
            map_t *m = &maps[map_count];
            memcpy(m->guest, e, gl);
            m->guest[gl] = 0;
            memcpy(m->host, colon + 1, hl);
            m->host[hl] = 0;
            unsigned a, b, c, d;
            if (sscanf(m->guest, "%u.%u.%u.%u", &a, &b, &c, &d) == 4 && a < 256 && b < 256 && c < 256 && d < 256) {
                m->is_ip = 1;
                m->ip = a << 24 | b << 16 | c << 8 | d;
            } else {
                for (size_t i = 0; m->guest[i]; i++)
                    if (m->guest[i] >= 'A' && m->guest[i] <= 'Z')
                        m->guest[i] = (char)(m->guest[i] + 32);
                size_t n = strlen(m->guest);
                if (n > 1 && m->guest[n - 1] == '.')
                    m->guest[n - 1] = 0;
            }
            map_count++;
        }
        if (!end)
            break;
        e = end + 1;
    }
    map_state = 2;
}

/* The backend host for a destination the guest named by address (an IP-form entry), or NULL. */
static const char *map_by_ip(uint32_t ip4)
{
    for (int i = 0; i < map_count; i++)
        if (maps[i].is_ip && maps[i].ip == ip4)
            return maps[i].host;
    return NULL;
}

/* The backend host for a fake address's name (a name entry), or NULL. */
static const char *map_by_name(const char *name)
{
    for (int i = 0; i < map_count; i++)
        if (!maps[i].is_ip && !strcmp(maps[i].guest, name))
            return maps[i].host;
    return NULL;
}

/* ---------- the ring ---------- */

static void ring_copy_out(const inet_t *s, uint8_t *dst, size_t n)
{
    size_t first = NETBACK_RX_WINDOW - s->rx_head;
    if (first > n)
        first = n;
    memcpy(dst, s->rx + s->rx_head, first);
    memcpy(dst + first, s->rx, n - first);
}

static void ring_put(inet_t *s, const uint8_t *src, size_t n)
{
    size_t tail = (s->rx_head + s->rx_len) % NETBACK_RX_WINDOW;
    size_t first = NETBACK_RX_WINDOW - tail;
    if (first > n)
        first = n;
    memcpy(s->rx + tail, src, first);
    memcpy(s->rx, src + first, n - first);
    s->rx_len += n;
}

static void ring_drop(inet_t *s, size_t n)
{
    s->rx_head = (s->rx_head + n) % NETBACK_RX_WINDOW;
    s->rx_len -= n;
}

/* ---------- objects ---------- */

inet_t *inet_new(int family, int type, int proto)
{
    inet_t *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    if (type != SOCK_DGRAM_V) {
        s->rx = malloc(NETBACK_RX_WINDOW);
        if (!s->rx) {
            free(s);
            return NULL;
        }
    }
    s->refs = 1;
    s->family = family;
    s->type = type;
    s->proto = proto ? proto : (type == SOCK_DGRAM_V ? IPPROTO_UDP_V : IPPROTO_TCP_V);
    s->st = IN_NEW;
    return s;
}

void inet_ref(inet_t *s)
{
    s->refs++;
}

/* The last description releases the stream (no event comes after netback_close) and the buffers. */
void inet_unref(inet_t *s)
{
    if (!s || --s->refs > 0)
        return;
    if (s->sid)
        netback_close(s->sid);
    s->sid = 0;
    s->st = IN_CLOSED;
    wake(s); /* a call parked on the socket reruns, and finds its descriptor gone */
    free(s->rx);
    free(s);
}

int inet_family(const inet_t *s) { return s->family; }
int inet_is_dgram(const inet_t *s) { return s->type == SOCK_DGRAM_V; }
int inet_proto(const inet_t *s) { return s->proto; }
int inet_connected(const inet_t *s) { return s->st == IN_CONNECTED; }

uint64_t inet_timeo(const inet_t *s, int write)
{
    return write ? s->sndtmo : s->rcvtmo;
}

size_t inet_rx_avail(const inet_t *s)
{
    return s->type == SOCK_DGRAM_V ? 0 : s->rx_len;
}

/* ---------- connect, bind, shutdown, names ---------- */

/* The restart rule (inet.h): the request is made once, by the call that finds the socket NEW. A rerun finds it
 * CONNECTING, CONNECTED or FAILED and reports that. */
int inet_connect(inet_t *s, const uint8_t *sa, size_t len, int nonblock)
{
    if (s->type == SOCK_DGRAM_V) { /* a datagram socket is only given a peer: it sends nothing (inet_send) */
        dest_t d;
        int rc = dest_parse(s->family, sa, len, &d);
        if (rc)
            return rc;
        s->peerlen = s->family == AF_INET_V ? SA4_LEN : SA6_LEN; /* dest_parse checked the length */
        memcpy(s->peer, sa, s->peerlen);
        s->st = IN_CONNECTED;
        return 0;
    }
    if (s->st == IN_NEW) {
        dest_t d;
        int rc = dest_parse(s->family, sa, len, &d);
        if (rc)
            return rc;
        if (!net_on())
            return -LE_NETUNREACH;
        if (d.loopback)
            return -LE_CONNREFUSED;
        map_load();
        const char *name = NULL;
        if (d.v4) {
            uint32_t ip4 = (uint32_t)d.ip[0] << 24 | (uint32_t)d.ip[1] << 16 | (uint32_t)d.ip[2] << 8 | d.ip[3];
            name = map_by_ip(ip4);
            if (!name && dnsproxy_fake(ip4)) {
                /* A fake address opens by its name. One that no name has is refused here: it is not sent out. */
                const char *fake = inet_fake_name(ip4);
                if (!fake)
                    return -LE_NETUNREACH;
                name = map_by_name(fake);
                if (!name)
                    name = fake;
            }
        }
        char host[MAP_TEXT];
        if (!name) {
            text_of(&d, host, sizeof host);
            name = host;
        }
        s->peerlen = s->family == AF_INET_V ? SA4_LEN : SA6_LEN; /* dest_parse checked the length */
        memcpy(s->peer, sa, s->peerlen);
        s->lport = (uint16_t)(EPHEMERAL_BASE + eph_next++ % EPHEMERAL_SPAN);
        s->st = IN_CONNECTING;
        s->connect_reported = 0;
        s->sid = netback_open(name, d.port, s);
        if (!s->sid) { /* no stream can be made: the connect fails at once */
            s->st = IN_FAILED;
            s->err = LE_NETUNREACH;
            s->reset = 0;
        } else if (nonblock) {
            return -LE_INPROGRESS;
        } else {
            return INET_WAIT;
        }
    }
    switch (s->st) {
    case IN_CONNECTING:
        return nonblock ? -LE_ALREADY : INET_WAIT;
    case IN_CONNECTED:
        if (!s->connect_reported) {
            s->connect_reported = 1;
            return 0;
        }
        return -LE_ISCONN;
    case IN_FAILED:
        if (s->err) {
            int e = s->err;
            s->err = 0;
            s->reset = 0;
            return -e;
        }
        return -LE_CONNABORTED;
    default:
        return -LE_ISCONN;
    }
}

/* bind takes port 0 and the any address or the device's own address; anything else is not this device's. */
int inet_bind(inet_t *s, const uint8_t *sa, size_t len)
{
    if (s->st != IN_NEW)
        return -LE_INVAL;
    dest_t d;
    int rc = dest_parse(s->family, sa, len, &d);
    if (rc)
        return rc;
    if (d.port != 0)
        return -LE_ADDRNOTAVAIL;
    size_t n = d.v4 ? 4 : 16;
    int any = 1;
    for (size_t i = 0; i < n && any; i++)
        any = d.ip[i] == 0;
    int own = d.v4 && memcmp(d.ip, guest_ip, 4) == 0;
    return any || own ? 0 : -LE_ADDRNOTAVAIL;
}

int inet_shutdown(inet_t *s, int how)
{
    if (how < 0 || how > 2)
        return -LE_INVAL;
    if (s->type == SOCK_DGRAM_V)
        return 0;
    if (s->st != IN_CONNECTED)
        return -LE_NOTCONN;
    if (how != 1) { /* SHUT_RD, SHUT_RDWR: the buffered data is dropped and its credit goes back */
        s->rd_shut = 1;
        if (s->rx_len) {
            size_t n = s->rx_len;
            ring_drop(s, n);
            netback_grant(s->sid, n);
        }
    }
    if (how != 0) { /* SHUT_WR, SHUT_RDWR: the backend ends the send side after the bytes it holds */
        s->wr_shut = 1;
        if (!s->wr_sent) {
            netback_shutdown_wr(s->sid);
            s->wr_sent = 1;
        }
    }
    wake(s);
    return 0;
}

size_t inet_name(const inet_t *s, int peer, uint8_t *sa, size_t cap)
{
    uint8_t b[SA6_LEN];
    size_t len;
    if (peer) {
        memcpy(b, s->peer, s->peerlen);
        len = s->peerlen;
    } else {
        memset(b, 0, sizeof b);
        b[0] = (uint8_t)(s->family & 0xff);
        b[1] = (uint8_t)(s->family >> 8);
        b[2] = (uint8_t)(s->lport >> 8);
        b[3] = (uint8_t)(s->lport & 0xff);
        if (s->family == AF_INET_V) {
            memcpy(b + 4, guest_ip, 4);
            len = SA4_LEN;
        } else { /* ::ffff:10.0.2.15 */
            b[8 + 10] = 0xff;
            b[8 + 11] = 0xff;
            memcpy(b + 8 + 12, guest_ip, 4);
            len = SA6_LEN;
        }
    }
    memcpy(sa, b, len < cap ? len : cap);
    return len;
}

/* ---------- data ---------- */

int64_t inet_recv(inet_t *s, uint8_t *buf, size_t n, int flags)
{
    if (s->type == SOCK_DGRAM_V)
        return INET_WAIT; /* nothing can arrive on a datagram socket: a blocking receive waits for good */
    if (s->st == IN_NEW || s->st == IN_CONNECTING)
        return -LE_NOTCONN;
    if (n > NETBACK_RX_WINDOW)
        n = NETBACK_RX_WINDOW;
    if (s->rx_len == 0) {
        if (s->rd_shut)
            return 0;
        if (s->st == IN_FAILED) {
            if (s->reset) { /* the reset, reported once; then end of stream */
                s->reset = 0;
                s->err = 0;
                return -LE_CONNRESET;
            }
            return s->was_conn ? 0 : -LE_NOTCONN;
        }
        if (s->eof)
            return 0;
        return INET_WAIT;
    }
    /* MSG_WAITALL waits for the whole request (a request larger than the ring is capped at it, so it can fill). */
    if ((flags & MSG_WAITALL_V) && s->rx_len < n && !s->eof && !s->rd_shut && s->st == IN_CONNECTED)
        return INET_WAIT;
    size_t take = s->rx_len < n ? s->rx_len : n;
    ring_copy_out(s, buf, take); /* not consumed here: the caller consumes unless MSG_PEEK */
    return (int64_t)take;
}

void inet_consume(inet_t *s, size_t n)
{
    if (n > s->rx_len)
        n = s->rx_len;
    if (!n)
        return;
    ring_drop(s, n);
    netback_grant(s->sid, n);
}

int64_t inet_send(inet_t *s, const uint8_t *buf, size_t n)
{
    if (s->type == SOCK_DGRAM_V)
        return -LE_NETUNREACH; /* UDP is not carried in N1 (apps fall back to TCP) */
    switch (s->st) {
    case IN_NEW:
        return -LE_NOTCONN;
    case IN_CONNECTING:
        return INET_WAIT;
    case IN_CONNECTED:
        break;
    default: /* FAILED or CLOSED */
        if (s->reset) {
            s->reset = 0;
            s->err = 0;
            return -LE_CONNRESET;
        }
        return -LE_PIPE;
    }
    if (s->wr_shut)
        return -LE_PIPE;
    if (n == 0)
        return 0;
    size_t room = NETBACK_TX_WINDOW - s->tx_pending;
    if (room == 0)
        return INET_WAIT;
    if (n > room)
        n = room;
    netback_send(s->sid, buf, n);
    s->tx_pending += n;
    return (int64_t)n;
}

void inet_state_poll(const inet_t *s, int *readable, int *writable, int *hup, int *err)
{
    *readable = *writable = *hup = 0;
    *err = s->err != 0;
    if (s->type == SOCK_DGRAM_V) {
        *writable = 1; /* a send is accepted at once, and fails */
        return;
    }
    switch (s->st) {
    case IN_CONNECTED:
        *readable = s->rx_len > 0 || s->eof || s->rd_shut;
        *writable = s->tx_pending < NETBACK_TX_WINDOW;
        *hup = s->eof && s->wr_shut;
        break;
    case IN_FAILED: /* a failed connect is writable (POLLOUT ends the wait) and readable (end of stream) */
        *readable = *writable = *hup = 1;
        break;
    case IN_CLOSED:
        *hup = 1;
        break;
    default:
        break;
    }
}

/* ---------- options ---------- */

int inet_getopt(inet_t *s, int level, int opt, uint8_t *out, size_t *len)
{
    uint8_t v[16];
    size_t n = 4;
    int idx = opt_index(level, opt);
    if (idx >= 0) {
        put32(v, (uint32_t)s->opt[idx]);
    } else if (level == SOL_SOCKET_V) {
        switch (opt) {
        case SO_TYPE_V: put32(v, (uint32_t)s->type); break;
        case SO_ERROR_V: /* read and cleared, as the kernel's sk_err */
            put32(v, (uint32_t)s->err);
            s->err = 0;
            s->reset = 0;
            break;
        case SO_DOMAIN_V: put32(v, (uint32_t)s->family); break;
        case SO_PROTOCOL_V: put32(v, (uint32_t)s->proto); break;
        case SO_SNDBUF_V: put32(v, NETBACK_TX_WINDOW); break;
        case SO_RCVBUF_V: put32(v, NETBACK_RX_WINDOW); break;
        case SO_RCVTIMEO_V: put_tv(v, s->rcvtmo); n = 16; break;
        case SO_SNDTIMEO_V: put_tv(v, s->sndtmo); n = 16; break;
        case SO_LINGER_V: memcpy(v, s->linger, 8); n = 8; break;
        case SO_BINDTODEVICE_V: n = 0; break; /* accepted, no device name is kept */
        default: return -LE_NOPROTOOPT;
        }
    } else {
        return -LE_NOPROTOOPT;
    }
    memcpy(out, v, n < *len ? n : *len);
    *len = n;
    return 0;
}

int inet_setopt(inet_t *s, int level, int opt, const uint8_t *val, size_t len)
{
    int idx = opt_index(level, opt);
    if (idx >= 0) {
        if (len < 4)
            return -LE_INVAL;
        s->opt[idx] = (int32_t)get32(val);
        return 0;
    }
    if (level != SOL_SOCKET_V)
        return -LE_NOPROTOOPT;
    switch (opt) {
    case SO_RCVTIMEO_V:
    case SO_SNDTIMEO_V: {
        if (len < 16)
            return -LE_INVAL;
        int64_t sec = (int64_t)get64(val), usec = (int64_t)get64(val + 8);
        if (sec < 0 || usec < 0 || usec >= 1000000)
            return -LE_DOM; /* the kernel's check of a timeval */
        uint64_t ns = (uint64_t)sec > UINT64_MAX / NS_PER_SEC ? UINT64_MAX : (uint64_t)sec * NS_PER_SEC + (uint64_t)usec * 1000;
        if (opt == SO_RCVTIMEO_V)
            s->rcvtmo = ns;
        else
            s->sndtmo = ns;
        return 0;
    }
    case SO_LINGER_V:
        if (len < 8)
            return -LE_INVAL;
        memcpy(s->linger, val, 8);
        return 0;
    case SO_RCVBUF_V: /* accepted; the buffers keep their size */
    case SO_SNDBUF_V:
    case SO_BINDTODEVICE_V:
        return 0;
    default:
        return -LE_NOPROTOOPT;
    }
}

/* ---------- backend events (called from netback_pump) ---------- */

void inet_ev_connected(void *owner)
{
    inet_t *s = owner;
    if (s->st != IN_CONNECTING)
        return;
    s->st = IN_CONNECTED;
    s->was_conn = 1;
    wake(s);
}

/* A failure while connecting, or a reset of a connected stream (the reader then gets ECONNRESET once). */
void inet_ev_failed(void *owner, int le_err)
{
    inet_t *s = owner;
    if (s->st == IN_CONNECTING) {
        s->st = IN_FAILED;
        s->err = le_err;
    } else if (s->st == IN_CONNECTED) {
        s->st = IN_FAILED;
        s->err = le_err;
        s->reset = 1;
    } else {
        return;
    }
    wake(s);
}

/* The backend delivers only the credit the engine granted (room in the ring), so the copy always fits; the clamp is
 * a guard against a backend that does not keep to that. After shutdown(SHUT_RD) the bytes are dropped and their
 * credit goes straight back. */
void inet_ev_data(void *owner, const uint8_t *buf, size_t n)
{
    inet_t *s = owner;
    if (s->rd_shut) {
        netback_grant(s->sid, n);
        return;
    }
    size_t room = NETBACK_RX_WINDOW - s->rx_len;
    if (n > room)
        n = room;
    ring_put(s, buf, n);
    wake(s);
}

void inet_ev_eof(void *owner)
{
    inet_t *s = owner;
    if (s->st != IN_CONNECTED)
        return;
    s->eof = 1;
    wake(s);
}

void inet_ev_credit(void *owner, size_t n)
{
    inet_t *s = owner;
    if (n > s->tx_pending)
        n = s->tx_pending;
    if (!n)
        return;
    s->tx_pending -= n;
    wake(s);
}
