"""DMR e2e tests against urfd-a: MMDVM/Homebrew master (UDP 62030) and DMR+ (UDP 8880).

Talkgroups on urfd-a ([MMDVM] TGs = auto + TG lines): 9001 -> A (transcoded),
9002 -> B, 262 -> D (not transcoded, DMR/YSF/NXDN), 4026 -> Z (echo, TS2),
4019 -> S (TS1). Legacy 4001-4026 private calls link a module XLX style (TG9).

PESQ floors: the DMR codec's own loopback (vocoder enc+dec through the reference
codec plugin) gives 3.05 on en_male; the test measures it again for the very fixture it
sends and compares against that. A bit-exact path (module D) decodes to exactly
the loopback, so its floor is loopback - 0.1 (alignment of the start). On the
transcoded module A tcd runs DmrGainMode=on (AGC and gain through b2 in the
bitstream, no re-encode), so the floor is loopback - 0.5. The echo (Z) is a
decode/re-encode tandem (2.77 for dstar->dmr), floor 2.4.

urfd keeps a stream open for 1.6 s after its last packet, also after a DMR
terminator (STREAM_TIMEOUT, PacketStream.h): every test waits for that before the
next transmission on the module.
"""
import json
import os
import threading
import time

import numpy as np
import pytest

import audio
import floors
from base import Admin, ConnectError, last_heard
from clients.dmr import (MMDVMClient, DMRPlusClient, encode_pcm, voice_lc, data_burst, full_lc,
                         VOICE_LC_HEADER_CRC_MASK, DT_VOICE_LC_HEADER, SYNC_MS_DATA)

HOST = os.environ.get("URFD_A", "172.30.0.10")
OUT = "/e2e/out/results/dmr"
HOLD = 1.9  # STREAM_TIMEOUT 1.6 s + margin

# repeater ids that may be logged in at the same time (a login replaces a silent one of the same raw id)
USERS = {
    1234001: ("DL1AAA", "secret", "Alice"),
    1234002: ("DL1BBB", "secret", "Bob"),
    1234003: ("DL1CCC", "secret", "Carol"),
    1234004: ("DL1DDD", "secret", "Dave"),
}


def save(test, data, pcm=None):
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, test + ".json"), "w") as f:
        json.dump(data, f, indent=1, default=lambda o: o.item() if hasattr(o, "item") else str(o))
    if pcm is not None and len(pcm):
        audio.save_wav(os.path.join(OUT, test + ".wav"), pcm)


def fixture(seconds=8, name="en_male"):
    p = audio.load_fixture(name)
    return p[: int(seconds * audio.FS)] if seconds else p


_baseline = {}


def loopback_pesq(pcm):
    key = len(pcm)
    if key not in _baseline:
        frames = encode_pcm(pcm)
        _baseline[key] = audio.quality(pcm, audio.decode("dmr", frames))["pesq"]
    return _baseline[key]


def mk(dmrid, module="D", **kw):
    cs, pw, _ = USERS.get(dmrid, ("DL1EEE", "x", ""))
    kw.setdefault("password", pw)
    return MMDVMClient(HOST, dmrid=dmrid, callsign=cs, module=module, **kw)


class Session:
    """Log in (and link) a set of clients, log them out at the end."""

    def __init__(self, *clients, link=True):
        self.c = clients
        self.do_link = link

    def __enter__(self):
        for c in self.c:
            r = c.login()
            assert r == "ok", f"{c.repeater_id}: {r}"
        if self.do_link:
            for c in self.c:
                c.link(wait=0.05)
            time.sleep(HOLD)
        return self.c

    def __exit__(self, *a):
        for c in self.c:
            try:
                c.disconnect()
            except Exception:
                pass
        time.sleep(0.2)


def burst_jitter(raw):
    t = [x[0] for x in raw if ((x[1][15] >> 4) & 3) in (0, 1)]
    if len(t) < 3:
        return None, None
    g = np.diff(t) * 1000
    return round(float(np.percentile(np.abs(g - 60), 95)), 1), round(float(g.max()), 1)


def transmit(sender, receivers, pcm, quiet=1.5, **kw):
    for r in receivers:
        r.raw_rx = []
        r.start_capture()
    info = sender.send_pcm(pcm, **kw)
    for r in receivers:
        r.wait_quiet(quiet, timeout=len(pcm) / audio.FS + 15)
    caps = [r.stop_capture() for r in receivers]
    return info, caps


def longest(cap):
    return max(cap.streams, key=lambda s: len(s.frames)) if cap.streams else None


def audio_result(test, pcm, cap, recv=None, extra=None, floor=None):
    deg = cap.pcm()
    q = audio.quality(pcm, deg, label=test)
    base = loopback_pesq(pcm)
    res = {"test": test, "quality": q, "loopback_pesq": base, "summary": cap.summary(), "pesq_floor": floor}
    if recv is not None:
        j95, jmax = burst_jitter(recv.raw_rx)
        res["burst_jitter_ms_p95"], res["burst_gap_max_ms"] = j95, jmax
    if extra:
        res.update(extra)
    save(test, res, deg)
    return q, res


def check_audio(q, floor):
    assert q.get("ok"), q
    assert q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q


def peers(admin):
    r = admin.cmd("mmdvm_peer_list")
    return r.get("peers", []) if r else []


@pytest.fixture(scope="module")
def admin():
    return Admin(HOST)


# ------------------------------------------------------------------ login

def test_login_ok(admin):
    c = mk(1234001, autolink=False)
    try:
        r = c.login()
        assert r == "ok", r
        c.ping_interval = 1.0
        time.sleep(3)
        ps = [p for p in peers(admin) if p["ip"] == os.environ.get("RUNNER_IP")]
        res = {"login": r, "pongs": c.pongs, "pong_payload": [p.hex() for p in c.pong_payloads],
               "salt": c.salt.hex(), "peers": ps}
        save("login_ok", res)
        assert c.pongs >= 2
        mine = [p for p in ps if p["callsign"].startswith("DL1AAA")]
        assert mine, ps
        info = mine[-1].get("peer_info", {})
        assert info.get("callsign") == "DL1AAA" and info.get("softwareId", "").startswith("20260101"), info
        # MSTPONG carries the repeater id: MMDVMHost ignores it, but it should be big endian like everything else
        res["pong_id_big_endian"] = c.pong_payloads[-1] == (1234001).to_bytes(4, "big")
        save("login_ok", res)
    finally:
        c.disconnect()


