/* The DNS proxy (N1b, docs/network.md "DNS"): one program, output compared with tests/expect/dnsproxy-on.out (argv
 * "on") or tests/expect/dnsproxy-off.out (argv "off"). argv[1] is "on" or "off", argv[2] is the port of the host echo
 * server (tools/echo-server.py), which the "on" run reaches through the fake address of example.com.
 *
 * It speaks the dnsproxyd protocol as bionic and netd's clients do (AOSP: DnsProxyListener.cpp, getaddrinfo.c,
 * gethnamaddr.c, NetdClient.cpp): one connection per query, the request NUL-terminated, the reply read to its end.
 *
 * "off": the connect to /dev/socket/dnsproxyd fails with the errno it always has (ENOENT).
 * "on": the answers, the names' fake addresses (the first name of the run is 198.18.0.1), resnsend, and a connect to a
 * fake address opened through XIAOJI_NET_MAP (example.com:127.0.0.1), and one that no name has (ENETUNREACH).
 * Nothing printed depends on a port, an fd number or a time. */
#include "sys.h"

#define SYS_CLOSE 57
#define SYS_READ 63
#define SYS_SOCKET 198
#define SYS_CONNECT 203
#define SYS_SHUTDOWN 210

#define AF_UNIX 1
#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_CLOEXEC 02000000
#define SHUT_WR 1
#define E_ENOENT 2
#define E_ENETUNREACH 101

#define REQ_MAX 1024
#define REPLY_MAX 2048

static i64 r_socket(i64 d, i64 t, i64 p) { return sc6(SYS_SOCKET, d, t, p, 0, 0, 0); }
static i64 r_connect(int fd, const void *sa, u32 len) { return sc6(SYS_CONNECT, fd, (i64)sa, len, 0, 0, 0); }
static i64 r_read(int fd, void *b, u64 n) { return sc6(SYS_READ, fd, (i64)b, (i64)n, 0, 0, 0); }
static i64 r_write(int fd, const void *b, u64 n) { return sc6(SYS_WRITE, fd, (i64)b, (i64)n, 0, 0, 0); }
static i64 r_shutdown(int fd, i64 how) { return sc6(SYS_SHUTDOWN, fd, how, 0, 0, 0, 0); }
static i64 r_close(int fd) { return sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0); }

static int memeq(const void *a, const void *b, u64 n)
{
    const u8 *x = a, *y = b;
    for (u64 i = 0; i < n; i++)
        if (x[i] != y[i])
            return 0;
    return 1;
}

static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

static void put_ip(const u8 *ip)
{
    for (int i = 0; i < 4; i++) {
        putu(ip[i]);
        if (i < 3)
            put(".");
    }
}

static void put_str(const u8 *s, u32 n)
{
    for (u32 i = 0; i < n && s[i]; i++) {
        char c[2] = {(char)s[i], 0};
        put(c);
    }
}

/* A sockaddr_un for the dnsproxyd path (the length bionic passes: family, path and its NUL). */
static u32 proxy_addr(u8 *sa)
{
    static const char path[] = "/dev/socket/dnsproxyd";
    memset(sa, 0, 110);
    sa[0] = AF_UNIX;
    memcpy(sa + 2, path, sizeof path);
    return 2 + sizeof path;
}

/* One query: connect, send the request with its NUL, read the reply to its end, close. Returns the reply length, or
 * the negative errno of the connect. */
static i64 query(const char *req, u8 *reply, u64 cap)
{
    u8 sa[110];
    int fd = (int)r_socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    i64 rc = r_connect(fd, sa, proxy_addr(sa));
    if (rc < 0) {
        r_close(fd);
        return rc;
    }
    u64 n = strlen(req);
    r_write(fd, req, n + 1);
    /* netd's resnsend does shutdown(SHUT_WR) after its request (NetdClient.cpp); the reply stays readable. The
     * endpoint refuses shutdown (ENOTCONN, sock.c), which the client ignores too. */
    r_shutdown(fd, SHUT_WR);
    u64 got = 0;
    for (;;) {
        i64 r = r_read(fd, reply + got, cap - got);
        if (r <= 0)
            break;
        got += (u64)r;
    }
    r_close(fd);
    return (i64)got;
}

/* A getaddrinfo reply: the code, then the records. */
static void show_addrinfo(const char *what, const u8 *r, u64 n)
{
    put("getaddrinfo ");
    put(what);
    put(": ");
    if (n >= 12 && r[0] == '4' && r[1] == '0' && r[2] == '1') {
        /* A failure: "401", BE32 length 4, the EAI_* value as the server's native int32 (little-endian). */
        put("code 401 eai ");
        putd((i32)(r[8] | r[9] << 8 | r[10] << 16 | (u32)r[11] << 24));
        put("\n");
        return;
    }
    if (n < 4 || r[0] != '2' || r[1] != '2' || r[2] != '2') {
        put("code other\n");
        return;
    }
    put("code 222\n");
    u64 p = 4;
    int k = 0;
    while (p + 4 <= n) {
        if (be32(r + p) == 0)
            break;
        p += 4;
        u32 flags = be32(r + p), fam = be32(r + p + 4), type = be32(r + p + 8), proto = be32(r + p + 12);
        u32 alen = be32(r + p + 16);
        p += 20;
        const u8 *sa = r + p;
        p += alen;
        u32 clen = be32(r + p);
        p += 4;
        const u8 *canon = r + p;
        p += clen;
        put("  record ");
        putu(k++);
        put(" flags ");
        putu(flags);
        put(" family ");
        putu(fam);
        put(" socktype ");
        putu(type);
        put(" protocol ");
        putu(proto);
        put(" addr ");
        put_ip(sa + 4);
        put(" port ");
        putu((u32)sa[2] << 8 | sa[3]);
        put(" canon ");
        if (clen)
            put_str(canon, clen);
        else
            put("none");
        put("\n");
    }
}

