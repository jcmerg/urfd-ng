#!/usr/bin/env python3
"""tcd against a reflector that is this script: what the reflector's own protocols do not
reach (the private channels, a tcd with a vocoder for only one of D-Star and DMR).

Part of the group ambemany: tools/tcd_link_run.sh starts it in the image tcd-fake, alone,
with no network. Each case starts a pretend stick (fake_ambe.py) and a tcd with its own
tcd.ini, takes tcd's connections on the transcoder link and sends USRP streams on modules
and private channels.

  tcd_link.py <codec plugin with D-Star and DMR, "" for none>

Checked: a vocoder for D-Star only gives D-Star from the device and silence in DMR; with
DeviceChannels = balance and PrivateDevices = off a private stream is coded on the plugin,
also while a module keeps that lane, the module keeps it, and the round of the modules goes
on as without the private stream; with PrivateDevices = on it takes its turn as a module.
A private stream whose packets name one codec is coded to that one alone.
"""
import json
import math
import os
import signal
import socket
import struct
import subprocess
import sys
import threading
import time
import urllib.request

SIZE = 376              # sizeof(STCPacket)
C_DMR, C_M17, USRP, PING = 2, 4, 6, 0xff      # ECodecType
P1 = 0xa0               # PrivateCode(0)
DSTAR, DMR, M17, P25, PCM = slice(9, 18), slice(18, 27), slice(27, 43), slice(43, 54), slice(54, 374)
DEVICE = bytes(9)       # what the pretend stick codes
DMR_SILENCE = bytes.fromhex("b9e881526173002a6b")
STICK = "usb-FTDI_DVstick-33_FAKE3003-if00-port0"
FRAMES = 25


def read(c, n):
    b = b""
    while len(b) < n:
        x = c.recv(n - len(b))
        if not x:
            return None
        b += x
    return b


class Tcd:
    """the pretend stick, tcd with this tcd.ini and the reflector's end of its connections"""
    sid = 0x1000

    def __init__(self, ini):
        self.conns, self.got = {}, {}
        self.srv = socket.socket()
        self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.srv.bind(("127.0.0.1", 10100))
        self.srv.listen(50)
        threading.Thread(target=self.accept, daemon=True).start()
        with open("/tmp/tcd.ini", "w") as f:
            f.write("\n".join(["ServerAddress = 127.0.0.1", "Port = 10100", "MonitorHttpPort = 8080",
                               "CodecPlugin = op25", "CodecPlugin = codec2"] + ini) + "\n")
        self.stick = subprocess.Popen(["fake_ambe.py", STICK, "--channels", "3", "--answer-voice", "1e9",
                                       "--tty", "ttyUSB8"], stdout=subprocess.DEVNULL)
        time.sleep(1.0)
        self.log = open("/tmp/tcd.log", "w")
        self.tcd = subprocess.Popen(["tcd", "/tmp/tcd.ini"], stdout=self.log, stderr=subprocess.STDOUT)

    def __enter__(self):
        end = time.time() + 30
        while P1 not in self.conns and time.time() < end:
            time.sleep(0.2)
        time.sleep(1.0)
        if P1 not in self.conns or self.tcd.poll() is not None:
            sys.exit("tcd did not connect:\n" + open("/tmp/tcd.log").read())
        return self

    def __exit__(self, *a):
        self.tcd.send_signal(signal.SIGTERM)
        self.tcd.wait(20)
        self.stick.kill()
        self.stick.wait()
        self.srv.shutdown(socket.SHUT_RDWR)
        self.srv.close()

    def accept(self):
        while True:
            try:
                c, _ = self.srv.accept()
            except OSError:
                return
            threading.Thread(target=self.serve, args=(c,), daemon=True).start()

    def serve(self, c):
        m = read(c, 1)[0]
        if m >= P1:
            c.sendall(b"S")
        self.conns[m] = c
        while True:
            try:
                p = read(c, SIZE)
            except OSError:
                p = None
            if not p:
                return
            if p[8] != PING:
                self.got.setdefault(m, []).append(p)

    def stream(self, module, frames=None, codec_out=0):
        """half a second on the module, a tone or these DMR frames, coded to codec_out (0: to every
        codec): (the lane it had, its answers)"""
        m = P1 if module == "P1" else ord(module)
        self.got[m] = []
        Tcd.sid += 1
        for i in range(FRAMES):
            pcm = [int(8000 * math.sin(2 * math.pi * (150 + 5 * i) * n / 8000)) for n in range(160)]
            p = bytearray(SIZE)
            p[:9] = struct.pack("<IBBHB", i, m, i == FRAMES - 1, Tcd.sid, C_DMR if frames else USRP)
            if frames:
                p[DMR] = frames[i]
            else:
                p[PCM] = struct.pack("<160h", *pcm)
            p[374] = codec_out
            self.conns[m].sendall(p)
            time.sleep(0.02)
        time.sleep(0.5)
        with urllib.request.urlopen("http://127.0.0.1:8080/api/stats", timeout=5) as r:
            return json.load(r)["modules"][module]["lane"], self.got[m]


