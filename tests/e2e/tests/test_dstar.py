"""D-Star e2e tests against urfd-a: DExtra, DPlus, DCS.

Module S: not transcoded, D-Star only -> the AMBE must arrive bit-exact.
Module A: transcoded -> D-Star in, D-Star out (the transcoder is in the loop).
Module Z: transcoded echo.

PESQ floors: the D-Star codec's own loopback (vocoder enc+dec) gives 3.06 on en_male.
A bit-exact path decodes to exactly that, so on S the floor is 3.0 (margin for the
alignment of a shifted start); on A and Z (tcd in the path, nothing should be
re-encoded for a D-Star -> D-Star route) the floor is 2.8.
"""
import json
import os
import threading
import time

import numpy as np
import pytest

import audio
import floors
from base import Admin, ConnectError
import clients.dstar as dstar_frames
from clients.dstar import DExtraClient, DPlusClient, DCSClient, PROTOCOLS, crc_ccitt
from clients.dmr import MMDVMClient

HOST = os.environ.get("URFD_A", "172.30.0.10")
OUT = "/e2e/out/results/dstar"
PROTOS = ["dextra", "dplus", "dcs"]
CALLS = ["DL1AAA", "DL1BBB", "DL1CCC", "DL1DDD", "DL1EEE", "DL1FFF"]
GWMODS = "BCDEFG"
TEXT = "E2E DSTAR SLOWDATA 1"
SUFFIX = "E2E1"
# the codec plugin's floors (lib/floors.py)
PESQ_FLOOR_EXACT = floors.get("dstar_exact")
PESQ_FLOOR_TC = floors.get("dstar_tc")


def save(test, data, pcm=None):
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, test + ".json"), "w") as f:
        json.dump(data, f, indent=1, default=lambda o: o.item() if hasattr(o, "item") else str(o))
    if pcm is not None and len(pcm):
        audio.save_wav(os.path.join(OUT, test + ".wav"), pcm)


_n = [0]


def mk(proto, module="S", **kw):
    i = _n[0] % len(CALLS)
    _n[0] += 1
    kw.setdefault("callsign", CALLS[i])
    kw.setdefault("gw_module", GWMODS[i])
    return PROTOCOLS[proto](HOST, module=module, **kw)


class Linked:
    """Link a set of clients, unlink them at the end."""

    def __init__(self, *clients):
        self.c = clients

    def __enter__(self):
        for c in self.c:
            c.connect()
        return self.c

    def __exit__(self, *a):
        for c in self.c:
            try:
                c.disconnect(wait=0.5)
            except Exception:
                pass
        time.sleep(0.3)


def fixture(seconds=None, name="en_male"):
    p = audio.load_fixture(name)
    if seconds:
        p = p[: int(seconds * audio.FS)]
    return p


def longest(cap):
    return max(cap.streams, key=lambda s: len(s.frames)) if cap.streams else None


def compare_frames(sent, got):
    """Bit-exactness of the received AMBE sequence against what was sent."""
    n = min(len(sent), len(got))
    diff = [i for i in range(n) if sent[i] != got[i]]
    return {"sent": len(sent), "received": len(got), "identical": (sent == got),
            "differing": len(diff), "first_diff": diff[:5],
            "first_diff_hex": [(sent[i].hex(), got[i].hex()) for i in diff[:3]]}


# ------------------------------------------------------------------ link / unlink

@pytest.mark.parametrize("proto", PROTOS)
@pytest.mark.needs_ambe
def test_link_unlink(proto):
    c = mk(proto)
    t0 = time.monotonic()
    reply = c.connect()
    res = {"link_reply": reply.hex(), "link_ms": round((time.monotonic() - t0) * 1000, 1)}
    time.sleep(4)
    res["keepalives_rx_4s"] = len(c.ka_rx)
    assert c.ka_rx, "no keepalive from the reflector"
    # after unlink: no more traffic to us
    other = mk("dextra")
    other.connect()
    c.disconnect(wait=1.0, stop=False)
    res["unlink_reply"] = c.unlink_reply.hex() if c.unlink_reply else None
    n_ka = len(c.ka_rx)
    c.start_capture()
    other.send_pcm(fixture(1.0))
    time.sleep(1.0)
    cap = c.stop_capture()
    time.sleep(3.5)
    res["after_unlink_streams"] = len(cap.streams)
    res["after_unlink_keepalives"] = len(c.ka_rx) - n_ka
    other.disconnect()
    c.stop()
    save(f"link_unlink_{proto}", res)
    assert not cap.streams, "voice still arrives after unlink"
    if proto in ("dplus", "dcs"):
        assert c.unlink_reply is not None, "unlink not acknowledged"