def test_login_wrong_password():
    c = mk(1234002, password="wrong", autolink=False)
    try:
        r = c.login()
        save("login_wrong_password", {"login": r})
        assert r == "nak:RPTK", r
    finally:
        c.stop()


def test_login_unknown_id():
    """1234999 is not in dmrid.dat; 1234006 is, but has no [MMDVM] password."""
    c = MMDVMClient(HOST, dmrid=1234999, password="secret", autolink=False)
    d = MMDVMClient(HOST, dmrid=1234006, callsign="DL1FFF", password="secret", autolink=False)
    try:
        r1 = c.login(timeout=2.0)
        r2 = d.login(timeout=2.0)
        save("login_unknown_id", {"unknown_in_db": r1, "no_password_configured": r2})
        assert r1 != "ok" and r2 != "ok", (r1, r2)
        assert r2 == "nak:RPTK", r2
        # an RPTL with an id urfd can't resolve gets MSTNAK (finding DMR-4), or MMDVMHost
        # retries forever instead of reporting a refused login
        assert r1 == "nak:RPTL", r1
    finally:
        c.stop()
        d.stop()


def test_ping_unknown():
    """A hotspot that urfd does not know (any more, after a restart) is told so: MMDVMHost logs in again then."""
    c = mk(1234002, autolink=False)
    ping = b"RPTPING" + c._id()
    try:
        c.start()
        c.send(ping)
        r = c._expect(2.0)
        assert r and r.startswith(b"MSTNAK"), r
        assert c.login() == "ok"
        n = c.pongs
        c.send(ping)
        assert c._expect(1.0) is None and c.pongs == n + 1
    finally:
        c.disconnect()


@pytest.mark.needs_ambe
def test_login_extended_id(admin):
    """A 9 digit hotspot id (base 1234001 + 01) logs in with the base id's password,
    and gets its own raw id back in the DMRD repeater field."""
    hs = MMDVMClient(HOST, dmrid=1234001, repeater_id=123400101, callsign="DL1AAA", password="secret", module="D")
    rx = mk(1234002, module="D")
    with Session(hs, rx):
        pcm = fixture(3)
        info, (cap_rx,) = transmit(hs, [rx], pcm)
        # and the other way round: the 9 digit hotspot receives
        info2, (cap_hs,) = transmit(rx, [hs], pcm)
        s1, s2 = longest(cap_rx), longest(cap_hs)
        res = {"rx_from_ext": cap_rx.summary(), "ext_rx": cap_hs.summary(),
               "rptr_ids_seen_by_ext": sorted({int.from_bytes(p[1][11:15], "big") for p in hs.raw_rx})}
        save("login_extended_id", res)
        assert s1 and s1.meta["lc_src"] == 1234001 and s1.src == "DL1AAA"
        assert s2 and len(s2.frames) > 100
        assert res["rptr_ids_seen_by_ext"] == [123400101]


def node_ids(callsign):
    """The ids of a callsign's MMDVM hotspots in the WebSocket snapshot."""
    import asyncio
    import json
    import websockets

    def find(o):
        if isinstance(o, dict):
            if isinstance(o.get("links"), list):
                return o["links"]
            for v in o.values():
                r = find(v)
                if r is not None:
                    return r
        return None

    async def go():
        async with websockets.connect(f"ws://{HOST}:10102", open_timeout=5) as ws:
            links = None
            while links is None:
                links = find(json.loads(await asyncio.wait_for(ws.recv(), 5)))
            return links
    return [n["id"] for n in asyncio.run(go()) if n["callsign"].startswith(callsign) and n["protocol"] == "MMDVM"]


@pytest.mark.needs_ambe
def test_login_same_id_twice(admin):
    """Two hotspots with one id (as on xlxd): both stay linked, hear a third one and each other,
    and are two nodes for the dashboard."""
    a = mk(1234001, module="D")
    b = mk(1234001, module="D")
    tx = mk(1234002, module="D")
    with Session(a, b, tx):
        time.sleep(6)       # each pinged at least once more
        listed = [p for p in peers(admin) if p["callsign"].startswith("DL1AAA")]
        ids = node_ids("DL1AAA")
        pcm = fixture(2)
        _, (cap_a, cap_b) = transmit(tx, [a, b], pcm)
        _, (cap_ab,) = transmit(a, [b], pcm)
        res = {"listed": len(listed), "ids": ids, "a": cap_a.summary(), "b": cap_b.summary(), "a_to_b": cap_ab.summary(),
               "naks": [a.naks_after_login, b.naks_after_login], "closed": [a.closed_by_master, b.closed_by_master]}
        save("login_same_id_twice", res)
        assert len(listed) == 2, listed
        assert len(set(ids)) == 2, ids
        for cap in (cap_a, cap_b, cap_ab):
            s = longest(cap)
            assert s and len(s.frames) > 80, res
        assert res["naks"] == [0, 0] and res["closed"] == [False, False]


def test_login_same_id_replaces_silent(admin):
    """A hotspot gone silent (its port changed at the router): the login from the new port
    takes over its entry and its modules."""
    old = mk(1234001, module="D", ping_interval=3600)
    new = mk(1234001, module="D", autolink=False)
    try:
        assert old.login() == "ok"
        old.link(wait=0.05)
        time.sleep(32)
        before = [p for p in peers(admin) if p["callsign"].startswith("DL1AAA")]
        assert new.login() == "ok"
        after = [p for p in peers(admin) if p["callsign"].startswith("DL1AAA")]
        save("login_same_id_replaces_silent", {"before": before, "after": after})
        assert len(before) == 1 and len(after) == 1, (before, after)
        assert "D" in after[0].get("ts2", "") and after[0]["ts2"] == before[0].get("ts2"), (before, after)
    finally:
        new.disconnect()
        old.disconnect()


