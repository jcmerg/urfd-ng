"""YSF (UDP 42000) and NXDN (UDP 41400) e2e tests against urfd-a.

Routing used here (urfd-a config):
  YSF:  autolink A, DG-ID 10..35 selects A..Z per transmission (13 = D, 35 = Z echo)
  NXDN: autolink A, ModuleDstIdBase 4000 -> dstId 4001 = A, 4004 = D, 4026 = Z
        (poll dstId selects the module at link time, voice dstId per transmission;
        RAN n selects module n when the dstId does not route)
Module A is transcoded, D is not (DMR/YSF/NXDN share the AMBE+2 2450 codec there).

Both protocols carry the 49 raw AMBE+2 bits; urfd converts them to the 72-bit DMR form
internally (Golay + PRNG) and back. The clients store 72-bit frames rebuilt from the 49
bits, so "bit exact" below means the 49 data bits of every frame are identical.

PESQ floors: the dmr codec's own loopback (vocoder enc+dec) gives 3.05 on en_male. A
bit-exact path decodes to exactly the loopback, so on D the floor is 2.95 (margin for
the alignment of the 100 ms / 80 ms packet framing and the padded tail); on A and Z
(tcd in the path) the floor is 2.7: AMBE+2 -> AMBE+2 routes should not be re-encoded,
the margin allows for a re-encode (DMR tandem would land around 2.8).
"""
import json
import os
import threading
import time
import urllib.request

import pytest

import audio
import floors
from base import Admin, ConnectError, last_heard_list
from clients.ambe49 import ambe72_to_int49
from clients.nxdn import NXDNClient
from clients.ysf import YSFClient

HOST = os.environ.get("URFD_A", "172.30.0.10")
HOST_B = os.environ.get("URFD_B", "172.30.0.20")
OUT = "/e2e/out/results/ysfnxdn"
# the codec plugin's floors (lib/floors.py)
PESQ_FLOOR_EXACT = floors.get("ysfnxdn_exact")
PESQ_FLOOR_TC = floors.get("ysfnxdn_tc")
NXDN_IDS = {"DL1AAA": 10001, "DL1BBB": 10002, "DL1CCC": 10003, "DL1DDD": 10004,
            "DL1EEE": 10005, "DL1FFF": 10006}
DGID = {m: 10 + ord(m) - ord("A") for m in "ABCDEFGHIJKLMNOPQRSTUVWXYZ"}


def save(test, data, pcm=None):
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, test + ".json"), "w") as f:
        json.dump(data, f, indent=1, default=lambda o: o.item() if hasattr(o, "item") else str(o))
    if pcm is not None and len(pcm):
        audio.save_wav(os.path.join(OUT, test + ".wav"), pcm)


def fixture(seconds=None, name="en_male"):
    p = audio.load_fixture(name)
    if seconds:
        p = p[: int(seconds * audio.FS)]
    return p


def log_lines(n=300):
    try:
        return Admin(HOST).cmd("log", lines=n).get("lines", [])
    except Exception as e:  # admin is only a helper here
        return [f"admin error {e!r}"]


def log_since(marker_lines, n=300):
    """Log lines that were not in marker_lines (cheap 'since' for the admin log)."""
    old = set(marker_lines)
    return [l for l in log_lines(n) if l not in old]


def ysf(cs="DL1AAA", dgid=0, **kw):
    return YSFClient(HOST, callsign=cs, dgid=dgid, **kw)


def nxdn(cs="DL1BBB", module="A", **kw):
    kw.setdefault("nxdn_id", NXDN_IDS.get(cs, 10001))
    return NXDNClient(HOST, callsign=cs, module=module, **kw)


class Linked:
    def __init__(self, *clients):
        self.c = clients

    def __enter__(self):
        for c in self.c:
            c.connect()
        return self.c

    def __exit__(self, *a):
        for c in self.c:
            try:
                c.disconnect()
            except Exception:
                pass
        time.sleep(0.3)


def ysf_select(*clients, module):
    """YSF clients only change module with a transmission: key up shortly with the DG-ID."""
    for c in clients:
        c.send_frames([], dgid=DGID[module])
    time.sleep(2.2)   # the stream times out after 1.6 s


def wait_closed(timeout=4.0):
    time.sleep(timeout)


def wait_echo(c, n, timeout=None):
    """Echo plays back 3 s after the last frame, at 20 ms per frame: wait for it to end."""
    timeout = timeout or 3.0 + 1.0 + n * 0.02 + 3.0
    t0 = time.monotonic()
    while time.monotonic() - t0 < timeout:
        with c.lock:
            done = any(len(s.frames) > 0 and s.ended for s in c.streams)
            last = c.cur.t_end if c.cur else 0
        if done or (last and time.monotonic() - last > 2.5 and c.cur and c.cur.frames):
            return
        time.sleep(0.1)


def longest(cap):
    return max(cap.streams, key=lambda s: len(s.frames)) if cap.streams else None


def compare49(sent, got):
    """Bit exactness of the 49 AMBE data bits; finds the offset of the sent run in got."""
    s = [ambe72_to_int49(f) for f in sent]
    g = [ambe72_to_int49(f) for f in got]
    best = None
    for off in range(0, min(16, len(g))):
        n = min(len(s), len(g) - off)
        if n <= 0:
            break
        same = sum(1 for i in range(n) if s[i] == g[off + i])
        if best is None or same > best[1]:
            best = (off, same, n)
    if best is None:
        return {"sent": len(s), "received": len(g), "exact": False}
    off, same, n = best
    return {"sent": len(s), "received": len(g), "offset": off, "compared": n,
            "identical": same, "exact": same == len(s) and n == len(s),
            "extra_before": off, "extra_after": len(g) - off - n}


