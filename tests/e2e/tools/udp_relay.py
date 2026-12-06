"""A UDP relay with an address of its own, for the obp group: what arrives on
<listen port> goes to <target>:<port> from <source port>, so urfd sees the same
packet from another IP address (tests/test_openbridge.py, "wrong source IP").
  python3 udp_relay.py <listen port> <target ip> <target port> <source port>"""
import socket
import sys

listen, host, port, sport = int(sys.argv[1]), sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
rx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
rx.bind(("0.0.0.0", listen))
tx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
tx.bind(("0.0.0.0", sport))
while True:
    data, _ = rx.recvfrom(65536)
    tx.sendto(data, (host, port))
