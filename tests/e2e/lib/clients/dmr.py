"""DMR test clients: an MMDVM / Homebrew hotspot (MMDVMHost, DMRGateway) and a DMR+ node.

Written from the public protocol references (MMDVMHost's DMRNetwork/DMRSlot/
DMREmbeddedData, DMRGateway's XLX network, ETSI TS 102 361-1/-2) and checked
against what urfd's DMRMMDVMProtocol.cpp / DMRPlusProtocol.cpp expect.

Homebrew (UDP, master port 62030 on urfd):
    RPTL<id>                 -> RPTACK<salt:4>     (MSTNAK)
    RPTK<id><sha256(salt+pw)>-> RPTACK             (MSTNAK)
    RPTC<id><302 byte config>-> RPTACK
    RPTO<id><options>        -> RPTACK             (optional)
    RPTPING<id>              -> MSTPONG<id>        (every ping_interval)
    RPTCL<id>                   logout (9 bytes in MMDVMHost)
    DMRD (55 bytes): seq, src(3), dst(3), rptr(4), flags, stream id(4), 33 byte burst, BER, RSSI

A DMR burst (33 bytes, 264 bits) is 108 bits of voice, 48 bits of sync or EMB +
embedded signalling, and 108 bits of voice. The three 72 bit AMBE+2 frames
(9 bytes each, as audio.encode('dmr') makes them) are laid out back to back in
the 216 voice bits: frame 1 bits 0-71, frame 2 72-107 | 108-143 (split by the
middle field), frame 3 144-215. Data bursts (voice LC header, terminator) are
BPTC(196,96) around a 20 bit Golay(20,8) slot type and the data sync.
"""
import hashlib
import os
import queue
import random
import struct
import threading
import time
from collections import deque

import numpy as np

import audio
from base import UdpClient, ConnectError, Pacer

# ------------------------------------------------------------------ constants

SYNC_BS_VOICE = 0x755FD7DF75F7
SYNC_BS_DATA = 0xDFF57D75DF5D
SYNC_MS_VOICE = 0x7F7D5DD57DFD
SYNC_MS_DATA = 0xD5D7F77FD757
SYNCS = {SYNC_BS_VOICE: "bs_voice", SYNC_BS_DATA: "bs_data",
         SYNC_MS_VOICE: "ms_voice", SYNC_MS_DATA: "ms_data"}

DT_VOICE_PI_HEADER = 0
DT_VOICE_LC_HEADER = 1
DT_TERMINATOR_WITH_LC = 2
DT_CSBK, DT_DATA_HEADER, DT_RATE_12, DT_RATE_34, DT_RATE_1 = 3, 6, 7, 8, 10
VOICE_LC_HEADER_CRC_MASK = 0x96
TERMINATOR_WITH_LC_CRC_MASK = 0x99

FT_VOICE, FT_VOICESYNC, FT_DATASYNC = 0, 1, 2
FLCO_GROUP, FLCO_PRIVATE = 0x00, 0x03
FLCO_TA_HEADER = 0x04

# urfd-a's module talkgroups ([Modules] TG<M> with TGs = auto, plus the TG lines)
DEFAULT_TG = {"A": 9001, "B": 9002, "D": 262, "Z": 4026, "S": 4019}

GOLAY2087 = [
    0x0000, 0xB08E, 0xE093, 0x501D, 0x70A9, 0xC027, 0x903A, 0x20B4, 0x60DC, 0xD052, 0x804F, 0x30C1,
    0x1075, 0xA0FB, 0xF0E6, 0x4068, 0x7036, 0xC0B8, 0x90A5, 0x202B, 0x009F, 0xB011, 0xE00C, 0x5082,
    0x10EA, 0xA064, 0xF079, 0x40F7, 0x6043, 0xD0CD, 0x80D0, 0x305E, 0xD06C, 0x60E2, 0x30FF, 0x8071,
    0xA0C5, 0x104B, 0x4056, 0xF0D8, 0xB0B0, 0x003E, 0x5023, 0xE0AD, 0xC019, 0x7097, 0x208A, 0x9004,
    0xA05A, 0x10D4, 0x40C9, 0xF047, 0xD0F3, 0x607D, 0x3060, 0x80EE, 0xC086, 0x7008, 0x2015, 0x909B,
    0xB02F, 0x00A1, 0x50BC, 0xE032, 0x90D9, 0x2057, 0x704A, 0xC0C4, 0xE070, 0x50FE, 0x00E3, 0xB06D,
    0xF005, 0x408B, 0x1096, 0xA018, 0x80AC, 0x3022, 0x603F, 0xD0B1, 0xE0EF, 0x5061, 0x007C, 0xB0F2,
    0x9046, 0x20C8, 0x70D5, 0xC05B, 0x8033, 0x30BD, 0x60A0, 0xD02E, 0xF09A, 0x4014, 0x1009, 0xA087,
    0x40B5, 0xF03B, 0xA026, 0x10A8, 0x301C, 0x8092, 0xD08F, 0x6001, 0x2069, 0x90E7, 0xC0FA, 0x7074,
    0x50C0, 0xE04E, 0xB053, 0x00DD, 0x3083, 0x800D, 0xD010, 0x609E, 0x402A, 0xF0A4, 0xA0B9, 0x1037,
    0x505F, 0xE0D1, 0xB0CC, 0x0042, 0x20F6, 0x9078, 0xC065, 0x70EB, 0xA03D, 0x10B3, 0x40AE, 0xF020,
    0xD094, 0x601A, 0x3007, 0x8089, 0xC0E1, 0x706F, 0x2072, 0x90FC, 0xB048, 0x00C6, 0x50DB, 0xE055,
    0xD00B, 0x6085, 0x3098, 0x8016, 0xA0A2, 0x102C, 0x4031, 0xF0BF, 0xB0D7, 0x0059, 0x5044, 0xE0CA,
    0xC07E, 0x70F0, 0x20ED, 0x9063, 0x7051, 0xC0DF, 0x90C2, 0x204C, 0x00F8, 0xB076, 0xE06B, 0x50E5,
    0x108D, 0xA003, 0xF01E, 0x4090, 0x6024, 0xD0AA, 0x80B7, 0x3039, 0x0067, 0xB0E9, 0xE0F4, 0x507A,
    0x70CE, 0xC040, 0x905D, 0x20D3, 0x60BB, 0xD035, 0x8028, 0x30A6, 0x1012, 0xA09C, 0xF081, 0x400F,
    0x30E4, 0x806A, 0xD077, 0x60F9, 0x404D, 0xF0C3, 0xA0DE, 0x1050, 0x5038, 0xE0B6, 0xB0AB, 0x0025,
    0x2091, 0x901F, 0xC002, 0x708C, 0x40D2, 0xF05C, 0xA041, 0x10CF, 0x307B, 0x80F5, 0xD0E8, 0x6066,
    0x200E, 0x9080, 0xC09D, 0x7013, 0x50A7, 0xE029, 0xB034, 0x00BA, 0xE088, 0x5006, 0x001B, 0xB095,
    0x9021, 0x20AF, 0x70B2, 0xC03C, 0x8054, 0x30DA, 0x60C7, 0xD049, 0xF0FD, 0x4073, 0x106E, 0xA0E0,
    0x90BE, 0x2030, 0x702D, 0xC0A3, 0xE017, 0x5099, 0x0084, 0xB00A, 0xF062, 0x40EC, 0x10F1, 0xA07F,
    0x80CB, 0x3045, 0x6058, 0xD0D6,
]