def run_audio(test, tx, rxs, pcm, floor, send_kw=None, quiet=1.5, tail=1.0):
    """tx sends pcm, every rx captures. Returns (results, captures, sent_frames)."""
    frames = audio.encode("dmr", pcm)
    for r in rxs:
        r.start_capture()
    t0 = time.monotonic()
    tx.send_frames(frames, **(send_kw or {}))
    t1 = time.monotonic()
    for r in rxs:
        r.wait_quiet(quiet, timeout=15)
    time.sleep(tail)
    caps = [r.stop_capture() for r in rxs]
    res = {"tx": f"{tx.name}:{tx.callsign}", "tx_seconds": round(t1 - t0, 2), "rx": []}
    first_pcm = None
    for r, cap in zip(rxs, caps):
        entry = {"rx": f"{r.name}:{r.callsign}", "streams": cap.summary()}
        s = longest(cap)
        if s is not None:
            deg = audio.decode("dmr", s.frames)
            entry["quality"] = audio.quality(pcm, deg, label=test)
            entry["bits"] = compare49(frames, s.frames)
            entry["end_after_tx_s"] = round(s.t_end - t1, 2)
            if first_pcm is None:
                first_pcm = deg
        res["rx"].append(entry)
    save(test, res, first_pcm)
    return res, caps, frames


def assert_audio(entry, floor):
    q = entry.get("quality")
    assert q and q.get("ok"), f"no audio at {entry['rx']}: {entry['streams']}"
    assert q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q


# ================================================================== link / unlink

def test_ysf_link_poll_unlink():
    c = ysf("DL1AAA")
    t0 = time.monotonic()
    c.connect()
    res = {"link_ms": round((time.monotonic() - t0) * 1000, 1)}
    time.sleep(11)       # two more polls, each must be answered
    res.update(polls=c.polls_sent, acks=c.acks)
    port = c.sock.getsockname()[1]
    mark = log_lines()
    c.disconnect()
    time.sleep(0.5)
    new = log_since(mark)
    res["log"] = [l for l in new if "YSF" in l or "removed" in l]
    save("ysf_link_poll_unlink", res)
    assert c.acks >= c.polls_sent - 1 >= 2, res
    assert any("YSF disconnect packet" in l and f":{port}" in l for l in new), res
    assert any("removed with protocol YSF" in l for l in new), res


def test_ysf_invalid_callsign():
    c = ysf("DL1AAA", gateway="123ABC")   # first three characters all digits -> invalid
    with pytest.raises(ConnectError):
        c.connect(timeout=2)
    save("ysf_invalid_callsign", {"acks": c.acks})
    c.stop()


def test_ysf_status_query():
    """YSFS: the registry's status query is answered with name/description/count."""
    c = ysf("DL1AAA")
    c.start()
    c.send(b"YSFS")
    time.sleep(0.5)
    c.stop()
    rep = [o for o in c.other if o[:4] == b"YSFS"]
    save("ysf_status_query", {"reply": [r.decode("latin-1") for r in rep]})
    assert rep, "no YSFS reply"


def test_nxdn_link_poll_unlink():
    c = nxdn("DL1BBB", module="D")
    mark = log_lines()
    c.connect()
    time.sleep(11)
    res = {"polls": c.polls_sent, "acks": c.acks}
    port = c.sock.getsockname()[1]
    c.disconnect()
    time.sleep(0.5)
    new = log_since(mark)
    res["log"] = [l for l in new if "NXDN" in l]
    save("nxdn_link_poll_unlink", res)
    assert c.acks >= c.polls_sent - 1 >= 2, res
    assert any("NXDN connect from DL1BBB" in l and "module D (dstId 4004)" in l for l in new), res
    assert any("NXDN disconnect packet" in l and f":{port}" in l for l in new), res


def test_nxdn_invalid_callsign():
    c = nxdn("DL1BBB")
    c.callsign = "123ABC"
    with pytest.raises(ConnectError):
        c.connect(timeout=2)
    save("nxdn_invalid_callsign", {"acks": c.acks})
    c.stop()


# -- [YSF] DGIDReturn = 1 on urfd-a: back to the module before a DG-ID switch -------------------

@pytest.mark.slow
@pytest.mark.needs_ambe
def test_dgid_return():
    """Autolinked to A, a transmission with DG-ID 13 moves the hotspot to D; after a minute
    without its own transmission it is back on A and hears A again."""
    y, tx = ysf("DL1UUU"), ysf("DL1AAA")
    with Linked(y):
        mark = log_lines()
        y.send_frames(audio.encode("dmr", fixture(1.0)), dgid=DGID["D"])
        time.sleep(70)
        new = log_since(mark)
        with Linked(tx):
            res, caps, _ = run_audio("dgid_return", tx, [y], fixture(2.0), 0)
    save("dgid_return", {"log": new[-20:]})
    assert any("DGID module switch for DL1UUU" in l and "to D" in l for l in new), new
    assert any("DG-ID return of DL1UUU" in l and "from D to A" in l for l in new), new
    assert caps[0].streams, res


@pytest.mark.slow
@pytest.mark.needs_ambe
def test_dgid_back_by_dgid_no_return():
    """Back on A by DG-ID 10 before the minute is up: nothing to return, no return line."""
    y = ysf("DL1SSS")
    with Linked(y):
        mark = log_lines()
        y.send_frames(audio.encode("dmr", fixture(1.0)), dgid=DGID["D"])
        time.sleep(2.2)
        y.send_frames(audio.encode("dmr", fixture(1.0)), dgid=DGID["A"])
        time.sleep(70)
        new = log_since(mark)
    save("dgid_back_by_dgid_no_return", {"log": new[-20:]})
    assert not [l for l in new if "DG-ID return of DL1SSS" in l], new


