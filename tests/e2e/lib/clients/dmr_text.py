"""Text messages of a DMR radio behind a hotspot (clients/dmr.py): their packets as bursts, and back.

Written from the formats, not from urfd's encoder: confirmed data, its CRC-9 and the responses
from ETSI TS 102 361-1 (8.2.2, B.3.10), the text on UDP port 5016 from TS 102 361-3 (5.7.1),
Motorola's text message service (UDP port 4007) as captures of it show, Hytera's HDAP as the
OK-DMR project describes it.
"""
import struct
import time

from clients.dmr import (DT_CSBK, DT_DATA_HEADER, DT_RATE_34, _INTERLEAVE, _POINTS, _TRELLIS, bits_int, control_burst,
                         crc_ccitt, crc_message, csbk, data_message, from_bits, int_bits, parse_data_burst, slot_burst, to_bits, trellis_encode)

PORT_TMS, PORT_TEXT = 4007, 5016
PORT_LOCATION, PORT_REGISTRATION = 4001, 4005     # LRRP and ARS, Motorola's
ACK, NACK_CRC, NACK_FINAL = 0x08, 0x48, 0x60     # class, type and status of a response, without N(S)


def crc9(data, serial):
    """B.3.10: x^9 + x^6 + x^4 + x^3 + 1 over the data and the serial number, inverted, with the mask of rate 3/4"""
    reg = 0
    for bit in to_bits(data) + int_bits(serial, 7):
        reg = (reg << 1) ^ (0x259 if (reg >> 8 & 1) ^ bit else 0)
        reg &= 0x1FF
    return reg ^ 0x1FF ^ 0x1FF


# blocks off the air (ok-dmrlib, test_crc9.py)
assert [crc9(bytes.fromhex(d), n) for d, n in (("47004d00500054002e004a0047004100", 17), ("0100000101004d004d00470054002e00", 0))] == [459, 409]


