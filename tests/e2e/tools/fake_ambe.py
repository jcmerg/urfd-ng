#!/usr/bin/env python3
"""fake_ambe -- a pretend DVSI AMBE stick on a pseudo terminal, for testing tcd's
device handling without real hardware.

    fake_ambe.py <by-id name> [--answer-voice SECONDS] [--prodid AMBE3000R] [--tty ttyUSB9]
                 [--channels 3]

Creates a pty, links /dev/serial/by-id/<by-id name> to it (tcd finds AMBE devices
there by their USB name) and answers the setup like a DV3000: reset -> ready,
parity mode, product id, version, channel configuration. Voice packets (channel or
speech data) are answered with silence of the other kind for --answer-voice
seconds after the first one (default 0), then nothing at all any more, not even
a reset: a hung chip.

--channels 3 makes it a DV3003 (product id AMBE3003F unless --prodid says else):
voice packets carry their channel, the answers too. Every 2 s with traffic it
prints the voice packets per channel ("ch0 dec 25 enc 0": AMBE in, PCM in), so a
test sees which channels tcd used.

A speech packet may carry the encoder's modes behind its samples (CMODE, 0x02 and
16 bits), which the chips keep until the next one: the state has the mode each
channel is at ("cmode", 0x1000 at first) and the speech packets that came at each
("modes": {"1000": 25}).

--control PORT takes commands on that UDP port and answers each with the counts
and the state as JSON: "stats", "unplug" (the pty and its links go away),
"plug" (a new pty under the same name), "hang" (no answers at all), "answer"
(answers again). The ambe test group drives the pretend stick with them.

Exits on SIGTERM.
"""
import argparse
import json
import os
import pty
import select
import socket
import struct
import sys
import time
import tty

HDR, CTRL, CHAN, SPEECH = 0x61, 0x00, 0x01, 0x02
RESET, READY, PARITYMODE, PRODID, VERSTRING = 0x33, 0x39, 0x3F, 0x30, 0x31
ECMODE, DCMODE, RATEP, CHANFMT, SPCHFMT, GAIN, INIT, COMPAND, CMODE = 0x05, 0x06, 0x0A, 0x15, 0x16, 0x4B, 0x0B, 0x32, 0x02


def packet(ptype, payload):
    return bytes([HDR]) + struct.pack(">H", len(payload)) + bytes([ptype]) + payload


def open_port(name, tty_name):
    """a new pty, linked like udev: by-id/<name> -> ../../<tty>, and that node is the pty"""
    master, slave = pty.openpty()
    tty.setraw(slave)
    node = os.ttyname(slave)
    os.makedirs("/dev/serial/by-id", exist_ok=True)
    link, alias = f"/dev/serial/by-id/{name}", f"/dev/{tty_name}"
    for p in (link, alias):
        if os.path.lexists(p):
            os.unlink(p)
    os.symlink(node, alias)
    os.symlink(f"../../{tty_name}", link)
    print(f"fake_ambe: {link} -> {alias} -> {node}", flush=True)
    # only tcd keeps the slave open, so its last close clears TIOCEXCL as on a real port
    os.close(slave)
    return master


