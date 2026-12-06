"""YSF VW (voice FR mode, IMBE) against urfd-a (urfd 4.31.0).

Run in the runner:  pytest -q tests/test_ysf_vw.py
Results: /e2e/out/results/ysfvw/<test>.json (+ .wav).

A VW talker reaches the transcoder as P25 (the same IMBE): DMR, D-Star and M17 get it transcoded, P25 the
very frames, YSF on a transcoded module DN. On a module without transcoder (D) YSF gets it as VW.
Modules: A transcoded (DG-ID 10, P25 autolink), B transcoded and listed in [YSF] VWModules (DG-ID 11: VW stays
VW to YSF), D not transcoded (DG-ID 13), Z the echo module, transcoded and listed (DG-ID 35).
"""
import json
import os
import threading
import time

import numpy as np
import pytest

import audio
import floors
from clients.dmr import MMDVMClient
from clients.dstar import DExtraClient
from clients.m17 import M17Client
from clients.p25 import P25Client
from base import Admin
from clients.ysf import YSFClient
from tcdgain import mask_imbe_b2, tcd_mode

HOST = os.environ.get("URFD_A", "172.30.0.10")
OUT = "/e2e/out/results/ysfvw"
DGID = {"A": 10, "B": 11, "D": 13, "Z": 35}
# PESQ floors (en_male, 6 s): the first green run minus 0.3 (2.41, 2.84, 2.40, 2.32). DMR, M17 and YSF
# score lower than P25 on the same path although second by second they are the same (2.94 2.80 3.07
# 2.39 3.03 against 2.94 2.82 3.12 2.20 3.05): VW speech starts about 85 ms later (the header, then a
# first frame with 40 ms of speech in its 100 ms), which PESQ over the whole file holds against it.
# (the codec plugin's floors, lib/floors.py)
FLOOR = {"dmr": floors.get("ysfvw_dmr"), "dstar": floors.get("ysfvw_dstar"),
         "m17": floors.get("ysfvw_m17"), "ysf_dn": floors.get("ysfvw_ysfdn")}


def fixture(seconds=6.0, name="en_male"):
    p = audio.load_fixture(name)
    return p[: int(seconds * audio.FS) // 160 * 160]


def save(test, data, pcm=None):
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, test + ".json"), "w") as f:
        json.dump(data, f, indent=1, default=lambda o: o.item() if hasattr(o, "item") else str(o))
    if pcm is not None and len(pcm):
        audio.save_wav(os.path.join(OUT, test + ".wav"), pcm)


class Linked:
    def __init__(self, *clients):
        self.c = clients

    def __enter__(self):
        for c in self.c:
            if isinstance(c, MMDVMClient):
                assert c.login() == "ok"
                c.link(wait=0.05)
            else:
                c.connect()
        time.sleep(1.0)
        return self.c

    def __exit__(self, *a):
        for c in self.c:
            try:
                c.disconnect()
            except Exception:
                pass
        time.sleep(0.3)


def ysf(cs="DL1AAA", module="A"):
    return YSFClient(HOST, callsign=cs, dgid=DGID[module])


def select(c, module):
    """A YSF client changes module with a transmission: key up shortly with the DG-ID."""
    c.send_frames([], dgid=DGID[module])
    time.sleep(1.5)


def longest(cap):
    return max(cap.streams, key=lambda s: len(s.frames)) if cap.streams else None


def vw_tx(tx, rxs, pcm, **kw):
    """tx sends pcm as VW, every rx captures; returns (captures, sent IMBE frames)."""
    imbe = audio.encode("imbe", pcm)
    for r in rxs:
        r.start_capture()
    tx.send_vw(imbe, **kw)
    for r in rxs:
        r.wait_quiet(1.5, timeout=15)
    time.sleep(0.5)
    return [r.stop_capture() for r in rxs], imbe


def quality(test, pcm, codec, s):
    deg = audio.decode(codec, s.frames) if s is not None else np.zeros(0, dtype=np.int16)
    q = audio.quality(pcm, deg, label=test) if s is not None else {"ok": False}
    save(test, {"quality": q, "meta": s.meta if s is not None else None}, deg)
    print(f"\n[{test}] {json.dumps(q, default=str)}")
    return q


def assert_audio(q, floor):
    assert q.get("ok"), q
    assert q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q


def match(sent, got, key=None):
    """Fraction of received frames equal to a sent frame at one common offset
    (compared as key(frame) when given)."""
    if key:
        sent, got = [key(f) for f in sent], [key(f) for f in got]
    best = 0
    for off in range(-10, 11):
        n = sum(1 for j, f in enumerate(got) if 0 <= j + off < len(sent) and sent[j + off] == f)
        best = max(best, n)
    return best / max(len(got), 1)


