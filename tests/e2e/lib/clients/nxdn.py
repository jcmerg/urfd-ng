"""NXDN network client (NXDNGateway <-> NXDNReflector style, UDP 41400).

Wire format (NXDNReflector, MMDVMHost NXDNNetwork; what urfd's NXDNProtocol.cpp speaks):

  poll      "NXDNP" + callsign(10) + dstId(2, BE)            17 bytes, every 5 s
  poll ack  the poll echoed (NXDNReflector and urfd)
  unlink    "NXDNU" + callsign(10) + dstId(2)                17 bytes
  data      "NXDND" + srcId(2) + dstId(2) + flags(1) + NXDN frame without FSW (33)  = 43
            flags: 0x01 group call, 0x02 data, 0x04 VCALL header, 0x08 TX_REL (end)
            frame: LICH(1) SACCH(4) payload(28)

LICH byte: RFCT(2)=RDCH, FCT(2) (0 = SACCH non-superframe i.e. header/terminator, 2 = SACCH
superframe i.e. voice), option(2) (0 = FACCH1 in both halves, 3 = 4 voice frames), direction(1),
parity(1) (set when the top nibble is 8 or B).
SACCH: struct(2) RAN(6) | 18 data bits | CRC-6 (poly 0x27, init 0x3F) over 26 bits.
In voice the four SACCH segments of a superframe (struct 3,2,1,0) carry the first 72 bits of
the VCALL layer 3 message. Header/terminator: FACCH1 = layer 3 message (VCALL 0x01 /
TX_REL 0x08, src at bytes 3/4, dst at 5/6) + CRC-12, in both 14-byte halves.
Voice payload: 4 x 49 raw AMBE+2 bits (on air these are the 72-bit FEC'd VCHs; MMDVMHost
strips the FEC for the network), frames 0/1 packed in bytes 15..28, 2/3 in 29..42.

Received voice is stored as 9-byte DMR AMBE+2 frames (codec 'dmr'), see ambe49.py.
"""
import threading
import time

import audio
from base import UdpClient, ConnectError, Pacer
from clients.ambe49 import get_bit, set_bit, ambe72_to_int49, int49_to_ambe72

RFCT_RDCH = 2
FCT_SACCH_NS = 0
FCT_SACCH_SS = 2
OPT_FACCH = 0
OPT_NONE = 3
MSG_VCALL = 0x01
MSG_TX_REL = 0x08
MSG_IDLE = 0x10
DMR_SILENCE = bytes.fromhex("b9e881526173002a6b")


def lich_byte(rfct, fct, opt, direction=0):
    v = ((rfct & 3) << 6) | ((fct & 3) << 4) | ((opt & 3) << 2) | ((direction & 1) << 1)
    if (v & 0xF0) in (0x80, 0xB0):
        v |= 1
    return v


def crc6(buf, nbits):
    crc = 0x3F
    for i in range(nbits):
        b1 = get_bit(buf, i)
        b2 = (crc >> 5) & 1
        crc = (crc << 1) & 0xFF
        if b1 ^ b2:
            crc ^= 0x27
    return crc & 0x3F


def crc12(buf, nbits):
    crc = 0xFFF
    for i in range(nbits):
        b1 = get_bit(buf, i)
        b2 = (crc >> 11) & 1
        crc = (crc << 1) & 0xFFFF
        if b1 ^ b2:
            crc ^= 0x80F
    return crc & 0xFFF


def sacch(ran, struct, data18):
    """4 bytes: struct/RAN, 18 data bits, CRC-6."""
    s = bytearray(4)
    s[0] = ((struct & 3) << 6) | (ran & 0x3F)
    for i in range(18):
        set_bit(s, 8 + i, get_bit(data18, i))
    c = crc6(s, 26)
    for i in range(6):
        set_bit(s, 26 + i, (c >> (5 - i)) & 1)
    return bytes(s)


def sacch_ok(s):
    c = crc6(s, 26)
    got = 0
    for i in range(6):
        got = (got << 1) | get_bit(s, 26 + i)
    return c == got


def layer3(msg, src, dst, group=True):
    l3 = bytearray(10)
    l3[0] = msg & 0x3F
    l3[2] = 0x20 if group else 0x80
    l3[3], l3[4] = src >> 8, src & 0xFF
    l3[5], l3[6] = dst >> 8, dst & 0xFF
    return bytes(l3)


