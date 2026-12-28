#!/usr/bin/env python3
"""Passes TCP connections on: tcp_relay.py <listen port> <host> <port>

In urfd's network namespace a client of another host comes from loopback this way, as
behind a TLS proxy on urfd's host (tools/service_run.sh).
"""
import socket
import sys
import threading


def pump(a, b):
    try:
        while data := a.recv(65536):
            b.sendall(data)
    except OSError:
        pass
    for s in (a, b):
        try:
            s.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass


def main():
    port, to = int(sys.argv[1]), (sys.argv[2], int(sys.argv[3]))
    srv = socket.create_server(("0.0.0.0", port))
    while True:
        client, _ = srv.accept()
        try:
            server = socket.create_connection(to, 5)
            server.settimeout(None)
        except OSError:
            client.close()
            continue
        for a, b in ((client, server), (server, client)):
            threading.Thread(target=pump, args=(a, b), daemon=True).start()


if __name__ == "__main__":
    main()