@pytest.mark.slow
@pytest.mark.needs_ambe
def test_keepalive_idle_70s():
    """Both protocols poll every 5 s (YSFGateway/NXDNGateway); after 70 s idle the links
    must still carry voice."""
    y, n, tx = ysf("DL1CCC"), nxdn("DL1DDD", module="A"), ysf("DL1AAA")
    with Linked(y, n):
        mark = log_lines()
        time.sleep(70)
        new = log_since(mark)
        with Linked(tx):
            res, caps, _ = run_audio("keepalive_idle_70s", tx, [y, n], fixture(2.0), 0)
    res["timeouts_in_log"] = [l for l in new if "keepalive timeout" in l]
    save("keepalive_idle_70s", res)
    assert not res["timeouts_in_log"]
    assert all(c.streams for c in caps), res


@pytest.mark.slow
def test_keepalive_timeout_removes_client():
    """A client that stops polling is dropped after YSF/NXDN_KEEPALIVE_TIMEOUT (30 s)."""
    y, n = ysf("DL1EEE"), nxdn("DL1FFF")
    with Linked(y, n):
        mark = log_lines()
        y.POLL_PERIOD = n.POLL_PERIOD = 1e9
        time.sleep(40)
        new = log_since(mark)
    res = {"log": [l for l in new if "timeout" in l]}
    save("keepalive_timeout_removes_client", res)
    assert any("YSF client DL1EEE" in l and "keepalive timeout" in l for l in new), res
    assert any("NXDN client DL1FFF" in l and "keepalive timeout" in l for l in new), res


# ================================================================== audio: same protocol

@pytest.mark.needs_ambe
def test_ysf_to_ysf_module_A_transcoded():
    tx, rx = ysf("DL1AAA"), ysf("DL1BBB")
    with Linked(tx, rx):
        res, caps, _ = run_audio("ysf_to_ysf_A", tx, [rx], fixture(), PESQ_FLOOR_TC)
    e = res["rx"][0]
    assert_audio(e, PESQ_FLOOR_TC)
    s = longest(caps[0])
    assert s.src == "DL1AAA" and s.meta.get("csd1_src") == "DL1AAA", s.meta
    assert s.ended, "no YSF terminator received"


@pytest.mark.needs_ambe
def test_ysf_to_ysf_module_D_dgid():
    tx, rx = ysf("DL1AAA", dgid=13), ysf("DL1BBB", dgid=13)
    with Linked(tx, rx):
        ysf_select(rx, module="D")
        mark = log_lines()
        res, caps, _ = run_audio("ysf_to_ysf_D", tx, [rx], fixture(), PESQ_FLOOR_EXACT)
        new = log_since(mark)
    e = res["rx"][0]
    assert any("DGID module switch for DL1AAA" in l and "to D" in l for l in new), new
    assert_audio(e, PESQ_FLOOR_EXACT)
    assert e["bits"]["exact"], e["bits"]
    s = longest(caps[0])
    assert s.src == "DL1AAA" and s.meta["dch"].get("1", "").strip() == "DL1AAA", s.meta
    assert s.ended
    # F13: listeners on D get D's DG-ID, the terminator carries the end bit
    assert s.meta.get("dgid") == 13, s.meta
    assert s.meta.get("term_ctr", 0) & 0x01, s.meta


@pytest.mark.needs_ambe
def test_nxdn_to_nxdn_module_A_transcoded():
    tx, rx = nxdn("DL1AAA", module="A", hdr_style="urfd"), nxdn("DL1BBB", module="A")
    with Linked(tx, rx):
        res, caps, _ = run_audio("nxdn_to_nxdn_A", tx, [rx], fixture(), PESQ_FLOOR_TC)
    e = res["rx"][0]
    assert_audio(e, PESQ_FLOOR_TC)
    s = longest(caps[0])
    assert s.meta.get("src_id") == 10001 and s.meta.get("dst_id") == 4001, s.meta
    assert s.meta.get("ran") == 1, s.meta


@pytest.mark.parametrize("hdr_style", ["urfd", "mmdvm"])
@pytest.mark.needs_ambe
def test_nxdn_to_nxdn_module_D_dstid(hdr_style):
    tx, rx = nxdn("DL1AAA", module="D", hdr_style=hdr_style), nxdn("DL1BBB", module="D")
    with Linked(tx, rx):
        res, caps, _ = run_audio(f"nxdn_to_nxdn_D_{hdr_style}", tx, [rx], fixture(), PESQ_FLOOR_EXACT)
    e = res["rx"][0]
    assert_audio(e, PESQ_FLOOR_EXACT)
    assert e["bits"]["exact"] and e["bits"]["extra_before"] == 0, e["bits"]
    s = longest(caps[0])
    assert s.meta.get("src_id") == 10001 and s.meta.get("dst_id") == 4004, s.meta
    assert s.meta.get("ran") == 4, s.meta
    assert s.meta.get("sacch_l3_src") == 10001, s.meta
    # F13: the FACCH1 of header and TX_REL carries its CRC-12
    assert s.meta.get("facch_crc_ok") is True, s.meta
    assert s.ended, s.meta


