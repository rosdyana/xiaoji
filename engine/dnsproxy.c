/* The DNS proxy (dnsproxy.h, docs/network.md "DNS"): the /dev/socket/dnsproxyd endpoint.
 *
 * Wire formats, from the AOSP reference (read-only, not copied): the server is system/netd/server/DnsProxyListener.cpp
 * and FrameworkListener.cpp, the clients are bionic's libc/dns/net/getaddrinfo.c and gethnamaddr.c, and netd's
 * NetdClient.cpp (resnsend). A request is one line of space-separated words, ended by NUL. A reply is:
 *   getaddrinfo, gethostbyname, gethostbyaddr: "222\0" then the records (below); a failure is "401\0", BE32 length,
 *     the data (getaddrinfo: the EAI_* value as a native int32; gethostby*: no data, length 0).
 *   resnsend: no code. BE32 rcode and BE32 answer length, then the answer bytes; a failure is a bare BE32 -errno.
 *   argument errors: "501 Invalid number of arguments to CMD: N\0"; an unknown command: "500 Command not recognized\0".
 * A getaddrinfo record: BE32 1, BE32 flags, family, socktype, protocol, BE32 addrlen + sockaddr, BE32 canonlen
 * + canonname (0 for none); BE32 0 ends the list. A hostent: BE32 name length + name (NUL included), each alias
 * the same, BE32 0, BE32 addrtype, BE32 h_length, each address as BE32 16 + 16 bytes (the server always sends
 * 16), BE32 0.
 *
 * The network is off: the endpoint is not served (sock.c), so nothing here runs. */
#include "dnsproxy.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "linux.h"

/* Linux values, as the guest passes them. */
#define AF_INET_V 2
#define AF_INET6_V 10
#define SOCK_STREAM_V 1
#define SOCK_DGRAM_V 2
#define IPPROTO_TCP_V 6
#define IPPROTO_UDP_V 17
#define AI_CANONNAME_V 0x02
#define LE_ILSEQ 84 /* EILSEQ: a base64 query that does not decode (netd's resnsend: -EILSEQ) */

/* bionic's EAI_* (netdb.h, the order of the gai_strerror table in getaddrinfo.c). */
#define EAI_FAMILY_V 5
#define EAI_NODATA_V 7
#define EAI_NONAME_V 8
#define EAI_SERVICE_V 9
#define EAI_SOCKTYPE_V 10

/* The fake range: 198.18.0.0/15 (RFC 2544 benchmarking space, never a real destination here). Offsets 1 to 131070 are
 * the addresses 198.18.0.1 to 198.19.255.254; offset 0 and the top address are left out. */
#define FAKE_BASE 0xC6120000u
#define FAKE_MASK 0xFFFE0000u
#define FAKE_HOSTS 131070u

/* The name table: 4096 live names. A new name takes the next slot in order, so the slot it overwrites holds the oldest
 * name. Addresses cycle through the /15 by the same counter, so 4096 live names never share an address. */
#define NAME_SLOTS 4096
#define NAME_MAX 253 /* the longest name (dotted, no trailing dot) that a query may carry */

/* The request is FrameworkListener's CMD_BUF_SIZE; a reply is well under OUT_MAX (the longest is a hostent or a
 * getaddrinfo answer of two records). */
#define REQ_MAX 4096
#define OUT_MAX 2048
#define MAX_ARGS 12 /* FrameworkListener::CMD_ARGS_MAX */
#define DNS_MSG_MAX 3072 /* a decoded query: a 4095-byte request decodes to less */

typedef struct {
    uint32_t ip; /* 0 for a free slot */
    char name[NAME_MAX + 1];
} slot_t;

static slot_t slots[NAME_SLOTS];
static uint64_t allocs; /* names handed out so far: the slot is allocs % NAME_SLOTS, the offset allocs % FAKE_HOSTS */

typedef struct {
    char req[REQ_MAX];
    size_t req_len;
    int done;     /* the request is complete (its NUL came, or it was too long): further bytes are dropped */
    uint8_t out[OUT_MAX];
    size_t out_len, out_pos;
} conn_t;

