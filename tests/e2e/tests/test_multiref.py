"""One tcd for two reflectors (Reflector lines in tcd.ini). Group multiref:
tools/multiref_run.sh stops tcd-a and tcd-b, gives urfd-b a [Transcoder] Password and
starts one tcd in urfd-a's network namespace with

    Reflector = ra 127.0.0.1   10100 -         A
    Reflector = rb <urfd-b>    10100 multiref1 A

(its monitor on 8090), changes the setup between the phases and runs this file once per
phase (MULTIREF_PHASE):

  both     a stream on module A of urfd-a and one on module A of urfd-b at the same
           time: each comes out as DMR on its own reflector only; the monitor shows
           the modules ra/A and rb/A and both reflectors, a codec plugin both
           modules at once while the streams run (active_modules), none 3 s after
  bdown    urfd-b stopped: the stream on urfd-a passes on time, tcd tries rb again
  bback    urfd-b started: rb/A linked again within 10 s, a stream on urfd-b passes
  hung     urfd-b paused (docker pause) during a stream on urfd-a (and one on urfd-b):
           the stream on urfd-a passes on time
  fixed    the tcd with a pretend DV3003 (mixed: the first module of the order gets D-Star
           on channel 0 and DMR on 1, the second DMR on 2, its D-Star the plugin) and
           DeviceChannels = fixed, DeviceModules = rb/A ra/A: a stream on each at once,
           rb/A's on the stick, ra/A's D-Star on the plugin (MULTIREF_FIRST=b); then
           the monitor sets ra/A rb/A (/api/devmods) and saves tcd.ini (/api/save)
  fixedswap  the tcd started again from that saved tcd.ini (MULTIREF_FIRST=a): the reverse
  wrongpw  urfd-b with another password, restarted: tcd's rb is refused, urfd-a passes

Each stream is D-Star in (DExtra) and DMR out (MMDVM), PESQ against the standby group's
floor. MULTIREF_SECONDS: how long rb/A took to be linked again (-1: it was not).
Results: /e2e/out/results/multiref/<phase>.json (+ .wav).
"""
import json
import os
import socket
import threading
import time
import urllib.error
import urllib.request

import numpy as np
import pytest

import audio
import floors
from clients.dmr import MMDVMClient
from clients.dstar import DExtraClient

A = os.environ.get("URFD_A", "172.30.0.10")
B = os.environ.get("URFD_B", "172.30.0.20")
PHASE = os.environ.get("MULTIREF_PHASE", "")
LOGS = os.environ.get("MULTIREF_LOGS", "")
SECONDS = float(os.environ.get("MULTIREF_SECONDS", "-1"))
MONITOR = f"http://{A}:8090"
AMBE_CTL = (A, 4999)   # the pretend stick (fixed phases), see tools/fake_ambe.py
FIRST = os.environ.get("MULTIREF_FIRST", "")
FRAMES_PER_S = 50
RES = "/e2e/out/results/multiref"
FLOOR = floors.get("dstar_dmr_tandem")   # as the standby group: the dstar -> dmr tandem (lib/floors.py)

# D-Star -> DMR through tcd, the frames from the runner's AMBE vocoder
pytestmark = [pytest.mark.skipif(not PHASE, reason="run by tools/multiref_run.sh (MULTIREF_PHASE)"),
              pytest.mark.needs_ambe]

# per reflector: the D-Star sender's callsign, the DMR receiver's id (on urfd-b not 1234017:
# urfd-a's MMDVMClient logs in there with it)
SIDES = {"a": (A, "DL1AAA", 1234004), "b": (B, "DL1BBB", 1234001)}


def log(which):
    """urfd-a-1, urfd-b-1 or multiref (the tcd): its log since the group began"""
    try:
        with open(os.path.join(LOGS, which + ".log"), encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def monitor():
    with urllib.request.urlopen(MONITOR + "/api/stats", timeout=5) as r:
        return json.loads(r.read().decode())   # strict UTF-8: every module field is a label


def post(path, body):
    """a POST to the monitor's REST API: (HTTP status, JSON answer)"""
    req = urllib.request.Request(MONITOR + path, data=json.dumps(body).encode(), method="POST")
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.status, json.loads(r.read().decode())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode())


