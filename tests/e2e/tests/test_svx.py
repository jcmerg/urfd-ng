"""SVX: SvxLink nodes on urfd-a's [SVXServer] (SvxReflector protocol V2, OPUS),
and urfd-a's [SvxReflector] client to urfd-b's SVXServer (TG 9022, module V).

Users on urfd-a: DL1AAA/DL1BBB/DL1CCC = secret (a suffix like DL1CCC-2 logs in
with the base callsign's password). urfd-b: DB0XYZ-SVX (urfd-a), DL1AAA.
Mapped TGs on urfd-a: 9001=A, 9002=B, 9026=Z (echo), 9022=V (added in this stack's
config copy, see findings/svx.md). urfd-b: 9001=A, 9022=V.

PESQ floors: the OPUS loopback of this client (SvxLink-like 16 kHz / 20 kbit/s,
decoded at 8 kHz) is PESQ 4.46 for en_male. The direct node-to-node relay forwards
the packets untouched, so it must stay at that baseline (and the bytes must be equal).
Paths through urfd decode to 8 kHz PCM and encode again at 16 kbit/s (tandem), floor 3.6.
"""
import json
import os
import threading
import time

import numpy as np
import pytest

import audio
from base import Admin, ConnectError, env_host
from clients.dmr import MMDVMClient
from clients.svx import SvxClient

A = env_host("URFD_A")
B = env_host("URFD_B")
OUT = "/e2e/out/results/svx"
BASELINE = 4.46
FLOOR_RELAY = BASELINE - 0.15
FLOOR_TANDEM = 3.6

os.makedirs(OUT, exist_ok=True)


def save(name, res, pcm=None):
    with open(f"{OUT}/{name}.json", "w") as f:
        json.dump(res, f, indent=2, default=lambda o: o.item() if hasattr(o, "item") else str(o))
    if pcm is not None and len(pcm):
        audio.save_wav(f"{OUT}/{name}.wav", pcm)


def speech(seconds=6.0, name="en_male"):
    pcm = audio.load_fixture(name)
    return pcm[: int(seconds * audio.FS)]


@pytest.fixture
def nodes():
    made = []

    def make(callsign="DL1AAA", host=A, **kw):
        c = SvxClient(host, callsign=callsign, **kw)
        c.connect()
        made.append(c)
        return c

    yield make
    for c in made:
        try:
            c.disconnect()
        except Exception:
            pass
    time.sleep(0.5)


def check_audio(q, floor):
    assert q.get("ok"), q
    assert q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q


# ---------------------------------------------------------------- login

def test_auth_ok(nodes):
    a = nodes("DL1AAA", tg=9001, monitor={9001, 9002})
    assert a.client_id and a.client_id > 0
    assert a.codecs == ["OPUS"]
    assert a.udp_rx_hb >= 1, "server did not answer the UDP heartbeat"
    b = nodes("DL1BBB", tg=9002)
    assert "DL1AAA" in b.server_nodes, b.server_nodes
    assert a.wait_event("node_joined", callsign="DL1BBB", timeout=2)
    time.sleep(1.5)  # admin snapshot is refreshed every second
    peers = Admin(A).cmd("svxs_peer_list")["peers"]
    me = [p for p in peers if p["callsign"] == "DL1AAA"]
    res = {"client_id": a.client_id, "server_nodes": b.server_nodes, "peer": me}
    save("test_auth_ok", res)
    assert me, peers
    p = me[0]
    assert p["udp_discovered"] is True
    assert p["subscribed_tgs"] == [9001]
    assert sorted(p["monitored_tgs"]) == [9001, 9002]
    ni = p.get("node_info", {})
    assert ni.get("software") == "SvxLink e2e-1.0", p
    assert ni.get("location") == "e2e test bench", p
    assert ni.get("qth") == "Testlab" and ni.get("rx_site") == "RxSite" and ni.get("tx_site") == "TxSite", p
    b.disconnect()
    assert a.wait_event("node_left", callsign="DL1BBB", timeout=2)