/* One answer for a host: a literal, localhost, or the fake address of a name. */
typedef struct {
    int fam;                 /* AF_INET_V or AF_INET6_V */
    uint8_t ip[16];          /* 4 bytes for AF_INET_V */
    char name[NAME_MAX + 1]; /* the name as the table keeps it (lower case, no trailing dot), or the literal text */
} answer_t;

/* ---------- the name table ---------- */

/* The fake address of a name, allocated on first use. The name is already normalized. */
static uint32_t name_ip(const char *nm)
{
    for (size_t i = 0; i < NAME_SLOTS; i++)
        if (slots[i].ip && !strcmp(slots[i].name, nm))
            return slots[i].ip;
    uint64_t n = allocs++;
    slot_t *s = &slots[n % NAME_SLOTS];
    s->ip = FAKE_BASE + (uint32_t)(n % FAKE_HOSTS) + 1;
    memcpy(s->name, nm, strlen(nm) + 1);
    return s->ip;
}

int dnsproxy_fake(uint32_t ip)
{
    return (ip & FAKE_MASK) == FAKE_BASE;
}

const char *dnsproxy_name_for(uint32_t ip)
{
    if (!dnsproxy_fake(ip))
        return NULL;
    for (size_t i = 0; i < NAME_SLOTS; i++)
        if (slots[i].ip == ip)
            return slots[i].name;
    return NULL; /* never handed out, or evicted: the caller fails the connect instead of sending it out */
}

/* A name as the table keeps it: lower case, one trailing dot dropped. 0 when empty or longer than NAME_MAX bytes. */
static int norm_name(const char *in, char *out)
{
    size_t n = strlen(in);
    if (n > NAME_MAX)
        return 0;
    if (n && in[n - 1] == '.')
        n--;
    if (n == 0)
        return 0;
    for (size_t i = 0; i < n; i++)
        out[i] = in[i] >= 'A' && in[i] <= 'Z' ? (char)(in[i] + 32) : in[i];
    out[n] = 0;
    return 1;
}

/* ---------- resolving one host (the answer every command shares) ---------- */

/* A literal address answers itself (getaddrinfo's AI_NUMERICHOST semantics). localhost is 127.0.0.1, or ::1 for
 * AF_INET6. Any other name is IPv4 only: a fake address, or EAI_NODATA for AF_INET6. fam is 0 (any), AF_INET or
 * AF_INET6. Returns 0 or the EAI_* value. */
static int resolve(const char *host, int fam, answer_t *a)
{
    if (!host)
        return EAI_NONAME_V;
    struct in_addr v4;
    struct in6_addr v6;
    if (inet_pton(AF_INET, host, &v4) == 1) {
        if (fam == AF_INET6_V)
            return EAI_NODATA_V;
        a->fam = AF_INET_V;
        memcpy(a->ip, &v4, 4);
        memcpy(a->name, host, strlen(host) + 1);
        return 0;
    }
    if (inet_pton(AF_INET6, host, &v6) == 1) {
        if (fam == AF_INET_V)
            return EAI_NODATA_V;
        a->fam = AF_INET6_V;
        memcpy(a->ip, &v6, 16);
        memcpy(a->name, host, strlen(host) + 1);
        return 0;
    }
    char nm[NAME_MAX + 1];
    if (!norm_name(host, nm))
        return EAI_NONAME_V;
    memcpy(a->name, nm, strlen(nm) + 1);
    if (!strcmp(nm, "localhost")) {
        memset(a->ip, 0, sizeof a->ip);
        if (fam == AF_INET6_V) {
            a->fam = AF_INET6_V;
            a->ip[15] = 1;
        } else {
            a->fam = AF_INET_V;
            a->ip[0] = 127;
            a->ip[3] = 1;
        }
        return 0;
    }
    if (fam == AF_INET6_V)
        return EAI_NODATA_V;
    uint32_t ip = name_ip(nm);
    a->fam = AF_INET_V;
    memset(a->ip, 0, sizeof a->ip);
    a->ip[0] = (uint8_t)(ip >> 24);
    a->ip[1] = (uint8_t)(ip >> 16);
    a->ip[2] = (uint8_t)(ip >> 8);
    a->ip[3] = (uint8_t)ip;
    return 0;
}

