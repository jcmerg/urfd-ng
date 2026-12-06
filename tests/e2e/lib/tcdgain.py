"""Same-mode gain of tcd (0.23.4): P25GainMode, M17GainMode, DStarGainMode, ...

With P25GainMode = on (tcd's default) a P25 or YSF VW frame on a transcoded
module keeps every parameter but b2 (G1, the level): tcd puts the AGC's gain and
OutputGainIMBE there. mask_imbe_b2() clears those six bits so that such a frame
can be compared with the one sent. tcd_mode() switches a mode on the stack's tcd
through its monitor REST API (tcd-a shares urfd-a's address, port 8080).
"""
import contextlib
import json
import math
import urllib.request


def _bit(f, i):
    return (f[i >> 3] >> (7 - (i & 7))) & 1


def imbe_b2_positions(frame):
    """The bits of b2 (its bit 5 first) in an 11-byte IMBE frame (u0..u7, MSB first),
    None for a frame that is no voice. As tcd/BitstreamGain.h, after TIA-102.BABA."""
    b0 = 0
    for i in (0, 1, 2, 3, 4, 5, 85, 86):
        b0 = (b0 << 1) | _bit(frame, i)
    if b0 > 207:
        return None
    w0 = 4.0 * math.pi / (b0 + 39.5)
    L = int(0.9254 * int(math.pi / w0 + 0.25))
    if L < 9 or L > 56:
        return None
    p = 51 + min((L - 9 + 2) // 3, 9)
    return (6, 7, 8, p, p + 1, 84)


def mask_imbe_b2(frame):
    """The frame with its b2 bits cleared (bytes)."""
    f = bytearray(frame)
    pos = imbe_b2_positions(f)
    for i in pos or ():
        f[i >> 3] &= ~(0x80 >> (i & 7)) & 0xFF
    return bytes(f)


def _post(host, path, body, port=8080):
    req = urllib.request.Request(f"http://{host}:{port}/{path}", data=json.dumps(body).encode(), method="POST")
    with urllib.request.urlopen(req, timeout=5) as r:
        return json.loads(r.read() or b"{}")


@contextlib.contextmanager
def tcd_mode(host, **settings):
    """Sets tcd monitor settings (api/agc keys, e.g. same_p25=False) for a
    block and sets them back to on afterwards (the stack's defaults)."""
    _post(host, "api/agc", settings)
    try:
        yield
    finally:
        _post(host, "api/agc", {k: True if isinstance(v, bool) else 1 for k, v in settings.items()})
