/* Inet sockets (N1a, docs/network.md): one program, output compared with tests/expect/inet-on.out (argv "on") or
 * tests/expect/inet-off.out (argv "off"). argv[1] is the port of the host echo server (tools/echo-server.py), argv[2]
 * is "on" or "off", argv[3] is a port nothing listens on.
 *
 * "off": socket(AF_INET) is EAFNOSUPPORT, and nothing else is tried.
 * "on": the echo server is reached as 10.0.2.2 (QEMU's host address; the engine maps it to 127.0.0.1 with
 * XIAOJI_NET_MAP=10.0.2.2:127.0.0.1). Connections, names, poll readiness, SO_ERROR, FIONREAD, shutdown and end of stream,
 * a 4 MiB echo checked by FNV-1a, options, refusal on loopback and UDP, and a write after the peer closed.
 * Nothing printed depends on a port, an fd number or a time. */
#include "sys.h"

#define SYS_CLOSE 57
#define SYS_READ 63
#define SYS_IOCTL 29
#define SYS_PPOLL 73
#define SYS_NANOSLEEP 101
#define SYS_SOCKET 198
#define SYS_CONNECT 203
#define SYS_GETSOCKNAME 204
#define SYS_GETPEERNAME 205
#define SYS_SENDTO 206
#define SYS_SETSOCKOPT 208
#define SYS_GETSOCKOPT 209
#define SYS_SHUTDOWN 210

#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_NONBLOCK 04000
#define SOL_SOCKET 1
#define SO_ERROR 4
#define SO_TYPE 3
#define SO_DOMAIN 39
#define IPPROTO_TCP 6
#define TCP_NODELAY 1
#define MSG_NOSIGNAL 0x4000
#define SHUT_WR 1
#define POLLIN 0x001
#define POLLOUT 0x004
#define POLLERR 0x008
#define POLLHUP 0x010
#define FIONREAD 0x541B
#define E_EPIPE 32
#define E_ECONNRESET 104
#define E_EINPROGRESS 115
#define E_ECONNREFUSED 111
#define E_ENETUNREACH 101
#define E_EAFNOSUPPORT 97

#define FNV_BASIS 0xcbf29ce484222325ull
#define FNV_PRIME 0x100000001b3ull
#define BULK (4u << 20)

typedef struct {
    int fd;
    short events;
    short revents;
} pollfd_t;

typedef struct {
    i64 sec, nsec;
} timespec_t;

static const u8 HOST_IP[4] = {10, 0, 2, 2};
static const u8 LOOP_IP[4] = {127, 0, 0, 1};
static const u8 DNS_IP[4] = {8, 8, 8, 8};
static const u8 DEVICE_IP[4] = {10, 0, 2, 15};

static i64 r_socket(i64 d, i64 t, i64 p) { return sc6(SYS_SOCKET, d, t, p, 0, 0, 0); }
static i64 r_connect(int fd, const void *sa, u32 len) { return sc6(SYS_CONNECT, fd, (i64)sa, len, 0, 0, 0); }
static i64 r_getname(i64 nr, int fd, void *sa, u32 *len) { return sc6(nr, fd, (i64)sa, (i64)len, 0, 0, 0); }
static i64 r_sendto(int fd, const void *b, u64 n, i64 flags, const void *sa, u32 len)
{
    return sc6(SYS_SENDTO, fd, (i64)b, (i64)n, flags, (i64)sa, len);
}
static i64 r_read(int fd, void *b, u64 n) { return sc6(SYS_READ, fd, (i64)b, (i64)n, 0, 0, 0); }
static i64 r_write(int fd, const void *b, u64 n) { return sc6(SYS_WRITE, fd, (i64)b, (i64)n, 0, 0, 0); }
static i64 r_setsockopt(int fd, i64 lvl, i64 opt, const void *v, u32 len)
{
    return sc6(SYS_SETSOCKOPT, fd, lvl, opt, (i64)v, len, 0);
}
static i64 r_getsockopt(int fd, i64 lvl, i64 opt, void *v, u32 *len)
{
    return sc6(SYS_GETSOCKOPT, fd, lvl, opt, (i64)v, (i64)len, 0);
}
static i64 r_shutdown(int fd, i64 how) { return sc6(SYS_SHUTDOWN, fd, how, 0, 0, 0, 0); }
static i64 r_ioctl(int fd, u64 cmd, void *arg) { return sc6(SYS_IOCTL, fd, (i64)cmd, (i64)arg, 0, 0, 0); }
static i64 r_close(int fd) { return sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0); }

