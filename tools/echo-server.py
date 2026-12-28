#!/usr/bin/env python3
"""The host echo server for the inet test (tests/guest/inet.c, tests/run.sh).

python3 -I tools/echo-server.py PORTFILE binds 127.0.0.1 on port 0, writes the chosen port number to PORTFILE (through
a temporary file that is renamed into place, so a reader never sees a partial number), and serves forever, a thread per
connection. Each connection echoes everything it reads. When the client shuts down its write side, the server finishes
echoing and closes. SIGTERM stops it.
"""
import os
import signal
import socket
import sys
import threading


def serve(conn):
    try:
        with conn:
            while True:
                data = conn.recv(65536)
                if not data:
                    break
                conn.sendall(data)
    except OSError:
        pass


def main():
    if len(sys.argv) != 2:
        print("usage: echo-server.py PORTFILE", file=sys.stderr)
        return 2
    portfile = sys.argv[1]
    signal.signal(signal.SIGTERM, lambda *_: os._exit(0))
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 0))
    srv.listen(64)
    tmp = portfile + ".tmp"
    with open(tmp, "w") as f:
        f.write("%d\n" % srv.getsockname()[1])
    os.replace(tmp, portfile)
    while True:
        conn, _ = srv.accept()
        threading.Thread(target=serve, args=(conn,), daemon=True).start()


if __name__ == "__main__":
    sys.exit(main())