QR1676 = [
    0x0000, 0x0273, 0x04E5, 0x0696, 0x09C9, 0x0BBA, 0x0D2C, 0x0F5F, 0x11E2, 0x1391, 0x1507, 0x1774,
    0x182B, 0x1A58, 0x1CCE, 0x1EBD, 0x21B7, 0x23C4, 0x2552, 0x2721, 0x287E, 0x2A0D, 0x2C9B, 0x2EE8,
    0x3055, 0x3226, 0x34B0, 0x36C3, 0x399C, 0x3BEF, 0x3D79, 0x3F0A, 0x411E, 0x436D, 0x45FB, 0x4788,
    0x48D7, 0x4AA4, 0x4C32, 0x4E41, 0x50FC, 0x528F, 0x5419, 0x566A, 0x5935, 0x5B46, 0x5DD0, 0x5FA3,
    0x60A9, 0x62DA, 0x644C, 0x663F, 0x6960, 0x6B13, 0x6D85, 0x6FF6, 0x714B, 0x7338, 0x75AE, 0x77DD,
    0x7882, 0x7AF1, 0x7C67, 0x7E14, 0x804F, 0x823C, 0x84AA, 0x86D9, 0x8986, 0x8BF5, 0x8D63, 0x8F10,
    0x91AD, 0x93DE, 0x9548, 0x973B, 0x9864, 0x9A17, 0x9C81, 0x9EF2, 0xA1F8, 0xA38B, 0xA51D, 0xA76E,
    0xA831, 0xAA42, 0xACD4, 0xAEA7, 0xB01A, 0xB269, 0xB4FF, 0xB68C, 0xB9D3, 0xBBA0, 0xBD36, 0xBF45,
    0xC151, 0xC322, 0xC5B4, 0xC7C7, 0xC898, 0xCAEB, 0xCC7D, 0xCE0E, 0xD0B3, 0xD2C0, 0xD456, 0xD625,
    0xD97A, 0xDB09, 0xDD9F, 0xDFEC, 0xE0E6, 0xE295, 0xE403, 0xE670, 0xE92F, 0xEB5C, 0xEDCA, 0xEFB9,
    0xF104, 0xF377, 0xF5E1, 0xF792, 0xF8CD, 0xFABE, 0xFC28, 0xFE5B,
]


# ------------------------------------------------------------------ bit helpers

def to_bits(data, nbits=None):
    out = []
    for b in data:
        for i in range(7, -1, -1):
            out.append((b >> i) & 1)
    return out if nbits is None else out[:nbits]


def from_bits(bits):
    bits = list(bits) + [0] * (-len(bits) % 8)
    out = bytearray(len(bits) // 8)
    for i, b in enumerate(bits):
        if b:
            out[i // 8] |= 0x80 >> (i % 8)
    return bytes(out)


def int_bits(value, n):
    return [(value >> (n - 1 - i)) & 1 for i in range(n)]


def bits_int(bits):
    v = 0
    for b in bits:
        v = (v << 1) | (1 if b else 0)
    return v


# ------------------------------------------------------------------ FEC

def _hamming15113_2(d):
    d[11] = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8]
    d[12] = d[1] ^ d[2] ^ d[3] ^ d[4] ^ d[6] ^ d[8] ^ d[9]
    d[13] = d[2] ^ d[3] ^ d[4] ^ d[5] ^ d[7] ^ d[9] ^ d[10]
    d[14] = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7] ^ d[10]


def _hamming1393(d):
    d[9] = d[0] ^ d[1] ^ d[3] ^ d[5] ^ d[6]
    d[10] = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7]
    d[11] = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8]
    d[12] = d[0] ^ d[2] ^ d[4] ^ d[5] ^ d[8]


def _hamming16114(d):
    d[11] = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8]
    d[12] = d[1] ^ d[2] ^ d[3] ^ d[4] ^ d[6] ^ d[8] ^ d[9]
    d[13] = d[2] ^ d[3] ^ d[4] ^ d[5] ^ d[7] ^ d[9] ^ d[10]
    d[14] = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7] ^ d[10]
    d[15] = d[0] ^ d[2] ^ d[5] ^ d[6] ^ d[8] ^ d[9] ^ d[10]


_BPTC_DATA_POS = (list(range(4, 12)) + list(range(16, 27)) + list(range(31, 42)) + list(range(46, 57))
                  + list(range(61, 72)) + list(range(76, 87)) + list(range(91, 102))
                  + list(range(106, 117)) + list(range(121, 132)))
assert len(_BPTC_DATA_POS) == 96


def bptc_encode(lc12):
    """96 bits -> 196 interleaved BPTC(196,96) bits."""
    d = [0] * 196
    for pos, bit in zip(_BPTC_DATA_POS, to_bits(lc12)):
        d[pos] = bit
    for r in range(9):
        row = d[r * 15 + 1: r * 15 + 16]
        _hamming15113_2(row)
        d[r * 15 + 1: r * 15 + 16] = row
    for c in range(15):
        col = [d[c + 1 + 15 * a] for a in range(13)]
        _hamming1393(col)
        for a in range(13):
            d[c + 1 + 15 * a] = col[a]
    raw = [0] * 196
    for a in range(196):
        raw[(a * 181) % 196] = d[a]
    return raw


def bptc_decode(raw):
    """196 interleaved bits -> (12 bytes, parity_ok). No error correction (UDP has no bit errors)."""
    d = [raw[(a * 181) % 196] for a in range(196)]
    ok = True
    for r in range(9):
        row = d[r * 15 + 1: r * 15 + 16]
        chk = list(row)
        _hamming15113_2(chk)
        ok &= chk == row
    for c in range(15):
        col = [d[c + 1 + 15 * a] for a in range(13)]
        chk = list(col)
        _hamming1393(chk)
        ok &= chk == col
    return from_bits([d[p] for p in _BPTC_DATA_POS]), ok


def _gf_tables():
    exp = [0] * 512
    log = [0] * 256
    x = 1
    for i in range(255):
        exp[i] = x
        log[x] = i
        x <<= 1
        if x & 0x100:
            x ^= 0x11D
    for i in range(255, 512):
        exp[i] = exp[i - 255]
    return exp, log


_EXP, _LOG = _gf_tables()


def _gmul(a, b):
    if a == 0 or b == 0:
        return 0
    return _EXP[_LOG[a] + _LOG[b]]


def rs129_parity(msg9):
    """Reed-Solomon (12,9) parity as MMDVMHost CRS129::encode: returns [p0, p1, p2]."""
    poly = [64, 56, 14, 1]
    par = [0, 0, 0, 0]
    for byte in msg9:
        db = byte ^ par[2]
        for j in range(2, 0, -1):
            par[j] = par[j - 1] ^ _gmul(poly[j], db)
        par[0] = _gmul(poly[0], db)
    return par[:3]


