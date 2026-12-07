"""P25 and M17 on tcd's own vocoders, OP25 and Codec2, by the CodecPlugin lines of tcd.ini.

Run by tools/tcdcodecs_run.sh (run_all.sh group tcdcodecs), a stack per tcd-a configuration
(config-variants/), TCDCODECS_CONFIG names it:
  op25       the op25 and codec2 lines: P25 on OP25, M17 on Codec2
  nop25      no op25 line (tcd 0.22.0): tcd loads OP25 anyway and says so
  nobuiltin  neither line (a tcd.ini of before 0.22.0): both are loaded anyway
The variants of the codec plugins (P25 on a plugin, switching) are the plugins' own tests.
A codec plugin's overlay may add its lines to tcd-a: then it is one more choice, OP25 stays
what P25 uses unless the overlay chooses the plugin with CodecP25 (then these tests are left out).
Results: /e2e/out/results/tcdcodecs/<config>/<test>.json (+ .wav).

P25 always arrives on module A ([P25] AutoLinkModule).
"""
import json
import os
import time
import urllib.request

import numpy as np
import pytest

import audio
from clients.dmr import MMDVMClient
from clients.dstar import DExtraClient
from clients.m17 import M17Client
from clients.p25 import P25Client

A = os.environ.get("URFD_A", "172.30.0.10")
CONFIG = os.environ.get("TCDCODECS_CONFIG", "op25")
MONITOR = f"http://{A}:8080"
# the stack's tcd.ini as the runner sees it (tools/tcdcodecs_run.sh sets it)
INI = os.environ.get("TCDCODECS_INI", "")
RES = f"/e2e/out/results/tcdcodecs/{CONFIG}"

# PESQ floors per path: the lowest measured with either codec plugin leading (en_male, 6 s)
# minus 0.3; P25 <-> M17 is OP25 and Codec2 only, the others go through the AMBE plugin
FLOOR = {"p25_to_dmr": 2.37,     # 2.67
         "p25_to_dstar": 2.28,   # 2.58
         "p25_to_m17": 2.41,     # 2.71
         "dmr_to_p25": 2.14,     # 2.44
         "dstar_to_p25": 2.08,   # 2.38
         "m17_to_p25": 2.37}     # 2.67
# P25 -> DMR level with OP25, dB of the received against the fixture (-13.9 measured)
LEVEL_P25_TO_DMR = -14.0


def ini_values(key):
    if not INI or not os.path.exists(INI):
        return []
    return [l.split("=", 1)[1].split("#")[0].strip() for l in open(INI)
            if "=" in l and l.split("=", 1)[0].strip() == key]


# a codec plugin's overlay that chooses a plugin for P25: not tcd's own any more
CODEC_P25 = (ini_values("CodecP25") or [""])[-1]
pytestmark = pytest.mark.skipif(CODEC_P25 not in ("", "op25"),
                                reason=f"tcd-a's CodecP25 = {CODEC_P25}: P25 is on a plugin")


