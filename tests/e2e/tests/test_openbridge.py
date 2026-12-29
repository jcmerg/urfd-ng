"""obp group: urfd-a's [OpenBridge] link against real peers and a Python peer.

Run by tools/obp_run.sh, one phase at a time (OBP_PHASE): each phase gives urfd-a
another [OpenBridge] section (tools/obp_stack.py) and restarts it; a test runs in the
phases it names and is skipped in the others.

Real peers (tools/obp_peers.sh, built from pinned upstream commits), each with an
OpenBridge to urfd-a and masters the runner's MMDVM hotspots log into:
  hblink3       HBlink3 bridge.py, classic, urfd PeerId = its NETWORK_ID 31001, urfd TGs = auto
  hblink4       HBlink4, classic, preserve_source_peer (the hotspot's ID in bytes 11-14), no PeerId
  freedmr       FreeDMR PROTO_VER 5 (DMRE, BLAKE2b, BCKA/BCVE), urfd Dialect = freedmr, Modules = AB
  freedmr-up    the same FreeDMR, urfd classic: it has to turn FreeDMR on FreeDMR's BCKA/BCVE
  freedmr4      FreeDMR PROTO_VER 4 (85 byte DMRE), urfd freedmr: FreeDMR upgrades to 5 on urfd's BCVE/DMRE
  freedmr1      FreeDMR PROTO_VER 1 without ENHANCED_OBP: plain HMAC-SHA1 DMRD, urfd AutoUpgrade = false
  hblink3-long  HBlink3 with a 25 character passphrase: HBlink3 uses 20 of it, urfd (classic) all
Hotspot A (1234001 DL1AAA) on TS1 TG 9001, hotspot B (1234002 DL1BBB) on TS2 TG 9002;
on urfd-a TG 9001 is module A, 9002 module B (both transcoded). Receivers/senders on
urfd-a: MMDVM hotspots 1234003 (TG 9001) and 1234004 (TG 9002), DExtra DL1EEE (1234005) on A.

Python peer (lib/clients/openbridge.py) in the runner, urfd PeerId 777, for the edge
cases: py-classic, py-freedmr, py-long (25 character passphrase); py-private-classic and
py-private-freedmr with PrivateCalls, on air as in test_private.py (class Air). Nina, Otto and Paul are stations of the network.

PESQ floors as test_dmr.py: DMR -> DMR through the transcoded module A/B (tcd
DmrGainMode=on, no re-encode): loopback - 0.5; a D-Star <-> DMR tandem: 2.4
(baseline 2.77). urfd keeps a module's stream 1.6 s after its last packet: HOLD.
"""
import json
import os
import struct
import threading
import time

import pytest

import audio
import floors
from base import Admin, env_host
from clients.dmr import MMDVMClient, data_response, encode_pcm, split_voice_burst
from clients.dmr_master import DmrMaster
from clients.dmr_text import Radio
from clients.dstar import DExtraClient
from clients.openbridge import OBPPeer, CLASSIC, FREEDMR, key20, sha1
from test_private import (ALICE, BOB, CALLSIGNS, CAROL, CONFIRMED, DL1GGG, GRACE, HANG, RELOAD, SMILE, TEXT, UNCONFIRMED, Air,
                          Texts, assert_call, assert_lines, assert_message, assert_paced, assert_private, assert_silent, background,
                          call, cut, dropped, got_packets, m17_packets, message, message_log, sms, speech, terminators, to_dmr, to_m17)

A = env_host("URFD_A")
NET = A.rsplit(".", 1)[0]
RUNNER = os.environ.get("RUNNER_IP", NET + ".100")
PHASE = os.environ.get("OBP_PHASE", "")
STACK = os.environ.get("OBP_STACK", "obp")
LOGS = f"/e2e/out/stacks/{STACK}/obp/logs"
OUT = "/e2e/out/results/obp"
HOLD = 2.0
NETWORK_ID = 26299
LONG = "obp-secret-0123456789-xyz"

REAL = ("hblink3", "hblink4", "freedmr", "freedmr-up", "freedmr1", "freedmr4")
PEER_IP = {"hblink3": 31, "hblink4": 32, "freedmr": 33, "freedmr-up": 33, "freedmr1": 34, "hblink3-long": 35,
           "freedmr4": 36}
PEER_LOG = {"freedmr-up": "freedmr"}
PORT_B = {"hblink4": 54000}          # one master for both hotspots; the others have 54001 for B


def phase(*names):
    return pytest.mark.skipif(PHASE not in names, reason=f"phase {PHASE}, not {'/'.join(names)}")


# ------------------------------------------------------------------ helpers

def save(test, data, pcm=None):
    os.makedirs(OUT, exist_ok=True)
    name = f"{PHASE}_{test}"
    with open(os.path.join(OUT, name + ".json"), "w") as f:
        json.dump(data, f, indent=1, default=lambda o: o.item() if hasattr(o, "item") else str(o))
    if pcm is not None and len(pcm):
        audio.save_wav(os.path.join(OUT, name + ".wav"), pcm)


def fixture(seconds=6, name="en_male"):
    p = audio.load_fixture(name)
    return p[: int(seconds * audio.FS)]


_baseline = {}


def loopback_pesq(pcm, codec="dmr"):
    key = (codec, len(pcm), int(pcm[:400].sum()))
    if key not in _baseline:
        frames = encode_pcm(pcm) if codec == "dmr" else audio.encode(codec, pcm)
        _baseline[key] = audio.quality(pcm, audio.decode(codec, frames))["pesq"]
    return _baseline[key]


def check(test, pcm, cap, floor, extra=None):
    deg = cap.pcm()
    q = audio.quality(pcm, deg, label=test)
    res = {"phase": PHASE, "test": test, "quality": q, "pesq_floor": round(floor, 2),
           "summary": cap.summary()}
    if extra:
        res.update(extra)
    save(test, res, deg)
    assert q.get("ok"), q
    assert q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q
    return q, res


def longest(cap):
    return max(cap.streams, key=lambda s: len(s.frames)) if cap.streams else None


def term_seq(raws):
    """The terminator's DMRD sequence number against the last packet before it of its
    stream (FreeDMR counts a jump as loss and drops a terminator with seq 0)."""
    raws = [r[1] for r in raws]
    for i, d in enumerate(raws):
        if (d[15] >> 4) & 3 == 2 and d[15] & 0x0F == 2:
            prev = [x for x in raws[:i] if x[16:20] == d[16:20]]
            if prev:
                return {"term": d[4], "prev": prev[-1][4], "ok": d[4] == (prev[-1][4] + 1) & 0xFF}
    return {"ok": False, "error": "no terminator"}


def urfd_log():
    try:
        return open(f"{LOGS}/urfd-a.{PHASE}.log", errors="replace").read()
    except OSError:
        return ""


def peer_log(name=None):
    name = name or PEER_LOG.get(PHASE, PHASE)
    try:
        return open(f"{LOGS}/{name}.log", errors="replace").read()
    except OSError:
        return ""


class LogMark:
    """What urfd-a (or, with read=peer_log, the peer) logged since the mark.

    The logs reach the runner through `docker logs -f` into a file
    (tools/obp_run.sh), which can take a few seconds (Docker Desktop 29): with
    until, new() waits for that text up to timeout instead of reading after a
    fixed wait."""

    def __init__(self, read=None):
        self.read = read or urfd_log
        self.pos = len(self.read())

    def new(self, wait=0.5, until=None, timeout=8.0):
        time.sleep(wait)
        end = time.monotonic() + timeout
        while until and until not in self.read()[self.pos:] and time.monotonic() < end:
            time.sleep(0.2)
        return self.read()[self.pos:]


def capture(receivers, action, quiet=1.5, timeout=30):
    for r in receivers:
        r.start_capture()
    action()
    for r in receivers:
        r.wait_quiet(quiet, timeout=timeout)
    caps = [r.stop_capture() for r in receivers]
    time.sleep(HOLD)
    return caps


def close(*clients):
    for c in clients:
        try:
            c.disconnect()
        except Exception:
            pass


# ------------------------------------------------------------------ urfd-a side

@pytest.fixture(scope="module")
def urfd_side():
    """Two MMDVM hotspots and a DExtra client on urfd-a: rxA (1234003, TG 9001 = A),
    rxB (1234004, TG 9002 = B), dx (DL1EEE = 1234005 on A)."""
    rxA = MMDVMClient(A, dmrid=1234003, callsign="DL1CCC", password="secret", module="A", tg=9001, slot=2,
                      autolink=False)
    rxB = MMDVMClient(A, dmrid=1234004, callsign="DL1DDD", password="secret", module="B", tg=9002, slot=2,
                      autolink=False)
    dx = DExtraClient(A, callsign="DL1EEE", module="A")
    try:
        for c in (rxA, rxB):
            assert c.login() == "ok"
            c.link(wait=0.05)
        dx.connect()
        time.sleep(HOLD + 1)
        yield rxA, rxB, dx
    finally:
        close(rxA, rxB, dx)