def test_login_open_user():
    """1234005 has an empty password: any password is accepted."""
    c = MMDVMClient(HOST, dmrid=1234005, callsign="DL1EEE", password="anything-at-all", autolink=False)
    try:
        r = c.login()
        save("login_open_user", {"login": r})
        assert r == "ok", r
    finally:
        c.disconnect()


def test_rpto_options():
    c = mk(1234003, autolink=False, send_options="TS1=;TS2=262")
    try:
        r = c.login()
        save("login_options", {"login": r})
        assert r == "ok", r
    finally:
        c.disconnect()


def static_hotspot(options):
    """A hotspot that links nothing itself: its modules come from the options (RPTO)."""
    return mk(1234001, module="D", autolink=False, send_options=options)


@pytest.mark.needs_ambe
def test_static_tgs_from_options(admin):
    """urfd 4.41.0: TS1=4019;TS2=262,9001 links S on TS1 and D and A on TS2 at login,
    without a key-up; each module comes on its slot with its TG. The admin's
    mmdvm_peer_list names every module of each slot (4.41.1)."""
    hs = static_hotspot("TS1=4019;TS2=262,9001;DIAL=0")
    tx_s, tx_d, tx_a = mk(1234002, module="S", slot=1), mk(1234003, module="D"), mk(1234004, module="A")
    with Session(hs, link=False), Session(tx_s, tx_d, tx_a):
        res = {}
        me = [p for p in peers(admin) if (p.get("callsign") or "").strip() == "DL1AAA"]
        res["peer"] = me
        assert me and me[0].get("ts1") == "S" and me[0].get("ts2") == "DA", me
        for name, tx in (("S", tx_s), ("D", tx_d), ("A", tx_a)):
            _, (cap,) = transmit(tx, [hs], fixture(3))
            s = longest(cap)
            res[name] = cap.summary()
            res[name + "_meta"] = s.meta if s else None
            time.sleep(HOLD)
        save("static_tgs_from_options", res)
        for name, slot, tg in (("S", 1, 4019), ("D", 2, 262), ("A", 2, 9001)):
            m = res[name + "_meta"]
            assert m and m["slot"] == slot and m["dst_id"] == tg, res


@pytest.mark.needs_ambe
def test_static_tgs_one_call_per_slot():
    """Two static modules on TS2: while D talks, a call on A does not go out on the
    slot (no mixing); 5 s after D's end (MMDVM_SLOT_HANGTIME) A gets it."""
    hs = static_hotspot("TS2=262,9001")
    tx_d, tx_a = mk(1234003, module="D"), mk(1234004, module="A")
    with Session(hs, link=False), Session(tx_d, tx_a):
        hs.raw_rx = []
        hs.start_capture()
        th = threading.Thread(target=tx_d.send_pcm, args=(fixture(4),))
        th.start()
        time.sleep(0.5)
        tx_a.send_pcm(fixture(2, "de_female"))       # while D talks
        th.join()
        hs.wait_quiet(1.5, timeout=15)
        cap = hs.stop_capture()
        busy = [s for s in cap.streams if len(s.frames) > 0]
        time.sleep(6)                                # past the hang time
        _, (cap2,) = transmit(tx_a, [hs], fixture(3))
        later = longest(cap2)
        res = {"while_busy": cap.summary(), "after_hang": cap2.summary()}
        save("static_tgs_one_call_per_slot", res)
        assert [s.meta["dst_id"] for s in busy] == [262], res
        assert later and len(later.frames) > 100 and later.meta["dst_id"] == 9001 and later.meta["slot"] == 2, res


@pytest.mark.needs_ambe
def test_static_tgs_reply_holds_slot():
    """The hotspot's own call holds its slot: a call on another static module that
    starts during it or within the hang time does not come out on the slot."""
    hs = static_hotspot("TS2=262,9001")
    rx_d, tx_a = mk(1234003, module="D"), mk(1234004, module="A")
    with Session(hs, link=False), Session(rx_d, tx_a):
        hs.raw_rx = []
        hs.start_capture()
        th = threading.Thread(target=hs.send_pcm, args=(fixture(3),), kwargs={"tg": 262, "slot": 2})
        th.start()
        time.sleep(0.5)
        tx_a.send_pcm(fixture(2, "de_female"))       # while the hotspot talks on D
        th.join()
        time.sleep(0.5)
        tx_a.send_pcm(fixture(1, "de_female"))       # within the hang time
        hs.wait_quiet(1.5, timeout=15)
        cap = hs.stop_capture()
        got = [s for s in cap.streams if len(s.frames) > 0]
        save("static_tgs_reply_holds_slot", {"hotspot_got": cap.summary()})
        assert not got, cap.summary()


@pytest.mark.needs_ambe
def test_static_tgs_with_dynamic_and_unlink():
    """A key-up on another TG adds a dynamic module next to the static ones; TG 4000
    drops it, the static one stays."""
    hs = static_hotspot("TS2=262")
    tx_d, tx_a = mk(1234003, module="D"), mk(1234004, module="A")
    with Session(hs, link=False), Session(tx_d, tx_a):
        hs.link(9001, slot=2, wait=HOLD)             # dynamic A on TS2
        _, (cap_a,) = transmit(tx_a, [hs], fixture(3))
        time.sleep(HOLD + 5)
        _, (cap_d,) = transmit(tx_d, [hs], fixture(3))
        time.sleep(HOLD + 5)
        hs.unlink(slot=2, wait=HOLD)
        _, (cap_a2,) = transmit(tx_a, [hs], fixture(2))
        time.sleep(HOLD)
        _, (cap_d2,) = transmit(tx_d, [hs], fixture(3))
        sa, sd, sa2, sd2 = longest(cap_a), longest(cap_d), longest(cap_a2), longest(cap_d2)
        res = {"A_dynamic": cap_a.summary(), "D_static": cap_d.summary(),
               "A_after_4000": cap_a2.summary(), "D_after_4000": cap_d2.summary()}
        save("static_tgs_with_dynamic", res)
        assert sa and len(sa.frames) > 100 and sa.meta["dst_id"] == 9001, res
        assert sd and len(sd.frames) > 100 and sd.meta["dst_id"] == 262, res
        assert sa2 is None or len(sa2.frames) == 0, res
        assert sd2 and len(sd2.frames) > 100 and sd2.meta["dst_id"] == 262, res