def test_auth_wrong_password():
    c = SvxClient(A, callsign="DL1AAA", password="wrong")
    with pytest.raises(ConnectError) as e:
        c.connect()
    c.disconnect()
    save("test_auth_wrong_password", {"error": str(e.value)})
    assert "authentication failed" in str(e.value)


def test_auth_unknown_callsign():
    c = SvxClient(A, callsign="DL1ZZZ", password="secret")
    with pytest.raises(ConnectError) as e:
        c.connect()
    c.disconnect()
    save("test_auth_unknown_callsign", {"error": str(e.value)})
    assert "unknown callsign" in str(e.value)


def test_auth_suffix_callsign(nodes):
    """SvxLink node callsigns often carry a suffix; the base callsign's password applies."""
    c = nodes("DL1CCC-L", tg=9001)
    assert c.client_id


def test_proto_v1_rejected():
    c = SvxClient(A, callsign="DL1AAA", proto=(1, 0))
    with pytest.raises(ConnectError) as e:
        c.connect()
    c.disconnect()
    save("test_proto_v1_rejected", {"error": str(e.value)})
    assert "unsupported protocol version" in str(e.value)


def test_proto_v3_downgrade():
    """V3 (TLS) is not offered: the server answers MsgProtoVerDowngrade 2.0 like SvxReflector."""
    c = SvxClient(A, callsign="DL1AAA", proto=(3, 0))
    with pytest.raises(ConnectError) as e:
        c.connect(timeout=3)
    ev = c.wait_event("proto_ver_downgrade", timeout=0.1)
    c.disconnect()
    save("test_proto_v3_downgrade", {"error": str(e.value), "event": ev})
    assert ev and (ev["major"], ev["minor"]) == (2, 0)


# ---------------------------------------------------------------- node to node

def relay(nodes, tg, name, rx_kw=None):
    a = nodes("DL1AAA", tg=tg)
    b = nodes("DL1BBB", tg=tg, **(rx_kw or {}))
    pcm = speech(6)
    sent = a.encode_pcm(pcm)
    t0 = time.monotonic()
    b.start_capture()
    a.send_pcm(pcm)
    b.wait_quiet(1.0, timeout=15)
    cap = b.stop_capture()
    rx = cap.pcm()
    q = audio.quality(pcm, rx, name)
    st = b.wait_event("talker_start", since=t0, timeout=1, tg=tg)
    sp = b.wait_event("talker_stop", since=t0, timeout=3, tg=tg)
    s = max(cap.streams, key=lambda s: len(s.frames)) if cap.streams else None
    identical = bool(s) and s.frames == sent
    res = {"quality": q, "summary": cap.summary(), "talker_start": st, "talker_stop": sp,
           "bytes_identical": identical, "flushes_rx": b.flushes, "all_flushed_rx_by_talker": a.all_flushed}
    save(name, res, rx)
    return res, s, a, b


@pytest.mark.parametrize("tg", [9001, 4711])
def test_svx_to_svx(nodes, tg):
    """9001 = module A (transcoded), 4711 = not mapped (nodes only). The server
    relays the talker's OPUS packets to the other nodes on the TG as they came."""
    res, s, a, b = relay(nodes, tg, f"test_svx_to_svx_{tg}")
    check_audio(res["quality"], FLOOR_RELAY)
    assert res["bytes_identical"], "relayed OPUS packets differ from the sent ones"
    assert s.src == "DL1AAA" and s.ended
    assert res["talker_start"] and res["talker_start"]["callsign"] == "DL1AAA"
    assert res["talker_stop"] and res["talker_stop"]["callsign"] == "DL1AAA"
    assert a.all_flushed >= 1, "no MsgUdpAllSamplesFlushed for the talker's flush"
    assert s.meta == {} or "no_header" not in s.meta


