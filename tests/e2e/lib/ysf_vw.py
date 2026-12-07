"""YSF VW (voice FR mode): IMBE 7200x4400 frames in YSF, the same FEC as P25 phase 1.

A VW voice frame carries 5 IMBE frames of 18 bytes (144 bits) at 0, 18, 36, 54, 72 of its
90-byte payload; the first frame after the header (fn 0, ft 1) carries data in its first 54
bytes and 2 IMBE frames (54, 72). Each IMBE frame: 4 Golay(23,12), 3 Hamming(15,11), 7 bits,
whitened from c0 and interleaved (MMDVMHost AMBEFEC.cpp, IMBE_INTERLEAVE). The 88 parameter
bits u0..u7 are kept as 11 bytes, MSB first, as tcd's P25 frames.
"""

IL = [0, 7, 12, 19, 24, 31, 36, 43, 48, 55, 60, 67, 72, 79, 84, 91, 96, 103, 108, 115, 120, 127, 132, 139,
      1, 6, 13, 18, 25, 30, 37, 42, 49, 54, 61, 66, 73, 78, 85, 90, 97, 102, 109, 114, 121, 126, 133, 138,
      2, 9, 14, 21, 26, 33, 38, 45, 50, 57, 62, 69, 74, 81, 86, 93, 98, 105, 110, 117, 122, 129, 134, 141,
      3, 8, 15, 20, 27, 32, 39, 44, 51, 56, 63, 68, 75, 80, 87, 92, 99, 104, 111, 116, 123, 128, 135, 140,
      4, 11, 16, 23, 28, 35, 40, 47, 52, 59, 64, 71, 76, 83, 88, 95, 100, 107, 112, 119, 124, 131, 136, 143,
      5, 10, 17, 22, 29, 34, 41, 46, 53, 58, 65, 70, 77, 82, 89, 94, 101, 106, 113, 118, 125, 130, 137, 142]
# the u vectors in the de-interleaved 144 bits: (start, data bits, code bits)
LAYOUT = [(0, 12, 23), (23, 12, 23), (46, 12, 23), (69, 12, 23), (92, 11, 15), (107, 11, 15), (122, 11, 15), (137, 7, 7)]
GOLAY_G = 0xC75


def _bits(n, v):
    return [(v >> (n - 1 - i)) & 1 for i in range(n)]


def _int(bits):
    v = 0
    for b in bits:
        v = (v << 1) | b
    return v


def golay23_encode(data12):
    r = data12 << 11
    for i in range(22, 10, -1):
        if r >> i & 1:
            r ^= GOLAY_G << (i - 11)
    return (data12 << 11) | (r & 0x7FF)


def golay23_syndrome(w):
    for i in range(22, 10, -1):
        if w >> i & 1:
            w ^= GOLAY_G << (i - 11)
    return w & 0x7FF


def hamming15_encode(d):
    """Hamming(15,11) of IMBE (MMDVMHost CHamming::encode15113_1), d: 11 bits."""
    return d + [d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[4] ^ d[5] ^ d[6],
                d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[7] ^ d[8] ^ d[9],
                d[0] ^ d[1] ^ d[4] ^ d[5] ^ d[7] ^ d[8] ^ d[10],
                d[0] ^ d[2] ^ d[4] ^ d[6] ^ d[7] ^ d[9] ^ d[10]]


def _pn(u0):
    p, out = 16 * u0, []
    for _ in range(114):
        p = (173 * p + 13849) % 65536
        out.append(1 if p >= 32768 else 0)
    return out


def imbe_encode(params11):
    """11 bytes (u0..u7) -> 18 bytes of a VW / P25 IMBE frame."""
    u = [(params11[i >> 3] >> (7 - (i & 7))) & 1 for i in range(88)]
    pos, c = 0, []
    for _, nd, nc in LAYOUT:
        d = u[pos:pos + nd]
        pos += nd
        if nc == 23:
            c += _bits(23, golay23_encode(_int(d)))
        elif nc == 15:
            c += hamming15_encode(d)
        else:
            c += d
    w = _pn(_int(u[:12]))
    c = c[:23] + [x ^ y for x, y in zip(c[23:137], w)] + c[137:]
    out = bytearray(18)
    for i in range(144):
        if c[i]:
            out[IL[i] >> 3] |= 0x80 >> (IL[i] & 7)
    return bytes(out)


def imbe_decode(block18):
    """18 bytes -> (11 bytes u0..u7, Golay syndromes of c0..c3). No correction."""
    c = [(block18[IL[i] >> 3] >> (7 - (IL[i] & 7))) & 1 for i in range(144)]
    syn = [golay23_syndrome(_int(c[0:23]))]
    c = c[:23] + [x ^ y for x, y in zip(c[23:137], _pn(_int(c[:12])))] + c[137:]
    syn += [golay23_syndrome(_int(c[s:s + 23])) for s in (23, 46, 69)]
    u = []
    for s, nd, _ in LAYOUT:
        u += c[s:s + nd]
    out = bytearray(11)
    for i, b in enumerate(u):
        if b:
            out[i >> 3] |= 0x80 >> (i & 7)
    return bytes(out), syn


def offsets(fn, ft):
    """Where the IMBE frames are in a VW voice payload."""
    return [54, 72] if (fn == 0 and ft == 1) else [0, 18, 36, 54, 72]