static uint32_t ipv4_of(const answer_t *a)
{
    return (uint32_t)a->ip[0] << 24 | (uint32_t)a->ip[1] << 16 | (uint32_t)a->ip[2] << 8 | a->ip[3];
}

/* ---------- reply bytes ---------- */

static void put(conn_t *c, const void *b, size_t n)
{
    if (!n || c->out_len + n > OUT_MAX) /* nothing to add, or no reply is this long (a guard, not a path) */
        return;
    memcpy(c->out + c->out_len, b, n);
    c->out_len += n;
}

static void put_be32(conn_t *c, uint32_t v)
{
    uint8_t b[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    put(c, b, 4);
}

/* "222\0" (sendCode: three digits and NUL). */
static void put_code(conn_t *c, int code)
{
    char b[4];
    snprintf(b, sizeof b, "%03d", code);
    put(c, b, 4);
}

/* FrameworkListener's text reply: "CODE message\0" (sendMsg). */
static void reply_text(conn_t *c, int code, const char *msg)
{
    char b[384];
    snprintf(b, sizeof b, "%d %s", code, msg);
    put(c, b, strlen(b) + 1);
}

/* "401\0" and a binary reply: the length, then the data (sendBinaryMsg). */
static void fail_data(conn_t *c, const void *data, uint32_t len)
{
    put_code(c, 401);
    put_be32(c, len);
    put(c, data, len);
}

/* getaddrinfo's failure: the EAI_* value in the guest's byte order (the reference sends the int as it is). */
static void fail_eai(conn_t *c, int rv)
{
    uint8_t b[4] = {(uint8_t)rv, (uint8_t)(rv >> 8), (uint8_t)(rv >> 16), (uint8_t)(rv >> 24)};
    fail_data(c, b, 4);
}

/* A host lookup's failure: no data. */
static void fail_empty(conn_t *c)
{
    fail_data(c, NULL, 0);
}

/* ---------- getaddrinfo <host> <service> <flags> <family> <socktype> <protocol> <netid> ---------- */

/* A service: a number, or one of the few names the guest asks for. NULL is port 0. 0 or EAI_SERVICE_V. */
static int service_port(const char *s, int *port)
{
    if (!s) {
        *port = 0;
        return 0;
    }
    if (s[0] >= '0' && s[0] <= '9') {
        long v = 0;
        for (const char *p = s; *p; p++) {
            if (*p < '0' || *p > '9')
                return EAI_SERVICE_V;
            v = v * 10 + (*p - '0');
            if (v > 65535)
                return EAI_SERVICE_V;
        }
        *port = (int)v;
        return 0;
    }
    if (!strcmp(s, "http"))
        *port = 80;
    else if (!strcmp(s, "https"))
        *port = 443;
    else if (!strcmp(s, "domain"))
        *port = 53;
    else
        return EAI_SERVICE_V;
    return 0;
}

/* A sockaddr in the guest's layout: sa_family in host (little-endian) order, the port in network order. */
static size_t sockaddr_of(const answer_t *a, int port, uint8_t *sa)
{
    memset(sa, 0, 28);
    sa[0] = (uint8_t)a->fam;
    sa[2] = (uint8_t)(port >> 8);
    sa[3] = (uint8_t)port;
    if (a->fam == AF_INET_V) {
        memcpy(sa + 4, a->ip, 4);
        return 16;
    }
    memcpy(sa + 8, a->ip, 16);
    return 28;
}

/* The argument-count failure of a command (CommandParameterError, 501). */
static void bad_argc(conn_t *c, const char *cmd, int argc)
{
    char m[96];
    snprintf(m, sizeof m, "Invalid number of arguments to %s: %d", cmd, argc);
    reply_text(c, 501, m);
}

/* Whether the record for kinds[k] is wanted: a wildcard (0) or the guest's own type and protocol. */
static int kind_wanted(int k, int type, int proto, const int kt[2][2])
{
    return (type == 0 || type == kt[k][0]) && (proto == 0 || proto == kt[k][1]);
}

static void cmd_getaddrinfo(conn_t *c, int argc, char **argv)
{
    if (argc != 8) {
        bad_argc(c, "getaddrinfo", argc);
        return;
    }
    const char *host = strcmp(argv[1], "^") ? argv[1] : NULL;
    const char *serv = strcmp(argv[2], "^") ? argv[2] : NULL;
    /* The client sends -1 for every hint when it has none (bionic getaddrinfo.c, android_getaddrinfo_proxy). */
    int flags = (int)strtol(argv[3], NULL, 10);
    int fam = (int)strtol(argv[4], NULL, 10);
    int type = (int)strtol(argv[5], NULL, 10);
    int proto = (int)strtol(argv[6], NULL, 10);
    if (flags < 0)
        flags = 0;
    if (fam < 0)
        fam = 0;
    if (type < 0)
        type = 0;
    if (proto < 0)
        proto = 0;

    answer_t a;
    memset(&a, 0, sizeof a);
    int rv = 0, port = 0;
    if (fam != 0 && fam != AF_INET_V && fam != AF_INET6_V)
        rv = EAI_FAMILY_V;
    else
        rv = resolve(host, fam, &a);
    if (!rv)
        rv = service_port(serv, &port);
    if (rv) {
        fail_eai(c, rv);
        return;
    }

    /* One record per socket type the resolver would make (the explore table of getaddrinfo.c: DGRAM/UDP, then
     * STREAM/TCP; no RAW for a wildcard type). A type or protocol the guest named selects only its record. */
    static const int kt[2][2] = {{SOCK_DGRAM_V, IPPROTO_UDP_V}, {SOCK_STREAM_V, IPPROTO_TCP_V}};
    if (!kind_wanted(0, type, proto, kt) && !kind_wanted(1, type, proto, kt)) {
        fail_eai(c, EAI_SOCKTYPE_V);
        return;
    }

    put_code(c, 222);
    int first = 1;
    for (int k = 0; k < 2; k++) {
        if (!kind_wanted(k, type, proto, kt))
            continue;
        uint8_t sa[28];
        size_t sl = sockaddr_of(&a, port, sa);
        put_be32(c, 1);
        put_be32(c, 0); /* ai_flags: none, as the resolver returns them */
        put_be32(c, (uint32_t)a.fam);
        put_be32(c, (uint32_t)kt[k][0]);
        put_be32(c, (uint32_t)kt[k][1]);
        put_be32(c, (uint32_t)sl);
        put(c, sa, sl);
        /* The canonical name goes on the first record only (AI_CANONNAME). */
        if (first && (flags & AI_CANONNAME_V) && host) {
            put_be32(c, (uint32_t)strlen(host) + 1);
            put(c, host, strlen(host) + 1);
        } else {
            put_be32(c, 0);
        }
        first = 0;
    }
    put_be32(c, 0);
}

/* ---------- gethostbyname <netid> <name> <af> ---------- */

/* A hostent in the reference's layout (sendhostent). The address is sent as 16 bytes, as the server does; h_length is
 * the address's own length. */
static void put_hostent(conn_t *c, const char *name, const answer_t *a)
{
    put_code(c, 222);
    put_be32(c, (uint32_t)strlen(name) + 1);
    put(c, name, strlen(name) + 1);
    put_be32(c, 0); /* no aliases */
    put_be32(c, (uint32_t)a->fam);
    put_be32(c, a->fam == AF_INET_V ? 4 : 16);
    uint8_t addr[16] = {0};
    memcpy(addr, a->ip, a->fam == AF_INET_V ? 4 : 16);
    put_be32(c, 16);
    put(c, addr, 16);
    put_be32(c, 0);
}

static void cmd_gethostbyname(conn_t *c, int argc, char **argv)
{
    if (argc != 4) {
        bad_argc(c, "gethostbyname", argc);
        return;
    }
    const char *name = strcmp(argv[2], "^") ? argv[2] : NULL;
    int af = (int)strtol(argv[3], NULL, 10);
    if (af < 0)
        af = 0;
    answer_t a;
    memset(&a, 0, sizeof a);
    if (af != 0 && af != AF_INET_V && af != AF_INET6_V) {
        fail_empty(c);
        return;
    }
    if (resolve(name, af, &a)) {
        fail_empty(c);
        return;
    }
    put_hostent(c, a.name, &a);
}

/* ---------- gethostbyaddr <addr> <addrlen> <af> <netid> ---------- */

/* The reverse of a fake address (its name) or of 127.0.0.1 (localhost). Other addresses have no name here. */
static void cmd_gethostbyaddr(conn_t *c, int argc, char **argv)
{
    if (argc != 5) {
        bad_argc(c, "gethostbyaddr", argc);
        return;
    }
    int af = (int)strtol(argv[3], NULL, 10);
    answer_t a;
    memset(&a, 0, sizeof a);
    struct in_addr v4;
    struct in6_addr v6;
    if (af == AF_INET6_V && inet_pton(AF_INET6, argv[1], &v6) == 1) {
        fail_empty(c); /* a valid IPv6 address: no reverse names here, so not found (401, as the reference) */
        return;
    }
    if (af != AF_INET_V || inet_pton(AF_INET, argv[1], &v4) != 1) { /* the reference's 400: inet_pton failed */
        char m[280];
        snprintf(m, sizeof m, "inet_pton(\"%.200s\") failed", argv[1]);
        reply_text(c, 400, m);
        return;
    }
    a.fam = AF_INET_V;
    memcpy(a.ip, &v4, 4);
    uint32_t ip = ipv4_of(&a);
    const char *name = ip == 0x7f000001u ? "localhost" : dnsproxy_name_for(ip);
    if (!name) {
        fail_empty(c);
        return;
    }
    put_hostent(c, name, &a);
}

/* ---------- resnsend <netid> <flags> <base64 query> ---------- */

static int b64_val(char ch)
{
    if (ch >= 'A' && ch <= 'Z')
        return ch - 'A';
    if (ch >= 'a' && ch <= 'z')
        return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9')
        return ch - '0' + 52;
    if (ch == '+')
        return 62;
    if (ch == '/')
        return 63;
    return -1;
}

/* Standard base64 (what NetdClient.cpp's b64_ntop writes). 0 for a bad character or a too-long result. */
static int b64_decode(const char *s, uint8_t *out, size_t cap, size_t *len)
{
    uint32_t acc = 0;
    int bits = 0, pad = 0;
    size_t n = 0;
    for (; *s; s++) {
        if (*s == '=') {
            pad = 1;
            continue;
        }
        int v = b64_val(*s);
        if (v < 0 || pad)
            return 0;
        acc = (acc << 6 | (uint32_t)v) & 0xffffff;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= cap)
                return 0;
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    *len = n;
    return 1;
}

static int all_digits(const char *s)
{
    if (!*s)
        return 0;
    for (; *s; s++)
        if (*s < '0' || *s > '9')
            return 0;
    return 1;
}

/* The first question of a query: its name (dotted, lower case), its type, and the offset just past it. 0 when
 * malformed. */
static int dns_question(const uint8_t *m, size_t n, char *name, int *qtype, size_t *qend)
{
    if (n < 12 || (m[4] << 8 | m[5]) == 0)
        return 0;
    size_t p = 12, len = 0;
    for (;;) {
        if (p >= n)
            return 0;
        uint8_t l = m[p];
        if (l == 0) {
            p++;
            break;
        }
        if (l & 0xc0 || l > 63 || p + 1 + l > n) /* a question's names are not compressed */
            return 0;
        if (len + (len ? 1 : 0) + l > NAME_MAX)
            return 0;
        if (len)
            name[len++] = '.';
        for (size_t i = 0; i < l; i++) {
            uint8_t ch = m[p + 1 + i];
            name[len++] = (char)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
        }
        p += 1 + l;
    }
    if (len == 0 || p + 4 > n)
        return 0;
    name[len] = 0;
    *qtype = m[p] << 8 | m[p + 1];
    *qend = p + 4;
    return 1;
}

static void cmd_resnsend(conn_t *c, int argc, char **argv)
{
    if (argc != 4 || !all_digits(argv[1]) || !all_digits(argv[2])) {
        put_be32(c, (uint32_t)-LE_INVAL);
        return;
    }
    uint8_t m[DNS_MSG_MAX];
    size_t mlen = 0;
    if (!b64_decode(argv[3], m, sizeof m, &mlen)) {
        put_be32(c, (uint32_t)-LE_ILSEQ);
        return;
    }
    char name[NAME_MAX + 1];
    int qtype = 0;
    size_t qend = 0;
    if (!dns_question(m, mlen, name, &qtype, &qend)) {
        put_be32(c, (uint32_t)-LE_INVAL);
        return;
    }
    answer_t a;
    memset(&a, 0, sizeof a);
    if (resolve(name, AF_INET_V, &a)) {
        put_be32(c, (uint32_t)-LE_INVAL);
        return;
    }

    /* The answer: the query's id and question, QR set, RA set, and one A record (TTL 60) for an A question. An AAAA
     * question, and any other type, has NOERROR and no records (IPv4 only, docs/network.md). */
    int has_a = qtype == 1;
    uint8_t r[512];
    size_t rl = 0;
    r[rl++] = m[0];
    r[rl++] = m[1];
    r[rl++] = (uint8_t)(0x80 | (m[2] & 0x79)); /* QR, and the query's opcode and RD */
    r[rl++] = 0x80;                             /* RA, NOERROR */
    r[rl++] = 0;
    r[rl++] = 1; /* QDCOUNT */
    r[rl++] = 0;
    r[rl++] = (uint8_t)has_a;
    r[rl++] = 0;
    r[rl++] = 0;
    r[rl++] = 0;
    r[rl++] = 0;
    memcpy(r + rl, m + 12, qend - 12);
    rl += qend - 12;
    if (has_a) {
        static const uint8_t rr[10] = {0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 60}; /* name ptr, A, IN, TTL 60 */
        memcpy(r + rl, rr, sizeof rr);
        rl += sizeof rr;
        r[rl++] = 0;
        r[rl++] = 4;
        memcpy(r + rl, a.ip, 4);
        rl += 4;
    }
    put_be32(c, 0); /* rcode */
    put_be32(c, (uint32_t)rl);
    put(c, r, rl);
}

/* ---------- the request ---------- */

static void run(conn_t *c)
{
    char *argv[MAX_ARGS];
    int argc = 0;
    char *p = c->req;
    argv[argc++] = p;
    for (char *q = p; *q; q++) {
        if (*q != ' ')
            continue;
        *q = 0;
        if (argc == MAX_ARGS) { /* FrameworkListener: "Command too long" */
            reply_text(c, 500, "Command too long");
            return;
        }
        argv[argc++] = q + 1;
    }
    if (!strcmp(argv[0], "getaddrinfo"))
        cmd_getaddrinfo(c, argc, argv);
    else if (!strcmp(argv[0], "gethostbyname"))
        cmd_gethostbyname(c, argc, argv);
    else if (!strcmp(argv[0], "gethostbyaddr"))
        cmd_gethostbyaddr(c, argc, argv);
    else if (!strcmp(argv[0], "resnsend"))
        cmd_resnsend(c, argc, argv);
    else
        reply_text(c, 500, "Command not recognized");
}

/* ---------- the endpoint (sock_ops) ---------- */

static void *dp_connect(void)
{
    return calloc(1, sizeof(conn_t));
}

/* Consumes every byte the client sends. The request is run at its NUL, and its reply is queued for read. */
static int64_t dp_write(void *p, const uint8_t *buf, size_t n)
{
    conn_t *c = p;
    for (size_t i = 0; i < n && !c->done; i++) {
        if (buf[i] == 0) {
            c->req[c->req_len] = 0;
            c->done = 1;
            run(c);
            break;
        }
        if (c->req_len + 1 >= REQ_MAX) { /* FrameworkListener: "Command too large for buffer" */
            c->done = 1;
            reply_text(c, 500, "Command too large for buffer");
            break;
        }
        c->req[c->req_len++] = (char)buf[i];
    }
    return (int64_t)n;
}

/* Returns queued reply bytes; 0 when none are left (bionic reads to the end of the reply, then closes). */
static int64_t dp_read(void *p, uint8_t *buf, size_t n)
{
    conn_t *c = p;
    size_t k = c->out_len - c->out_pos;
    if (k > n)
        k = n;
    memcpy(buf, c->out + c->out_pos, k);
    c->out_pos += k;
    return (int64_t)k;
}

static void dp_close(void *p)
{
    free(p);
}

static const sock_ops dp_table = {dp_connect, dp_write, dp_read, dp_close};

const sock_ops *dnsproxy_ops(void)
{
    return &dp_table;
}