def test_dextra_unlink_revised():
    """DExtra 'revised' link (byte 10 = 11): the unlink is answered with DISCONNECTED."""
    c = mk("dextra", revision=11)
    c.connect()
    c.disconnect(wait=1.0)
    save("dextra_unlink_revised", {"unlink_reply": c.unlink_reply})
    assert c.unlink_reply == b"DISCONNECTED"


@pytest.mark.parametrize("proto", ["dextra", "dcs"])
def test_link_unknown_module(proto):
    c = mk(proto, module="Q")
    with pytest.raises(ConnectError) as e:
        c.connect(timeout=2)
    save(f"link_unknown_module_{proto}", {"error": str(e.value), "reply": c.link_reply})
    c.stop()
    assert c.link_reply is not None and b"NAK" in c.link_reply, "expected a NAK"


@pytest.mark.parametrize("proto", PROTOS)
def test_link_invalid_callsign(proto):
    # first three characters all digits -> CCallsign::IsValid() false
    c = mk(proto, callsign="123ABC")
    if proto == "dplus":
        c.login_call = "123ABC"
    with pytest.raises(ConnectError) as e:
        c.connect(timeout=2)
    res = {"error": str(e.value), "reply": c.link_reply}
    save(f"link_invalid_callsign_{proto}", res)
    c.stop()


@pytest.mark.parametrize("proto", PROTOS)
def test_link_blacklisted(proto):
    """DL1RRR is in this stack's urfd.blacklist."""
    c = mk(proto, callsign="DL1RRR")
    with pytest.raises(ConnectError) as e:
        c.connect(timeout=2)
    save(f"link_blacklisted_{proto}", {"error": str(e.value), "reply": c.link_reply})
    c.stop()
    assert c.link_reply is not None, "a blacklisted node should get a NAK/BUSY, not silence"


@pytest.mark.needs_ambe
def test_transmit_blacklisted_my():
    """A linked gateway relays a blacklisted MY callsign: the reflector must mute it."""
    tx, rx = mk("dextra"), mk("dcs")
    with Linked(tx, rx):
        rx.start_capture()
        tx.send_pcm(fixture(1.5), my="DL1RRR")
        time.sleep(1.0)
        cap = rx.stop_capture()
    save("transmit_blacklisted_my", {"streams": cap.summary()})
    assert not cap.streams


@pytest.mark.needs_ambe
def test_dplus_unknown_module():
    """DPlus has no module in the login; a header for a non-existing module opens nothing."""
    tx, rx = mk("dplus", module="Q"), mk("dcs")
    with Linked(tx, rx):
        rx.start_capture()
        tx.send_pcm(fixture(1.0))
        time.sleep(1.0)
        cap = rx.stop_capture()
    save("dplus_unknown_module", {"streams": cap.summary()})
    assert not cap.streams


# ------------------------------------------------------------------ keepalive

@pytest.mark.slow
@pytest.mark.needs_ambe
def test_keepalive_idle_70s():
    cs = [mk(p) for p in PROTOS]
    res = {}
    with Linked(*cs):
        time.sleep(70)
        for c in cs:
            res[c.name] = {"keepalives_rx": len(c.ka_rx), "ka_interval_s": c.ka_interval(),
                           "peer_disconnect": c.peer_disconnect.hex() if c.peer_disconnect else None}
        # still linked: a transmission reaches all others
        for c in cs[1:]:
            c.start_capture()
        cs[0].send_pcm(fixture(1.5))
        time.sleep(1.0)
        for c in cs[1:]:
            cap = c.stop_capture()
            res[c.name]["after_idle_frames"] = len(longest(cap).frames) if cap.streams else 0
    save("keepalive_idle_70s", res)
    for c in cs:
        assert res[c.name]["peer_disconnect"] is None, f"{c.name} was dropped"
    for c in cs[1:]:
        assert res[c.name]["after_idle_frames"] > 50


