#!/usr/bin/env python3
"""Load for the smoke test (run.sh), Python standard library only.

Clients of DExtra, DCS, DPlus, M17, YSF, NXDN, P25 and MMDVM (Homebrew) link, some
D-Star ones talk, then they go silent without unlinking: the reflector times them out. A DCS header comes from an
address without a link (GHSA-828q-g3gh-8gm8), and random bytes go to every port.
At the end a fresh DExtra client must be answered: a hung reflector fails.

    stress.py <address> <seconds>
"""
import os
import random
import socket
import struct
import sys
import threading
import time

HOST = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
DURATION = float(sys.argv[2]) if len(sys.argv) > 2 else 120
PORTS = {"dextra": 30001, "dplus": 20001, "dcs": 30051, "dmrplus": 8880, "m17": 17000,
         "ysf": 42000, "urf": 10017, "p25": 41000, "nxdn": 41400, "mmdvm": 62030}
NULL_AMBE = bytes.fromhex("9e8d3288261a3f61e8")
END = bytes.fromhex("55555555c87a")
stats = {"links": 0, "refused": 0, "streams": 0, "garbage": 0}
lock = threading.Lock()


per_kind = {}
local = threading.local()


def count(key):
    with lock:
        stats[key] += 1
        kind = getattr(local, "kind", None)
        if kind and key in ("links", "refused"):
            ok, bad = per_kind.get(kind, (0, 0))
            per_kind[kind] = (ok + (key == "links"), bad + (key == "refused"))


def cs(text, n=8):
    return text.encode()[:n].ljust(n, b" ")


def module_cs(call, module):
    return cs(call, 7) + module.encode()


