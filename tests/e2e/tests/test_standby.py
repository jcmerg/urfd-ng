"""A standby tcd (StandbyModules in tcd.ini, urfd 4.26.0, tcd 0.11.0). Group standby:
tools/standby_run.sh starts a second tcd in urfd-a's network namespace with
"StandbyModules = A" (its monitor on 8090), changes the setup between the phases and
runs this file once per phase (STANDBY_PHASE):

  busy      both run: the standby is told 'B', tcd-a codes module A
  takeover  tcd-a stopped: the standby takes module A over and codes it
  back      tcd-a started again: it takes module A back
  hung      tcd-a paused (frozen, its connection open): urfd closes it 20 s after its
            pings stopped (urfd 4.40.6, tcd 0.22.8) and the standby takes over
  wrongpw   urfd-a with a password, the standby with a wrong one: refused, no takeover
  rightpw   the standby with the right one: it takes module A over

Each phase sends a D-Star transmission on module A and checks the DMR one that comes out
(PESQ, coverage) and, by the standby's monitor counters, which tcd coded it.
STANDBY_SECONDS: how long the step took to show in urfd-a's log (-1: it did not).
Results: /e2e/out/results/standby/<phase>.json (+ .wav).

Not tested: a tcd that vanished without closing its connection (host or network gone),
which urfd finds by the TCP keepalive (TCSocket.cpp, about 25 s): both tcd share
urfd-a's network namespace here. "docker pause" freezes the process only (the kernel
still answers the keepalive): before urfd 4.40.6 such a hung tcd was never replaced.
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

A = os.environ.get("URFD_A", "172.30.0.10")
PHASE = os.environ.get("STANDBY_PHASE", "")
LOGS = os.environ.get("STANDBY_LOGS", "")
SECONDS = float(os.environ.get("STANDBY_SECONDS", "-1"))
TAKEOVERS = os.environ.get("STANDBY_TAKEOVERS")
STANDBY_MONITOR = f"http://{A}:8090/api/stats"
RES = "/e2e/out/results/standby"
FLOOR = floors.get("dstar_dmr_tandem")   # the dstar -> dmr tandem (lib/floors.py)

# D-Star -> DMR through tcd, the frames from the runner's AMBE vocoder
pytestmark = [pytest.mark.skipif(not PHASE, reason="run by tools/standby_run.sh (STANDBY_PHASE)"),
              pytest.mark.needs_ambe]


def log(which):
    """urfd-a-1, tcd-a-1 or standby: its log since the group began"""
    try:
        with open(os.path.join(LOGS, which + ".log"), encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def standby_coded():
    """the frames the standby's codecs decoded, encoded and transcoded so far"""
    with urllib.request.urlopen(STANDBY_MONITOR, timeout=5) as r:
        s = json.loads(r.read().decode())
    return sum(x.get(k, 0) for x in s.get("swvocoders", []) for k in ("decodes", "encodes", "transcodes"))


def transfer(seconds=4.0):
    ref = audio.load_fixture("en_male")
    ref = ref[: int(seconds * audio.FS) // 320 * 320]
    tx = DExtraClient(A, callsign="DL1AAA", module="A")
    rx = MMDVMClient(A, dmrid=1234004, callsign="DL1DDD", password="secret", module="A", tg=9001)
    tx.connect()
    assert rx.login() == "ok"
    rx.link(wait=0.05)
    try:
        time.sleep(1.0)
        rx.start_capture()
        tx.send_pcm(ref)
        rx.wait_quiet(1.0, timeout=15)
        cap = rx.stop_capture()
    finally:
        for c in (tx, rx):
            try:
                c.disconnect()
            except Exception:
                pass
        time.sleep(1.0)
    deg = cap.pcm() if cap.streams else np.zeros(0, dtype=np.int16)
    return ref, deg


def measure():
    before = standby_coded()
    ref, deg = transfer()
    time.sleep(0.5)
    coded = standby_coded() - before
    q = audio.quality(ref, deg, PHASE)
    os.makedirs(RES, exist_ok=True)
    with open(os.path.join(RES, PHASE + ".json"), "w") as f:
        json.dump({"phase": PHASE, "seconds": SECONDS, "standby_coded": coded, "quality": q}, f, indent=1, default=str)
    if len(deg):
        audio.save_wav(os.path.join(RES, PHASE + ".wav"), deg)
    print(f"\n[{PHASE}] {SECONDS} s, standby coded {coded}, {json.dumps(q, default=str)}")
    return q, coded


def assert_audio(q):
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= FLOOR, q


def test_phase():
    if PHASE == "busy":
        assert "Standby, another transcoder is there, taking over when it is gone: module A" in log("standby")
        assert "takes over: module A" not in log("urfd-a-1")
        q, coded = measure()
        assert_audio(q)
        assert coded == 0, "the standby coded frames while tcd-a had the module"
    elif PHASE == "takeover":
        # tcd-a's connection closed: the standby asks every 3 s
        assert 0 <= SECONDS <= 8, SECONDS
        assert "Standby, no other transcoder is there, taking over: module A" in log("standby")
        q, coded = measure()
        assert_audio(q)
        assert coded > 200, coded
    elif PHASE == "back":
        assert 0 <= SECONDS <= 20, SECONDS
        assert "Standby, given back (the transcoder is back, or the link dropped): module A" in log("standby")
        q, coded = measure()
        assert_audio(q)
        assert coded == 0, "the standby still coded after tcd-a took module A back"
    elif PHASE == "hung":
        # 20 s without its pings (every 5 s), and the standby's next try (every 3 s)
        assert 15 <= SECONDS <= 35, SECONDS
        q, coded = measure()
        assert_audio(q)
        assert coded > 200, coded
    elif PHASE == "wrongpw":
        assert "Module A (standby): the reflector refused it" in log("standby")
        assert TAKEOVERS == "0", f"{TAKEOVERS} takeovers with a wrong password"
        q, coded = measure()
        assert coded == 0, "the standby coded with a wrong password"
    elif PHASE == "rightpw":
        assert 0 <= SECONDS <= 10, SECONDS
        q, coded = measure()
        assert_audio(q)
        assert coded > 200, coded
    else:
        pytest.fail(f"unknown STANDBY_PHASE {PHASE}")