def test_monitor_only(nodes):
    """A node monitoring a TG it has not selected hears talker start/stop, no audio."""
    a = nodes("DL1AAA", tg=9001)
    c = nodes("DL1CCC", tg=9002, monitor={9001})
    t0 = time.monotonic()
    c.start_capture()
    a.send_pcm(speech(3))
    time.sleep(1.0)
    cap = c.stop_capture()
    st = c.wait_event("talker_start", since=t0, timeout=1, tg=9001)
    sp = c.wait_event("talker_stop", since=t0, timeout=3, tg=9001)
    save("test_monitor_only", {"talker_start": st, "talker_stop": sp, "streams": cap.summary()})
    assert st and st["callsign"] == "DL1AAA"
    assert sp and sp["callsign"] == "DL1AAA"
    assert not cap.streams, "audio of a monitored TG reached a node that did not select it"


def test_tg_switch(nodes):
    """After MsgSelectTG to another TG the node gets that TG's audio only."""
    a = nodes("DL1AAA", tg=9002)
    b = nodes("DL1BBB", tg=9001)
    b.select_tg(9002)
    time.sleep(0.3)
    b.start_capture()
    a.send_pcm(speech(2))
    b.wait_quiet(1.0, timeout=10)
    cap = b.stop_capture()
    save("test_tg_switch", {"streams": cap.summary()})
    assert cap.streams and len(cap.streams[0].frames) >= 95


def test_booked_talkgroup(nodes):
    """A TG booked on the admin page for the MMDVMClient link as module B's primary TG: a node on it is on B,
    together with those on B's own TG 9002, each hears talkers and audio on its own TG. Without the booking it
    is a TG of the nodes alone again."""
    tg, adm = 9557, Admin(A)
    hs = MMDVMClient(A, dmrid=1234004, callsign="DL1DDD", module="B")
    adm.cmd("tg_add", protocol="mmdvmclient", tg=tg, module="B", ts=2, ttl=300)
    try:
        time.sleep(3)
        a, b, c = nodes("DL1AAA", tg=tg), nodes("DL1BBB", tg=9002), nodes("DL1CCC", tg=9001, monitor={tg})
        assert hs.login() == "ok"
        hs.link(wait=0.5)

        def said(send, *hear):
            """what these hear of a transmission, and the TGs on which all nodes got the talker's start and stop"""
            t0 = time.monotonic()
            for n in hear:
                n.start_capture()
            send(speech(3))
            for n in hear:
                n.wait_quiet(1.0, timeout=15)
            tgs = {n.callsign: [[e["tg"] for e in n.events_named(k, since=t0)] for k in ("talker_start", "talker_stop")] for n in (a, b, c)}
            return [sum(len(s.frames) for s in n.stop_capture().streams) for n in hear], tgs

        own = {"DL1AAA": [[tg], [tg]], "DL1BBB": [[9002], [9002]], "DL1CCC": [[tg], [tg]]}
        res = {"a": said(a.send_pcm, b, hs), "b": said(b.send_pcm, a, hs), "dmr": said(hs.send_pcm, a, b)}
        for frames, tgs in res.values():
            assert min(frames) > 100 and tgs == own, res
        # the booking goes in the middle of a call: over for the node on that TG, not for the one on the module's own
        gone = threading.Timer(3, lambda: adm.cmd("tg_remove", protocol="mmdvmclient", tg=tg))
        gone.start()
        t0 = time.monotonic()
        b.start_capture()
        a.start_capture()
        sent = len(hs.send_pcm(speech(8))["sent_frames"])
        b.wait_quiet(1.0, timeout=15)
        whole, part = (sum(len(s.frames) for s in n.stop_capture().streams) for n in (b, a))
        res["during"] = [sent, whole, part, a.wait_event("talker_stop", since=t0, timeout=1, tg=tg)]
        assert whole > sent - 25 and 100 < part < sent - 100 and res["during"][3], res
        # and in the middle of the node's own talk: the module is free again afterwards
        adm.cmd("tg_add", protocol="mmdvmclient", tg=tg, module="B", ts=2, ttl=300)
        time.sleep(3)
        gone = threading.Timer(2, lambda: adm.cmd("tg_remove", protocol="mmdvmclient", tg=tg))
        gone.start()
        a.send_pcm(speech(5))
        time.sleep(3)
        frames, tgs = res["after"] = said(hs.send_pcm, b, a)
        assert frames[0] > 100 and frames[1] == 0 and tgs["DL1BBB"] == [[9002], [9002]], res
        frames, tgs = res["gone"] = said(a.send_pcm, b, hs)
        assert frames == [0, 0] and tgs["DL1BBB"] == [[], []] and tgs["DL1CCC"] == [[tg], [tg]], res
        save("test_booked_talkgroup", res)
    finally:
        adm.cmd("tg_remove", protocol="mmdvmclient", tg=tg)
        hs.disconnect()


