"""Plays IMBE frames to a hotspot as a YSF VW stream, acting as its reflector (UDP 42000):
answers its polls, and after the first poll sends header, voice and terminator at 100 ms.

  PYTHONPATH=lib python3 tools/ysf_play_vw.py <frames.imbe> <template.ysfd> [--port 42000]

<frames.imbe>: 11-byte IMBE frames (u0..u7), e.g. from imbetest enc. <template.ysfd>: a VW
capture (tools/ysf_capture.py); its header, its first two voice frames and one later voice
frame are the templates (callsign, CSD, the radio id in the first frame's data part).
"""
import argparse
import socket
import time

import ysf_vw as V
from clients.ysf import fich_decode, fich_encode, FI_TERM

ap = argparse.ArgumentParser()
ap.add_argument("imbe")
ap.add_argument("template")
ap.add_argument("--port", type=int, default=42000)
ap.add_argument("--name", default="URFD-TEST")
ap.add_argument("--write", help="only write the frames to this file (for ysf_capture.py's play.ysfd)")
a = ap.parse_args()

raw = open(a.imbe, "rb").read()
imbe = [raw[i:i + 11] for i in range(0, len(raw) - 10, 11)]
t = open(a.template, "rb").read()
tf = [t[i:i + 155] for i in range(0, len(t), 155)]
fich = [fich_decode(f[40:65]) for f in tf]
hdr = tf[0]
first = next(f for f, x in zip(tf, fich) if x["fi"] == 1 and x["fn"] == 0 and x["ft"] == 1)
second = next(f for f, x in zip(tf, fich) if x["fi"] == 1 and x["fn"] == 1 and x["ft"] == 1)
later = next(f for f, x in zip(tf, fich) if x["fi"] == 1 and x["ft"] == 0)


def with_imbe(frame, blocks, ctr):
    f = bytearray(frame)
    f[34] = (ctr << 1) & 0xFE
    x = fich_decode(frame[40:65])
    for o, b in zip(V.offsets(x["fn"], x["ft"]), blocks):
        f[65 + o:65 + o + 18] = V.imbe_encode(b)
    return bytes(f)


frames, i, ctr = [bytearray(hdr)], 0, 1
frames[0][34] = 0
for tmpl in (first, second):
    n = len(V.offsets(*[fich_decode(tmpl[40:65])[k] for k in ("fn", "ft")]))
    frames.append(with_imbe(tmpl, imbe[i:i + n], ctr))
    i, ctr = i + n, ctr + 1
while i + 5 <= len(imbe):
    frames.append(with_imbe(later, imbe[i:i + 5], ctr))
    i, ctr = i + 5, ctr + 1
h = fich_decode(hdr[40:65])
term = bytearray(hdr)
term[34] = ((ctr << 1) & 0xFE) | 1
term[40:65] = fich_encode(fi=FI_TERM, cs=h["cs"], cm=h["cm"], bn=h["bn"], bt=h["bt"], fn=h["fn"], ft=h["ft"],
                          dev=h["dev"], mr=h["mr"], voip=h["voip"], dt=h["dt"], sql=h["sql"], dgid=h["dgid"])
frames.append(bytes(term))

if a.write:
    open(a.write + ".tmp", "wb").write(b"".join(bytes(f) for f in frames))
    __import__("os").rename(a.write + ".tmp", a.write)
    print(f"{len(frames)} frames ({i} IMBE, {i * 0.02:.1f} s) to {a.write}")
    raise SystemExit
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(("0.0.0.0", a.port))
print(f"{len(frames)} frames ({i} IMBE, {i * 0.02:.1f} s), waiting for a poll on UDP {a.port}", flush=True)
while True:
    data, addr = s.recvfrom(2048)
    if data[:4] == b"YSFP":
        s.sendto(b"YSFP" + a.name.ljust(10)[:10].encode(), addr)
        break
print(f"hotspot {addr[0]}:{addr[1]}, playing", flush=True)
t0 = time.monotonic()
for k, f in enumerate(frames):
    while time.monotonic() < t0 + k * 0.1:
        time.sleep(0.005)
    s.sendto(bytes(f), addr)
print("done", flush=True)