# ------------------------------------------------------------------ real peers

@pytest.fixture(scope="module")
def peer_side():
    """Hotspot A (1234001, TS1 TG 9001) and B (1234002, TS2 TG 9002) on the peer's masters."""
    ip = f"{NET}.{PEER_IP[PHASE]}"
    hsA = MMDVMClient(ip, port=54000, dmrid=1234001, callsign="DL1AAA", password="secret", module="A",
                      tg=9001, slot=1, autolink=False)
    hsB = MMDVMClient(ip, port=PORT_B.get(PHASE, 54001), dmrid=1234002, callsign="DL1BBB", password="secret",
                      module="B", tg=9002, slot=2, autolink=False)
    try:
        for c in (hsA, hsB):
            r = "?"
            for _ in range(10):           # the peer may still be starting
                r = c.login()
                if r == "ok":
                    break
                time.sleep(1)
            assert r == "ok", f"{c.repeater_id} on {ip}: {r}\n{peer_log()[-3000:]}"
        time.sleep(1)
        if PHASE == "freedmr-up":   # FreeDMR's next BCKA (every 10 s) turns the link
            for _ in range(30):
                if "the link turns FreeDMR" in urfd_log():
                    break
                time.sleep(0.5)
        yield hsA, hsB
    finally:
        close(hsA, hsB)


@phase(*REAL, "hblink3-long")
@pytest.mark.needs_ambe
def test_peer_to_urfd(urfd_side, peer_side):
    """Hotspot A on the peer talks on TG 9001: urfd-a's module A has it (DMR hotspot and
    D-Star), with the source ID; nothing comes back to the peer's hotspots (no loop)."""
    rxA, rxB, dx = urfd_side
    hsA, hsB = peer_side
    pcm = fixture(6)
    mark = LogMark()
    caps = capture([rxA, dx, hsA, hsB], lambda: hsA.send_pcm(pcm, tg=9001, slot=1))
    cA, cdx, cbackA, cbackB = caps
    log = mark.new()
    s, sd = longest(cA), longest(cdx)
    extra = {"rx_dmr_src_id": s and s.meta.get("src_id"), "rx_dstar_src": sd and sd.src,
             "back_to_peer_streams": [len(cbackA.streams), len(cbackB.streams)],
             "urfd_log": [l for l in log.splitlines() if "OBP" in l or "OpenBridge" in l][:10]}
    floor = loopback_pesq(pcm) - floors.get("obp_loopback_margin")
    check("peer_to_urfd_dmr", pcm, cA, floor, extra)
    check("peer_to_urfd_dstar", pcm, cdx, floors.get("dstar_dmr_tandem"), extra)
    assert s.meta.get("src_id") == 1234001, extra
    assert sd.src.strip().startswith("DL1AAA"), extra
    assert not cbackA.streams and not cbackB.streams, extra


@phase(*REAL)
@pytest.mark.needs_ambe
def test_urfd_to_peer_dstar(urfd_side, peer_side):
    """D-Star on module A (DL1EEE) reaches hotspot A on the peer as DMR on TG 9001,
    from DL1EEE's DMR ID; it comes back to urfd-a once only (no echo over the bridge)."""
    rxA, rxB, dx = urfd_side
    hsA, hsB = peer_side
    pcm = fixture(6)
    pmark = LogMark(peer_log)
    cHs, cRx = capture([hsA, rxA], lambda: dx.send_pcm(pcm))
    s = longest(cHs)
    plog = pmark.new(until="*CALL END*" if PHASE.startswith("freedmr") else None)
    extra = {"peer_rx_src_id": s and s.meta.get("src_id"), "peer_rx_dst": s and s.meta.get("dst_id"),
             "urfd_hotspot_streams": len(cRx.streams),
             "freedmr_obp_lines": [l for l in plog.splitlines() if "(OBP-URFD) *CALL" in l]}
    check("urfd_to_peer_dstar", pcm, cHs, floors.get("dstar_dmr_tandem"), extra)
    assert s.meta.get("src_id") == 1234005 and s.meta.get("dst_id") == 9001, extra
    assert len(cRx.streams) == 1, extra
    if PHASE.startswith("freedmr"):
        # FreeDMR took urfd's terminator (sequence number of the call, not 0)
        lines = extra["freedmr_obp_lines"]
        assert sum("*CALL START*" in l for l in lines) == 1 and sum("*CALL END*" in l for l in lines) == 1, extra


@phase(*REAL)
@pytest.mark.needs_ambe
def test_urfd_to_peer_dmr(urfd_side, peer_side):
    """DMR from urfd-a's hotspot 1234004 on TG 9002 (module B) reaches hotspot B on the peer."""
    rxA, rxB, dx = urfd_side
    hsA, hsB = peer_side
    pcm = fixture(6, "en_female")
    (cHs,) = capture([hsB], lambda: rxB.send_pcm(pcm, tg=9002, slot=2))
    s = longest(cHs)
    extra = {"peer_rx_src_id": s and s.meta.get("src_id"), "peer_rx_dst": s and s.meta.get("dst_id"),
             "peer_rx_slot": s and s.meta.get("slot")}
    check("urfd_to_peer_dmr", pcm, cHs, loopback_pesq(pcm) - floors.get("obp_loopback_margin"), extra)
    assert s.meta.get("src_id") == 1234004 and s.meta.get("dst_id") == 9002, extra


@phase(*REAL)
@pytest.mark.needs_ambe
def test_two_calls_at_once_peer_to_urfd(urfd_side, peer_side):
    """Both hotspots on the peer talk at the same time on TG 9001 and 9002: modules A
    and B carry the two calls side by side over the one link."""
    rxA, rxB, dx = urfd_side
    hsA, hsB = peer_side
    pa, pb = fixture(6), fixture(6, "en_female")

    def both():
        t = threading.Thread(target=lambda: hsB.send_pcm(pb, tg=9002, slot=2))
        t.start()
        time.sleep(0.3)
        hsA.send_pcm(pa, tg=9001, slot=1)
        t.join()
    cA, cB = capture([rxA, rxB], both)
    sa, sb = longest(cA), longest(cB)
    extra = {"A_src": sa and sa.meta.get("src_id"), "B_src": sb and sb.meta.get("src_id")}
    check("two_at_once_in_A", pa, cA, loopback_pesq(pa) - floors.get("obp_loopback_margin"), extra)
    check("two_at_once_in_B", pb, cB, loopback_pesq(pb) - floors.get("obp_loopback_margin"), extra)
    assert sa.meta.get("src_id") == 1234001 and sb.meta.get("src_id") == 1234002, extra


@phase(*REAL)
@pytest.mark.needs_ambe
def test_two_calls_at_once_urfd_to_peer(urfd_side, peer_side):
    """D-Star on A and DMR on B at the same time reach hotspot A (9001) and B (9002)."""
    rxA, rxB, dx = urfd_side
    hsA, hsB = peer_side
    pa, pb = fixture(6), fixture(6, "en_female")

    def both():
        t = threading.Thread(target=lambda: rxB.send_pcm(pb, tg=9002, slot=2))
        t.start()
        time.sleep(0.3)
        dx.send_pcm(pa)
        t.join()
    cA, cB = capture([hsA, hsB], both)
    sa, sb = longest(cA), longest(cB)
    extra = {"A": sa and [sa.meta.get("src_id"), sa.meta.get("dst_id")],
             "B": sb and [sb.meta.get("src_id"), sb.meta.get("dst_id")]}
    check("two_at_once_out_A", pa, cA, floors.get("dstar_dmr_tandem"), extra)
    check("two_at_once_out_B", pb, cB, loopback_pesq(pb) - floors.get("obp_loopback_margin"), extra)
    assert sa.meta.get("dst_id") == 9001 and sb.meta.get("dst_id") == 9002, extra


@phase("freedmr-up")
def test_classic_link_turns_freedmr():
    """FreeDMR's BCKA/BCVE turn urfd's classic link into a FreeDMR one (AutoUpgrade)."""
    log = urfd_log()
    save("upgrade", {"lines": [l for l in log.splitlines() if "OpenBridge" in l]})
    assert "the link turns FreeDMR" in log, log[-2000:]


