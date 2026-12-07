"""Group modaccess: [Modules] Protocols<M> and HideUnlisted against urfd-a.

Stack: E2E_VARIANT=modaccess (config-variants/modaccess): module P (transcoded) open to M17
only (ProtocolsP = M17) and HideUnlisted = P. M17 talks on P; D-Star, DMR and the others
must neither link to P nor hear it. The tests that send or hear D-Star or DMR
audio need an AMBE codec plugin (needs_ambe). Results: /e2e/out/results/modaccess/<test>.json.
"""
import asyncio
import json
import os
import time

import pytest

import audio
from base import Admin, env_host
from clients.dmr import MMDVMClient
from clients.dstar import DCSClient, DExtraClient, DPlusClient
from clients.m17 import M17Client

HOST = env_host("URFD_A")
OUT = "/e2e/out/results/modaccess"
TG_P = 4016     # the module talkgroup of P (4001 + its index)


def save(name, res):
    os.makedirs(OUT, exist_ok=True)
    with open(f"{OUT}/{name}.json", "w") as f:
        json.dump(res, f, indent=1, default=str)


def speech(seconds=2.0):
    return audio.load_fixture("en_male")[: int(seconds * audio.FS)]


def log_lines(n=400):
    return Admin(HOST).cmd("log", lines=n).get("lines", [])


def m17(callsign, listen=False, module="P"):
    c = M17Client(HOST, callsign=callsign, module=module, listen=listen)
    c.connect()
    return c


def ws_snapshot(timeout=5.0):
    """The state snapshot of urfd's WebSocket (:10102): last heard."""
    import websockets

    def find(o):
        if isinstance(o, dict):
            if "last_heard" in o:
                return o
            for v in o.values():
                r = find(v)
                if r is not None:
                    return r
        return None

    async def go():
        async with websockets.connect(f"ws://{HOST}:10102", open_timeout=timeout) as ws:
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                s = find(json.loads(await asyncio.wait_for(ws.recv(), timeout)))
                if s is not None:
                    return s
        return None
    return asyncio.run(go())


def test_m17_on_closed_module():
    """The protocol P is open to works there (else the tests below prove nothing)."""
    rx = m17("DL1CCC", listen=True)
    tx = m17("DL1BBB")
    try:
        time.sleep(1.0)
        rx.start_capture()
        tx.send_pcm(speech())
        rx.wait_quiet(quiet=1.5, timeout=10)
        cap = rx.stop_capture()
    finally:
        tx.disconnect()
        rx.disconnect()
    save("m17_on_p", {"streams": cap.summary()})
    assert cap.streams, "M17 on P did not reach the other M17 client on P"


@pytest.mark.parametrize("cls", [DExtraClient, DCSClient])
def test_link_to_closed_module_refused(cls):
    c = cls(HOST, module="P", callsign="DL1DDD", gw_module="D")
    linked = True
    try:
        c.connect(timeout=3.0)
    except Exception:
        linked = False
    finally:
        try:
            c.disconnect()
        except Exception:
            pass
    lines = [l for l in log_lines() if "closed to" in l and "link refused" in l]
    save(f"closed_link_{cls.__name__}", {"linked": linked, "log": lines[-2:]})
    assert not linked, f"{cls.__name__} linked to module P"
    assert lines, "no 'closed to ... link refused' line"


@pytest.mark.needs_ambe
def test_stream_to_closed_module_rejected():
    """DPlus links to the reflector and names the module per transmission."""
    rx = m17("DL1CCC", listen=True)
    c = DPlusClient(HOST, module="P", callsign="DL1EEE", gw_module="E")
    try:
        c.connect()
        rx.start_capture()
        c.send_pcm(speech())
        time.sleep(1.5)
        cap = rx.stop_capture()
    finally:
        c.disconnect()
        rx.disconnect()
    lines = [l for l in log_lines() if "is closed to" in l and "rejecting stream" in l]
    save("closed_stream_dplus", {"streams": cap.summary(), "log": lines[-2:]})
    assert not cap.streams, "D-Star audio reached module P"
    assert lines, "no 'is closed to ... rejecting stream' line"


@pytest.mark.needs_ambe
def test_closed_module_sends_nothing_out():
    """M17 on P must not reach a D-Star station, not even a DPlus one that takes every module."""
    c = DPlusClient(HOST, module="P", callsign="DL1EEE", gw_module="E", filter_module=False)
    tx = m17("DL1BBB")
    try:
        c.connect()
        time.sleep(1.0)
        c.start_capture()
        tx.send_pcm(speech())
        time.sleep(1.5)
        cap = c.stop_capture()
    finally:
        tx.disconnect()
        c.disconnect()
    save("closed_sends_nothing", {"streams": cap.summary()})
    assert not cap.streams, "module P went out to DPlus"


def test_open_module_unaffected():
    c = DExtraClient(HOST, module="A", callsign="DL1FFF", gw_module="F")
    c.connect()
    c.disconnect()


def test_hide_unlisted():
    """HideUnlisted = P: a talker in no ID database stays off the dashboard (last heard);
    a listed one on P is shown, and so is the unlisted one on A (not in HideUnlisted)."""
    def talk(cs, module):
        tx = m17(cs, module=module)
        try:
            time.sleep(0.5)
            tx.send_pcm(speech(1.0))
        finally:
            tx.disconnect()
        time.sleep(0.5)

    def heard():
        time.sleep(1.0)
        s = ws_snapshot() or {}
        return [(e.get("callsign", "").strip(), e.get("on_module")) for e in s.get("last_heard", [])]

    talk("DL9ZZZ", "P")
    talk("DL1BBB", "P")
    on_p = heard()
    talk("DL9ZZZ", "A")     # the positive control: the same talker on a module that shows all
    on_a = heard()
    save("hide_unlisted", {"after_p": on_p[:10], "after_a": on_a[:10]})
    assert not [h for h in on_p if h[0].startswith("DL9ZZZ")], on_p
    assert any(cs.startswith("DL1BBB") and m == "P" for cs, m in on_p), on_p
    assert any(cs.startswith("DL9ZZZ") and m == "A" for cs, m in on_a), on_a


@pytest.mark.needs_ambe
def test_dmr_closed_tg_dropped():
    """A hotspot linked on A dials the module talkgroup of P (closed to MMDVM): the call is
    dropped, it does not go out on A instead, and P does not hear it."""
    rx = DExtraClient(HOST, module="A", callsign="DL1CCC", gw_module="C")
    rx.connect()
    p = m17("DL1HHH", listen=True)
    hs = MMDVMClient(HOST, dmrid=1234001, callsign="DL1AAA", module="A", password="secret")
    try:
        assert hs.login() == "ok"
        hs.link(wait=0.05)
        time.sleep(1.0)
        rx.start_capture()
        p.start_capture()
        hs.send_pcm(speech(), tg=TG_P)
        time.sleep(1.5)
        cap = rx.stop_capture()
        cap_p = p.stop_capture()
    finally:
        hs.disconnect()
        p.disconnect()
        rx.disconnect()
    lines = [l for l in log_lines() if "closed to MMDVM" in l]
    save("dmr_closed_tg", {"streams_a": cap.summary(), "streams_p": cap_p.summary(), "log": lines[-2:]})
    assert not cap.streams, "the call went out on module A"
    assert not cap_p.streams, "the call reached module P"
    assert lines, "no 'closed to MMDVM' line"
