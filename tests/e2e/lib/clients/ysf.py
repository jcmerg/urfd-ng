"""Yaesu System Fusion network client (YSFGateway/YSFReflector style, UDP 42000).

Wire format (YSFReflector / MMDVMHost YSFNetwork, the format urfd's YSFProtocol.cpp speaks):

  poll      "YSFP" + callsign(10)                                   14 bytes, every 5 s
  poll ack  "YSFP" + "REFLECTOR "                                    14 bytes (urfd)
  unlink    "YSFU" + callsign(10)                                   14 bytes
  data      "YSFD" + gateway(10) + source(10) + dest(10) + ctr(1) + YSF frame(120)  = 155
            ctr = (packet counter << 1) | end-of-transmission bit (MMDVMHost)
  YSF frame: sync(5) D4 71 C9 63 4D, FICH(25), payload(90)

FICH: 32 bits (FI CS CM BN | BT FN FT | Dev MR VoIP DT | SQL DG-ID(7)) + CRC-CCITT
(inverted, big endian) -> 4x Golay(24,12) -> rate 1/2 K=5 convolution (100 bits incl.
4 tail bits) -> 20x5 block interleave -> 200 bits.

Payload V/D mode 2 (DT=2): 5x [DCH 40 bits | VCH 104 bits]. DCH: 10 bytes of text per frame
(whitened, CRC, convolution, 20x5 interleave, spread 5 bytes per block): FN0 dest, FN1 src,
FN2 downlink, FN3 uplink, FN4/5 rem, FN6/7 DT. VCH: 49 AMBE+2 bits as A(12)x3, B(12)x3,
C[0:3]x3, C[3:25] once, 1 pad bit -> whitened -> 26x4 interleave.

Header/terminator (FI 0/2): payload in "FR mode": CSD1 (dest+src) and CSD2 (down+up), each
20 bytes whitened + CRC + convolution (180 steps) + 20x9 interleave, data1 in the first 9
bytes and data2 in the last 9 bytes of each 18-byte block.

Received voice is stored as 9-byte DMR AMBE+2 frames (codec 'dmr'), see ambe49.py.
"""
import threading
import time

import audio
import ysf_vw
from base import UdpClient, ConnectError, Pacer
from clients.ambe49 import (get_bit, set_bit, golay24, ambe72_to_abc, abc_to_ambe72,
                            ambe72_to_int49)

YSF_SYNC = bytes([0xD4, 0x71, 0xC9, 0x63, 0x4D])
WHITENING = bytes([0x93, 0xD7, 0x51, 0x21, 0x9C, 0x2F, 0x6C, 0xD0, 0xEF, 0x0F,
                   0xF8, 0x3D, 0xF1, 0x73, 0x20, 0x94, 0xED, 0x1E, 0x7C, 0xD8])
FI_HEADER, FI_COMM, FI_TERM = 0, 1, 2
DT_VD1, DT_DATA_FR, DT_VD2, DT_VOICE_FR = 0, 1, 2, 3
MR_BUSY = 2
DMR_SILENCE = bytes.fromhex("b9e881526173002a6b")