@phase("freedmr", "freedmr-up", "freedmr1", "freedmr4")
def test_freedmr_accepts_urfd(urfd_side, peer_side):
    """After the calls: FreeDMR logged no failed hash, no dropped packet of urfd's and,
    over a link with keepalives, no STUN."""
    log = peer_log()
    bad = [l for l in log.splitlines() if any(k in l for k in (
        "HMAC failed", "invalid", "discard", "DROPPED", "not supported", "STUN", "prohibited"))]
    if PHASE == "freedmr-up":
        # urfd's classic packets before the upgrade (the receivers' key-ups): FreeDMR
        # refuses them and answers with BCVE, which is what turns the link
        bad = [l for l in bad if "Version 1 protocol prohibited" not in l]
    save("freedmr_log", {"bad": bad[:20]})
    assert not bad, bad[:20]


@phase("freedmr1")
def test_freedmr1_stays_classic():
    log = urfd_log()
    assert "turns FreeDMR" not in log


@phase("hblink3-long")
def test_long_passphrase_hblink3():
    """urfd warns at startup; HBlink3 cuts the passphrase to 20 characters and drops
    urfd's packets, signed with all 25 (the case the warning is about)."""
    assert "Passphrase is longer than 20 characters" in urfd_log()


@phase("hblink3-long")
@pytest.mark.needs_ambe
def test_long_passphrase_urfd_to_hblink3_dropped(urfd_side, peer_side):
    rxA, rxB, dx = urfd_side
    hsA, hsB = peer_side
    pcm = fixture(3)
    (cHs,) = capture([hsA], lambda: dx.send_pcm(pcm))
    fails = [l for l in peer_log("hblink3-long").splitlines() if "HMAC failed" in l]
    save("long_to_hblink3", {"peer_rx_streams": len(cHs.streams), "hblink3_hmac_failed": len(fails),
                             "example": fails[:1]})
    assert not cHs.streams and fails


@phase("freedmr4")
def test_freedmr4_upgrades_to_5():
    """FreeDMR configured for version 4 takes urfd's version 5 (BCVE / DMRE) and upgrades."""
    lines = [l for l in peer_log().splitlines() if "upgrade" in l.lower()]
    save("freedmr4_upgrade", {"lines": lines[:5]})
    assert any("Ver: 5" in l for l in lines), lines


@phase(*REAL, "py-classic", "py-freedmr")
# last_heard_seconds of a classic link comes from the calls before (with AMBE)
@pytest.mark.needs_ambe
def test_admin_status_and_tg_list():
    """Admin socket: status has an "openbridge" object (dialect, target, heard), tg_list
    the link's TG mappings."""
    adm = Admin(A)
    time.sleep(1)
    st = adm.cmd("status") or {}
    tl = adm.cmd("tg_list") or {}
    obp = st.get("openbridge") or st.get("data", {}).get("openbridge")
    maps = [m for m in (tl.get("mappings") or tl.get("data", {}).get("mappings") or []) if m.get("protocol") == "openbridge"]
    res = {"status_openbridge": obp, "tg_list_openbridge": maps}
    save("admin", res)
    assert obp, st
    want = "freedmr" if PHASE in ("freedmr", "freedmr-up", "freedmr4", "py-freedmr") else "classic"
    assert obp["dialect"] == want and obp["network_id"] == NETWORK_ID and obp["stunned"] is False, res
    assert obp["target"].startswith(f"{NET}.{PEER_IP.get(PHASE, 100)}:62035"), res
    if PHASE in REAL:
        assert obp["last_heard_seconds"] is not None and obp["last_heard_seconds"] < 70, res
    got = {(m["tg"], m["module"]) for m in maps}
    assert {(9001, "A"), (9002, "B")} <= got, res


# ------------------------------------------------------------------ Python peer

@pytest.fixture
def peer(request):
    kw = {"py-classic": {}, "py-freedmr": {"dialect": FREEDMR},
          "py-long": {"passphrase": LONG}}.get(PHASE, {})
    p = OBPPeer(A, network_id=777, **kw)
    p.connect()
    yield p
    close(p)


def py_call(peer, receivers, pcm, **kw):
    return capture(receivers, lambda: peer.send_pcm(pcm, **kw))


@phase("py-classic", "py-freedmr", "py-long")
@pytest.mark.needs_ambe
def test_py_rx_and_no_loop(urfd_side, peer):
    """A call from the peer reaches A (DMR hotspot) with its source ID; urfd sends
    nothing of it back to the peer."""
    rxA, rxB, dx = urfd_side
    pcm = fixture(4)
    t0 = time.monotonic()
    cA, cdx = py_call(peer, [rxA, dx], pcm, tg=9001)
    back = [r for r in peer.received("DMRD", "DMRE", since=t0)]
    s = longest(cA)
    extra = {"src_id": s and s.meta.get("src_id"), "dstar_src": longest(cdx) and longest(cdx).src,
             "packets_back": len(back)}
    check("py_rx", pcm, cA, loopback_pesq(pcm) - floors.get("obp_loopback_margin"), extra)
    assert s.meta.get("src_id") == 1234001
    assert not back, extra


@phase("py-classic", "py-freedmr")
@pytest.mark.needs_ambe
def test_py_wrong_auth_dropped(urfd_side, peer):
    rxA, rxB, dx = urfd_side
    peer.bad_auth = True
    (cA,) = py_call(peer, [rxA], fixture(2), tg=9001)
    save("py_wrong_auth", {"streams": len(cA.streams)})
    assert not cA.streams


@phase("py-classic", "py-freedmr")
@pytest.mark.needs_ambe
def test_py_wrong_source_ip_dropped(urfd_side, peer):
    """The same packets through the relay (.101): another address, dropped."""
    rxA, rxB, dx = urfd_side
    peer.via = (f"{NET}.101", 6000)
    (cA,) = py_call(peer, [rxA], fixture(2), tg=9001)
    save("py_wrong_source_ip", {"streams": len(cA.streams)})
    assert not cA.streams


@phase("py-classic")
@pytest.mark.needs_ambe
def test_py_other_source_port_ok(urfd_side):
    """From the target's address but another port: taken (a peer may send from another
    port than it listens on)."""
    rxA, rxB, dx = urfd_side
    p = OBPPeer(A, network_id=777, local_port=0).connect()
    try:
        pcm = fixture(3)
        (cA,) = py_call(p, [rxA], pcm, tg=9001)
    finally:
        close(p)
    check("py_other_port", pcm, cA, loopback_pesq(pcm) - floors.get("obp_loopback_margin"))


@phase("py-classic", "py-freedmr")
@pytest.mark.needs_ambe
def test_py_peer_id_mismatch_dropped(urfd_side, peer):
    rxA, rxB, dx = urfd_side
    peer.peer_id = 778
    mark = LogMark()
    (cA,) = py_call(peer, [rxA], fixture(2), tg=9001)
    log = mark.new(until="instead of PeerId 777 dropped")
    save("py_peer_id_mismatch", {"streams": len(cA.streams), "log": log[-500:]})
    assert not cA.streams
    assert "instead of PeerId 777 dropped" in log
    assert log.count("instead of PeerId") == 1, "logged once per stream"


@phase("py-classic", "py-freedmr")
@pytest.mark.needs_ambe
def test_py_unmapped_tg_dropped(urfd_side, peer):
    """TG 2621 is not mapped: no module opens a stream for it."""
    rxA, rxB, dx = urfd_side
    mark = LogMark()
    t0 = time.monotonic()
    (cA, cB) = py_call(peer, [rxA, rxB], fixture(2), tg=2621)
    log = mark.new()
    opened = [l for l in log.splitlines() if "Opening stream" in l]
    sq = peer.received("BCSQ", since=t0)
    res = {"streams": [len(cA.streams), len(cB.streams)], "opened": opened, "bcsq": [(r[4], r[5]) for r in sq]}
    save("py_unmapped_tg", res)
    assert not cA.streams and not cB.streams and not opened, opened
    if PHASE == "py-freedmr":    # one BCSQ for the stream, so the other end stops sending it
        assert len(sq) == 1 and sq[0][4] and sq[0][5]["tg"] == 2621, res
    else:
        assert not sq, res


@phase("py-classic", "py-freedmr")
@pytest.mark.needs_ambe
def test_py_private_call_dropped(urfd_side, peer):
    rxA, rxB, dx = urfd_side
    mark = LogMark()
    t0 = time.monotonic()
    (cA,) = py_call(peer, [rxA], fixture(2), tg=1234003, private=True)
    opened = [l for l in mark.new().splitlines() if "Opening stream" in l]
    sq = peer.received("BCSQ", since=t0)
    res = {"streams": len(cA.streams), "opened": opened, "bcsq": [(r[4], r[5]) for r in sq]}
    save("py_private_call", res)
    assert not cA.streams and not opened
    assert len(sq) == (1 if PHASE == "py-freedmr" else 0), res


