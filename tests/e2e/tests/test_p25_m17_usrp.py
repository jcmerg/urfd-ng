"""P25, M17 and USRP (AllStar) against urfd-a.

Run in the runner:  pytest -x tests/test_p25m17usrp.py -s
Results: /e2e/out/results/p25m17usrp/<test>.json (+ .wav of the received audio).

Module map (config/urfd-a/urfd.ini): A transcoded (P25 autolink, USRP bridge), M not
transcoded (M17 only), Z transcoded echo (3 s of silence, then playback).
P25 has no module selection (always [P25] AutoLinkModule = A), so it cannot reach Z.
There is exactly one USRP endpoint (RUNNER_IP:32000 <-> urfd-a:34000) on module A.
"""
import json
import os
import time

import numpy as np
import pytest

import audio
import floors
from base import ConnectError, last_heard
from clients.dmr import MMDVMClient, DMRPlusClient
from clients.dstar import DExtraClient
from clients.m17 import M17Client, encode_callsign, crc16
from clients.p25 import P25Client
from clients.usrp import USRPClient
from tcdgain import mask_imbe_b2, tcd_mode

A = os.environ.get("URFD_A", "172.30.0.10")
GROUP = "p25m17usrp"
RES = f"/e2e/out/results/{GROUP}"

# PESQ floors, against the codec's own loopback baseline (vocoder enc+dec of the fixture):
# imbe 3.26, c2_3200 3.25. A same-codec pass-through may lose the first frames (P25
# opens the stream with record 0x66, the 5th frame) and is otherwise bit exact, so
# 0.4 below the baseline. A cross-codec path goes PCM -> AGC -> second codec: a tandem
# like dstar->dmr costs about 0.3..0.5, so the floor is 2.4 there.
# (the codec plugin's floors, lib/floors.py)
FLOOR_SAME = {"imbe": floors.get("imbe"), "c2_3200": floors.get("c2_3200")}
FLOOR_CROSS = floors.get("cross")
FLOOR_IMBE_C2 = 1.1