INTERLEAVE_26_4 = [(i % 26) * 4 + i // 26 for i in range(104)]
INTERLEAVE_5_20 = [(i % 5) * 40 + (i // 5) * 2 for i in range(100)]
INTERLEAVE_9_20 = [(i % 9) * 40 + (i // 9) * 2 for i in range(180)]


# ---------------------------------------------------------------- primitives

def crc_ccitt(data):
    """CRC-16/CCITT (poly 0x1021, init 0, inverted) as MMDVM's addCCITT162."""
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else (crc << 1)
            crc &= 0xFFFF
    crc ^= 0xFFFF
    return bytes([crc >> 8, crc & 0xFF])


def bytes_to_bits(b, n=None):
    bits = [(x >> (7 - i)) & 1 for x in b for i in range(8)]
    return bits if n is None else bits[:n]


def bits_to_bytes(bits):
    out = bytearray((len(bits) + 7) // 8)
    for i, v in enumerate(bits):
        if v:
            out[i >> 3] |= 0x80 >> (i & 7)
    return bytes(out)


def conv_encode(bits):
    d1 = d2 = d3 = d4 = 0
    out = []
    for d in bits:
        out.append(d ^ d3 ^ d4)
        out.append(d ^ d1 ^ d2 ^ d4)
        d1, d2, d3, d4 = d, d1, d2, d3
    return out


# state s = d1<<3 | d2<<2 | d3<<1 | d4
_TRANS = []
for _s in range(16):
    _d1, _d2, _d3, _d4 = (_s >> 3) & 1, (_s >> 2) & 1, (_s >> 1) & 1, _s & 1
    row = []
    for _d in (0, 1):
        g1 = _d ^ _d3 ^ _d4
        g2 = _d ^ _d1 ^ _d2 ^ _d4
        ns = (_d << 3) | (_d1 << 2) | (_d2 << 1) | _d3
        row.append((ns, g1, g2))
    _TRANS.append(row)


def viterbi_decode(sym):
    """Hard decision Viterbi for the YSF K=5 code. sym: list of 2*n bits -> (n bits, errors)."""
    n = len(sym) // 2
    INF = 1 << 30
    metric = [0] + [INF] * 15
    hist = []
    for k in range(n):
        s0, s1 = sym[2 * k], sym[2 * k + 1]
        new = [INF] * 16
        back = [None] * 16
        for s in range(16):
            m = metric[s]
            if m >= INF:
                continue
            for d in (0, 1):
                ns, g1, g2 = _TRANS[s][d]
                mm = m + (g1 != s0) + (g2 != s1)
                if mm < new[ns]:
                    new[ns] = mm
                    back[ns] = (s, d)
        metric = new
        hist.append(back)
    s = 0 if metric[0] < INF else min(range(16), key=lambda i: metric[i])
    errs = metric[s]
    out = []
    for k in range(n - 1, -1, -1):
        ps, d = hist[k][s]
        out.append(d)
        s = ps
    out.reverse()
    return out, errs


# ---------------------------------------------------------------- FICH

def fich_encode(fi=FI_COMM, cs=2, cm=0, bn=0, bt=0, fn=0, ft=7, dev=0, mr=MR_BUSY, voip=0,
                dt=DT_VD2, sql=0, dgid=0):
    f = bytearray(6)
    f[0] = ((fi & 3) << 6) | ((cs & 3) << 4) | ((cm & 3) << 2) | (bn & 3)
    f[1] = ((bt & 3) << 6) | ((fn & 7) << 3) | (ft & 7)
    f[2] = (0x40 if dev else 0) | ((mr & 7) << 3) | (0x04 if voip else 0) | (dt & 3)
    f[3] = (0x80 if sql else 0) | (dgid & 0x7F)
    f[4:6] = crc_ccitt(f[:4])
    words = [(f[0] << 4) | (f[1] >> 4), ((f[1] & 0x0F) << 8) | f[2],
             (f[3] << 4) | (f[4] >> 4), ((f[4] & 0x0F) << 8) | f[5]]
    bits = []
    for w in words:
        c = golay24(w)
        bits += [(c >> (23 - i)) & 1 for i in range(24)]
    bits += [0, 0, 0, 0]
    conv = conv_encode(bits)
    out = bytearray(25)
    for i in range(100):
        n = INTERLEAVE_5_20[i]
        set_bit(out, n, conv[2 * i])
        set_bit(out, n + 1, conv[2 * i + 1])
    return bytes(out)


def fich_decode(b):
    sym = []
    for i in range(100):
        n = INTERLEAVE_5_20[i]
        sym += [get_bit(b, n), get_bit(b, n + 1)]
    bits, errs = viterbi_decode(sym)
    words = []
    for w in range(4):
        v = 0
        for i in range(24):
            v = (v << 1) | bits[24 * w + i]
        words.append(v >> 12)          # data bits of Golay(24,12), no correction needed on IP
    f = bytes([words[0] >> 4, ((words[0] & 0xF) << 4) | (words[1] >> 8), words[1] & 0xFF,
               words[2] >> 4, ((words[2] & 0xF) << 4) | (words[3] >> 8), words[3] & 0xFF])
    ok = crc_ccitt(f[:4]) == f[4:6]
    return {
        "ok": ok, "conv_errors": errs, "raw": f[:4].hex(),
        "fi": f[0] >> 6, "cs": (f[0] >> 4) & 3, "cm": (f[0] >> 2) & 3, "bn": f[0] & 3,
        "bt": f[1] >> 6, "fn": (f[1] >> 3) & 7, "ft": f[1] & 7,
        "dev": (f[2] >> 6) & 1, "mr": (f[2] >> 3) & 7, "voip": (f[2] >> 2) & 1, "dt": f[2] & 3,
        "sql": f[3] >> 7, "dgid": f[3] & 0x7F,
    }


# ---------------------------------------------------------------- payload

def _dch_encode(text, nbytes, table):
    """whiten + CRC + tail + convolution + interleave. nbytes = 10 (VD2) or 20 (FR)."""
    d = bytes(a ^ b for a, b in zip(text[:nbytes].ljust(nbytes, b" "), WHITENING))
    d = d + crc_ccitt(d)
    bits = bytes_to_bits(d) + [0, 0, 0, 0]
    conv = conv_encode(bits)
    out = bytearray(len(conv) // 8)
    for i in range(len(conv) // 2):
        n = table[i]
        set_bit(out, n, conv[2 * i])
        set_bit(out, n + 1, conv[2 * i + 1])
    return bytes(out)


def _dch_decode(b, nbytes, table):
    sym = []
    for i in range(len(table)):
        n = table[i]
        sym += [get_bit(b, n), get_bit(b, n + 1)]
    bits, errs = viterbi_decode(sym)
    d = bits_to_bytes(bits[: (nbytes + 2) * 8])
    ok = crc_ccitt(d[:nbytes]) == d[nbytes:nbytes + 2]
    text = bytes(a ^ b for a, b in zip(d[:nbytes], WHITENING))
    return text, ok


def vch_encode(frame72):
    a, b, c = ambe72_to_abc(frame72)
    vch = bytearray(13)
    for i in range(12):
        s = (a >> (11 - i)) & 1
        for k in range(3):
            set_bit(vch, 3 * i + k, s)
    for i in range(12):
        s = (b >> (11 - i)) & 1
        for k in range(3):
            set_bit(vch, 3 * (i + 12) + k, s)
    for i in range(3):
        s = (c >> (24 - i)) & 1
        for k in range(3):
            set_bit(vch, 3 * (i + 24) + k, s)
    for i in range(22):
        set_bit(vch, 81 + i, (c >> (21 - i)) & 1)
    for i in range(13):
        vch[i] ^= WHITENING[i]
    out = bytearray(13)
    for i in range(104):
        set_bit(out, INTERLEAVE_26_4[i], get_bit(vch, i))
    return bytes(out)


def vch_decode(b):
    """13 bytes -> (9-byte DMR frame, repetition disagreements)."""
    vch = bytearray(13)
    for i in range(104):
        set_bit(vch, i, get_bit(b, INTERLEAVE_26_4[i]))
    for i in range(13):
        vch[i] ^= WHITENING[i]
    bad = 0

    def vote(i):
        nonlocal bad
        t = get_bit(vch, 3 * i) + get_bit(vch, 3 * i + 1) + get_bit(vch, 3 * i + 2)
        if t not in (0, 3):
            bad += 1
        return 1 if t >= 2 else 0
    a = 0
    for i in range(12):
        a = (a << 1) | vote(i)
    bb = 0
    for i in range(12):
        bb = (bb << 1) | vote(i + 12)
    c = 0
    for i in range(3):
        c = (c << 1) | vote(i + 24)
    for i in range(22):
        c = (c << 1) | get_bit(vch, 81 + i)
    return abc_to_ambe72(a, bb, c), bad


def vd2_payload(frames5, dch_text):
    """5 DMR 72-bit frames + 10 bytes DCH text -> 90 byte payload."""
    dch = _dch_encode(dch_text, 10, INTERLEAVE_5_20)
    out = bytearray(90)
    for j in range(5):
        out[18 * j:18 * j + 5] = dch[5 * j:5 * j + 5]
        out[18 * j + 5:18 * j + 18] = vch_encode(frames5[j])
    return bytes(out)


def vd2_decode(payload):
    dch = b"".join(payload[18 * j:18 * j + 5] for j in range(5))
    text, ok = _dch_decode(dch, 10, INTERLEAVE_5_20)
    frames, bad = [], 0
    for j in range(5):
        f, e = vch_decode(payload[18 * j + 5:18 * j + 18])
        frames.append(f)
        bad += e
    return frames, text, ok, bad


def fr_payload(csd1, csd2):
    """Header/terminator payload: CSD1 (dest 10 + src 10), CSD2 (down 10 + up 10)."""
    d1 = _dch_encode(csd1, 20, INTERLEAVE_9_20)
    d2 = _dch_encode(csd2, 20, INTERLEAVE_9_20)
    out = bytearray(90)
    for j in range(5):
        out[18 * j:18 * j + 9] = d1[9 * j:9 * j + 9]
        out[18 * j + 9:18 * j + 18] = d2[9 * j:9 * j + 9]
    return bytes(out)


def fr_decode(payload):
    d1 = b"".join(payload[18 * j:18 * j + 9] for j in range(5))
    d2 = b"".join(payload[18 * j + 9:18 * j + 18] for j in range(5))
    t1, ok1 = _dch_decode(d1, 20, INTERLEAVE_9_20)
    t2, ok2 = _dch_decode(d2, 20, INTERLEAVE_9_20)
    return t1, ok1, t2, ok2


def cs10(s):
    return s.encode()[:10].ljust(10, b" ") if isinstance(s, str) else bytes(s)[:10].ljust(10, b" ")


def txt(b):
    return b.decode("latin-1").rstrip(" \x00")


# ---------------------------------------------------------------- client

class YSFClient(UdpClient):
    codec = "dmr"
    name = "ysf"
    POLL_PERIOD = 5.0

    def __init__(self, host, port=42000, callsign="DL1AAA", module="A", dgid=0,
                 gateway=None, **kw):
        super().__init__(host, port, callsign=callsign, module=module, **kw)
        self.dgid = dgid
        self.gateway = gateway or callsign
        self.connected = False
        self.ack = threading.Event()
        self.polls_sent = 0
        self.acks = 0
        self.last_poll = 0.0
        self.counter = 0
        self.rx_fich = []       # (fi, fn, ft, dgid) of all received YSFD, for debugging
        self.other = []         # non YSFD/YSFP packets
        self._last_rx_voice = 0.0

    # -- link ------------------------------------------------------------------
    def poll(self):
        self.send(b"YSFP" + cs10(self.gateway))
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
        raise ConnectError(f"YSF: no poll ack from {self.addr} for {self.gateway}")

    def disconnect(self):
        if self.running:
            try:
                self.send(b"YSFU" + cs10(self.gateway))
            except OSError:
                pass
        self.connected = False
        self.stop()

    def tick(self):
        if self.connected and time.monotonic() - self.last_poll >= self.POLL_PERIOD:
            self.poll()

    # -- tx --------------------------------------------------------------------
    def _packet(self, src, dst, fich, payload, end=False):
        ctr = ((self.counter & 0x7F) << 1) | (1 if end else 0)
        self.counter += 1
        return (b"YSFD" + cs10(self.gateway) + cs10(src) + cs10(dst) + bytes([ctr])
                + YSF_SYNC + fich + payload)

    def build_header(self, src, dst="ALL", dgid=0, fi=FI_HEADER, dt=DT_VD2):
        csd1 = cs10(b"*" * 10 if dst == "ALL" else dst) + cs10(src)
        csd2 = cs10(" ") + cs10(" ")
        fich = fich_encode(fi=fi, fn=0, ft=7, dgid=dgid, dt=dt)
        return self._packet(src, dst, fich, fr_payload(csd1, csd2), end=(fi == FI_TERM))

    def build_voice(self, src, dst, frames5, fn, dgid=0, dch=None, ft=7):
        if dch is None:
            dch = {0: cs10(b"*" * 10 if dst == "ALL" else dst), 1: cs10(src),
                   2: cs10(self.gateway), 3: cs10(self.gateway)}.get(fn, b" " * 10)
        fich = fich_encode(fi=FI_COMM, fn=fn, ft=ft, dgid=dgid)
        return self._packet(src, dst, fich, vd2_payload(frames5, dch))

    def send_pcm(self, pcm, **kw):
        frames = audio.encode("dmr", pcm)
        return self.send_frames(frames, **kw)

    def send_frames(self, frames, src=None, dst="ALL", dgid=None, end=True, header=True,
                    pace=True, dch=None, ft=7):
        """Transmit 72-bit DMR frames as one YSF VD2 transmission (5 frames per 100 ms);
        FN runs 0..ft through the DCH cycle (ft 7, or 6 as some radios send)."""
        src = src or self.callsign
        dgid = self.dgid if dgid is None else dgid
        frames = list(frames)
        while len(frames) % 5:
            frames.append(DMR_SILENCE)
        pacer = Pacer(0.1)
        sent = 0
        if header:
            self.send(self.build_header(src, dst, dgid))
            sent += 1
            pacer.wait()
        for k in range(len(frames) // 5):
            fn = k % (ft + 1)
            self.send(self.build_voice(src, dst, frames[5 * k:5 * k + 5], fn, dgid,
                                       dch=(dch or {}).get(fn), ft=ft))
            sent += 1
            if pace:
                pacer.wait()
        if end:
            self.send(self.build_header(src, dst, dgid, fi=FI_TERM))
            sent += 1
        return sent

    # VW (voice FR mode, IMBE): 11-byte IMBE frames (u0..u7), see lib/ysf_vw.py
    IMBE_SILENCE = bytes.fromhex("040cfd7bfb7df27b3d9e45")

    def build_vw(self, src, dst, dgid, fi, fn=0, ft=0, imbe=(), device_id=None):
        fich = fich_encode(fi=fi, fn=fn, ft=ft, dgid=dgid, dt=DT_VOICE_FR)
        if fi != FI_COMM:       # header, terminator: CSD1 = dest (***** + the radio id) + src
            csd1 = cs10(b"*****" + device_id[-5:]) + cs10(src)
            return self._packet(src, dst, fich, fr_payload(csd1, cs10(src) + cs10(src)), end=(fi == FI_TERM))
        payload = bytearray(90)
        if fn == 0 and ft == 1:     # the first frame after the header: the radio id, then 2 IMBE frames
            payload[0:45] = _dch_encode(device_id, 20, INTERLEAVE_9_20)
        for o, f in zip(ysf_vw.offsets(fn, ft), imbe):
            payload[o:o + 18] = ysf_vw.imbe_encode(f)
        return self._packet(src, dst, fich, bytes(payload))

    def send_vw(self, imbe, src=None, dst="ALL", dgid=None, end=True, header=True,
                device_id=b" " * 15 + b"E2ETX", pace=True):
        """Transmit IMBE frames as one YSF VW transmission, as a Yaesu radio does: header, fn 0 ft 1
        (radio id + 2 frames), fn 1 ft 1 (5), then fn 0 ft 0 (5 each), terminator."""
        src = src or self.callsign
        dgid = self.dgid if dgid is None else dgid
        imbe = list(imbe)
        while (len(imbe) - 2) % 5:
            imbe.append(self.IMBE_SILENCE)
        pacer = Pacer(0.1)
        sent = 0
        if header:
            self.send(self.build_vw(src, dst, dgid, FI_HEADER, device_id=device_id))
            sent += 1
            pacer.wait()
        i, k = 0, 0
        while i < len(imbe):
            fn, ft = (0, 1) if k == 0 else (1, 1) if k == 1 else (0, 0)
            n = len(ysf_vw.offsets(fn, ft))
            self.send(self.build_vw(src, dst, dgid, FI_COMM, fn, ft, imbe[i:i + n], device_id))
            i, k, sent = i + n, k + 1, sent + 1
            if pace:
                pacer.wait()
        if end:
            self.send(self.build_vw(src, dst, dgid, FI_TERM, device_id=device_id))
            sent += 1
        return sent

    def send_vd1(self, frames, src=None, dst="ALL", dgid=None, end=True, header=True, pace=True, dt=None):
        """Transmit 72-bit DMR frames as one YSF V/D mode 1 transmission (MMDVMHost YSFPayload): each
        of the 5 blocks of 18 bytes is 9 bytes of the data channel (20 bytes a frame, INTERLEAVE_9_20)
        and the 9-byte AMBE+2 frame as DMR has it. FN 0 CSD1 (dest + src), 1 CSD2, 2 CSD3, 3.. DT."""
        src = src or self.callsign
        dgid = self.dgid if dgid is None else dgid
        frames = list(frames)
        while len(frames) % 5:
            frames.append(DMR_SILENCE)
        pacer = Pacer(0.1)
        sent = 0
        if header:
            self.send(self.build_header(src, dst, dgid, dt=DT_VD1))
            sent += 1
            pacer.wait()
        for k in range(len(frames) // 5):
            fn = k % 8
            text = {0: cs10(b"*" * 10 if dst == "ALL" else dst) + cs10(src),
                    1: cs10(self.gateway) + cs10(self.gateway)}.get(fn, (dt or {}).get(fn, b" " * 20))
            dch = _dch_encode(text, 20, INTERLEAVE_9_20)
            payload = bytearray(90)
            for j in range(5):
                payload[18 * j:18 * j + 9] = dch[9 * j:9 * j + 9]
                payload[18 * j + 9:18 * j + 18] = frames[5 * k + j]
            fich = fich_encode(fi=FI_COMM, fn=fn, ft=7, dgid=dgid, dt=DT_VD1)
            self.send(self._packet(src, dst, fich, bytes(payload)))
            sent += 1
            if pace:
                pacer.wait()
        if end:
            self.send(self.build_header(src, dst, dgid, fi=FI_TERM, dt=DT_VD1))
            sent += 1
        return sent

    def send_pcm_vw(self, pcm, **kw):
        return self.send_vw(audio.encode("imbe", pcm), **kw)

    def _handle_vw(self, fich, payload, src, dst, gw, ctr):
        """A VW frame: a stream whose frames are 11-byte IMBE (meta dt=3)."""
        if fich["fi"] == FI_HEADER:
            t1, ok1, t2, ok2 = fr_decode(payload)
            self.rx_begin(src=src, dst=dst, gateway=gw, dgid=fich["dgid"], dt=DT_VOICE_FR, header=True,
                          csd1_dest=txt(t1[:10]), csd1_src=txt(t1[10:]), csd1_ok=ok1)
        elif fich["fi"] == FI_COMM:
            with self.lock:
                new = self.cur is None
            if new:
                self.rx_begin(src=src, dst=dst, gateway=gw, dgid=fich["dgid"], dt=DT_VOICE_FR, header=False)
            if fich["fn"] == 0 and fich["ft"] == 1:
                text, ok = _dch_decode(payload[0:45], 20, INTERLEAVE_9_20)
                self.rx_meta(device_id=txt(text) if ok else None)
            for o in ysf_vw.offsets(fich["fn"], fich["ft"]):
                u, syn = ysf_vw.imbe_decode(payload[o:o + 18])
                if any(syn):
                    with self.lock:
                        if self.cur is not None:
                            self.cur.meta["golay_errors"] = self.cur.meta.get("golay_errors", 0) + 1
                self.rx_frame(u, src=src, dst=dst)
        elif fich["fi"] == FI_TERM:
            self.rx_meta(term_src=src, term_ctr=ctr)
            self.rx_end()

    # -- rx --------------------------------------------------------------------
    def handle(self, data, addr):
        tag = data[:4]
        if tag == b"YSFP":
            self.acks += 1
            self.ack.set()
            return
        if tag != b"YSFD" or len(data) != 155:
            self.other.append(data[:32])
            return
        gw, src, dst, ctr = txt(data[4:14]), txt(data[14:24]), txt(data[24:34]), data[34]
        if data[35:40] != YSF_SYNC:
            self.debug(f"bad sync {data[35:40].hex()}")
        fich = fich_decode(data[40:65])
        payload = data[65:155]
        self.rx_fich.append((fich["fi"], fich["fn"], fich["ft"], fich["dgid"], fich["ok"]))
        if not fich["ok"]:
            self.debug("FICH CRC error")
            with self.lock:
                if self.cur is not None:
                    self.cur.meta["fich_crc_errors"] = self.cur.meta.get("fich_crc_errors", 0) + 1
            return
        if fich["dt"] == DT_VOICE_FR:
            self._handle_vw(fich, payload, src, dst, gw, ctr)
            return
        if fich["dt"] != DT_VD2:
            self.other.append(data[:40])
            return
        if fich["fi"] == FI_HEADER:
            t1, ok1, t2, ok2 = fr_decode(payload)
            self.rx_begin(src=src, dst=dst, gateway=gw, dgid=fich["dgid"], ft=fich["ft"],
                          csd1_dest=txt(t1[:10]), csd1_src=txt(t1[10:]), csd1_ok=ok1,
                          csd2_down=txt(t2[:10]), csd2_up=txt(t2[10:]), csd2_ok=ok2,
                          ctr=ctr, header=True)
        elif fich["fi"] == FI_COMM:
            frames, text, ok, bad = vd2_decode(payload)
            with self.lock:
                new = self.cur is None
            if new:
                self.rx_begin(src=src, dst=dst, gateway=gw, dgid=fich["dgid"], header=False)
            for f in frames:
                self.rx_frame(f, src=src, dst=dst)
            with self.lock:
                if self.cur is not None:
                    m = self.cur.meta
                    m.setdefault("dch", {})
                    if ok:
                        m["dch"][str(fich["fn"])] = text.decode("latin-1")
                    else:
                        m["dch_crc_errors"] = m.get("dch_crc_errors", 0) + 1
                    if bad:
                        m["vch_rep_errors"] = m.get("vch_rep_errors", 0) + bad
                    m.setdefault("fn_seq", [])
                    if len(m["fn_seq"]) < 40:
                        m["fn_seq"].append(fich["fn"])
                    m["ft"] = fich["ft"]
                    m.setdefault("ctr_seq", [])
                    if len(m["ctr_seq"]) < 40:
                        m["ctr_seq"].append(ctr)
                    if src != self.cur.src:
                        m["src_changed"] = src
        elif fich["fi"] == FI_TERM:
            t1, ok1, t2, ok2 = fr_decode(payload)
            self.rx_meta(term_src=src, term_csd1_src=txt(t1[10:]), term_ok=ok1, term_ctr=ctr)
            self.rx_end()