@phase("py-classic", "py-freedmr")
@pytest.mark.needs_ambe
def test_py_two_tgs_at_once(urfd_side, peer):
    """Two streams at the same time over the link, on TG 9001 and 9002: A and B."""
    rxA, rxB, dx = urfd_side
    pa, pb = fixture(4), fixture(4, "en_female")
    peer2 = OBPPeer(A, network_id=777, local_port=0,
                    dialect=peer.dialect, passphrase=peer.passphrase).connect()

    def both():
        t = threading.Thread(target=lambda: peer2.send_pcm(pb, tg=9002, src=1234002))
        t.start()
        peer.send_pcm(pa, tg=9001)
        t.join()
    try:
        cA, cB = capture([rxA, rxB], both)
    finally:
        close(peer2)
    check("py_two_at_once_A", pa, cA, loopback_pesq(pa) - floors.get("obp_loopback_margin"))
    check("py_two_at_once_B", pb, cB, loopback_pesq(pb) - floors.get("obp_loopback_margin"))
    assert longest(cB).meta.get("src_id") == 1234002


@phase("py-classic", "py-freedmr")
@pytest.mark.needs_ambe
def test_py_ended_stream_not_reopened(urfd_side, peer):
    """Packets of a stream that ended (late copies on the network) open nothing new."""
    rxA, rxB, dx = urfd_side
    frames = encode_pcm(fixture(2))
    pkts, sid = peer.build_stream(frames, tg=9001)
    for _, p in pkts:
        peer.send(p)
        time.sleep(0.06)
    time.sleep(HOLD + 0.5)
    mark = LogMark()
    rxA.start_capture()
    for _, p in pkts[1:6]:
        peer.send(p)
        time.sleep(0.06)
    rxA.wait_quiet(1.0, 5)
    cA = rxA.stop_capture()
    opened = [l for l in mark.new().splitlines() if "Opening stream" in l]
    save("py_ended_stream", {"streams": len(cA.streams), "opened": opened})
    assert not cA.streams and not opened


@phase("py-classic", "py-freedmr")
@pytest.mark.needs_ambe
def test_py_own_stream_back_dropped(urfd_side, peer):
    """The peer sends urfd's own call straight back (a loop elsewhere in the network):
    urfd drops it, its hotspot on A hears the call once."""
    rxA, rxB, dx = urfd_side
    orig = peer.handle

    def echo(data, addr):
        orig(data, addr)
        kind, ok, dmrd, _ = peer.check(data)
        if ok and dmrd is not None:
            peer.send(dmrd + b"\0\0")
    peer.handle = echo
    pcm = fixture(3)
    mark = LogMark()
    (cA,) = capture([rxA], lambda: dx.send_pcm(pcm))
    opened = [l for l in mark.new(until="Opening stream").splitlines() if "Opening stream" in l]
    save("py_own_stream_back", {"streams": len(cA.streams), "opened": opened})
    assert len(cA.streams) == 1 and len(opened) == 1, opened


@phase("py-classic", "py-long")
@pytest.mark.needs_ambe
def test_py_classic_tx_format(urfd_side, peer):
    """What urfd sends a classic peer: 73 byte DMRD, HMAC-SHA1 good, slot bit clear,
    NetworkId in bytes 11-14 (a D-Star source has no DMR repeater), the source's DMR ID;
    nothing else on the wire (no BCKA)."""
    rxA, rxB, dx = urfd_side
    pcm = fixture(3)
    t0 = time.monotonic()
    (c,) = capture([peer], lambda: dx.send_pcm(pcm))
    rx = peer.received(since=t0)
    kinds = sorted({r[3] for r in rx})
    dm = [r for r in rx if r[3] == "DMRD"]
    full_key = all(r[1][53:] == sha1(peer.passphrase.encode(), r[1][:53]) for r in dm)
    cut_key = all(r[1][53:] == sha1(key20(peer.passphrase), r[1][:53]) for r in dm)
    s = longest(c)
    extra = {"kinds": kinds, "lens": sorted({len(r[1]) for r in dm}), "auth_ok": all(r[4] for r in dm),
             "slot_bits": sorted({r[1][15] & 0x80 for r in dm}),
             "rptr_ids": sorted({int.from_bytes(r[1][11:15], "big") for r in dm}),
             "src_ids": sorted({int.from_bytes(r[1][5:8], "big") for r in dm}),
             "hmac_full_key": full_key, "hmac_cut_key": cut_key, "terminator_seq": term_seq(dm)}
    check("py_classic_tx", pcm, c, floors.get("dstar_dmr_tandem"), extra)
    assert kinds == ["DMRD"] and extra["lens"] == [73] and extra["auth_ok"], extra
    assert extra["slot_bits"] == [0] and extra["rptr_ids"] == [NETWORK_ID] and extra["src_ids"] == [1234005], extra
    assert extra["terminator_seq"]["ok"], extra
    if PHASE == "py-long":
        assert full_key, extra       # classic: the whole passphrase (HBlink4 style)


@phase("py-classic")
@pytest.mark.needs_ambe
def test_py_preserve_source_peer(urfd_side, peer):
    """PreserveSourcePeer: a call from urfd-a's hotspot 1234004 goes out with that
    repeater ID in bytes 11-14; the terminator carries the talker's ID as well."""
    rxA, rxB, dx = urfd_side
    pcm = fixture(3, "en_female")
    t0 = time.monotonic()
    (c,) = capture([peer], lambda: rxB.send_pcm(pcm, tg=9002, slot=2))
    dm = [r[1] for r in peer.received("DMRD", since=t0)]
    term = [d for d in dm if (d[15] >> 4) & 3 == 2 and d[15] & 0x0F == 2]
    extra = {"rptr_ids": sorted({int.from_bytes(d[11:15], "big") for d in dm}),
             "src_ids": sorted({int.from_bytes(d[5:8], "big") for d in dm}),
             "terminator_src": [int.from_bytes(d[5:8], "big") for d in term],
             "terminator_lc_src": longest(c) and longest(c).meta.get("term_lc_src")}
    check("py_preserve_source_peer", pcm, c, loopback_pesq(pcm) - floors.get("obp_loopback_margin"), extra)
    assert extra["rptr_ids"] == [1234004] and extra["src_ids"] == [1234004], extra
    assert term and extra["terminator_src"] == [1234004] and extra["terminator_lc_src"] == 1234004, extra


@phase("py-long")
@pytest.mark.needs_ambe
def test_py_long_rx_both_keys(urfd_side, peer):
    """urfd takes the HMAC with the whole 25 characters (HBlink4) and with the first 20
    (HBlink3, FreeDMR)."""
    rxA, rxB, dx = urfd_side
    res = {}
    for mode in ("hblink4", "hblink3"):
        peer.key_mode = mode
        (cA,) = py_call(peer, [rxA], fixture(2), tg=9001)
        res[mode] = len(cA.streams)
    save("py_long_rx_keys", res)
    assert res == {"hblink4": 1, "hblink3": 1}, res


@phase("py-long")
def test_py_long_warning():
    assert "Passphrase is longer than 20 characters" in urfd_log()


# ------------------------------------------------------------------ Python peer, FreeDMR

@phase("py-freedmr")
def test_fd_keepalive(peer):
    """urfd sends BCKA every 10 s, HMAC-SHA1 over 'BCKA' with the 20 byte key."""
    t0 = time.monotonic()
    time.sleep(11)
    ka = peer.received("BCKA", since=t0)
    save("fd_keepalive", {"bcka": len(ka), "auth": [r[4] for r in ka]})
    assert ka and all(r[4] for r in ka)


@phase("py-freedmr")
@pytest.mark.slow
def test_fd_version(peer):
    """BCVE every 60 s: version 5, the HMAC over the version byte only."""
    t0 = time.monotonic()
    time.sleep(62)
    ve = peer.received("BCVE", since=t0)
    save("fd_version", {"bcve": [(r[5], r[4]) for r in ve]})
    assert ve and all(r[4] and r[5]["ver"] == 5 for r in ve)


@phase("py-freedmr")
@pytest.mark.needs_ambe
def test_fd_rx_v4(urfd_side, peer):
    rxA, rxB, dx = urfd_side
    peer.dmre_version = 4
    pcm = fixture(3)
    (cA,) = py_call(peer, [rxA], pcm, tg=9001)
    check("fd_rx_v4", pcm, cA, loopback_pesq(pcm) - floors.get("obp_loopback_margin"))