def test_second_talker_blocked(nodes):
    """One talker per TG: a second node starting while the first talks is not relayed."""
    a = nodes("DL1AAA", tg=9001)
    b = nodes("DL1BBB", tg=9001)
    c = nodes("DL1CCC", tg=9001)
    pcm_a = speech(5)
    pcm_b = speech(3, "de_female")
    c.start_capture()
    th = threading.Thread(target=a.send_pcm, args=(pcm_a,))
    th.start()
    time.sleep(1.0)
    b.send_pcm(pcm_b)
    th.join()
    c.wait_quiet(1.0, timeout=10)
    cap = c.stop_capture()
    q = audio.quality(pcm_a, cap.pcm(), "first talker")
    res = {"quality": q, "streams": cap.summary(),
           "talker_starts": c.events_named("talker_start")}
    save("test_second_talker_blocked", res, cap.pcm())
    srcs = {s.src for s in cap.streams}
    assert srcs == {"DL1AAA"}, cap.summary()
    total = sum(len(s.frames) for s in cap.streams)
    assert total <= len(a.encode_pcm(pcm_a)) + 2, "second talker's audio leaked in"
    check_audio(q, FLOOR_RELAY)
    assert all(e["callsign"] == "DL1AAA" for e in res["talker_starts"])


# ---------------------------------------------------------------- echo (Z)

def echo(node, pcm, name, wait=25):
    node.start_capture()
    t0 = time.monotonic()
    node.send_pcm(pcm)
    t_end = time.monotonic()
    # the echo starts after the module went quiet
    deadline = time.monotonic() + wait
    while time.monotonic() < deadline:
        with node.lock:
            got = node.cur is not None or node.streams
        if got:
            break
        time.sleep(0.05)
    node.wait_quiet(1.5, timeout=wait)
    cap = node.stop_capture()
    return cap, t0, t_end


def test_echo_z(nodes):
    """Opus -> urfd (PCM) -> tcd -> echo playback -> Opus to the same node."""
    a = nodes("DL1AAA", tg=9026)
    pcm = speech(6)
    cap, t0, t_end = echo(a, pcm, "echo")
    rx = cap.pcm()
    q = audio.quality(pcm, rx, "echo Z")
    st = a.events_named("talker_start", since=t_end)
    res = {"quality": q, "summary": cap.summary(), "talker_start_after_tx": st,
           "echo_delay_s": round(cap.streams[0].t_start - t_end, 2) if cap.streams else None}
    save("test_echo_z", res, rx)
    check_audio(q, FLOOR_TANDEM)
    assert cap.streams[0].ended
    assert st, "no MsgTalkerStart for the echo playback"


# ---------------------------------------------------------------- stream end