# ------------------------------------------------------------------ transmission matrix

def run_matrix(src, module, test):
    """src transmits, one receiver per D-Star protocol (a 2nd client for the same protocol)."""
    tx = mk(src, module=module)
    rxs = [mk(p, module=module) for p in PROTOS]
    pcm = fixture()
    res = {"src": src, "module": module, "rx": {}}
    with Linked(tx, *rxs):
        for r in rxs:
            r.start_capture()
        sent = tx.send_pcm(pcm, text=TEXT, suffix=SUFFIX)
        for r in rxs:
            r.wait_quiet(quiet=1.5, timeout=10)
        caps = [r.stop_capture() for r in rxs]
    res["sent"] = {"sid": sent["sid"], "frames": len(sent["frames"]), "header": sent["header"]}
    ok = True
    for r, cap in zip(rxs, caps):
        st = longest(cap)
        d = {"streams": cap.summary()}
        if st is None:
            d["error"] = "nothing received"
            res["rx"][r.name] = d
            ok = False
            continue
        dec = audio.decode("dstar", st.frames)
        q = audio.quality(pcm, dec, f"{src}->{r.name} {module}")
        d["quality"] = q
        d["bitexact"] = compare_frames(sent["frames"], st.frames)
        d["slow_bitexact"] = (getattr(st, "slow", None) == sent["slow"])
        hdr = st.meta.get("header", {})
        d["checks"] = {
            "src": st.src == tx.callsign,
            "suffix": hdr.get("suffix") == SUFFIX,
            "text": st.meta.get("text") == TEXT,
            "ended": st.ended,
            "crc_ok": hdr.get("crc_ok"),
            "slow_header_crc_ok": (st.meta.get("slow_header") or {}).get("crc_ok"),
        }
        res["rx"][r.name] = d
        audio.save_wav(os.path.join(OUT, f"{test}_{r.name}.wav"), dec)
    save(test, res)
    return res


def check_matrix(res, exact):
    errors = []
    for name, d in res["rx"].items():
        if "error" in d:
            errors.append(f"{name}: {d['error']}")
            continue
        q, c = d["quality"], d["checks"]
        if not q.get("ok") or q["coverage"] < 0.9:
            errors.append(f"{name}: coverage {q.get('coverage')}")
        floor = PESQ_FLOOR_EXACT if exact else PESQ_FLOOR_TC
        if (q.get("pesq") or 0) < floor:
            errors.append(f"{name}: pesq {q.get('pesq')} < {floor}")
        for k in ("src", "suffix", "text", "ended"):
            if not c[k]:
                errors.append(f"{name}: check {k} failed")
        if exact and not d["bitexact"]["identical"]:
            errors.append(f"{name}: AMBE not bit-exact {d['bitexact']}")
    return errors


@pytest.mark.parametrize("src", PROTOS)
@pytest.mark.needs_ambe
def test_matrix_S_passthrough(src):
    res = run_matrix(src, "S", f"matrix_S_{src}")
    errors = check_matrix(res, exact=True)
    assert not errors, errors


@pytest.mark.parametrize("src", PROTOS)
@pytest.mark.needs_ambe
def test_matrix_A_transcoded(src):
    res = run_matrix(src, "A", f"matrix_A_{src}")
    errors = check_matrix(res, exact=False)
    assert not errors, errors


# ------------------------------------------------------------------ echo

@pytest.mark.parametrize("proto", PROTOS)
@pytest.mark.needs_ambe
def test_echo_Z(proto):
    c = mk(proto, module="Z")
    pcm = fixture(5.0)
    with Linked(c):
        c.start_capture()
        sent = c.send_pcm(pcm, text=TEXT)
        t_end = time.monotonic()
        # playback after 3 s silence, then 5 s of audio
        deadline = t_end + 15
        while time.monotonic() < deadline:
            time.sleep(0.2)
            with c.lock:
                done = any(len(s.frames) > 100 for s in c.streams)
            if done:
                break
        c.wait_quiet(quiet=1.5, timeout=5)
        cap = c.stop_capture()
    st = longest(cap)
    res = {"streams": cap.summary()}
    assert st is not None and st.frames, "no echo"
    dec = audio.decode("dstar", st.frames)
    res["quality"] = audio.quality(pcm, dec, f"echo {proto}")
    res["playback_delay_s"] = round(st.t_start - t_end, 2)
    res["bitexact"] = compare_frames(sent["frames"], st.frames)
    res["header"] = st.meta.get("header")
    save(f"echo_Z_{proto}", res, dec)
    q = res["quality"]
    assert q["coverage"] > 0.9 and (q["pesq"] or 0) >= PESQ_FLOOR_TC, q
    assert st.src == "ECHO"