@pytest.mark.parametrize("dst", [pytest.param("dmr", marks=pytest.mark.needs_ambe),
                                 pytest.param("dstar", marks=pytest.mark.needs_ambe), "m17"])
def test_vw_transcoded(dst):
    """VW on A to DMR, D-Star and M17: through the transcoder as P25."""
    rx = {"dmr": lambda: MMDVMClient(HOST, dmrid=1234004, callsign="DL1DDD", password="secret", module="A", tg=9001),
          "dstar": lambda: DExtraClient(HOST, callsign="DL1EEE", module="A"),
          "m17": lambda: M17Client(HOST, callsign="DL1HHH", module="A")}[dst]()
    tx = ysf("DL1AAA", "A")
    pcm = fixture()
    with Linked(tx, rx):
        caps, _ = vw_tx(tx, [rx], pcm)
    q = quality(f"vw_to_{dst}", pcm, rx.codec, longest(caps[0]))
    assert_audio(q, FLOOR[dst])


@pytest.mark.parametrize("gain", ["on", "off"])
def test_vw_to_p25_bit_exact(gain):
    """VW on A to P25: the very IMBE frames, no transcoding. With P25GainMode =
    on (tcd's default) tcd puts the AGC's gain into b2, every other bit stays;
    off: bit exact."""
    tx, rx = ysf("DL1AAA", "A"), P25Client(HOST, callsign="DL1GGG", src_id=1234007)
    with tcd_mode(HOST, same_p25=(gain == "on")), Linked(tx, rx):
        caps, sent = vw_tx(tx, [rx], fixture())
    s = longest(caps[0])
    assert s is not None, caps[0].summary()
    m = match(sent, s.frames)
    m_b2 = match(sent, s.frames, key=mask_imbe_b2)
    save(f"vw_to_p25_bit_exact_{gain}", {"frames": len(s.frames), "match": m, "match_but_b2": m_b2,
                                         "streams": caps[0].summary()})
    assert (m if gain == "off" else m_b2) > 0.95, (m, m_b2)


# without an AMBE vocoder tcd makes no DN: YSF gets the transcoded stream as VW
@pytest.mark.needs_ambe
def test_vw_to_ysf_transcoded_is_dn():
    """VW on A to a YSF listener on A: DN (from the transcoder), not VW."""
    tx, rx = ysf("DL1AAA", "A"), ysf("DL1BBB", "A")
    pcm = fixture()
    with Linked(tx, rx):
        select(rx, "A")
        caps, _ = vw_tx(tx, [rx], pcm)
    s = longest(caps[0])
    assert s is not None and s.meta.get("dt") != 3, caps[0].summary()
    assert_audio(quality("vw_to_ysf_transcoded", pcm, "dmr", s), FLOOR["ysf_dn"])


def test_vw_to_ysf_untranscoded_is_vw():
    """VW on D (no transcoder) to a YSF listener on D: VW, the same IMBE, the sender's radio id."""
    tx, rx = ysf("DL1AAA", "D"), ysf("DL1BBB", "D")
    with Linked(tx, rx):
        select(rx, "D")
        caps, sent = vw_tx(tx, [rx], fixture(), dgid=DGID["D"], device_id=b" " * 15 + b"E2EVW")
    s = longest(caps[0])
    assert s is not None, caps[0].summary()
    m = match(sent, s.frames)
    save("vw_to_ysf_untranscoded", {"frames": len(s.frames), "match": m, "meta": s.meta})
    assert s.meta.get("dt") == 3, s.meta
    assert m > 0.95, m
    assert s.meta.get("device_id", "").endswith("E2EVW"), s.meta


def test_vw_lost_terminator():
    """A VW talker vanishes without a terminator (a hotspot losing the signal): the stream ends
    and the next talker on the module is heard."""
    a, b, rx = ysf("DL1AAA", "D"), ysf("DL1CCC", "D"), ysf("DL1BBB", "D")
    with Linked(a, b, rx):
        select(rx, "D")
        rx.start_capture()
        a.send_vw(audio.encode("imbe", fixture(2.0)), dgid=DGID["D"], end=False)
        time.sleep(2.5)
        b.send_vw(audio.encode("imbe", fixture(2.0)), dgid=DGID["D"])
        rx.wait_quiet(1.5, timeout=10)
        cap = rx.stop_capture()
    srcs = [s.src for s in cap.streams]
    save("vw_lost_terminator", {"streams": cap.summary()})
    assert any(x.startswith("DL1CCC") for x in srcs), srcs