@pytest.mark.needs_ambe
def test_nxdn_to_nxdn_module_D_ran():
    """Clients that use the reflector id as dstId (no dstId routing) select by RAN."""
    tx = nxdn("DL1AAA", dst_id=12345, ran=4, hdr_style="urfd")
    rx = nxdn("DL1BBB", module="D")
    with Linked(tx, rx):
        mark = log_lines()
        res, caps, _ = run_audio("nxdn_to_nxdn_D_ran", tx, [rx], fixture(4.0), PESQ_FLOOR_EXACT)
        new = log_since(mark)
    e = res["rx"][0]
    assert any("RAN module switch for DL1AAA" in l and "to D" in l for l in new), new
    assert_audio(e, PESQ_FLOOR_EXACT)
    assert e["bits"]["exact"], e["bits"]


@pytest.mark.needs_ambe
def test_nxdn_mmdvm_header_not_voice():
    """A real NXDNGateway/MMDVMHost header (LICH 0x81, flags 0x05) and TX_REL (flags 0x09)
    must not be decoded as voice: the AMBE sequence must arrive exactly as sent."""
    tx, rx = nxdn("DL1AAA", module="D", hdr_style="mmdvm"), nxdn("DL1BBB", module="D")
    with Linked(tx, rx):
        res, caps, _ = run_audio("nxdn_mmdvm_header", tx, [rx], fixture(3.0), PESQ_FLOOR_EXACT)
    e = res["rx"][0]
    assert_audio(e, 2.5)
    # the client pads the last packet to 4 frames with silence, nothing else may come after
    pad = -e["bits"]["sent"] % 4
    assert e["bits"]["extra_before"] == 0 and e["bits"]["extra_after"] == pad, e["bits"]


@pytest.mark.parametrize("hdr_style", ["urfd", "mmdvm"])
@pytest.mark.needs_ambe
def test_nxdn_terminator_reaches_receivers(hdr_style):
    """TX_REL from the talker: receivers should get a TX_REL (end of call) too."""
    tx, rx = nxdn("DL1AAA", module="D", hdr_style=hdr_style), nxdn("DL1BBB", module="D")
    y = ysf("DL1CCC")
    with Linked(tx, rx, y):
        ysf_select(y, module="D")
        res, caps, _ = run_audio(f"nxdn_terminator_{hdr_style}", tx, [rx, y], fixture(2.0), 0, tail=2.5)
    ended = [bool(longest(c) and longest(c).ended) for c in caps]
    res["ended"] = ended
    save(f"nxdn_terminator_{hdr_style}", res)
    assert all(ended), res


# ================================================================== audio: YSF <-> NXDN

@pytest.mark.needs_ambe
def test_ysf_to_nxdn_module_D():
    tx, rx = ysf("DL1AAA", dgid=13), nxdn("DL1BBB", module="D")
    with Linked(tx, rx):
        res, caps, _ = run_audio("ysf_to_nxdn_D", tx, [rx], fixture(), PESQ_FLOOR_EXACT)
    e = res["rx"][0]
    assert_audio(e, PESQ_FLOOR_EXACT)
    assert e["bits"]["exact"], e["bits"]
    s = longest(caps[0])
    # DL1AAA -> nxdn.dat 10001
    assert s.meta.get("src_id") == 10001 and s.meta.get("l3_src") == 10001, s.meta
    assert s.meta.get("dst_id") == 4004, s.meta


@pytest.mark.needs_ambe
@pytest.mark.parametrize("source", ["nxdn", "ysf"])
def test_interlink_to_nxdn(source):
    """Over the URF interlink (module I, from urfd-b) to an NXDN client: the interlink packet
    has no NXDN packet number, the receiving side counts the frames itself."""
    if source == "nxdn":
        tx = NXDNClient(HOST_B, callsign="DL1CCC", nxdn_id=NXDN_IDS["DL1CCC"], module="I")
    else:
        tx = YSFClient(HOST_B, callsign="DL1CCC", dgid=DGID["I"])
    rx = nxdn("DL1BBB", module="I")
    with Linked(tx, rx):
        time.sleep(1)
        res, caps, _ = run_audio(f"interlink_{source}_to_nxdn", tx, [rx], fixture(), PESQ_FLOOR_TC)
    assert_audio(res["rx"][0], PESQ_FLOOR_TC)
    assert longest(caps[0]).meta.get("src_id") == NXDN_IDS["DL1CCC"], longest(caps[0]).meta


@pytest.mark.needs_ambe
def test_nxdn_to_ysf_module_D():
    tx, rx = nxdn("DL1AAA", module="D", hdr_style="urfd"), ysf("DL1BBB")
    with Linked(tx, rx):
        ysf_select(rx, module="D")
        res, caps, _ = run_audio("nxdn_to_ysf_D", tx, [rx], fixture(), PESQ_FLOOR_EXACT)
    e = res["rx"][0]
    assert_audio(e, PESQ_FLOOR_EXACT)
    b = e["bits"]
    # bit exact; YSF packs 5 frames per packet, a last incomplete group is filled with silence (F10)
    assert b["identical"] == b["compared"] and b["extra_before"] == 0, b
    assert b["sent"] == b["compared"], b
    s = longest(caps[0])
    # 10001 -> DL1AAA via nxdn.dat; the gateway field carries the NXDN client callsign
    assert s.src == "DL1AAA" and s.meta.get("csd1_src") == "DL1AAA", s.meta


@pytest.mark.needs_ambe
def test_ysf_to_nxdn_module_A_transcoded():
    tx, rx = ysf("DL1AAA"), nxdn("DL1BBB", module="A")
    with Linked(tx, rx):
        res, caps, _ = run_audio("ysf_to_nxdn_A", tx, [rx], fixture(), PESQ_FLOOR_TC)
    assert_audio(res["rx"][0], PESQ_FLOOR_TC)


