"""M17 reflector client (mrefd protocol, as M17 clients / mvoice / M17Gateway use it).

Control (UDP 17000):
  CONN + callsign(6, base-40) + module   -> ACKN / NACK
  LSTN + callsign(6) + module            listen-only link -> ACKN / NACK
  PING + reflector callsign(6)           from the reflector, answer PONG + own callsign
  DISC + callsign(6)                     unlink (the reflector answers "DISC")
Stream (54 bytes):
  "M17 " | stream id (2) | LSF: dst(6) src(6) TYPE(2) META(14) | frame number(2, bit 15 = EOS)
  | payload(16) | CRC-16 M17 (poly 0x5935, init 0xFFFF) over the 52 bytes before
  payload: c2_3200 = two 8 byte frames per 40 ms, c2_1600 = one 8 byte frame + 8 bytes data
Packet mode:
  "M17P" | LSF(28) | CRC(LSF) | type, data..., CRC(type+data)
"""
import time

import audio
from base import UdpClient, Pacer, ConnectError

ALPHABET = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/."
BROADCAST = b"\xff" * 6


def encode_callsign(cs):
    if cs == "@ALL":
        return BROADCAST
    v = 0
    for c in reversed(cs.upper()[:9]):
        v = v * 40 + ALPHABET.index(c)
    return v.to_bytes(6, "big")


def decode_callsign(b):
    v = int.from_bytes(b, "big")
    if v == 0xFFFFFFFFFFFF:
        return "@ALL"
    if v >= 40 ** 9:
        return f"#{v:012x}"
    s = ""
    while v:
        s += ALPHABET[v % 40]
        v //= 40
    return s


def _crc_table():
    tab = []
    for i in range(256):
        crc, c = 0, i << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x5935) if ((crc ^ c) & 0x8000) else (crc << 1)
            crc &= 0xFFFF
            c <<= 1
        tab.append(crc)
    return tab


_TAB = _crc_table()


def crc16(data):
    crc = 0xFFFF
    for b in data:
        crc = ((crc << 8) & 0xFFFF) ^ _TAB[((crc >> 8) ^ b) & 0xFF]
    return crc


# TYPE (pre 2.0 layout, what mrefd/urfd/M17 clients use on the network)
def lsf_type(codec="c2_3200", meta="text", can=0, stream=True):
    t = 1 if stream else 0
    if stream:
        t |= (2 if codec == "c2_3200" else 3) << 1
    else:
        t |= 1 << 1    # data
    t |= {"text": 0, "gnss": 1, "ecd": 2}.get(meta, 0) << 5
    t |= (can & 0xF) << 7
    return t