def dl1aaa(admin):
    me = [p for p in peers(admin) if (p.get("callsign") or "").strip() == "DL1AAA"]
    return me[0] if me else {}


@pytest.mark.needs_ambe
def test_dynamic_module_expires(admin):
    """urfd 4.42.0, [MMDVM] DynamicTimeout = 1 on urfd-a: the dynamic module unlinks
    after 1 min without a call of the hotspot on it, incoming calls do not keep it;
    the static one stays. mmdvm_peer_list gives the module and the seconds left."""
    hs = static_hotspot("TS2=262")
    tx_a, tx_d = mk(1234004, module="A"), mk(1234003, module="D")
    with Session(hs, link=False), Session(tx_a, tx_d):
        hs.link(9001, slot=2, wait=HOLD)             # dynamic A on TS2
        p0 = dl1aaa(admin)
        time.sleep(30)
        _, (cap_in,) = transmit(tx_a, [hs], fixture(3))   # incoming: does not keep it
        time.sleep(35)                               # past the minute
        p1 = dl1aaa(admin)
        _, (cap_a,) = transmit(tx_a, [hs], fixture(2))
        time.sleep(HOLD)
        _, (cap_d,) = transmit(tx_d, [hs], fixture(3))
        res = {"peer_linked": p0, "peer_after": p1, "A_incoming": cap_in.summary(),
               "A_after_expiry": cap_a.summary(), "D_static": cap_d.summary()}
        save("dynamic_module_expires", res)
        assert p0.get("ts2") == "DA" and p0.get("ts2_dynamic") == "A", res
        assert 50 <= p0.get("ts2_left", 0) <= 60 and p0.get("ts2_expires", 0) > 0, res
        si = longest(cap_in)
        assert si and len(si.frames) > 100 and si.meta["dst_id"] == 9001, res
        assert p1.get("ts2") == "D" and "ts2_dynamic" not in p1, res
        sa, sd = longest(cap_a), longest(cap_d)
        assert sa is None or len(sa.frames) == 0, res
        assert sd and len(sd.frames) > 100 and sd.meta["dst_id"] == 262, res


@pytest.mark.needs_ambe
def test_dynamic_module_kept_by_own_call(admin):
    """The hotspot's own call on its dynamic module starts the time again, counted
    from the end of the call."""
    hs = static_hotspot("TS2=262")
    rx_a = mk(1234004, module="A")
    with Session(hs, link=False), Session(rx_a):
        hs.link(9001, slot=2, wait=HOLD)
        time.sleep(40)
        hs.send_pcm(fixture(5), tg=9001, slot=2)     # own call, ends ~47 s after the link
        time.sleep(HOLD + 1)
        p_end = dl1aaa(admin)
        time.sleep(30)                               # ~80 s after the link
        p_later = dl1aaa(admin)
        res = {"after_call": p_end, "later": p_later}
        save("dynamic_module_kept_by_own_call", res)
        assert p_end.get("ts2_dynamic") == "A" and p_end.get("ts2_left", 0) >= 50, res
        assert p_later.get("ts2_dynamic") == "A" and 20 <= p_later.get("ts2_left", 0) <= 32, res


def test_admin_tg_ttl_expires(admin):
    """urfd 4.42.0: a TG the admin adds to the MMDVM server expires after its ttl
    (it stayed until a restart before)."""
    tg = 9777
    r = admin.cmd("mmdvm_tg_add", tg=tg, module="B", ts=2, ttl=5)
    listed = [m for m in admin.cmd("mmdvm_tg_list").get("mappings", []) if m.get("tg") == tg]
    time.sleep(8)
    after = [m for m in admin.cmd("mmdvm_tg_list").get("mappings", []) if m.get("tg") == tg]
    save("admin_tg_ttl_expires", {"add": r, "listed": listed, "after": after})
    if after:
        admin.cmd("mmdvm_tg_remove", tg=tg)
    assert r.get("status") == "ok", r
    assert listed and 0 < listed[0]["remaining"] <= 5, listed
    assert not after, after


@pytest.mark.needs_ambe
def test_dynamic_on_mmdvmclient_primary_tg(admin):
    """urfd 4.42.1: a TG the [MMDVM] server does not map but urfd-a's MMDVMClient
    link booked on the admin page as a module's primary TG (as a TG booked on
    BrandMeister) links the hotspot's slot to that module; a secondary (RX only)
    TG of the link does not."""
    tg_p, tg_s = 9555, 9556
    r1 = admin.cmd("tg_add", protocol="mmdvmclient", tg=tg_p, module="B", ts=2, ttl=300)   # B: no TG on the link, primary
    r2 = admin.cmd("tg_add", protocol="mmdvmclient", tg=tg_s, module="D", ts=1, ttl=300)   # D has TG9010: secondary
    try:
        time.sleep(6)    # the link logs in again after a booking; urfd-a takes its TGs every second
        listed = {m["tg"]: m for m in admin.cmd("tg_list").get("mappings", []) if m.get("tg") in (tg_p, tg_s)}
        hs = static_hotspot("TS1=;TS2=")
        tx_b = mk(1234004, module="B")
        with Session(hs, link=False), Session(tx_b):
            hs.link(tg_p, slot=2, wait=HOLD)
            p_primary = dl1aaa(admin)
            _, (cap_b,) = transmit(tx_b, [hs], fixture(3))
            time.sleep(HOLD)
            hs.link(tg_s, slot=1, wait=HOLD)
            p_secondary = dl1aaa(admin)
        res = {"add": [r1, r2], "listed": listed, "primary": p_primary, "secondary": p_secondary,
               "B": cap_b.summary()}
        save("dynamic_on_mmdvmclient_primary_tg", res)
        assert r1.get("status") == "ok" and r2.get("status") == "ok", res
        assert listed[tg_p]["primary"] and not listed[tg_s]["primary"], res
        assert p_primary.get("ts2_dynamic") == "B", res
        sb = longest(cap_b)
        assert sb and len(sb.frames) > 100 and sb.meta["dst_id"] == tg_p and sb.meta["slot"] == 2, res
        assert "ts1" not in p_secondary and "ts1_dynamic" not in p_secondary, res
    finally:
        admin.cmd("tg_remove", protocol="mmdvmclient", tg=tg_p)
        admin.cmd("tg_remove", protocol="mmdvmclient", tg=tg_s)