def close_port(master, name, tty_name):
    """unplugged: the pty is gone and so are its links"""
    os.close(master)
    for p in (f"/dev/serial/by-id/{name}", f"/dev/{tty_name}"):
        if os.path.lexists(p):
            os.unlink(p)
    print("fake_ambe: unplugged", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("name")
    ap.add_argument("--answer-voice", type=float, default=0.0)
    ap.add_argument("--prodid", default=None)
    ap.add_argument("--channels", type=int, choices=(1, 3), default=1)
    ap.add_argument("--tty", default="ttyUSB9", help="the /dev node name the by-id link points to")
    ap.add_argument("--control", type=int, default=0,
                    help="UDP port for commands: stats, unplug, plug, hang, answer")
    a = ap.parse_args()
    if a.prodid is None:
        a.prodid = "AMBE3003F" if a.channels == 3 else "AMBE3000R"

    master = open_port(a.name, a.tty)
    ctl = None
    if a.control:
        ctl = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        ctl.bind(("0.0.0.0", a.control))

    buf = b""
    first_voice = None
    answered = ignored = 0
    hung = False    # by the control: answers nothing, not even a reset
    counts = [[0, 0] for _ in range(a.channels)]   # per channel: AMBE in (decode), PCM in (encode)
    cmode = [0x1000] * a.channels
    modes = [{} for _ in range(a.channels)]
    shown, last_show = None, time.monotonic()
    while True:
        r, _, _ = select.select([x for x in (master, ctl) if x is not None], [], [], 1.0)
        if time.monotonic() - last_show >= 2.0:
            last_show = time.monotonic()
            now_counts = [tuple(c) for c in counts]
            if now_counts != shown:
                shown = now_counts
                print("fake_ambe: " + ", ".join(f"ch{i} dec {d} enc {e}" for i, (d, e) in enumerate(now_counts)), flush=True)
        if ctl is not None and ctl in r:
            cmd, peer = ctl.recvfrom(256)
            cmd = cmd.decode(errors="replace").strip()
            if cmd == "unplug" and master is not None:
                close_port(master, a.name, a.tty)
                master, buf = None, b""
            elif cmd == "plug" and master is None:
                master, buf = open_port(a.name, a.tty), b""
            elif cmd in ("hang", "answer"):
                hung = cmd == "hang"
                ignored = 0
                first_voice = None
                print(f"fake_ambe: {'hangs' if hung else 'answers again'}", flush=True)
            reply = {"counts": counts, "cmode": cmode, "modes": modes, "plugged": master is not None, "hung": hung or bool(ignored)}
            ctl.sendto(json.dumps(reply).encode(), peer)
        if master is None or master not in r:
            continue
        try:
            data = os.read(master, 4096)
        except OSError:
            time.sleep(0.2)   # no reader on the slave side right now
            continue
        buf += data
        while True:
            i = buf.find(bytes([HDR]))
            if i < 0:
                buf = b""
                break
            buf = buf[i:]
            if len(buf) < 4:
                break
            n = struct.unpack(">H", buf[1:3])[0]
            if len(buf) < 4 + n:
                break
            ptype, payload, buf = buf[3], buf[4:4 + n], buf[4 + n:]
            out = None
            if ignored or hung:      # hung: answers nothing any more, not even a reset
                continue
            if ptype == CTRL and payload:
                f = payload[0]
                if f == RESET:
                    out = packet(CTRL, bytes([READY]))
                elif f == PARITYMODE:
                    out = packet(CTRL, bytes([PARITYMODE, 0]))
                elif f == PRODID:
                    out = packet(CTRL, bytes([PRODID]) + a.prodid.encode() + b"\0")
                elif f == VERSTRING:
                    out = packet(CTRL, bytes([VERSTRING]) + b"V120.E100.XXXX.C106.G514.R009.FAKE\0")
                elif 0x40 <= f <= 0x42 and len(payload) >= 3 and payload[1] == COMPAND:   # channel, COMPAND, value
                    out = packet(CTRL, bytes([f, 0, COMPAND, 0]))   # as the chips answer: channel, status, field, status
                elif 0x40 <= f <= 0x42:
                    out = packet(CTRL, bytes([f, 0, ECMODE, 0, DCMODE, 0, RATEP, 0, CHANFMT, 0, SPCHFMT, 0, GAIN, 0, INIT, 0]))
                print(f"fake_ambe: control 0x{f:02x} -> {'answer' if out else 'no answer'}", flush=True)
            elif ptype in (CHAN, SPEECH):
                ch = payload[0] - 0x40 if a.channels == 3 else 0
                if not 0 <= ch < a.channels:
                    print(f"fake_ambe: voice packet for no channel: {payload[:4].hex()}", flush=True)
                    continue
                counts[ch][0 if ptype == CHAN else 1] += 1
                if ptype == SPEECH:
                    # the samples: a count byte, then 16 bits each (8 companded)
                    at = 3 if a.channels == 3 else 2
                    for width in (2, 1):
                        if len(payload) == at + 160 * width + 3 and payload[-3] == CMODE:
                            cmode[ch] = struct.unpack(">H", payload[-2:])[0]
                    key = f"{cmode[ch]:04x}"
                    modes[ch][key] = modes[ch].get(key, 0) + 1
                now = time.monotonic()
                if first_voice is None:
                    first_voice = now
                    print("fake_ambe: first voice packet", flush=True)
                if now - first_voice < a.answer_voice:
                    pre = bytes([0x40 + ch]) if a.channels == 3 else b""
                    if ptype == CHAN:   # AMBE in: 160 samples of silence out
                        out = packet(SPEECH, pre + bytes([0x00, 0xA0]) + bytes(320))
                    else:               # PCM in: 72 bits of silence out
                        out = packet(CHAN, pre + bytes([0x01, 72]) + bytes(9))
                    answered += 1
                else:
                    ignored += 1
                    if ignored == 1:
                        print(f"fake_ambe: silent now (answered {answered} voice packets)", flush=True)
            if out:
                os.write(master, out)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(0)
