"""Transcode = direct with D-Star and DMR set to the AMBE devices while the device is
phased out (tcd 0.22.6). Group ambe (run_all.sh, after test_ambe.py): tcd-a with one
pretend DV3003 (tools/ambe_stack.sh).

Seen on URF123 with two DV3003 phased out: DMR -> D-Star came out broken. The D-Star
target went the audio path (the choice dvsi, no device), and the DMR decoder's thread
touched the D-Star encoder's state with its newer frame in Transcode; the encoder, still
on an older frame, took that for a new transmission and started afresh at nearly every
frame. With Transcode = audio it was fine. Since 0.22.6 the stream goes to the codec
plugin directly from its first frame on, and the audio path is left alone.

Checked, in the pool and with fixed channels: DMR -> D-Star and D-Star -> DMR on
module A with the stick phased out, the choice dvsi and Transcode direct, against
Transcode audio: the audio arrives whole (PESQ, coverage) and, on direct, the plugin
codes it from the frames (transcodes).
Results: /e2e/out/results/tcddirect/<test>.json (+ .wav).
"""
import json
import os
import time
import urllib.request

import numpy as np
import pytest

import audio
import floors
from clients.dmr import MMDVMClient
from clients.dstar import DExtraClient

# D-Star and DMR on the codec plugin and a pretend AMBE device
pytestmark = pytest.mark.needs_ambe

A = os.environ.get("URFD_A", "172.30.0.10")
MONITOR = f"http://{A}:8080/api/"
RES = "/e2e/out/results/tcddirect"
# the codec's own loopback minus a margin (measured: dstar 3.06, dmr 3.05, tandem 2.77)
FLOOR = floors.get("dstar_dmr_tandem")


def api(path, body=None):
    req = urllib.request.Request(MONITOR + path, data=json.dumps(body).encode() if body is not None else None,
                                 method="POST" if body is not None else "GET",
                                 headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=5) as r:
        return json.loads(r.read().decode() or "{}")


def wait_for(cond, timeout=15, what="condition"):
    t0 = time.monotonic()
    while time.monotonic() - t0 < timeout:
        if cond():
            return
        time.sleep(0.25)
    raise AssertionError(f"timed out waiting for {what}")


def sw(codec):
    """the plugin's row for codec (dstar, dmr): decodes, encodes, transcodes"""
    s = api("stats")
    rows = [x for x in s["swvocoders"] if x["codec"] == codec and not x["builtin"]]
    return {k: sum(x.get(k, 0) for x in rows) for k in ("decodes", "encodes", "transcodes")}


def stick(key):
    devs = api("stats").get("devices") or []
    return devs[0].get(key) if devs else None


@pytest.fixture(scope="module", autouse=True)
def phased_out_dvsi():
    wait_for(lambda: api("stats")["reflector"]["connected"] and stick("online"), 30, "tcd with the pretend stick")
    stats = api("stats")
    before = {c: stats["codecs"][c]["use"] for c in ("dstar", "dmr")}
    try:
        for codec in before:
            api("codec", {"codec": codec, "use": "dvsi"})
        api("device", {"device": 0, "out": True})
        wait_for(lambda: stick("phase") == 2, 15, "the stick phased out")
        yield
    finally:
        # as the tests after these in the stack expect it (ambe_stack.sh: no pool, direct)
        api("agc", {"transcode_direct": True})
        api("device", {"device": 0, "out": False})
        api("pool", {"pool": False})
        for codec, use in before.items():
            api("codec", {"codec": codec, "use": use})
        wait_for(lambda: stick("phase") == 0 and stick("online"), 15, "the stick back")


def longest_gap(ref, deg, delay_ms):
    """the longest run of 20 ms frames silent in deg where ref speaks (audio.quality's
    dropouts, which also counts single quiet frames: DMR comes out some 13 dB lower)"""
    lag = int(round(delay_ms * audio.FS / 1000))
    d, r = (deg[lag:], ref) if lag >= 0 else (deg, ref[-lag:])
    n = min(len(r), len(d)) // audio.FRAME * audio.FRAME
    er = np.sqrt((r[:n].astype(float).reshape(-1, audio.FRAME) ** 2).mean(1))
    ed = np.sqrt((d[:n].astype(float).reshape(-1, audio.FRAME) ** 2).mean(1))
    gap = (er > 10 ** (-45 / 20) * 32768) & (ed < 10 ** (-60 / 20) * 32768)
    best = run = 0
    for g in gap:
        run = run + 1 if g else 0
        best = max(best, run)
    return best