@pytest.mark.needs_ambe
def test_static_tgs_private_call_keeps_tg():
    """A private call to an ID that maps to no module (parrot 9990) does not change the
    TG a static module answers on (review of 4.41.0)."""
    hs = static_hotspot("TS2=262")
    tx_d = mk(1234003, module="D")
    with Session(hs, link=False), Session(tx_d):
        hs.link(9990, slot=2, private=True, wait=HOLD)
        _, (cap,) = transmit(tx_d, [hs], fixture(3))
        s = longest(cap)
        save("static_tgs_private_call", {"summary": cap.summary()})
        assert s and len(s.frames) > 100 and s.meta["dst_id"] == 262 and not s.meta.get("private"), s.meta if s else None


@pytest.mark.needs_ambe
def test_static_tgs_long_own_call_hang():
    """The hang time after the hotspot's own call counts from its last packet: after
    an 8 s call on D a call on A 1 s later stays off the slot (review of 4.41.0)."""
    hs = static_hotspot("TS2=262,9001")
    rx_d, tx_a = mk(1234003, module="D"), mk(1234004, module="A")
    with Session(hs, link=False), Session(rx_d, tx_a):
        hs.send_pcm(fixture(8), tg=262, slot=2)
        time.sleep(1.0)
        _, (cap,) = transmit(tx_a, [hs], fixture(2, "de_female"))
        got = [s for s in cap.streams if len(s.frames) > 0]
        save("static_tgs_long_own_call_hang", {"hotspot_got": cap.summary()})
        assert not got, cap.summary()


@pytest.mark.needs_ambe
def test_static_tgs_bad_options_ignored():
    """TGs that map to no module, words and a module given twice are left out;
    the login still succeeds and the valid TG links."""
    hs = static_hotspot("TS1=12345,abc;TS2=262,262")
    tx_d = mk(1234003, module="D")
    with Session(hs, link=False), Session(tx_d):
        _, (cap,) = transmit(tx_d, [hs], fixture(3))
        s = longest(cap)
        save("static_tgs_bad_options", {"summary": cap.summary()})
        assert s and len(s.frames) > 100 and s.meta["slot"] == 2 and s.meta["dst_id"] == 262


def test_logout_rptcl(admin):
    """MMDVMHost logs out with RPTCL + id (9 bytes)."""
    c = mk(1234004, autolink=False)
    r = c.login()
    assert r == "ok"
    before = peers(admin)
    port = c.sock.getsockname()[1]
    c.disconnect()           # 9 byte RPTCL as MMDVMHost sends it
    time.sleep(0.5)
    mine = lambda: [p for p in peers(admin) if p["callsign"].strip() == "DL1DDD"]
    after9 = mine()
    # a 13 byte RPTCL padded with zeros (urfd checks for 13 bytes with the id at 4-7,
    # which would overlap the 'L' of the tag: no client sends that)
    c2 = mk(1234004, autolink=False)
    assert c2.login() == "ok"
    c2.send(b"RPTCL" + (1234004).to_bytes(4, "big") + b"\0" * 4)
    time.sleep(0.5)
    after13 = mine()
    c2.logged_in = False
    c2.stop()
    res = {"before": [p["callsign"].strip() for p in before], "after_rptcl9": after9, "after_rptcl13": after13}
    save("logout_rptcl", res)
    assert any(p["callsign"].strip() == "DL1DDD" for p in before)
    # finding DMR-3: the 9 byte RPTCL of MMDVMHost/DMRGateway was ignored
    assert not after9, after9
    assert not after13, after13


@pytest.mark.slow
@pytest.mark.needs_ambe
def test_keepalive_idle(admin):
    """Idle for 70 s with RPTPING every 10 s (MMDVMHost default): still logged in and receiving."""
    # D static on TS2 (RPTO): the idle minute must not unlink it (DynamicTimeout = 1)
    c = mk(1234003, module="D", ping_interval=10.0, autolink=False, send_options="TS2=262")
    tx = mk(1234004, module="D")
    with Session(c, tx):
        t0 = time.monotonic()
        time.sleep(70)
        still = any(p["callsign"].startswith("DL1CCC") for p in peers(admin))
        pcm = fixture(2)
        _, (cap,) = transmit(tx, [c], pcm)
        s = longest(cap)
        res = {"idle_s": round(time.monotonic() - t0), "pongs": c.pongs, "naks_after_login": c.naks_after_login,
               "still_listed": still, "rx_frames": len(s.frames) if s else 0}
        save("keepalive_idle", res)
        assert still and c.pongs >= 6 and c.naks_after_login == 0
        assert s and len(s.frames) > 80
        # MSTPONG carries the hotspot's id, big endian (finding DMR-9)
        assert c.pong_payloads and c.pong_payloads[-1] == (1234003).to_bytes(4, "big"), list(c.pong_payloads)


# ------------------------------------------------------------------ voice