def full_lc(lc9, mask):
    p = rs129_parity(lc9)
    return bytes(lc9) + bytes([p[2] ^ mask, p[1] ^ mask, p[0] ^ mask])


def check_full_lc(lc12, mask):
    p = rs129_parity(lc12[:9])
    return lc12[9] == p[2] ^ mask and lc12[10] == p[1] ^ mask and lc12[11] == p[0] ^ mask


def golay2087_bits(cc, dt):
    """20 bit slot type for colour code + data type."""
    v = ((cc & 0x0F) << 4) | (dt & 0x0F)
    ck = GOLAY2087[v]
    return int_bits(v, 8) + int_bits(ck & 0xFF, 8) + int_bits((ck >> 12) & 0x0F, 4)


def golay2087_decode(bits20):
    """Nearest codeword -> (cc, dt, distance)."""
    best = None
    for v in range(256):
        cand = golay2087_bits(v >> 4, v & 0x0F)
        dist = sum(a != b for a, b in zip(cand, bits20))
        if best is None or dist < best[2]:
            best = (v >> 4, v & 0x0F, dist)
            if dist == 0:
                break
    return best


def emb_bits(cc, pi, lcss):
    """16 bit QR(16,7) EMB."""
    return int_bits(QR1676[((cc & 0x0F) << 3) | ((pi & 1) << 2) | (lcss & 3)], 16)


def emb_decode(bits16):
    code = bits_int(bits16)
    best = min(range(128), key=lambda v: bin(QR1676[v] ^ code).count("1"))
    return best >> 3, (best >> 2) & 1, best & 3, bin(QR1676[best] ^ code).count("1")


# ------------------------------------------------------------------ embedded LC (bursts B-E)

def embedded_encode(lc9):
    """9 byte LC -> 128 bits of embedded signalling (4 x 32 for bursts B-E)."""
    bits = to_bits(lc9)
    crc = sum(lc9) % 31
    data = [0] * 128
    data[106] = crc & 1
    data[90] = (crc >> 1) & 1
    data[74] = (crc >> 2) & 1
    data[58] = (crc >> 3) & 1
    data[42] = (crc >> 4) & 1
    b = 0
    for a in range(0, 11):
        data[a] = bits[b]; b += 1
    for a in range(16, 27):
        data[a] = bits[b]; b += 1
    for row in range(32, 112, 16):
        for a in range(row, row + 10):
            data[a] = bits[b]; b += 1
    for a in range(0, 112, 16):
        row = data[a:a + 16]
        _hamming16114(row)
        data[a:a + 16] = row
    for a in range(16):
        data[a + 112] = (data[a] ^ data[a + 16] ^ data[a + 32] ^ data[a + 48]
                         ^ data[a + 64] ^ data[a + 80] ^ data[a + 96])
    raw = [0] * 128
    b = 0
    for a in range(128):
        raw[a] = data[b]
        b += 16
        if b > 127:
            b -= 127
    return raw


def embedded_decode(raw128):
    """128 collected bits -> 9 byte LC or None if a check fails."""
    data = [0] * 128
    b = 0
    for a in range(128):
        data[b] = raw128[a]
        b += 16
        if b > 127:
            b -= 127
    for a in range(0, 112, 16):
        row = data[a:a + 16]
        chk = list(row)
        _hamming16114(chk)
        if chk != row:
            return None
    for a in range(16):
        if (data[a] ^ data[a + 16] ^ data[a + 32] ^ data[a + 48] ^ data[a + 64]
                ^ data[a + 80] ^ data[a + 96] ^ data[a + 112]):
            return None
    out = []
    out += data[0:11]
    out += data[16:27]
    for row in range(32, 112, 16):
        out += data[row:row + 10]
    lc = from_bits(out)
    crc = (data[42] << 4) | (data[58] << 3) | (data[74] << 2) | (data[90] << 1) | data[106]
    if sum(lc) % 31 != crc:
        return None
    return lc


class EmbeddedCollector:
    """Collects the 4 fragments (LCSS first 1, continuation 3, 3, last 2)."""

    def __init__(self):
        self.parts = []

    def push(self, lcss, bits32):
        if lcss == 1:
            self.parts = [bits32]
        elif lcss == 3:
            if 1 <= len(self.parts) <= 2:
                self.parts.append(bits32)
            else:
                self.parts = []
        elif lcss == 2:
            if len(self.parts) == 3:
                raw = sum(self.parts, []) + bits32
                self.parts = []
                return embedded_decode(raw)
            self.parts = []
        else:
            self.parts = []
        return None


# ------------------------------------------------------------------ talker alias

def talker_alias_lcs(text, fmt=3):
    """Talker alias LCs (header + blocks): fmt 0 = 7 bit, 1 = ISO 8859-1, 2 = UTF-8, 3 = UTF-16 BE."""
    if fmt == 0:
        chars = [ord(c) & 0x7F for c in text][:31]
        payload = sum((int_bits(c, 7) for c in chars), [])
        head = int_bits(0, 2) + int_bits(len(chars), 5)
    else:
        if fmt == 1:
            raw = text.encode("latin-1", "replace")
            length = len(raw)
        elif fmt == 2:
            raw = text.encode("utf-8")
            length = len(raw)
        else:
            raw = text.encode("utf-16-be")
            length = len(raw) // 2
        payload = to_bits(raw)
        head = int_bits(fmt, 2) + int_bits(length & 0x1F, 5) + [0]
    bits = head + payload
    bits = bits[:4 * 56]
    bits += [0] * (-len(bits) % 56)
    lcs = []
    for i in range(len(bits) // 56):
        lcs.append(bytes([FLCO_TA_HEADER + i, 0x00]) + from_bits(bits[i * 56:(i + 1) * 56]))
    return lcs


def gps_info_lc(lat, lon, pos_error=2):
    """GPS Info LC (FLCO 8, ETSI TS 102 361-2): 4 reserved bits, 3 of position error,
    longitude in 25 bits and latitude in 24 bits, two's complement."""
    lo = round(lon * (1 << 25) / 360.0) & 0x1FFFFFF
    la = round(lat * (1 << 24) / 180.0) & 0xFFFFFF
    bits = ((pos_error & 7) << 49) | (lo << 24) | la
    return bytes([0x08, 0x00]) + bits.to_bytes(7, "big")


def talker_alias_text(blocks):
    """blocks: dict index(0..3) -> 9 byte LC; returns (text, complete)."""
    if 0 not in blocks:
        return None, False
    data = b""
    n = 0
    while n in blocks:
        data += bytes(blocks[n][2:9])
        n += 1
    fmt = (data[0] >> 6) & 3
    length = (data[0] >> 1) & 0x1F
    bpc = (7, 8, 8, 16)[fmt]
    need_bits = 7 + (0 if fmt == 0 else 1) + length * bpc
    complete = len(data) * 8 >= need_bits
    bits = to_bits(data)
    if fmt == 0:
        chars = []
        for i in range(length):
            pos = 7 + 7 * i
            if pos + 7 > len(bits):
                break
            chars.append(chr(bits_int(bits[pos:pos + 7])))
        text = "".join(chars)
    elif fmt == 1:
        text = data[1:1 + length].decode("latin-1")
    elif fmt == 2:
        text = data[1:1 + length].split(b"\0")[0].decode("utf-8", "replace")
    else:
        text = data[1:1 + 2 * length].decode("utf-16-be", "replace")
    return text, complete


# ------------------------------------------------------------------ bursts

def data_burst(lc12, cc, dt, sync):
    """33 byte data burst: BPTC + slot type + sync."""
    raw = bptc_encode(lc12)
    st = golay2087_bits(cc, dt)
    bits = raw[:98] + st[:10] + int_bits(sync, 48) + st[10:] + raw[98:]
    assert len(bits) == 264
    return from_bits(bits)


def parse_data_burst(burst):
    bits = to_bits(burst)
    raw = bits[:98] + bits[166:]
    lc12, bptc_ok = bptc_decode(raw)
    cc, dt, dist = golay2087_decode(bits[98:108] + bits[156:166])
    sync = bits_int(bits[108:156])
    return lc12, bptc_ok, cc, dt, sync


def voice_burst(frames3, middle48):
    """3 x 9 byte AMBE frames + 48 bit middle field -> 33 byte burst."""
    ambe = to_bits(b"".join(frames3))
    assert len(ambe) == 216
    return from_bits(ambe[:108] + list(middle48) + ambe[108:])


# ------------------------------------------------------------------ data messages (ETSI TS 102 361-1)

def crc_ccitt(data):
    """B.3.8: x^16 + x^12 + x^5 + 1 from 0, inverted"""
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ (0x1021 if crc & 0x8000 else 0)) & 0xFFFF
    return crc ^ 0xFFFF