def test_lost_flush(nodes):
    """Talker stops sending without MsgUdpFlushSamples: the server ends the talk
    after SVX_TALKER_TIMEOUT (2 s) and tells the other nodes."""
    a = nodes("DL1AAA", tg=9001)
    b = nodes("DL1BBB", tg=9001)
    t0 = time.monotonic()
    b.start_capture()
    a.send_pcm(speech(3), flush=False)
    t_last = time.monotonic()
    sp = b.wait_event("talker_stop", since=t0, timeout=6, tg=9001)
    fl = b.wait_event("udp_flush", since=t0, timeout=1)
    cap = b.stop_capture()
    res = {"talker_stop_after_s": round(sp["t"] - t_last, 2) if sp else None,
           "flush_after_s": round(fl["t"] - t_last, 2) if fl else None, "summary": cap.summary()}
    save("test_lost_flush", res)
    assert sp and 1.5 <= sp["t"] - t_last <= 3.5, res
    assert fl, res
    # the TG is free again: b can talk to a
    a.start_capture()
    b.send_pcm(speech(1))
    a.wait_quiet(1.0, timeout=5)
    cap2 = a.stop_capture()
    assert cap2.streams and cap2.streams[0].src == "DL1BBB"


def test_disconnect_mid_transmission(nodes):
    """The talker's TCP connection drops mid-talk: other nodes get flush + talker stop
    at once, the urfd stream on the module is closed at once (seen on urfd-b through
    urfd-a's SvxReflector connector: TG 9022 = module V) and the TG is free again."""
    assert wait_link(), "urfd-a's SvxReflector client is not linked on urfd-b"
    a = SvxClient(A, callsign="DL1AAA", tg=9022)
    a.connect()
    b = nodes("DL1BBB", tg=9022)
    far = nodes("DL1AAA", host=B, tg=9022)
    time.sleep(0.5)
    pcm = speech(6)
    t0 = time.monotonic()
    b.start_capture()
    far.start_capture()
    t_abort = {}

    def cut(i):
        if i == 150:   # 3 s in
            t_abort["t"] = time.monotonic()
            a.abort()
            return False

    a.send_pcm(pcm, on_frame=cut)
    sp = b.wait_event("talker_stop", since=t0, timeout=5, tg=9022)
    left = b.wait_event("node_left", since=t0, timeout=1, callsign="DL1AAA")
    far_sp = far.wait_event("talker_stop", since=t0, timeout=6, tg=9022)
    far_fl = far.wait_event("udp_flush", since=t0, timeout=1)
    far.wait_quiet(1.0, timeout=5)
    cap_b, cap_far = b.stop_capture(), far.stop_capture()
    res = {"talker_stop_after_s": round(sp["t"] - t_abort["t"], 2) if sp else None,
           "node_left": bool(left),
           "far_talker_stop_after_s": round(far_sp["t"] - t_abort["t"], 2) if far_sp else None,
           "far_flush": bool(far_fl), "local": cap_b.summary(), "far": cap_far.summary()}
    q = audio.quality(pcm[: 150 * 160], cap_far.pcm(), "partial via V") if cap_far.streams else None
    res["far_quality"] = q
    save("test_disconnect_mid_transmission", res, cap_far.pcm())
    assert sp and sp["t"] - t_abort["t"] < 1.0, res
    assert left, res
    # urfd closed module V at once: the connector flushed, urfd-b ended the talker
    # well before its own 2 s silence timeout
    assert far_sp and far_sp["t"] - t_abort["t"] < 1.5, res
    assert far_fl, res
    # the TG is free: b talks to the far node
    t1 = time.monotonic()
    far.start_capture()
    b.send_pcm(speech(2))
    far.wait_quiet(1.0, timeout=8)
    cap2 = far.stop_capture()
    assert sum(len(s.frames) for s in cap2.streams) >= 90, cap2.summary()


# ---------------------------------------------------------------- keepalive