def transfer(side, seconds, out):
    """a D-Star transmission on module A of side's reflector, the DMR capture of it there"""
    host, call, dmrid = SIDES[side]
    ref = audio.load_fixture("en_male")
    ref = ref[: int(seconds * audio.FS) // 320 * 320]
    tx = DExtraClient(host, callsign=call, module="A")
    rx = MMDVMClient(host, dmrid=dmrid, callsign="DL1DDD", password="secret", module="A", tg=9001)
    cap = None
    try:
        tx.connect()
        assert rx.login() == "ok"
        rx.link(wait=0.05)
        time.sleep(1.0)
        rx.start_capture()
        tx.send_pcm(ref)
        rx.wait_quiet(1.0, timeout=15)
        cap = rx.stop_capture()
    except Exception as e:  # a side that is down or paused (hung) may not answer
        out[side] = {"error": str(e)}
        return
    finally:
        for c in (tx, rx):
            try:
                c.disconnect()
            except Exception:
                pass
    out[side] = {"ref": ref, "cap": cap}


def run(sides, seconds=4.0):
    """the transmissions of sides at the same time (seconds: one for all, or per side);
    per side its quality and capture"""
    out = {}
    secs = seconds if isinstance(seconds, dict) else {s: seconds for s in sides}
    threads = [threading.Thread(target=transfer, args=(s, secs[s], out)) for s in sides]
    for t in threads:
        t.start()
    for t in threads:
        t.join(60)
    time.sleep(1.0)
    os.makedirs(RES, exist_ok=True)
    result = {}
    for s in sides:
        r = out.get(s, {"error": "no result"})
        if "cap" not in r:
            result[s] = {"error": r.get("error"), "quality": {"ok": False}, "streams": []}
            continue
        cap = r["cap"]
        deg = cap.pcm() if cap.streams else np.zeros(0, dtype=np.int16)
        q = audio.quality(r["ref"], deg, f"{PHASE}_{s}")
        result[s] = {"quality": q, "streams": cap.summary()}
        if len(deg):
            audio.save_wav(os.path.join(RES, f"{PHASE}_{s}.wav"), deg)
    with open(os.path.join(RES, PHASE + ".json"), "w") as f:
        json.dump({"phase": PHASE, "seconds": SECONDS, "result": result}, f, indent=1, default=str)
    print(f"\n[{PHASE}] {SECONDS} s, {json.dumps(result, default=str)}")
    return result


def stick():
    """per channel of the pretend stick: [AMBE decoded, PCM encoded]"""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(3)
    try:
        s.sendto(b"stats", AMBE_CTL)
        return json.loads(s.recvfrom(4096)[0].decode())["counts"]
    finally:
        s.close()


def plugin_dstar():
    """D-Star frames the codec plugins decoded or transcoded from (into DMR)"""
    rows = [x for x in monitor().get("swvocoders", []) if not x.get("builtin")]
    return sum(x.get("decodes", 0) for x in rows if x.get("codec") == "dstar") + \
        sum(x.get("transcodes", 0) for x in rows if x.get("codec") == "dmr")


def fixed_phase():
    """a stream on the first module of the order (4 s) and one on the second (2.5 s) at
    once: the first one's frames on channels 0 and 1, the second one's D-Star on the
    plugin and its DMR on channel 2 (the different lengths tell them apart)"""
    other = "a" if FIRST == "b" else "b"
    secs = {FIRST: 4.0, other: 2.5}
    c0, p0 = stick(), plugin_dstar()
    r = run([FIRST, other], secs)
    time.sleep(0.5)
    c1, p1 = stick(), plugin_dstar()
    d = {"ch0_dec": c1[0][0] - c0[0][0], "ch1_enc": c1[1][1] - c0[1][1], "ch2_enc": c1[2][1] - c0[2][1],
         "plugin_dstar": p1 - p0}
    with open(os.path.join(RES, PHASE + "_counts.json"), "w") as f:
        json.dump({"first": FIRST, "counts": d}, f, indent=1)
    print(f"\n[{PHASE}] first {FIRST}: {d}")
    nf, no = secs[FIRST] * FRAMES_PER_S, secs[other] * FRAMES_PER_S
    for s in (FIRST, other):   # the stick answers with silence: frames, no PESQ
        frames = sum(x["frames"] for x in r[s]["streams"])
        assert frames >= 0.9 * secs[s] * FRAMES_PER_S, (s, r[s])
        assert_own(r[s], s)
    assert 0.95 * nf <= d["ch0_dec"] <= 1.1 * nf, d   # the first's D-Star on the stick
    assert 0.95 * nf <= d["ch1_enc"] <= 1.1 * nf, d   # and its DMR
    assert 0.95 * no <= d["ch2_enc"] <= 1.1 * no, d   # the second's DMR on channel 2
    assert 0.95 * no <= d["plugin_dstar"] <= 1.1 * no, d   # its D-Star on the plugin


def save_phase():
    """the other order by the monitor, then Save: the Reflector lines stay as they were
    (password and spacing), DeviceModules is written as labels"""
    ini = os.path.join(LOGS, "fake", "tcd.ini")   # the fake tcd's /cfg/tcd.ini
    with open(ini) as f:
        before = f.read().splitlines()
    status, ans = post("/api/devmods", {"modules": ["ra/A", "rb/A", "ra/A"]})
    assert status == 400 and "ra/A rb/A" in ans.get("message", ""), (status, ans)
    status, ans = post("/api/devmods", {"modules": ["ra/A", "rb/A"]})
    assert status == 200 and ans == {"status": "ok", "modules": ["ra/A", "rb/A"]}, (status, ans)
    assert monitor()["config"]["device_modules"] == ["ra/A", "rb/A"]
    status, ans = post("/api/save", {})
    assert status == 200 and ans.get("status") == "ok", (status, ans)
    with open(ini) as f:
        after = f.read().splitlines()
    refl = [x for x in before if x.startswith("Reflector")]
    assert len(refl) == 2 and [x for x in after if x.startswith("Reflector")] == refl, after
    assert [x for x in after if x.startswith("DeviceModules")] == ["DeviceModules = ra/A rb/A"], after


def assert_audio(r, coverage=0.9):
    q = r["quality"]
    assert q.get("ok") and q["coverage"] >= coverage, r
    assert q["pesq"] is not None and q["pesq"] >= FLOOR, r


def assert_own(r, side):
    """each stream that came out on side's reflector is its own sender's"""
    call = SIDES[side][1]
    srcs = [s["src"] for s in r["streams"]]
    assert srcs and all(s == call for s in srcs), f"{side}: streams from {srcs}, only {call} expected"


def test_phase():
    if PHASE == "both":
        st = monitor()
        m = st.get("modules", {})
        assert "ra/A" in m and "rb/A" in m, sorted(m)
        assert m["ra/A"]["linked"] and m["rb/A"]["linked"], m
        refl = [(x["name"], x["linked"], x["modules"]) for x in st.get("reflectors", [])]
        assert refl == [("ra", 1, 1), ("rb", 1, 1)], st.get("reflectors")
        assert sorted(" ".join(w["modules"] for w in st["workers"]).split()) == ["ra/A", "rb/A"], st["workers"]
        # the codec plugins' modules (active_modules) while both streams run
        seen, stop = [], threading.Event()

        def sample():
            while not stop.wait(0.2):
                try:
                    seen.append([x.get("active_modules") for x in monitor().get("swvocoders", []) if not x.get("builtin")])
                except Exception:
                    pass
        sampler = threading.Thread(target=sample)
        sampler.start()
        try:
            r = run(["a", "b"])
        finally:
            stop.set()
            sampler.join(10)
        for s in ("a", "b"):
            assert_audio(r[s])
            assert_own(r[s], s)
        # a plugin with both modules at once, in slot order, not just the last frame's
        assert any(mods == ["ra/A", "rb/A"] for rows in seen for mods in rows), seen
        # and none after 3 s without a stream (run waits 1 s after the streams)
        time.sleep(2.5)
        rows = [x for x in monitor().get("swvocoders", []) if not x.get("builtin")]
        assert rows and all(x.get("active_modules") == [] for x in rows), rows
    elif PHASE == "bdown":
        r = run(["a"])
        assert_audio(r["a"], coverage=0.95)
        assert_own(r["a"], "a")
        assert "rb: Reconnect" in log("multiref"), "no reconnect lines of rb in the tcd's log"
    elif PHASE == "bback":
        assert 0 <= SECONDS <= 10, SECONDS
        assert monitor()["modules"]["rb/A"]["linked"]
        r = run(["b"])
        assert_audio(r["b"])
        assert_own(r["b"], "b")
    elif PHASE == "hung":
        r = run(["a", "b"], seconds=6.0)
        assert_audio(r["a"], coverage=0.95)
        assert_own(r["a"], "a")
    elif PHASE in ("fixed", "fixedswap"):
        assert FIRST in ("a", "b"), FIRST
        order = ["rb/A", "ra/A"] if FIRST == "b" else ["ra/A", "rb/A"]
        assert monitor()["config"]["device_modules"] == order
        fixed_phase()
        if PHASE == "fixed":
            save_phase()
    elif PHASE == "wrongpw":
        assert "rb: Module A: the reflector refused the password" in log("multiref")
        r = run(["a"])
        assert_audio(r["a"])
        assert_own(r["a"], "a")
    else:
        pytest.fail(f"unknown MULTIREF_PHASE {PHASE}")