@pytest.mark.needs_ambe
def test_dmr_to_dmr_D_bitexact():
    """Module D is not transcoded: the 72 bit AMBE frames must pass unchanged."""
    a, b = mk(1234001, module="D"), mk(1234002, module="D")
    with Session(a, b):
        pcm = fixture()
        info, (cap,) = transmit(a, [b], pcm)
        s = longest(cap)
        sent = info["sent_frames"]
        exact = sum(x == y for x, y in zip(sent, s.frames)) if s else 0
        floor = loopback_pesq(pcm) - 0.1
        q, res = audio_result("dmr_D_bitexact", pcm, cap, b,
                              {"sent_frames": len(sent), "rx_frames": len(s.frames) if s else 0,
                               "bit_exact_frames": exact}, floor)
        check_audio(q, floor)
        assert s.ended and s.lost == 0
        assert exact == len(sent) == len(s.frames)


@pytest.mark.needs_ambe
def test_dmr_to_dmr_A_transcoded():
    a, b = mk(1234001, module="A"), mk(1234002, module="A")
    with Session(a, b):
        pcm = fixture()
        info, (cap,) = transmit(a, [b], pcm)
        s = longest(cap)
        sent = info["sent_frames"]
        exact = sum(x == y for x, y in zip(sent, s.frames)) if s else 0
        floor = loopback_pesq(pcm) - floors.get("dmr_loopback_margin")
        q, res = audio_result("dmr_A_transcoded", pcm, cap, b,
                              {"sent_frames": len(sent), "rx_frames": len(s.frames) if s else 0,
                               "bit_exact_frames": exact}, floor)
        check_audio(q, floor)
        assert s.ended
        assert s.meta["dst_id"] == 9001 and s.meta["lc_dst"] == 9001 and s.meta["slot"] == 2


@pytest.mark.needs_ambe
def test_echo_Z():
    """TG4026 -> module Z (transcoded echo): the transmission comes back after it ended."""
    a = mk(1234003, module="Z")
    with Session(a):
        pcm = fixture(6)
        a.raw_rx = []
        a.start_capture()
        a.send_pcm(pcm)
        t_end = time.monotonic()
        # nothing during our own transmission; the playback starts after the stream closed
        time.sleep(2.0)
        a.wait_quiet(2.0, timeout=25)
        cap = a.stop_capture()
        s = longest(cap)
        floor = floors.get("dmr_echo")
        q, res = audio_result("dmr_echo_Z", pcm, cap, a,
                              {"playback_delay_s": round(s.t_start - t_end, 2) if s else None}, floor)
        check_audio(q, floor)
        assert s.meta["dst_id"] == 4026 and s.meta["slot"] == 2


@pytest.mark.needs_ambe
def test_metadata_and_talker_alias():
    """Voice LC (header and terminator), DMRD ids and urfd's talker alias 'DL1AAA Alice'."""
    a, b = mk(1234001, module="D"), mk(1234002, module="D")
    with Session(a, b):
        pcm = fixture(5)
        info, (cap,) = transmit(a, [b], pcm)
        s = longest(cap)
        m = s.meta
        save("metadata_talker_alias", {"summary": cap.summary()})
        assert s.src == "DL1AAA" and m["src_id"] == 1234001 and m["dst_id"] == 262
        assert m["lc_ok"] and m["lc_src"] == 1234001 and m["lc_dst"] == 262 and m["lc_flco"] == 0
        assert m["term_lc_ok"] and m["term_lc_src"] == 1234001 and m["term_lc_dst"] == 262
        assert m["rptr_id"] == 1234002          # patched per client
        assert m["burst_seq_errors"] == 0 and s.lost == 0
        assert m.get("talker_alias") == "DL1AAA Alice" and m.get("talker_alias_complete")
        assert m.get("talker_alias_format") == 3     # UTF-16 as BrandMeister


@pytest.mark.needs_ambe
def test_source_talker_alias_passed_on():
    """A radio's own alias (7 bit format here) replaces urfd's, re-encoded in UTF-16."""
    a = mk(1234001, module="D", talker_alias="DL1AAA Radio7", ta_format=0)
    b = mk(1234002, module="D")
    with Session(a, b):
        pcm = fixture(6)
        info, (cap,) = transmit(a, [b], pcm)
        s = longest(cap)
        save("source_talker_alias", {"summary": cap.summary()})
        hist = s.meta.get("talker_aliases", [])
        assert "DL1AAA Radio7" in hist, hist
        assert s.meta.get("talker_alias") == "DL1AAA Radio7"


@pytest.mark.needs_ambe
def test_dmr_radio_gps():
    """A radio's GPS Info LC (embedded, in turn with nothing else) is a locator in last heard,
    as D-Star's, YSF's and M17's positions: 48°51.50' N 2°17.70' E is JN18du."""
    a = mk(1234001, module="D")
    with Session(a):
        a.send_pcm(fixture(4), gps=(48.8583, 2.295))
        time.sleep(1.5)
    e = last_heard(HOST, "DL1AAA")
    save("dmr_radio_gps", {"last_heard": e})
    assert e and e.get("locator") == "JN18du", e


@pytest.mark.needs_ambe
def test_tg_mapping_and_slots():
    """TG9001 -> A and TG262 -> D on TS2: a hotspot linked to A does not hear D and vice versa."""
    a1, a2 = mk(1234001, module="A"), mk(1234002, module="A")
    d1 = mk(1234003, module="D")
    with Session(a1, a2, d1):
        pcm = fixture(3)
        _, (cap_a, cap_d) = transmit(a1, [a2, d1], pcm)
        sa, sd = longest(cap_a), longest(cap_d)
        save("tg_mapping", {"a_listener": cap_a.summary(), "d_listener": cap_d.summary()})
        assert sa and sa.meta["dst_id"] == 9001 and len(sa.frames) > 100
        assert sd is None or len(sd.frames) == 0