def facch1_raw(l3):
    """80 bits layer 3 + CRC-12 + 4 tail bits = 12 bytes, padded to the 14-byte half."""
    b = bytearray(14)
    b[:10] = l3
    c = crc12(b, 80)
    for i in range(12):
        set_bit(b, 80 + i, (c >> (11 - i)) & 1)
    return bytes(b)


def pack_voice(frames4):
    """4 DMR 72-bit frames -> 28 bytes (4 x 49 bits, two per 14-byte half)."""
    out = bytearray(28)
    for k, f in enumerate(frames4):
        v = ambe72_to_int49(f)
        base = (k // 2) * 112 + (k % 2) * 49
        for i in range(49):
            set_bit(out, base + i, (v >> (48 - i)) & 1)
    return bytes(out)


def unpack_voice(p28):
    frames = []
    for k in range(4):
        base = (k // 2) * 112 + (k % 2) * 49
        v = 0
        for i in range(49):
            v = (v << 1) | get_bit(p28, base + i)
        frames.append(int49_to_ambe72(v))
    return frames


def cs10(s):
    return s.encode()[:10].ljust(10, b" ")


class NXDNClient(UdpClient):
    codec = "dmr"
    name = "nxdn"
    POLL_PERIOD = 5.0

    def __init__(self, host, port=41400, callsign="DL1AAA", module="A", nxdn_id=10001,
                 dst_id=None, dst_base=4000, ran=1, hdr_style="mmdvm", **kw):
        super().__init__(host, port, callsign=callsign, module=module, **kw)
        self.nxdn_id = nxdn_id
        self.dst_base = dst_base
        if dst_id is None:
            dst_id = dst_base + (ord(module) - ord("A") + 1) if module else 0
        self.dst_id = dst_id
        self.ran = ran
        self.hdr_style = hdr_style     # 'mmdvm' (real gateways) or 'urfd' (what urfd parses)
        self.connected = False
        self.ack = threading.Event()
        self.polls_sent = 0
        self.acks = 0
        self.last_poll = 0.0
        self.rx_raw = []        # (flags, lich, msgtype/None) per data packet, debugging
        self.other = []
        self._sacch_parts = {}

    # -- link --------------------------------------------------------------------
    def poll(self):
        self.send(b"NXDNP" + cs10(self.callsign) + bytes([self.dst_id >> 8 & 0xFF, self.dst_id & 0xFF]))
        self.polls_sent += 1
        self.last_poll = time.monotonic()

    def connect(self, timeout=5.0):
        self.start()
        self.ack.clear()
        t0 = time.monotonic()
        while time.monotonic() - t0 < timeout:
            self.poll()
            if self.ack.wait(1.0):
                self.connected = True
                return True
        raise ConnectError(f"NXDN: no poll reply from {self.addr} for {self.callsign}")

    def disconnect(self):
        if self.running:
            try:
                self.send(b"NXDNU" + cs10(self.callsign) + bytes([self.dst_id >> 8 & 0xFF, self.dst_id & 0xFF]))
            except OSError:
                pass
        self.connected = False
        self.stop()

    def tick(self):
        if self.connected and time.monotonic() - self.last_poll >= self.POLL_PERIOD:
            self.poll()

    # -- tx ----------------------------------------------------------------------
    def build_hdr(self, src, dst, ran, last=False):
        msg = MSG_TX_REL if last else MSG_VCALL
        lich = lich_byte(RFCT_RDCH, FCT_SACCH_NS, OPT_FACCH)
        flags = 0x01
        if self.hdr_style == "mmdvm":
            flags |= 0x08 if last else 0x04
        else:   # what urfd's IsValidDvHeaderPacket / IsValidDvLastFramePacket test for
            lich = 0x00
            flags |= 0x08 if last else 0x00
        s = sacch(ran, 0, bytes([MSG_IDLE, 0, 0]))
        f = facch1_raw(layer3(msg, src, dst))
        return (b"NXDND" + bytes([src >> 8, src & 0xFF, dst >> 8, dst & 0xFF, flags, lich])
                + s + f + f)

    def build_voice(self, src, dst, ran, frames4, seq):
        lich = lich_byte(RFCT_RDCH, FCT_SACCH_SS, OPT_NONE)
        l3 = layer3(MSG_VCALL, src, dst)
        part = seq % 4
        seg = bytearray(3)
        for i in range(18):
            set_bit(seg, i, get_bit(l3, 18 * part + i))
        s = sacch(ran, 3 - part, seg)
        return (b"NXDND" + bytes([src >> 8, src & 0xFF, dst >> 8, dst & 0xFF, 0x01, lich])
                + s + pack_voice(frames4))

    def send_pcm(self, pcm, **kw):
        return self.send_frames(audio.encode("dmr", pcm), **kw)

    def send_frames(self, frames, src_id=None, dst_id=None, ran=None, header=True, end=True,
                    pace=True):
        src = self.nxdn_id if src_id is None else src_id
        dst = self.dst_id if dst_id is None else dst_id
        ran = self.ran if ran is None else ran
        frames = list(frames)
        while len(frames) % 4:
            frames.append(DMR_SILENCE)
        pacer = Pacer(0.08)
        n = 0
        if header:
            self.send(self.build_hdr(src, dst, ran))
            n += 1
            pacer.wait()
        for k in range(len(frames) // 4):
            self.send(self.build_voice(src, dst, ran, frames[4 * k:4 * k + 4], k))
            n += 1
            if pace:
                pacer.wait()
        if end:
            self.send(self.build_hdr(src, dst, ran, last=True))
            n += 1
        return n

    # -- rx ----------------------------------------------------------------------
    def handle(self, data, addr):
        if data[:5] == b"NXDNP":
            self.acks += 1
            self.ack.set()
            return
        if data[:5] != b"NXDND" or len(data) != 43:
            self.other.append(data[:32])
            return
        src = (data[5] << 8) | data[6]
        dst = (data[7] << 8) | data[8]
        flags, lich = data[9], data[10]
        fct = (lich >> 4) & 3
        opt = (lich >> 2) & 3
        s = data[11:15]
        ran = s[0] & 0x3F
        st = s[0] >> 6
        ok = sacch_ok(s)
        if fct == FCT_SACCH_NS and opt == OPT_FACCH:
            l3 = data[15:25]
            msg = l3[0] & 0x3F
            self.rx_raw.append((flags, lich, msg))
            l3src, l3dst = (l3[3] << 8) | l3[4], (l3[5] << 8) | l3[6]
            if msg == MSG_VCALL:
                self.rx_begin(src=str(src), dst=str(dst), src_id=src, dst_id=dst, ran=ran,
                              flags=flags, lich=lich, l3_src=l3src, l3_dst=l3dst,
                              sacch_ok=ok, facch_crc_ok=self._facch_ok(data[15:29]),
                              facch_halves_equal=data[15:29] == data[29:43], header=True)
            elif msg == MSG_TX_REL or flags & 0x08:
                self.rx_meta(term_src_id=src, term_dst_id=dst, term_flags=flags,
                             term_l3_src=l3src, term_l3_dst=l3dst, term_ran=ran)
                self.rx_end()
            return
        self.rx_raw.append((flags, lich, None))
        with self.lock:
            new = self.cur is None
        if new:
            self.rx_begin(src=str(src), dst=str(dst), src_id=src, dst_id=dst, ran=ran,
                          flags=flags, lich=lich, header=False)
        for f in unpack_voice(data[15:43]):
            self.rx_frame(f, src=str(src), dst=str(dst))
        with self.lock:
            if self.cur is not None:
                m = self.cur.meta
                m["voice_lich"] = lich
                if not ok:
                    m["sacch_crc_errors"] = m.get("sacch_crc_errors", 0) + 1
                m.setdefault("sacch_struct", [])
                if len(m["sacch_struct"]) < 16:
                    m["sacch_struct"].append(st)
                if ran != m.get("ran"):
                    m["voice_ran"] = ran
                if src != m.get("src_id"):
                    m["voice_src_changed"] = src
                # reassemble the layer 3 from the superframe (struct 3,2,1,0)
                parts = self._sacch_parts
                parts[3 - st] = bytes(s[1:4])
                if st == 0 and len(parts) == 4:
                    l3 = bytearray(9)
                    for p in range(4):
                        for i in range(18):
                            set_bit(l3, 18 * p + i, get_bit(parts[p], i))
                    m["sacch_l3_msg"] = l3[0] & 0x3F
                    m["sacch_l3_src"] = (l3[3] << 8) | l3[4]
                    m["sacch_l3_dst"] = (l3[5] << 8) | l3[6]
                    self._sacch_parts = {}

    @staticmethod
    def _facch_ok(half):
        c = crc12(half, 80)
        got = 0
        for i in range(12):
            got = (got << 1) | get_bit(half, 80 + i)
        return c == got