def ref_pcm(seconds=6.0, name="en_male"):
    p = audio.load_fixture(name)
    return p[: int(seconds * audio.FS) // 320 * 320]


def record(test, ref, cap, extra=None, index=None, label=""):
    os.makedirs(RES, exist_ok=True)
    deg = cap.pcm(index) if cap.streams else np.zeros(0, dtype=np.int16)
    q = audio.quality(ref, deg, label or test)
    out = {"test": test, "quality": q, "streams": cap.summary(), "extra": extra or {}}
    with open(os.path.join(RES, test + ".json"), "w") as f:
        json.dump(out, f, indent=1, default=lambda o: o.item() if hasattr(o, "item") else str(o))
    if len(deg):
        audio.save_wav(os.path.join(RES, test + ".wav"), deg)
    print(f"\n[{test}] {json.dumps(q, default=str)}")
    return q


def save(test, data):
    os.makedirs(RES, exist_ok=True)
    with open(os.path.join(RES, test + ".json"), "w") as f:
        json.dump(data, f, indent=1, default=str)
    print(f"\n[{test}] {json.dumps(data, default=str)[:1500]}")


def assert_audio(q, floor):
    assert q.get("ok"), q
    assert q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q


def match_frames(sent, received, key=None):
    """Fraction of received frames that equal a sent frame at one common offset
    (compared as key(frame) when given)."""
    if not received:
        return 0.0, None
    if key:
        sent, received = [key(f) for f in sent], [key(f) for f in received]
    best, best_off = 0, None
    for off in range(-20, 21):      # received[j] == sent[j + off]
        n = sum(1 for j, f in enumerate(received) if 0 <= j + off < len(sent) and sent[j + off] == f)
        if n > best:
            best, best_off = n, off
    return best / len(received), best_off


def settle(t=0.5):
    time.sleep(t)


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


# ====================================================================== P25

def test_p25_poll_and_unlink(clients):
    a = clients(P25Client, A, callsign="DL1AAA", src_id=1234001)
    b = clients(P25Client, A, callsign="DL1BBB", src_id=1234002)
    a.connect()
    b.connect()
    assert a.polls_answered >= 1
    settle()
    # linked: b hears a
    b.start_capture()
    a.send_pcm(ref_pcm(1.5))
    b.wait_quiet(1.0, timeout=6)
    linked_frames = sum(len(s.frames) for s in b.stop_capture().streams)
    # unlink b (0xF1), it must not get audio any more
    b.polling = False
    b.send(b"\xF1" + b._cs10())
    settle(1.0)
    b.start_capture()
    rx0 = b.rx_seen
    a.send_pcm(ref_pcm(1.5))
    settle(2.0)
    after_unlink = b.rx_seen - rx0
    b.stop_capture()
    save("test_p25_poll_and_unlink", {"frames_while_linked": linked_frames, "packets_after_unlink": after_unlink})
    assert linked_frames > 50
    assert after_unlink == 0


def test_p25_invalid_callsign(clients):
    """Poll with a callsign urfd's CCallsign::IsValid() refuses: no answer, no link."""
    bad = clients(P25Client, A, callsign="!!", src_id=1234003)
    bad.start()
    bad.poll()
    settle(1.0)
    ok = clients(P25Client, A, callsign="DL1AAA", src_id=1234001)
    ok.connect()
    bad.start_capture()
    rx0 = bad.rx_seen
    ok.send_pcm(ref_pcm(1.0))
    settle(1.5)
    bad.stop_capture()
    save("test_p25_invalid_callsign", {"answered": bad.polls_answered, "rx": bad.rx_seen - rx0})
    assert bad.polls_answered == 0
    assert bad.rx_seen - rx0 == 0


def test_p25_to_p25_module_a(clients):
    a = clients(P25Client, A, callsign="DL1AAA", src_id=1234001, dst_id=9001)
    b = clients(P25Client, A, callsign="DL1BBB", src_id=1234002)
    a.connect()
    b.connect()
    settle()
    ref = ref_pcm(6)
    b.start_capture()
    sent = a.send_pcm(ref)
    t_end = time.monotonic()
    b.wait_quiet(1.0, timeout=10)
    cap = b.stop_capture()
    s = max(cap.streams, key=lambda s: len(s.frames))
    exact, off = match_frames(sent, s.frames)
    q = record("test_p25_to_p25_module_a", ref, cap, {
        "sent_frames": len(sent), "bit_exact_fraction": exact, "frame_offset": off,
        "end_after_s": round(s.t_end - t_end, 2)})
    assert_audio(q, FLOOR_SAME["imbe"])
    assert s.meta.get("src_id") == 1234001, s.meta
    assert len(cap.streams) == 1


def test_p25_end_marker(clients):
    a = clients(P25Client, A, callsign="DL1AAA", src_id=1234001)
    b = clients(P25Client, A, callsign="DL1BBB", src_id=1234002)
    a.connect()
    b.connect()
    settle()
    b.start_capture()
    a.send_pcm(ref_pcm(2))
    t_end = time.monotonic()
    b.wait_quiet(1.0, timeout=6)
    cap = b.stop_capture()
    s = cap.streams[-1]
    save("test_p25_end_marker", {"ended": s.ended, "last_frame_after_end_s": round(s.t_end - t_end, 2),
                                 "streams": cap.summary()})
    assert s.ended


@pytest.mark.parametrize("gain", ["on", "off"])
def test_p25_first_frames(clients, gain):
    """Which frames of the first superframe arrive (urfd opens the stream on record 0x66).
    Module A is transcoded: with P25GainMode = on (tcd's default) tcd puts the
    AGC's gain into b2 and every other bit stays; off: bit exact."""
    a = clients(P25Client, A, callsign="DL1AAA", src_id=1234001)
    b = clients(P25Client, A, callsign="DL1BBB", src_id=1234002)
    a.connect()
    b.connect()
    settle()
    ref = ref_pcm(2)
    frames = audio.encode("imbe", ref)
    with tcd_mode(A, same_p25=(gain == "on")):
        b.start_capture()
        a.send_frames(frames)
        b.wait_quiet(1.0, timeout=6)
        cap = b.stop_capture()
    s = cap.streams[-1]
    exact, off = match_frames(frames, s.frames)
    but_b2, off_b2 = match_frames(frames, s.frames, key=mask_imbe_b2)
    save(f"test_p25_first_frames_{gain}", {"sent": len(frames), "received": len(s.frames), "offset": off,
                                           "bit_exact_fraction": exact, "exact_but_b2_fraction": but_b2})
    if gain == "off":
        assert exact == 1.0
    else:
        assert but_b2 == 1.0
        off = off_b2
    # records 0x62..0x65 come before the stream exists (by design: 0x66 has the source
    # id); the 0x66 frame itself is forwarded (finding P25-2, fixed)
    assert off is not None and off <= 4


def test_p25_lost_end(clients):
    a = clients(P25Client, A, callsign="DL1AAA", src_id=1234001)
    b = clients(P25Client, A, callsign="DL1BBB", src_id=1234002)
    c = clients(P25Client, A, callsign="DL1CCC", src_id=1234003)
    for x in (a, b, c):
        x.connect()
    settle()
    c.start_capture()
    a.send_pcm(ref_pcm(2), end=False)          # no TDU
    settle(2.5)                                 # > STREAM_TIMEOUT 1.6 s
    ref = ref_pcm(3)
    b.send_pcm(ref)
    c.wait_quiet(1.0, timeout=8)
    cap = c.stop_capture()
    srcs = [s.meta.get("src_id") for s in cap.streams]
    q = record("test_p25_lost_end", ref, cap, {"srcs": srcs}, index=len(cap.streams) - 1)
    assert srcs and srcs[-1] == 1234002, cap.summary()
    assert_audio(q, FLOOR_SAME["imbe"])


def test_p25_second_talker_blocked(clients):
    a = clients(P25Client, A, callsign="DL1AAA", src_id=1234001)
    b = clients(P25Client, A, callsign="DL1BBB", src_id=1234002)
    c = clients(P25Client, A, callsign="DL1CCC", src_id=1234003)
    for x in (a, b, c):
        x.connect()
    settle()
    import threading
    c.start_capture()
    ref = ref_pcm(4)
    t = threading.Thread(target=a.send_pcm, args=(ref,))
    t.start()
    time.sleep(1.0)
    b.send_pcm(ref_pcm(2, "de_female"))
    t.join()
    c.wait_quiet(1.0, timeout=8)
    cap = c.stop_capture()
    srcs = [s.meta.get("src_id") for s in cap.streams]
    q = record("test_p25_second_talker_blocked", ref, cap, {"srcs": srcs})
    save("test_p25_second_talker_blocked_srcs", {"srcs": srcs, "streams": cap.summary()})
    # the second talker is blocked, its TDU must not end the first talker's stream (P25-4)
    assert 1234002 not in srcs
    assert_audio(q, FLOOR_SAME["imbe"])


# ====================================================================== M17

def test_m17_link_negative_and_unlink(clients):
    res = {}
    for mod in ("A", "M", "Z"):
        c = clients(M17Client, A, callsign="DL1AAA", module=mod)
        c.connect()
        res[mod] = c.reply
        res[f"disc_{mod}"] = c.disconnect()
    # module that does not exist
    c = clients(M17Client, A, callsign="DL1AAA", module="Q")
    with pytest.raises(ConnectError):
        c.connect(timeout=2)
    res["Q"] = c.reply
    # callsigns mrefd and urfd refuse
    for cs in ("ABCDEF", "123", "WPSD"):
        c = clients(M17Client, A, callsign=cs, module="M")
        try:
            c.connect(timeout=2)
            res[cs] = "ACKN"
        except ConnectError:
            res[cs] = c.reply
    # LSTN takes any callsign-like name (SWL), not 3 letters
    c = clients(M17Client, A, callsign="SWL1234", module="M", listen=True)
    try:
        c.connect(timeout=2)
        res["LSTN SWL1234"] = c.reply
    except ConnectError:
        res["LSTN SWL1234"] = c.reply
    save("test_m17_link_negative_and_unlink", res)
    assert res["A"] == res["M"] == res["Z"] == "ACKN"
    assert res["disc_A"] and res["disc_M"]
    assert res["Q"] == "NACK"
    assert res["ABCDEF"] != "ACKN" and res["123"] != "ACKN"
    assert res["LSTN SWL1234"] == "ACKN"


def test_m17_relink_other_module_replaces(clients):
    """A new CONN from the same node moves it: it hears only the new module."""
    a = clients(M17Client, A, callsign="DL1BBB", module="M")
    a.connect()
    a.module = "A"
    a.connect()
    tx = clients(M17Client, A, callsign="DL1AAA", module="M")
    tx.connect()
    settle()
    a.start_capture()
    rx0 = a.rx_seen
    tx.send_pcm(ref_pcm(1))
    settle(1.5)
    a.stop_capture()
    save("test_m17_relink_other_module_replaces", {"rx_on_old_module": a.rx_seen - rx0})
    assert a.rx_seen - rx0 == 0


def _m17_pair(clients, module, codec="c2_3200"):
    a = clients(M17Client, A, callsign="DL1AAA", module=module, codec=codec)
    b = clients(M17Client, A, callsign="DL1BBB", module=module, codec=codec)
    a.connect()
    b.connect()
    settle()
    return a, b


@pytest.mark.parametrize("module", ["M", "A"])
def test_m17_to_m17(clients, module):
    a, b = _m17_pair(clients, module)
    ref = ref_pcm(6)
    b.start_capture()
    sent = a.send_pcm(ref, text="DL1AAA e2e test")
    t_end = time.monotonic()
    b.wait_quiet(1.0, timeout=10)
    cap = b.stop_capture()
    s = max(cap.streams, key=lambda s: len(s.frames))
    exact, off = match_frames(sent, s.frames)
    name = f"test_m17_to_m17_{module}"
    q = record(name, ref, cap, {"sent_frames": len(sent), "bit_exact_fraction": exact, "frame_offset": off,
                                "bad_crc": b.bad_crc, "end_after_s": round(s.t_end - t_end, 2)})
    assert_audio(q, FLOOR_SAME["c2_3200"])
    assert s.src == "DL1AAA", s.src
    assert s.dst == "@ALL"
    assert s.ended
    assert b.bad_crc == 0
    assert s.meta.get("text") == "DL1AAA e2e test", s.meta
    if module == "M":
        assert exact == 1.0 and off == 0 and len(s.frames) == len(sent)


def test_m17_c2_1600_module_m(clients):
    a, b = _m17_pair(clients, "M", codec="c2_1600")
    ref = ref_pcm(6)
    b.start_capture()
    sent = a.send_pcm(ref)
    b.wait_quiet(1.0, timeout=10)
    cap = b.stop_capture()
    s = max(cap.streams, key=lambda s: len(s.frames))
    exact, off = match_frames(sent, s.frames)
    q = record("test_m17_c2_1600_module_m", ref, cap, {"bit_exact_fraction": exact, "type": s.meta.get("type")})
    assert s.meta.get("type") & 0x7 == 0x7, s.meta   # voice+data kept
    assert exact == 1.0
    assert q["ok"] and q["coverage"] > 0.9


def test_m17_c2_1600_to_p25_module_a(clients):
    """1600 is a separate codec for tcd: transcoded to IMBE."""
    a = clients(M17Client, A, callsign="DL1AAA", module="A", codec="c2_1600")
    p = clients(P25Client, A, callsign="DL1CCC", src_id=1234003)
    a.connect()
    p.connect()
    settle()
    ref = ref_pcm(6)
    p.start_capture()
    a.send_pcm(ref)
    p.wait_quiet(1.0, timeout=10)
    cap = p.stop_capture()
    q = record("test_m17_c2_1600_to_p25_module_a", ref, cap)
    assert q["ok"] and q["coverage"] > 0.9
    assert q["pesq"] is not None and q["pesq"] >= 2.0, q   # c2_1600 itself is ~2.5


def test_m17_listen_only_cannot_transmit(clients):
    lst = clients(M17Client, A, callsign="DL1CCC", module="M", listen=True)
    rx = clients(M17Client, A, callsign="DL1BBB", module="M")
    tx = clients(M17Client, A, callsign="DL1AAA", module="M")
    lst.connect()
    rx.connect()
    tx.connect()
    settle()
    rx.start_capture()
    rx0 = rx.rx_seen
    lst.send_pcm(ref_pcm(2))
    lst.send_packet(b"listen only sms\0")
    settle(1.5)
    rx.stop_capture()
    blocked = rx.rx_seen - rx0
    pk_blocked = len(rx.packets)
    # the listener itself hears others
    lst.start_capture()
    ref = ref_pcm(3)
    tx.send_pcm(ref)
    lst.wait_quiet(1.0, timeout=8)
    cap = lst.stop_capture()
    q = record("test_m17_listen_only_cannot_transmit", ref, cap, {"rx_from_listener": blocked,
                                                                   "packets_from_listener": pk_blocked})
    assert blocked == 0
    assert pk_blocked == 0
    assert_audio(q, FLOOR_SAME["c2_3200"])


def test_m17_invalid_source_stream_dropped(clients):
    """A linked node streaming with a source that is no callsign (e.g. 'M17-ABC' or '#...')."""
    tx = clients(M17Client, A, callsign="DL1AAA", module="M")
    rx = clients(M17Client, A, callsign="DL1BBB", module="M")
    tx.connect()
    rx.connect()
    settle()
    rx0 = rx.rx_seen
    tx.send_pcm(ref_pcm(1), src="TESTER")
    settle(1.5)
    save("test_m17_invalid_source_stream_dropped", {"rx": rx.rx_seen - rx0})
    assert rx.rx_seen - rx0 == 0


@pytest.mark.parametrize("cs", ["DL1AAA-P", "DL1AA-P", "DL1AAA/M", "DL1AAA.1", "DL1AAA-10"])
def test_m17_callsign_suffix(clients, cs):
    """A suffix after - / or .: linked, kept alive and unlinked with it, the M17 clients
    see it in voice and packet data, D-Star gets the callsign without it."""
    a = clients(M17Client, A, callsign=cs, module="A")
    b = clients(M17Client, A, callsign="DL1BBB", module="A")
    d = clients(DExtraClient, A, callsign="DL1CCC", module="A")
    for x in (a, b, d):
        x.connect()
    settle()
    b.start_capture()
    d.start_capture()
    a.send_pcm(ref_pcm(3))
    b.wait_quiet(1.0, timeout=8)
    d.wait_quiet(1.0, timeout=8)
    m17 = [s.src for s in b.stop_capture().streams]
    dstar = [s.src for s in d.stop_capture().streams]
    sms = a.send_packet(b"suffix\0")
    settle(1.0)
    got = [p for _, p in b.packets]
    heard = last_heard(A, cs)
    unlinked = a.disconnect()
    save(f"test_m17_callsign_suffix_{cs.replace('/', '_')}", {"m17": m17, "dstar": dstar, "packets": len(got), "heard": heard,
                                                              "unlinked": unlinked})
    assert m17 == [cs]
    assert dstar == [cs[:6].rstrip("-")]
    assert got == [sms]
    assert heard and heard["via_node"].strip() == cs, heard
    assert unlinked


def test_m17_callsign_prefix_refused(clients):
    """EA8/DL1AA: the gatekeeper would check EA8, so no link."""
    a = clients(M17Client, A, callsign="EA8/DL1AA", module="M")
    with pytest.raises(ConnectError):
        a.connect(timeout=2)


@pytest.mark.parametrize("dst", ["PARROT", "/PARROT", "ECHO"])
def test_m17_parrot_echo_from_module_m(clients, dst):
    """Stream to PARROT/ECHO from module M goes to the echo module Z and the playback
    comes back to the caller on M (IsEchoPlaybackFor)."""
    a = clients(M17Client, A, callsign="DL1AAA", module="M")
    other = clients(M17Client, A, callsign="DL1BBB", module="M")
    a.connect()
    other.connect()
    settle()
    ref = ref_pcm(4)
    a.start_capture()
    other.start_capture()
    a.send_pcm(ref, dst=dst)
    t_end = time.monotonic()
    t0 = time.monotonic()
    while time.monotonic() - t0 < 12 and not (a.streams and a.streams[-1].ended):
        time.sleep(0.2)
    a.wait_quiet(1.0, timeout=10)
    cap = a.stop_capture()
    ocap = other.stop_capture()
    first = cap.streams[0].t_start - t_end if cap.streams else None
    q = record(f"test_m17_{dst.lower().replace('/', 'slash_')}_from_module_m", ref, cap, {
        "playback_starts_after_s": round(first, 2) if first else None,
        "other_client_streams": len(ocap.streams)})
    assert cap.streams, "no playback"
    assert cap.streams[-1].src in ("ECHO", "ECHO M17"), cap.summary()
    assert len(ocap.streams) == 0          # only the caller gets the playback
    assert_audio(q, FLOOR_CROSS)


def test_m17_echo_module_z(clients):
    a = clients(M17Client, A, callsign="DL1AAA", module="Z")
    a.connect()
    settle()
    ref = ref_pcm(4)
    a.start_capture()
    sent = a.send_pcm(ref)
    t0 = time.monotonic()
    while time.monotonic() - t0 < 12 and not (a.streams and a.streams[-1].ended):
        time.sleep(0.2)
    a.wait_quiet(1.0, timeout=10)
    cap = a.stop_capture()
    s = cap.streams[-1] if cap.streams else None
    exact, off = match_frames(sent, s.frames) if s else (0, None)
    q = record("test_m17_echo_module_z", ref, cap, {"bit_exact_fraction": exact})
    assert_audio(q, FLOOR_CROSS)


def test_m17_packet_mode(clients):
    a = clients(M17Client, A, callsign="DL1AAA", module="M")
    b = clients(M17Client, A, callsign="DL1BBB", module="M")
    o = clients(M17Client, A, callsign="DL1CCC", module="A")
    for x in (a, b, o):
        x.connect()
    settle()
    # PARROT: straight back to the sender, destination @ALL, valid CRCs
    sent = a.send_packet(b"hello parrot\0", dst="PARROT")
    settle(1.0)
    back = [p for _, p in a.packets]
    b_got_parrot = len(b.packets)
    # @ALL: unchanged to the others on the module, not back, not to other modules
    sms = a.send_packet(b"hello module M\0")
    settle(1.0)
    res = {"parrot_back": len(back), "b_got_parrot": b_got_parrot,
           "b_packets": len(b.packets), "a_packets": len(a.packets), "o_packets": len(o.packets)}
    if back:
        p = back[0]
        res["parrot_dst"] = p[4:10].hex()
        res["parrot_lsf_crc_ok"] = crc16(p[4:32]) == int.from_bytes(p[32:34], "big")
        res["parrot_body_same"] = p[34:] == sent[34:]
        res["parrot_src_same"] = p[10:16] == sent[10:16]
    if b.packets:
        res["forward_unchanged"] = b.packets[-1][1] == sms
    save("test_m17_packet_mode", res)
    assert res["parrot_back"] == 1 and res["b_got_parrot"] == 0
    assert res["parrot_dst"] == "ffffffffffff" and res["parrot_lsf_crc_ok"] and res["parrot_body_same"]
    assert res["b_packets"] == 1 and res["forward_unchanged"]
    assert res["a_packets"] == 1 and res["o_packets"] == 0


@pytest.mark.parametrize("module", ["M", "A"])
def test_m17_meta_gnss(clients, module):
    a, b = _m17_pair(clients, module)
    ref = ref_pcm(3)
    b.start_capture()
    a.send_pcm(ref, gnss=(50.1109, 8.6821))
    b.wait_quiet(1.0, timeout=8)
    cap = b.stop_capture()
    s = cap.streams[-1]
    save(f"test_m17_meta_gnss_{module}", {"type": s.meta.get("type"), "gnss": s.meta.get("gnss"),
                                         "metas": s.meta.get("metas")})
    assert (s.meta.get("type") >> 5) & 3 == 1, s.meta
    lat, lon = s.meta["gnss"]
    assert abs(lat - 50.1109) < 1e-4 and abs(lon - 8.6821) < 1e-4


def test_m17_lost_end(clients):
    a = clients(M17Client, A, callsign="DL1AAA", module="M")
    b = clients(M17Client, A, callsign="DL1BBB", module="M")
    c = clients(M17Client, A, callsign="DL1CCC", module="M")
    for x in (a, b, c):
        x.connect()
    settle()
    c.start_capture()
    a.send_pcm(ref_pcm(2), end=False)
    t_lost = time.monotonic()
    settle(2.5)
    ref = ref_pcm(3)
    b.send_pcm(ref)
    c.wait_quiet(1.0, timeout=8)
    cap = c.stop_capture()
    first = cap.streams[0] if cap.streams else None
    q = record("test_m17_lost_end", ref, cap, {
        "first_stream_ended": first.ended if first else None,
        "first_stream_last_frame_after_s": round(first.t_end - t_lost, 2) if first else None},
        index=len(cap.streams) - 1)
    assert cap.streams[-1].src == "DL1BBB"
    assert_audio(q, FLOOR_SAME["c2_3200"])


def test_m17_second_talker_blocked(clients):
    import threading
    a = clients(M17Client, A, callsign="DL1AAA", module="M")
    b = clients(M17Client, A, callsign="DL1BBB", module="M")
    c = clients(M17Client, A, callsign="DL1CCC", module="M")
    for x in (a, b, c):
        x.connect()
    settle()
    ref = ref_pcm(4)
    c.start_capture()
    t = threading.Thread(target=a.send_pcm, args=(ref,))
    t.start()
    time.sleep(1.0)
    b.send_pcm(ref_pcm(2, "de_female"))
    t.join()
    c.wait_quiet(1.0, timeout=8)
    cap = c.stop_capture()
    srcs = [s.src for s in cap.streams]
    q = record("test_m17_second_talker_blocked", ref, cap, {"srcs": srcs})
    assert srcs == ["DL1AAA"], cap.summary()
    assert_audio(q, FLOOR_SAME["c2_3200"])


def test_m17_bad_crc_accepted(clients):
    """Informational: does urfd check the stream frame CRC? (mrefd does not either)"""
    a, b = _m17_pair(clients, "M")
    b.start_capture()
    a.send_pcm(ref_pcm(1), corrupt_crc=True)
    b.wait_quiet(1.0, timeout=5)
    cap = b.stop_capture()
    save("test_m17_bad_crc_accepted", {"frames_received": sum(len(s.frames) for s in cap.streams)})


def test_m17_turnaround_after_eos(clients):
    """B answers 0.3 s after A's proper end (EOS): B must be heard from its start."""
    a = clients(M17Client, A, callsign="DL1AAA", module="M")
    b = clients(M17Client, A, callsign="DL1BBB", module="M")
    c = clients(M17Client, A, callsign="DL1CCC", module="M")
    for x in (a, b, c):
        x.connect()
    settle()
    c.start_capture()
    a.send_pcm(ref_pcm(2))
    time.sleep(0.3)
    ref = ref_pcm(3)
    b.send_pcm(ref)
    c.wait_quiet(1.0, timeout=8)
    cap = c.stop_capture()
    bs = [s for s in cap.streams if s.src == "DL1BBB"]
    cov = len(bs[0].frames) / (len(ref) / 160) if bs else 0.0
    save("test_m17_turnaround_after_eos", {"b_coverage": round(cov, 2), "streams": cap.summary()})
    assert cov > 0.9


def test_m17_disc_right_after_eos(clients):
    """DISC 0.2 s after the own EOS: acknowledged, and is the node really gone?"""
    a = clients(M17Client, A, callsign="DL1AAA", module="M")
    b = clients(M17Client, A, callsign="DL1BBB", module="M")
    a.connect()
    b.connect()
    settle()
    a.send_pcm(ref_pcm(1))
    time.sleep(0.2)
    a.reply = None
    a.answer_pings = False
    a.send(b"DISC" + encode_callsign(a.callsign))   # keep the socket open to see what still comes
    time.sleep(2.5)
    acked = a.reply == "DISC"
    rx0 = a.rx_seen
    b.send_pcm(ref_pcm(1))
    time.sleep(1.0)
    res = {"disc_acknowledged": acked, "rx_after_disc": a.rx_seen - rx0}
    save("test_m17_disc_right_after_eos", res)
    assert acked
    assert res["rx_after_disc"] == 0


# ====================================================================== cross mode on A

def test_m17_and_p25_cross_module_a(clients):
    """M17 -> P25 (src id from the DMR id file) and P25 -> M17 (callsign from the id)."""
    m = clients(M17Client, A, callsign="DL1AAA", module="A")
    p = clients(P25Client, A, callsign="DL1BBB", src_id=1234002)
    m.connect()
    p.connect()
    settle()
    ref = ref_pcm(6)
    p.start_capture()
    m.send_pcm(ref)
    p.wait_quiet(1.0, timeout=10)
    cap = p.stop_capture()
    s = cap.streams[-1]
    q1 = record("test_m17_to_p25_module_a", ref, cap, {"src_id": s.meta.get("src_id")})
    settle(1.0)
    m.start_capture()
    p.send_pcm(ref)
    m.wait_quiet(1.0, timeout=10)
    cap2 = m.stop_capture()
    s2 = cap2.streams[-1]
    q2 = record("test_p25_to_m17_module_a", ref, cap2, {"src": s2.src})
    assert_audio(q1, FLOOR_CROSS)
    # IMBE -> Codec2 3200 is a poor tandem in itself (vocoder loopback imbe->c2 of the
    # fixture: PESQ 1.58, finding TC-1), so only a low floor here
    assert_audio(q2, FLOOR_IMBE_C2)
    assert s.meta.get("src_id") == 1234001, s.meta
    assert s2.src.startswith("DL1BBB"), s2.src


# ====================================================================== USRP (AllStar) on A

def test_usrp_to_m17_and_p25(clients):
    """AllStar with the talker named by SET_INFO (DL1AAA, DMR ID 1234001): M17 and P25 get it."""
    u = clients(USRPClient, A)
    m = clients(M17Client, A, callsign="DL1BBB", module="A")
    p = clients(P25Client, A, callsign="DL1CCC", src_id=1234003)
    u.connect()
    m.connect()
    p.connect()
    settle()
    ref = ref_pcm(6)
    m.start_capture()
    p.start_capture()
    u.send_pcm(ref, text={"callsign": "DL1AAA", "dmrid": 1234001})
    t_unkey = time.monotonic()
    m.wait_quiet(1.0, timeout=10)
    p.wait_quiet(1.0, timeout=10)
    cm = m.stop_capture()
    cp = p.stop_capture()
    sm = cm.streams[-1]
    sp = cp.streams[-1]
    q1 = record("test_usrp_to_m17", ref, cm, {"src": sm.src, "ended": sm.ended,
                                             "last_after_unkey_s": round(sm.t_end - t_unkey, 2)})
    q2 = record("test_usrp_to_p25", ref, cp, {"src_id": sp.meta.get("src_id"), "ended": sp.ended})
    assert_audio(q1, FLOOR_CROSS)
    assert_audio(q2, FLOOR_CROSS)
    assert sm.src == "DL1AAA", sm.src
    assert sp.meta.get("src_id") == 1234001, sp.meta
    # level: tcd's AGC aims at -16 dBFS active speech (analog AGC: max +12 dB up)
    assert abs(q1["level_deg"] - (-16)) < 6, q1


def test_usrp_without_id_not_to_dmr_and_p25(clients):
    """AllStar without SET_INFO runs as ALLSTAR, which has no DMR ID, and the suite has no
    FallbackDmrId: DMR hotspots, DMR+ and P25 get nothing (no ID, no access, 4.31.0),
    M17 gets the call."""
    u = clients(USRPClient, A)
    m = clients(M17Client, A, callsign="DL1BBB", module="A")
    p = clients(P25Client, A, callsign="DL1CCC", src_id=1234003)
    d = clients(MMDVMClient, A, dmrid=1234004, callsign="DL1DDD", password="secret", module="A", tg=9001)
    dp = clients(DMRPlusClient, A, dmrid=1234010, callsign="DL1JJJ", module="A")
    for c in (u, m, p, d, dp):
        c.connect()
    settle()
    for c in (m, p, d, dp):
        c.start_capture()
    u.send_pcm(ref_pcm(3))
    m.wait_quiet(1.0, timeout=10)
    settle(1.0)
    got = {name: c.stop_capture() for name, c in (("m17", m), ("p25", p), ("mmdvm", d), ("dmrplus", dp))}
    res = {name: cap.summary() for name, cap in got.items()}
    save("test_usrp_without_id_not_to_dmr_and_p25", res)
    assert got["m17"].streams and got["m17"].streams[-1].src == "ALLSTAR", res
    assert not got["p25"].streams, res
    assert not got["mmdvm"].streams, res
    assert not got["dmrplus"].streams, res


@pytest.mark.parametrize("gain_db", [-20, 0])
def test_usrp_levels(clients, gain_db):
    """A quiet AllStar node (-20 dB) is lifted by tcd's analog AGC (+12 dB max)."""
    u = clients(USRPClient, A)
    m = clients(M17Client, A, callsign="DL1BBB", module="A")
    u.connect()
    m.connect()
    settle()
    ref = ref_pcm(6)
    m.start_capture()
    u.send_pcm(ref, gain=10 ** (gain_db / 20))
    m.wait_quiet(1.0, timeout=10)
    cap = m.stop_capture()
    q = record(f"test_usrp_levels_{-gain_db}dB", ref, cap, {"input_gain_db": gain_db})
    assert q["ok"] and q["coverage"] > 0.9
    if gain_db == 0:
        assert abs(q["level_deg"] - (-16)) < 6, q
    else:
        # -40 dBFS in, at most +12 dB AGC
        assert q["level_deg"] > -45, q


@pytest.mark.parametrize("src", ["m17", "p25"])
def test_to_usrp(clients, src):
    u = clients(USRPClient, A)
    u.connect()
    if src == "m17":
        tx = clients(M17Client, A, callsign="DL1AAA", module="A")
    else:
        tx = clients(P25Client, A, callsign="DL1AAA", src_id=1234001)
    tx.connect()
    settle()
    ref = ref_pcm(6)
    u.start_capture()
    tx.send_pcm(ref)
    t_end = time.monotonic()
    u.wait_quiet(1.0, timeout=10)
    cap = u.stop_capture()
    s = cap.streams[-1]
    q = record(f"test_{src}_to_usrp", ref, cap, {"src": s.src, "ended": s.ended, "unkeys": u.unkeys,
                                                 "texts": u.texts[-2:], "lost": s.lost,
                                                 "last_after_end_s": round(s.t_end - t_end, 2)})
    assert_audio(q, FLOOR_CROSS)
    assert abs(q["level_deg"] - (-16)) < 6, q
    assert s.src.startswith("DL1AAA"), s.src
    assert s.lost == 0
    # urfd's own TEXT/SET_INFO: the type a big-endian u32 (byte 23), the talker's DMR id (USRP-2)
    assert u.texts and u.texts[-1][2] == 2 and u.texts[-1][1] == 1234001, u.texts
    assert s.ended          # unkey (32 byte header, keyup 0) at the end


def test_usrp_unkey_closes_stream(clients):
    """After the unkey another talker should get the module at once, not after the
    1.6 s stream timeout."""
    u = clients(USRPClient, A)
    m = clients(M17Client, A, callsign="DL1AAA", module="A")
    r = clients(M17Client, A, callsign="DL1BBB", module="A")
    u.connect()
    m.connect()
    r.connect()
    settle()
    r.start_capture()
    u.send_pcm(ref_pcm(2))                    # with unkey
    time.sleep(0.3)
    ref = ref_pcm(3)
    m.send_pcm(ref)
    r.wait_quiet(1.0, timeout=8)
    cap = r.stop_capture()
    first = cap.streams[0] if cap.streams else None
    srcs = [s.src for s in cap.streams]
    m_stream = [s for s in cap.streams if s.src.startswith("DL1AAA")]
    covered = (len(m_stream[0].frames) / (len(ref) / 160)) if m_stream else 0
    save("test_usrp_unkey_closes_stream", {"srcs": srcs, "usrp_stream_ended": first.ended if first else None,
                                           "m17_after_unkey_coverage": round(covered, 2),
                                           "streams": cap.summary()})
    assert first is not None and first.ended, "no end marker after the USRP unkey"
    assert covered > 0.9, "the module stayed busy after the unkey"


def test_usrp_lost_unkey(clients):
    u = clients(USRPClient, A)
    m = clients(M17Client, A, callsign="DL1AAA", module="A")
    r = clients(M17Client, A, callsign="DL1BBB", module="A")
    u.connect()
    m.connect()
    r.connect()
    settle()
    r.start_capture()
    u.send_pcm(ref_pcm(2), end=False)
    settle(2.5)
    ref = ref_pcm(3)
    m.send_pcm(ref)
    r.wait_quiet(1.0, timeout=8)
    cap = r.stop_capture()
    q = record("test_usrp_lost_unkey", ref, cap, {"srcs": [s.src for s in cap.streams]},
               index=len(cap.streams) - 1)
    assert cap.streams[-1].src == "DL1AAA"
    assert_audio(q, FLOOR_SAME["c2_3200"])


@pytest.mark.parametrize("layout", ["dvswitch_be", "urfd_byte20"])
def test_usrp_text_header(clients, layout):
    """DVSwitch Analog_Bridge announces the talker with a TEXT/TLV SET_INFO packet before
    the voice. The type is a big-endian u32 (byte 23) in chan_usrp/Analog_Bridge; the old
    urfd layout (type in byte 20) is no TEXT packet any more, the voice then runs as ALLSTAR."""
    u = clients(USRPClient, A)
    m = clients(M17Client, A, callsign="DL1BBB", module="A")
    p = clients(P25Client, A, callsign="DL1CCC", src_id=1234003)
    u.connect()
    m.connect()
    p.connect()
    settle()
    m.start_capture()
    p.start_capture()
    u.send_pcm(ref_pcm(2), text={"callsign": "DL1AAA", "dmrid": 1234001, "type_be": layout == "dvswitch_be"})
    m.wait_quiet(1.0, timeout=8)
    p.wait_quiet(1.0, timeout=8)
    cm = m.stop_capture()
    cp = p.stop_capture()
    res = {"m17_src": [s.src for s in cm.streams], "p25_src_id": [s.meta.get("src_id") for s in cp.streams],
           "m17_frames": [len(s.frames) for s in cm.streams]}
    save(f"test_usrp_text_header_{layout}", res)
    assert cm.streams and sum(res["m17_frames"]) > 40
    if layout == "dvswitch_be":
        # the talker from SET_INFO
        assert res["m17_src"][-1] == "DL1AAA", res
        assert res["p25_src_id"] and res["p25_src_id"][-1] == 1234001, res
    else:
        # ALLSTAR, which has no DMR ID: P25 gets nothing
        assert res["m17_src"][-1] == "ALLSTAR", res
        assert not res["p25_src_id"], res


# ====================================================================== keepalive

@pytest.mark.slow
def test_keepalive_idle_65s(clients):
    """P25 polls every 5 s and M17 answers PING: both stay linked over 65 s idle.
    Silent ones (no polls / no PONG) are dropped after 30 s; M17 gets a DISC."""
    p_ok = clients(P25Client, A, callsign="DL1AAA", src_id=1234001)
    p_quiet = clients(P25Client, A, callsign="DL1BBB", src_id=1234002)
    m_ok = clients(M17Client, A, callsign="DL1AAA", module="A")
    m_quiet = clients(M17Client, A, callsign="DL1BBB", module="A")
    for x in (p_ok, p_quiet, m_ok, m_quiet):
        x.connect()
    p_quiet.polling = False
    m_quiet.answer_pings = False
    time.sleep(65)
    for x in (p_ok, p_quiet, m_ok, m_quiet):
        x.start_capture()
    rx0 = {id(x): x.rx_seen for x in (p_ok, p_quiet, m_ok, m_quiet)}
    u = clients(USRPClient, A)
    u.connect()
    # a talker with a DMR ID, P25 gets only those
    u.send_pcm(ref_pcm(2), text={"callsign": "DL1AAA", "dmrid": 1234001})
    settle(2.0)
    got = {name: x.rx_seen - rx0[id(x)] for name, x in
           (("p25_polling", p_ok), ("p25_silent", p_quiet), ("m17_pong", m_ok), ("m17_silent", m_quiet))}
    for x in (p_ok, p_quiet, m_ok, m_quiet):
        x.stop_capture()
    res = {"rx": got, "m17_pings": m_ok.pings, "m17_silent_disc": m_quiet.disc_received}
    save("test_keepalive_idle_65s", res)
    assert got["p25_polling"] > 50 and got["m17_pong"] > 20
    assert got["p25_silent"] == 0 and got["m17_silent"] == 0
    assert m_ok.pings >= 15
    assert m_quiet.disc_received >= 1