def log_lines(n=400):
    return Admin(HOST).cmd("log", lines=n).get("lines", [])


def send_raw(tx, dt, fis, module="D", fn=0):
    """Frames of a data type urfd does not take as voice (header, frames, terminator)."""
    from clients.ysf import fich_encode, fr_payload, cs10, FI_TERM
    for fi in fis:
        fich = fich_encode(fi=fi, fn=fn, ft=7, dgid=DGID[module], dt=dt)
        tx.send(tx._packet("DL1AAA", "ALL", fich, fr_payload(cs10(b"*" * 10) + cs10("DL1AAA"), cs10(" ") * 2),
                           end=(fi == FI_TERM)))
        time.sleep(0.1)


def test_vw_codec_on_admin():
    """A VW stream on a transcoded module is P25 (5) in the admin page's transcoder table, not DMR (2)."""
    tx = ysf("DL1AAA", "A")
    seen = []
    with Linked(tx):
        t = threading.Thread(target=tx.send_vw, args=(audio.encode("imbe", fixture(4.0)),))
        t.start()
        time.sleep(1.5)
        for m in Admin(HOST).cmd("tc_stats").get("modules", []):
            if m.get("module") == "A" and m.get("streaming"):
                seen.append(m.get("codec_in"))
        t.join()
    save("vw_codec_on_admin", {"codec_in": seen})
    assert seen == [5], seen


def test_data_fr_not_logged():
    """Data FR (Wires-X uses it: header, data, terminator) is not called unsupported in the log."""
    from clients.ysf import FI_HEADER, FI_COMM, FI_TERM, DT_DATA_FR
    tx = ysf("DL1AAA", "D")
    with Linked(tx):
        mark = len(log_lines())
        send_raw(tx, DT_DATA_FR, (FI_HEADER, FI_COMM, FI_TERM), fn=0)
        time.sleep(1.0)
        new = log_lines()[mark - 5:]
    assert not any("not supported" in l for l in new), [l for l in new if "YSF" in l]


@pytest.mark.needs_ambe
def test_vd1_to_ysf_and_nxdn_bit_exact():
    """V/D mode 1 (DN with more data, the same AMBE+2) on D (no transcoder): YSF gets it as DN and
    NXDN gets it, both with the very AMBE parameters (49 bits)."""
    from clients.ambe49 import ambe72_to_int49
    from clients.nxdn import NXDNClient
    tx, ry = ysf("DL1AAA", "D"), ysf("DL1BBB", "D")
    rn = NXDNClient(HOST, callsign="DL1CCC", module="D", nxdn_id=10003)
    sent = audio.encode("dmr", fixture())
    with Linked(tx, ry, rn):
        select(ry, "D")
        for r in (ry, rn):
            r.start_capture()
        tx.send_vd1(sent, dgid=DGID["D"])
        for r in (ry, rn):
            r.wait_quiet(1.5, timeout=15)
        caps = [r.stop_capture() for r in (ry, rn)]
    s49 = [ambe72_to_int49(f) for f in sent]
    res = {}
    for name, cap in zip(("ysf", "nxdn"), caps):
        s = longest(cap)
        assert s is not None, (name, cap.summary())
        res[name] = match(s49, [ambe72_to_int49(f) for f in s.frames])
    save("vd1_bit_exact", res)
    assert res["ysf"] > 0.95 and res["nxdn"] > 0.95, res


@pytest.mark.needs_ambe
def test_vd1_transcoded():
    """V/D mode 1 on A to D-Star: through the transcoder as DMR."""
    tx, rx = ysf("DL1AAA", "A"), DExtraClient(HOST, callsign="DL1EEE", module="A")
    pcm = fixture()
    with Linked(tx, rx):
        rx.start_capture()
        tx.send_vd1(audio.encode("dmr", pcm))
        rx.wait_quiet(1.5, timeout=15)
        cap = rx.stop_capture()
    assert_audio(quality("vd1_to_dstar", pcm, rx.codec, longest(cap)), FLOOR["dstar"])


# a position as a Yaesu radio sends it (the layout of a DN capture, set to 48°51.50' N
# 2°17.70' E): short GPS (22 62), end 03 + sum; YSFGateway's GPS.cpp decodes it to locator JN18du
GPS_DT1 = bytes.fromhex("1b22625f355438555155")
GPS_DT2 = bytes.fromhex("30782d626c201c2003bc")
GPS_LOCATOR = "JN18du"