/* ppoll for at most ten seconds (a hang is a failure, not a stuck run). */
static i64 r_ppoll(pollfd_t *p, u64 n)
{
    timespec_t ts = {10, 0};
    return sc6(SYS_PPOLL, (i64)p, (i64)n, (i64)&ts, 0, 8, 0);
}

static void nap_ms(i64 ms)
{
    timespec_t ts = {0, ms * 1000000};
    sc6(SYS_NANOSLEEP, (i64)&ts, 0, 0, 0, 0, 0);
}

static int memeq(const void *a, const void *b, u64 n)
{
    const u8 *x = a, *y = b;
    for (u64 i = 0; i < n; i++)
        if (x[i] != y[i])
            return 0;
    return 1;
}

static int be16(const u8 *p) { return p[0] << 8 | p[1]; }

static int port_of(const char *s)
{
    int v = 0;
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (*s++ - '0');
    return v;
}

/* A sockaddr_in (16 bytes) for ip:port. */
static void mk_sa4(u8 *sa, int port, const u8 *ip)
{
    for (int i = 0; i < 16; i++)
        sa[i] = 0;
    sa[0] = AF_INET;
    sa[2] = (u8)(port >> 8);
    sa[3] = (u8)port;
    for (int i = 0; i < 4; i++)
        sa[4 + i] = ip[i];
}

/* The bulk pattern: byte i of the stream. */
static u8 pattern(u64 i) { return (u8)((i * 2654435761ull) >> 13); }