@pytest.mark.needs_ambe
def test_ysf_dn_level():
    """tcd's OutputGainYSF (0.23.10): YSF DN has an output gain of its own. tcd makes
    one frame for DMR, YSF DN and NXDN, so the reflector moves the ones to YSF by
    what the two gains differ; NXDN (and DMR) keep the frame. One transmission to a
    YSF and an NXDN receiver with YSF DN 6 dB under DMR, then with both the same."""
    tx, ry, rn = ysf("DL1AAA"), ysf("DL1BBB"), nxdn("DL1CCC", module="A")
    with urllib.request.urlopen(f"http://{HOST}:8080/api/stats", timeout=5) as r:
        cfg = json.loads(r.read())["config"]
    dmr = cfg["outgain_dmr"]
    assert cfg["outgain_ysf"] == dmr, cfg     # no OutputGainYSF in tcd.ini: DMR's

    def ysf_gain(db):
        # as the page sends it: api/gain looks for "type":" without a space
        body = json.dumps({"type": "outgain_ysf", "db": db}, separators=(",", ":")).encode()
        urllib.request.urlopen(urllib.request.Request(f"http://{HOST}:8080/api/gain", data=body, method="POST"), timeout=5).read()
        with urllib.request.urlopen(f"http://{HOST}:8080/api/stats", timeout=5) as r:
            assert json.loads(r.read())["config"]["outgain_ysf"] == db

    def levels(test):
        res, caps, _ = run_audio(test, tx, [ry, rn], fixture(), PESQ_FLOOR_TC)
        return res, [audio.active_level(audio.decode("dmr", longest(c).frames)) for c in caps]

    with Linked(tx, ry, rn):
        ysf_gain(dmr - 6)
        try:
            time.sleep(1.0)   # with tcd's next ping
            res6, l6 = levels("ysf_dn_level_m6")
        finally:
            ysf_gain(dmr)
        time.sleep(2.5)
        res0, l0 = levels("ysf_dn_level_0")
    save("ysf_dn_level", {"outgain_dmr": dmr, "ysf_nxdn_dbfs_m6": l6, "ysf_nxdn_dbfs_0": l0})
    assert_audio(res6["rx"][0], PESQ_FLOOR_TC)        # lower, not worse
    assert_audio(res6["rx"][1], PESQ_FLOOR_TC)
    assert abs((l6[0] - l6[1]) + 6.0) <= 1.5, (l6, l0)
    assert abs(l0[0] - l0[1]) <= 0.3, (l6, l0)        # the same frame again
    assert abs(l6[1] - l0[1]) <= 1.0, (l6, l0)        # NXDN where it was


# ================================================================== echo

@pytest.mark.needs_ambe
def test_ysf_echo_module_Z():
    c = ysf("DL1AAA", dgid=35)
    with Linked(c):
        pcm = fixture(4.0)
        frames = audio.encode("dmr", pcm)
        c.start_capture()
        c.send_frames(frames)
        wait_echo(c, len(frames))
        cap = c.stop_capture()
    s = longest(cap)
    res = {"streams": cap.summary()}
    deg = None
    if s:
        deg = audio.decode("dmr", s.frames)
        res["quality"] = audio.quality(pcm, deg, "ysf_echo")
        res["bits"] = compare49(frames, s.frames)
    save("ysf_echo_Z", res, deg)
    assert s is not None, "no echo"
    assert s.src == "ECHO", s.src
    assert res["quality"]["coverage"] > 0.9 and res["quality"]["pesq"] >= PESQ_FLOOR_TC, res


@pytest.mark.needs_ambe
def test_nxdn_echo_module_Z():
    c = nxdn("DL1AAA", module="Z", hdr_style="urfd")
    with Linked(c):
        pcm = fixture(4.0)
        frames = audio.encode("dmr", pcm)
        c.start_capture()
        c.send_frames(frames)
        wait_echo(c, len(frames))
        cap = c.stop_capture()
    s = longest(cap)
    res = {"streams": cap.summary()}
    deg = None
    if s:
        deg = audio.decode("dmr", s.frames)
        res["quality"] = audio.quality(pcm, deg, "nxdn_echo")
        res["bits"] = compare49(frames, s.frames)
    save("nxdn_echo_Z", res, deg)
    assert s is not None, "no echo"
    # echo header: MY = ECHO (no NXDN id), UR = DL1AAA -> 10001
    assert s.meta.get("src_id") == 10001 and s.meta.get("dst_id") == 4026, s.meta
    assert res["quality"]["coverage"] > 0.9 and res["quality"]["pesq"] >= PESQ_FLOOR_TC, res


# ================================================================== metadata / ids

@pytest.mark.needs_ambe
def test_nxdn_unknown_id_dropped():
    """FallbackNxdnId is unset: an NXDN ID that is in neither nxdn.dat nor dmrid.dat is dropped."""
    tx = nxdn("DL1AAA", module="D", nxdn_id=999, hdr_style="urfd")
    rx, y = nxdn("DL1BBB", module="D"), ysf("DL1CCC")
    with Linked(tx, rx, y):
        ysf_select(y, module="D")
        mark = log_lines()
        for r in (rx, y):
            r.start_capture()
        tx.send_pcm(fixture(2.0))
        time.sleep(2.0)
        caps = [r.stop_capture() for r in (rx, y)]
        new = log_since(mark)
    res = {"streams": [c.summary() for c in caps],
           "log": [l for l in new if "NXDN" in l][:5]}
    save("nxdn_unknown_id_dropped", res)
    assert not any(c.streams for c in caps), res
    assert any("dropping voice from unknown ID 999" in l for l in new), res