# ------------------------------------------------------------------ stream end handling

@pytest.mark.parametrize("src", PROTOS)
@pytest.mark.needs_ambe
def test_lost_end_frame(src):
    """No end frame: the reflector must close the stream by timeout so the module is free."""
    rx_proto = "dcs" if src != "dcs" else "dextra"
    tx, tx2, rx = mk(src), mk("dextra"), mk(rx_proto)
    res = {}
    with Linked(tx, tx2, rx):
        rx.start_capture()
        tx.send_pcm(fixture(2.0), lose_end=True)
        t_lost = time.monotonic()
        time.sleep(3.0)
        sent2 = tx2.send_pcm(fixture(2.0))
        rx.wait_quiet(quiet=1.5, timeout=10)
        cap = rx.stop_capture()
    res["streams"] = cap.summary()
    res["first_stream_ended_by_end_frame"] = cap.streams[0].ended if cap.streams else None
    second = [s for s in cap.streams if s.src == tx2.callsign]
    res["second_stream_frames"] = len(second[0].frames) if second else 0
    res["second_sent"] = len(sent2["frames"])
    save(f"lost_end_{src}", res)
    assert cap.streams and cap.streams[0].src == tx.callsign
    assert second and len(second[0].frames) >= len(sent2["frames"]) - 2, \
        "module not freed 3 s after a lost end frame"


@pytest.mark.slow
@pytest.mark.needs_ambe
def test_reply_turnaround():
    """How soon after the previous transmission can the next talker get through?
    DExtra/DPlus send the header once, so a header that is rejected loses the whole
    transmission. Measured with and without the end frame of the first one."""
    res = {"with_end_frame": {}, "lost_end_frame": {}}
    for lose in (False, True):
        for delay in (0.3, 1.0, 1.5, 2.0):
            tx, tx2, rx = mk("dextra"), mk("dplus"), mk("dcs")
            with Linked(tx, tx2, rx):
                rx.start_capture()
                tx.send_pcm(fixture(1.0), lose_end=lose)
                time.sleep(delay)
                tx2.send_pcm(fixture(1.0))
                rx.wait_quiet(quiet=1.5, timeout=8)
                cap = rx.stop_capture()
            second = [s for s in cap.streams if s.src == tx2.callsign]
            res["lost_end_frame" if lose else "with_end_frame"][str(delay)] = len(second[0].frames) if second else 0
    save("reply_turnaround", res)
    assert res["lost_end_frame"]["2.0"] > 40
    assert res["with_end_frame"]["0.3"] > 40, "a reply 0.3 s after an end frame is lost: the end frame does not free the module"


# ------------------------------------------------------------------ late entry

@pytest.mark.parametrize("src", ["dextra", "dplus"])
@pytest.mark.needs_ambe
def test_headerless_late_entry(src):
    """Voice without a header: orphaned. A header repeated mid-stream (frame 42) opens the stream late."""
    tx, rx = mk(src), mk("dcs")
    res = {}
    with Linked(tx, rx):
        rx.start_capture()
        tx.send_pcm(fixture(1.5), no_header=True)
        rx.wait_quiet(quiet=1.0, timeout=5)
        cap1 = rx.stop_capture()
        time.sleep(2.0)
        rx.start_capture()
        sent = tx.send_pcm(fixture(3.0), no_header=True, header_at=(42,), text=TEXT)
        rx.wait_quiet(quiet=1.5, timeout=8)
        cap2 = rx.stop_capture()
    res["no_header_streams"] = cap1.summary()
    res["late_header_streams"] = cap2.summary()
    st = longest(cap2)
    if st:
        res["late_frames"] = len(st.frames)
        res["late_bitexact_tail"] = st.frames == sent["frames"][42:]
    save(f"headerless_late_entry_{src}", res)
    assert not cap1.streams, "voice without a header was forwarded"
    assert st is not None and len(st.frames) >= len(sent["frames"]) - 42 - 2