def crc_message(data):
    """B.3.9: the 32 bit CRC over the packet with its pad octets, the octets of each 16 bit word
    swapped, least significant octet first"""
    crc = 0
    for i in range(len(data)):
        crc ^= data[i ^ 1] << 24
        for _ in range(8):
            crc = ((crc << 1) ^ (0x04C11DB7 if crc & 0x80000000 else 0)) & 0xFFFFFFFF
    return crc.to_bytes(4, "little")


def slot_burst(info196, dt, cc=1, sync=SYNC_MS_DATA):
    """33 byte data burst from its 196 information bits"""
    st = golay2087_bits(cc, dt)
    return from_bits(info196[:98] + st[:10] + int_bits(sync, 48) + st[10:] + info196[98:])


def control_burst(data10, dt, **kw):
    """a CSBK or a data header: ten octets, their CRC with the data type's mask (B.3.12), BPTC"""
    crc = crc_ccitt(data10) ^ {DT_CSBK: 0xA5A5, DT_DATA_HEADER: 0xCCCC}[dt]
    return dt, slot_burst(bptc_encode(bytes(data10) + crc.to_bytes(2, "big")), dt, **kw)


# B.2.4: the trellis' state transitions (state = the tribit before), the dibit pairs of its 16
# points (+1 00, +3 01, -1 10, -3 11) and where the dibits go (four runs of every fourth pair)
_TRELLIS = ["084C2A6E", "4C2A6E08", "195D3B7F", "5D3B7F19", "3B7F195D", "7F195D3B", "2A6E084C", "6E084C2A"]
_POINTS = [0x2, 0xA, 0x7, 0xF, 0xE, 0x6, 0xB, 0x3, 0xD, 0x5, 0x8, 0x0, 0x1, 0x9, 0x4, 0xC]
_INTERLEAVE = [2 * pair + i for run in range(4) for pair in range(run, 49, 4) for i in (0, 1)]


def trellis_encode(data18):
    bits = to_bits(data18) + [0, 0, 0]
    dibits, state = [], 0
    for t in range(49):
        tribit = bits_int(bits[3 * t:3 * t + 3])
        point = _POINTS[int(_TRELLIS[state][tribit], 16)]
        dibits += [point >> 2, point & 3]
        state = tribit
    return sum((int_bits(dibits[i], 2) for i in _INTERLEAVE), [])


# octets a block has, and its 196 bits: BPTC, trellis, or as they are with four pad bits in the middle (B.2.5)
_RATES = {"1/2": (DT_RATE_12, 12, bptc_encode), "3/4": (DT_RATE_34, 18, trellis_encode),
          "1": (DT_RATE_1, 24, lambda d: to_bits(d[:12]) + [0] * 4 + to_bits(d[12:]))}


def csbk(src, dst, opcode, fid=0, octet2=0, octet3=0):
    """a control block for two stations, by default as the preamble has its fields"""
    return control_burst(bytes([0x80 | opcode, fid, octet2, octet3]) + dst.to_bytes(3, "big") + src.to_bytes(3, "big"), DT_CSBK)


def data_blocks(data, rate="1/2"):
    """whole blocks of data, without their header"""
    dt, size, encode = _RATES[rate]
    assert len(data) % size == 0
    return [(dt, slot_burst(encode(data[i:i + size]), dt)) for i in range(0, len(data), size)]


def data_message(src, dst, payload, rate="1/2", preambles=3, sap=4, group=False):
    """A message to a radio (group: to a talkgroup) as its bursts [(data type, 33 bytes)]: preambles (TS 102 361-2, 7.1.2.5),
    the header of unconfirmed data (8.2.1.1), the blocks with pad octets and the message's CRC."""
    size = _RATES[rate][1]
    pad = -(len(payload) + 4) % size
    data = payload + bytes(pad)
    blocks = data_blocks(data + crc_message(data), rate)
    head = (bytes([(0x80 if group else 0) | (pad & 0x10) | 0x02, sap << 4 | (pad & 0x0F)]) + dst.to_bytes(3, "big") + src.to_bytes(3, "big")
            + bytes([0x80 | len(blocks), 0]))
    ahead = [csbk(src, dst, 0x3D, octet2=0xC0 if group else 0x80, octet3=len(blocks) + 1 + n) for n in reversed(range(preambles))]
    return ahead + [control_burst(head, DT_DATA_HEADER)] + blocks


def data_response(src, dst, sap=4):
    """The acknowledgement of a message by the radio that got it (8.2.1.3, table 8.3: ACK), its only burst."""
    return [control_burst(bytes([0x01, sap << 4]) + dst.to_bytes(3, "big") + src.to_bytes(3, "big") + bytes([0, 1 << 3]), DT_DATA_HEADER)]


def split_voice_burst(burst):
    """33 byte burst -> ([3 x 9 byte frames], 48 middle bits)."""
    bits = to_bits(burst)
    ambe = from_bits(bits[:108] + bits[156:])
    return [ambe[0:9], ambe[9:18], ambe[18:27]], bits[108:156]


def voice_lc(src, dst, private=False, so=0):
    return bytes([FLCO_PRIVATE if private else FLCO_GROUP, 0x00, so & 0xFF,
                  (dst >> 16) & 0xFF, (dst >> 8) & 0xFF, dst & 0xFF,
                  (src >> 16) & 0xFF, (src >> 8) & 0xFF, src & 0xFF])