int main(int argc, char **argv)
{
    if (argc < 3) {
        put("usage: inet PORT on|off CLOSEDPORT\n");
        return 2;
    }
    if (argv[2][0] == 'o' && argv[2][1] == 'f') {
        i64 fd = r_socket(AF_INET, SOCK_STREAM, 0);
        put("off: socket AF_INET ");
        if (fd < 0) {
            put("errno ");
            putd(-fd);
        } else {
            put("created (unexpected)");
        }
        put("\n");
        return 0;
    }

    int port = port_of(argv[1]);
    int closed = port_of(argv[3]);
    u8 sa[28], nm[28], pn[28];
    u32 nl, pl;
    i64 rc;

    /* 1 to 6: a blocking connection, the peer address, the local address, and an echo of "hello". */
    int fd = (int)r_socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        put("on: socket failed, errno ");
        putd(-fd);
        put("\n");
        return 1;
    }
    put("on: socket ok\n");
    nl = 28;
    r_getname(SYS_GETSOCKNAME, fd, nm, &nl);
    put(be16(nm + 2) == 0 ? "getsockname before connect: port 0\n" : "getsockname before connect: port nonzero\n");

    mk_sa4(sa, port, HOST_IP);
    rc = r_connect(fd, sa, 16);
    put("connect blocking 10.0.2.2: ");
    putd(rc);
    put("\n");
    if (rc != 0)
        return 1;

    pl = 28;
    r_getname(SYS_GETPEERNAME, fd, pn, &pl);
    put(pl == 16 && memeq(pn, sa, 16) ? "getpeername: matches the connect address\n"
                                      : "getpeername: does not match\n");
    nl = 28;
    r_getname(SYS_GETSOCKNAME, fd, nm, &nl);
    put(nl == 16 && memeq(nm + 4, DEVICE_IP, 4) && be16(nm + 2) != 0 ? "getsockname: 10.0.2.15, port nonzero\n"
                                                                     : "getsockname: unexpected\n");

    const char hello[] = "hello\n";
    char rb[16];
    int got = 0;
    i64 w = r_write(fd, hello, 6);
    while (got < 6) {
        i64 r = r_read(fd, rb + got, (u64)(6 - got));
        if (r <= 0)
            break;
        got += (int)r;
    }
    put(w == 6 && got == 6 && memeq(rb, hello, 6) ? "echo hello: ok\n" : "echo hello: wrong\n");

    /* 7 and 8: a nonblocking connection (the bulk socket), EINPROGRESS, then POLLOUT and SO_ERROR. */
    int xf = (int)r_socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    rc = r_connect(xf, sa, 16);
    if (rc == -E_EINPROGRESS) {
        put("nonblocking connect: EINPROGRESS\n");
    } else {
        put("nonblocking connect: returned ");
        putd(rc);
        put("\n");
    }
    pollfd_t p = {xf, POLLOUT, 0};
    r_ppoll(&p, 1);
    u32 el = 4;
    i64 err = 0;
    r_getsockopt(xf, SOL_SOCKET, SO_ERROR, &err, &el);
    put("nonblocking connect: ");
    if (p.revents & POLLOUT)
        put("POLLOUT, ");
    put("SO_ERROR ");
    putd(err);
    put("\n");

    /* 9: 4 MiB each way on the bulk socket, interleaved with poll, checked by FNV-1a of each direction. */
    static u8 chunk[65536], rbuf[65536];
    u64 hs = FNV_BASIS, hr = FNV_BASIS, sent = 0, recvd = 0;
    int ok = 1;
    while (recvd < BULK && ok) {
        pollfd_t q = {xf, (short)(POLLIN | (sent < BULK ? POLLOUT : 0)), 0};
        if (r_ppoll(&q, 1) <= 0) {
            ok = 0;
            break;
        }
        if ((q.revents & POLLOUT) && sent < BULK) {
            u64 n = BULK - sent;
            if (n > sizeof chunk)
                n = sizeof chunk;
            for (u64 i = 0; i < n; i++)
                chunk[i] = pattern(sent + i);
            i64 wr = r_write(xf, chunk, n);
            if (wr > 0) {
                for (i64 i = 0; i < wr; i++)
                    hs = (hs ^ chunk[i]) * FNV_PRIME;
                sent += (u64)wr;
            } else if (wr != -11) { /* EAGAIN: poll again */
                ok = 0;
                break;
            }
        }
        if (q.revents & POLLIN) {
            i64 rd = r_read(xf, rbuf, sizeof rbuf);
            if (rd > 0) {
                for (i64 i = 0; i < rd; i++)
                    hr = (hr ^ rbuf[i]) * FNV_PRIME;
                recvd += (u64)rd;
            } else if (rd != -11) {
                ok = 0;
                break;
            }
        }
        if (q.revents & POLLERR) {
            ok = 0;
            break;
        }
    }
    put("4 MiB echo: sent fnv ");
    putx(hs);
    put(", received fnv ");
    putx(hr);
    put(ok && sent == BULK && recvd == BULK && hs == hr ? ", match\n" : ", MISMATCH\n");
    r_close(xf);

    /* 10: FIONREAD, once the echo of ten bytes has arrived on the first connection. */
    r_write(fd, "0123456789", 10);
    u32 avail = 0;
    for (int spins = 0;; spins++) {
        r_ioctl(fd, FIONREAD, &avail);
        if (avail >= 10 || spins > 500)
            break;
        nap_ms(10);
    }
    put("FIONREAD: ");
    putd(avail);
    put("\n");
    char drain[16];
    int dg = 0;
    while (dg < 10) {
        i64 r = r_read(fd, drain + dg, (u64)(10 - dg));
        if (r <= 0)
            break;
        dg += (int)r;
    }

    /* 11: shutdown(SHUT_WR): the echo server ends its side, and the read sees end of stream. */
    r_shutdown(fd, SHUT_WR);
    i64 total = 0;
    int eof = 0;
    char z[64];
    for (;;) {
        i64 r = r_read(fd, z, sizeof z);
        if (r == 0) {
            eof = 1;
            break;
        }
        if (r < 0)
            break;
        total += r;
    }
    put(eof ? "shutdown WR: end of stream, " : "shutdown WR: read failed, ");
    putd(total);
    put(" bytes\n");

    /* 12: a nonblocking connect to a closed port fails in the background: POLLOUT, SO_ERROR ECONNREFUSED. */
    int cf = (int)r_socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    mk_sa4(sa, closed, HOST_IP);
    rc = r_connect(cf, sa, 16);
    pollfd_t cp = {cf, POLLOUT, 0};
    r_ppoll(&cp, 1);
    err = 0;
    el = 4;
    r_getsockopt(cf, SOL_SOCKET, SO_ERROR, &err, &el);
    put("closed port nonblocking: ");
    if (rc == -E_EINPROGRESS)
        put("EINPROGRESS, ");
    else
        put("connect returned ");
    if (cp.revents & POLLOUT)
        put("POLLOUT, ");
    put("SO_ERROR ");
    putd(err);
    put("\n");
    r_close(cf);

    /* 13: a blocking connect to the closed port is refused. */
    int bf = (int)r_socket(AF_INET, SOCK_STREAM, 0);
    rc = r_connect(bf, sa, 16);
    put("closed port blocking: errno ");
    putd(-rc);
    put("\n");
    r_close(bf);

    /* 14: loopback is refused (in-guest loopback is a later item). */
    int lf = (int)r_socket(AF_INET, SOCK_STREAM, 0);
    mk_sa4(sa, port, LOOP_IP);
    rc = r_connect(lf, sa, 16);
    put("loopback 127.0.0.1: errno ");
    putd(-rc);
    put("\n");
    r_close(lf);

    /* 15: options that are stored and read back, and the socket's type and domain. */
    i64 one = 1, val = 0;
    u32 vl = 4;
    r_setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, 4);
    r_getsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &val, &vl);
    put("TCP_NODELAY ");
    putd(val);
    put("\n");
    val = 0;
    vl = 4;
    r_getsockopt(fd, SOL_SOCKET, SO_TYPE, &val, &vl);
    put("SO_TYPE ");
    putd(val);
    put("\n");
    val = 0;
    vl = 4;
    r_getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &val, &vl);
    put("SO_DOMAIN ");
    putd(val);
    put("\n");

    /* 16: a UDP socket can be made, and a send on it fails (no UDP in N1). */
    int uf = (int)r_socket(AF_INET, SOCK_DGRAM, 0);
    mk_sa4(sa, 53, DNS_IP);
    rc = r_sendto(uf, "x", 1, 0, sa, 16);
    put("udp sendto 8.8.8.8:53: ");
    if (rc < 0) {
        put("errno ");
        putd(-rc);
    } else {
        put("sent ");
        putd(rc);
    }
    put("\n");
    r_close(uf);

    /* 17: the echo server has closed (after our shutdown and its end of stream): a write fails with EPIPE, and with
     * MSG_NOSIGNAL it raises no signal. */
    int pf = (int)r_socket(AF_INET, SOCK_STREAM, 0);
    mk_sa4(sa, port, HOST_IP);
    rc = r_connect(pf, sa, 16);
    r_shutdown(pf, SHUT_WR);
    for (;;) {
        i64 r = r_read(pf, z, sizeof z);
        if (r <= 0)
            break;
    }
    i64 sr = 0;
    for (int tries = 0; tries < 100; tries++) {
        sr = r_sendto(pf, "x", 1, MSG_NOSIGNAL, 0, 0);
        if (sr < 0)
            break;
    }
    put("write after close: ");
    if (sr == -E_EPIPE)
        put("EPIPE\n");
    else if (sr == -E_ECONNRESET)
        put("ECONNRESET\n");
    else {
        put("unexpected ");
        putd(sr);
        put("\n");
    }
    r_close(pf);
    r_close(fd);
    return rc == 0 ? 0 : 1;
}