@pytest.mark.needs_ambe
def test_dual_slot_TS1_S_TS2_D():
    """README: TS1 TG4019 -> S and TS2 TG262 -> D at the same time on one hotspot."""
    hs = mk(1234001, module="D")
    tx_s = mk(1234002, module="S", slot=1)
    tx_d = mk(1234003, module="D")
    with Session(hs, tx_s, tx_d):
        hs.link(4019, slot=1)                    # TS1 -> S
        hs.link(262, slot=2)                     # TS2 -> D
        pcm = fixture(3)
        _, (cap_s,) = transmit(tx_s, [hs], pcm)
        time.sleep(HOLD)
        _, (cap_d,) = transmit(tx_d, [hs], pcm)
        ss, sd = longest(cap_s), longest(cap_d)
        res = {"from_S": cap_s.summary(), "from_D": cap_d.summary()}
        save("dual_slot", res)
        got_s = ss is not None and len(ss.frames) > 100
        got_d = sd is not None and len(sd.frames) > 100
        # finding DMR-1: the slot was read from the high byte of a 16 bit stream id
        assert got_s and got_d, res
        assert ss.meta["slot"] == 1 and ss.meta["dst_id"] == 4019
        assert sd.meta["slot"] == 2 and sd.meta["dst_id"] == 262


@pytest.mark.needs_ambe
def test_ts1_link_slot():
    """A TS1 call on TG4019 must link TS1 and come back on TS1."""
    hs = mk(1234001, module="S", slot=1)
    tx = mk(1234002, module="S", slot=1)
    with Session(hs, tx):
        pcm = fixture(3)
        _, (cap,) = transmit(tx, [hs], pcm)
        s = longest(cap)
        save("ts1_link_slot", {"summary": cap.summary()})
        assert s and len(s.frames) > 100
        assert s.meta["slot"] == 1 and s.meta["dst_id"] == 4019, s.meta   # finding DMR-1


@pytest.mark.needs_ambe
def test_dual_slot_talk_on_one_hear_the_other():
    """Dual slot (regression DMR-1): a hotspot linked TS1 -> S and TS2 -> D receives D on TS2
    while it talks on TS1 (a duplex repeater), and its TS2 call into transcoded A gets
    through the transcoder (the frames carry the stream's module, not TS1's S)."""
    hs = mk(1234001, module="D", duplex=True)
    tx_d = mk(1234003, module="D")
    s_rx = mk(1234002, module="S", slot=1)
    a_rx = mk(1234004, module="A")
    with Session(hs, tx_d, s_rx, a_rx):
        hs.link(4019, slot=1)                    # TS1 -> S
        hs.link(262, slot=2, wait=HOLD)          # TS2 -> D
        pcm = fixture(4)
        # hs talks on TS1 (S) while D talks to it on TS2
        for r in (hs, s_rx):
            r.raw_rx = []
            r.start_capture()
        t = threading.Thread(target=hs.send_pcm, args=(pcm,), kwargs={"tg": 4019, "slot": 1})
        t.start()
        time.sleep(0.3)
        tx_d.send_pcm(fixture(3))
        t.join()
        for r in (hs, s_rx):
            r.wait_quiet(1.5, timeout=20)
        cap_hs, cap_s = hs.stop_capture(), s_rx.stop_capture()
        sd, ss = longest(cap_hs), longest(cap_s)
        time.sleep(HOLD)
        # a TS2 call into A (transcoded) from the hotspot linked to S on TS1
        _, (cap_a,) = transmit(hs, [a_rx], fixture(3), tg=9001, slot=2)
        sa = longest(cap_a)
        res = {"hs_hears_D_on_TS2": cap_hs.summary(), "S_hears_hs": cap_s.summary(), "A_hears_hs_TS2": cap_a.summary()}
        save("dual_slot_talk_and_hear", res)
        assert ss and len(ss.frames) > 150 and ss.meta["slot"] == 1, res
        assert sd and len(sd.frames) > 100 and sd.meta["slot"] == 2 and sd.meta["dst_id"] == 262, res
        assert sa and len(sa.frames) > 100 and sa.meta["dst_id"] == 9001, res
        q = audio.quality(fixture(3), cap_a.pcm(), label="dual_slot_A")
        assert q.get("ok") and q["coverage"] > 0.9, q


@pytest.mark.needs_ambe
def test_unlink_tg4000():
    a, b = mk(1234001, module="D"), mk(1234002, module="D")
    with Session(a, b):
        b.unlink(wait=HOLD)
        pcm = fixture(2)
        _, (cap,) = transmit(a, [b], pcm)
        s = longest(cap)
        save("unlink_tg4000", {"summary": cap.summary()})
        assert s is None or len(s.frames) == 0


@pytest.mark.needs_ambe
def test_xlx_private_call_link():
    """DMRGateway XLX mode: private call to 4001 links A on TS2, served on TG9; TG9 talks into A."""
    xlx = mk(1234001, module="A", autolink=False)
    a = mk(1234002, module="A")
    with Session(xlx, a, link=False):
        a.link(wait=0.05)
        xlx.link(4001, slot=2, private=True, wait=HOLD)
        pcm = fixture(3)
        _, (cap,) = transmit(a, [xlx], pcm)
        time.sleep(HOLD)
        _, (cap2,) = transmit(xlx, [a], pcm, tg=9)
        s, s2 = longest(cap), longest(cap2)
        save("xlx_private_call", {"to_xlx": cap.summary(), "from_xlx_tg9": cap2.summary()})
        assert s and len(s.frames) > 100 and s.meta["dst_id"] == 9 and s.meta["slot"] == 2
        assert s.meta["lc_dst"] == 9
        assert s2 and len(s2.frames) > 100 and s2.meta["dst_id"] == 9001


@pytest.mark.needs_ambe
def test_lost_terminator():
    """No terminator: urfd closes the stream after 1.6 s; the listener gets no end packet?"""
    a, b, c = mk(1234001, module="D"), mk(1234002, module="D"), mk(1234003, module="D")
    with Session(a, b, c):
        pcm = fixture(3)
        b.start_capture()
        t0 = time.monotonic()
        a.send_pcm(pcm, terminator=False)
        t_last = time.monotonic()
        # a second talker 2.5 s later must get through (stream closed by the timeout)
        time.sleep(2.5)
        c.send_pcm(fixture(2))
        b.wait_quiet(1.5, timeout=15)
        cap = b.stop_capture()
        res = {"summary": cap.summary(), "last_packet_after_s": round(t_last - t0, 2)}
        save("lost_terminator", res)
        streams = [s for s in cap.streams if len(s.frames) > 0]
        assert len(streams) == 2, res
        first, second = streams
        assert first.meta["src_id"] == 1234001 and second.meta["src_id"] == 1234003
        assert len(second.frames) > 90
        res["first_ended_with_terminator"] = first.ended
        save("lost_terminator", res)
        assert first.ended, res