def check(what, ok, seen=""):
    print(f"{'ok  ' if ok else 'FAIL'} {what} {seen}", flush=True)
    check.failed |= not ok


check.failed = False


def one_vocoder():
    # one stick, not named in tcd.ini, and no codec plugin: D-Star on it, DMR on nothing
    with Tcd(["Modules = A"]) as t:
        _, got = t.stream("A")
        check("D-Star only: D-Star from the device", len(got) == FRAMES and {p[DSTAR] for p in got} == {DEVICE},
              f"{len(got)} frames, {sorted({p[DSTAR].hex() for p in got})}")
        check("D-Star only: DMR is silence", {p[DMR] for p in got} == {DMR_SILENCE})


def balance(plugin):
    # the stick's lanes: D-Star and DMR, DMR alone; then the plugin's
    ini = ["Modules = ABC", f"CodecPlugin = {plugin}", f"DeviceSerial = {STICK} mixed", "DeviceChannels = balance"]

    def pair(lane):
        return lane.startswith("dvsi")

    with Tcd(ini + ["DeviceSticky = 3"]) as t:
        lanes = [t.stream(m)[0] for m in "ABC"]
        check("balance: A and B on the pairs, C on the plugin", [pair(x) for x in lanes] == [True, True, False], lanes)
        kept = lanes[2]
        for _ in range(4):      # C goes on until A and B no longer keep the pairs
            t.stream("C")
        lane, got = t.stream("P1")
        check("a private stream on the plugin whose lane C keeps",
              lane == kept and len(got) == FRAMES and len({p[DMR] for p in got}) > FRAMES // 2, lane)
        lane, _ = t.stream("C")
        check("C keeps its lane after the private stream", lane == kept, lane)
    with Tcd(ini + ["DeviceSticky = 0"]) as t:
        lanes = [t.stream(m)[0] for m in ("A", "P1", "A", "P1", "A")]
        check("the round goes on as without the private streams", pair(lanes[0]) and pair(lanes[2]) and lanes[0] != lanes[2]
              and not pair(lanes[4]) and not pair(lanes[1]) and not pair(lanes[3]), lanes)
    with Tcd(ini + ["DeviceSticky = 0", "PrivateDevices = on"]) as t:
        lanes = [t.stream(m)[0] for m in ("A", "P1", "A")]
        check("PrivateDevices = on: the private stream has its turn", [pair(x) for x in lanes] == [True, True, False], lanes)


def one_codec(plugin):
    """what a private call asks for: its answers have the codec it came in and the one it names"""
    names = {"D-Star": DSTAR, "DMR": DMR, "M17": M17, "P25": P25, "PCM": PCM}

    def coded(got):
        return {n for n, at in names.items() if any(any(p[at]) for p in got)}

    with Tcd(["Modules = A", f"CodecPlugin = {plugin}"]) as t:
        got = t.stream("P1")[1]
        check("no codec named: every codec", len(got) == FRAMES and coded(got) == set(names), coded(got))
        dmr = [p[DMR] for p in got]
        for source, frames in (("PCM", None), ("DMR", dmr)):
            for target, codec in (("DMR", C_DMR), ("M17", C_M17), ("PCM", USRP)):
                got = t.stream("P1", frames, codec)[1]
                check(f"{source} to {target} alone", len(got) == FRAMES and coded(got) == {source, target},
                      f"{len(got)} frames, {sorted(coded(got))}")


one_vocoder()
if len(sys.argv) > 1 and sys.argv[1]:
    one_codec(sys.argv[1])
    balance(sys.argv[1])
else:
    print("no codec plugin: balance left out")
sys.exit(check.failed)
