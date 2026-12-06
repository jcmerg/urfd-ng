"""P25 network client as P25Gateway talks to a P25Reflector (and urfd's P25 port).

Wire format (P25Clients / MMDVMHost P25Network):
  poll    0xF0 + callsign (10 bytes, space padded)   every 5 s, the reflector echoes it
  unlink  0xF1 + callsign (10 bytes)
  voice   one datagram per 20 ms IMBE frame, records 0x62..0x6A (LDU1) and
          0x6B..0x73 (LDU2), each with the 11 byte IMBE frame at a fixed offset;
          0x65 carries the destination (TG) and 0x66 the source id (3 bytes each)
  end     0x80 + 16 zero bytes (TDU)
P25 has no module selection: urfd links every P25 client to [P25] AutoLinkModule.
"""
import time

import audio
from base import UdpClient, Pacer, ConnectError

# record templates as P25Network sends them (MMDVMHost)
REC = {
    0x62: bytes([0x62, 0x02, 0x02, 0x0C, 0x0B, 0x12, 0x64, 0x00, 0x00, 0x80, 0x00] + [0] * 11),
    0x63: bytes([0x63] + [0] * 12 + [0x02]),
    0x64: bytes([0x64] + [0] * 15 + [0x02]),
    0x65: bytes([0x65] + [0] * 15 + [0x02]),
    0x66: bytes([0x66] + [0] * 15 + [0x02]),
    0x67: bytes([0x67, 0xF0, 0x9D, 0x6A] + [0] * 12 + [0x02]),
    0x68: bytes([0x68, 0x19, 0xD4, 0x26] + [0] * 12 + [0x02]),
    0x69: bytes([0x69, 0xE0, 0xEB, 0x7B] + [0] * 12 + [0x02]),
    0x6A: bytes([0x6A, 0x00, 0x00, 0x02] + [0] * 12),
    0x6B: bytes([0x6B, 0x02, 0x02, 0x0C, 0x0B, 0x12, 0x64, 0x00, 0x00, 0x80, 0x00] + [0] * 11),
    0x6C: bytes([0x6C] + [0] * 12 + [0x02]),
    0x6D: bytes([0x6D] + [0] * 15 + [0x02]),
    0x6E: bytes([0x6E] + [0] * 15 + [0x02]),
    0x6F: bytes([0x6F] + [0] * 15 + [0x02]),
    0x70: bytes([0x70] + [0] * 15 + [0x02]),
    0x71: bytes([0x71, 0xAC, 0xB8, 0xA4] + [0] * 12 + [0x02]),
    0x72: bytes([0x72, 0x9B, 0xDC, 0x75] + [0] * 12 + [0x02]),
    0x73: bytes([0x73, 0x00, 0x00, 0x02] + [0] * 12),
}
OFFSET = {0x62: 10, 0x63: 1, 0x64: 5, 0x65: 5, 0x66: 5, 0x67: 5, 0x68: 5, 0x69: 5, 0x6A: 4,
          0x6B: 10, 0x6C: 1, 0x6D: 5, 0x6E: 5, 0x6F: 5, 0x70: 5, 0x71: 5, 0x72: 5, 0x73: 4}
SEQ = [0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A,
       0x6B, 0x6C, 0x6D, 0x6E, 0x6F, 0x70, 0x71, 0x72, 0x73]
TDU = bytes([0x80] + [0] * 16)


def build_record(i, imbe, src_id=0, dst_id=0):
    t = SEQ[i % 18]
    b = bytearray(REC[t])
    o = OFFSET[t]
    b[o:o + 11] = imbe
    if t == 0x65:
        b[1:4] = dst_id.to_bytes(3, "big")
    elif t == 0x66:
        b[1:4] = src_id.to_bytes(3, "big")
    return bytes(b)


class P25Client(UdpClient):
    codec = "imbe"
    name = "p25"

    def __init__(self, host, port=41000, callsign="DL1AAA", module="A", src_id=1234001, dst_id=9001,
                 poll_interval=5.0, **kw):
        super().__init__(host, port, callsign=callsign, module=module, **kw)
        self.src_id, self.dst_id = src_id, dst_id
        self.poll_interval = poll_interval
        self.polls_answered = 0
        self.last_poll = 0.0
        self.linked = False
        self.polling = True
        self.rx_seen = 0          # all voice datagrams seen (also outside captures)

    def _cs10(self):
        return self.callsign.encode().ljust(10, b" ")[:10]

    def poll(self):
        self.send(b"\xF0" + self._cs10())
        self.last_poll = time.monotonic()

    def connect(self, timeout=5.0):
        self.start()
        n0 = self.polls_answered
        self.poll()
        t0 = time.monotonic()
        while time.monotonic() - t0 < timeout:
            if self.polls_answered > n0:
                self.linked = True
                return True
            time.sleep(0.05)
        raise ConnectError(f"P25 poll for {self.callsign} not answered")

    def disconnect(self):
        self.polling = False
        try:
            self.send(b"\xF1" + self._cs10())
        except OSError:
            pass
        self.linked = False
        time.sleep(0.1)
        self.stop()

    def tick(self):
        if self.linked and self.polling and time.monotonic() - self.last_poll >= self.poll_interval:
            self.poll()

    def handle(self, data, addr):
        t = data[0]
        if t == 0xF0 and len(data) == 11:
            self.polls_answered += 1
            return
        if t == 0xF1:
            self.debug("unlink echoed")
            return
        if t == 0x80:
            self.rx_seen += 1
            self.debug("TDU")
            self.rx_end()
            return
        if t in OFFSET:
            self.rx_seen += 1
            o = OFFSET[t]
            if len(data) < o + 11:
                self.debug(f"short record {data.hex()}")
                return
            if self.cur is None and self.capturing:
                self.rx_begin(src="", dst="", first_record=hex(t))
            if t == 0x65:
                self.rx_meta(dst_id=int.from_bytes(data[1:4], "big"))
                with self.lock:
                    if self.cur is not None:
                        self.cur.dst = str(int.from_bytes(data[1:4], "big"))
            elif t == 0x66:
                sid = int.from_bytes(data[1:4], "big")
                self.rx_meta(src_id=sid)
                with self.lock:
                    if self.cur is not None:
                        self.cur.src = str(sid)
            self.rx_frame(bytes(data[o:o + 11]))
            return
        self.unknown += 1
        self.debug(f"unknown {data.hex()}")

    def send_frames(self, frames, end=True, src_id=None, dst_id=None):
        src_id = self.src_id if src_id is None else src_id
        dst_id = self.dst_id if dst_id is None else dst_id
        p = Pacer(0.02)
        for i, f in enumerate(frames):
            self.send(build_record(i, f, src_id, dst_id))
            p.wait()
        if end:
            self.send(TDU)

    def send_pcm(self, pcm, end=True, **kw):
        frames = audio.encode("imbe", pcm)
        self.send_frames(frames, end=end, **kw)
        return frames
