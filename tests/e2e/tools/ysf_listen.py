"""Listens on YSF reflectors as a hotspot does (polls only, never sends voice) and records what comes:
every YSFD frame, one file per transmission, and one line per transmission with the data types
(DN, VD1, VW, data FR), gateway, radio id and a decoded position.

  PYTHONPATH=lib python3 tools/ysf_listen.py <host> [<host> ...] [--port 42000] [--call N0CALL]
  PYTHONPATH=lib python3 tools/ysf_listen.py --hosts YSFHosts.txt --top 10     (the busiest, again every 30 min)
"""
import argparse
import os
import socket
import time

from clients.ysf import fich_decode, txt, vd2_decode, _dch_decode, INTERLEAVE_9_20

ap = argparse.ArgumentParser()
ap.add_argument("host", nargs="*")
ap.add_argument("--hosts", help="a YSFHosts.txt (id;name;desc;ip;port;count;): pick the busiest by their status")
ap.add_argument("--top", type=int, default=10)
ap.add_argument("--skip", default="", help="comma separated name parts of reflectors to leave out")
ap.add_argument("--port", type=int, default=42000)
ap.add_argument("--call", default="N0CALL")
ap.add_argument("--out", default="out/ysf-listen")
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
DT = {0: "VD1", 1: "DATA-FR", 2: "DN", 3: "VW"}


def scan(path, top):
    """Asks every reflector of the list for its status (YSFS: connected count) and returns the busiest."""
    hosts = []
    for line in open(path, errors="replace"):
        f = line.strip().split(";")
        if len(f) >= 5 and not line.startswith("#"):
            try:
                hosts.append((f[1], (f[3], int(f[4]))))
            except ValueError:
                pass
    q = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    q.settimeout(0.05)
    count = {}
    for name, addr in hosts:
        try:
            q.sendto(b"YSFS", addr)
        except OSError:
            pass
    end = time.monotonic() + 3.0
    by_addr = {addr: name for name, addr in hosts}
    while time.monotonic() < end:
        try:
            d, addr = q.recvfrom(200)
        except (socket.timeout, OSError):
            continue
        if d[:4] == b"YSFS" and len(d) >= 42 and addr in by_addr:
            try:
                count[addr] = int(d[39:42])
            except ValueError:
                pass
    skip = [x for x in a.skip.split(",") if x]
    best = sorted((x for x in count if not any(k in by_addr[x] for k in skip)), key=count.get, reverse=True)[:top]
    print(f"{time.strftime('%H:%M:%S')} scan: {len(count)} of {len(hosts)} answered, listening on "
          + ", ".join(f"{by_addr[x]}({count[x]})" for x in best), flush=True)
    return {x: by_addr[x] for x in best}


s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.settimeout(0.5)
poll = b"YSFP" + a.call.ljust(10)[:10].encode()
peers = {(socket.gethostbyname(h), a.port): h for h in a.host}
last_scan = 0.0


def gps(buf):
    """YSFGateway GPS.cpp: the locator of a short/long position, else None."""
    for i in range(len(buf) - 2, 0, -1):
        if buf[i] == 3:
            if sum(buf[:i + 1]) & 0xFF != buf[i + 1]:
                return None
            break
    else:
        return None
    if buf[1:3] not in (b"\x22\x62", b"\x47\x64") or any((x & 0xF0) not in (0x30, 0x50) for x in buf[5:11]):
        return None
    try:
        lat = (buf[5] & 15) * 10 + (buf[6] & 15) + ((buf[7] & 15) * 10 + (buf[8] & 15) + ((buf[9] & 15) * 10 + (buf[10] & 15)) / 100) / 60
        lat *= 1 if (buf[8] & 0xF0) == 0x50 else -1
        x = buf[11]
        if (buf[9] & 0xF0) == 0x50:
            deg = x - 0x76 if 0x76 <= x <= 0x7F else 100 + x - 0x6C if 0x6C <= x <= 0x75 else 110 + x - 0x26
        else:
            deg = 10 + x - 0x26
        y = buf[12]
        mins = y - 0x58 if 0x58 <= y <= 0x61 else 10 + y - 0x26
        lon = (deg + (mins + (buf[13] - 0x1C) / 100) / 60) * (1 if (buf[10] & 0xF0) == 0x30 else -1)
        lon, lat = lon + 180, lat + 90
        return (chr(65 + int(lon // 20)) + chr(65 + int(lat // 10)) + str(int(lon % 20 // 2)) + str(int(lat % 10))
                + chr(97 + int(lon % 2 * 12)) + chr(97 + int(lat % 1 * 24)))
    except Exception:
        return None


# per reflector: the transmission being recorded
state = {}


def close(p):
    st = state.get(p)
    if st and st["cur"]:
        st["f"].close()
        i = st["info"]
        print(f"{time.strftime('%H:%M:%S')} [{peers.get(p, p[0])}] {st['cur']}: {i['n']} frames {i['types']} gw={i['gw']} "
              f"radio_id={i.get('id')} position={i.get('pos')}", flush=True)
        st["cur"] = None


last_poll = 0.0
while True:
    now = time.monotonic()
    if a.hosts and now - last_scan > 1800:
        for p in list(state):
            close(p)
        peers = scan(a.hosts, a.top)
        last_scan = now
    if now - last_poll > 5.0:
        for p in peers:
            s.sendto(poll, p)
        last_poll = now
    for p, st in state.items():
        if st["cur"] and now - st["last"] > 2.0:
            close(p)
    try:
        data, addr = s.recvfrom(2048)
    except (socket.timeout, OSError):
        continue
    if data[:4] != b"YSFD" or len(data) != 155 or addr not in peers:
        continue
    st = state.setdefault(addr, {"cur": None, "f": None, "info": {}, "last": 0.0})
    st["last"] = time.monotonic()
    src = txt(data[14:24])
    fich = fich_decode(data[40:65])
    if st["cur"] != src:
        close(addr)
        st["cur"] = src
        st["info"] = {"n": 0, "types": {}, "gw": txt(data[4:14]), "dt": {}}
        name = peers[addr].replace("/", "_")
        st["f"] = open(os.path.join(a.out, time.strftime("%Y%m%d-%H%M%S") + f"-{name}-{src.strip().replace('/', '_') or 'nocall'}.ysfd"), "wb")
    info, f = st["info"], st["f"]
    f.write(data)
    info["n"] += 1
    t = DT.get(fich["dt"], "?")
    info["types"][t] = info["types"].get(t, 0) + 1
    pl = data[65:155]
    if fich["fi"] == 1 and fich["dt"] == 2:
        _, text, ok, _ = vd2_decode(pl)
        if ok:
            info["dt"][fich["fn"]] = text
            if fich["fn"] == 5:
                info["id"] = txt(text)
            if fich["fn"] == 7 and 6 in info["dt"]:
                info["pos"] = gps(info["dt"][6] + text) or info.get("pos")
    elif fich["fi"] == 1 and fich["dt"] == 0:
        d = b"".join(pl[18 * j:18 * j + 9] for j in range(5))
        text, ok = _dch_decode(d, 20, INTERLEAVE_9_20)
        if ok and fich["fn"] >= 3:
            info["dt"][fich["fn"]] = text
            if fich["fn"] == fich["ft"]:
                buf = b"".join(info["dt"].get(k, b" " * 20) for k in range(3, fich["fn"] + 1))
                info["pos"] = gps(buf) or info.get("pos")
