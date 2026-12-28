/* Inet sockets: AF_INET and AF_INET6 sockets, carried by the network backend (netback.h). docs/network.md, "Sockets".
 *
 * The network switch (--net host, XIAOJI_NET=host) is here too: with it off, socket(AF_INET) is EAFNOSUPPORT and nothing
 * below is reached. Under emscripten the network is always off (N1c adds the wasm backend).
 *
 * The calls below work on host buffers and never park. A call that must wait returns INET_WAIT: the syscall layer
 * (sockcall.c) parks the thread on the socket (sock_block, keyed by the socket) and reruns the call from its start.
 * A call changes nothing before it returns INET_WAIT, so the rerun is safe. */
#ifndef XIAOJI_INET_H
#define XIAOJI_INET_H

#include <stddef.h>
#include <stdint.h>

typedef struct inet inet_t;

/* The "must wait" result: not an errno, so it cannot be confused with one. */
#define INET_WAIT (-1000)

/* The network switch. net_set is called once at start (main.c); net_on is 0 under emscripten. */
void net_set(int on);
int net_on(void);

/* A new socket. family is 2 or 10, type 1 (stream) or 2 (datagram), proto the IPPROTO_* the guest gave (0 or the
 * protocol's number). Its reference count is 1: the description owns it. */
inet_t *inet_new(int family, int type, int proto);
void inet_ref(inet_t *s);
void inet_unref(inet_t *s);

int inet_family(const inet_t *s);
int inet_is_dgram(const inet_t *s);
int inet_proto(const inet_t *s);
int inet_connected(const inet_t *s);

/* connect. Returns 0, -LE_*, or INET_WAIT (a blocking connect that is in progress). nonblock: the call never waits. */
int inet_connect(inet_t *s, const uint8_t *sa, size_t len, int nonblock);
/* bind: accepts port 0 with the any address or the device's address (10.0.2.15), nothing else. */
int inet_bind(inet_t *s, const uint8_t *sa, size_t len);
int inet_shutdown(inet_t *s, int how);
/* The local (peer = 0) or peer (peer = 1) address, as a sockaddr of the socket's family. Writes at most cap bytes and
 * returns the full length. */
size_t inet_name(const inet_t *s, int peer, uint8_t *sa, size_t cap);

/* Receive: copies up to n bytes into buf (host memory) without consuming them, and returns the count (0 at end of
 * stream), -LE_*, or INET_WAIT. The caller copies buf to the guest, then calls inet_consume (unless MSG_PEEK) with the
 * count it copied. Flags are the Linux MSG_* values (MSG_PEEK 0x2, MSG_WAITALL 0x100). */
int64_t inet_recv(inet_t *s, uint8_t *buf, size_t n, int flags);
void inet_consume(inet_t *s, size_t n);
/* Send: takes up to n bytes from buf (host memory) and returns the count taken, -LE_*, or INET_WAIT when no room. */
int64_t inet_send(inet_t *s, const uint8_t *buf, size_t n);
/* Bytes that inet_recv would return now (FIONREAD). */
size_t inet_rx_avail(const inet_t *s);
/* The thread's wait: the SO_RCVTIMEO (write 0) or SO_SNDTIMEO (write 1) value, in ns, 0 for none. */
uint64_t inet_timeo(const inet_t *s, int write);

/* Readiness for poll and epoll (PX_* bits are applied by poll.c). */
void inet_state_poll(const inet_t *s, int *readable, int *writable, int *hup, int *err);

/* Options: SOL_SOCKET, IPPROTO_TCP, IPPROTO_IP and IPPROTO_IPV6 (see inet.c). getopt writes at most *len bytes and sets
 * *len to the option's length. Unknown options are -LE_NOPROTOOPT. */
int inet_getopt(inet_t *s, int level, int opt, uint8_t *out, size_t *len);
int inet_setopt(inet_t *s, int level, int opt, const uint8_t *val, size_t len);

/* Backend events (netback.h): called from netback_pump only, in scheduler context. */
void inet_ev_connected(void *owner);
void inet_ev_failed(void *owner, int le_err);
void inet_ev_data(void *owner, const uint8_t *buf, size_t n);
void inet_ev_eof(void *owner);
void inet_ev_credit(void *owner, size_t n);

#endif
