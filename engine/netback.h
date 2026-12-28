/* The network backend (docs/network.md, "Backends"): streams to host:port. The native engine carries them on the host's
 * sockets (netback_host.c); the wasm engine has no backend yet (a stub, N1c). The inet layer (inet.c) owns the guest's
 * sockets and is the only caller.
 *
 * Reentrancy. Events go to the inet layer (inet.h) only from netback_pump. The calls below never call back, so the
 * inet layer may call them from a syscall. netback_grant is also safe from an event handler (it only adds credit).
 *
 * Flow control, two windows per stream:
 *   - receive: the backend delivers no more than the credit it has. A stream starts with NETBACK_RX_WINDOW (the
 *     engine's receive ring), each delivered byte takes credit, and netback_grant returns the bytes the engine read.
 *   - send: the backend's send buffer is the one place bytes wait for the host. The engine hands over only the room
 *     it has (its count of handed-over, uncredited bytes is at most NETBACK_TX_WINDOW), so netback_send always takes
 *     all its bytes. inet_ev_credit reports bytes that have left for the host. */
#ifndef XIAOJI_NETBACK_H
#define XIAOJI_NETBACK_H

#include <stddef.h>
#include <stdint.h>

#define NETBACK_RX_WINDOW (256u * 1024u) /* bytes a stream may hold for the engine, before any grant */
#define NETBACK_TX_WINDOW (64u * 1024u)  /* bytes a stream may hold for the host, before credit comes back */
#define NETBACK_MAX_STREAMS 256

/* Opens a stream to host:port (host is a name or literal address text). Returns an id (never 0) or 0 when no stream can
 * be made at all (no address, no host socket, no free slot): the inet layer then fails the connect with ENETUNREACH.
 * A refused or failed connect is not a 0: it is reported as an event at the next netback_pump. The name lookup is a
 * blocking host call (acceptable for N1a). owner is passed back to the inet layer's callbacks. */
uint32_t netback_open(const char *host, uint16_t port, void *owner);
/* Hands n bytes to the stream's send buffer (the caller never exceeds NETBACK_TX_WINDOW bytes in flight). */
int netback_send(uint32_t id, const uint8_t *buf, size_t n);
/* Ends the send side after the bytes already handed over. */
void netback_shutdown_wr(uint32_t id);
/* The engine consumed n received bytes: the backend may deliver n more. */
void netback_grant(uint32_t id, size_t n);
/* Releases the stream. Its events stop at once; the id is never reused for a live stream. */
void netback_close(uint32_t id);
/* 1 while any stream is open: the scheduler then polls the backend instead of declaring a deadlock. */
int netback_active(void);
/* Delivers pending events, calling the inet layer. Waits up to timeout_ns (rounded up to a millisecond) when it has
 * nothing to deliver and timeout_ns > 0: the scheduler's idle wait. */
void netback_pump(uint64_t timeout_ns);

#endif
