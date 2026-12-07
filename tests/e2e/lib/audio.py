"""Audio helpers for the e2e tests: fixtures, vocoder, alignment and quality metrics.

All audio is 8 kHz mono int16 (numpy). A frame is 160 samples (20 ms).
"""
import os
import subprocess
import tempfile

import numpy as np

FS = 8000
FRAME = 160
E2E = os.environ.get("E2E_DIR", "/e2e")
# the speech samples: the host directory E2E_FIXTURES (default fixtures/), mounted here
# by docker-compose.yml
FIXTURES = os.path.join(E2E, "fixtures")

# frame size in bytes per 20 ms (c2_1600: 8 bytes per 40 ms)
CODEC_FRAME_BYTES = {"dstar": 9, "dmr": 9, "imbe": 11, "c2_3200": 8, "c2_1600": 8}


def load_fixture(name="en_male"):
    return np.fromfile(os.path.join(FIXTURES, name + ".raw"), dtype="<i2")


def save_raw(path, pcm):
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    np.asarray(pcm, dtype="<i2").tofile(path)


def save_wav(path, pcm):
    import wave
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(FS)
        w.writeframes(np.asarray(pcm, dtype="<i2").tobytes())


# ---------------------------------------------------------------- vocoder

# dstar and dmr go through the first codec plugin of the stacks (VOCODER_PLUGIN, set by
# stack.sh with E2E_AMBE=1); without one, tests that need them are @pytest.mark.needs_ambe
AMBE_CODECS = ("dstar", "dmr")


def _vocoder(op, codec, data):
    with tempfile.TemporaryDirectory() as d:
        i, o = os.path.join(d, "in"), os.path.join(d, "out")
        with open(i, "wb") as f:
            f.write(data)
        r = subprocess.run(["vocoder", op, codec, i, o], capture_output=True)
        if r.returncode:
            hint = " (a test without @pytest.mark.needs_ambe?)" if codec in AMBE_CODECS and not os.environ.get("VOCODER_PLUGIN") else ""
            raise RuntimeError(f"vocoder {op} {codec}: {r.stderr.decode(errors='replace').strip()}{hint}")
        with open(o, "rb") as f:
            return f.read()