@phase("py-freedmr")
@pytest.mark.needs_ambe
def test_fd_classic_still_taken(urfd_side, peer):
    rxA, rxB, dx = urfd_side
    peer.dialect = CLASSIC
    pcm = fixture(3)
    (cA,) = py_call(peer, [rxA], pcm, tg=9001)
    check("fd_classic_in", pcm, cA, loopback_pesq(pcm) - floors.get("obp_loopback_margin"))


@phase("py-freedmr")
@pytest.mark.parametrize("case", ["old", "hops20", "hops19"])
@pytest.mark.needs_ambe
def test_fd_age_and_hops(urfd_side, peer, case):
    """Older than 5 s or more than 20 hops (the receiver adds one): dropped, and the
    peer gets one BCSQ for that TG and stream; 19 hops still pass."""
    rxA, rxB, dx = urfd_side
    if case == "old":
        peer.age_s = 6
    else:
        peer.hops = int(case[4:])
    t0 = time.monotonic()
    mark = LogMark()
    pcm = fixture(2)
    (cA,) = py_call(peer, [rxA], pcm, tg=9001)
    sq = peer.received("BCSQ", since=t0)
    res = {"streams": len(cA.streams), "bcsq": [(r[4], r[5]) for r in sq], "log": mark.new()[-400:]}
    save(f"fd_{case}", res)
    if case == "hops19":
        assert len(cA.streams) == 1 and not sq, res
        return
    assert not cA.streams, res
    assert len(sq) == 1 and sq[0][4] and sq[0][5]["tg"] == 9001, res


@phase("py-freedmr")
@pytest.mark.needs_ambe
def test_fd_tx_format(urfd_side, peer):
    """What urfd sends a FreeDMR peer: DMRE v5, 89 bytes, BLAKE2b good, slot bit clear,
    NetworkId in bytes 11-14, SourceServer as source server, hops 1, a timestamp of now, the
    hotspot's ID as source repeater (0 for D-Star)."""
    rxA, rxB, dx = urfd_side
    out = {}
    for name, act in (("dstar", lambda: dx.send_pcm(fixture(3))),
                      ("hotspot", lambda: rxB.send_pcm(fixture(3, "en_female"), tg=9002, slot=2))):
        t0 = time.monotonic()
        (c,) = capture([peer], act)
        de = [r for r in peer.received("DMRE", since=t0)]
        now_ns = time.time_ns()
        out[name] = {"n": len(de), "lens": sorted({len(r[1]) for r in de}), "auth": all(r[4] for r in de),
                     "ver": sorted({r[5]["ver"] for r in de}), "hops": sorted({r[5]["hops"] for r in de}),
                     "server": sorted({r[5]["source_server"] for r in de}),
                     "rptr": sorted({r[5]["source_rptr"] for r in de}),
                     "peer": sorted({int.from_bytes(r[1][11:15], "big") for r in de}),
                     "slot": sorted({r[1][15] & 0x80 for r in de}),
                     "age_s_max": round(max((now_ns - r[5]["time_ns"]) / 1e9 for r in de), 1) if de else None,
                     "terminator_seq": term_seq(de),
                     "streams": len(c.streams)}
    save("fd_tx_format", out)
    for name, o in out.items():
        assert o["n"] and o["lens"] == [89] and o["auth"] and o["ver"] == [5] and o["hops"] == [1], out
        # SourceServer = 26300 in this phase: the source server field, bytes 11-14 stay NetworkId
        assert o["server"] == [26300] and o["peer"] == [NETWORK_ID] and o["slot"] == [0], out
        assert o["streams"] == 1 and o["age_s_max"] < 15 and o["terminator_seq"]["ok"], out
    assert out["dstar"]["rptr"] == [0] and out["hotspot"]["rptr"] == [1234004], out


@phase("py-freedmr")
@pytest.mark.needs_ambe
def test_fd_bcsq_stops_stream(urfd_side, peer):
    """The peer quenches urfd's call after 1 s: nothing more of that stream comes."""
    rxA, rxB, dx = urfd_side
    t0 = time.monotonic()
    mark = LogMark()
    done = threading.Event()

    def quench():
        while not done.is_set():
            de = peer.received("DMRE", since=t0)
            if de and time.monotonic() - de[0][0] > 1.0:
                peer.bcsq(9002, de[0][1][16:20])
                return de[0][1][16:20], time.monotonic()
            time.sleep(0.05)
    res = {}
    t = threading.Thread(target=lambda: res.update(q=quench()))
    t.start()
    rxB.send_pcm(fixture(4, "en_female"), tg=9002, slot=2)
    done.set()
    t.join()
    time.sleep(HOLD)
    sid, tq = res.get("q") or (None, None)
    after = [r for r in peer.received("DMRE", since=(tq or 0) + 0.2) if r[1][16:20] == sid]
    before = [r for r in peer.received("DMRE", since=t0) if tq and r[0] < tq]
    out = {"before": len(before), "after": len(after), "log": [l for l in mark.new(until="quench").splitlines() if "quench" in l]}
    save("fd_bcsq", out)
    assert sid and before and not after, out
    assert out["log"], out


@phase("py-freedmr")
@pytest.mark.needs_ambe
def test_fd_zz_stun(urfd_side, peer):
    """Last in the phase: BCST, urfd sends the peer nothing any more (no voice, no BCKA)."""
    rxA, rxB, dx = urfd_side
    mark = LogMark()
    peer.bcst()
    time.sleep(0.5)
    t0 = time.monotonic()
    dx.send_pcm(fixture(2))
    time.sleep(11)
    rx = peer.received(since=t0)
    out = {"after": sorted({r[3] for r in rx}), "log": [l for l in mark.new(until="BCST").splitlines() if "BCST" in l]}
    save("fd_stun", out)
    assert not rx and out["log"], out


# ------------------------------------------------------------------ private calls

NINA, OTTO, PAUL, NOBODY = 1234014, 1234015, 1234016, 1234567
private_phase = phase("py-private-classic", "py-private-freedmr")


class Link(OBPPeer):
    """The other end for all tests of the phase, a client of Air."""

    def login(self, timeout=3.0):
        return "ok"

    def disconnect(self):
        """stays there for the next test"""

    def quenches(self):
        return [r[5] for r in self.received("BCSQ", since=self.since)]

    def packets(self):
        """what came since the test began, by stream ID"""
        got = {}
        for _, d in self.raw_rx:
            got.setdefault(d[16:20], []).append(d)
        return list(got.values())


@pytest.fixture(scope="module")
def private_link():
    p = Link(A, network_id=777, dialect=FREEDMR if PHASE == "py-private-freedmr" else CLASSIC)
    p.connect()
    time.sleep(2)
    yield p
    p.stop()


class LinkAir(Air):
    """the hotspots of Air and the link"""

    def __init__(self, test, link, *more):
        super().__init__(f"{PHASE}_{test}", link, *more)
        self.link = link

    def start(self):
        super().start()
        self.link.since = time.monotonic()
        return self

    def refused(self, *dst):
        """each of these calls from a FreeDMR end was quenched once, a classic one knows no quench"""
        time.sleep(0.3)
        got = self.link.quenches()
        assert [q["tg"] for q in got] == (list(dst) if self.link.dialect == FREEDMR else []), got


def assert_out(packets, src, dst, frames):
    """a whole private call as it is on the wire"""
    assert all(d[15] & 0xC0 == 0x40 for d in packets), [hex(d[15]) for d in packets]
    assert {(int.from_bytes(d[5:8], "big"), int.from_bytes(d[8:11], "big")) for d in packets} == {(src, dst)}
    assert [d[15] & 0x3F for d in (packets[0], packets[-1])] == [0x21, 0x22] and len(packets) == frames // 3 + 2, len(packets)
    assert [d[4] for d in packets] == [i & 0xFF for i in range(len(packets))]


def assert_speech(pcm, heard):
    """what arrived is this speech, as good as test_link_out of test_private_links.py wants it"""
    assert audio.quality(pcm, heard, "private")["pesq"] >= loopback_pesq(pcm) - floors.get("dmr_loopback_margin")


