"""AllStar USRP endpoint (app_rpt chan_usrp / DVSwitch Analog_Bridge side).

urfd's [USRP] section has exactly one read-write endpoint: urfd sends to
IPAddress:TxPort (RUNNER_IP:32000) and receives on RxPort (34000). The client must
send *from* port 32000, urfd matches the client by address and port.

Packet (chan_usrp struct _chan_usrp_bufhdr, 32 bytes, network order fields):
  0  "USRP"
  4  seq       u32 BE
  8  memory    u32
  12 keyup     u32 BE  (byte 15 = 1 while transmitting)
  16 talkgroup u32
  20 type      u32 BE  (0 voice, 2 text/TLV ...); urfd before USRP-2 used byte 20
  24 mpxid     u32
  28 reserved  u32
  32 voice: 160 samples s16 in host order (little endian on x86/arm), 20 ms
Unkey: a bare 32 byte header with keyup 0.
"""
import struct
import time

import numpy as np

from base import UdpClient, Pacer, ConnectError

TYPE_VOICE = 0
TYPE_TEXT = 2
TLV_SET_INFO = 8


def header(seq, keyup, typ=TYPE_VOICE, talkgroup=0, type_be=True):
    h = bytearray(b"USRP" + struct.pack(">IIIIIII", seq, 0, 1 if keyup else 0, talkgroup, 0, 0, 0))
    if type_be:
        h[20:24] = struct.pack(">I", typ)
    else:   # what urfd wrote before USRP-2: the type in byte 20
        h[20:24] = bytes([typ, 0, 0, 0])
    return bytes(h)


class USRPClient(UdpClient):
    codec = "pcm"
    name = "usrp"

    def __init__(self, host, port=34000, callsign="ALLSTAR", module="A", local_port=32000, **kw):
        super().__init__(host, port, callsign=callsign, module=module, local_port=local_port, **kw)
        self.seq = 0
        self.rx_seen = 0
        self.texts = []
        self.unkeys = 0
        self.last_rx_seq = None

    def connect(self, timeout=5.0):
        # nothing to log in to: the endpoint is configured in urfd.ini
        self.start()
        return True

    def disconnect(self):
        self.stop()

    def handle(self, data, addr):
        if data[:4] != b"USRP" or len(data) < 32:
            self.unknown += 1
            return
        self.rx_seen += 1
        seq, _mem, keyup, _tg, typ = struct.unpack(">IIIII", data[4:24])
        typ_b20 = data[20]
        if self.last_rx_seq is not None and self.cur is not None and seq != self.last_rx_seq + 1:
            with self.lock:
                if self.cur is not None:
                    self.cur.lost += max(0, seq - self.last_rx_seq - 1)
        self.last_rx_seq = seq
        if len(data) == 32:
            if not keyup:
                self.unkeys += 1
                self.rx_end()
            return
        if len(data) != 352:
            self.unknown += 1
            return
        if (typ == TYPE_TEXT or typ_b20 == TYPE_TEXT) and data[32] == TLV_SET_INFO:
            ln = data[33]
            value = data[34:34 + ln]
            cs = value[12:].split(b"\0")[0].decode(errors="replace").strip()
            dmrid = int.from_bytes(value[0:3], "big")
            self.texts.append((cs, dmrid, typ, typ_b20))
            self.rx_begin(src=cs, dst=self.module, dmrid=dmrid, type_be=typ, type_b20=typ_b20)
            return
        if keyup and typ == TYPE_VOICE and typ_b20 == TYPE_VOICE:
            pcm = np.frombuffer(data[32:352], dtype="<i2").copy()
            self.rx_frame(pcm)
            return
        self.unknown += 1

    def send_text(self, callsign="", dmrid=0, tg=0, type_be=True):
        """TLV SET_INFO as DVSwitch sends it: id(3) repeater(4) tg(3) ts(1) cc(1) callsign\\0."""
        value = dmrid.to_bytes(3, "big") + b"\0" * 4 + tg.to_bytes(3, "big") + b"\0\0" + callsign.encode() + b"\0"
        body = bytes([TLV_SET_INFO, len(value)]) + value
        pkt = header(self.seq, False, TYPE_TEXT, type_be=type_be) + body.ljust(320, b"\0")
        self.seq += 1
        self.send(pkt)
        return pkt

    def send_pcm(self, pcm, end=True, text=None, gain=1.0, **kw):
        pcm = np.asarray(pcm, dtype=np.int16)
        if gain != 1.0:
            pcm = np.clip(pcm.astype(float) * gain, -32768, 32767).astype(np.int16)
        n = len(pcm) // 160
        if text:
            self.send_text(**text)
        p = Pacer(0.02)
        for i in range(n):
            chunk = pcm[i * 160:(i + 1) * 160].astype("<i2").tobytes()
            self.send(header(self.seq, True) + chunk)
            self.seq += 1
            p.wait()
        if end:
            self.unkey()
        return n

    def unkey(self):
        self.send(header(self.seq, False))
        self.seq += 1