@pytest.mark.needs_ambe
def test_dcs_late_entry_mid_superframe():
    """DCS carries the header in every packet: a stream that starts at packet id 7 opens."""
    tx, rx = mk("dcs"), mk("dextra")
    with Linked(tx, rx):
        rx.start_capture()
        sent = tx.send_pcm(fixture(2.0), first_seq=7, text=TEXT)
        rx.wait_quiet(quiet=1.5, timeout=8)
        cap = rx.stop_capture()
    st = longest(cap)
    save("dcs_late_entry_mid_superframe", {"streams": cap.summary()})
    assert st is not None and st.frames == sent["frames"]
    assert st.seqs[0] == 7


@pytest.mark.parametrize("rx_proto", PROTOS)
@pytest.mark.needs_ambe
def test_receiver_links_mid_stream(rx_proto):
    """A receiver links while a stream runs: DPlus repeats the header every 21 frames,
    DCS has it in every packet, DExtra only sends it at the start."""
    tx = mk("dextra")
    rx = mk(rx_proto)
    pcm = fixture(4.0)
    with Linked(tx):
        th = threading.Thread(target=tx.send_pcm, args=(pcm,), kwargs={"text": TEXT})
        th.start()
        time.sleep(1.0)
        rx.connect()
        rx.start_capture()
        th.join()
        rx.wait_quiet(quiet=1.5, timeout=8)
        cap = rx.stop_capture()
        rx.disconnect()
    st = longest(cap)
    res = {"streams": cap.summary(), "frames": len(st.frames) if st else 0,
           "header_at_start": bool(st and not st.meta.get("no_header")),
           "header_after_frames": (0 if st and not st.meta.get("no_header") else
                                   (st.meta.get("header_after_frames") if st else None))}
    save(f"receiver_links_mid_stream_{rx_proto}", res)
    assert st is not None and len(st.frames) > 100


# ------------------------------------------------------------------ second talker

@pytest.mark.parametrize("pair", [("dcs", "dplus"), ("dplus", "dcs"), ("dextra", "dcs"), ("dcs", "dcs")])
@pytest.mark.needs_ambe
def test_second_talker(pair):
    """Talker 1 holds module S (3 s), talker 2 starts 1 s later and talks 5 s.
    Expected: talker 2 is rejected while 1 is on air. Observed for DCS: every
    packet carries the header, so talker 2 takes over once 1 has ended."""
    p1, p2 = pair
    t1, t2, rx = mk(p1), mk(p2), mk("dextra")
    res = {"talker1": p1, "talker2": p2}
    with Linked(t1, t2, rx):
        rx.start_capture()
        t2.start_capture()
        th = threading.Thread(target=t1.send_pcm, args=(fixture(3.0),))
        th.start()
        time.sleep(1.0)
        s2 = t2.send_pcm(fixture(5.0, "de_female"))
        th.join()
        rx.wait_quiet(quiet=1.5, timeout=8)
        cap = rx.stop_capture()
        cap2 = t2.stop_capture()
    res["rx_streams"] = cap.summary()
    res["talker2_heard"] = cap2.summary()
    by = {}
    for s in cap.streams:
        by.setdefault(s.src, 0)
        by[s.src] += len(s.frames)
    res["frames_by_src"] = by
    res["talker2_sent"] = len(s2["frames"])
    save(f"second_talker_{p1}_{p2}", res)
    assert by.get(t1.callsign, 0) >= 145, "talker 1 was cut"