@private_phase
@pytest.mark.needs_ambe
def test_private_out(private_link):
    """A station known nowhere is called through the link: whole, with the caller's hotspot
    as the source repeater."""
    with LinkAir("out", private_link) as air:
        pcm = speech(6)
        sent = call(air.alice, NINA, pcm)["sent_frames"]
        air.quiet(air.link)
        assert_private(air, (ALICE, NINA), {air.link: 1})
        s = air.heard(air.link)[0]
        assert_call(s, ALICE, NINA, len(sent), slot=1)
        assert terminators(air.link) == 1
        (packets,) = air.link.packets()
        assert_out(packets, ALICE, NINA, len(sent))
        assert s.meta["rptr_id"] == (NETWORK_ID if air.link.dialect == FREEDMR else ALICE), s.meta
        voice = air.link.received("DMRE" if air.link.dialect == FREEDMR else "DMRD", since=air.link.since)
        assert len(voice) == len(packets) and all(r[4] for r in voice)
        if air.link.dialect == FREEDMR:
            assert {(r[5]["source_rptr"], r[5]["source_server"], r[5]["hops"]) for r in voice} == {(ALICE, NETWORK_ID, 1)}
        started, ended = air.private_log()
        assert "MMDVM -> OpenBridge from DL1AAA (1234001) to DL1NNN (1234014) started, through tcd, level only" in started, started
        assert " ended after " in ended, ended
        assert_speech(pcm, air.pcm(air.link))


@private_phase
@pytest.mark.needs_ambe
@pytest.mark.parametrize("slot_bit", [False, True])
def test_private_in(private_link, slot_bit):
    """A call from the link, also from an end that leaves the timeslot bit in it."""
    with LinkAir(f"in_{slot_bit}", private_link) as air:
        air.link.slot_bit = slot_bit
        pcm = speech(6)
        try:
            sent = call(air.link, BOB, pcm, src=PAUL, slot=2)["sent_frames"]
        finally:
            air.link.slot_bit = False
        air.quiet(air.bob)
        assert_private(air, (PAUL, BOB), {air.bob: 1})
        s = air.heard(air.bob)[0]
        assert_call(s, PAUL, BOB, len(sent))
        assert terminators(air.bob) == 1
        # its own end, not the one made up for a lost one
        assert air.bob.raw_rx[-1][0] - air.bob.raw_rx[-2][0] < 0.5
        air.refused()
        started, _ = air.private_log()
        assert "OpenBridge -> MMDVM from DL1PPP (1234016) to DL1BBB (1234002) started" in started, started
        assert_speech(pcm, air.pcm(air.bob))


@private_phase
@pytest.mark.needs_ambe
def test_private_answer(private_link):
    """The answer goes to where the caller talked from, though she has a hotspot of her own."""
    with LinkAir("answer", private_link) as air:
        call(air.carol, NINA, speech(1), src=ALICE)
        time.sleep(1.0)
        n = len(call(air.link, ALICE, speech(1), src=NINA)["sent_frames"])
        air.quiet(air.carol)
        assert_private(air, (ALICE, NINA), {air.link: 1, air.carol: 1})
        assert_call(air.heard(air.carol)[0], NINA, ALICE, n)


@private_phase
@pytest.mark.needs_ambe
def test_private_at_once(private_link):
    """Two calls out and one in, at the same time, each with its own speech."""
    with LinkAir("at_once", private_link) as air:
        alice, carol, paul = (speech(6, name) for name in ("en_male", "de_female", "en_female"))
        sent = len(encode_pcm(alice))
        calls = [background(call, air.alice, NINA, alice), background(call, air.carol, OTTO, carol),
                 background(call, air.link, BOB, paul, src=PAUL)]
        for t in calls:
            t.join()
        air.quiet(air.bob, air.link)
        out = air.link.packets()
        # the link's capture knows one call at a time
        assert_private(air, (ALICE, CAROL, NINA, OTTO, PAUL, BOB), {air.bob: 1, air.link: len(air.heard(air.link))})
        assert_call(air.heard(air.bob)[0], PAUL, BOB, sent)
        assert len(out) == 2
        for packets, stations, pcm in zip(sorted(out, key=lambda p: p[0][5:8]), ((ALICE, NINA), (CAROL, OTTO)), (alice, carol)):
            assert_out(packets, *stations, sent)
            assert_speech(pcm, audio.decode("dmr", [f for d in packets[1:-1] for f in split_voice_burst(d[20:53])[0]]))
        assert_speech(paul, air.pcm(air.bob))
        assert len(air.private_log()) == 6, air.private_log()
        air.refused()


@private_phase
@pytest.mark.needs_ambe
@pytest.mark.parametrize("to", [NOBODY, 9001, 4001])
def test_private_undeliverable(private_link, to):
    """One line and one quench, also for the number of a mapped TG and a hotspot command."""
    with LinkAir(f"undeliverable_{to}", private_link) as air:
        call(air.link, to, speech(2), src=PAUL)
        time.sleep(HOLD)
        assert_private(air, (PAUL, to))
        assert len(dropped(air, "not reachable")) == 1 == len(air.private_log()), air.private_log()
        air.refused(to)


@phase("py-private-freedmr")
@pytest.mark.needs_ambe
def test_private_hops(private_link):
    """Too many hops: one line that has both stations, one quench."""
    with LinkAir("hops", private_link) as air:
        air.link.hops = 20
        try:
            call(air.link, BOB, speech(1), src=PAUL)
        finally:
            air.link.hops = 0
        time.sleep(HOLD)
        assert_private(air, (PAUL, BOB))
        assert len(dropped(air, "too many hops")) == 1 == len(air.private_log()), air.private_log()
        air.refused(BOB)


@phase("py-private-freedmr")
@pytest.mark.needs_ambe
def test_private_quenched(private_link):
    """The other end wants no more of a call: it ends with one line that has both stations."""
    with LinkAir("quenched", private_link) as air:
        t = background(call, air.alice, NINA, speech(4))
        air.on_air(air.link, 1.0)
        sid = air.link.raw_rx[0][1][16:20]
        air.link.bcsq(NINA, sid)
        time.sleep(0.2)
        n = len(air.link.raw_rx)
        air.link.bcsq(NINA, sid)
        t.join()
        time.sleep(HOLD)
        assert 5 < n == len(air.link.raw_rx), (n, len(air.link.raw_rx))
        assert_private(air, (ALICE, NINA), {air.link: 1})
        assert len(cut(air, "the other end wants no more of it (source quench)")) == 1, air.private_log()
        assert len(air.private_log()) == 3 and not [line for line in air.log() if "quench" in line and "cut" not in line], air.log()


@private_phase
@pytest.mark.needs_ambe
@pytest.mark.parametrize("sid", ["same", "new"])
def test_private_no_loop(private_link, sid):
    """The network sends the call back: it goes nowhere, and Alice stays where she is."""
    with LinkAir(f"no_loop_{sid}", private_link) as air:
        air.link.echo = sid
        try:
            sent = call(air.alice, NINA, speech(2))["sent_frames"]
            air.quiet(air.link)
        finally:
            air.link.echo = None
        assert_private(air, (ALICE, NINA), {air.link: 1})
        assert_call(air.heard(air.link)[0], ALICE, NINA, len(sent), slot=1)
        assert len(dropped(air, "not reachable")) == (sid == "new") and len(air.private_log()) == 2 + (sid == "new"), air.private_log()
        air.refused(*([NINA] if sid == "new" else []))
        time.sleep(HANG)
        air.again()
        call(air.bob, ALICE, speech(1))
        air.quiet(air.alice)
        assert_private(air, (ALICE, BOB, NINA), {air.alice: 1})


@private_phase
@pytest.mark.needs_ambe
def test_private_heard_on_link(private_link):
    """A station heard in a group call of the link is called there; the first connection that is
    up takes one heard nowhere, and a call from the link goes to no other network."""
    master = DmrMaster(62041, OTTO, 9101)
    try:
        with LinkAir("heard_on_link", private_link, master) as air:
            everyone = [air.alice, air.bob, air.carol, air.bob2, air.m17]
            air.link.send_pcm(speech(1), src=PAUL, tg=9001)
            time.sleep(HANG + 1)
            air.again()
            call(air.alice, PAUL, speech(1))
            time.sleep(HANG)
            call(air.alice, NOBODY, speech(1))
            air.quiet(master)
            assert_private(air, (ALICE, PAUL, NOBODY), {air.link: 1, master: 1}, group=everyone, talked=[PAUL])
            assert_call(air.heard(air.link)[0], ALICE, PAUL, slot=1)
            assert_call(air.heard(master)[0], ALICE, NOBODY)
            # both ways between the two networks
            time.sleep(1.0)
            air.again()
            call(master, PAUL, speech(1), src=OTTO)
            call(air.link, OTTO, speech(1), src=PAUL)
            time.sleep(HOLD)
            assert_private(air, (ALICE, PAUL, NOBODY, OTTO), group=everyone, talked=[PAUL])
            lines = dropped(air, "not reachable: it came in on a link")
            assert ["MMDVMClient.NET1 -> OpenBridge" in lines[0], "OpenBridge -> MMDVMClient.NET1" in lines[1]] == [True, True], lines
            air.refused(OTTO)
            # the first one down: the link takes the call
            master.go_down()
            time.sleep(HANG)
            air.again()
            call(air.alice, NOBODY, speech(1))
            air.quiet(air.link)
            assert_private(air, (ALICE, PAUL, NOBODY, OTTO), {air.link: 1}, group=everyone, talked=[PAUL])
    finally:
        master.go_down()
        master.close()


