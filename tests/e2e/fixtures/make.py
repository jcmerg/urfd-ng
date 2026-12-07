#!/usr/bin/env python3
"""Turns decoded speech into a fixture (called by make.sh, Python standard library only).

  make.py speech <out_name> <in.f32> [<in.f32> ...]   8 kHz mono float32 pieces of one speaker
  make.py tone <out_name>                             1 kHz sine, peak -20 dBFS, 3 s

speech: each piece is trimmed to its speech (the first to the last 20 ms frame within
40 dB of the piece's loudest frame), the pieces are joined with 0.35 s of silence, the
whole is scaled so that its active speech (the 20 ms frames above -50 dBFS after the
scaling) is at -20 dBFS, and framed by 0.3 s of silence in front and at least 0.3 s
behind, padded to whole 20 ms frames. Written as <out_name>.raw (s16le) and
<out_name>.wav (the same samples).
"""
import array
import math
import sys
import wave

FS = 8000
FRAME = 160          # 20 ms
LEAD = int(0.3 * FS)
GAP = int(0.35 * FS)
TARGET_DB = -20.0
ACTIVE_DB = -50.0


def frame_db(x, i):
    seg = x[i * FRAME:(i + 1) * FRAME]
    p = sum(v * v for v in seg) / FRAME
    return 10 * math.log10(p) if p > 0 else -200.0


def read_f32(path):
    a = array.array("f")
    with open(path, "rb") as f:
        a.frombytes(f.read())
    if sys.byteorder != "little":
        a.byteswap()
    return list(a)


def trim(x):
    n = len(x) // FRAME
    db = [frame_db(x, i) for i in range(n)]
    top = max(db)
    on = [i for i in range(n) if db[i] > top - 40]
    return x[on[0] * FRAME:(on[-1] + 1) * FRAME]


def active_gain(x):
    """the gain that puts the frames above ACTIVE_DB (after the gain) at TARGET_DB"""
    n = len(x) // FRAME
    power = [sum(v * v for v in x[i * FRAME:(i + 1) * FRAME]) / FRAME for i in range(n)]
    g = 1.0
    for _ in range(20):
        act = [p for p in power if p * g * g > 10 ** (ACTIVE_DB / 10)]
        level = 10 * math.log10(sum(act) / len(act) * g * g)
        step = 10 ** ((TARGET_DB - level) / 20)
        g *= step
        if abs(step - 1) < 1e-6:
            break
    return g


def write(name, samples):
    pcm = array.array("h", samples)
    if sys.byteorder != "little":
        pcm.byteswap()
    with open(name + ".raw", "wb") as f:
        f.write(pcm.tobytes())
    with wave.open(name + ".wav", "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(FS)
        w.writeframes(pcm.tobytes())


def speech(name, paths):
    x = []
    for i, p in enumerate(paths):
        if i:
            x += [0.0] * GAP
        x += trim(read_f32(p))
    g = active_gain(x)
    peak = max(abs(v) for v in x) * g
    if peak >= 1.0:
        sys.exit(f"{name}: the peak would clip ({peak:.2f})")
    out = [0] * LEAD + [int(round(v * g * 32767)) for v in x] + [0] * LEAD
    out += [0] * (-len(out) % FRAME)
    write(name, out)
    print(f"{name}: {len(out) / FS:.2f} s, gain {20 * math.log10(g):+.1f} dB, peak {20 * math.log10(peak):.1f} dBFS")


def tone(name):
    out = [int(32768 * 0.1 * math.sin(2 * math.pi * 1000 * n / FS)) for n in range(3 * FS)]
    pcm = array.array("h", out)
    if sys.byteorder != "little":
        pcm.byteswap()
    with open(name + ".raw", "wb") as f:
        f.write(pcm.tobytes())
    print(f"{name}: 3.00 s")


if __name__ == "__main__":
    if len(sys.argv) >= 4 and sys.argv[1] == "speech":
        speech(sys.argv[2], sys.argv[3:])
    elif len(sys.argv) == 3 and sys.argv[1] == "tone":
        tone(sys.argv[2])
    else:
        sys.exit(__doc__)