def last_heard(callsign, timeout=5.0):
    """The callsign's entry of the last heard list in urfd's WebSocket (:10102) snapshot."""
    import asyncio
    import websockets

    def find(o):
        if isinstance(o, dict):
            if "last_heard" in o:
                return o["last_heard"]
            for v in o.values():
                r = find(v)
                if r is not None:
                    return r
        return None

    async def go():
        async with websockets.connect(f"ws://{HOST}:10102", open_timeout=timeout) as ws:
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                lh = find(json.loads(await asyncio.wait_for(ws.recv(), timeout)))
                if lh is not None:
                    return lh
        return []
    for e in asyncio.run(go()):
        if e.get("callsign", "").strip() == callsign:
            return e
    return None


@pytest.mark.needs_ambe
def test_dn_position():
    """A DN talker's position (DT1/DT2, FN 6 and 7) is a locator in the last heard list, as D-Star's and M17's."""
    tx = ysf("DL1PPP", "D")
    with Linked(tx):
        tx.send_frames(audio.encode("dmr", fixture(2.0)), dgid=DGID["D"], dch={6: GPS_DT1, 7: GPS_DT2})
        time.sleep(1.5)
    e = last_heard("DL1PPP")
    save("dn_position", {"last_heard": e})
    assert e and e.get("locator") == GPS_LOCATOR, e


@pytest.mark.needs_ambe
def test_vd1_position():
    """A V/D mode 1 talker's position (DT1.. from FN 3, 20 bytes a frame)."""
    tx = ysf("DL1OOO", "D")
    with Linked(tx):
        tx.send_vd1(audio.encode("dmr", fixture(2.0)), dgid=DGID["D"], dt={3: GPS_DT1 + GPS_DT2})
        time.sleep(1.5)
    e = last_heard("DL1OOO")
    save("vd1_position", {"last_heard": e})
    assert e and e.get("locator") == GPS_LOCATOR, e


# -- [YSF] VWModules = B: on a transcoded module in the list a VW talker reaches YSF as VW -----------------------

@pytest.mark.parametrize("gain", ["on", "off"])
def test_vw_to_ysf_vwmodule_is_vw(gain):
    """VW on B (transcoded, in VWModules) to a YSF listener on B: VW, the same IMBE, the sender's radio id.
    The IMBE comes back from tcd as P25 to P25 does: with P25GainMode = on (tcd's default) the AGC's gain
    is in b2, every other bit stays; off: bit exact."""
    tx, rx = ysf("DL1AAA", "B"), ysf("DL1BBB", "B")
    with tcd_mode(HOST, same_p25=(gain == "on")), Linked(tx, rx):
        select(rx, "B")
        caps, sent = vw_tx(tx, [rx], fixture(), dgid=DGID["B"], device_id=b" " * 15 + b"E2EVW")
    s = longest(caps[0])
    assert s is not None, caps[0].summary()
    m = match(sent, s.frames)
    m_b2 = match(sent, s.frames, key=mask_imbe_b2)
    save(f"vw_to_ysf_vwmodule_{gain}", {"frames": len(s.frames), "match": m, "match_but_b2": m_b2, "meta": s.meta})
    assert s.meta.get("dt") == 3, s.meta
    assert (m if gain == "off" else m_b2) > 0.95, (m, m_b2)
    assert s.meta.get("device_id", "").endswith("E2EVW"), s.meta


@pytest.mark.needs_ambe
def test_dn_on_vwmodule_is_dn():
    """A DN transmission right after a VW one on B stays DN: the mode follows the stream, not the module."""
    tx, rx = ysf("DL1AAA", "B"), ysf("DL1BBB", "B")
    with Linked(tx, rx):
        select(rx, "B")
        vw_tx(tx, [rx], fixture(2.0), dgid=DGID["B"])
        time.sleep(1.0)
        rx.start_capture()
        tx.send_frames(audio.encode("dmr", fixture()), dgid=DGID["B"])
        rx.wait_quiet(1.5, timeout=15)
        time.sleep(0.5)
        cap = rx.stop_capture()
    s = longest(cap)
    assert s is not None, cap.summary()
    save("dn_on_vwmodule", {"frames": len(s.frames), "meta": s.meta})
    assert s.meta.get("dt") != 3, s.meta


# P25 on a VWModules module (IMBE that is not YSF VW, goes out as DN) is not tested here:
# a P25 client always lands on [P25] AutoLinkModule (A), and A is the module that is not listed.


@pytest.mark.needs_ambe
def test_vw_on_vwmodule_still_transcoded():
    """VW on B to DMR: VWModules only changes what YSF gets, the transcoder path stays."""
    rx = MMDVMClient(HOST, dmrid=1234004, callsign="DL1DDD", password="secret", module="B", tg=9002)
    tx = ysf("DL1AAA", "B")
    pcm = fixture()
    with Linked(tx, rx):
        caps, _ = vw_tx(tx, [rx], pcm, dgid=DGID["B"])
    q = quality("vw_vwmodule_to_dmr", pcm, rx.codec, longest(caps[0]))
    assert_audio(q, FLOOR["dmr"])