@pytest.mark.needs_ambe
def test_dplus_receives_all_modules():
    """urfd sends the streams of every module to every DPlus client (the gateway has to
    filter by RPT2). Count what a DPlus client linked for S gets from a stream on A."""
    rx = mk("dplus", module="S", filter_module=False)
    tx_s = mk("dplus", module="S")
    tx_a = mk("dextra", module="A")
    res = {}
    with Linked(rx, tx_s, tx_a):
        rx.start_capture()
        tx_a.send_pcm(fixture(1.5))          # rx has not transmitted yet: module unknown
        time.sleep(2.0)
        rx.send_pcm(fixture(1.0))            # now urfd knows rx is on S
        time.sleep(2.0)
        tx_a.send_pcm(fixture(1.5))
        time.sleep(2.0)
        cap = rx.stop_capture()
    res["streams"] = [(s.dst, len(s.frames), s.meta.get("rpt2_seen")) for s in cap.streams]
    res["length_byte_mismatch_end_frames"] = getattr(rx, "length_mismatch", 0)
    save("dplus_receives_all_modules", res)
    # by design, as xlxd and REF reflectors (dstar F5): every module goes to every DPlus
    # client, the gateway filters by RPT2 -- so RPT2 has to name the module of the stream
    foreign = [s for s in cap.streams if s.dst[7:8] != "S"]
    assert all(s.dst[7:8] == "A" for s in foreign), f"streams of A without RPT2 module A: {res['streams']}"


# ------------------------------------------------------------------ source suffix (urfd 4.33.0)

# the suffix of MY a D-Star receiver sees for a stream from each source; "" for a
# D-Star caller without one (it keeps its own, see the matrix tests)
SOURCE_SUFFIX = {"mmdvm": "DMR", "dmrplus": "DMR", "ysf": "YSF", "nxdn": "NXDN", "p25": "P25",
                 "m17": "M17", "usrp": "USRP", "svx": "SVX", "dextra": ""}


@pytest.mark.parametrize("src", sorted(SOURCE_SUFFIX))
@pytest.mark.needs_ambe
def test_source_suffix(src):
    """A stream from another mode carries its source as the suffix of MY, in the header
    and in the header copy of the slow data."""
    import matrix
    factories = matrix.make_clients("A")
    if src not in factories:
        pytest.skip(f"no {src} client here")
    tx = factories[src]()
    rx = DCSClient(HOST, callsign="DL1KKK", module="A")
    with Linked(tx, rx):
        time.sleep(2)
        rx.start_capture()
        if src == "dextra":
            tx.send_pcm(fixture(2), suffix="")
        else:
            tx.send_pcm(fixture(2))
        rx.wait_quiet(quiet=1.5, timeout=10)
        st = longest(rx.stop_capture())
    assert st is not None, "nothing received"
    hdr = st.meta.get("header", {})
    slow = st.meta.get("slow_header") or {}
    res = {"src": src, "suffix": hdr.get("suffix"), "slow_suffix": slow.get("suffix"),
           "text": st.meta.get("text")}
    save(f"source_suffix_{src}", res)
    want = SOURCE_SUFFIX[src]
    assert (hdr.get("suffix") or "").strip() == want, res
    if slow:   # transcoded streams carry a header copy in the slow data
        assert (slow.get("suffix") or "").strip() == want, res


