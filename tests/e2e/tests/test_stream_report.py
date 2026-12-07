"""tcd's stream report (tcd 0.21.0, urfd 4.39.0): after a transmission on a transcoded
module tcd tells urfd its levels, the AGC's gain, the FEC of its AMBE frames and what
the decoder repeated or muted; urfd adds the frames it filled in for network losses;
urfd puts them as "audio" into the last heard entry (WebSocket snapshot, user_report).

Module A: transcoded -> a report. Module S: not transcoded -> none.
Nothing in the report may name the vocoder (the dashboard is public).
Since urfd 4.40.6 every entry gets the stream's length as measured by urfd,
"duration_ms" at the top level, on every module (the dashboard hides kerchunks by it).
"""
import asyncio
import json
import os
import time

import numpy as np
import pytest

import audio
import floors
from clients.dstar import PROTOCOLS

# D-Star through tcd, the frames from the runner's AMBE vocoder
pytestmark = pytest.mark.needs_ambe

HOST = os.environ.get("URFD_A", "172.30.0.10")
OUT = "/e2e/out/results/report"


def save(test, data):
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, test + ".json"), "w") as f:
        json.dump(data, f, indent=1, default=str)


def ws_snapshot(timeout=5.0):
    import websockets

    def find(o):
        if isinstance(o, dict):
            if "last_heard" in o:
                return o
            for v in o.values():
                r = find(v)
                if r is not None:
                    return r
        return None

    async def go():
        async with websockets.connect(f"ws://{HOST}:10102", open_timeout=timeout) as ws:
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                s = find(json.loads(await asyncio.wait_for(ws.recv(), timeout)))
                if s is not None:
                    return s
        return None
    return asyncio.run(go())


def entry(callsign, module, wait=4.0):
    """The last heard entry of callsign on module, once it has its report (or after wait)."""
    end = time.monotonic() + wait
    e = None
    while time.monotonic() < end:
        e = None
        for x in (ws_snapshot() or {}).get("last_heard", []):
            if x.get("callsign", "").strip() == callsign and x.get("on_module") == module:
                e = x
                break
        if e and "audio" in e:
            return e
        time.sleep(0.5)
    return e


def transmit(callsign, module, pcm=None, frames=None):
    c = PROTOCOLS["dextra"](HOST, module=module, callsign=callsign, gw_module="B")
    c.connect()
    try:
        if frames is None:
            frames = audio.encode("dstar", pcm)
        c.send_ambe(frames)
        time.sleep(1.0)
    finally:
        c.disconnect(wait=0.5)
    return frames


def speech(seconds=4.0, gain_db=0.0):
    p = audio.load_fixture("en_male")[: int(seconds * audio.FS)].astype(np.float64)
    p *= 10 ** (gain_db / 20)
    return np.clip(p, -32768, 32767).astype(np.int16)


def test_report_normal():
    e = entry_after("DL1AAA", "A", speech())
    a = e["audio"]
    save("normal", e)
    assert 3500 <= a["duration_ms"] <= 4600, a
    # urfd's own length, from the stream's open to its close
    assert 3500 <= e.get("duration_ms", 0) <= 5200, e
    assert -30 <= a["level_in_db"] <= -10, a
    assert a["clipped_percent"] < floors.get("clip_percent"), a
    assert a["fec"]["frames"] > 150 and a["fec"]["uncorrectable"] == 0, a
    text = json.dumps(e).lower()
    # nothing of tcd's vocoders: the codec plugins in use (stack.sh) and the generic words
    for word in os.environ.get("E2E_CODECS", "").lower().split() + ["dvsi", "plugin", "vocoder"]:
        assert word not in text, word


def test_report_overdriven():
    e = entry_after("DL1BBB", "A", speech(gain_db=24))
    a = e["audio"]
    save("overdriven", e)
    assert a["peak_in_db"] >= -1.5, a
    # the share of speech frames that decode to -1 dBFS or above depends on the
    # vocoders (8.5 to 13 % measured); a normal transmission has 0 %
    assert a["clipped_percent"] > 5, a


def test_report_bit_errors():
    frames = [bytearray(f) for f in audio.encode("dstar", speech())]
    for i in range(20, len(frames), 10):
        # air bits 0, 1, 6 and 7 (byte 0, LSB first) are in the Golay(24,12) word:
        # four errors there are seen, never corrected (all bits flipped is a code word again)
        frames[i][0] ^= 0xC3
    e = entry_after("DL1CCC", "A", frames=[bytes(f) for f in frames])
    a = e["audio"]
    save("bit_errors", e)
    assert a["fec"]["uncorrectable"] >= 10, a
    # tcd-a decodes D-Star with a codec plugin: it says what it repeated or muted
    assert "decoder" in a and a["decoder"]["repeated"] + a["decoder"]["muted"] >= 5, a


def test_report_network_loss():
    frames = audio.encode("dstar", speech())
    c = PROTOCOLS["dextra"](HOST, module="A", callsign="DL1EEE", gw_module="B")
    c.connect()
    try:
        c.send_ambe(frames, drop=(40, 41, 42, 90, 91))	# lost on the network: urfd fills them in
        time.sleep(1.0)
    finally:
        c.disconnect(wait=0.5)
    e = entry("DL1EEE", "A")
    save("network_loss", e)
    assert e and "audio" in e, e
    assert e["audio"].get("network_lost") == 5, e["audio"]


def test_report_back_to_back():
    """The next station keys up at once: each transmission keeps its own report
    (urfd waits for a report after the next stream started)."""
    a = PROTOCOLS["dextra"](HOST, module="A", callsign="DL1FFF", gw_module="B")
    b = PROTOCOLS["dextra"](HOST, module="A", callsign="DL1AAA", gw_module="C")
    a.connect()
    b.connect()
    try:
        a.send_ambe(audio.encode("dstar", speech(2.0)))
        # the next one 0.25 s later, overdriven: urfd needs up to 0.2 s to close the
        # stream (one at once finds the module busy), tcd reports 0.3 s after it
        time.sleep(0.25)
        b.send_ambe(audio.encode("dstar", speech(2.0, gain_db=24)))
        time.sleep(1.0)
    finally:
        a.disconnect(wait=0.5)
        b.disconnect(wait=0.5)
    ea, eb = entry("DL1FFF", "A"), entry("DL1AAA", "A")
    save("back_to_back", {"first": ea, "second": eb})
    assert ea and "audio" in ea and eb and "audio" in eb, (ea, eb)
    assert ea["audio"]["clipped_percent"] < 10 < eb["audio"]["clipped_percent"], (ea["audio"], eb["audio"])


def test_no_report_untranscoded():
    transmit("DL1DDD", "S", speech(2.0))
    e = entry("DL1DDD", "S", wait=3.0)
    save("untranscoded", e)
    assert e is not None and "audio" not in e, e
    # no report, but urfd's length
    assert 1500 <= e.get("duration_ms", 0) <= 3200, e


def test_duration_kerchunk_untranscoded():
    """A kerchunk on a module without transcoding: urfd's length tells it (urfd 4.40.6)."""
    transmit("DL1GGG", "S", speech(0.6))
    e = entry("DL1GGG", "S", wait=2.0)
    save("kerchunk_untranscoded", e)
    assert e is not None and "audio" not in e, e
    assert 0 < e.get("duration_ms", 0) < 1500, e


def entry_after(callsign, module, pcm=None, frames=None):
    transmit(callsign, module, pcm, frames)
    e = entry(callsign, module)
    assert e is not None, "no last heard entry"
    assert "audio" in e, e
    return e
