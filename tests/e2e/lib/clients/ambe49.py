"""AMBE+2 (2450 bps) helpers shared by the YSF (V/D mode 2) and NXDN clients.

YSF VD2 and NXDN carry the 49 raw AMBE+2 bits per 20 ms frame (12 bits A, 12 bits B,
25 bits C, the order DVSI chips call "raw 49"). DMR and the e2e vocoder ('dmr') use
the 72-bit FEC form: A as Golay(24,12), B as Golay(23,12) scrambled with the AMBE
PRNG seeded from A, C plain, all interleaved by DMR_A/B/C_TABLE.

This is the mapping MMDVMHost (YSF2DMR/NXDN2DMR ModeConv) and urfd (YSFUtils.cpp,
NXDNProtocol.cpp encode()/decode()) use, written independently here.
"""

DMR_A_TABLE = [0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44,
               48, 52, 56, 60, 64, 68, 1, 5, 9, 13, 17, 21]
DMR_B_TABLE = [25, 29, 33, 37, 41, 45, 49, 53, 57, 61, 65, 69,
               2, 6, 10, 14, 18, 22, 26, 30, 34, 38, 42]
DMR_C_TABLE = [46, 50, 54, 58, 62, 66, 70, 3, 7, 11, 15, 19, 23,
               27, 31, 35, 39, 43, 47, 51, 55, 59, 63, 67, 71]

GOLAY_23_12_POLY = 0xC75   # x^11+x^10+x^6+x^5+x^4+x^2+1


def get_bit(buf, i):
    return (buf[i >> 3] >> (7 - (i & 7))) & 1


def set_bit(buf, i, v):
    if v:
        buf[i >> 3] |= 0x80 >> (i & 7)
    else:
        buf[i >> 3] &= ~(0x80 >> (i & 7)) & 0xFF


def _golay23_parity(data12):
    r = data12 << 11
    for i in range(22, 10, -1):
        if r & (1 << i):
            r ^= GOLAY_23_12_POLY << (i - 11)
    return r & 0x7FF


def golay23(data12):
    """23-bit Golay codeword: data in bits 22..11, parity in 10..0."""
    return (data12 << 11) | _golay23_parity(data12)


def golay24(data12):
    """Extended Golay(24,12): golay23 << 1 | overall even parity."""
    c = golay23(data12)
    return (c << 1) | (bin(c).count("1") & 1)


def _prng(u0):
    pr = 16 * u0
    v = 0
    for _ in range(23):
        pr = (173 * pr + 13849) & 0xFFFF
        v = (v << 1) | (pr >> 15)
    return v


PRNG = [_prng(i) for i in range(4096)]


def ambe72_to_abc(frame):
    """9-byte DMR AMBE+2 frame -> (a12, b12, c25), no error correction (data bits only)."""
    a = 0
    for p in DMR_A_TABLE:
        a = (a << 1) | get_bit(frame, p)
    b = 0
    for p in DMR_B_TABLE:
        b = (b << 1) | get_bit(frame, p)
    c = 0
    for p in DMR_C_TABLE:
        c = (c << 1) | get_bit(frame, p)
    a12 = a >> 12
    b12 = (b ^ PRNG[a12]) >> 11
    return a12, b12, c


def abc_to_ambe72(a12, b12, c25):
    """(a12, b12, c25) -> 9-byte DMR AMBE+2 frame with valid Golay FEC."""
    out = bytearray(9)
    a = golay24(a12)
    b = golay23(b12) ^ PRNG[a12]
    for i, p in enumerate(DMR_A_TABLE):
        set_bit(out, p, (a >> (23 - i)) & 1)
    for i, p in enumerate(DMR_B_TABLE):
        set_bit(out, p, (b >> (22 - i)) & 1)
    for i, p in enumerate(DMR_C_TABLE):
        set_bit(out, p, (c25 >> (24 - i)) & 1)
    return bytes(out)


def abc_to_int49(a12, b12, c25):
    return (a12 << 37) | (b12 << 25) | c25


def int49_to_abc(v):
    return (v >> 37) & 0xFFF, (v >> 25) & 0xFFF, v & 0x1FFFFFF


def ambe72_to_int49(frame):
    return abc_to_int49(*ambe72_to_abc(frame))


def int49_to_ambe72(v):
    return abc_to_ambe72(*int49_to_abc(v))


def normalize72(frame):
    """Re-encode a 72-bit frame from its data bits (what a 49-bit hop leaves of it)."""
    return int49_to_ambe72(ambe72_to_int49(frame))