def parse_lc(lc):
    return {"flco": lc[0] & 0x3F, "fid": lc[1], "so": lc[2],
            "dst": int.from_bytes(lc[3:6], "big"), "src": int.from_bytes(lc[6:9], "big")}


def encode_pcm(pcm):
    """PCM -> list of 9 byte DMR AMBE frames, a multiple of 3 (whole bursts)."""
    pcm = np.asarray(pcm, dtype=np.int16)
    unit = 3 * audio.FRAME
    pad = (-len(pcm)) % unit
    if pad:
        pcm = np.concatenate([pcm, np.zeros(pad, dtype=np.int16)])
    return audio.encode("dmr", pcm)


def load_dmrid(path=None):
    path = path or os.path.join(audio.E2E, "config", "dmrid.dat")
    db = {}
    try:
        with open(path) as f:
            for line in f:
                p = line.strip().split(";")
                if len(p) >= 2 and p[0].isdigit():
                    db[int(p[0])] = (p[1], p[2] if len(p) > 2 else "")
    except OSError:
        pass
    return db


# ------------------------------------------------------------------ voice stream builder

class VoiceTx:
    """Builds the embedded signalling for bursts B-F, as MMDVMHost does: the voice LC
    in the embedded bits of every superframe, or a talker alias LC in every other one
    (from superframe ta_from on: a late alias)."""

    def __init__(self, lc9, cc=1, talker_alias=None, ta_format=3, duplex=False, ta_from=0, extra_lcs=(), pi=0):
        self.cc = cc
        self.pi = pi               # the EMB's privacy bit
        self.duplex = duplex
        self.voice_emb = embedded_encode(lc9)
        self.ta = [embedded_encode(x) for x in talker_alias_lcs(talker_alias, ta_format)] if talker_alias else []
        self.ta += [embedded_encode(x) for x in extra_lcs]   # e.g. a GPS Info LC, in turn with the alias
        self.superframe = 0
        self.ta_from = ta_from
        self.cur = self.voice_emb

    def middle(self, n):
        """48 bit middle field for burst n (0 = A ... 5 = F)."""
        if n == 0:
            k = self.superframe - self.ta_from
            if self.ta and k >= 0 and k % 2 == 1:
                self.cur = self.ta[(k // 2) % len(self.ta)]
            else:
                self.cur = self.voice_emb
            self.superframe += 1
            return int_bits(SYNC_BS_VOICE if self.duplex else SYNC_MS_VOICE, 48)
        if 1 <= n <= 4:
            lcss = 1 if n == 1 else (2 if n == 4 else 3)
            emb = emb_bits(self.cc, self.pi, lcss)
            return emb[:8] + self.cur[(n - 1) * 32:n * 32] + emb[8:]
        emb = emb_bits(self.cc, self.pi, 0)
        return emb[:8] + [0] * 32 + emb[8:]


class RxState:
    """Per received stream decoding state."""

    def __init__(self, sid):
        self.sid = sid
        self.last_seq = None
        self.next_burst = None
        self.collector = EmbeddedCollector()
        self.ta = {}
        self.ta_done = False
        self.bursts = 0
        self.burst_errors = 0
        self.seqs = []


# ------------------------------------------------------------------ MMDVM / Homebrew

class MMDVMClient(UdpClient):
    """An MMDVM hotspot (MMDVMHost / DMRGateway) on urfd's [MMDVM] master."""

    codec = "dmr"
    name = "mmdvm"

    def __init__(self, host, port=62030, callsign="DL1AAA", module="A", dmrid=1234001,
                 repeater_id=None, password="secret", tg=None, slot=2, cc=1, duplex=False,
                 talker_alias=None, ta_format=3, ping_interval=5.0, autolink=True,
                 send_options=None, local_port=0):
        super().__init__(host, port, callsign=callsign, module=module, local_port=local_port)
        self.dmrid = dmrid                       # the radio's id (DMRD source)
        self.repeater_id = repeater_id or dmrid  # the hotspot's id (login, DMRD rptr)
        self.password = password
        self.tg = tg if tg is not None else DEFAULT_TG.get(module, 4001 + ord(module) - ord("A"))
        self.slot = slot
        self.cc = cc
        self.duplex = duplex
        self.talker_alias = talker_alias
        self.ta_format = ta_format
        self.ping_interval = ping_interval
        self.autolink = autolink
        self.send_options = send_options
        self.replies = queue.Queue()
        self.logged_in = False
        self.last_ping = 0.0
        self.last_pong = 0.0
        self.pongs = 0
        self.pong_payloads = deque(maxlen=4)
        self.naks_after_login = 0
        self.closed_by_master = False
        self.empty_datagrams = 0
        self.rx_states = {}
        self.rx_slot, self.other_slot = 2, (None, {})    # the slot of cur and rx_states, those of the other one
        self.raw_rx = []                         # (time, DMRD bytes) while capturing
        self.tx_seq = 0
        self.dmrid_db = load_dmrid()

    # -- login ----------------------------------------------------------------
    def _id(self):
        return struct.pack(">I", self.repeater_id)

    def _expect(self, timeout):
        try:
            return self.replies.get(timeout=timeout)
        except queue.Empty:
            return None

    def _drain(self):
        while not self.replies.empty():
            self.replies.get_nowait()

    def login(self, timeout=3.0):
        """Homebrew login; returns 'ok', 'nak:<stage>' or 'timeout:<stage>'."""
        self.start()
        self._drain()
        self.send(b"RPTL" + self._id())
        r = self._expect(timeout)
        if r is None:
            return "timeout:RPTL"
        if r.startswith(b"MSTNAK"):
            return "nak:RPTL"
        if not r.startswith(b"RPTACK") or len(r) < 10:
            return "bad:RPTL:" + r.hex()
        salt = r[6:10]
        self.salt = salt
        digest = hashlib.sha256(salt + self.password.encode()).digest()
        self.send(b"RPTK" + self._id() + digest)
        r = self._expect(timeout)
        if r is None:
            return "timeout:RPTK"
        if r.startswith(b"MSTNAK"):
            return "nak:RPTK"
        self.send(self.config_packet())
        r = self._expect(timeout)
        if r is None:
            return "timeout:RPTC"
        if r.startswith(b"MSTNAK"):
            return "nak:RPTC"
        if self.send_options:
            self.send(b"RPTO" + self._id() + self.send_options.encode())
            r = self._expect(timeout)
            if r is None:
                return "timeout:RPTO"
            if r.startswith(b"MSTNAK"):
                return "nak:RPTO"
        self.logged_in = True
        self.last_ping = self.last_pong = time.monotonic()
        return "ok"

    def config_packet(self):
        """RPTC as MMDVMHost CDMRNetwork::writeConfig makes it (302 bytes)."""
        cs = self.callsign[:8]
        body = ("%-8.8s%09u%09u%02u%02u%8.8s%9.9s%03d%-20.20s%-19.19s%c%-124.124s%-40.40s%-40.40s" % (
            cs, 438800000, 431200000, 1, self.cc, "%08.4f" % 50.0, "%09.4f" % 8.0, 0,
            "e2e runner", "urfd e2e dmr", "3" if self.duplex else "4",
            "https://example.invalid", "20260101_e2e", "MMDVM_e2e")).encode()
        pkt = b"RPTC" + self._id() + body
        assert len(pkt) == 302, len(pkt)
        return pkt

    def connect(self, timeout=5.0):
        r = self.login(timeout=min(timeout, 3.0))
        if r != "ok":
            raise ConnectError(f"MMDVM login failed: {r}")
        if self.autolink:
            self.link(self.tg, self.slot)
        return self

    # urfd closes a stream only 1.6 s (STREAM_TIMEOUT) after its last packet, even
    # after a terminator: until then the module takes no other stream
    STREAM_HOLD = 1.8

    def link(self, tg=None, slot=None, private=False, wait=None):
        """Key up briefly (header + terminator) on a TG, as a radio does to link a slot."""
        self.send_frames([], tg=tg, slot=slot, private=private, pace=False)
        time.sleep(self.STREAM_HOLD if wait is None else wait)

    def unlink(self, slot=None, wait=None):
        self.link(4000, slot, wait=wait)

    def disconnect(self):
        if self.logged_in:
            # MMDVMHost: 9 bytes "RPTCL" + id
            self.send(b"RPTCL" + self._id())
            self.logged_in = False
        time.sleep(0.1)
        self.stop()

    def tick(self):
        if self.logged_in and time.monotonic() - self.last_ping >= self.ping_interval:
            self.last_ping = time.monotonic()
            try:
                self.send(b"RPTPING" + self._id())
            except OSError:
                pass

    # -- transmit ---------------------------------------------------------------
    def _dmrd(self, seq, src, dst, flags, sid, burst):
        return (b"DMRD" + bytes([seq & 0xFF]) + src.to_bytes(3, "big") + dst.to_bytes(3, "big")
                + struct.pack(">I", self.repeater_id) + bytes([flags]) + sid + burst + b"\x00\x00")

    def build_stream(self, frames, tg=None, slot=None, private=False, src=None, sid=None,
                     header=True, header_repeats=1, terminator=True, talker_alias=None, ta_format=None, ta_from=0,
                     gps=None, so=0, privacy_header=False, privacy_emb=False):
        """List of DMRD packets for a transmission: header(s), voice bursts, terminator.
        so: the service options of the voice LC (0x40: privacy); privacy_header: a PI header
        after the voice LC header, privacy_emb: the PI bit in the voice bursts, as an
        encrypted call has them."""
        tg = self.tg if tg is None else tg
        slot = self.slot if slot is None else slot
        src = self.dmrid if src is None else src
        sid = sid or struct.pack(">I", random.getrandbits(32))
        ta = self.talker_alias if talker_alias is None else talker_alias
        lc9 = voice_lc(src, tg, private, so)
        base = (0x80 if slot == 2 else 0) | (0x40 if private else 0)
        dsync = SYNC_BS_DATA if self.duplex else SYNC_MS_DATA
        pkts = []
        seq = 0
        if header:
            hb = data_burst(full_lc(lc9, VOICE_LC_HEADER_CRC_MASK), self.cc, DT_VOICE_LC_HEADER, dsync)
            for _ in range(header_repeats):
                pkts.append(("header", self._dmrd(seq, src, tg, base | (FT_DATASYNC << 4) | DT_VOICE_LC_HEADER, sid, hb)))
                seq += 1
        if privacy_header:
            pi = data_burst(bytes(12), self.cc, DT_VOICE_PI_HEADER, dsync)
            pkts.append(("header", self._dmrd(seq, src, tg, base | (FT_DATASYNC << 4) | DT_VOICE_PI_HEADER, sid, pi)))
            seq += 1
        vtx = VoiceTx(lc9, self.cc, ta, self.ta_format if ta_format is None else ta_format, self.duplex, ta_from,
                      extra_lcs=[gps_info_lc(*gps)] if gps else (), pi=int(privacy_emb))
        frames = list(frames)
        frames += [frames[-1]] * ((-len(frames)) % 3) if frames else []
        for i in range(0, len(frames), 3):
            n = (i // 3) % 6
            burst = voice_burst(frames[i:i + 3], vtx.middle(n))
            flags = base | ((FT_VOICESYNC << 4) if n == 0 else ((FT_VOICE << 4) | n))
            pkts.append(("voice", self._dmrd(seq, src, tg, flags, sid, burst)))
            seq += 1
        if terminator:
            tb = data_burst(full_lc(lc9, TERMINATOR_WITH_LC_CRC_MASK), self.cc, DT_TERMINATOR_WITH_LC, dsync)
            pkts.append(("terminator", self._dmrd(seq, src, tg, base | (FT_DATASYNC << 4) | DT_TERMINATOR_WITH_LC, sid, tb)))
        return pkts, sid

    def send_frames(self, frames, pace=True, drop_bursts=(), late_bursts=None, **kw):
        """drop_bursts: indices of voice bursts not sent (lost on the network),
        three AMBE frames each; their 60 ms pass as if they had been sent.
        late_bursts: {index: k} voice bursts sent only after the next k bursts;
        a burst still held at the end goes out before the terminator."""
        pkts, sid = self.build_stream(frames, **kw)
        pacer = Pacer(0.06)
        late = dict(late_bursts or {})
        burst = 0
        held = []                     # (send after this burst index, packet)
        for kind, p in pkts:
            if kind == "terminator":
                for _, h in held:
                    self.send(h)
                held = []
            if kind == "voice":
                burst += 1
                b = burst - 1
                if b in drop_bursts or b in late:
                    if b in late:
                        held.append((b + late[b], p))
                    if pace:
                        pacer.wait()
                    continue
            self.send(p)
            if kind == "voice":
                for due in [h for h in held if h[0] <= burst - 1]:
                    self.send(due[1])
                    held.remove(due)
            if pace and kind != "terminator":
                pacer.wait()
        return {"stream_id": sid.hex(), "packets": len(pkts), "frames": len(frames)}

    def send_pcm(self, pcm, **kw):
        frames = encode_pcm(pcm)
        info = self.send_frames(frames, **kw)
        info["sent_frames"] = frames
        return info

    def send_data(self, dst, bursts, private=True, new_stream_ids=False, src=None, slot=None):
        """The bursts of a message [(data type, 33 bytes)] at the slot's rate; new_stream_ids: every
        packet has one of its own, as some hotspots send data."""
        slot = self.slot if slot is None else slot
        base = (0x80 if slot == 2 else 0) | (0x40 if private else 0) | (FT_DATASYNC << 4)
        sid = random.getrandbits(32)
        pacer = Pacer(0.06)
        for seq, (dt, burst) in enumerate(bursts):
            if new_stream_ids:
                sid = random.getrandbits(32)
            self.send(self._dmrd(seq, self.dmrid if src is None else src, dst, base | dt, struct.pack(">I", sid), burst))
            pacer.wait()

    def data_packets(self, slot=2):
        """the data packets this slot got while capturing (raw_rx), in their order"""
        return [{"dt": d[15] & 0x0F, "burst": d[20:53], "seq": d[4], "src": int.from_bytes(d[5:8], "big"),
                 "dst": int.from_bytes(d[8:11], "big"), "rptr": int.from_bytes(d[11:15], "big"), "private": bool(d[15] & 0x40),
                 "sid": d[16:20].hex(), "t": t}
                for t, d in self.raw_rx if (d[15] >> 4) & 3 == FT_DATASYNC and d[15] & 0x0F > DT_TERMINATOR_WITH_LC
                and (d[15] & 0x80 != 0) == (slot == 2)]

    # -- receive ----------------------------------------------------------------
    def handle(self, data, addr):
        if not data:
            self.empty_datagrams += 1
            self.debug("empty datagram from master")
            return
        if data.startswith(b"DMRD") and len(data) >= 53:
            self.handle_dmrd(data)
        elif data.startswith(b"MSTPONG"):
            self.pongs += 1
            self.last_pong = time.monotonic()
            self.pong_payloads.append(data[7:])
        elif data.startswith(b"RPTACK"):
            self.replies.put(data)
        elif data.startswith(b"MSTNAK"):
            if self.logged_in:
                self.naks_after_login += 1
            self.replies.put(data)
        elif data.startswith(b"MSTCL"):
            self.closed_by_master = True
            self.logged_in = False
        else:
            self.unknown += 1
            self.debug(f"unknown {data[:16].hex()}")

    def callsign_of(self, dmrid):
        e = self.dmrid_db.get(dmrid) or self.dmrid_db.get(dmrid // 100 if dmrid > 9999999 else -1)
        return e[0] if e else str(dmrid)

    def start_capture(self):
        with self.lock:
            self.other_slot = (None, {})
        super().start_capture()

    def stop_capture(self):
        with self.lock:
            if self.other_slot[0] is not None:
                self.streams.append(self.other_slot[0])
            self.other_slot = (None, {})
        return super().stop_capture()

    def handle_dmrd(self, d):
        now = time.monotonic()
        seq = d[4]
        src = int.from_bytes(d[5:8], "big")
        dst = int.from_bytes(d[8:11], "big")
        rptr = int.from_bytes(d[11:15], "big")
        flags = d[15]
        slot = 2 if flags & 0x80 else 1
        private = bool(flags & 0x40)
        ftype = (flags >> 4) & 3
        low = flags & 0x0F
        sid = d[16:20].hex()
        burst = d[20:53]
        if self.capturing:
            self.raw_rx.append((now, bytes(d)))
        if slot != self.rx_slot:
            with self.lock:     # both slots may carry a call at the same time
                self.other_slot, (self.cur, self.rx_states) = (self.cur, self.rx_states), self.other_slot
                self.rx_slot = slot
        st = self.rx_states.get(sid)
        if ftype == FT_DATASYNC:
            lc12, bptc_ok, cc, dt, sync = parse_data_burst(burst)
            if low == DT_VOICE_LC_HEADER:
                lc_ok = check_full_lc(lc12, VOICE_LC_HEADER_CRC_MASK)
                lc = parse_lc(lc12)
                if st is not None and self.cur is not None and self.cur.meta.get("stream_id") == sid:
                    self.rx_meta(header_repeats=self.cur.meta.get("header_repeats", 1) + 1)
                    return
                st = RxState(sid)
                st.last_seq = seq
                self.rx_states = {sid: st}
                self.rx_begin(src=self.callsign_of(src), dst=str(dst), src_id=src, dst_id=dst, rptr_id=rptr,
                              slot=slot, private=private, stream_id=sid, header_seq=seq,
                              lc_src=lc["src"], lc_dst=lc["dst"], lc_flco=lc["flco"], lc_so=lc["so"],
                              lc_ok=bool(lc_ok and bptc_ok), slot_type_dt=dt, cc=cc,
                              sync=SYNCS.get(sync, hex(sync)), header_repeats=1)
            elif low == DT_TERMINATOR_WITH_LC:
                lc_ok = check_full_lc(lc12, TERMINATOR_WITH_LC_CRC_MASK)
                lc = parse_lc(lc12)
                if st is not None:
                    self._seq(st, seq)
                self.rx_meta(term_lc_src=lc["src"], term_lc_dst=lc["dst"], term_lc_flco=lc["flco"], term_lc_ok=bool(lc_ok and bptc_ok),
                             term_seq=seq, term_slot=slot, term_dt=dt)
                if self.cur is not None and self.cur.meta.get("stream_id") == sid:
                    self._finish_meta(st)
                    self.rx_end()
            return
        # voice
        if st is None or self.cur is None or self.cur.meta.get("stream_id") != sid:
            st = RxState(sid)
            self.rx_states = {sid: st}
            self.rx_begin(src=self.callsign_of(src), dst=str(dst), src_id=src, dst_id=dst, rptr_id=rptr,
                          slot=slot, private=private, stream_id=sid, no_header=True, first_seq=seq)
        self._seq(st, seq)
        n = 0 if ftype == FT_VOICESYNC else low
        if st.next_burst is not None and n != st.next_burst:
            st.burst_errors += 1
        st.next_burst = (n + 1) % 6
        st.bursts += 1
        frames, mid = split_voice_burst(burst)
        for f in frames:
            self.rx_frame(f)
        if n == 0:
            sync = bits_int(mid)
            if sync not in (SYNC_BS_VOICE, SYNC_MS_VOICE):
                self.rx_meta(bad_voice_sync=hex(sync))
        else:
            cc, pi, lcss, dist = emb_decode(mid[:8] + mid[40:])
            lc = st.collector.push(lcss, mid[8:40]) if 1 <= n <= 4 else None
            if n == 5:
                st.collector.parts = []
            if lc is not None:
                self._embedded_lc(st, lc)
        self._finish_meta(st)

    def _seq(self, st, seq):
        if st.last_seq is not None:
            gap = (seq - st.last_seq - 1) & 0xFF
            if 0 < gap < 128 and self.cur is not None:
                with self.lock:
                    if self.cur is not None:
                        self.cur.lost += 3 * gap
        st.last_seq = seq
        st.seqs.append(seq)

    def _embedded_lc(self, st, lc):
        flco = lc[0] & 0x3F
        if flco in (FLCO_GROUP, FLCO_PRIVATE):
            p = parse_lc(lc)
            self.rx_meta(emb_lc_src=p["src"], emb_lc_dst=p["dst"], emb_lc_flco=flco)
            with self.lock:
                if self.cur is not None:
                    self.cur.meta["emb_voice_lcs"] = self.cur.meta.get("emb_voice_lcs", 0) + 1
        elif FLCO_TA_HEADER <= flco <= FLCO_TA_HEADER + 3:
            idx = flco - FLCO_TA_HEADER
            if idx == 0 and 0 in st.ta and st.ta[0] != lc:
                st.ta = {}
            st.ta[idx] = lc
            text, complete = talker_alias_text(st.ta)
            with self.lock:
                if self.cur is not None:
                    self.cur.meta["ta_lcs"] = self.cur.meta.get("ta_lcs", 0) + 1
                    if text is not None:
                        self.cur.meta["talker_alias"] = text
                        self.cur.meta["talker_alias_complete"] = complete
                        self.cur.meta["talker_alias_format"] = (st.ta[0][2] >> 6) & 3
                        hist = self.cur.meta.setdefault("talker_aliases", [])
                        if complete and text not in hist:
                            hist.append(text)
        else:
            self.rx_meta(other_emb_flco=flco)

    def _finish_meta(self, st):
        if st is None:
            return
        with self.lock:
            if self.cur is not None:
                self.cur.meta["bursts"] = st.bursts
                self.cur.meta["burst_seq_errors"] = st.burst_errors


# ------------------------------------------------------------------ DMR+

class DMRPlusClient(UdpClient):
    """A DMR+ node (IPSC2 style 'dongle' protocol as xlxd/urfd implement it)."""

    codec = "dmr"
    name = "dmrplus"

    def __init__(self, host, port=8880, callsign="DL1AAA", module="A", dmrid=1234001,
                 keepalive=2.0, cc=1, local_port=0):
        super().__init__(host, port, callsign=callsign, module=module, local_port=local_port)
        self.dmrid = dmrid
        self.tg = 4001 + ord(module) - ord("A")
        self.keepalive = keepalive
        self.cc = cc
        self.replies = queue.Queue()
        self.connected = False
        self.last_ka = 0.0
        self.acks = 0
        self.naks = 0
        self.rx_states = {}
        self.raw_rx = []
        self.dmrid_db = load_dmrid()
        self.cur_src = None

    def connect_packet(self):
        return (b"%08d%04d" % (self.dmrid, self.tg)).ljust(31, b"\x00")

    def disconnect_packet(self):
        return (b"%08d%04d" % (self.dmrid, self.tg)).ljust(32, b"\x00")

    def connect(self, timeout=5.0):
        self.start()
        self.send(self.connect_packet())
        try:
            r = self.replies.get(timeout=timeout)
        except queue.Empty:
            raise ConnectError("DMR+: no answer")
        if not r.startswith(b"ACK OK"):
            raise ConnectError(f"DMR+: {r!r}")
        self.connected = True
        self.last_ka = time.monotonic()
        return self

    def disconnect(self):
        if self.connected:
            self.send(self.disconnect_packet())
            self.connected = False
        time.sleep(0.1)
        self.stop()

    def tick(self):
        if self.connected and time.monotonic() - self.last_ka >= self.keepalive:
            self.last_ka = time.monotonic()
            try:
                self.send(self.connect_packet())
            except OSError:
                pass

    @staticmethod
    def _swap(b):
        b = bytearray(b)
        for i in range(0, len(b) - 1, 2):
            b[i], b[i + 1] = b[i + 1], b[i]
        return bytes(b)

    def _packet(self, ptype, seq, slottype16, payload34, src, dst):
        cc = self.cc | (self.cc << 4)
        hdr = bytes([0, 0, 0, 0, seq & 0xFF, 0, 0, 0, ptype, 0, 5, 1, 2, 0, 0, 0])
        p = (hdr + b"\x22\x22" + slottype16 + bytes([cc, cc]) + b"\x11\x11" + b"\x00\x00"
             + payload34 + b"\x00\x00" + b"\x01\x00" + struct.pack("<I", dst & 0xFFFFFF)
             + struct.pack("<I", src & 0xFFFFFF))
        assert len(p) == 72, len(p)
        return p

    def build_stream(self, frames, src=None, dst=None, last=True):
        src = self.dmrid if src is None else src
        dst = self.tg if dst is None else dst
        lc9 = voice_lc(src, dst)
        pkts = []
        hb = data_burst(full_lc(lc9, VOICE_LC_HEADER_CRC_MASK), self.cc, DT_VOICE_LC_HEADER, SYNC_BS_DATA)
        pkts.append(self._packet(2, 0, b"\xEE\xEE", self._swap(hb + b"\x00"), src, dst))
        vtx = VoiceTx(lc9, self.cc, None, 3, duplex=True)
        frames = list(frames)
        frames += [frames[-1]] * ((-len(frames)) % 3) if frames else []
        nb = len(frames) // 3
        for i in range(nb):
            n = i % 6
            burst = voice_burst(frames[3 * i:3 * i + 3], vtx.middle(n))
            vs = n + 7
            ptype = 3 if (last and i == nb - 1) else 1
            pkts.append(self._packet(ptype, 4 + i, bytes([vs | (vs << 4)] * 2), self._swap(burst + b"\x00"), src, dst))
        return pkts

    def send_frames(self, frames, pace=True, **kw):
        pkts = self.build_stream(frames, **kw)
        pacer = Pacer(0.06)
        for p in pkts:
            self.send(p)
            if pace:
                pacer.wait()
        return {"packets": len(pkts), "frames": len(frames)}

    def send_pcm(self, pcm, **kw):
        frames = encode_pcm(pcm)
        info = self.send_frames(frames, **kw)
        info["sent_frames"] = frames
        return info

    def handle(self, data, addr):
        if data.startswith(b"ACK OK"):
            self.acks += 1
            self.replies.put(data)
            return
        if data.startswith(b"NAK OK"):
            self.naks += 1
            self.replies.put(data)
            return
        if len(data) != 72:
            self.unknown += 1
            self.debug(f"unknown {len(data)} {data[:16].hex()}")
            return
        now = time.monotonic()
        if self.capturing:
            self.raw_rx.append((now, bytes(data)))
        ptype = data[8]
        seq = data[4]
        dst = struct.unpack("<I", data[64:68])[0] & 0xFFFFFF
        src = struct.unpack("<I", data[68:72])[0] & 0xFFFFFF
        slot = 2 if data[16] == 0x22 else 1
        burst = self._swap(data[26:60])[:33]
        if ptype == 2:
            self.rx_states = {}
            self.cur_src = src
            self.rx_begin(src=self._cs(src), dst=str(dst), src_id=src, dst_id=dst, slot=slot,
                          header_seq=seq, call_type=data[62])
            return
        if ptype not in (1, 3):
            self.unknown += 1
            return
        if self.cur is None or self.cur_src != src:
            self.cur_src = src
            self.rx_begin(src=self._cs(src), dst=str(dst), src_id=src, dst_id=dst, slot=slot, no_header=True)
        st = self.rx_states.setdefault("s", RxState("s"))
        if st.last_seq is not None:
            gap = (seq - st.last_seq - 1) & 0xFF
            if 0 < gap < 128:
                with self.lock:
                    if self.cur is not None:
                        self.cur.lost += 3 * gap
        st.last_seq = seq
        n = (data[18] & 0x0F) - 7
        if st.next_burst is not None and n != st.next_burst:
            st.burst_errors += 1
        st.next_burst = (n + 1) % 6
        frames, mid = split_voice_burst(burst)
        for f in frames:
            self.rx_frame(f)
        self.rx_meta(burst_seq_errors=st.burst_errors)
        if ptype == 3:
            self.rx_end()

    def _cs(self, dmrid):
        e = self.dmrid_db.get(dmrid)
        return e[0] if e else str(dmrid)