@pytest.mark.needs_ambe
def test_ysf_without_nxdn_id_not_sent_to_nxdn():
    """A YSF callsign without an NXDN id (DL1XXX) cannot be sent to NXDN (no fallback id):
    NXDN clients on the module get nothing, YSF clients get the call."""
    tx, rx, y = ysf("DL1XXX", dgid=13), nxdn("DL1BBB", module="D"), ysf("DL1CCC")
    with Linked(tx, rx, y):
        ysf_select(y, module="D")
        res, caps, _ = run_audio("ysf_without_nxdn_id", tx, [rx, y], fixture(2.0), 0)
    assert caps[1].streams, "YSF receiver should get the call"
    assert not caps[0].streams, f"NXDN receiver got the call: {res['rx'][0]['streams']}"


# ================================================================== stream end / busy

@pytest.mark.needs_ambe
def test_ysf_lost_terminator():
    """Talker vanishes without terminator: the reflector must close the stream (1.6 s)
    and the module must be free for the next talker."""
    a, b, rx = ysf("DL1AAA", dgid=13), ysf("DL1BBB", dgid=13), ysf("DL1CCC")
    with Linked(a, b, rx):
        ysf_select(rx, module="D")
        mark = log_lines()
        rx.start_capture()
        t0 = time.monotonic()
        a.send_pcm(fixture(2.0), end=False)
        time.sleep(2.5)
        new = log_since(mark)
        b.send_pcm(fixture(2.0))
        rx.wait_quiet(1.5, timeout=10)
        cap = rx.stop_capture()
    res = {"streams": cap.summary(), "log": [l for l in new if "stream" in l]}
    save("ysf_lost_terminator", res)
    assert any("Closing stream of module D" in l for l in new), res
    srcs = [s.src for s in cap.streams]
    assert "DL1AAA" in srcs and "DL1BBB" in srcs, res


@pytest.mark.needs_ambe
def test_ysf_lost_terminator_receiver_gets_end():
    """After the timeout close, YSF receivers should get a terminator (radios keep the
    squelch open otherwise)."""
    a, rx = ysf("DL1AAA", dgid=13), ysf("DL1CCC")
    with Linked(a, rx):
        ysf_select(rx, module="D")
        rx.start_capture()
        a.send_pcm(fixture(1.5), end=False)
        time.sleep(3.5)
        cap = rx.stop_capture()
    save("ysf_lost_terminator_end", {"streams": cap.summary()})
    assert cap.streams and cap.streams[0].ended, cap.summary()


@pytest.mark.needs_ambe
def test_nxdn_lost_terminator():
    a, b, rx = (nxdn("DL1AAA", module="D", hdr_style="urfd"),
                nxdn("DL1CCC", module="D", hdr_style="urfd"), nxdn("DL1BBB", module="D"))
    with Linked(a, b, rx):
        mark = log_lines()
        rx.start_capture()
        a.send_pcm(fixture(2.0), end=False)
        time.sleep(2.5)
        new = log_since(mark)
        b.send_pcm(fixture(2.0))
        rx.wait_quiet(1.5, timeout=10)
        cap = rx.stop_capture()
    res = {"streams": cap.summary(), "log": [l for l in new if "stream" in l]}
    save("nxdn_lost_terminator", res)
    assert any("Closing stream of module D" in l for l in new), res
    ids = [s.meta.get("src_id") for s in cap.streams]
    assert 10001 in ids and 10003 in ids, res


@pytest.mark.needs_ambe
def test_second_talker_while_busy():
    """While a YSF talker holds D, an NXDN talker on D is not relayed."""
    a, b, rx = ysf("DL1AAA", dgid=13), nxdn("DL1CCC", module="D", hdr_style="urfd"), ysf("DL1BBB")
    with Linked(a, b, rx):
        ysf_select(rx, module="D")
        rx.start_capture()
        ta = threading.Thread(target=a.send_pcm, args=(fixture(4.0),))
        ta.start()
        time.sleep(1.0)
        b.send_pcm(fixture(1.5))
        ta.join()
        rx.wait_quiet(1.5, timeout=10)
        cap = rx.stop_capture()
    res = {"streams": cap.summary()}
    s = longest(cap)
    save("second_talker_while_busy", res)
    assert s is not None and s.src == "DL1AAA", res
    assert all(x.src == "DL1AAA" for x in cap.streams), res
    assert abs(len(s.frames) - 200) <= 10, res


@pytest.mark.needs_ambe
def test_nxdn_parallel_talkers_two_modules():
    """Two NXDN talkers at the same time on A and D (different modules) must both be
    relayed to their module's listeners."""
    ta, td = nxdn("DL1AAA", module="A", hdr_style="urfd"), nxdn("DL1CCC", module="D", hdr_style="urfd")
    ra, rd = ysf("DL1BBB"), ysf("DL1DDD")
    with Linked(ta, td, ra, rd):
        ysf_select(rd, module="D")
        ra.start_capture()
        rd.start_capture()
        th = threading.Thread(target=ta.send_pcm, args=(fixture(4.0),))
        th.start()
        time.sleep(0.3)
        td.send_pcm(fixture(4.0))
        th.join()
        for r in (ra, rd):
            r.wait_quiet(1.5, timeout=10)
        ca, cd = ra.stop_capture(), rd.stop_capture()
    res = {"A": ca.summary(), "D": cd.summary()}
    fa = sum(len(s.frames) for s in ca.streams)
    fd = sum(len(s.frames) for s in cd.streams)
    res.update(frames_A=fa, frames_D=fd)
    save("nxdn_parallel_talkers", res)
    assert fa >= 180 and fd >= 180, res


