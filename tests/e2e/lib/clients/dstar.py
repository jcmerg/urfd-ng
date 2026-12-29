"""D-Star client simulators: DExtra (XRF), DPlus (REF) and DCS, as a gateway
(ircDDBGateway / MMDVM DStarGateway / a DV dongle) speaks them to a reflector.

Shared parts:
  * the 41 byte D-Star radio header (3 flag bytes, RPT2, RPT1, UR, MY, suffix,
    CRC-CCITT reflected, low byte first),
  * voice frames: 9 bytes AMBE (the 72-bit D-Star AMBE incl. FEC, as the
    `vocoder dstar` codec and the AMBE chips produce it) + 3 bytes slow data,
    20 ms each, packet id 0..20; id 0 carries the sync pattern 55 2D 16,
  * slow data (scrambled with 70 4F 93): text message blocks 0x40..0x43, the
    radio header blocks 0x55, GPS data (DPRS) blocks 0x3n with n characters, filler 0x66,
  * the end of a transmission: packet id | 0x40.

Wire formats (public references: ircDDBGateway DExtra/DPlus/DCSProtocolHandler,
xlxd; urfd: reflector/DExtraProtocol.cpp, DPlusProtocol.cpp, DCSProtocol.cpp):

DExtra (UDP 30001)
  link    11 bytes  gwcall[8] gwmod refmod 0x00         -> 14 bytes  ... 'ACK\0' / 'NAK\0'
  unlink  11 bytes  gwcall[8] gwmod ' ' 0x00
  poll     9 bytes  gwcall[8] 0x00                      <- reflector: refcall[8] 0x00
  header  56 bytes  'DSVT' 10 00 00 00 20 00 01 02 sid[2] 80 hdr[41]
  voice   27 bytes  'DSVT' 20 00 00 00 20 00 01 02 sid[2] id ambe[9] slow[3]
DPlus (UDP 20001)
  connect 5 bytes 05 00 18 00 01 (echoed), login 28 bytes 1C C0 04 00 call[16] 'DV019999'
          -> 08 C0 04 00 'OKRW' / 'BUSY'; poll 03 60 00; unlink 05 00 18 00 00 (echoed)
  header  58 bytes  3A 80 + DExtra header;  voice 29 bytes 1D 80 + DExtra voice
  end     32 bytes  20 80 'DSVT' 20 .. sid id|40 ambe[9] 55 55 55 55 C8 7A
DCS (UDP 30051)
  link   519 bytes  gwcall[8] gwmod refmod 0x00 html... -> 14 bytes gwcall[7] ' ' gwmod refmod 'ACK\0'
  unlink  19 bytes  gwcall[8] gwmod ' ' 0x00 refcall[8]
  poll    17 bytes  gwcall[8] 0x00 refcall[8]
  voice  100 bytes  '0001' hdr[39, no CRC] sid[2] id ambe[9] slow[3] seq[3, LE] 01 00...
"""
import os
import random
import struct
import threading
import time

import audio
from base import UdpClient, ConnectError, Pacer

SYNC = b"\x55\x2d\x16"
SCRAMBLE = b"\x70\x4f\x93"
FILL = b"\x66\x66\x66"
NULL_AMBE = bytes.fromhex("9e8d3288261a3f61e8")     # AMBE silence
END_PATTERN = bytes.fromhex("555555 55c87a".replace(" ", ""))
DSVT_HDR = b"DSVT\x10\x00\x00\x00\x20\x00\x01\x02"
DSVT_VOICE = b"DSVT\x20\x00\x00\x00\x20\x00\x01\x02"


# ---------------------------------------------------------------- header

