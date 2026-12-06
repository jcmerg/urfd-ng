"""urfd-a's MMDVMClient (module H, TG 9008 on urfd-b) gets a call from a DMR ID
urfd-a's database does not know yet: MY is the neutral N0CALL with that ID,
never the connector's own callsign. Once the talker alias arrived the dashboard
shows the callsign for that call already (WebSocket and last heard, N0CALL
gone); the other modes keep N0CALL until the call ends and get the callsign
from the next call on.
"""
import asyncio
import json
import os
import sys
import threading
import time

import pytest

sys.path.insert(0, "/e2e/lib")
import audio  # noqa: E402
from base import env_host  # noqa: E402
from clients.dmr import MMDVMClient  # noqa: E402
from clients.dstar import DExtraClient  # noqa: E402
from clients.m17 import M17Client  # noqa: E402

# DMR frames from the runner's AMBE vocoder
pytestmark = pytest.mark.needs_ambe

A, B = env_host("URFD_A"), env_host("URFD_B")
UNKNOWN = 1234888          # only in urfd-b's dmrid.dat: the master knows it, urfd-a not yet
ALIAS = "DL1ZZZ Zed"


def ws_snapshot(timeout=5.0):
    import websockets

    async def go():
        async with websockets.connect(f"ws://{A}:10102", open_timeout=timeout) as ws:
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                m = json.loads(await asyncio.wait_for(ws.recv(), timeout))
                p = m.get("payload", m)
                if isinstance(p, dict) and "last_heard" in p:
                    return p
        return None
    return asyncio.run(go())


def heard_on_h(snap):
    return [e.get("callsign", "").strip() for e in (snap or {}).get("last_heard", []) if e.get("on_module") == "H"]


def over(hs, rx, pcm, mid=None):
    rx.start_capture()
    t = None
    if mid is not None:
        # half way through the call: what the dashboard shows now
        t = threading.Thread(target=lambda: (time.sleep(3.0), mid.append(ws_snapshot())))
        t.start()
    hs.send_pcm(pcm, tg=9008, slot=2, src=UNKNOWN, talker_alias=ALIAS)
    if t:
        t.join()
    rx.wait_quiet(1.0, 15)
    time.sleep(2.5)
    return rx.stop_capture()


def test_unknown_id_neutral_then_alias():
    pcm = audio.load_fixture("en_male")[: int(6 * audio.FS)]
    hs = MMDVMClient(B, dmrid=1234001, callsign="DL1AAA", password="secret", module="H")
    rx = DExtraClient(A, callsign="DL1WWW", module="H")
    kick = M17Client(A, callsign="DL1SSS", module="H")
    try:
        assert hs.login() == "ok"
        hs.link(wait=0.05)
        rx.connect()
        # urfd-b links the connector on its TG with the connector's first call
        kick.connect()
        time.sleep(1)
        kick.send_pcm(pcm[: audio.FS])
        kick.disconnect()
        time.sleep(3)
        mid = []
        first = over(hs, rx, pcm, mid)
        second = over(hs, rx, pcm)
    finally:
        for c in (hs, rx):
            try:
                c.disconnect()
            except Exception:
                pass
    s1 = first.streams[0] if first.streams else None
    s2 = second.streams[0] if second.streams else None
    during = heard_on_h(mid[0] if mid else None)
    print("first:", s1 and s1.src, "second:", s2 and s2.src, "dashboard during the first:", during)
    assert during and during[0] == "DL1ZZZ" and "N0CALL" not in during, during
    assert s1 and s1.src.strip().startswith("N0CALL"), s1 and s1.src
    assert s2 and s2.src.strip().startswith("DL1ZZZ"), s2 and s2.src


LATE = 1234777             # in neither database: urfd-b sends no alias of its own, only the hotspot's
LATE_ALIAS = "DL1YYY Yan"


def test_late_alias_gets_report():
    """The hotspot sends its alias from 1.8 s on, urfd-b passes it on once it
    has it whole: urfd-a renames N0CALL some 5 s after the stream's start, and
    the entry made then still gets tcd's report (it was matched by the start)."""
    pcm = audio.load_fixture("en_male")[: int(10 * audio.FS)]
    hs = MMDVMClient(B, dmrid=1234001, callsign="DL1AAA", password="secret", module="H")
    rx = DExtraClient(A, callsign="DL1WWW", module="H")
    kick = M17Client(A, callsign="DL1SSS", module="H")
    try:
        assert hs.login() == "ok"
        hs.link(wait=0.05)
        rx.connect()
        kick.connect()
        time.sleep(1)
        kick.send_pcm(pcm[: audio.FS])
        kick.disconnect()
        time.sleep(3)
        rx.start_capture()
        # superframes of 360 ms: the alias from the 6th on
        hs.send_pcm(pcm, tg=9008, slot=2, src=LATE, talker_alias=LATE_ALIAS, ta_from=5)
        rx.wait_quiet(1.0, 15)
        time.sleep(2.5)
        rx.stop_capture()
        snap = ws_snapshot()
    finally:
        for c in (hs, rx):
            try:
                c.disconnect()
            except Exception:
                pass
    entry = next((e for e in (snap or {}).get("last_heard", []) if e.get("on_module") == "H"), None)
    print("entry on H:", entry)
    assert entry and entry.get("callsign", "").strip() == "DL1YYY", entry
    assert "audio" in entry, entry
