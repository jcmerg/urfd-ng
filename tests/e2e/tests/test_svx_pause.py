"""Group svxpause: urfd-a's [SvxReflector] linked to the runner, which plays an SvxReflector. A talker whose audio
pauses longer than SVX_TALKER_TIMEOUT, without a talker stop, is still the talker when the audio goes on (up to urfd
4.50.14 the rest went out under the link's own login callsign, cut to "DB0XYZ-"). tools/svxpause_run.sh points the
link at the runner, restarts urfd-a and follows its log into SVXPAUSE_LOG."""
import os
import re
import socket
import struct
import threading
import time

import audio
from base import Pacer
from clients import svx
from clients.svx import Reader, SvxClient, p16, p32, pstr

LOG = os.environ.get("SVXPAUSE_LOG", "")
TG = 9022


def opened():
    """The callsigns of the streams the link opened, from urfd's log."""
    try:
        text = open(LOG, errors="replace").read()
    except OSError:
        return []
    return re.findall(r"SvxReflector: stream opened for (\S+) ", text)


class FakeReflector:
    """Logs one node in (any password), and sends it a talker's messages and audio."""

    def __init__(self):
        self.srv = socket.create_server(("0.0.0.0", 5300))
        self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp.bind(("0.0.0.0", 5300))
        self.udp.settimeout(1.0)
        self.tcp = self.peer = self.login = None
        self.seq = 0
        self.stop = False

    def tcp_send(self, payload):
        self.tcp.sendall(p32(len(payload)) + payload)

    def _frame(self):
        def exact(n):
            buf = b""
            while len(buf) < n:
                chunk = self.tcp.recv(n - len(buf))
                if not chunk:
                    raise EOFError()
                buf += chunk
            return buf
        return exact(struct.unpack(">I", exact(4))[0])

    def wait_login(self, timeout=60):
        self.srv.settimeout(timeout)
        self.tcp, _ = self.srv.accept()
        self.tcp.settimeout(timeout)
        while True:
            msg = self._frame()
            t = struct.unpack_from(">H", msg)[0]
            if t == svx.PROTO_VER:
                self.tcp_send(p16(svx.AUTH_CHALLENGE) + pstr(b"n" * 20))
            elif t == svx.AUTH_RESPONSE:
                self.login = Reader(msg).str_()
                self.tcp_send(p16(svx.AUTH_OK))
                self.tcp_send(p16(svx.SERVER_INFO) + p16(0) + p16(1) + p16(0) + p16(1) + pstr("OPUS"))
                break
        end = time.monotonic() + timeout
        while self.peer is None and time.monotonic() < end:
            try:
                self.peer = self.udp.recvfrom(2048)[1]
            except socket.timeout:
                pass
        threading.Thread(target=self._heartbeats, daemon=True).start()
        return self.peer is not None

    def _heartbeats(self):
        while not self.stop:
            try:
                self.tcp_send(p16(svx.HEARTBEAT))
            except OSError:
                return
            time.sleep(5)

    def talker(self, start, callsign):
        self.tcp_send(p16(svx.TALKER_START if start else svx.TALKER_STOP) + p32(TG) + pstr(callsign))

    def send(self, type_, payload=b""):
        self.udp.sendto(p16(type_) + p16(1) + p16(self.seq) + payload, self.peer)
        self.seq = (self.seq + 1) & 0xFFFF

    def talk(self, frames):
        pacer = Pacer(0.02)
        for f in frames:
            self.send(svx.U_AUDIO, pstr(f))
            pacer.wait()


def test_pause_keeps_the_talker():
    assert LOG, "run through tools/svxpause_run.sh (SVXPAUSE_LOG)"
    r = FakeReflector()
    try:
        assert r.wait_login(), "no UDP from urfd-a's [SvxReflector]"
        assert r.login == "DB0XYZ-HS"
        time.sleep(1)
        frames = SvxClient("127.0.0.1").encode_pcm(audio.load_fixture("en_male")[:2 * audio.FS])
        r.talker(True, "DL1AAA")
        r.talk(frames)
        time.sleep(3.5)                 # the audio pauses, the talk goes on
        r.talk(frames)
        r.send(svx.U_FLUSH)
        r.talker(False, "DL1AAA")
        time.sleep(2)
        paused = opened()
        # audio nobody announced goes out under the link's callsign, without its suffix
        r.talk(frames)
        r.send(svx.U_FLUSH)
        time.sleep(2)
        unannounced = opened()[len(paused):]
        # and the next talker under their own
        r.talker(True, "DL1BBB-2")
        r.talk(frames)
        r.send(svx.U_FLUSH)
        r.talker(False, "DL1BBB-2")
        time.sleep(2)
        after = opened()[len(paused) + len(unannounced):]
    finally:
        r.stop = True
    assert (paused, unannounced, after) == (["DL1AAA", "DL1AAA"], ["DB0XYZ"], ["DL1BBB"])