@pytest.mark.parametrize("hdr_style", ["urfd", "mmdvm"])
@pytest.mark.needs_ambe
def test_nxdn_second_talker_while_busy(hdr_style):
    """While an NXDN talker holds D, a second NXDN talker on D must not disturb it."""
    a, b = nxdn("DL1AAA", module="D", hdr_style=hdr_style), nxdn("DL1CCC", module="D", hdr_style=hdr_style)
    rx = nxdn("DL1BBB", module="D")
    with Linked(a, b, rx):
        rx.start_capture()
        frames = audio.encode("dmr", fixture(4.0))
        ta = threading.Thread(target=a.send_frames, args=(frames,))
        ta.start()
        time.sleep(1.0)
        b.send_pcm(fixture(1.5))
        ta.join()
        rx.wait_quiet(1.5, timeout=10)
        cap = rx.stop_capture()
    s = longest(cap)
    res = {"streams": cap.summary(), "bits": compare49(frames, s.frames) if s else None}
    save(f"nxdn_second_talker_while_busy_{hdr_style}", res)
    assert s is not None and s.meta.get("src_id") == 10001, res
    assert res["bits"]["identical"] >= len(frames) - 4, res


@pytest.mark.needs_ambe
def test_nxdn_terminator_src_id():
    """The TX_REL sent to NXDN listeners carries the same source id as the call."""
    tx, rx = ysf("DL1AAA", dgid=13), nxdn("DL1BBB", module="D")
    with Linked(tx, rx):
        rx.start_capture()
        tx.send_pcm(fixture(1.0))
        rx.wait_quiet(1.0, timeout=8)
        cap = rx.stop_capture()
    s = longest(cap)
    save("nxdn_terminator_src_id", {"streams": cap.summary()})
    assert s is not None and s.ended, cap.summary()
    assert s.meta.get("term_src_id") == s.meta.get("src_id") == 10001, s.meta


@pytest.mark.needs_ambe
def test_ysf_fich_fn_within_ft():
    """Outgoing VD2 frames: FN must not exceed FT (frame total of the DCH cycle)."""
    tx, rx = nxdn("DL1AAA", module="D", hdr_style="urfd"), ysf("DL1BBB")
    with Linked(tx, rx):
        ysf_select(rx, module="D")
        rx.start_capture()
        tx.send_pcm(fixture(2.0))
        rx.wait_quiet(1.0, timeout=8)
        rx.stop_capture()
    comm = [(fn, ft) for fi, fn, ft, dg, ok in rx.rx_fich if fi == 1]
    save("ysf_fich_fn_within_ft", {"fn_ft": comm[:20]})
    assert comm and all(fn <= ft for fn, ft in comm), comm[:20]


# -- the data channel of a DN talker (radio id, GPS) reaches the YSF listeners as sent -----------

# a position as a Yaesu radio sends it (see test_ysf_vw.py)
GPS_DT1 = bytes.fromhex("1b22625f355438555155")
GPS_DT2 = bytes.fromhex("30782d626c201c2003bc")


def ysf_dn_capture(tx, rx, **send_kw):
    """tx sends 2 s on D (DG-ID 13), rx listens on D: rx's longest stream."""
    with Linked(tx, rx):
        ysf_select(rx, module="D")
        rx.start_capture()
        tx.send_frames(audio.encode("dmr", fixture(2.0)), dgid=DGID["D"], **send_kw)
        rx.wait_quiet(1.0, timeout=8)
        cap = rx.stop_capture()
    return longest(cap)


@pytest.mark.needs_ambe
def test_ysf_dn_radio_id_and_gps_passed():
    """Rem3/4 (radio id) and DT1/DT2 (GPS) go out as the talker's radio sent them."""
    s = ysf_dn_capture(ysf("DL1AAA"), ysf("DL1BBB"),
                       dch={5: b"     Ab1Cd", 6: GPS_DT1, 7: GPS_DT2})
    save("ysf_dn_radio_id_and_gps", {"meta": s.meta})
    dch = s.meta.get("dch", {})
    assert dch.get("5") == "     Ab1Cd", dch
    assert dch.get("6") == GPS_DT1.decode("latin-1"), dch
    assert dch.get("7") == GPS_DT2.decode("latin-1"), dch
    assert s.meta.get("ft") == 7, s.meta


@pytest.mark.needs_ambe
def test_ysf_dn_ft6_kept():
    """A radio with a DCH cycle of 7 frames (FT 6): the listeners get FT 6, FN within it."""
    tx, rx = ysf("DL1AAA"), ysf("DL1BBB")
    s = ysf_dn_capture(tx, rx, ft=6)
    comm = [(fn, ft) for fi, fn, ft, dg, ok in rx.rx_fich if fi == 1]
    save("ysf_dn_ft6_kept", {"fn_ft": comm[:20]})
    assert comm and all(ft == 6 and fn <= 6 for fn, ft in comm), comm[:20]
    assert s.ended, s.meta


@pytest.mark.needs_ambe
def test_ysf_fill_values_for_other_sources():
    """A talker from another mode has no YSF data channel: the fill radio id as before."""
    tx, rx = nxdn("DL1AAA", module="D", hdr_style="urfd"), ysf("DL1BBB")
    with Linked(tx, rx):
        ysf_select(rx, module="D")
        rx.start_capture()
        tx.send_pcm(fixture(2.0))
        rx.wait_quiet(1.0, timeout=8)
        cap = rx.stop_capture()
    s = longest(cap)
    save("ysf_fill_values_for_other_sources", {"meta": s.meta})
    assert s.meta.get("dch", {}).get("5") == "     G0gBJ", s.meta