def confirmed(src, dst, payload, ns=0, sap=4, preambles=16):
    """a confirmed packet at rate 3/4 as its bursts [(data type, 33 bytes)]"""
    pad = -(len(payload) + 4) % 16
    data = payload + bytes(pad)
    data += crc_message(data)
    blocks = []
    for n in range(len(data) // 16):
        part = data[16 * n:16 * n + 16]
        blocks.append((DT_RATE_34, slot_burst(trellis_encode((n << 9 | crc9(part, n)).to_bytes(2, "big") + part), DT_RATE_34)))
    head = (bytes([0x40 | (pad & 0x10) | 3, sap << 4 | (pad & 0x0F)]) + dst.to_bytes(3, "big") + src.to_bytes(3, "big")
            + bytes([0x80 | len(blocks), ns << 4 | 8]))
    return ahead(src, dst, preambles, 1 + len(blocks)) + [control_burst(head, DT_DATA_HEADER)] + blocks


def ahead(src, dst, preambles, behind):
    return [csbk(src, dst, 0x3D, octet2=0x80, octet3=min(255, behind + n)) for n in reversed(range(preambles))]


def response(src, dst, code, ns, sap=4, preambles=16):
    """the answer of src to the packet ns of dst"""
    head = bytes([0x01, sap << 4]) + dst.to_bytes(3, "big") + src.to_bytes(3, "big") + bytes([0, code | ns])
    return ahead(src, dst, preambles, 1) + [control_burst(head, DT_DATA_HEADER)]


def udp(src, dst, port, payload, sport=None, net=12, snet=None):
    """IP and UDP headers of a radio's packet, the addresses 12.x.x.x (Hytera: 10.x.x.x; snet: the source's)"""
    def total(data):
        s = sum(struct.unpack(f">{(len(data) + 1) // 2}H", data + bytes(len(data) % 2)))
        while s >> 16:
            s = (s & 0xFFFF) + (s >> 16)
        return s ^ 0xFFFF
    a, b = struct.pack(">I", (snet or net) << 24 | src), struct.pack(">I", net << 24 | dst)
    head = struct.pack(">HHHH", sport or port, port, 8 + len(payload), 0)
    check = total(a + b + struct.pack(">HH", 17, 8 + len(payload)) + head + payload) or 0xFFFF
    ip = struct.pack(">BBHHHBBH", 0x45, 0, 28 + len(payload), 1, 0, 64, 17, 0) + a + b
    return ip[:10] + struct.pack(">H", total(ip)) + ip[12:] + head[:6] + struct.pack(">H", check) + payload


def tms(text, number, want_ack=True):
    """a text of a Motorola radio: CR LF in front"""
    body = bytes([0xE0 if want_ack else 0xA0, 0, 0x80 | (number & 0x1F), (number & 0x60) | 4]) + ("\r\n" + text).encode("utf-16-le")
    return struct.pack(">H", len(body)) + body


def tms_ack(number):
    body = bytes([0xBF, 0, number]) if number < 32 else bytes([0xBF, 0, 0x80 | (number & 0x1F), number & 0x60])
    return struct.pack(">H", len(body)) + body


def hdap(opcode, src, dst, request, payload):
    """Hytera's, an acknowledgement wanted"""
    body = bytes([0x80, opcode]) + struct.pack(">HIII", 12 + len(payload), request, 10 << 24 | dst, 10 << 24 | src) + payload
    return b"\x09" + body + bytes([((sum(body) & 0xFF ^ 0xFF) + 0x33) & 0xFF, 3])


# a text of the OK-DMR project
assert hdap(0xA1, 222222, 111111, 1, "OLIVER TEST".encode("utf-16-le")).hex()[-6:] == "007a03"


def motorola(src, dst, text, number=1, ns=0, **kw):
    return confirmed(src, dst, udp(src, dst, PORT_TMS, tms(text, number)), ns, **kw)


def standard(src, dst, text, ns=0, **kw):
    return confirmed(src, dst, udp(src, dst, PORT_TEXT, text.encode("utf-16-be")), ns, **kw)


def hytera(src, dst, text, number=1, ns=0, ports=(4100, 4200), **kw):
    """ports: from and to"""
    return confirmed(src, dst, udp(src, dst, ports[1], hdap(0xA1, src, dst, number, text.encode("utf-16-le")), ports[0], net=10), ns, **kw)


def to_group(src, tg, text, port=PORT_TMS, preambles=16):
    """a text to a talkgroup: unconfirmed, its address 225.x.x.x"""
    payload = tms(text, 1, want_ack=False) if port == PORT_TMS else text.encode("utf-16-be")
    return data_message(src, tg, udp(src, tg, port, payload, net=225, snet=12), preambles=preambles, group=True)


# ------------------------------------------------------------------ what the radio gets

def trellis_decode(bits196):
    """a block without bit errors: every point must be one of the state's"""
    dibits = [0] * 98
    for k, i in enumerate(_INTERLEAVE):
        dibits[i] = bits_int(bits196[2 * k:2 * k + 2])
    out, state = [], 0
    for t in range(49):
        point = _POINTS.index(dibits[2 * t] << 2 | dibits[2 * t + 1])
        state = _TRELLIS[state].index(f"{point:X}")
        out += int_bits(state, 3)
    assert state == 0
    return from_bits(out[:144])


def control(burst, mask):
    """the ten octets of a control block or header, its codes checked"""
    block, ok, _, _, _ = parse_data_burst(burst)
    assert ok and crc_ccitt(block[:10]) ^ mask == int.from_bytes(block[10:], "big"), block.hex()
    return block[:10]


def read_packet(got):
    """One packet of MMDVMClient.data_packets as a dict: begin and end (when its bursts came), gaps
    between them, preambles, src, dst, sap, and either response and ns, or ns, port, sport and data with
    text, number and tms_ack or hdap_ack where it is one. None: not all of it is there yet."""
    p = {"begin": got[0]["t"], "end": got[-1]["t"], "gaps": [b["t"] - a["t"] for a, b in zip(got, got[1:])], "preambles": 0}
    assert [g["seq"] for g in got] == list(range(len(got))), got
    head = [i for i, g in enumerate(got) if g["dt"] == DT_DATA_HEADER]
    if not head:
        return None
    p["preambles"] = head[0]
    for g in got[:head[0]]:
        c = control(g["burst"], 0xA5A5)
        assert g["dt"] == DT_CSBK and c[:3] == bytes([0xBD, 0, 0x80]) and c[4:] == g["dst"].to_bytes(3, "big") + g["src"].to_bytes(3, "big"), c.hex()
    h, blocks = control(got[head[0]]["burst"], 0xCCCC), got[head[0] + 1:]
    p.update(sap=h[1] >> 4, dst=int.from_bytes(h[2:5], "big"), src=int.from_bytes(h[5:8], "big"))
    assert (p["src"], p["dst"]) == (got[0]["src"], got[0]["dst"]) and all(g["private"] for g in got)
    if h[0] & 0x0F == 1:
        assert not blocks
        p.update(response=h[9] & 0xF8, ns=h[9] & 7)
        return p
    # confirmed, a response wanted, the first try of a packet of its own
    assert h[0] & 0xEF == 0x43 and h[8] & 0x80 and h[9] & 0x8F == 8, h.hex()
    if len(blocks) < h[8] & 0x7F:
        return None
    data = b""
    for n, g in enumerate(blocks):
        bits = to_bits(g["burst"])
        assert g["dt"] == DT_RATE_34
        block = trellis_decode(bits[:98] + bits[166:])
        assert int.from_bytes(block[:2], "big") == n << 9 | crc9(block[2:], n), (n, block.hex())
        data += block[2:]
    assert crc_message(data[:-4]) == data[-4:]
    pad = (h[0] & 0x10) | (h[1] & 0x0F)
    data = data[:len(data) - 4 - pad]
    p.update(ns=h[9] >> 4, sport=int.from_bytes(data[20:22], "big"), port=int.from_bytes(data[22:24], "big"), data=data)
    # as ours but for the identification and with it the header's checksum
    user = data[28:]
    is_hdap = user[:1] == b"\x09" and p["port"] != PORT_LOCATION
    ours = udp(p["src"], p["dst"], p["port"], user, p["sport"], net=10 if is_hdap else 12,
               snet=13 if p["port"] in (PORT_LOCATION, PORT_REGISTRATION) else None)
    assert ours[:4] + ours[6:10] + ours[12:] == data[:4] + data[6:10] + data[12:], data.hex()
    if is_hdap:
        p["number"] = int.from_bytes(user[5:9], "big")
        assert user == hdap(user[2], p["src"], p["dst"], p["number"], user[17:-2]), user.hex()
        if user[2] == 0xA2:
            assert user[17:-2] == b"\0", user.hex()
            p["hdap_ack"] = True
        else:
            assert user[2] == 0xA1, user.hex()
            p["text"] = user[17:-2].decode("utf-16-le")
    elif p["port"] == PORT_TEXT:
        p["text"] = user.decode("utf-16-be")
    elif p["port"] == PORT_TMS:
        assert int.from_bytes(user[:2], "big") == len(user) - 2 and user[3] == 0
        p["number"] = user[4] & 0x1F | (user[5] & 0x60 if user[4] & 0x80 else 0)
        if user[2] == 0xBF:
            p["tms_ack"] = True
        else:
            assert user[2] == 0xE0 and user[5] & 0x1F == 4, user[:6].hex()
            p["text"] = user[6:].decode("utf-16-le")
    return p


def read_group(got):
    """the one text to a talkgroup in MMDVMClient.data_packets: src, tg, port, text"""
    assert [g["seq"] for g in got] == list(range(len(got))) and len({g["sid"] for g in got}) == 1 and not any(g["private"] for g in got), got
    assert [g["dt"] for g in got[:2]] == [DT_CSBK, DT_DATA_HEADER], got
    c, h = control(got[0]["burst"], 0xA5A5), control(got[1]["burst"], 0xCCCC)
    assert c[:3] == bytes([0xBD, 0, 0xC0]) and c[4:] == h[2:8], c.hex()
    assert h[0] & 0xEF == 0x82 and h[1] >> 4 == 4 and h[8] == 0x80 | len(got[2:]) and h[9] == 0, h.hex()
    data = b"".join(parse_data_burst(g["burst"])[0] for g in got[2:])
    assert crc_message(data[:-4]) == data[-4:]
    data = data[:len(data) - 4 - ((h[0] & 0x10) | (h[1] & 0x0F))]
    tg, src, port = int.from_bytes(h[2:5], "big"), int.from_bytes(h[5:8], "big"), int.from_bytes(data[22:24], "big")
    assert (src, tg) == (got[0]["src"], got[0]["dst"]) and data[12:20] == struct.pack(">II", 12 << 24 | src, 225 << 24 | tg), data.hex()
    user = data[28:]
    if port == PORT_TMS:
        assert user[2] == 0xA0, user.hex()
        text = user[6:].decode("utf-16-le")
    else:
        text = user.decode("utf-16-be")
    return {"src": src, "tg": tg, "port": port, "text": text}


class Radio:
    """The radio at a hotspot: its texts to one station, and what comes back from that."""

    def __init__(self, hotspot, station, slot=2, me=None):
        """me: the radio's ID, unless it is the hotspot's"""
        self.hotspot, self.me, self.station, self.slot = hotspot, me or hotspot.dmrid, station, slot
        self.ns = 0
        self.seen = 0       # packets that wait() has given

    def got(self):
        """the packets that are complete, in their order"""
        packets = {}
        for g in self.hotspot.data_packets(self.slot):
            if (g["src"], g["dst"]) == (self.station, self.me):
                packets.setdefault(g["sid"], []).append(g)
        return [p for p in map(read_packet, packets.values()) if p]

    def wait(self, timeout=10.0):
        """the next packet, once complete; None when none comes"""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            got = self.got()
            if len(got) > self.seen:
                self.seen += 1
                return got[self.seen - 1]
            time.sleep(0.02)
        return None

    def send(self, bursts):
        self.hotspot.send_data(self.station, bursts, slot=self.slot, src=self.me)

    def write(self, text, fmt=motorola, **kw):
        """a text, each a new packet"""
        self.send(fmt(self.me, self.station, text, ns=self.ns, **kw))
        self.ns = (self.ns + 1) % 8

    def respond(self, packet, code=ACK):
        self.send(response(self.me, self.station, code, packet["ns"], preambles=3))

    def ack_text(self, packet):
        """Motorola's acknowledgement"""
        self.send(confirmed(self.me, self.station, udp(self.me, self.station, PORT_TMS, tms_ack(packet["number"])), self.ns, preambles=3))
        self.ns = (self.ns + 1) % 8