def text_meta_blocks(text):
    """Text META: control byte (upper nibble: blocks in use, lower: this block) + 13 bytes."""
    text = text.encode()[:52]
    n = max(1, (len(text) + 12) // 13)
    blocks = []
    for i in range(n):
        ctrl = (((1 << n) - 1) << 4) | (1 << i)
        blocks.append(bytes([ctrl]) + text[i * 13:(i + 1) * 13].ljust(13, b" "))
    return blocks


def gnss_meta(lat, lon):
    """GNSS META as urfd reads it (M17 2.0 layout): [0] source/station type, [1] bit7 valid,
    [3..5] latitude, [6..8] longitude, signed 24 bit fractions of 90 / 180 degrees."""
    m = bytearray(14)
    m[0] = 0x00
    m[1] = 0x80
    m[3:6] = (int(round(lat / 90.0 * 8388607)) & 0xFFFFFF).to_bytes(3, "big")
    m[6:9] = (int(round(lon / 180.0 * 8388607)) & 0xFFFFFF).to_bytes(3, "big")
    return bytes(m)


def decode_gnss(m):
    def s24(b):
        v = int.from_bytes(b, "big")
        return v - (1 << 24) if v & 0x800000 else v
    return 90.0 * s24(m[3:6]) / 8388607, 180.0 * s24(m[6:9]) / 8388607


class M17Client(UdpClient):
    codec = "c2_3200"
    name = "m17"

    def __init__(self, host, port=17000, callsign="DL1AAA", module="M", listen=False, codec="c2_3200", **kw):
        super().__init__(host, port, callsign=callsign, module=module, **kw)
        self.listen = listen
        self.codec = codec
        self.linked = False
        self.reply = None
        self.pings = 0
        self.answer_pings = True
        self.disc_received = 0
        self.packets = []          # received M17P (bytes)
        self.cur_sid = None
        self.last_fn = None
        self.bad_crc = 0
        self.rx_seen = 0

    # -- control ------------------------------------------------------------------
    def connect(self, timeout=5.0):
        self.start()
        self.reply = None
        tag = b"LSTN" if self.listen else b"CONN"
        self.send(tag + encode_callsign(self.callsign) + self.module.encode())
        t0 = time.monotonic()
        while time.monotonic() - t0 < timeout:
            if self.reply == "ACKN":
                self.linked = True
                return True
            if self.reply == "NACK":
                raise ConnectError(f"M17 {tag.decode()} {self.callsign} on {self.module}: NACK")
            time.sleep(0.05)
        raise ConnectError(f"M17 {tag.decode()} {self.callsign}: no answer")

    def disconnect(self, wait=1.0):
        self.reply = None
        try:
            self.send(b"DISC" + encode_callsign(self.callsign))
        except OSError:
            pass
        t0 = time.monotonic()
        while time.monotonic() - t0 < wait and self.reply != "DISC":
            time.sleep(0.05)
        self.linked = False
        got = self.reply == "DISC"
        self.stop()
        return got

    # -- receive ------------------------------------------------------------------
    def handle(self, data, addr):
        tag = data[:4]
        if tag in (b"ACKN", b"NACK") and len(data) == 4:
            self.reply = tag.decode()
            return
        if tag == b"PING" and len(data) == 10:
            self.pings += 1
            if self.answer_pings:
                self.send(b"PONG" + encode_callsign(self.callsign))
            return
        if tag == b"DISC":
            self.disc_received += 1
            self.reply = "DISC"
            self.linked = False
            self.debug(f"DISC {data.hex()}")
            return
        if tag == b"M17 " and len(data) == 54:
            self.rx_seen += 1
            self._stream(data)
            return
        if tag == b"M17P":
            self.packets.append((time.monotonic(), bytes(data)))
            return
        self.unknown += 1
        self.debug(f"unknown {data[:16].hex()} len {len(data)}")

    def _stream(self, d):
        if crc16(d[:52]) != int.from_bytes(d[52:54], "big"):
            self.bad_crc += 1
        sid = int.from_bytes(d[4:6], "big")
        dst = decode_callsign(d[6:12])
        src = decode_callsign(d[12:18])
        typ = int.from_bytes(d[18:20], "big")
        meta = d[20:34]
        fn = int.from_bytes(d[34:36], "big")
        payload = d[36:52]
        if sid != self.cur_sid or (self.cur is None and self.capturing):
            if sid != self.cur_sid and self.cur is not None:
                self.rx_end_unfinished()
            self.cur_sid = sid
            self.last_fn = None
            self.rx_begin(src=src.strip(), dst=dst.strip(), stream_id=sid, type=typ, text_blocks={}, metas=set(),
                          private=dst.strip() != "@ALL")
        with self.lock:
            s = self.cur
            if s is not None:
                if self.last_fn is not None:
                    gap = ((fn & 0x7FFF) - (self.last_fn & 0x7FFF)) % 0x8000 - 1
                    if gap > 0:
                        s.lost += gap * (2 if self.codec == "c2_3200" else 1)
                s.meta["type"] = typ
                s.meta.setdefault("frame_numbers", []).append(fn & 0x7FFF)
                msub = (typ >> 5) & 3
                s.meta["metas"].add(meta.hex())
                if msub == 0 and any(meta):
                    ctrl = meta[0]
                    for i in range(4):
                        if ctrl & (1 << i):
                            s.meta["text_blocks"][i] = meta[1:].decode(errors="replace")
                    blocks = s.meta["text_blocks"]
                    s.meta["text"] = "".join(blocks[k] for k in sorted(blocks)).rstrip()
                elif msub == 1:
                    s.meta["gnss"] = decode_gnss(meta)
        self.last_fn = fn
        if self.codec == "c2_3200":
            self.rx_frame(bytes(payload[:8]))
            self.rx_frame(bytes(payload[8:]))
        else:
            self.rx_frame(bytes(payload[:8]))
        if fn & 0x8000:
            self.rx_end()
            self.cur_sid = None

    def rx_end_unfinished(self):
        with self.lock:
            if self.cur is not None:
                self.streams.append(self.cur)
                self.cur = None

    def stop_capture(self):
        cap = super().stop_capture()
        for s in cap.streams:
            if isinstance(s.meta.get("metas"), set):
                s.meta["metas"] = sorted(s.meta["metas"])[:8]
            s.meta.pop("frame_numbers", None)
        return cap

    # -- send ---------------------------------------------------------------------
    def build_frame(self, sid, fn, payload, dst="@ALL", src=None, typ=None, meta=b"\0" * 14, eos=False):
        src = src or self.callsign
        typ = lsf_type(self.codec) if typ is None else typ
        f = bytearray(b"M17 ")
        f += sid.to_bytes(2, "big")
        f += encode_callsign(dst) if isinstance(dst, str) else dst
        f += encode_callsign(src) if isinstance(src, str) else src
        f += typ.to_bytes(2, "big")
        f += meta
        f += ((fn & 0x7FFF) | (0x8000 if eos else 0)).to_bytes(2, "big")
        f += payload
        f += crc16(f).to_bytes(2, "big")
        assert len(f) == 54
        return bytes(f)

    def payloads(self, frames):
        if self.codec == "c2_3200":
            return [frames[i] + frames[i + 1] for i in range(0, len(frames) - 1, 2)]
        return [f + b"\0" * 8 for f in frames]

    def send_frames(self, frames, dst="@ALL", src=None, text=None, gnss=None, can=0, end=True,
                    sid=None, eos_extra=False, corrupt_crc=False):
        """frames: vocoder frames (8 bytes); 40 ms packets."""
        sid = int(time.monotonic() * 1000) & 0xFFFF if sid is None else sid
        metas = [b"\0" * 14]
        mtype = "text"
        if text:
            metas = text_meta_blocks(text)
        if gnss:
            metas, mtype = [gnss_meta(*gnss)], "gnss"
        typ = lsf_type(self.codec, mtype, can)
        pl = self.payloads(frames)
        p = Pacer(0.04)
        for i, payload in enumerate(pl):
            last = end and i == len(pl) - 1
            meta = metas[(i // 6) % len(metas)]
            f = self.build_frame(sid, i, payload, dst=dst, src=src, typ=typ, meta=meta, eos=last)
            if corrupt_crc:
                f = f[:52] + bytes([f[52] ^ 0xFF, f[53]])
            self.send(f)
            p.wait()
        return sid

    def send_pcm(self, pcm, **kw):
        frames = audio.encode(self.codec, pcm)
        if self.codec == "c2_3200" and len(frames) % 2:
            frames = frames[:-1]
        self.send_frames(frames, **kw)
        return frames

    def send_packet(self, data, ptype=0x05, dst="@ALL", src=None):
        """Packet mode (M17P): SMS by default (type 0x05, text with a terminating zero)."""
        src = src or self.callsign
        lsf = bytearray()
        lsf += encode_callsign(dst) + encode_callsign(src)
        lsf += lsf_type(stream=False).to_bytes(2, "big")
        lsf += b"\0" * 14
        body = bytes([ptype]) + data
        pkt = b"M17P" + bytes(lsf) + crc16(lsf).to_bytes(2, "big") + body + crc16(body).to_bytes(2, "big")
        self.send(pkt)
        return pkt


class M17Reflector(M17Client):
    """Another M17 reflector (mrefd >= 1.0) interlinked with urfd: urfd connects to it, from its
    urfd.interlink; voice and texts carry the module in one more byte, both ways."""

    name = "m17peer"

    def __init__(self, host, port=17000, callsign="M17-TST", module="T", local_port=17001, **kw):
        super().__init__(host, port, callsign=callsign, module=module, local_port=local_port, **kw)
        self.voice = []

    def send(self, data):
        super().send(data + self.module.encode() if data[:4] in (b"M17 ", b"M17P") else data)

    def connect(self, timeout=20.0):
        self.start()
        t0 = time.monotonic()
        while not self.linked:
            if time.monotonic() - t0 > timeout:
                raise ConnectError(f"{self.callsign}: urfd does not connect")
            time.sleep(0.05)

    def disconnect(self):
        self.send(b"DISC" + encode_callsign(self.callsign))
        self.stop()

    def handle(self, data, addr):
        tag = data[:4]
        if tag == b"CONN" and len(data) == 37:
            self.send(b"ACKN" + encode_callsign(self.callsign) + data[10:])
        elif tag == b"PING" and len(data) == 10:
            self.send(b"PONG" + encode_callsign(self.callsign))
            self.linked = True      # urfd pings its peers only
        elif tag == b"M17 " and len(data) == 55:
            self.voice.append(bytes(data))
        elif tag == b"M17P":
            self.packets.append(bytes(data))
        else:
            self.unknown += 1