/* A hostent reply (gethostbyname): "222", the name, the aliases (none), the address type and length, the address. */
static void show_hostent(const char *what, const u8 *r, u64 n)
{
    put("gethostbyname ");
    put(what);
    put(": ");
    if (n < 4 || r[0] != '2' || r[1] != '2' || r[2] != '2') {
        put("no hostent\n");
        return;
    }
    u64 p = 4;
    u32 nl = be32(r + p);
    p += 4;
    put("name ");
    put_str(r + p, nl);
    p += nl;
    u32 aliases = be32(r + p);
    p += 4;
    u32 addrtype = be32(r + p);
    u32 hlen = be32(r + p + 4);
    p += 8;
    u32 alen = be32(r + p);
    p += 4;
    put(" aliases ");
    putu(aliases);
    put(" addrtype ");
    putu(addrtype);
    put(" length ");
    putu(hlen);
    put(" addr-bytes ");
    putu(alen);
    put(" addr ");
    put_ip(r + p);
    put("\n");
}

/* The DNS query (RFC 1035, what res_mkquery writes) for a name and type: one question, RD set. */
static u64 build_query(u8 *m, const char *name, int qtype)
{
    m[0] = 0x12;
    m[1] = 0x34;
    m[2] = 0x01;
    m[3] = 0;
    m[4] = 0;
    m[5] = 1;
    for (int i = 6; i < 12; i++)
        m[i] = 0;
    u64 p = 12, i = 0;
    while (name[i]) {
        u64 start = i;
        while (name[i] && name[i] != '.')
            i++;
        m[p++] = (u8)(i - start);
        for (u64 j = start; j < i; j++)
            m[p++] = (u8)name[j];
        if (name[i] == '.')
            i++;
    }
    m[p++] = 0;
    m[p++] = (u8)(qtype >> 8);
    m[p++] = (u8)qtype;
    m[p++] = 0;
    m[p++] = 1;
    return p;
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* Standard base64 with padding (NetdClient.cpp's b64_ntop). Returns the length written, NUL not counted. */
static u64 b64_encode(const u8 *in, u64 n, char *out)
{
    u64 o = 0;
    for (u64 i = 0; i < n; i += 3) {
        u32 v = (u32)in[i] << 16;
        int have = 1;
        if (i + 1 < n) {
            v |= (u32)in[i + 1] << 8;
            have++;
        }
        if (i + 2 < n) {
            v |= in[i + 2];
            have++;
        }
        out[o++] = B64[v >> 18 & 63];
        out[o++] = B64[v >> 12 & 63];
        out[o++] = have > 1 ? B64[v >> 6 & 63] : '=';
        out[o++] = have > 2 ? B64[v & 63] : '=';
    }
    out[o] = 0;
    return o;
}

/* resnsend's reply: BE32 rcode, BE32 length, the answer. */
static void show_resnsend(const char *what, const u8 *r, u64 n)
{
    put("resnsend ");
    put(what);
    put(": ");
    if (n < 8) {
        put("no reply\n");
        return;
    }
    u32 rc = be32(r);
    u32 al = be32(r + 4);
    if ((i32)rc < 0) {
        put("errno ");
        putd((i32)rc);
        put("\n");
        return;
    }
    const u8 *a = r + 8;
    put("rcode ");
    putu(rc);
    put(", answers ");
    putu(a[6] << 8 | a[7]);
    if ((a[6] << 8 | a[7]) == 1 && al >= 4) {
        put(", address ");
        put_ip(a + al - 4);
    }
    put("\n");
}

/* An inet stream to an address through the fake range: connect, echo "dns\n", print what came back. */
static void echo_fake(const char *what, const u8 *ip, int port)
{
    u8 sa[16] = {0};
    sa[0] = AF_INET;
    sa[2] = (u8)(port >> 8);
    sa[3] = (u8)port;
    memcpy(sa + 4, ip, 4);
    int fd = (int)r_socket(AF_INET, SOCK_STREAM, 0);
    i64 rc = r_connect(fd, sa, 16);
    put("connect ");
    put(what);
    put(": ");
    if (rc < 0) {
        put("errno ");
        putd(-rc);
        put("\n");
        r_close(fd);
        return;
    }
    r_write(fd, "dns\n", 4);
    r_shutdown(fd, SHUT_WR);
    u8 buf[16];
    u64 got = 0;
    while (got < 4) {
        i64 r = r_read(fd, buf + got, sizeof buf - got);
        if (r <= 0)
            break;
        got += (u64)r;
    }
    if (got == 4 && memeq(buf, "dns\n", 4))
        put("echo dns: ok\n");
    else
        put("echo dns: mismatch\n");
    r_close(fd);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        put("usage: dnsproxy on|off PORT\n");
        return 2;
    }
    static u8 reply[REPLY_MAX];
    static u8 req[REQ_MAX];
    static char b64[REQ_MAX];

    if (argv[1][0] == 'o' && argv[1][1] == 'f') { /* "off" */
        u8 sa[110];
        int fd = (int)r_socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        i64 rc = r_connect(fd, sa, proxy_addr(sa));
        put("connect dnsproxyd off: ");
        if (rc == -E_ENOENT) {
            put("ENOENT\n");
        } else {
            put("unexpected ");
            putd(rc);
            put("\n");
        }
        r_close(fd);
        return rc == -E_ENOENT ? 0 : 1;
    }

    /* 1: the first name of the run gets the first fake address. */
    i64 n = query("getaddrinfo example.com ^ 0 2 1 6 0", reply, sizeof reply);
    show_addrinfo("example.com", reply, (u64)n);
    /* 2: the same name again has the same address; a second name the next one. */
    n = query("getaddrinfo example.com ^ 0 2 1 6 0", reply, sizeof reply);
    show_addrinfo("example.com again", reply, (u64)n);
    n = query("getaddrinfo other.test ^ 0 2 1 6 0", reply, sizeof reply);
    show_addrinfo("other.test", reply, (u64)n);
    /* 3: case and a trailing dot are the same name. */
    n = query("getaddrinfo EXAMPLE.com. ^ 0 2 1 6 0", reply, sizeof reply);
    show_addrinfo("EXAMPLE.com.", reply, (u64)n);
    /* 4: numeric hosts answer themselves; localhost is loopback. */
    n = query("getaddrinfo 1.2.3.4 443 0 2 1 6 0", reply, sizeof reply);
    show_addrinfo("1.2.3.4 443", reply, (u64)n);
    n = query("getaddrinfo localhost ^ 0 2 1 6 0", reply, sizeof reply);
    show_addrinfo("localhost", reply, (u64)n);
    /* 5: AF_INET6 for a name has no data; an unknown service is EAI_SERVICE; an unknown command is refused. */
    n = query("getaddrinfo example.com ^ 0 10 1 6 0", reply, sizeof reply);
    show_addrinfo("example.com AF_INET6", reply, (u64)n);
    n = query("getaddrinfo example.com ftp 0 2 1 6 0", reply, sizeof reply);
    show_addrinfo("example.com ftp", reply, (u64)n);
    /* 6: gethostbyname. */
    n = query("gethostbyname 0 example.com 2", reply, sizeof reply);
    show_hostent("example.com", reply, (u64)n);
    n = query("frobnicate", reply, sizeof reply);
    put("frobnicate: ");
    for (i64 i = 0; i < n; i++) {
        if (reply[i] == 0)
            put("\\0");
        else {
            char c[2] = {(char)reply[i], 0};
            put(c);
        }
    }
    put("\n");

    /* 7: resnsend, with a hand-built query: an A question gets one answer, AAAA gets none. */
    u64 ml = build_query(req, "example.com", 1);
    b64_encode(req, ml, b64);
    char cmd[REQ_MAX + 32];
    u64 k = 0;
    const char *head = "resnsend 0 0 ";
    for (; head[k]; k++)
        cmd[k] = head[k];
    u64 bl = strlen(b64);
    for (u64 j = 0; j < bl; j++)
        cmd[k + j] = b64[j];
    cmd[k + bl] = 0;
    n = query(cmd, reply, sizeof reply);
    show_resnsend("A example.com", reply, (u64)n);
    ml = build_query(req, "example.com", 28);
    b64_encode(req, ml, b64);
    k = 0;
    for (; head[k]; k++)
        cmd[k] = head[k];
    bl = strlen(b64);
    for (u64 j = 0; j < bl; j++)
        cmd[k + j] = b64[j];
    cmd[k + bl] = 0;
    n = query(cmd, reply, sizeof reply);
    show_resnsend("AAAA example.com", reply, (u64)n);

    /* 8: a connect to the fake address of example.com, opened as 127.0.0.1 by XIAOJI_NET_MAP (the echo server).
     * 198.18.255.200 is never handed out: ENETUNREACH, and nothing is sent. */
    int port = 0;
    for (const char *p = argv[2]; *p >= '0' && *p <= '9'; p++)
        port = port * 10 + (*p - '0');
    const u8 fake_ip[4] = {198, 18, 0, 1};
    const u8 never_ip[4] = {198, 18, 255, 200};
    echo_fake("198.18.0.1 example.com", fake_ip, port);
    echo_fake("198.18.255.200", never_ip, port);
    return 0;
}