def test_vw_late_entry_on_vwmodule_is_vw():
    """A VW transmission whose header was lost (voice frames only) on B is still VW to YSF."""
    tx, rx = ysf("DL1AAA", "B"), ysf("DL1BBB", "B")
    with Linked(tx, rx):
        select(rx, "B")
        rx.start_capture()
        tx.send_vw(audio.encode("imbe", fixture(3.0)), dgid=DGID["B"], header=False)
        rx.wait_quiet(1.5, timeout=15)
        time.sleep(0.5)
        cap = rx.stop_capture()
    s = longest(cap)
    assert s is not None, cap.summary()
    save("vw_late_entry_vwmodule", {"frames": len(s.frames), "meta": s.meta})
    assert s.meta.get("dt") == 3, s.meta


def test_vw_echo_on_vwmodule_is_vw():
    """VW on Z (the echo module, transcoded, in VWModules): the talker gets the playback as VW, the same IMBE
    (recorded after tcd: with P25GainMode = on, its default, the AGC's gain is in b2, every other bit stays).
    A DN recording on Z still comes back as DN: test_ysf_nxdn.py::test_ysf_echo_module_Z."""
    tx = ysf("DL1AAA", "Z")
    sent = audio.encode("imbe", fixture(4.0))
    with Linked(tx):
        tx.start_capture()
        tx.send_vw(sent, dgid=DGID["Z"])
        # the echo plays back 3 s after the last frame, at 20 ms a frame
        end = time.monotonic() + 3.0 + 1.0 + len(sent) * 0.02 + 3.0
        while time.monotonic() < end:
            with tx.lock:
                if any(s.frames and s.ended for s in tx.streams):
                    break
            time.sleep(0.1)
        time.sleep(0.5)
        cap = tx.stop_capture()
    s = longest(cap)
    assert s is not None, cap.summary()
    assert s.src.startswith("ECHO"), s.src
    assert s.meta.get("dt") == 3, s.meta
    m_b2 = match(sent, s.frames, key=mask_imbe_b2)
    save("vw_echo_vwmodule", {"frames": len(s.frames), "match_but_b2": m_b2, "meta": s.meta, "streams": cap.summary()})
    assert len(s.frames) >= 0.9 * len(sent), (len(s.frames), len(sent))   # the whole recording, not a part
    assert m_b2 > 0.95, m_b2


@pytest.mark.needs_ambe
def test_ysf_mode_last_heard():
    """The last heard list says how a YSF station was heard: VW or DN."""
    tx = ysf("DL1AAA", "B")
    with Linked(tx):
        tx.send_vw(audio.encode("imbe", fixture(2.0)), dgid=DGID["B"])
        time.sleep(1.5)
        vw = last_heard("DL1AAA")
        tx.send_frames(audio.encode("dmr", fixture(2.0)), dgid=DGID["B"])
        time.sleep(1.5)
        dn = last_heard("DL1AAA")
    save("ysf_mode_last_heard", {"vw": vw, "dn": dn})
    assert vw and vw.get("ysf_mode") == "VW", vw
    assert dn and dn.get("ysf_mode") == "DN", dn


def ws_modules(timeout=5.0):
    """The "modules" list of the first WebSocket (:10102) message that has one, by module name."""
    import asyncio
    import websockets

    async def go():
        async with websockets.connect(f"ws://{HOST}:10102", open_timeout=timeout) as ws:
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                msg = json.loads(await asyncio.wait_for(ws.recv(), timeout))
                p = msg.get("payload", msg) if isinstance(msg, dict) else None
                if isinstance(p, dict) and "modules" in p:
                    return {m["name"]: m for m in p["modules"]}
        return {}
    return asyncio.run(go())


def test_ysf_vw_modules_on_websocket():
    """Each module of the WebSocket's first message says whether YSF gets VW there: B and the echo module Z
    (listed: Z plays VW back as VW) and D (not transcoded) yes, A no."""
    mods = ws_modules()
    save("ysf_vw_modules_ws", {k: v.get("ysf_vw") for k, v in mods.items()})
    assert mods["A"].get("ysf_vw") is False, mods["A"]
    assert mods["B"].get("ysf_vw") is True, mods["B"]
    assert mods["D"].get("ysf_vw") is True, mods["D"]
    assert mods["Z"].get("ysf_vw") is True, mods["Z"]