@pytest.mark.parametrize("src", ["dextra", "dcs"])
@pytest.mark.needs_ambe
def test_end_pattern_frame_transcodes_as_silence(src, monkeypatch):
    """Gateways send the last frame of a transmission with the D-Star end pattern in place of
    its voice bytes: ircDDBGateway 55 55 55 55 C8 7A 00 00 00, MMDVMHost nine times 55 with
    55 C8 7A in the slow data. It is no voice: on a transcoded module the DMR side gets the
    frame the silence frame gives, not a decode of the pattern (a short noise at the end of
    such a transmission, tcd before 0.23.6). 182 voice frames, so that the end frame is the
    third of a DMR burst and is sent."""
    ref = np.concatenate([audio.load_fixture("en_male")[: 8000 * 3], np.zeros(160 * 32, dtype=np.int16)])
    tx = mk(src, module="A")
    rx = MMDVMClient(HOST, dmrid=1234004, callsign="DL1DDD", password="secret", module="A", tg=9001,
                     autolink=False, send_options="TS2=9001")
    last, counts, tail_db = {}, {}, {}
    with Linked(tx):
        rx.connect()
        try:
            time.sleep(3)
            for name, ambe, slow in (("silence", "9e8d3288261a3f61e8", "555555"),
                                     ("pattern", "55555555c87a000000", "000000"),
                                     ("sync", "555555555555555555", "55c87a")):
                monkeypatch.setattr(dstar_frames, "NULL_AMBE", bytes.fromhex(ambe))
                monkeypatch.setattr(dstar_frames, "END_PATTERN", bytes.fromhex(slow) + dstar_frames.END_PATTERN[3:])
                rx.start_capture()
                tx.send_pcm(ref)
                rx.wait_quiet(1.0, timeout=10)
                time.sleep(1.5)
                cap = rx.stop_capture()
                s_ = max(cap.streams, key=lambda x: len(x.frames))
                pcm = audio.decode("dmr", s_.frames).astype(float)
                counts[name] = len(s_.frames)
                last[name] = s_.frames[-1].hex()
                tail_db[name] = round(float(10 * np.log10((pcm[-160:] ** 2).mean() + 1)), 1)
                time.sleep(2)
        finally:
            rx.disconnect()
    save(f"end_pattern_{src}", {"frames": counts, "last_frame": last, "last_frame_db": tail_db})
    assert counts["silence"] == counts["pattern"] == counts["sync"] == 183, counts
    assert last["pattern"] == last["silence"] and last["sync"] == last["silence"], last
    assert tail_db["pattern"] < 10.0 and tail_db["sync"] < 10.0, tail_db


# ---------------------------------------------------------------- admin access lists

def _entries(admin, lst):
    r = admin.cmd(lst + "_list")
    assert r and r.get("status") == "ok", r
    return {e["callsign"]: e["note"] for e in r["entries"]}


def _may_link(callsign):
    c = mk("dextra", callsign=callsign)
    try:
        c.connect(timeout=2)
    except ConnectError:
        return False
    finally:
        try:
            c.disconnect(wait=0.5)
        except Exception:
            pass
        c.stop()
    return True


def test_admin_blacklist_add_remove():
    """blacklist_add writes urfd.blacklist and counts at once; blacklist_remove lifts it."""
    admin = Admin(HOST)
    before = _entries(admin, "blacklist")
    assert "DL1RRR" in before, before
    assert _may_link("DL1QQQ")
    r = admin.cmd("blacklist_add", callsign=" dl1qqq ", note="e2e admin test")
    try:
        assert r.get("status") == "ok", r
        after = _entries(admin, "blacklist")
        assert after.get("DL1QQQ") == "e2e admin test", after
        assert "DL1RRR" in after, "the other entries stay"
        dup = admin.cmd("blacklist_add", callsign="DL1QQQ")
        assert dup.get("status") == "error", dup
        linked = _may_link("DL1QQQ")
    finally:
        rm = admin.cmd("blacklist_remove", callsign="DL1QQQ")
    save("admin_blacklist", {"add": r, "remove": rm, "linked_while_listed": linked})
    assert not linked, "a blacklisted callsign linked"
    assert rm.get("status") == "ok", rm
    assert _entries(admin, "blacklist") == before
    assert admin.cmd("blacklist_remove", callsign="DL1QQQ").get("status") == "error"
    assert _may_link("DL1QQQ")


def test_admin_whitelist_add_remove():
    """The first whitelist entry admits only the listed callsigns, removing it opens the reflector again."""
    admin = Admin(HOST)
    assert _entries(admin, "whitelist") == {}
    r = admin.cmd("whitelist_add", callsign="DL1*")
    try:
        assert r.get("status") == "ok", r
        listed = _may_link("DL1TTT")
        other = _may_link("N2CALL")
    finally:
        rm = admin.cmd("whitelist_remove", callsign="DL1*")
    save("admin_whitelist", {"add": r, "remove": rm, "listed": listed, "other": other})
    assert listed and not other
    assert rm.get("status") == "ok", rm
    assert _entries(admin, "whitelist") == {}
    assert _may_link("N2CALL")


@pytest.mark.parametrize("cs", ["", "*", "DL*1", "D_L1ABC", "DL1\u0000", "DL1ABCDE", "TOOLONGCS", "DL1ABCDE*"])
def test_admin_list_bad_callsign(cs):
    r = Admin(HOST).cmd("blacklist_add", callsign=cs)
    assert r.get("status") == "error", r