def crc_ccitt(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    return (~crc) & 0xFFFF


def cs8(text, n=8):
    b = text.encode("ascii")[:n]
    return b + b" " * (n - len(b))


def module_cs(call, module, n=8):
    """'DL1AAA', 'B' -> b'DL1AAA B' (module letter in the 8th position)."""
    return cs8(call, n - 1) + module.encode()


class DStarHeader:
    __slots__ = ("flags", "rpt2", "rpt1", "ur", "my", "suffix", "crc")

    def __init__(self, my="DL1AAA", suffix="", ur="CQCQCQ", rpt1=b"", rpt2=b"", flags=b"\x00\x00\x00", crc=None):
        self.flags = flags
        self.rpt2 = rpt2 if isinstance(rpt2, bytes) else cs8(rpt2)
        self.rpt1 = rpt1 if isinstance(rpt1, bytes) else cs8(rpt1)
        self.ur = ur if isinstance(ur, bytes) else cs8(ur)
        self.my = my if isinstance(my, bytes) else cs8(my)
        self.suffix = suffix if isinstance(suffix, bytes) else cs8(suffix, 4)
        self.crc = crc

    def body(self):
        return self.flags + self.rpt2 + self.rpt1 + self.ur + self.my + self.suffix

    def pack(self):
        b = self.body()
        crc = crc_ccitt(b) if self.crc is None else self.crc
        return b + struct.pack("<H", crc)

    @classmethod
    def unpack(cls, b):
        h = cls(flags=b[0:3], rpt2=b[3:11], rpt1=b[11:19], ur=b[19:27], my=b[27:35], suffix=b[35:39])
        h.crc = struct.unpack("<H", b[39:41])[0] if len(b) >= 41 else None
        return h

    def crc_ok(self):
        if self.crc is None:
            return None
        return self.crc == crc_ccitt(self.body())

    def meta(self):
        d = lambda x: x.decode("latin-1")
        return {"my": d(self.my), "suffix": d(self.suffix), "ur": d(self.ur), "rpt1": d(self.rpt1),
                "rpt2": d(self.rpt2), "flags": self.flags.hex(),
                "crc": None if self.crc is None else f"{self.crc:04x}", "crc_ok": self.crc_ok()}


# ---------------------------------------------------------------- slow data

def scramble(b3):
    return bytes(x ^ y for x, y in zip(b3, SCRAMBLE))


def _blocks_to_frames(blocks):
    """list of 6 byte blocks (type + 5 data) -> list of 3 byte frames (unscrambled)."""
    out = []
    for blk in blocks:
        out.append(blk[0:3])
        out.append(blk[3:6])
    return out


def text_frames(text):
    t = text.encode("ascii", "replace")[:20].ljust(20, b" ")
    blocks = [bytes([0x40 + i]) + t[i * 5:i * 5 + 5] for i in range(4)]
    fr = _blocks_to_frames(blocks)
    return fr + [FILL] * (20 - len(fr))


def header_frames(hdr41):
    data = hdr41 + b"\x66" * 4               # 45 bytes = 9 blocks of 5
    blocks = []
    for i in range(9):
        chunk = data[i * 5:i * 5 + 5]
        n = min(5, max(0, 41 - i * 5))
        blocks.append(bytes([0x50 | n]) + chunk)
    fr = _blocks_to_frames(blocks)
    return fr + [FILL] * (20 - len(fr))


def gpsa_line(packet):
    """An APRS packet as a D-Star radio sends it in GPS mode (GPS-A): "$$CRCxxxx," (CRC-16/X.25
    of the packet, as Icom radios and ircDDBGateway compute it) + packet + CR."""
    return f"$$CRC{crc_ccitt(packet.encode('ascii')):04X},{packet}\r"


def nmea_line(body):
    """'GPRMC,...' -> '$GPRMC,...*CS' + CR (the XOR checksum of the body)."""
    cs = 0
    for c in body.encode("ascii"):
        cs ^= c
    return f"${body}*{cs:02X}\r"


def gps_blocks(lines):
    """GPS data (DPRS) as blocks 0x30 | count + 5 bytes (the rest filler)."""
    data = "".join(lines).encode("ascii")
    return [bytes([0x30 | len(c)]) + c.ljust(5, b"\x66") for c in (data[i:i + 5] for i in range(0, len(data), 5))]


class SlowDataEncoder:
    """Superframe 0, 2, 4.. carry the text message (if any), the others the header,
    as ircDDBGateway's / the radios' encoders do (text first). With gps (lines of GPS
    data, CR at the end) every superframe carries them instead, over and over, as a radio
    in GPS mode does."""

    def __init__(self, text=None, hdr41=None, gps=None):
        self.text = text_frames(text) if text else None
        self.hdr = header_frames(hdr41) if hdr41 else None
        self.gps = _blocks_to_frames(gps_blocks(gps)) if gps else None

    def frame(self, n):
        seq = n % 21
        if seq == 0:
            return SYNC
        sf = n // 21
        if self.gps:
            return scramble(self.gps[(sf * 20 + seq - 1) % len(self.gps)])
        table = None
        if self.text and (sf % 2 == 0 or not self.hdr):
            table = self.text
        elif self.hdr:
            table = self.hdr
        raw = table[seq - 1] if table else FILL
        return scramble(raw)


class SlowDataDecoder:
    def __init__(self):
        self.first = None
        self.text_blocks = {}
        self.texts = []
        self.hdr_buf = b""
        self.headers = []
        self.types = set()

    def feed(self, seq, slow):
        if seq == 0:
            self.first = None
            return
        d = scramble(slow)
        if seq % 2 == 1:
            self.first = d
            return
        if self.first is None:
            return
        blk = self.first + d
        self.first = None
        typ = blk[0]
        self.types.add(typ)
        hi = typ >> 4
        if hi == 0x4:
            idx = typ & 0x0F
            if idx < 4:
                self.text_blocks[idx] = blk[1:6]
                if len(self.text_blocks) == 4:
                    t = b"".join(self.text_blocks[i] for i in range(4)).decode("latin-1")
                    if not self.texts or self.texts[-1] != t:
                        self.texts.append(t)
                    self.text_blocks = {}
        elif hi == 0x5:
            # lenient: always 5 bytes (urfd's own encoder numbers the blocks 0x50..0x58)
            self.hdr_buf += blk[1:6]
            if len(self.hdr_buf) >= 41:
                h = DStarHeader.unpack(self.hdr_buf[:41])
                self.headers.append(h.meta())
                self.hdr_buf = b""
        else:
            self.hdr_buf = b""


# ---------------------------------------------------------------- common client

REF_NUMBER = os.environ.get("E2E_REF_NUMBER", "001")


class DStarClient(UdpClient):
    codec = "dstar"
    name = "dstar"
    ref_prefix = "XRF"
    keepalive_period = 5.0

    def __init__(self, host, port, callsign="DL1AAA", module="S", gw_module="B",
                 suffix="", ur="CQCQCQ", local_port=0, ref_callsign=None):
        super().__init__(host, port, callsign=callsign, module=module, local_port=local_port)
        self.gw_module = gw_module
        self.suffix = suffix
        self.ur = ur
        self.ref_callsign = ref_callsign or (self.ref_prefix + REF_NUMBER)
        self.gwcall = module_cs(callsign, gw_module)            # 'DL1AAA B'
        self.linked = False
        self.link_reply = None
        self.unlink_reply = None
        self.peer_disconnect = None       # reflector sent us a disconnect
        self.ka_rx = []                   # arrival times of reflector keepalives
        self.ka_tx_last = 0.0
        self.ev = threading.Event()
        self.rx_sid = None                # stream id being received
        self.rx_done = {}                 # sid -> time, finished/ignored streams (_done)
        self.rx_ignored = {}              # sid -> time, headers not for us (_ignored)
        self.foreign = []                 # headers for other modules (DPlus sends all)
        self.raw_rx = []                  # (time, len, first bytes hex) of unrecognised packets
        self.sent = None
        self._rx_state = None

    # -- header for transmission -------------------------------------------------
    def tx_header(self, my=None, suffix=None, ur=None, module=None):
        return DStarHeader(my=my or self.callsign, suffix=self.suffix if suffix is None else suffix,
                           ur=ur or self.ur, rpt1=self.gwcall,
                           rpt2=module_cs(self.ref_callsign, module or self.module))

    # -- protocol specific (subclasses) --------------------------------------------
    def pkt_header(self, sid, hdr41):
        raise NotImplementedError

    def pkt_voice(self, sid, seq, ambe, slow, hdr41, n):
        raise NotImplementedError

    def pkt_end(self, sid, seq, hdr41, n):
        raise NotImplementedError

    def keepalive(self):
        pass

    def accept(self, hdr):
        return True

    # -- transmission ------------------------------------------------------------
    def send_pcm(self, pcm, **kw):
        frames = audio.encode("dstar", pcm)
        return self.send_ambe(frames, **kw)

    def send_ambe(self, frames, text=None, my=None, suffix=None, ur=None, module=None, sid=None,
                  lose_end=False, no_header=False, header_at=(), header_repeat=1, first_seq=0,
                  stop_event=None, slow_header=True, drop=(), late=None, repeat=(), gps=None):
        """Send one transmission in real time. Returns a record of what went out.
        drop: indices of voice frames not sent (lost on the network): their
        time and sequence number pass as if they had been sent.
        late: {index: k} voice frames sent only after the next k frames
        (reordered on the network); a frame still held at the end goes out
        before the end frame. repeat: indices of voice frames sent a second
        time after the next frame (duplicated on the network). gps: lines of
        GPS data in the slow data (gpsa_line, nmea_line) in place of text and header."""
        sid = sid or random.randint(1, 0xFFFE)
        hdr = self.tx_header(my, suffix, ur, module)
        h41 = hdr.pack()
        enc = SlowDataEncoder(text, h41 if slow_header else None, gps)
        pacer = Pacer(0.02)
        if not no_header:
            for _ in range(header_repeat):
                self.send(self.pkt_header(sid, h41))
        sent_slow = []
        sent_frames = []
        late = dict(late or {})
        held = []                     # (send after this frame index, packet)
        n = first_seq
        for i, f in enumerate(frames):
            if i in header_at:
                self.send(self.pkt_header(sid, h41))
            pacer.wait()
            seq = n % 21
            slow = enc.frame(n)
            if i in drop:
                n += 1
                continue
            pkt = self.pkt_voice(sid, seq, f, slow, h41, n)
            if i in late:
                held.append((i + late[i], pkt))
            else:
                self.send(pkt)
            for due in [h for h in held if h[0] <= i]:
                self.send(due[1])
                held.remove(due)
            if i - 1 in repeat:
                self.send(self.pkt_voice(sid, (n - 1) % 21, frames[i - 1], sent_slow[-1], h41, n - 1))
            sent_slow.append(slow)
            sent_frames.append(f)
            n += 1
            if stop_event is not None and stop_event.is_set():
                break
        for _, pkt in held:
            self.send(pkt)
        if not lose_end:
            pacer.wait()
            self.send(self.pkt_end(sid, n % 21, h41, n))
        self.sent = {"sid": sid, "frames": sent_frames, "slow": sent_slow,
                     "header": hdr.meta(), "text": text, "end_sent": not lose_end}
        return self.sent

    # -- reception ---------------------------------------------------------------
    def on_header(self, sid, h41):
        hdr = DStarHeader.unpack(h41)
        if sid == self.rx_sid:
            st = self._rx_state
            st["hdr_count"] += 1
            st["rpt2_seen"].add(hdr.rpt2.decode("latin-1"))
            with self.lock:
                if self.cur is not None and self.cur.meta.get("no_header") and "header" not in self.cur.meta:
                    # late entry: the first header after header-less voice
                    m = hdr.meta()
                    self.cur.src, self.cur.dst = m["my"].strip(), m["rpt2"]
                    self.cur.meta["header"] = m
                    self.cur.meta["header_after_frames"] = len(self.cur.frames)
                if self.cur is not None:
                    self.cur.meta["header_repeats"] = st["hdr_count"] - 1
                    self.cur.meta["rpt2_seen"] = sorted(st["rpt2_seen"])
            return
        if self._done(sid):
            return
        if not self.accept(hdr):
            self.rx_ignored[sid] = time.monotonic()
            self.foreign.append(hdr.meta())
            self.rx_done[sid] = time.monotonic()
            return
        self._start(sid, hdr)

    def _start(self, sid, hdr):
        if self.rx_sid is not None:
            self._finish(ended=False)
        self.rx_sid = sid
        self._rx_state = {"hdr_count": 1, "rpt2_seen": set(), "dec": SlowDataDecoder(), "last_seq": None,
                          "lost": 0, "sync_err": 0, "frames": 0}
        if hdr is not None:
            m = hdr.meta()
            self._rx_state["rpt2_seen"].add(m["rpt2"])
            self.rx_begin(src=m["my"].strip(), dst=m["rpt2"], sid=sid, header=m)
        else:
            self.rx_begin(src="", dst="", sid=sid, no_header=True)
        with self.lock:
            if self.cur is not None:
                self.cur.slow = []
                self.cur.seqs = []

    def on_voice(self, sid, seq, ambe, slow, last=False, h41=None):
        if self._ignored(sid):
            # a foreign stream stays ignored while it lasts (as a gateway does): the
            # hold counts from its last packet, not from its header
            self.rx_ignored[sid] = time.monotonic()
            return
        if sid != self.rx_sid:
            if self._done(sid):
                return
            if h41 is not None:            # DCS: every packet has the header
                self.on_header(sid, h41)
                if self._ignored(sid):
                    return
            else:
                self._start(sid, None)     # late entry without a header
        st = self._rx_state
        if last:
            with self.lock:
                if self.cur is not None:
                    self.cur.meta["end_seq"] = seq
                    self.cur.meta["end_payload"] = (ambe + slow).hex()
            self._finish(ended=True)
            return
        if st["last_seq"] is not None:
            gap = (seq - st["last_seq"] - 1) % 21
            st["lost"] += gap
        st["last_seq"] = seq
        if seq == 0 and slow != SYNC:
            st["sync_err"] += 1
        st["dec"].feed(seq, slow)
        st["frames"] += 1
        self.rx_frame(ambe)
        with self.lock:
            if self.cur is not None:
                if not hasattr(self.cur, "slow"):
                    self.cur.slow, self.cur.seqs = [], []
                self.cur.slow.append(slow)
                self.cur.seqs.append(seq)
                self.cur.lost = st["lost"]
                self.cur.meta["sync_errors"] = st["sync_err"]
                dec = st["dec"]
                if dec.texts:
                    self.cur.meta["text"] = dec.texts[0]
                    self.cur.meta["texts"] = list(dec.texts)
                if dec.headers:
                    self.cur.meta["slow_header"] = dec.headers[0]
                self.cur.meta["slow_types"] = sorted(f"{t:02x}" for t in dec.types)

    # A stream id is only a stream's for a while: urfd keeps an ended one out of
    # use for 12 s (RECENT_STREAM_ID) and may give it to a new transmission after
    # that, so a finished or foreign stream's late packets are ignored for
    # DONE_HOLD seconds, not for good (as a D-Star gateway forgets them)
    DONE_HOLD = 10.0

    def _done(self, sid):
        t = self.rx_done.get(sid)
        return t is not None and time.monotonic() - t < self.DONE_HOLD

    def _ignored(self, sid):
        t = self.rx_ignored.get(sid)
        return t is not None and time.monotonic() - t < self.DONE_HOLD

    def _finish(self, ended):
        if self.rx_sid is not None:
            self.rx_done[self.rx_sid] = time.monotonic()
        self.rx_sid = None
        if ended:
            self.rx_end()
        else:
            with self.lock:
                if self.cur is not None:
                    self.streams.append(self.cur)
                    self.cur = None

    def tick(self):
        now = time.monotonic()
        if self.linked and now - self.ka_tx_last >= self.keepalive_period:
            self.ka_tx_last = now
            try:
                self.keepalive()
            except OSError:
                pass
        # a stream without an end frame: close our side after 2 s silence
        if self.rx_sid is not None:
            with self.lock:
                last = self.cur.t_end if self.cur is not None else None
            if last is not None and now - last > 2.0:
                self._finish(ended=False)
        # forget old stream ids
        if len(self.rx_done) > 200:
            for k in sorted(self.rx_done, key=self.rx_done.get)[:100]:
                self.rx_done.pop(k, None)
        if len(self.rx_ignored) > 200:
            for k in sorted(self.rx_ignored, key=self.rx_ignored.get)[:100]:
                self.rx_ignored.pop(k, None)

    def note_unknown(self, data):
        self.unknown += 1
        self.raw_rx.append((time.monotonic(), len(data), data[:24].hex()))

    def wait_event(self, timeout):
        ok = self.ev.wait(timeout)
        self.ev.clear()
        return ok

    def ka_interval(self):
        if len(self.ka_rx) < 2:
            return None
        d = [b - a for a, b in zip(self.ka_rx, self.ka_rx[1:])]
        return sum(d) / len(d)


# ---------------------------------------------------------------- DExtra

class DExtraClient(DStarClient):
    name = "dextra"
    ref_prefix = "XRF"
    keepalive_period = 5.0

    def __init__(self, host, port=30001, revision=0, **kw):
        super().__init__(host, port, **kw)
        self.revision = revision           # byte 10 of the link packet: 0 original, 11 revised

    def connect(self, timeout=5.0):
        self.start()
        self.ev.clear()
        self.send(self.gwcall + self.gw_module.encode() + self.module.encode() + bytes([self.revision]))
        if not self.wait_event(timeout):
            raise ConnectError("DExtra: no reply to link request")
        if self.link_reply[10:13] != b"ACK":
            raise ConnectError(f"DExtra: link refused: {self.link_reply!r}")
        self.linked = True
        self.ka_tx_last = time.monotonic()
        self.keepalive()
        return self.link_reply

    def disconnect(self, wait=1.0, stop=True):
        if self.linked:
            self.ev.clear()
            self.send(self.gwcall + self.gw_module.encode() + b" \x00")
            self.linked = False
            if wait:
                self.wait_event(wait)
        if stop:
            self.stop()

    def keepalive(self):
        self.send(self.gwcall + b"\x00")

    def pkt_header(self, sid, h41):
        return DSVT_HDR + struct.pack("<H", sid) + b"\x80" + h41

    def pkt_voice(self, sid, seq, ambe, slow, h41, n):
        return DSVT_VOICE + struct.pack("<H", sid) + bytes([seq]) + ambe + slow

    def pkt_end(self, sid, seq, h41, n):
        return DSVT_VOICE + struct.pack("<H", sid) + bytes([seq | 0x40]) + NULL_AMBE + END_PATTERN[:3]

    def handle(self, data, addr):
        n = len(data)
        if n == 56 and data[:4] == b"DSVT" and data[4] == 0x10:
            self.on_header(struct.unpack("<H", data[12:14])[0], data[15:56])
        elif n == 27 and data[:4] == b"DSVT" and data[4] == 0x20:
            sid = struct.unpack("<H", data[12:14])[0]
            seq = data[14]
            self.on_voice(sid, seq & 0x1F, data[15:24], data[24:27], last=bool(seq & 0x40))
        elif n == 14 and data[10:13] in (b"ACK", b"NAK"):
            self.link_reply = data
            self.ev.set()
        elif n == 9:
            self.ka_rx.append(time.monotonic())
        elif n == 11 and data[9:10] == b" ":
            self.peer_disconnect = data
            if self.linked:
                self.linked = False
            self.unlink_reply = data
            self.ev.set()
        elif data == b"DISCONNECTED":
            self.unlink_reply = data
            self.ev.set()
        else:
            self.note_unknown(data)


# ---------------------------------------------------------------- DPlus

class DPlusClient(DStarClient):
    name = "dplus"
    ref_prefix = "REF"
    keepalive_period = 1.0

    def __init__(self, host, port=20001, filter_module=True, login_call=None, **kw):
        super().__init__(host, port, **kw)
        self.filter_module = filter_module     # a gateway only takes streams for its module
        self.login_call = login_call or self.callsign
        self.connect_echo = None

    def connect(self, timeout=5.0):
        self.start()
        self.ev.clear()
        self.send(b"\x05\x00\x18\x00\x01")
        if not self.wait_event(timeout):
            raise ConnectError("DPlus: no echo of the connect packet")
        self.ev.clear()
        login = b"\x1c\xc0\x04\x00" + self.login_call.encode()[:16].ljust(16, b"\x00") + b"DV019999"
        self.send(login)
        if not self.wait_event(timeout):
            raise ConnectError("DPlus: no reply to login")
        if self.link_reply[4:8] != b"OKRW":
            raise ConnectError(f"DPlus: login refused: {self.link_reply!r}")
        self.linked = True
        self.ka_tx_last = time.monotonic()
        return self.link_reply

    def disconnect(self, wait=1.0, stop=True):
        if self.linked:
            self.ev.clear()
            self.send(b"\x05\x00\x18\x00\x00")
            self.linked = False
            if wait:
                self.wait_event(wait)
        if stop:
            self.stop()

    def keepalive(self):
        self.send(b"\x03\x60\x00")

    def accept(self, hdr):
        return (not self.filter_module) or hdr.rpt2[7:8] == self.module.encode()

    def pkt_header(self, sid, h41):
        return b"\x3a\x80" + DSVT_HDR + struct.pack("<H", sid) + b"\x80" + h41

    def pkt_voice(self, sid, seq, ambe, slow, h41, n):
        return b"\x1d\x80" + DSVT_VOICE + struct.pack("<H", sid) + bytes([seq]) + ambe + slow

    def pkt_end(self, sid, seq, h41, n):
        return b"\x20\x80" + DSVT_VOICE + struct.pack("<H", sid) + bytes([seq | 0x40]) + NULL_AMBE + END_PATTERN

    def handle(self, data, addr):
        n = len(data)
        if n >= 17 and data[1] == 0x80 and data[2:6] == b"DSVT":
            sid = struct.unpack("<H", data[14:16])[0]
            if data[6] == 0x10 and n == 58:
                self.on_header(sid, data[17:58])
                return
            if data[6] == 0x20 and n in (29, 32):
                seq = data[16]
                last = bool(seq & 0x40) or data[0] == 0x20
                if last and data[0] != n:
                    self.length_mismatch = getattr(self, "length_mismatch", 0) + 1
                self.on_voice(sid, seq & 0x1F, data[17:26], data[26:29], last=last)
                return
        if data == b"\x03\x60\x00":
            self.ka_rx.append(time.monotonic())
        elif data == b"\x05\x00\x18\x00\x01":
            self.connect_echo = data
            self.ev.set()
        elif n == 8 and data[:4] == b"\x08\xc0\x04\x00":
            self.link_reply = data
            self.ev.set()
        elif data == b"\x05\x00\x18\x00\x00":
            if self.linked:
                self.peer_disconnect = data
                self.linked = False
            self.unlink_reply = data
            self.ev.set()
        else:
            self.note_unknown(data)


# ---------------------------------------------------------------- DCS

class DCSClient(DStarClient):
    name = "dcs"
    ref_prefix = "DCS"
    keepalive_period = 2.0

    def __init__(self, host, port=30051, **kw):
        super().__init__(host, port, **kw)
        self.tx_counter = 0

    def connect(self, timeout=5.0):
        self.start()
        self.ev.clear()
        html = b"<table border=\"0\" width=\"95%\"><tr><td>e2e dcs</td></tr></table>"
        pkt = self.gwcall + self.gw_module.encode() + self.module.encode() + b"\x00" + html
        pkt = pkt.ljust(519, b"\x00")
        self.send(pkt)
        if not self.wait_event(timeout):
            raise ConnectError("DCS: no reply to link request")
        if self.link_reply[10:13] != b"ACK":
            raise ConnectError(f"DCS: link refused: {self.link_reply!r}")
        self.linked = True
        self.ka_tx_last = time.monotonic()
        self.keepalive()
        return self.link_reply

    def disconnect(self, wait=1.0, stop=True):
        if self.linked:
            self.ev.clear()
            self.send(self.gwcall + self.gw_module.encode() + b" \x00" + module_cs(self.ref_callsign, self.module))
            self.linked = False
            if wait:
                self.wait_event(wait)
        if stop:
            self.stop()

    def keepalive(self):
        self.send(self.gwcall + b"\x00" + module_cs(self.ref_callsign, self.module))

    def pkt_header(self, sid, h41):
        return None

    def send(self, data, addr=None):
        if data is not None:
            super().send(data, addr)

    def _dcs(self, sid, seqbyte, ambe, slow, h41):
        c = self.tx_counter
        self.tx_counter += 1
        p = b"0001" + h41[:39] + struct.pack("<H", sid) + bytes([seqbyte]) + ambe + slow
        p += bytes([c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF, 0x01])
        return p.ljust(100, b"\x00")

    def pkt_voice(self, sid, seq, ambe, slow, h41, n):
        return self._dcs(sid, seq, ambe, slow, h41)

    def pkt_end(self, sid, seq, h41, n):
        return self._dcs(sid, seq | 0x40, NULL_AMBE, END_PATTERN[:3], h41)

    def handle(self, data, addr):
        n = len(data)
        if n >= 100 and data[:4] == b"0001":
            sid = struct.unpack("<H", data[43:45])[0]
            seq = data[45]
            h39 = data[4:43]
            self.on_voice(sid, seq & 0x1F, data[46:55], data[55:58], last=bool(seq & 0x40), h41=h39)
            return
        if n == 14 and data[10:13] in (b"ACK", b"NAK"):
            if self.linked and data[9:10] == b" ":
                self.unlink_reply = data
            else:
                self.link_reply = data
                if data[9:10] == b" ":
                    self.unlink_reply = data
            self.ev.set()
        elif n in (9, 22):
            if n == 22:
                self.poll = data
            self.ka_rx.append(time.monotonic())
            if n == 22:
                self.ka22 = data
        elif n == 19:
            self.peer_disconnect = data
            self.linked = False
            self.ev.set()
        else:
            self.note_unknown(data)


PROTOCOLS = {"dextra": DExtraClient, "dplus": DPlusClient, "dcs": DCSClient}
PORTS = {"dextra": 30001, "dplus": 20001, "dcs": 30051}


def make(proto, host, **kw):
    return PROTOCOLS[proto](host, **kw)