def ref_pcm(seconds=6.0):
    p = audio.load_fixture("en_male")
    return p[: int(seconds * audio.FS) // 320 * 320]


MAKE = {
    "dmr": lambda: MMDVMClient(A, dmrid=1234004, callsign="DL1DDD", password="secret", module="A", tg=9001),
    "dstar": lambda: DExtraClient(A, callsign="DL1AAA", module="A"),
}


def connect(c):
    if isinstance(c, MMDVMClient):
        assert c.login() == "ok"
        c.link(wait=0.05)
    else:
        c.connect()
    return c


def transfer(src, dst, ref, sending=None):
    """sending: called right before the transmission is sent"""
    tx, rx = connect(MAKE[src]()), connect(MAKE[dst]())
    try:
        time.sleep(1.0)
        rx.start_capture()
        if sending:
            sending()
        tx.send_pcm(ref)
        rx.wait_quiet(1.0, timeout=15)
        return rx.stop_capture()
    finally:
        for c in (tx, rx):
            try:
                c.disconnect()
            except Exception:
                pass
        time.sleep(2.0)   # the stream's states and channels free again


@pytest.mark.parametrize("mode", ["direct", "audio"])
@pytest.mark.parametrize("src,dst", [("dmr", "dstar"), ("dstar", "dmr")])
@pytest.mark.parametrize("channels", ["pool", "fixed"])
def test_phased_out_dvsi(channels, src, dst, mode):
    """the pool, and fixed channels (module A's own channel is the phased out stick's)"""
    api("pool", {"pool": channels == "pool"})
    api("agc", {"transcode_direct": mode == "direct"})
    before = sw(dst)
    ref = ref_pcm()
    cap = transfer(src, dst, ref)
    after = sw(dst)
    deg = cap.pcm() if cap.streams else np.zeros(0, dtype=np.int16)
    name = f"{channels}_{src}_to_{dst}_{mode}"
    q = audio.quality(ref, deg, name)
    coded = {k: after[k] - before[k] for k in after}
    os.makedirs(RES, exist_ok=True)
    with open(os.path.join(RES, name + ".json"), "w") as f:
        json.dump({"test": name, "quality": q, "target_codec": coded}, f, indent=1, default=str)
    if len(deg):
        audio.save_wav(os.path.join(RES, name + ".wav"), deg)
    print(f"\n[{name}] {json.dumps(q, default=str)} {coded}")
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= FLOOR, q
    if mode == "direct":
        # coded from the source's frames, not from the audio
        assert coded["transcodes"] >= 200 and coded["encodes"] < 10, coded


@pytest.mark.parametrize("src,dst", [("dmr", "dstar"), ("dstar", "dmr")])
def test_switched_mid_transmission(src, dst):
    """Transcode switched to audio and back during a transmission coded directly: its
    rest goes the audio path, from the decoder's thread, and the audio stays whole (the
    encoder's state is one thread's at a time, tcd 0.22.6). At the switch the target's
    encoder starts afresh for the audio path (a short gap, up to some 250 ms for DMR)
    and the latency changes (about 22 ms direct, 60 ms on the audio path), so PESQ over
    the whole transmission says little: checked are the coverage, that the gap stays
    short (frames of 20 ms) and that the audio is not chopped (dropouts in all)."""
    import threading
    api("pool", {"pool": True})
    api("agc", {"transcode_direct": True})
    ref = ref_pcm(8.0)

    def switch():
        time.sleep(3.0)
        api("agc", {"transcode_direct": False})
        time.sleep(0.5)
        api("agc", {"transcode_direct": True})
    t = threading.Thread(target=switch)
    before = sw(dst)
    cap = transfer(src, dst, ref, sending=t.start)
    t.join()
    after = sw(dst)
    coded = {k: after[k] - before[k] for k in after}
    deg = cap.pcm() if cap.streams else np.zeros(0, dtype=np.int16)
    name = f"switched_{src}_to_{dst}"
    q = audio.quality(ref, deg, name)
    q["longest_gap"] = longest_gap(ref, deg, q.get("delay_ms") or 0) if len(deg) else None
    os.makedirs(RES, exist_ok=True)
    with open(os.path.join(RES, name + ".json"), "w") as f:
        json.dump({"test": name, "quality": q, "target_codec": coded}, f, indent=1, default=str)
    if len(deg):
        audio.save_wav(os.path.join(RES, name + ".wav"), deg)
    print(f"\n[{name}] {json.dumps(q, default=str)} {coded}")
    # some 3 s directly (150 frames, less the time send_pcm takes to begin), the
    # rest (some 5 s) on the audio path, also after direct is back on: a
    # transmission does not return to it
    assert coded["transcodes"] >= 100 and coded["encodes"] >= 200, coded
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert q["longest_gap"] is not None and q["longest_gap"] <= 15, q
    assert q["dropouts"] <= 30, q