@pytest.mark.needs_ambe
def test_second_talker_while_busy():
    """While A talks, B keys up: B is not relayed; B talking 0.3 s after A's terminator
    loses its start, the module holds A's stream for 1.6 s (finding DMR-2)."""
    a, b, l = mk(1234001, module="D"), mk(1234002, module="D"), mk(1234003, module="D")
    with Session(a, b, l):
        pcm = fixture(4)
        l.start_capture()
        th = threading.Thread(target=a.send_pcm, args=(pcm,))
        th.start()
        time.sleep(1.0)
        b.send_pcm(fixture(1, "de_female"))
        th.join()
        time.sleep(0.3)
        info = b.send_pcm(fixture(3, "de_female"))     # quick reply
        l.wait_quiet(1.5, timeout=15)
        cap = l.stop_capture()
        streams = [s for s in cap.streams if len(s.frames) > 0]
        res = {"summary": cap.summary(), "reply_sent_frames": len(info["sent_frames"])}
        save("second_talker", res)
        srcs = [s.meta["src_id"] for s in streams]
        assert srcs[0] == 1234001 and len(streams[0].frames) >= len(pcm) // 160 - 3
        # B's first key-up during A's transmission must not be mixed into A's stream
        assert all(f for f in streams[0].frames)
        reply = [s for s in streams if s.meta["src_id"] == 1234002]
        assert reply, srcs
        res["reply_received_frames"] = len(reply[-1].frames)
        res["reply_lost_start_ms"] = (len(info["sent_frames"]) - len(reply[-1].frames)) * 20
        save("second_talker", res)
        assert res["reply_lost_start_ms"] <= 200, res


# ------------------------------------------------------------------ DMR+

def test_dmrplus_connect():
    p = DMRPlusClient(HOST, dmrid=1234010, module="D")
    bad = DMRPlusClient(HOST, dmrid=1234999, module="D")
    try:
        p.connect()
        time.sleep(3)
        try:
            bad.connect(timeout=2)
            bad_r = "ack"
        except ConnectError as e:
            bad_r = str(e)
        res = {"acks": p.acks, "unknown_id": bad_r}
        save("dmrplus_connect", res)
        assert p.acks >= 2
        assert bad_r != "ack"
    finally:
        p.disconnect()
        bad.stop()


@pytest.mark.needs_ambe
def test_dmrplus_to_mmdvm_D():
    p = DMRPlusClient(HOST, dmrid=1234010, module="D")
    m = mk(1234002, module="D")
    p.connect()
    try:
        with Session(m):
            pcm = fixture()
            m.raw_rx = []
            m.start_capture()
            info = p.send_pcm(pcm)
            m.wait_quiet(1.5, timeout=25)
            cap = m.stop_capture()
            s = longest(cap)
            sent = info["sent_frames"]
            n = min(len(sent), len(s.frames)) if s else 0
            exact = sum(sent[i] == s.frames[i] for i in range(n))
            exact12 = sum(sent[i] == s.frames[i] for i in range(n) if i % 3 != 2)
            exact3_8 = sum(sent[i][:8] == s.frames[i][:8] for i in range(n) if i % 3 == 2)
            last_byte_diff = sum(sent[i][8] != s.frames[i][8] for i in range(n) if i % 3 == 2)
            floor = loopback_pesq(pcm) - floors.get("dmr_loopback_margin")
            q, res = audio_result("dmrplus_to_mmdvm_D", pcm, cap, m,
                                  {"sent_frames": len(sent), "rx_frames": len(s.frames) if s else 0,
                                   "bit_exact_frames": exact, "bit_exact_frames_1_2": exact12,
                                   "frame3_first_8_bytes_exact": exact3_8,
                                   "frame3_last_byte_differs": last_byte_diff}, floor)
            assert s and s.meta["src_id"] == 1234010 and s.meta.get("talker_alias") == "DL1JJJ Judy"
            check_audio(q, floor)
            # finding DMR-6: the last byte of every 3rd frame was read past the swap buffer
            assert exact == n, (exact, n)
            # finding DMR-7: the last burst (DMR+ type 3) was turned into the terminator only
            assert len(s.frames) == len(sent) and s.ended, (len(s.frames), len(sent), s.ended)
    finally:
        p.disconnect()


@pytest.mark.needs_ambe
def test_mmdvm_to_dmrplus_D():
    p = DMRPlusClient(HOST, dmrid=1234010, module="D")
    m = mk(1234002, module="D")
    p.connect()
    try:
        with Session(m):
            pcm = fixture()
            p.raw_rx = []
            p.start_capture()
            info = m.send_pcm(pcm)
            p.wait_quiet(1.5, timeout=25)
            cap = p.stop_capture()
            s = longest(cap)
            sent = info["sent_frames"]
            exact = sum(x == y for x, y in zip(sent, s.frames)) if s else 0
            floor = loopback_pesq(pcm) - 0.1
            q, res = audio_result("mmdvm_to_dmrplus_D", pcm, cap, None,
                                  {"sent_frames": len(sent), "rx_frames": len(s.frames) if s else 0,
                                   "bit_exact_frames": exact,
                                   "packet_types": sorted({x[1][8] for x in p.raw_rx})}, floor)
            check_audio(q, floor)
            assert s.meta["src_id"] == 1234002 and s.meta["dst_id"] == 4004
            assert exact == len(s.frames) == len(sent), (exact, len(s.frames), len(sent))
            # DMR+ out ends with packet type 3 (finding DMR-7)
            assert s.ended and 3 in res["packet_types"], res["packet_types"]
    finally:
        p.disconnect()
