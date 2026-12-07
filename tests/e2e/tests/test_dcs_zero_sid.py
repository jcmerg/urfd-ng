"""Group dcszero: urfd-a's [DCSClient] linked to the runner, which plays a DCS reflector caught in a loop
(dcs001.xreflector.net, 2026-11-09: nothing but packets with stream id 0, 120 a second). urfd drops them and logs
the first at once, then one line a minute at most with the count since the last line (urfd 4.40.2; before, every
packet was logged). tools/dcszero_run.sh points the link at the runner, restarts urfd-a and follows its log into
DCSZERO_LOG."""
import json
import os
import socket
import struct
import threading
import time

from clients.dstar import NULL_AMBE, DStarHeader, cs8, module_cs

LOG = os.environ.get("DCSZERO_LOG", "")
OUT = "/e2e/out/results/dcszero"
ZERO = "packet(s) with stream id 0"


def log_text():
    try:
        return open(LOG, errors="replace").read()
    except OSError:
        return ""


def zero_lines(text):
    return [l for l in text.splitlines() if ZERO in l]


def dv_packet(seq):
    hdr = DStarHeader(my="DL1AAA", ur="CQCQCQ", rpt1=module_cs("DCS001", "G"), rpt2=module_cs("DCS001", "C")).pack()
    p = b"0001" + hdr[:39] + struct.pack("<H", 0) + bytes([seq % 21]) + NULL_AMBE + b"\x55\x2d\x16"
    p += bytes([seq & 0xFF, (seq >> 8) & 0xFF, 0, 0x01])
    return p.ljust(100, b"\x00")


class FakeReflector:
    """Answers urfd-a's connect with an ACK and keeps the link alive with keepalives."""

    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("0.0.0.0", 30051))
        self.sock.settimeout(1.0)
        self.peer = None
        self.stop = False

    def wait_connect(self, timeout=120):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            try:
                data, addr = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            if len(data) == 519:  # connect: repeater callsign, its module (8), the reflector module (9)
                self.sock.sendto(data[:8] + data[8:10] + b"ACK\x00", addr)
                self.peer = addr
                threading.Thread(target=self._keepalive, daemon=True).start()
                return data
        return None

    def _keepalive(self):
        while not self.stop:
            self.sock.sendto(cs8("DL1AAA") + b"\x00" * 9, self.peer)
            time.sleep(2)

    def send_zero(self, n, rate=120):
        t0 = time.monotonic()
        for i in range(n):
            self.sock.sendto(dv_packet(i), self.peer)
            time.sleep(max(0.0, t0 + (i + 1) / rate - time.monotonic()))


def test_zero_sid_logged_once_a_minute():
    assert LOG, "run through tools/dcszero_run.sh (DCSZERO_LOG)"
    r = FakeReflector()
    try:
        connect = r.wait_connect()
        assert connect is not None, "no DCS connect from urfd-a within 120 s"
        for _ in range(50):
            if "DCSClient: ACK from" in log_text():
                break
            time.sleep(0.2)
        assert "DCSClient: ACK from" in log_text()
        time.sleep(1)

        mark = len(log_text())
        t_first = time.monotonic()
        r.send_zero(600)  # 5 s of the loop
        time.sleep(1)
        first = zero_lines(log_text()[mark:])

        # the next line comes on the first packet a minute after the first line
        time.sleep(max(0.0, t_first + 62 - time.monotonic()))
        r.send_zero(5)
        time.sleep(1)
        both = zero_lines(log_text()[mark:])
        alive = "keepalive timeout" not in log_text()[mark:]
    finally:
        r.stop = True

    os.makedirs(OUT, exist_ok=True)
    json.dump({"first_burst_lines": first, "after_a_minute_lines": both, "link_alive": alive},
              open(f"{OUT}/test_zero_sid_logged_once_a_minute.json", "w"), indent=1)
    assert len(first) == 1 and "1 packet(s)" in first[0], first[:5]
    assert len(both) == 2 and "600 packet(s)" in both[1] and "since the last such line" in both[1], both[:5]
    assert alive