@private_phase
@pytest.mark.needs_ambe
def test_private_off(private_link):
    """PrivateCalls = false by a reload: nothing goes out, what comes in is quenched without a line."""
    with LinkAir("off", private_link) as air:
        with RELOAD.ini_changed("[OpenBridge]\nPrivateCalls = false\n"):
            call(air.alice, NINA, speech(1))
            call(air.link, BOB, speech(1), src=PAUL)
            call(air.link, 9001, speech(1), src=PAUL)
            time.sleep(HOLD)
            assert_private(air, (ALICE, NINA, PAUL, BOB))
            assert len(dropped(air, "not reachable")) == 1 == len(air.private_log()), air.private_log()
            air.refused(BOB, 9001)
            air.link.send_data(BOB, message(PAUL, BOB), src=PAUL)
            air.refused(BOB, 9001, BOB)
            assert_silent(air)
            assert not message_log(air), air.private_log()
            # group calls as ever
            air.again()
            air.link.send_pcm(speech(1), src=PAUL, tg=9001)
            air.quiet(air.bob)
            assert len(air.heard(air.bob)) == 1


@private_phase
@pytest.mark.needs_ambe
@pytest.mark.parametrize("way", ["out", "in"])
def test_private_reload_in_call(private_link, way):
    """A reload leaves a call as it is; one that switches PrivateCalls off ends it."""
    with LinkAir(f"reload_{way}", private_link) as air:
        caller, to, listener, src, slot = ((air.alice, NINA, air.link, ALICE, 1) if way == "out" else
                                           (air.link, BOB, air.bob, PAUL, 2))
        t = background(call, caller, to, speech(8), src=src)
        air.on_air(listener, 0.5)
        RELOAD.sighup()
        time.sleep(1.5)
        assert t.is_alive() and not cut(air, ""), air.private_log()
        with RELOAD.ini_changed("[OpenBridge]\nPrivateCalls = false\n"):
            t.join()
            time.sleep(HOLD)
        assert_private(air, (src, to), {listener: 1})
        s = air.heard(listener)[0]
        assert_call(s, src, to, slot=slot)
        assert 60 <= len(s.frames) < 300 and terminators(listener) == 1, len(s.frames)
        assert len(cut(air, "private calls were switched off")) == 1 and len(air.private_log()) == 3, air.private_log()
        air.refused(*([] if way == "out" else [to]))


TO_LINK, FROM_LINK = "MMDVM -> OpenBridge", "OpenBridge -> MMDVM"


def link_texts(test, link):
    """Grace by M17 and the radios behind the link"""
    return Texts(test, lambda name, *more: LinkAir(name, link, *more), (NINA, PAUL, GRACE))


@private_phase
@pytest.mark.needs_ambe
def test_private_message(private_link):
    """A message to the network with every preamble and the hotspot as the source repeater, and the
    acknowledgement back; one from the network, of which the hotspot gets one preamble. No quench."""
    with LinkAir("message", private_link) as air:
        sent, ack, answer = message(ALICE, NINA, 5, preambles=16), data_response(NINA, ALICE), message(NINA, ALICE, 3, "3/4", preambles=16)
        air.alice.send_data(NINA, sent)
        time.sleep(0.15)
        air.link.send_data(ALICE, ack, src=NINA)
        time.sleep(0.3)
        fd = air.link.dialect == FREEDMR
        assert_message(air.link, ALICE, NINA, sent, slot=1, rptr=NETWORK_ID if fd else ALICE, network=True)
        if fd:
            assert {(r[5]["source_rptr"], r[5]["source_server"]) for r in air.link.received("DMRE", since=air.link.since)} == {(ALICE, NETWORK_ID)}
        assert_message(air.alice, NINA, ALICE, ack)
        time.sleep(HOLD)
        air.alice.raw_rx = []
        air.link.send_data(ALICE, answer, src=NINA, new_stream_ids=True)
        time.sleep(HOLD)
        assert_message(air.alice, NINA, ALICE, answer)
        assert_private(air, (ALICE, NINA))
        assert_silent(air, air.alice, air.link)
        assert_lines(air, (TO_LINK, ALICE, NINA, ", data, 5 blocks, delivered"), (FROM_LINK, NINA, ALICE, ", data, 3 blocks, delivered"))
        air.refused()


@private_phase
@pytest.mark.needs_ambe
def test_private_message_refused(private_link):
    """To nobody, to the number of a mapped TG and encrypted: a line for each message and a quench for
    its stream."""
    with LinkAir("message_refused", private_link) as air:
        for to in (NOBODY, 9001):
            air.link.send_data(to, message(PAUL, to), src=PAUL)
        # another one of the same stream, right behind it
        air.link.send_data(BOB, message(PAUL, BOB, sap=9) * 2, src=PAUL)
        time.sleep(HOLD)
        assert_private(air, (PAUL, BOB, NOBODY, 9001))
        assert_silent(air, air.bob)
        assert_lines(air, *[("OpenBridge -> ?", PAUL, to, " dropped: not reachable") for to in (NOBODY, 9001)], *[(FROM_LINK, PAUL, BOB, " dropped: encrypted")] * 2)
        air.refused(NOBODY, 9001, BOB)


@private_phase
@pytest.mark.needs_ambe
def test_private_message_at_once(private_link):
    """The link has no timeslots: two messages out to one station, beside a call to it, and one in."""
    with LinkAir("message_at_once", private_link) as air:
        sent = {a: message(a, b, 25) for a, b in ((ALICE, NINA), (CAROL, NINA), (PAUL, BOB))}
        c = background(call, air.alice, NINA, speech(1), slot=1)
        jobs = [background(air.alice.send_data, NINA, sent[ALICE]), background(air.carol.send_data, NINA, sent[CAROL]),
                background(air.link.send_data, BOB, sent[PAUL], src=PAUL)]
        for t in jobs + [c]:
            t.join()
        time.sleep(HOLD)
        got = {}
        for p in air.link.data_packets(1):
            got.setdefault(p["sid"], []).append(p)
        assert sorted((p[0]["src"], [(b["dt"], b["burst"]) for b in p], [b["seq"] for b in p]) for p in got.values()) == [
            (a, sent[a], list(range(len(sent[a])))) for a in (ALICE, CAROL)]
        assert_message(air.bob, PAUL, BOB, sent[PAUL])
        assert_private(air, (ALICE, CAROL, PAUL, BOB, NINA), {air.link: 1})
        assert sorted(line.split("Private message ")[1] for line in message_log(air)) == sorted(
            f"{sides} from {CALLSIGNS[a]} ({a}) to {CALLSIGNS[b]} ({b}), data, 25 blocks, delivered"
            for sides, a, b in ((TO_LINK, ALICE, NINA), (TO_LINK, CAROL, NINA), (FROM_LINK, PAUL, BOB)))
        air.refused()


@private_phase
@pytest.mark.needs_ambe
def test_private_message_m17(private_link):
    """Texts of the network's radio to an M17 station and back, with the acknowledgements; to two radios
    at once; one that nobody confirms."""
    with link_texts("message_m17", private_link) as t:
        nina, paul = Radio(t.air.link, GRACE, slot=1), Radio(t.air.link, GRACE, slot=1)
        nina.me, paul.me = NINA, PAUL
        nina.send = lambda bursts: t.air.link.send_data(GRACE, bursts, src=NINA)
        paul.send = lambda bursts: t.air.link.send_data(GRACE, bursts, src=PAUL)
        nina.write(SMILE, number=9)
        p, ack = nina.wait(), nina.wait()
        assert p and p["response"] == 0x08 and ack and ack.get("tms_ack") and ack["number"] == 9, (p, ack)
        assert_paced(p)
        nina.respond(ack)
        time.sleep(HOLD)
        for radio in (nina, paul):
            sms(t.grace, CALLSIGNS[radio.me], SMILE)
        for radio in (nina, paul):
            p = radio.wait()
            assert p and p["text"] == SMILE and p["port"] == 4007, p
            assert_paced(p)
            radio.respond(p)
        time.sleep(HOLD)
        sms(t.grace, CALLSIGNS[PAUL])
        tries = [paul.wait() for _ in range(3)]
        assert all(tries) and [p["text"] for p in tries] == [TEXT] * 3, tries
        assert not paul.wait(7)
        t.air.refused()
        n = len(SMILE)
        t.check([SMILE], to_m17(f"{n} characters, delivered", NINA, "OpenBridge"), to_dmr(CONFIRMED, NINA, n, "OpenBridge"),
                to_dmr(CONFIRMED, PAUL, n, "OpenBridge"), to_dmr(UNCONFIRMED, PAUL, side="OpenBridge"), but=[t.air.link], sender=NINA)