@pytest.mark.slow
def test_keepalive_and_timeouts():
    """Idle 75 s: a connection that never logs in is closed after SVXS_AUTH_TIMEOUT (30 s),
    a node with heartbeats stays, one without any is dropped after the
    TCP timeout (30 s), one with TCP but no UDP heartbeats after the UDP timeout (60 s)."""
    full = SvxClient(A, callsign="DL1AAA", tg=9001)
    none = SvxClient(A, callsign="DL1BBB", tg=9001, keepalive=False)
    tcponly = SvxClient(A, callsign="DL1CCC", tg=9001)
    tcponly.keepalive_udp = False
    for c in (full, none, tcponly):
        c.connect()
    import socket
    raw = socket.create_connection((A, 5300), timeout=5)   # never logs in
    raw.settimeout(1)
    raw_closed = {}

    def watch_raw():
        try:
            while True:
                try:
                    if not raw.recv(100):
                        break
                except socket.timeout:
                    if time.monotonic() - t0 > 80:
                        return
        except OSError:
            pass
        raw_closed["t"] = time.monotonic()

    t0 = time.monotonic()
    threading.Thread(target=watch_raw, daemon=True).start()
    try:
        time.sleep(75)
        res = {"no_login_closed_after_s": round(raw_closed["t"] - t0, 1) if raw_closed else None}
        for n, c in (("full", full), ("none", none), ("tcp_only", tcponly)):
            ev = c.wait_event("tcp_closed", timeout=0)
            res[n] = {"closed_after_s": round(ev["t"] - t0, 1) if ev else None,
                      "server_tcp_heartbeats": len(c.events_named("heartbeat")),
                      "udp_heartbeats_rx": c.udp_rx_hb}
        # still usable: the full node talks, a fresh node hears it
        b = SvxClient(A, callsign="DL1BBB-2", tg=9001)
        b.connect()
        b.start_capture()
        full.send_pcm(speech(2))
        b.wait_quiet(1.0, timeout=8)
        cap = b.stop_capture()
        b.disconnect()
        res["after_idle_rx_frames"] = sum(len(s.frames) for s in cap.streams)
        save("test_keepalive_and_timeouts", res)
    finally:
        for c in (full, none, tcponly):
            c.disconnect()
        raw.close()
    assert res["no_login_closed_after_s"] and 28 <= res["no_login_closed_after_s"] <= 35, res
    assert res["full"]["closed_after_s"] is None, res
    assert res["full"]["server_tcp_heartbeats"] >= 6, res
    assert res["full"]["udp_heartbeats_rx"] >= 4, res
    assert res["none"]["closed_after_s"] and 28 <= res["none"]["closed_after_s"] <= 35, res
    assert res["tcp_only"]["closed_after_s"] and 58 <= res["tcp_only"]["closed_after_s"] <= 66, res
    # the server's UDP heartbeats, every 5 s to a node that sends none: they keep the node's router open
    assert res["tcp_only"]["udp_heartbeats_rx"] >= 10, res
    assert res["after_idle_rx_frames"] >= 95, res


# ---------------------------------------------------------------- urfd-a <-> urfd-b (SvxReflector client)

def wait_link(timeout=30):
    """urfd-a's SvxReflector client (DB0XYZ-SVX) logged in on urfd-b with TG 9022 selected."""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        try:
            peers = Admin(B).cmd("svxs_peer_list").get("peers", [])
        except Exception:
            peers = []
        for p in peers:
            if p["callsign"] == "DB0XYZ-SVX" and 9022 in p.get("subscribed_tgs", []) and p.get("udp_discovered"):
                return p
        time.sleep(1)
    return None