def encode(codec, pcm):
    """PCM -> list of codec frames (bytes)."""
    pcm = np.asarray(pcm, dtype="<i2")
    unit = 320 if codec == "c2_1600" else 160
    pcm = pcm[: len(pcm) // unit * unit]
    raw = _vocoder("enc", codec, pcm.tobytes())
    n = CODEC_FRAME_BYTES[codec]
    return [raw[i:i + n] for i in range(0, len(raw), n)]


def decode(codec, frames):
    """list of codec frames -> PCM. One transmission (decoder state from the first frame)."""
    if not frames:
        return np.zeros(0, dtype=np.int16)
    raw = _vocoder("dec", codec, b"".join(frames))
    return np.frombuffer(raw, dtype="<i2").copy()


# ---------------------------------------------------------------- metrics

def dbfs(x):
    x = np.asarray(x, dtype=float)
    if len(x) == 0:
        return -120.0
    r = np.sqrt(np.mean(x ** 2)) / 32768
    return 20 * np.log10(max(r, 1e-6))


def active_level(x, gate=-50.0):
    """RMS level in dBFS of the 20 ms frames above the gate (a simple P.56 stand-in)."""
    x = np.asarray(x, dtype=float)
    n = len(x) // FRAME
    if n == 0:
        return -120.0
    fr = x[: n * FRAME].reshape(n, FRAME)
    e = np.sqrt((fr ** 2).mean(1)) / 32768
    act = e[e > 10 ** (gate / 20)]
    if len(act) == 0:
        return -120.0
    return 20 * np.log10(np.sqrt((act ** 2).mean()))


def align(ref, deg, max_lag_s=3.0):
    """Delay (samples) of deg against ref by cross-correlation of the envelopes, then
    refined on the samples. Returns (lag, corr): deg[lag:] lines up with ref."""
    ref = np.asarray(ref, dtype=float)
    deg = np.asarray(deg, dtype=float)
    if len(deg) < FRAME or len(ref) < FRAME:
        return 0, 0.0
    from scipy.signal import correlate
    # coarse: 4 ms envelopes
    def env(x):
        n = len(x) // 32
        return np.sqrt((x[: n * 32].reshape(n, 32) ** 2).mean(1))
    er, ed = env(ref), env(deg)
    c = correlate(ed - ed.mean(), er - er.mean(), mode="full")
    lags = np.arange(-len(er) + 1, len(ed))
    keep = np.abs(lags) <= max_lag_s * FS / 32
    c, lags = c[keep], lags[keep]
    coarse = int(lags[np.argmax(c)]) * 32
    # fine: +-64 samples on the signal itself
    best, bestc = coarse, -1.0
    seg = ref[: min(len(ref), 4 * FS)]
    for lag in range(coarse - 64, coarse + 65):
        if lag < 0 or lag + len(seg) > len(deg):
            continue
        d = deg[lag:lag + len(seg)]
        den = np.sqrt((seg ** 2).sum() * (d ** 2).sum())
        if den <= 0:
            continue
        cc = float((seg * d).sum() / den)
        if abs(cc) > bestc:
            best, bestc = lag, abs(cc)
    return best, bestc


def quality(ref, deg, label=""):
    """Compare a received transmission with the reference that was sent.

    Returns a dict: duration, delay_ms, level_ref/deg (active dBFS), gain_db,
    pesq (P.862 narrowband MOS-LQO), stoi, envelope correlation, dropouts
    (20 ms frames that are silent in deg but active in ref)."""
    ref = np.asarray(ref, dtype=np.int16)
    deg = np.asarray(deg, dtype=np.int16)
    res = {"label": label, "ref_s": round(len(ref) / FS, 2), "deg_s": round(len(deg) / FS, 2)}
    if len(deg) < FS // 2:
        res.update(ok=False, error="no or too little audio received")
        return res
    lag, corr = align(ref, deg)
    res["delay_ms"] = round(lag / FS * 1000, 1)
    if lag >= 0:
        d = deg[lag:]
        r = ref
    else:
        d = deg
        r = ref[-lag:]
    n = min(len(r), len(d))
    r, d = r[:n], d[:n]
    res["level_ref"] = round(active_level(r), 1)
    res["level_deg"] = round(active_level(d), 1)
    res["gain_db"] = round(res["level_deg"] - res["level_ref"], 1)
    res["coverage"] = round(n / len(ref), 3)
    # envelope correlation (robust against vocoder phase changes)
    m = n // FRAME
    er = np.sqrt((r[: m * FRAME].astype(float).reshape(m, FRAME) ** 2).mean(1))
    ed = np.sqrt((d[: m * FRAME].astype(float).reshape(m, FRAME) ** 2).mean(1))
    res["env_corr"] = round(float(np.corrcoef(er, ed)[0, 1]), 3) if m > 2 and er.std() > 0 and ed.std() > 0 else 0.0
    act = er > 10 ** (-45 / 20) * 32768
    silent = ed < 10 ** (-60 / 20) * 32768
    res["dropouts"] = int((act & silent).sum())
    res["active_frames"] = int(act.sum())
    try:
        from pesq import pesq
        res["pesq"] = round(float(pesq(FS, r.astype(float), d.astype(float), "nb")), 2)
    except Exception as e:  # pesq refuses silence or too short signals
        res["pesq"] = None
        res["pesq_error"] = str(e)[:80]
    try:
        from pystoi import stoi
        res["stoi"] = round(float(stoi(r.astype(float), d.astype(float), FS, extended=False)), 3)
    except Exception:
        res["stoi"] = None
    res["ok"] = True
    return res