@phase("py-private-freedmr")
@pytest.mark.needs_ambe
def test_private_message_quenched(private_link):
    """The other end wants no more of a message, and of a text: nothing follows, one line for each."""
    with link_texts("message_quenched", private_link) as t:
        air = t.air
        def quench():
            time.sleep(1.0)
            air.link.bcsq(NINA, bytes.fromhex(air.link.data_packets(1)[-1]["sid"]))
            time.sleep(0.2)
            return len(air.link.data_packets(1))
        job = background(air.alice.send_data, NINA, message(ALICE, NINA, 40))
        n = quench()
        job.join()
        assert 10 < n == len(air.link.data_packets(1)), n
        time.sleep(HOLD)
        sms(t.grace, CALLSIGNS[NINA], TEXT * 12)
        n = quench()
        time.sleep(7)
        assert n == len(air.link.data_packets(1)), n
        assert got_packets(air) == {}
        assert_private(air, (ALICE, NINA, GRACE))
        why = "dropped: the other end wants no more of it (source quench)"
        assert_lines(air, (TO_LINK, ALICE, NINA, " " + why), ("M17 -> OpenBridge", DL1GGG, NINA, f", {12 * len(TEXT)} characters, {why}"))
        assert not [line for line in air.log() if "quench" in line and "essage" not in line], air.log()


@phase("py-private-freedmr")
@pytest.mark.needs_ambe
def test_private_message_quenched_late(private_link):
    """The quench comes after the radio's response, while its TMS acknowledgement is waited for: the text
    is over, the one behind it still goes out."""
    with link_texts("message_quenched_late", private_link) as t:
        radio = Radio(t.air.link, GRACE, slot=1)
        radio.me = NINA
        radio.send = lambda bursts: t.air.link.send_data(GRACE, bursts, src=NINA)
        for text in (SMILE, TEXT):
            sms(t.grace, CALLSIGNS[NINA], text)
        for text in (SMILE, TEXT):
            p = radio.wait()
            assert p and p["text"] == text, p
            sid = bytes.fromhex(t.air.link.data_packets(1)[-1]["sid"])
            radio.respond(p)
            time.sleep(1.0)
            t.air.link.bcsq(NINA, sid)      # with the second one no text is left
        time.sleep(HOLD)
        assert t.air.admin.cmd("status")
        t.check([], to_dmr(CONFIRMED, NINA, len(SMILE), "OpenBridge"), to_dmr(CONFIRMED, NINA, side="OpenBridge"), but=[t.air.link])


@phase("py-private-freedmr")
@pytest.mark.needs_ambe
def test_private_message_hops(private_link):
    """Too many hops, a stream ID in every packet: one line."""
    with LinkAir("message_hops", private_link) as air:
        air.link.hops = 20
        try:
            sent = message(PAUL, BOB)
            air.link.send_data(BOB, sent, src=PAUL, new_stream_ids=True)
        finally:
            air.link.hops = 0
        time.sleep(HOLD)
        assert_private(air, (PAUL, BOB))
        assert_silent(air)
        assert_lines(air, ("OpenBridge -> ?", PAUL, BOB, " dropped: too many hops"))
        air.refused(*[BOB] * len(sent))


@private_phase
@pytest.mark.needs_ambe
@pytest.mark.parametrize("sid", ["same", "new"])
def test_private_message_no_loop(private_link, sid):
    """The network sends a message, a text and our acknowledgements back: nothing is delivered or answered again."""
    with link_texts(f"message_no_loop_{sid}", private_link) as t:
        air = t.air
        radio = Radio(air.link, GRACE, slot=1)
        radio.me = NINA
        radio.send = lambda bursts: air.link.send_data(GRACE, bursts, src=NINA)
        air.link.echo = sid
        try:
            sent = message(ALICE, NINA)
            air.alice.send_data(NINA, sent)
            time.sleep(HOLD)
            text = f"Echo {sid}"    # the same one again within 30 s would be a repeat
            radio.write(text)
            assert radio.wait()["response"] == 0x08 and radio.wait()["tms_ack"]
            time.sleep(HOLD)
            sms(t.grace, CALLSIGNS[NINA])
            p = radio.wait()
            assert p and p["text"] == TEXT, p
            radio.respond(p)
            assert not radio.wait(7)
        finally:
            air.link.echo = None
        assert got_packets(air) == {t.grace: m17_packets(CALLSIGNS[NINA], DL1GGG, text)}
        assert_silent(air, air.link)
        assert_private(air, (ALICE, NINA, GRACE))
        back = [line for line in message_log(air) if "OpenBridge -> OpenBridge" in line]
        assert (3 <= len(back) <= 4 if sid == "new" else not back) and len(message_log(air)) == 3 + len(back), message_log(air)


@phase("py-private-freedmr")
@pytest.mark.needs_ambe
@pytest.mark.slow
def test_private_link_silent(private_link):
    """A FreeDMR end without keepalives for a minute is down: nothing is called through it."""
    private_link.keepalives = False
    try:
        time.sleep(65)
        with LinkAir("silent", private_link) as air:
            call(air.alice, NINA, speech(1))
            time.sleep(HOLD)
            assert_private(air, (ALICE, NINA))
            assert len(dropped(air, "not reachable")) == 1, air.private_log()
            private_link.bcka()
            time.sleep(HANG)
            air.again()
            call(air.alice, NINA, speech(1))
            air.quiet(air.link)
            assert_private(air, (ALICE, NINA), {air.link: 1})
    finally:
        private_link.keepalives = True


@phase("py-private-freedmr")
@pytest.mark.needs_ambe
def test_private_zz_stun(private_link):
    """Last in the phase: the stun ends the call going out, and nothing goes to the link any more."""
    with LinkAir("stun", private_link) as air:
        t = background(call, air.alice, NINA, speech(3))
        air.on_air(air.link, 1.0)
        air.link.bcst()
        time.sleep(0.2)
        since = time.monotonic()
        t.join()
        assert len(cut(air, "the connection to the network went down")) == 1 and len(air.private_log()) == 3, air.private_log()
        time.sleep(HANG)
        call(air.alice, NINA, speech(1))
        call(air.link, BOB, speech(1), src=PAUL)
        time.sleep(HOLD)
        assert_private(air, (ALICE, NINA, PAUL, BOB), {air.link: 1})
        assert len(dropped(air, "not reachable")) == 1 == len(dropped(air, "the other end stunned the link")), air.private_log()
        air.link.send_data(BOB, message(PAUL, BOB), src=PAUL, new_stream_ids=True)
        time.sleep(HOLD)
        assert_lines(air, ("OpenBridge -> ?", PAUL, BOB, " dropped: the other end stunned the link"))
        assert not air.link.received(since=since), air.link.received(since=since)


# ------------------------------------------------------------------ last: the link changes for good


@phase("py-classic", "py-long")
@pytest.mark.needs_ambe
def test_py_zz_auto_upgrade_on_bcka(urfd_side, peer):
    """Last in the phase: a BCKA from the peer turns the link FreeDMR; urfd then sends
    DMRE v5 (89 bytes, BLAKE2b with the 20 byte key) and its own BCKA."""
    rxA, rxB, dx = urfd_side
    mark = LogMark()
    peer.bcka()
    time.sleep(0.5)
    log = mark.new(until="the link turns FreeDMR")
    pcm = fixture(3)
    t0 = time.monotonic()
    (c,) = capture([peer], lambda: dx.send_pcm(pcm))
    rx = peer.received(since=t0 - 1)
    de = [r for r in rx if r[3] == "DMRE"]
    extra = {"log": [l for l in log.splitlines() if "OpenBridge" in l], "kinds": sorted({r[3] for r in rx}),
             "dmre": len(de), "dmre_auth": all(r[4] for r in de), "versions": sorted({r[5].get("ver") for r in de}),
             "bcka_auth": [r[4] for r in rx if r[3] == "BCKA"]}
    check("py_upgrade_tx", pcm, c, floors.get("dstar_dmr_tandem"), extra)
    assert "the link turns FreeDMR" in log, extra
    assert de and extra["dmre_auth"] and extra["versions"] == [5], extra
    assert not [r for r in rx if r[3] == "DMRD"], extra