def ref_pcm(seconds=6.0, name="en_male"):
    p = audio.load_fixture(name)
    return p[: int(seconds * audio.FS) // 320 * 320]


def record(test, ref, cap):
    os.makedirs(RES, exist_ok=True)
    deg = cap.pcm() if cap.streams else np.zeros(0, dtype=np.int16)
    q = audio.quality(ref, deg, f"{CONFIG} {test}")
    with open(os.path.join(RES, test + ".json"), "w") as f:
        json.dump({"test": test, "config": CONFIG, "quality": q}, f, indent=1, default=str)
    if len(deg):
        audio.save_wav(os.path.join(RES, test + ".wav"), deg)
    print(f"\n[{CONFIG} {test}] {json.dumps(q, default=str)}")
    return q


def assert_audio(q, floor):
    assert q.get("ok"), q
    assert q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q


def monitor(path, body=None):
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(MONITOR + path, data=data, method="POST" if data is not None else "GET",
                                 headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def builtin_stats(codec):
    """The entry of tcd's own vocoder for codec ("p25": OP25, "m17": Codec2) in /api/stats."""
    _, s = monitor("/api/stats")
    return next((sw for sw in s.get("swvocoders", []) if sw.get("codec") == codec and sw.get("builtin")), None)


def plugin_p25_stats():
    """The P25 entries of the codec plugins in /api/stats (decodes, encodes, transcodes summed)."""
    _, s = monitor("/api/stats")
    rows = [sw for sw in s.get("swvocoders", []) if sw.get("codec") == "p25" and not sw.get("builtin")]
    return {k: sum(r.get(k, 0) for r in rows) for k in ("decodes", "encodes", "transcodes")}


def m17_stats():
    """The entry of what does M17 for new streams: tcd's Codec2, or the plugin CodecM17 names."""
    _, s = monitor("/api/stats")
    use = s["codecs"]["m17"]["use"]
    return next(sw for sw in s.get("swvocoders", []) if sw.get("codec") == "m17"
                and (sw.get("builtin") if use == "codec2" else sw.get("name") == use))


@pytest.fixture
def clients():
    made = []

    def make(cls, *a, **kw):
        c = cls(*a, **kw)
        made.append(c)
        return c
    yield make
    for c in made:
        try:
            c.disconnect()
        except Exception:
            pass
    time.sleep(0.3)


def connect(c):
    if isinstance(c, MMDVMClient):
        assert c.login() == "ok"
        c.link(wait=0.05)
    else:
        c.connect()
    return c


MAKE = {
    "p25": lambda mk: mk(P25Client, A, callsign="DL1GGG", src_id=1234007),
    "dmr": lambda mk: mk(MMDVMClient, A, dmrid=1234004, callsign="DL1DDD", password="secret", module="A", tg=9001),
    "dstar": lambda mk: mk(DExtraClient, A, callsign="DL1AAA", module="A"),
    "m17": lambda mk: mk(M17Client, A, callsign="DL1HHH", module="A"),
}


def transfer(clients, src, dst, ref):
    tx, rx = connect(MAKE[src](clients)), connect(MAKE[dst](clients))
    time.sleep(1.0)
    rx.start_capture()
    tx.send_pcm(ref)
    rx.wait_quiet(1.0, timeout=15)
    return rx.stop_capture()


def test_options():
    """OP25 is offered first and used for P25; without codec plugins it is the only choice."""
    status, s = monitor("/api/stats")
    assert status == 200
    p25 = s["codecs"]["p25"]
    assert p25["options"][0] == "op25" and p25["use"] == "op25", p25
    if os.environ.get("E2E_AMBE") != "1":
        assert p25["options"] == ["op25"], p25


AMBE = pytest.mark.needs_ambe


@pytest.mark.parametrize("src,dst", [("p25", "m17"), ("m17", "p25"),
                                     pytest.param("p25", "dmr", marks=AMBE), pytest.param("p25", "dstar", marks=AMBE),
                                     pytest.param("dmr", "p25", marks=AMBE), pytest.param("dstar", "p25", marks=AMBE)])
def test_path(clients, src, dst):
    ref = ref_pcm()
    q = record(f"{src}_to_{dst}", ref, transfer(clients, src, dst, ref))
    assert_audio(q, FLOOR[f"{src}_to_{dst}"])


def test_builtin_rows(clients):
    """tcd's own vocoders are rows of the monitor's vocoder table, also without their lines:
    OP25 counts the P25 frames both ways, no codec plugin codes P25; M17's frames are counted
    by what CodecM17 chose (Codec2 unless a codec plugin's overlay chose itself)."""
    op25, c2 = builtin_stats("p25"), builtin_stats("m17")
    assert op25 and op25["name"] == "OP25", op25
    if (ini_values("CodecM17") or [""])[-1] in ("", "codec2"):
        assert c2 and c2["name"] == "Codec2", c2
    m17, plugin = m17_stats(), plugin_p25_stats()
    ref = ref_pcm(3)
    transfer(clients, "p25", "m17", ref)
    time.sleep(1.0)
    transfer(clients, "m17", "p25", ref)
    op25_after, m17_after, plugin_after = builtin_stats("p25"), m17_stats(), plugin_p25_stats()
    assert op25_after["decodes"] - op25["decodes"] >= 100 and op25_after["encodes"] - op25["encodes"] >= 100, (op25, op25_after)
    assert plugin_after == plugin, (plugin, plugin_after)
    assert m17_after["decodes"] - m17["decodes"] >= 100 and m17_after["encodes"] - m17["encodes"] >= 100, (m17, m17_after)
    # tcd's once-a-second stats: 2 s after the last frame the rows are idle again
    time.sleep(3.5)
    assert builtin_stats("p25")["active_module"] == "" and m17_stats()["active_module"] == ""
    assert builtin_stats("p25")["active_modules"] == [] and m17_stats()["active_modules"] == []


@pytest.mark.needs_ambe
def test_level_unchanged(clients):
    ref = ref_pcm()
    q = record("level_p25_to_dmr", ref, transfer(clients, "p25", "dmr", ref))
    assert abs(q["gain_db"] - LEVEL_P25_TO_DMR) <= 0.5, q


def test_api_rejects_unknown():
    status, _ = monitor("/api/codec", {"codec": "p25", "use": "foo"})
    assert status == 400


def test_save_writes_codecp25():
    """Saving the configuration writes CodecP25 = op25 when there is a choice (a codec
    plugin that does P25 too), else no CodecP25 line."""
    assert INI and os.path.exists(INI), INI
    _, s = monitor("/api/stats")
    want = ["op25"] if len(s["codecs"]["p25"]["options"]) > 1 else []
    status, _ = monitor("/api/save", {})
    assert status == 200
    assert ini_values("CodecP25") == want, ini_values("CodecP25")
