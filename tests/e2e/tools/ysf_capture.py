"""A minimal YSF reflector that records and plays: answers the polls of a hotspot (YSFGateway or
MMDVMHost's YSF network), echoes nothing, and writes every YSFD frame raw with its FICH. A file
<out>/play.ysfd (whole 155-byte frames, e.g. from tools/ysf_play_vw.py --write) is sent to the
last hotspot that polled, at 100 ms a frame, and then removed.

  PYTHONPATH=lib python3 tools/ysf_capture.py [--port 42000] [--out out/ysf-capture]

Writes <out>/<time>.ysfd (the 155-byte frames, one after the other) and prints one line per
transmission: callsign, frame count and the data types (DT 0 = V/D mode 1, 1 = data FR,
2 = V/D mode 2 = DN, 3 = voice FR = VW).
"""
import argparse
import os
import socket
import time

from clients.ysf import fich_decode, txt

ap = argparse.ArgumentParser()
ap.add_argument("--port", type=int, default=42000)
ap.add_argument("--out", default="out/ysf-capture")
ap.add_argument("--name", default="URFD-TEST")
ap.add_argument("--verbose", action="store_true", help="print every poll")
ap.add_argument("--bind", default="0.0.0.0", help="the address replies come from (a host with two addresses in one net)")
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)

s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind((a.bind, a.port))
s.settimeout(1.0)
print(f"listening on UDP {a.port}, frames to {a.out}/")
cur, f, frames, dts = None, None, 0, {}
last = 0.0
peer = None
play = os.path.join(a.out, "play.ysfd")
DT = {0: "VD1", 1: "DATA-FR", 2: "DN", 3: "VW"}


def close():
    global cur, f
    if cur:
        f.close()
        print(f"  end {cur}: {frames} frames, types {dict((DT[k], v) for k, v in dts.items())}", flush=True)
    cur, f = None, None


while True:
    try:
        data, addr = s.recvfrom(2048)
    except socket.timeout:
        if cur and time.monotonic() - last > 2.0:
            close()
        if peer and os.path.exists(play):
            d = open(play, "rb").read()
            os.rename(play, play + ".done")
            print(f"playing {len(d) // 155} frames to {peer[0]}:{peer[1]}", flush=True)
            t0 = time.monotonic()
            for k in range(len(d) // 155):
                while time.monotonic() < t0 + k * 0.1:
                    time.sleep(0.005)
                s.sendto(d[k * 155:(k + 1) * 155], peer)
            print("played", flush=True)
        continue
    tag = data[:4]
    if tag == b"YSFP":       # poll: answer as a reflector
        s.sendto(b"YSFP" + a.name.ljust(10)[:10].encode(), addr)
        if peer != addr or a.verbose:
            print(f"poll from {addr[0]}:{addr[1]} {data[4:14]!r}, answered", flush=True)
        peer = addr
        continue
    if tag == b"YSFU":
        print(f"unlink from {addr[0]}")
        continue
    if tag == b"YSFS":       # status query of YSFGateway
        s.sendto(b"YSFS" + b"00001" + a.name.ljust(16)[:16].encode() + b"capture".ljust(14) + b"000", addr)
        continue
    if tag != b"YSFD" or len(data) != 155:
        print(f"other {len(data)} bytes {data[:16].hex()}")
        continue
    last = time.monotonic()
    src = txt(data[14:24])
    fich = fich_decode(data[40:65])
    key = f"{src} from {addr[0]}"
    if cur != key:
        close()
        cur, frames, dts = key, 0, {}
        f = open(os.path.join(a.out, time.strftime("%Y%m%d-%H%M%S") + f"-{src.strip() or 'nocall'}.ysfd"), "wb")
        print(f"start {key}, FICH ok={fich['ok']} dt={DT.get(fich['dt'])} fi={fich['fi']} dgid={fich['dgid']}", flush=True)
    f.write(data)
    frames += 1
    dts[fich["dt"]] = dts.get(fich["dt"], 0) + 1