def crc_ccitt(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    return (~crc) & 0xFFFF


def header41(my, rpt1, rpt2):
    body = b"\x00\x00\x00" + rpt2 + rpt1 + cs("CQCQCQ") + cs(my) + b"    "
    return body + struct.pack("<H", crc_ccitt(body))


def dsvt_header(sid, h41):
    return b"DSVT\x10\x00\x00\x00\x20\x00\x01\x02" + struct.pack("<H", sid) + b"\x80" + h41


def dsvt_voice(sid, seq, last=False):
    slow = END[:3] if last else b"\x16\x29\xf5"
    return b"DSVT\x20\x00\x00\x00\x20\x00\x01\x02" + struct.pack("<H", sid) + bytes([seq | (0x40 if last else 0)]) + NULL_AMBE + slow


def udp(timeout=2.0):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.10" if HOST.startswith("127.") else "0.0.0.0", 0))
    s.settimeout(timeout)
    return s


def recv_until(s, pred, timeout):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        try:
            data, _ = s.recvfrom(2048)
        except socket.timeout:
            break
        if pred(data):
            return data
    return None


def dextra_link(s, call, module):
    s.sendto(module_cs(call, "B") + b"B" + module.encode() + b"\x00", (HOST, PORTS["dextra"]))
    return recv_until(s, lambda d: len(d) == 14 and d[10:13] in (b"ACK", b"NAK"), 3)


def dextra_session(n):
    """link, maybe one short transmission, then silence: urfd's keepalive timeout removes it"""
    call = f"DL{n % 10}X{n % 1000:03d}"[:7]
    module = random.choice("ADS")
    s = udp()
    reply = dextra_link(s, call, module)
    if not reply or reply[10:13] != b"ACK":
        count("refused")
        return s
    count("links")
    s.sendto(module_cs(call, "B") + b"\x00", (HOST, PORTS["dextra"]))
    if random.random() < 0.5:
        sid = random.randint(1, 0xFFFF)
        h = dsvt_header(sid, header41(call, module_cs(call, "B"), module_cs("XRF001", module)))
        for _ in range(2):
            s.sendto(h, (HOST, PORTS["dextra"]))
        for i in range(21 * 2):
            s.sendto(dsvt_voice(sid, i % 21, last=(i == 41)), (HOST, PORTS["dextra"]))
            time.sleep(0.02)
        count("streams")
    return s                                    # kept open, nothing more is sent


def dcs_session(n):
    call = f"DL{n % 10}D{n % 1000:03d}"[:7]
    module = random.choice("ADS")
    s = udp()
    pkt = (module_cs(call, "B") + b"B" + module.encode() + b"\x00" + b"<table>smoke</table>").ljust(519, b"\x00")
    s.sendto(pkt, (HOST, PORTS["dcs"]))
    reply = recv_until(s, lambda d: len(d) == 14 and d[10:13] in (b"ACK", b"NAK"), 3)
    if not reply or reply[10:13] != b"ACK":
        count("refused")
        return s
    count("links")
    if random.random() < 0.5:
        sid = random.randint(1, 0xFFFF)
        h41 = header41(call, module_cs(call, "B"), module_cs("DCS001", module))
        for i in range(42):
            p = b"0001" + h41[:39] + struct.pack("<H", sid) + bytes([(i % 21) | (0x40 if i == 41 else 0)]) + NULL_AMBE + b"\x16\x29\xf5"
            p += bytes([i & 0xFF, 0, 0, 0x01])
            s.sendto(p.ljust(100, b"\x00"), (HOST, PORTS["dcs"]))
            time.sleep(0.02)
        count("streams")
    return s


def dcs_unlinked(n):
    """a DCS voice packet with a header from an address without a DCS client"""
    s = udp(0.2)
    h41 = header41(f"DL{n % 10}U", module_cs(f"DL{n % 10}U", "B"), module_cs("DCS001", "A"))
    p = b"0001" + h41[:39] + struct.pack("<H", random.randint(1, 0xFFFF)) + b"\x00" + NULL_AMBE + b"\x16\x29\xf5" + b"\x00\x00\x00\x01"
    s.sendto(p.ljust(100, b"\x00"), (HOST, PORTS["dcs"]))
    s.close()


def dplus_session(n):
    call = f"DL{n % 10}P{n % 1000:03d}"[:7]
    s = udp()
    s.sendto(b"\x05\x00\x18\x00\x01", (HOST, PORTS["dplus"]))
    if recv_until(s, lambda d: d == b"\x05\x00\x18\x00\x01", 3):
        s.sendto(b"\x1c\xc0\x04\x00" + call.encode().ljust(16, b"\x00") + b"DV019999", (HOST, PORTS["dplus"]))
        reply = recv_until(s, lambda d: len(d) == 8 and d[:4] == b"\x08\xc0\x04\x00", 3)
        count("links" if reply and reply[4:8] == b"OKRW" else "refused")
    else:
        count("refused")
    return s


M17_ALPHABET = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/."


def m17_cs(text):
    v = 0
    for c in reversed(text.upper()[:9]):
        v = v * 40 + M17_ALPHABET.index(c)
    return v.to_bytes(6, "big")


def cs10(text):
    return text.encode()[:10].ljust(10, b" ")


def letters(n):
    return chr(65 + n // 26 % 26) + chr(65 + n % 26)


def m17_session(n):
    call = f"DL9{letters(n)}"
    s = udp()
    s.sendto(b"CONN" + m17_cs(call) + random.choice("ADMS").encode(), (HOST, PORTS["m17"]))
    reply = recv_until(s, lambda d: d in (b"ACKN", b"NACK"), 3)
    count("links" if reply == b"ACKN" else "refused")
    if reply == b"ACKN":
        # one PING answered, then no more PONGs
        if recv_until(s, lambda d: d[:4] == b"PING", 4):
            s.sendto(b"PONG" + m17_cs(call), (HOST, PORTS["m17"]))
    return s


def poll_session(kind, n):
    """YSF, NXDN and P25 gateways poll; a poll or two, then silence"""
    call = f"DL9{letters(n)}"
    pkt = {"ysf": b"YSFP" + cs10(call),
           "nxdn": b"NXDNP" + cs10(call) + struct.pack(">H", 12345 & 0xFFFF),
           "p25": b"\xF0" + cs10(call)}[kind]
    s = udp()
    for _ in range(random.randint(1, 2)):
        s.sendto(pkt, (HOST, PORTS[kind]))
        reply = recv_until(s, lambda d: len(d) > 0, 2)
    count("links" if reply else "refused")
    return s


def mmdvm_session(n):
    """Homebrew login of a hotspot (RequireAuth = false in run.sh), a ping, then silence"""
    import hashlib
    rid = 2629000 + n % 100                     # in dmrid.dat of run.sh
    rid_b = struct.pack(">I", rid)
    call = f"DL9M{letters(n % 100)}"
    s = udp()
    addr = (HOST, PORTS["mmdvm"])
    s.sendto(b"RPTL" + rid_b, addr)
    r = recv_until(s, lambda d: d[:6] in (b"RPTACK", b"MSTNAK"), 3)
    if not r or not r.startswith(b"RPTACK") or len(r) < 10:
        count("refused")
        return s
    s.sendto(b"RPTK" + rid_b + hashlib.sha256(r[6:10] + b"smoke").digest(), addr)
    r = recv_until(s, lambda d: d[:6] in (b"RPTACK", b"MSTNAK"), 3)
    body = ("%-8.8s%09u%09u%02u%02u%8.8s%9.9s%03d%-20.20s%-19.19s%c%-124.124s%-40.40s%-40.40s" % (
        call, 438800000, 431200000, 1, 1, "%08.4f" % 50.0, "%09.4f" % 8.0, 0,
        "smoke", "urfd ci", "4", "https://example.invalid", "20260101_ci", "MMDVM_ci")).encode()
    s.sendto(b"RPTC" + rid_b + body, addr)
    r = recv_until(s, lambda d: d[:6] in (b"RPTACK", b"MSTNAK"), 3)
    if not r or not r.startswith(b"RPTACK"):
        count("refused")
        return s
    count("links")
    s.sendto(b"RPTPING" + rid_b, addr)
    return s


def garbage():
    s = udp(0.1)
    for _ in range(50):
        port = random.choice(list(PORTS.values()))
        n = random.choice([1, 3, 5, 9, 11, 14, 17, 27, 29, 32, 41, 56, 58, 100, 519, random.randint(0, 1400)])
        data = os.urandom(n)
        # now and then a known magic, so the parsers get past their first check
        if n > 6 and random.random() < 0.3:
            data = random.choice([b"DSVT", b"0001", b"URFD", b"M17 ", b"YSFD", b"DMRD", b"DMRA"]) + data[4:]
        s.sendto(data, (HOST, port))
        count("garbage")
    s.close()


def worker(kind, end):
    local.kind = kind
    held = []                                   # silent clients, their sockets stay open
    n = random.randint(0, 999)
    while time.monotonic() < end:
        n += 1
        try:
            if kind == "dextra":
                held.append(dextra_session(n))
            elif kind == "dcs":
                held.append(dcs_session(n))
                dcs_unlinked(n)
            elif kind == "dplus":
                held.append(dplus_session(n))
            elif kind == "m17":
                held.append(m17_session(n))
            elif kind in ("ysf", "nxdn", "p25"):
                held.append(poll_session(kind, n))
            elif kind == "mmdvm":
                held.append(mmdvm_session(n))
            else:
                garbage()
        except OSError as e:
            print(f"stress: {kind}: {e}", flush=True)
        held = held[-40:]
        time.sleep(random.uniform(0.2, 1.5))
    for s in held:
        s.close()


def main():
    end = time.monotonic() + DURATION
    kinds = ("dextra", "dextra", "dcs", "dplus", "m17", "ysf", "nxdn", "p25", "mmdvm", "garbage")
    threads = [threading.Thread(target=worker, args=(k, end)) for k in kinds]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    print(f"stress: {stats}", flush=True)
    for kind, (ok, bad) in sorted(per_kind.items()):
        print(f"stress: {kind}: {ok} linked, {bad} not", flush=True)
    # the reflector must still answer: a client links within 10 s
    s = udp(10)
    reply = dextra_link(s, "DL0END", "A")
    if not reply or reply[10:13] != b"ACK":
        print("stress: FAILED, no answer to a DExtra link after the load (hung?)", flush=True)
        return 1
    dead = [k for k in kinds if k != "garbage" and per_kind.get(k, (0, 0))[0] == 0]
    if dead:
        print(f"stress: FAILED, no client could link over {', '.join(sorted(set(dead)))}", flush=True)
        return 1
    print("stress: reflector answers", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
