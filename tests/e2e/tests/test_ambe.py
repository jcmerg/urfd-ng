"""AMBE device handling of tcd 0.17 without hardware (group ambe).

tcd-a is replaced by a tcd with a pretend DV3003 (tools/fake_ambe.py on a pty,
set up by tools/ambe_stack.sh): "DeviceSerial = ... mixed", so the stick does
D-Star (channel 0) and DMR (channel 1) of the first module, A, and the DMR of a
second one on channel 2 (tcd 0.19.3); the rest goes to the codec plugins. The pretend stick answers every frame with silence,
counts the frames per channel and takes commands on a UDP port (AMBE_CTL):
unplug, plug, hang, answer. tcd's monitor (MONITOR) tells which vocoder did
what and switches the channel pool and the phasing out.

Checked: the lone DV3003 in mixed mode, fixed channels against the pool and the
switch between them, two streams at once in the pool, a device unplugged and a
hung one during a transmission (the plugin takes over, the receiver keeps the
transmission, tcd keeps running) and coming back, phasing out and taking back;
with the stick phased out, the direct path of the plugin (tcd 0.22.6): a pause
within a transmission, a lost last frame with the next transmission on the same
stream id at both sides of tcd's 2 s, and the stick taken back during a transmission.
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
from clients.dstar import DExtraClient
from clients.usrp import USRPClient

# a pretend AMBE device, the modules it does not take on the codec plugin (tcd refuses to
# start without one), AMBE frames from the runner's vocoder
pytestmark = pytest.mark.needs_ambe

HOST = os.environ.get("URFD_A", "172.30.0.10")
MONITOR = os.environ.get("MONITOR", f"http://{HOST}:8080/api/")
AMBE_CTL = (HOST, int(os.environ.get("AMBE_CTL_PORT", "4999")))
OUT = "/e2e/out/results/ambe"
# tcd's ini (tools/ambe_stack.sh), for what Save writes
INI = os.environ.get("AMBE_INI", "/e2e/out/stacks/ambe/ambe/tcd.ini")
FRAMES_PER_S = 50


def api(path, body=None):
    req = urllib.request.Request(MONITOR + path, data=json.dumps(body).encode() if body is not None else None,
                                 method="POST" if body is not None else "GET")
    with urllib.request.urlopen(req, timeout=5) as r:
        return json.loads(r.read().decode())


def stats():
    return api("stats")


def plugin(codec):
    """frames the codec plugins decoded and encoded for codec (dstar, dmr)"""
    d = stats()
    rows = [x for x in d["swvocoders"] if x["codec"] == codec and not x["builtin"]]
    return sum(x["decodes"] for x in rows), sum(x["encodes"] for x in rows)


def direct(codec):
    """frames the codec plugins coded into codec from the source's frame (transcodes)
    and from the audio (encodes)"""
    rows = [x for x in stats()["swvocoders"] if x["codec"] == codec and not x["builtin"]]
    return sum(x.get("transcodes", 0) for x in rows), sum(x["encodes"] for x in rows)


def stick(cmd="stats"):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(3)
    s.sendto(cmd.encode(), AMBE_CTL)
    try:
        return json.loads(s.recvfrom(4096)[0].decode())
    finally:
        s.close()


def stick_frames():
    """D-Star frames decoded on channel 0 and DMR frames encoded on channel 1"""
    c = stick()["counts"]
    return c[0][0], c[1][1]


def stick_ch2():
    """DMR frames encoded on channel 2: a second module or stream (tcd 0.19.3)"""
    return stick()["counts"][2][1]


def device():
    return stats()["devices"][0]


def wait_for(cond, timeout=15, what="condition"):
    t0 = time.monotonic()
    while time.monotonic() - t0 < timeout:
        if cond():
            return
        time.sleep(0.25)
    raise AssertionError(f"timed out waiting for {what}")


def save(name, data):
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, name + ".json"), "w") as f:
        json.dump(data, f, indent=1)


class Module:
    """a D-Star sender and receiver on a module"""
    calls = iter(f"DL1{chr(65 + i)}M{chr(65 + j)}" for i in range(1, 9) for j in range(26))

    def __init__(self, module):
        self.module = module
        self.tx = DExtraClient(HOST, module=module, callsign=next(self.calls), gw_module="B")
        self.rx = DExtraClient(HOST, module=module, callsign=next(self.calls), gw_module="C")

    def __enter__(self):
        self.tx.connect()
        self.rx.connect()
        return self

    def __exit__(self, *a):
        for c in (self.tx, self.rx):
            try:
                c.disconnect(wait=0.3)
            except Exception:
                pass

    def start(self, seconds):
        """sends seconds of speech in a thread; join() waits and returns the frames received"""
        fx = audio.load_fixture("en_male")
        pcm = np.resize(fx, int(seconds * audio.FS)).astype(fx.dtype)
        self.sent = int(seconds * FRAMES_PER_S)
        self.rx.start_capture()
        self.thread = threading.Thread(target=self.tx.send_pcm, args=(pcm,))
        self.thread.start()
        return self

    def join(self):
        self.thread.join()
        self.rx.wait_quiet(1.5, timeout=30)
        cap = self.rx.stop_capture()
        return sum(len(s.frames) for s in cap.streams)


def transmit(module, seconds):
    with Module(module) as m:
        time.sleep(1.0)
        return m.start(seconds).join()


@pytest.fixture(scope="module", autouse=True)
def ready():
    wait_for(lambda: stats()["reflector"]["connected"] and device()["online"], 30, "tcd with the pretend stick")
    yield
    # back to the start for a rerun: fixed channels in the order of Modules, the stick in service and answering
    api("pool", {"pool": False})
    api("devmods", {"modules": "".join(sorted(stats()["config"]["device_modules"]))})
    api("device", {"device": 0, "out": False})
    stick("answer")
    stick("plug")


@pytest.fixture(autouse=True)
def fixed_and_quiet():
    api("pool", {"pool": False})
    yield
    time.sleep(2.0)   # the channels free again (1.5 s after a lost last frame)


def test_lone_dv3003_mixed():
    """A, the first module, is transcoded on the stick in both directions"""
    d = device()
    assert d["type"] == "DV3003" and d["role"] == "mixed", d
    s0, p0 = stick_frames(), plugin("dstar")
    rx = transmit("A", 4)
    s1, p1 = stick_frames(), plugin("dstar")
    save("lone_mixed", {"rx": rx, "stick": [s0, s1], "plugin": [p0, p1]})
    assert rx >= 0.95 * 4 * FRAMES_PER_S
    assert s1[0] - s0[0] >= 0.95 * 4 * FRAMES_PER_S   # D-Star decoded on channel 0
    assert s1[1] - s0[1] >= 0.95 * 4 * FRAMES_PER_S   # DMR encoded on channel 1
    assert p1[0] == p0[0]                              # nothing for the plugin


def test_fixed_other_module_on_plugin():
    """with fixed channels the second module gets its D-Star on the plugin and its DMR
    on channel 2 of the stick (tcd 0.19.3; it went to the plugin before)"""
    s0, p0, c0, d0 = stick_frames(), plugin("dstar"), stick_ch2(), plugin("dmr")
    rx = transmit("B", 3)
    s1, p1, c1, d1 = stick_frames(), plugin("dstar"), stick_ch2(), plugin("dmr")
    save("fixed_other_module", {"rx": rx, "stick": [s0, s1], "plugin": [p0, p1], "ch2": [c0, c1], "dmr_plugin": [d0, d1]})
    assert rx >= 0.95 * 3 * FRAMES_PER_S
    assert s1[0] == s0[0]
    assert p1[0] - p0[0] >= 0.95 * 3 * FRAMES_PER_S
    assert c1 - c0 >= 0.95 * 3 * FRAMES_PER_S          # DMR on channel 2
    assert d1[1] == d0[1]                              # not on the DMR plugin


def test_fixed_order():
    """the order of the fixed channels set in the monitor (tcd 0.23.9): B first, so B
    has the D-Star channel and A, now second, its D-Star on the plugin and its DMR on
    channel 2; letters tcd does not have are refused; Save writes DeviceModules"""
    mods = stats()["config"]["device_modules"]
    assert mods[:2] == "AB", mods
    with pytest.raises(urllib.error.HTTPError) as e:
        api("devmods", {"modules": "BQ"})
    assert e.value.code == 400
    with pytest.raises(urllib.error.HTTPError):
        api("devmods", {"modules": "BB"})
    assert stats()["config"]["device_modules"] == mods
    try:
        r = api("devmods", {"modules": "b"})
        order = "B" + mods.replace("B", "")
        assert r["status"] == "ok" and r["modules"] == order, r
        assert stats()["config"]["device_modules"] == order
        s0, p0, c0 = stick_frames(), plugin("dstar"), stick_ch2()
        rx_b = transmit("B", 3)
        s1, p1, c1 = stick_frames(), plugin("dstar"), stick_ch2()
        time.sleep(2.0)
        rx_a = transmit("A", 3)
        s2, p2, c2 = stick_frames(), plugin("dstar"), stick_ch2()
        ini = INI if os.path.exists(INI) else None
        if ini:
            assert api("save", {})["status"] == "ok"
            saved = [line.strip() for line in open(ini) if line.startswith("DeviceModules")]
    finally:
        api("devmods", {"modules": mods})
    save("fixed_order", {"rx": [rx_b, rx_a], "stick": [s0, s1, s2], "plugin": [p0, p1, p2], "ch2": [c0, c1, c2]})
    n = 3 * FRAMES_PER_S
    assert min(rx_b, rx_a) >= 0.95 * n
    assert s1[0] - s0[0] >= 0.95 * n and s1[1] - s0[1] >= 0.95 * n   # B: D-Star on channel 0, DMR on channel 1
    assert p1[0] == p0[0] and c1 == c0
    assert s2[0] == s1[0] and p2[0] - p1[0] >= 0.95 * n               # A: D-Star on the plugin
    assert c2 - c1 >= 0.95 * n                                        # and its DMR on channel 2
    assert stats()["config"]["device_modules"] == mods
    if ini:
        assert saved == ["DeviceModules = " + order], saved
        assert api("save", {})["status"] == "ok"                      # the line is there now: rewritten
        assert [line.strip() for line in open(ini) if line.startswith("DeviceModules")] == ["DeviceModules = " + mods]


def test_pool_switch():
    """the pool switched on in the monitor: the same module takes the stick"""
    assert api("pool", {"pool": True})["status"] == "ok"
    assert stats()["config"]["device_pool"] == 1
    s0, p0 = stick_frames(), plugin("dstar")
    rx = transmit("B", 3)
    s1, p1 = stick_frames(), plugin("dstar")
    save("pool_switch", {"rx": rx, "stick": [s0, s1], "plugin": [p0, p1]})
    assert rx >= 0.95 * 3 * FRAMES_PER_S
    assert s1[0] - s0[0] >= 0.95 * 3 * FRAMES_PER_S
    assert p1[0] == p0[0]


def test_pool_two_streams():
    """two streams at once in the pool: one on the stick, the other on the plugin"""
    api("pool", {"pool": True})
    s0, p0, c0 = stick_frames(), plugin("dstar"), stick_ch2()
    with Module("B") as b, Module("C") as c:
        time.sleep(1.0)
        b.start(4)
        c.start(4)
        rx = [b.join(), c.join()]
    s1, p1, c1 = stick_frames(), plugin("dstar"), stick_ch2()
    save("pool_two_streams", {"rx": rx, "stick": [s0, s1], "plugin": [p0, p1], "ch2": [c0, c1]})
    n = 4 * FRAMES_PER_S
    assert min(rx) >= 0.95 * n
    assert 0.95 * n <= s1[0] - s0[0] <= 1.05 * n + 5
    assert 0.95 * n <= p1[0] - p0[0] <= 1.05 * n + 5
    assert 0.95 * n <= c1 - c0 <= 1.05 * n + 5         # the second stream's DMR on channel 2


def noise_filter(name):
    assert api("agc", {"analog_noisefilter": name})["status"] == "ok"
    assert stats()["config"]["agc_analog_noisefilter"] == name


def stick_modes(before=None):
    """the speech packets the stick got on D-Star's and DMR's channel, by the encoder mode"""
    now = stick()["modes"][:2]
    return [{k: v - b.get(k, 0) for k, v in n.items() if v != b.get(k, 0)}
            for n, b in zip(now, before or [{}, {}])]


def test_noise_filter():
    """AGCAnalogNoiseFilter: with codec the stick is told to suppress the noise of a USRP
    transmission (CMODE 0x1040), and no longer with the next digital one; not with speex"""
    usrp = USRPClient(HOST, module="A")
    usrp.connect()
    pcm = np.resize(audio.load_fixture("en_male"), 2 * audio.FS)
    got = {}
    try:
        for name in ("speex", "codec", "off"):
            noise_filter(name)
            before = stick_modes()
            usrp.send_pcm(pcm, text={"callsign": "DL1AAA", "dmrid": 1234001})   # DMR needs an ID
            time.sleep(2.5)   # the channels free again
            got[name] = stick_modes(before)
            before = stick_modes()
            transmit("A", 2)
            time.sleep(2.0)
            got[name + ", then D-Star"] = stick_modes(before)
    finally:
        noise_filter("speex")
        usrp.disconnect()
    save("noise_filter", got)
    for name, modes in got.items():
        want = "1040" if name == "codec" else "1000"
        dstar, dmr = modes
        assert set(dmr) == {want}, got
        assert sum(dmr.values()) >= 0.9 * 2 * FRAMES_PER_S, got
        if "D-Star" not in name:   # a D-Star source is decoded on the D-Star channel
            assert set(dstar) == {want}, got


def test_unplug_and_replug():
    """unplugged during a transmission: the plugin takes it over, the transmission goes on;
    plugged in again, tcd opens it and new streams use it"""
    p0 = plugin("dstar")
    with Module("A") as m:
        time.sleep(1.0)
        m.start(8)
        time.sleep(3)
        assert stick("unplug")["plugged"] is False
        rx = m.join()
    p1 = plugin("dstar")
    d = device()
    assert not d["online"], d
    assert rx >= 0.9 * 8 * FRAMES_PER_S, rx
    assert p1[0] - p0[0] >= 0.4 * 8 * FRAMES_PER_S       # the rest went to the plugin
    stick("plug")
    wait_for(lambda: device()["online"], 15, "the stick back")
    s0 = stick_frames()
    rx2 = transmit("A", 3)
    s1 = stick_frames()
    save("unplug_replug", {"rx": rx, "rx_after": rx2, "plugin": [p0, p1], "stick_after": [s0, s1]})
    assert s1[0] - s0[0] >= 0.95 * 3 * FRAMES_PER_S


def test_hung_stick():
    """a stick that stops answering: taken out after 1 s, the receiver keeps the
    transmission; answering again, it is opened again"""
    p0 = plugin("dstar")
    with Module("A") as m:
        time.sleep(1.0)
        m.start(10)
        time.sleep(3)
        stick("hang")
        rx = m.join()
    p1 = plugin("dstar")
    d = device()
    assert not d["online"], d
    # about 1 s held by the hung stick is lost, the rest arrives in the same transmission
    assert rx >= 0.8 * 10 * FRAMES_PER_S, rx
    assert p1[0] - p0[0] >= 0.4 * 10 * FRAMES_PER_S
    stick("answer")
    wait_for(lambda: device()["online"], 20, "the stick back after it answers again")
    save("hung", {"rx": rx, "plugin": [p0, p1]})


def test_phase_out_and_take_back():
    """phased out during a transmission: it runs to its end on the stick, then the stick
    is closed; meanwhile new streams go to the plugin; taken back, the stick is used again"""
    assert device()["can_out"]
    s0 = stick_frames()
    with Module("A") as m:
        time.sleep(1.0)
        m.start(6)
        time.sleep(2)
        assert api("device", {"device": 0, "out": True})["status"] == "ok"
        time.sleep(1)
        assert device()["phase"] == 1
        rx = m.join()
    s1 = stick_frames()
    assert rx >= 0.95 * 6 * FRAMES_PER_S
    assert s1[0] - s0[0] >= 0.95 * 6 * FRAMES_PER_S      # the whole transmission on the stick
    wait_for(lambda: device()["phase"] == 2, 10, "the stick closed")
    assert not device()["online"]
    p0 = plugin("dstar")
    transmit("A", 3)
    p1 = plugin("dstar")
    assert p1[0] - p0[0] >= 0.95 * 3 * FRAMES_PER_S
    assert stick_frames()[0] == s1[0]
    api("device", {"device": 0, "out": False})
    wait_for(lambda: device()["online"] and device()["phase"] == 0, 15, "the stick taken back")
    s2 = stick_frames()
    transmit("A", 3)
    s3 = stick_frames()
    save("phase_out", {"rx": rx, "stick": [s0, s1, s2, s3], "plugin": [p0, p1]})
    assert s3[0] - s2[0] >= 0.95 * 3 * FRAMES_PER_S


@pytest.fixture
def phased_out():
    """the stick phased out and closed: D-Star and DMR of new streams go to the plugin,
    which codes DMR from the D-Star frame itself (Transcode = direct)"""
    api("device", {"device": 0, "out": True})
    wait_for(lambda: device()["phase"] == 2 and not device()["online"], 15, "the stick closed")
    yield
    api("device", {"device": 0, "out": False})
    wait_for(lambda: device()["online"] and device()["phase"] == 0, 20, "the stick taken back")


def speech(seconds):
    fx = audio.load_fixture("en_male")
    return np.resize(fx, int(seconds * audio.FS)).astype(fx.dtype)


def on_direct_path(name, parts, rx, d0, d1, s0, s1):
    """every frame sent was coded into DMR from the D-Star frame, none from the audio
    (a transmission that left the direct path counts encodes) and none on the stick"""
    n = sum(parts) * FRAMES_PER_S
    save(name, {"rx": rx, "sent": n, "dmr_direct_encode": [d0, d1], "stick": [s0, s1]})
    assert rx >= 0.95 * n, rx
    assert d1[0] - d0[0] >= 0.95 * n, (d0, d1)
    assert d1[1] - d0[1] <= 5, (d0, d1)
    assert s1 == s0


def test_direct_pause_within_transmission(phased_out):
    """1.2 s without a frame, less than urfd's stream timeout (1.6 s): the stream goes on,
    and tcd keeps its states (2 s), so the rest stays on the direct path"""
    d0, s0 = direct("dmr"), stick_frames()
    with Module("A") as m:
        time.sleep(1.0)
        m.rx.start_capture()
        m.tx.send_pcm(speech(3), sid=0x5A01, lose_end=True)
        time.sleep(1.2)
        m.tx.send_pcm(speech(3), sid=0x5A01, no_header=True, first_seq=150)
        m.rx.wait_quiet(1.5, timeout=30)
        rx = sum(len(st.frames) for st in m.rx.stop_capture().streams)
    time.sleep(1.5)   # tcd's stats, once a second
    on_direct_path("direct_pause", [3, 3], rx, d0, direct("dmr"), s0, stick_frames())


@pytest.mark.parametrize("gap", [1.8, 2.5])
def test_direct_after_lost_last_frame(phased_out, gap):
    """a transmission whose last frame got lost, the next one on the same stream id
    after urfd's stream timeout (1.6 s), before and after tcd's 2 s: both are coded
    directly as a whole, the second starting afresh at its frame 0"""
    d0, s0 = direct("dmr"), stick_frames()
    with Module("A") as m:
        time.sleep(1.0)
        m.rx.start_capture()
        m.tx.send_pcm(speech(3), sid=0x5A02, lose_end=True)
        time.sleep(gap)
        dm = direct("dmr")
        m.rx.rx_done.clear()   # the receiver takes the stream id again (it leaves out one that ended)
        m.tx.send_pcm(speech(3), sid=0x5A02)
        m.rx.wait_quiet(1.5, timeout=30)
        streams = m.rx.stop_capture().streams
    time.sleep(1.5)
    d1 = direct("dmr")
    rx = sum(len(st.frames) for st in streams)
    on_direct_path(f"direct_lost_end_{gap}", [3, 3], rx, d0, d1, s0, stick_frames())
    # each of the two on its own
    assert dm[0] - d0[0] >= 0.95 * 3 * FRAMES_PER_S, (d0, dm, d1)
    assert d1[0] - dm[0] >= 0.95 * 3 * FRAMES_PER_S, (d0, dm, d1)


def test_stick_back_during_direct_transmission():
    """the stick taken back while a transmission runs on the plugin: the transmission
    stays there whole, coded directly to its end (not split between plugin and stick);
    the next one takes the stick"""
    api("device", {"device": 0, "out": True})
    wait_for(lambda: device()["phase"] == 2 and not device()["online"], 15, "the stick closed")
    try:
        d0, p0, s0 = direct("dmr"), plugin("dstar"), stick_frames()
        with Module("A") as m:
            time.sleep(1.0)
            m.start(12)
            time.sleep(2)
            api("device", {"device": 0, "out": False})
            wait_for(lambda: device()["online"] and device()["phase"] == 0, 8, "the stick back during the transmission")
            back = time.monotonic()
            rx = m.join()
            left = time.monotonic() - back
        time.sleep(1.5)
        d1, p1, s1 = direct("dmr"), plugin("dstar"), stick_frames()
    finally:
        api("device", {"device": 0, "out": False})
    wait_for(lambda: device()["online"] and device()["phase"] == 0, 20, "the stick taken back")
    s2 = stick_frames()
    rx2 = transmit("A", 3)
    s3 = stick_frames()
    save("direct_stick_back", {"rx": rx, "rx_after": rx2, "seconds_with_stick": left, "dmr_direct_encode": [d0, d1],
                               "dstar_plugin": [p0, p1], "stick": [s0, s1, s2, s3]})
    n = 12 * FRAMES_PER_S
    assert left >= 3, left                                # the stick was there for a good part of it
    assert rx >= 0.95 * n, rx
    assert p1[0] - p0[0] >= 0.95 * n, (p0, p1)            # decoded by the plugin to its end
    assert d1[0] - d0[0] >= 0.95 * n, (d0, d1)            # and coded directly to its end
    assert d1[1] - d0[1] <= 5, (d0, d1)
    assert s1 == s0                                       # nothing of it on the stick
    assert s3[0] - s2[0] >= 0.95 * 3 * FRAMES_PER_S       # the next one is