# -- [Modules] MaxTxT = 3 on urfd-a: a transmission on T is cut after 3 s ------------------------

def maxtx_send(seconds, again_after=None, module="T"):
    """DL1AAA sends `seconds` on module, DL1BBB listens there (with again_after: a 1 s
    transmission that many seconds after the first): the capture and the new log lines."""
    tx, rx = ysf("DL1AAA"), ysf("DL1BBB")
    with Linked(tx, rx):
        ysf_select(rx, module=module)
        mark = log_lines()
        rx.start_capture()
        tx.send_frames(audio.encode("dmr", fixture(seconds)), dgid=DGID[module])
        if again_after is not None:
            time.sleep(again_after)
            tx.send_frames(audio.encode("dmr", fixture(1.0)), dgid=DGID[module])
        rx.wait_quiet(1.5, timeout=seconds + 10)
        cap = rx.stop_capture()
        new = log_since(mark)
    return cap, new


@pytest.mark.needs_ambe
def test_maxtx_cut():
    """6 s on T: the listener gets 3 s and an end, the log says so once."""
    cap, new = maxtx_send(6.0)
    s = longest(cap)
    cut = [l for l in new if "cut after 3 s (MaxTx)" in l]
    save("maxtx_cut", {"summary": cap.summary(), "log": new[-20:]})
    assert s and s.ended, cap.summary()
    assert len(s.frames) <= 3.6 * 50, len(s.frames)    # 50 AMBE frames a second
    assert len(cut) == 1 and "DL1AAA" in cut[0] and "module T" in cut[0], new


@pytest.mark.needs_ambe
def test_maxtx_cut_stays_cut():
    """The rest of the 6 s opens no second stream, and the log gets no line per packet."""
    cap, new = maxtx_send(6.0)
    save("maxtx_cut_stays_cut", {"summary": cap.summary(), "log": new[-20:]})
    assert len(cap.streams) == 1, cap.summary()
    assert len([l for l in new if "DL1AAA" in l]) <= 3, new


@pytest.mark.needs_ambe
def test_maxtx_cut_then_new_tx():
    """Released PTT (2 s quiet) after the cut: the next transmission gets through."""
    cap, new = maxtx_send(6.0, again_after=2.0)
    save("maxtx_cut_then_new_tx", {"summary": cap.summary()})
    assert len(cap.streams) == 2, cap.summary()
    assert len(cap.streams[1].frames) >= 0.8 * 50, cap.summary()


@pytest.mark.needs_ambe
def test_maxtx_off_elsewhere():
    """No MaxTx on D: 6 s arrive whole."""
    cap, new = maxtx_send(6.0, module="D")
    s = longest(cap)
    save("maxtx_off_elsewhere", {"summary": cap.summary()})
    assert s and len(s.frames) >= 5.5 * 50, cap.summary()
    assert not [l for l in new if "(MaxTx)" in l], new


@pytest.mark.needs_ambe
def test_ysf_late_entry():
    """Voice without a header (late entry / lost header): urfd builds the header from the
    callsign fields of the voice packet."""
    tx, rx = ysf("DL1AAA", dgid=13), ysf("DL1BBB")
    with Linked(tx, rx):
        ysf_select(rx, module="D")
        res, caps, _ = run_audio("ysf_late_entry", tx, [rx], fixture(3.0), PESQ_FLOOR_EXACT,
                                 send_kw={"header": False})
    e = res["rx"][0]
    assert_audio(e, 2.66)     # 2.75 measured on the first 3 s of en_male
    s = longest(caps[0])
    assert s.src == "DL1AAA", s.meta


# ================================================================== a source without an NXDN ID

def test_usrp_not_sent_to_nxdn():
    """USRP (AllStar, callsign ALLSTAR, in no ID database) on A, no FallbackNxdnId: the stream
    does not go to NXDN: a talker registered in no ID database gets no NXDN access."""
    from clients.usrp import USRPClient
    u = USRPClient(HOST, module="A")
    n = nxdn("DL1BBB")
    pcm = fixture(3)
    with Linked(u, n):
        time.sleep(1.0)
        n.start_capture()
        u.send_pcm(pcm)
        n.wait_quiet(1.5, timeout=10)
        cap = n.stop_capture()
    save("test_usrp_not_sent_to_nxdn", {"rx": f"nxdn:{n.callsign}", "streams": cap.summary()})
    assert not cap.streams, cap.summary()


@pytest.mark.slow
@pytest.mark.needs_ambe
def test_last_heard_kept_per_module():
    """41 calls on T after one on D: T keeps its newest 40 ([Dashboard] LastHeard), D's
    call stays in the list (each module keeps its own)."""
    tx = ysf("DL1AAA")
    frames = audio.encode("dmr", fixture(0.3))
    calls = ["DL2" + chr(65 + i // 26) + chr(65 + i % 26) + "X" for i in range(41)]
    with Linked(tx):
        tx.send_frames(frames, src="DL2OLD", dgid=DGID["D"])
        time.sleep(0.5)
        for c in calls:
            tx.send_frames(frames, src=c, dgid=DGID["T"])
            time.sleep(0.3)
        time.sleep(1.0)
        heard = last_heard_list(HOST)
    on_t = [e["callsign"].strip() for e in heard if e.get("on_module") == "T"]
    save("last_heard_per_module", {"T": on_t, "all": len(heard)})
    assert len(on_t) == 40, on_t
    assert calls[0] not in on_t and calls[-1] in on_t, on_t
    assert any(e["callsign"].strip() == "DL2OLD" and e.get("on_module") == "D" for e in heard), heard