def link_b_to_a(nodes, name):
    """Node on urfd-b TG 9022 -> urfd-b relays to DB0XYZ-SVX (urfd-a's connector)
    -> urfd-a module V -> urfd-a SVXServer TG 9022 -> node on urfd-a."""
    link = wait_link()
    assert link, "urfd-a's SvxReflector client is not linked on urfd-b"
    nb = nodes("DL1AAA", host=B, tg=9022)
    na = nodes("DL1BBB", host=A, tg=9022)
    time.sleep(0.5)
    pcm = speech(6)
    t0 = time.monotonic()
    na.start_capture()
    nb.send_pcm(pcm)
    na.wait_quiet(1.5, timeout=15)
    cap = na.stop_capture()
    rx = cap.pcm()
    q = audio.quality(pcm, rx, "b->a via SvxReflector client")
    starts = na.events_named("talker_start", since=t0)
    res = {"link_peer": link, "quality": q, "summary": cap.summary(), "talker_starts": starts}
    save(name, res, rx)
    nb.disconnect()
    na.disconnect()
    check_audio(q, FLOOR_TANDEM)
    assert any(e["callsign"] == "DL1AAA" and e["tg"] == 9022 for e in starts), res
    s = max(cap.streams, key=lambda s: len(s.frames))
    assert s.src == "DL1AAA" and s.ended, res
    return res


def test_link_b_to_a(nodes):
    link_b_to_a(nodes, "test_link_b_to_a")


def test_link_b_to_a_single_stream(nodes):
    """One talk on urfd-b must arrive as one stream under the talker's callsign:
    no short stream under the connector's own callsign before it (see findings)."""
    results = []
    for i in range(3):
        res = link_b_to_a(nodes, f"test_link_b_to_a_run{i}")
        results.append({"streams": [(x["src"], x["frames"]) for x in res["summary"]],
                        "talker_starts": [e["callsign"] for e in res["talker_starts"]]})
        time.sleep(1)
    save("test_link_b_to_a_single_stream", {"runs": results})
    for r in results:
        assert r["talker_starts"] == ["DL1AAA"] and len(r["streams"]) == 1, results


def test_link_a_to_b(nodes):
    """Node on urfd-a TG 9022 -> module V -> SvxReflector client -> urfd-b TG 9022."""
    link = wait_link()
    assert link, "urfd-a's SvxReflector client is not linked on urfd-b"
    na = nodes("DL1BBB", host=A, tg=9022)
    nb = nodes("DL1AAA", host=B, tg=9022)
    time.sleep(0.5)
    pcm = speech(6)
    t0 = time.monotonic()
    nb.start_capture()
    na.send_pcm(pcm)
    nb.wait_quiet(1.5, timeout=15)
    cap = nb.stop_capture()
    rx = cap.pcm()
    q = audio.quality(pcm, rx, "a->b via SvxReflector client")
    st = nb.wait_event("talker_start", since=t0, timeout=1, tg=9022)
    res = {"quality": q, "summary": cap.summary(), "talker_start": st}
    save("test_link_a_to_b", res, rx)
    check_audio(q, FLOOR_TANDEM)
    # SvxReflector semantics: the talker is the node that sends, i.e. urfd-a's connector
    assert st and st["callsign"] == "DB0XYZ-SVX", res


def test_admin_log_since():
    """log gives the last lines and a seq; with since exactly the lines written after it."""
    admin = Admin(A)
    first = admin.cmd("log", lines=2000)
    assert first.get("status") == "ok" and isinstance(first.get("seq"), int), first
    assert first["lines"], "urfd logged nothing yet"
    seq = first["seq"]
    time.sleep(2)
    later = admin.cmd("log", lines=2000, since=seq)
    save("admin_log_since", {"seq": seq, "later": later})
    assert later["seq"] >= seq, later
    assert len(later["lines"]) == later["seq"] - seq, later


def test_admin_login_user():
    """urfd-a has [Admin] User = admin: the password alone or another user does not log in."""
    wrong = Admin(A, user="nobody")._call({"cmd": "auth", "user": "nobody", "password": "e2e-admin"})
    time.sleep(2.5)     # a failed login pauses logins from here 2 s, then 4 s
    missing = Admin(A)._call({"cmd": "auth", "password": "e2e-admin"})
    time.sleep(4.5)
    right = Admin(A).login()
    save("admin_login_user", {"wrong": wrong, "missing": missing, "right": {"status": right.get("status")}})
    assert wrong.get("status") == "error", wrong
    assert missing.get("status") == "error", missing
    assert right.get("status") == "ok" and right.get("token"), right
