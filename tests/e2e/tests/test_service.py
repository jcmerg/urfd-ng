"""Group service: the operator's own programs ([Service.<id>]) on the WebSocket path /service.

Stack: E2E_VARIANT=service (config-variants/service). tools/service_run.sh runs this file, sends
urfd-a the SIGHUP a test asks for (SERVICE_CTL) and passes port 10112 of urfd-a on from loopback.
"""
import asyncio
import contextlib
import json
import os
import socket
import subprocess
import sys
import time

import numpy as np
import pytest
import websockets

import audio
import floors
from base import Admin, ConnectError, env_host
from clients.dmr import MMDVMClient, encode_pcm
from clients.dmr_master import DmrMaster
from clients.dstar import DExtraClient
from clients.dmr_text import ACK, NACK_FINAL, Radio, motorola, standard
from clients.m17 import M17Client
from clients.service import ServiceClient
from clients.svx import SvxClient
from clients.usrp import USRPClient
from reload import Reload, ini_patch
from test_module_access import ws_snapshot
from test_private import assert_call, background, m17_packets, speech

HOST = env_host("URFD_A")
LOCAL = 10112       # urfd takes a connection to this port for one from its own host
RELOAD = Reload(os.environ.get("SERVICE_CTL", ""))
TOKENS = {"status": "e2e-status-0123456789", "echo": "e2e-echo-0123456789", "gate": "e2e-gate-0123456789",
          "changing": "e2e-changing-0123456789", "links": "e2e-links-0123456789", "few": "e2e-few-0123456789",
          "rundspruch": "e2e-rundspruch-0123456789", "studio": "e2e-studio-0123456789"}


def service(name, **kw):
    kw.setdefault("token", TOKENS[name])
    return ServiceClient(HOST, name, **kw)


def connected():
    """The services as the admin socket lists them: name -> connected."""
    return {s["name"]: s["connected"] for s in Admin(HOST).cmd("services_status")["services"]}


def wait_for(cond, timeout=5.0):
    end = time.monotonic() + timeout
    while not cond():
        if time.monotonic() > end:
            return False
        time.sleep(0.1)
    return True


def log_lines(text, n=300):
    return [line for line in Admin(HOST).cmd("log", lines=n).get("lines", []) if text in line]


def test_login():
    with service("status") as s:
        assert s.welcome["version"] == 1 and s.welcome["numbers"] == [4711, 4712] and s.welcome["allow"] == ["text"]
        assert s.welcome["urfd"].count(".") == 2
        st = Admin(HOST).cmd("services_status")
        assert st["status"] == "ok"
        assert st["services"] == [
            {"name": "changing", "connected": False, "allow": ["position"]},
            {"name": "echo", "connected": False, "allow": ["text", "voice"]},
            {"name": "few", "connected": False, "allow": ["text"]},
            {"name": "gate", "connected": False, "allow": ["access", "credentials"]},
            {"name": "links", "connected": False, "allow": ["text", "voice"]},
            {"name": "rundspruch", "connected": False, "allow": ["text", "announce"]},
            {"name": "status", "connected": True, "allow": ["text"]},
            {"name": "studio", "connected": False, "allow": ["announce", "listen"]}]
        # what nobody knows, and a second hello, is nothing
        s.send({"type": "foo", "bar": 1})
        s.send({"type": "hello", "service": "gate", "token": "x"})
        s.send(bytes(324))
        assert s.wait_closed(1) is None
        assert not s.messages
    assert wait_for(lambda: not connected()["status"])
    assert any("(text" in line for line in log_lines("Service status connected from ")) and log_lines("Service status disconnected")


@pytest.mark.parametrize("data,code,reason", [
    ('{"type":"send_text","ref', 1007, "no JSON object with a type"),
    ("[1,2]", 1007, "no JSON object with a type"),
    (bytes(7), 1007, "binary message of a wrong length"),
    (bytes(325), 1009, "message too long"),
    ('{"type":"foo","text":"' + "x" * 16384 + '"}', 1009, "message too long"),
], ids=["half", "array", "binary7", "binary325", "long"])
def test_broken_message(data, code, reason):
    """Only the connection it came on ends."""
    with service("echo") as other, service("status") as s:
        s.send({"type": "foo", "text": "x" * 16000})    # still fits
        s.send(data)
        assert s.wait_closed() == (code, reason)
        assert wait_for(lambda: not connected()["status"])
        assert connected()["echo"] and other.wait_closed(0.5) is None


def test_first_message():
    for first in ({"type": "send_text"}, bytes(324)):
        s = ServiceClient(HOST, hello=None)
        s.connect()
        s.send(first)
        assert s.wait_closed() == (1008, "hello comes first")


def test_no_hello():
    s = ServiceClient(HOST, hello=None)
    t0 = time.monotonic()
    s.connect()
    assert s.wait_closed(8) == (1008, "no hello")
    assert 4 < time.monotonic() - t0 < 7


def test_wrong_token():
    """Refused, then a pause for this service from this address; the token is in no answer and no log."""
    with pytest.raises(ConnectError, match="login refused"):
        service("status", token="wrong-0123456789").connect()
    with pytest.raises(ConnectError, match="too many attempts"):
        service("status").connect()
    with service("echo"):       # another program of the same host
        pass
    with pytest.raises(ConnectError, match="login refused"):
        ServiceClient(HOST, "nobody", "wrong-0123456789").connect()
    # the token given as the name
    with pytest.raises(ConnectError):
        ServiceClient(HOST, "wrong-0123456789", "nobody").connect()
    assert any(": wrong token" in line for line in log_lines("Service status login refused from "))
    assert any(": pause after" in line for line in log_lines("Service status login refused from "))
    assert any(": no section [Service.nobody]" in line for line in log_lines("Service login refused from "))
    assert not log_lines("0123456789")
    time.sleep(2.2)
    with service("status"):
        pass


def test_replaced():
    with service("status") as first:
        with service("status") as second:
            assert first.wait_closed() == (1008, "replaced by another login")
            assert connected()["status"] and second.wait_closed(0.5) is None


def test_credentials_only_local():
    with pytest.raises(ConnectError, match="credentials need a direct connection from this host"):
        service("gate").connect()
    with service("gate", port=LOCAL) as s:
        assert s.welcome["allow"] == ["access", "credentials"]
        assert connected()["gate"]


def test_reload():
    """The changed service is disconnected, the other one stays; a removed one is gone."""
    with service("status") as status, service("changing") as changing:
        with RELOAD.ini_changed("[Service.changing]\nToken = e2e-changed-0123456789\n"):
            assert changing.wait_closed() == (1008, "the service was changed")
            assert status.wait_closed(0.5) is None and connected()["status"]
            with pytest.raises(ConnectError, match="login refused"):
                service("changing").connect()
        # the pause after it ended with the reload
        assert wait_for(lambda: not connected()["changing"])
        time.sleep(1)
        with service("changing") as again:
            with RELOAD.ini_changed("[Service.changing]\nToken = -\nAllow = -\n"):    # an error: all stays as it was
                assert again.wait_closed(1) is None and connected()["changing"]


def test_dead_program():
    """A program that never answers the end of its connection does not hold its place."""
    s = service("status")
    s.connect()
    s.ws.socket.shutdown(socket.SHUT_RD)
    s.ws.socket.close()
    with service("status") as again:
        assert connected()["status"] and again.wait_closed(1) is None


def test_dashboard():
    """The dashboard's clients get what they always got, a program none of it, and a program's
    messages are no admin commands."""
    async def dashboard(path):
        async with websockets.connect(f"ws://{HOST}:10102{path}") as ws:
            types = [json.loads(await asyncio.wait_for(ws.recv(), 5))["event_type"] for _ in range(2)]
            await ws.send(json.dumps({"id": 1, "cmd": "status"}))
            while True:
                m = json.loads(await asyncio.wait_for(ws.recv(), 5))
                if m["event_type"] == "reply":
                    return types, m["payload"]["status"]

    with service("status") as s:
        s.send({"type": "foo", "id": 1, "cmd": "snapshot"})
        s.send({"type": "auth", "id": 2, "cmd": "auth", "user": "admin", "password": "e2e-admin"})
        for path in ("/", "/ws", "/ws/service"):
            types, status = asyncio.run(dashboard(path))
            assert types == ["initial_connect", "state_snapshot"] and status == "error", path
        c = M17Client(HOST, callsign="DL1AAA", module="S")      # an event for the dashboard
        c.connect()
        c.disconnect()
        time.sleep(0.5)
        assert not s.messages and s.closed is None


# ------------------------------------------------------------------ texts

ALICE, BOB, EVE, GRACE, NINA, NOBODY = 1234001, 1234002, 1234005, 1234007, 1234014, 1234567
SECRET = "Gr\u00fc\u00dfe SECRETTEXT7"      # in every text


@pytest.fixture
def no_text_logged():
    yield
    assert not log_lines("SECRETTEXT7", 2000)


@contextlib.contextmanager
def hotspot(dmrid=ALICE, repeater_id=None, password="secret", **kw):
    c = MMDVMClient(HOST, dmrid=dmrid, repeater_id=repeater_id, password=password, autolink=False, **kw)
    c.connect()
    c.start_capture()
    try:
        yield c
    finally:
        c.disconnect()


@contextlib.contextmanager
def m17(callsign="DL1GGG"):
    c = M17Client(HOST, callsign=callsign, module="S")
    c.connect()
    try:
        yield c
    finally:
        c.disconnect()


@pytest.fixture(scope="module")
def network():
    """NET1 with Nina's radio"""
    net = DmrMaster(62041, NINA, 9101)
    assert net.login(30) == "ok"
    net.start_capture()
    yield net
    net.close()


def came(s, to, text, dmrid=ALICE, call="DL1AAA", mode="DMR", via="hotspot", auth="login"):
    m = s.wait("text")
    assert m == {"type": "text", "to": to, "text": text,
                 "from": {"id": dmrid, "call": call, "mode": mode, "via": via, "auth": auth}}, m


def write(s, frm, to, text, ref=1):
    s.send({"type": "send_text", "ref": ref, "from": frm, "to": to, "text": text})


def result(s, ref=1, timeout=10.0):
    """(result, reason or None) of the text"""
    m = s.wait("text_result", timeout, ref=ref)
    return m and (m["result"], m.get("reason"))


def confirm(radio, text):
    """the radio gets this text and says so as Motorola's do"""
    p = radio.wait()
    assert p and p.get("text", "").strip() == text, p
    radio.respond(p)
    if "number" in p:
        radio.ack_text(p)


def packets(client, *want):
    wait_for(lambda: len(client.packets) >= len(want), 5)
    assert [p for _, p in client.packets] == list(want)


@pytest.mark.parametrize("fmt", [motorola, standard])
def test_text_radio(fmt, no_text_logged):
    """A radio writes to a service and gets its answer, in its format."""
    text = f"{SECRET} {fmt.__name__}"
    with hotspot() as h, service("status") as s:
        radio = Radio(h, 4711)
        radio.write(text, fmt)
        came(s, 4711, text)
        p = radio.wait()
        assert p and p["response"] == ACK, p
        if fmt is motorola:
            ack = radio.wait()
            assert ack and ack.get("tms_ack"), ack
            radio.respond(ack)
        write(s, 4711, ALICE, "answer " + text)
        confirm(radio, "answer " + text)
        assert result(s) == ("confirmed", None)
        assert not s.messages
        assert log_lines(f"Private message MMDVM -> Service status from DL1AAA ({ALICE}) to 4711, {len(text)} characters, delivered")
        assert log_lines(f"Private message Service status -> MMDVM from 4711 to DL1AAA ({ALICE}), {len(text) + 7} characters, delivered")


def test_text_m17(no_text_logged):
    """An M17 station writes to the name, in any module's packet mode, and gets its answer."""
    text = SECRET + " m17"
    with m17() as c, service("status") as s:
        c.send_packet(text.encode() + b"\0", dst="STATUS")
        came(s, "STATUS", text, GRACE, "DL1GGG", "M17", "m17", "none")
        write(s, "STATUS", "DL1GGG", "answer " + text)
        assert result(s) == ("delivered", None)
        write(s, 4712, "dl1ggg", "again " + text, ref="b")      # a number goes out as the name
        assert result(s, "b") == ("delivered", None)
        packets(c, *[p for t in ("answer ", "again ") for p in m17_packets("STATUS", "DL1GGG", t + text)])


def test_text_first(no_text_logged):
    """The service writes first, by ID, callsign and from its name."""
    with hotspot() as h, service("status") as s:
        radio = Radio(h, 4711)
        for ref, (frm, to) in enumerate(((4711, ALICE), ("status", "DL1AAA"))):
            write(s, frm, to, f"{SECRET} {ref}", ref)
            confirm(radio, f"{SECRET} {ref}")
            assert result(s, ref) == ("confirmed", None)


def test_text_results(no_text_logged):
    with hotspot() as h, service("status") as s:
        radio = Radio(h, 4711)
        write(s, 4711, ALICE, SECRET)
        radio.respond(radio.wait(), NACK_FINAL)
        r = result(s)
        assert r and r[0] == "failed" and "refused" in r[1], r
        write(s, 4711, ALICE, SECRET + " 2", 2)
        assert result(s, 2, 40) == ("unconfirmed", "sent 3 times, the radio did not confirm it")
        for ref, (to, why) in enumerate(((NOBODY, "not reachable"), ("N0CALL", "not reachable"), (4713, "a service"),
                                         ("TEXTBOT", "a service"), (4712, "a service")), 10):
            write(s, 4711, to, SECRET, ref)
            r = result(s, ref)
            assert r and r[0] == "failed" and r[1].startswith(why), (to, r)
        assert not s.messages


def test_text_no_name(no_text_logged):
    with m17() as c, service("links") as s:
        write(s, 4714, "DL1GGG", SECRET)
        assert result(s) == ("failed", "the service has no Name, which M17 needs")
        packets(c)


def test_text_callsign_of_a_number(no_text_logged):
    """A callsign whose ID in the database is a service's number is a station, not the service."""
    with m17() as c, service("status") as s, service("links") as other:
        write(s, 4711, "DB0CCC", SECRET)
        assert result(s) == ("failed", "not reachable")
        c.send_packet(SECRET.encode() + b"\0", dst="DB0CCC")
        assert wait_for(lambda: any("dropped: not reachable" in line and "from DL1GGG" in line for line in log_lines("to DB0CCC")))
        assert not other.wait("text", 1) and not other.messages


def test_text_errors(no_text_logged):
    """What cannot be sent gets an error with its ref, and no result."""
    def error(s, ref):
        m = s.wait("error", ref=ref)
        return m and m["reason"]

    with service("status") as s, service("changing") as c:
        write(s, 4713, ALICE, SECRET, 1)
        assert error(s, 1) == "from: a number or the name of this service"
        write(s, 4711, "@ALL", SECRET, 2)
        assert error(s, 2) == "to: a DMR ID or a callsign"
        write(s, 4711, ALICE, "", 3)
        assert error(s, 3) == "text: there is none"
        write(s, [4711], ALICE, SECRET, 4)
        assert error(s, 4)
        write(c, 4711, ALICE, SECRET, 5)
        assert error(c, 5) == "not allowed (Allow = text)"
        assert not s.wait("text_result", 1) and not s.messages and not c.messages


def test_text_rate(no_text_logged):
    """Rate = 3 within a minute, a new connection does not start again."""
    for refs in ((1, 2), (3, 4)):
        with service("few") as s:
            for ref in refs:
                write(s, 4715, NOBODY, SECRET, ref)
                if ref == 4:
                    assert s.wait("error") == {"type": "error", "ref": 4, "reason": "rate"}
                else:
                    assert result(s, ref) == ("failed", "not reachable")


def test_text_auth(no_text_logged):
    """What stands behind the station's ID."""
    for dmrid, call, login, auth in ((ALICE, "DL1AAA", dict(repeater_id=123400102), "login"),
                                     (BOB, "DL1BBB", dict(repeater_id=ALICE), "none"),
                                     (EVE, "DL1EEE", dict(password="any"), "shared")):
        with hotspot(dmrid, **login) as h, service("status") as s:
            Radio(h, 4712).write(f"{SECRET} {auth}")
            came(s, 4712, f"{SECRET} {auth}", dmrid, call, auth=auth)


def test_text_not_connected(no_text_logged):
    with hotspot() as h, m17() as c:
        Radio(h, 4711).write(SECRET + " nobody there")
        c.send_packet(SECRET.encode() + b"\0", dst="STATUS")
        why = "dropped: not reachable: service status is not connected"
        assert wait_for(lambda: any("DL1AAA" in line for line in log_lines(why)) and any("DL1GGG" in line for line in log_lines(why)))


def test_text_link(network, no_text_logged):
    """A station of a DMR network, only with Links = true, both ways."""
    with service("status") as s, service("links") as l:
        Radio(network, 4711).write(SECRET + " link")
        assert wait_for(lambda: log_lines("dropped: not reachable: service status is not for stations on a link (Links)"))
        write(s, 4711, NINA, SECRET)
        r = result(s)
        assert r and r[0] == "failed" and "(Links)" in r[1], r
        radio = Radio(network, 4714)
        radio.write(SECRET + " link")
        came(l, 4714, SECRET + " link", NINA, "DL1NNN", via="link", auth="none")
        assert radio.wait()["response"] == ACK
        ack = radio.wait()
        assert ack and ack.get("tms_ack"), ack
        radio.respond(ack)
        write(l, 4714, NINA, "answer " + SECRET)
        confirm(radio, "answer " + SECRET)
        assert result(l) == ("confirmed", None)
        assert not s.messages


def test_text_earlier_life(no_text_logged):
    """A program that starts again and counts its refs from 1 gets no result of what it sent before."""
    with hotspot() as h:
        radio = Radio(h, 4711)
        with service("status") as s:
            write(s, 4711, ALICE, SECRET + " before")
            p = radio.wait()
        assert wait_for(lambda: not connected()["status"])
        with service("status") as s:
            radio.respond(p)
            radio.ack_text(p)
            assert wait_for(lambda: log_lines("Service status -> MMDVM"))
            assert not s.wait("text_result", 3) and not s.messages


def test_text_replaced(no_text_logged):
    """The same when another login takes the place while the text is on its way."""
    with hotspot() as h, service("status") as first:
        radio = Radio(h, 4711)
        write(first, 4711, ALICE, SECRET + " replaced")
        p = radio.wait()
        with service("status") as second:
            radio.respond(p)
            radio.ack_text(p)
            assert wait_for(lambda: log_lines("Service status -> MMDVM"))
            assert not second.wait("text_result", 3) and not second.messages


def test_example_echo(no_text_logged):
    """docs/examples/echo.py as its comments say how to run it"""
    log = open("/tmp/echo.log", "w+")
    echo = subprocess.Popen([sys.executable, "/examples/echo.py", f"ws://{HOST}:10102/service", "echo"],
                            env={**os.environ, "URFD_TOKEN": TOKENS["echo"]}, stdout=log, stderr=log)
    try:
        assert wait_for(lambda: connected()["echo"])
        time.sleep(0.5)
        with hotspot() as h, m17() as c:
            radio = Radio(h, 4713)
            for text, answer in (("Ping", "pong"), (SECRET, f"Echo: {SECRET} (DL1AAA, DMR)"), ("help", None), ("time", None),
                                 (f"Echo: {SECRET}", "")):
                radio.write(text)
                assert radio.wait()["response"] == ACK
                ack = radio.wait()
                assert ack and ack.get("tms_ack"), ack
                radio.respond(ack)
                if answer == "":        # its own answer: none
                    assert not radio.wait(5)
                    break
                p = radio.wait()
                assert p and (p["text"].strip() == answer if answer else p["text"]), p
                radio.respond(p)
                radio.ack_text(p)
            c.send_packet(SECRET.encode() + b"\0", dst="TEXTBOT")
            packets(c, *m17_packets("TEXTBOT", "DL1GGG", f"Echo: {SECRET} (DL1GGG, M17)"))
        assert echo.poll() is None
    finally:
        echo.terminate()
        echo.wait(5)
        log.seek(0)
        out = log.read()
    assert "SECRETTEXT7" not in out and "Traceback" not in out and "failed" not in out, out


# ------------------------------------------------------------------ calls

ambe = pytest.mark.needs_ambe


def radio_call(h, to, pcm, **kw):
    return h.send_pcm(pcm, tg=to, private=True, **kw)


def m17_call(c, pcm, to="TEXTBOT"):
    return c.send_pcm(pcm, dst=to)


def call_from(s, to, dmrid=ALICE, call="DL1AAA", mode="DMR", via="hotspot", auth="login"):
    """a station's call_start, its number"""
    m = s.wait("call_start")
    assert m and m == {"type": "call_start", "call": m["call"], "to": to,
                       "from": {"id": dmrid, "call": call, "mode": mode, "via": via, "auth": auth}}, m
    return m["call"]


def calls(s, to, frm=4713, ref=1):
    """the program calls: what became of it"""
    s.send({"type": "call", "ref": ref, "from": frm, "to": to})
    return s.wait("call_state", ref=ref)


def up(s, to, frm=4713, ref=1):
    m = calls(s, to, frm, ref)
    assert m and m["state"] == "up" and "reason" not in m, m
    return m["call"]


def heard(client, n=1):
    """the transmissions it got, all of them ended"""
    client.wait_quiet(1.0, timeout=20)
    got = client.stop_capture()
    assert len(got.streams) == n and all(x.ended for x in got.streams), got.summary()
    client.start_capture()
    return got


def tone(seconds):
    """without a vocoder of the runner"""
    n = int(seconds * 8000) // 160 * 160
    return (8000 * np.sin(np.arange(n) * 2 * np.pi * 700 / 8000)).astype(np.int16)


@ambe
def test_call_both_ways():
    """Two stations call at once and the service answers both in the same calls, a third finds it busy."""
    pcm = speech(8)
    with hotspot() as h, hotspot(BOB) as third, m17() as c, service("echo") as s:
        c.start_capture()
        talk = [background(radio_call, h, 4713, pcm)]
        a = call_from(s, 4713)
        talk.append(background(m17_call, c, pcm))
        b = call_from(s, "TEXTBOT", GRACE, "DL1GGG", "M17", "m17", "none")
        radio_call(third, 4713, speech(0.5))
        assert wait_for(lambda: log_lines("from DL1BBB (1234002) to 4713 dropped: busy"))
        s.send({"type": "talk_start", "call": a})       # it has to wait for the end
        assert s.wait("error") == {"type": "error", "call": a, "reason": "busy"}
        for t in talk:
            t.join()
        for call in (a, b):
            assert s.wait("talk_end", call=call)
        came_dmr, came_m17 = s.pcm(a), s.pcm(b)
        dmr_floor = audio.quality(pcm, audio.decode("dmr", encode_pcm(pcm)))["pesq"] - floors.get("dmr_loopback_margin")
        m17_floor = audio.quality(pcm, audio.decode("c2_3200", audio.encode("c2_3200", pcm)))["pesq"] - 0.5

        talk = [background(s.talk, call, pcm) for call in (a, b)]
        for t in talk:
            t.join()
        got_dmr, got_m17 = heard(h), heard(c)
        assert_call(got_dmr.streams[0], 4713, ALICE)
        assert (got_m17.streams[0].src, got_m17.streams[0].dst) == ("TEXTBOT", "DL1GGG"), got_m17.summary()
        q = {"DMR to PCM": (audio.quality(pcm, came_dmr), dmr_floor), "M17 to PCM": (audio.quality(pcm, came_m17), m17_floor),
             "PCM to DMR": (audio.quality(pcm, got_dmr.pcm(0)), dmr_floor), "PCM to M17": (audio.quality(pcm, got_m17.pcm(0)), m17_floor)}
        print({k: (v["pesq"], round(floor, 2), v["level_deg"]) for k, (v, floor) in q.items()})
        assert all(v["pesq"] and v["pesq"] >= floor for v, floor in q.values()), q

        # the station once more: the same call, until the program hangs up in the middle
        t = background(radio_call, h, 4713, speech(2))
        assert s.wait("talk_start", call=a)
        s.send({"type": "hangup", "call": a})
        assert s.wait("call_end") == {"type": "call_end", "call": a, "reason": "hangup"}
        t.join()
        time.sleep(0.5)
        assert not s.messages
        assert log_lines("Private call P1 MMDVM -> Service echo from DL1AAA (1234001) to 4713")
        assert log_lines("transcoded DMR to PCM") and log_lines("transcoded PCM to M17") and log_lines("cut: the service has ended the call")


@ambe
def test_call_made():
    """The program calls: who can be reached, and what is wrong with it."""
    with hotspot() as h, hotspot(BOB) as other, m17() as c, service("echo") as s, service("status") as text:
        c.start_capture()
        for ref, (to, why) in enumerate(((NOBODY, "not reachable"), ("STATUS", "a service")), 10):
            m = calls(s, to, ref=ref)
            assert m["state"] == "unreachable" and m["reason"].startswith(why) and "call" not in m, m
        s.send({"type": "call", "ref": 1, "from": 4711, "to": ALICE})
        assert s.wait("error", ref=1)["reason"] == "from: a number or the name of this service"
        s.send({"type": "talk_start", "ref": 2, "call": 4000000})
        assert s.wait("error") == {"type": "error", "ref": 2, "call": 4000000, "reason": "there is no such call"}
        s.send_audio(4000000, tone(0.02))
        s.send({"type": "hangup", "call": "x"})
        assert "wrong type" in s.wait("error")["reason"]
        text.send({"type": "call", "ref": 3, "from": 4711, "to": ALICE})
        assert text.wait("error", ref=3)["reason"] == "not allowed (Allow = voice)"
        radio_call(h, 4711, speech(0.5))
        assert wait_for(lambda: log_lines("dropped: service status takes no calls"))

        # another call has her slot
        t = background(radio_call, other, ALICE, speech(2))
        time.sleep(1.0)
        assert calls(s, ALICE)["state"] == "busy"
        t.join()
        heard(h)
        time.sleep(4.5)     # the hang time

        a, b = up(s, "DL1AAA"), up(s, "DL1GGG", ref=2)      # from the number, which is the name for M17
        for to in (ALICE, BOB):
            assert calls(s, to, ref=3)["state"] == "busy"   # in a call with her, and Calls = 2
        for call in (a, b):
            s.talk(call, tone(1))
        got = heard(h)
        assert_call(got.streams[0], 4713, ALICE)
        assert heard(c).streams[0].src == "TEXTBOT"
        # she answers in the same call
        radio_call(h, 4713, speech(1))
        m17_call(c, speech(1))
        for call in (a, b):
            assert s.wait("talk_start", call=call) and s.wait("talk_end", call=call)
            assert len(s.pcm(call)) >= 7000
            s.send({"type": "hangup", "call": call})
            assert s.wait("call_end", call=call)["reason"] == "hangup"
        assert not s.messages, s.messages


@ambe
def test_call_audio_rules():
    """Too much, a gap, none at all, and the station that talks over the program."""
    with hotspot() as h, service("echo") as s:
        call = up(s, ALICE)
        s.send({"type": "talk_start", "call": call})
        pcm = tone(3)
        for n in range(150):    # 3 s at once: two are kept
            s.send_audio(call, pcm[n * 160:(n + 1) * 160])
        assert s.wait("error") == {"type": "error", "call": call, "reason": "too fast"}
        time.sleep(2.7)         # they are over, silence goes out
        s.send_audio(call, pcm[:160])
        assert s.wait("error", 4) == {"type": "error", "call": call, "reason": "no audio"}
        got = heard(h).streams[0]
        assert 4.0 < got.t_end - got.t_start < 5.6 and 200 <= len(got.frames) <= 280, (got.t_end - got.t_start, len(got.frames))

        t = background(s.talk, call, tone(4))
        time.sleep(1.5)
        radio_call(h, 4713, speech(2))
        t.join()
        assert s.wait("talk_start", call=call) and s.wait("talk_end", call=call)
        assert len(s.pcm(call)) >= 15000
        # a hotspot that talks itself gets no end
        h.wait_quiet(1.0)
        got, = h.stop_capture().streams
        h.start_capture()
        assert got.t_end - got.t_start < 2.5
        s.talk(call, tone(0.5))     # and on it goes
        heard(h)
        assert not s.messages, s.messages


@ambe
def test_call_program_gone():
    """The program is killed while it talks to one station and another talks to it: all is free afterwards."""
    with hotspot() as h, m17() as c:
        c.start_capture()
        s = service("echo")
        s.connect()
        t = background(radio_call, h, 4713, speech(3))
        call_from(s, 4713)
        call = up(s, "DL1GGG", "TEXTBOT")
        s.send({"type": "talk_start", "call": call})
        for n in range(50):     # it goes in the middle of this
            s.send_audio(call, tone(0.02))
        time.sleep(0.4)
        s.ws.socket.shutdown(socket.SHUT_RDWR)
        assert wait_for(lambda: not connected()["echo"])
        heard(c)        # with an end
        t.join()
        with service("echo") as s:
            time.sleep(0.5)
            assert not s.messages and not s.audio
            a, b = up(s, ALICE), up(s, "DL1GGG", ref=2)
            for call in (a, b):
                s.talk(call, tone(0.5))
            heard(h), heard(c)
            assert not s.messages, s.messages
        assert not any(" at " in line for line in log_lines("added with protocol Service echo (login ", 2000))
        assert wait_for(lambda: len(log_lines("removed with protocol Service echo", 2000)) >= len(log_lines("added with protocol Service echo", 2000)))


@ambe
def test_call_ends():
    """20 s without talk, the station's client gone, rejected."""
    with hotspot() as h, service("echo") as s:
        with m17() as c:
            m17_call(c, speech(0.5))
            t0 = time.monotonic()
            b = call_from(s, "TEXTBOT", GRACE, "DL1GGG", "M17", "m17", "none")
            a = up(s, ALICE)
            c.disconnect()
            assert s.wait("call_end", call=b)["reason"] == "gone"
        assert s.wait("call_end", 25, call=a)["reason"] == "timeout"
        assert 19 < time.monotonic() - t0 < 24
        s.wait("talk_end")
        t = background(radio_call, h, 4713, speech(1))
        a = call_from(s, 4713)
        s.send({"type": "reject", "call": a})
        assert s.wait("call_end", call=a)["reason"] == "rejected"
        t.join()
        assert not s.messages, s.messages


@ambe
def test_call_link(network):
    """A station of a DMR network calls and is called, with Links = true only."""
    with service("echo") as s, service("links") as l:
        radio_call(network, 4713, speech(0.5))
        assert wait_for(lambda: log_lines("dropped: not reachable: service echo is not for stations on a link (Links)"))
        network.start_capture()
        t = background(radio_call, network, 4714, speech(2))
        call = call_from(l, 4714, NINA, "DL1NNN", via="link", auth="none")
        t.join()
        assert l.wait("talk_end", call=call)
        l.talk(call, tone(1))
        assert_call(heard(network).streams[0], 4714, NINA)
        assert not s.messages and not l.messages


@ambe
def test_call_example_echo():
    """docs/examples/echo.py plays what was said."""
    log = open("/tmp/echo_call.log", "w+")
    echo = subprocess.Popen([sys.executable, "/examples/echo.py", f"ws://{HOST}:10102/service", "echo"],
                            env={**os.environ, "URFD_TOKEN": TOKENS["echo"]}, stdout=log, stderr=log)
    try:
        assert wait_for(lambda: connected()["echo"])
        time.sleep(0.5)
        with hotspot() as h, m17() as c:
            c.start_capture()
            pcm = speech(3)
            t = background(radio_call, h, 4713, pcm)
            m17_call(c, pcm)
            t.join()
            for client in (h, c):
                got = heard(client)
                q = audio.quality(pcm, got.pcm(0))
                assert q["coverage"] > 0.9 and q["env_corr"] > 0.8, q
        assert echo.poll() is None
    finally:
        echo.terminate()
        echo.wait(5)
        log.seek(0)
        out = log.read()
    assert "Traceback" not in out and "error" not in out, out


# ------------------------------------------------------------------ on a module

@contextlib.contextmanager
def on_module(*clients):
    """linked, and hearing"""
    try:
        for c in clients:
            c.connect()
            c.start_capture()
        yield
    finally:
        for c in clients:
            c.disconnect()


def free(s, module, timeout=9.0):
    """nobody talks there any more; the seconds until then"""
    t0 = time.monotonic()
    assert s.wait("module_free", timeout, module=module, free=True), s.messages
    return time.monotonic() - t0


@ambe
def test_announce(network):
    """All modes hear it, a linked network only with Links; never over a station and 5 s after it."""
    dstar = DExtraClient(HOST, callsign="DL1CCC", module="A")
    m17 = M17Client(HOST, callsign="DL1GGG", module="A")
    fm = SvxClient(HOST, callsign="DL1BBB", tg=9001)
    node = USRPClient(HOST, module="A")
    pcm = speech(3)
    with hotspot(BOB, send_options="TS2=9001") as dmr, on_module(dstar, m17, fm, node), \
            service("rundspruch") as s, service("studio") as studio:
        assert {(m["module"], m["free"]) for m in (s.wait("module_free") for _ in range(4))} == {(x, True) for x in "ABEZ"}
        network.start_capture()
        answer = []
        t = background(lambda: answer.append(s.announce("A", pcm, ref=5)))
        time.sleep(1.5)
        assert source_codec("A") == 8       # PCM, clean
        t.join()
        m = answer[0]
        assert m == {"type": "announce_state", "ref": 5, "module": "A", "state": "up", "call": m["call"]}
        assert s.wait("module_free") == {"type": "module_free", "module": "A", "free": False}
        assert s.wait("announce_state") == {"type": "announce_state", "call": m["call"], "module": "A", "state": "ended"}
        for c in (dmr, dstar, m17, fm):
            got = heard(c)
            q = audio.quality(pcm, got.pcm(0))
            assert q["coverage"] > 0.9 and q["env_corr"] > 0.8, (c.name, q)
            assert "DL1PPP" in str(got.streams[0].src) or 1234016 in (got.streams[0].src, got.streams[0].meta.get("src_id")), (c.name, got.summary())
        assert not network.stop_capture().streams and not node.stop_capture().streams
        free(s, "A")

        # a station first
        t = background(m17.send_pcm, speech(2))
        assert s.wait("module_free", module="A", free=False)
        assert s.announce("A") == {"type": "announce_state", "ref": 1, "module": "A", "state": "busy"}
        t.join()
        time.sleep(1.5)
        assert s.announce("A")["state"] == "busy"
        assert free(s, "A") > 2.5
        for c in (dmr, dstar, m17, fm):
            c.stop_capture()
            c.start_capture()

        # Links = true; the program does not get its own, but that of the other one
        assert [studio.wait("module_start") for _ in range(2)][0]["from"]["callsign"] == "DL1PPP"
        studio.wait("module_end"), studio.wait("module_end")
        network.start_capture()
        node.start_capture()
        assert studio.announce("A", tone(2))["state"] == "up"
        got = heard(network).streams[0]
        assert got.meta["src_id"] == 1234015, got.meta
        assert len(node.stop_capture().streams) == 1
        heard(m17)
        assert not studio.wait("module_start", 0.5)


def source_codec(module):
    return next(m.get("codec_in") for m in Admin(HOST).cmd("tc_stats")["modules"] if m["module"] == module)


@ambe
def test_announce_analog():
    """"analog": true is a recording of FM: USRP for tcd; else PCM. Anything but true or false is an error."""
    m17 = M17Client(HOST, callsign="DL1GGG", module="B")
    with on_module(m17), service("rundspruch") as s:
        for fields, codec in (({"analog": True}, 6), ({"analog": False}, 8)):
            free(s, "B")
            t = background(lambda: s.announce("B", speech(2), **fields))
            time.sleep(1.5)
            assert source_codec("B") == codec
            t.join()
            heard(m17)
        free(s, "B")
        s.send({"type": "announce_start", "ref": 9, "module": "B", "analog": "yes"})
        assert s.wait("error"), s.messages
        assert not s.wait("announce_state", 0.5, state="up")


def test_announce_ends():
    """MaxTx, the operator, and what is refused."""
    m17 = M17Client(HOST, callsign="DL1GGG", module="B")
    with on_module(m17), service("rundspruch") as s, service("status") as text:
        free(s, "B")        # as it is at the login
        for module in ("T", "", "AB"):
            assert s.announce(module) is None
            assert s.wait("error", ref=1)["reason"] == "module: one of this service's Modules"
        text.send({"type": "announce_start", "ref": 1, "module": "A"})
        assert text.wait("error", ref=1)["reason"] == "not allowed (Allow = announce)"
        # three times the same error is one line of this login
        assert wait_for(lambda: log_lines("Service status: error: not allowed (Allow = announce)"))
        assert wait_for(lambda: log_lines("Service rundspruch: error: module: one of this service's Modules"))

        m = s.announce("E", tone(3))        # MaxTxE = 2
        assert s.wait("announce_state")["reason"] == "maxtx" and m["state"] == "up"
        assert wait_for(lambda: log_lines("Service rundspruch: announcement on module E ended early: maxtx"))

        t = background(s.announce, "B", tone(3), ref=2)
        time.sleep(1.5)
        assert Admin(HOST).cmd("service_stop", name="rundspruch")["status"] == "ok"
        assert s.wait("announce_state", state="ended")["reason"] == "operator"
        t.join()
        got = heard(m17).streams[0]
        assert got.t_end - got.t_start < 2.5
        assert connected()["rundspruch"]

        # between two pieces: it is told all the same
        free(s, "B")
        s.announce("B", tone(0.5), ref=3)
        assert "reason" not in s.wait("announce_state", state="ended")
        time.sleep(1.0)
        assert Admin(HOST).cmd("service_stop", name="rundspruch")["status"] == "ok"
        assert s.wait("announce_state") == {"type": "announce_state", "call": 0, "state": "ended", "reason": "operator"}
        assert Admin(HOST).cmd("service_stop", name="gate")["status"] == "error"
        assert "name" in Admin(HOST).cmd("service_stop")["message"]


def test_announce_no_echo():
    """The echo module plays a station's transmission back, no announcement."""
    m17 = M17Client(HOST, callsign="DL1GGG", module="Z")
    station = M17Client(HOST, callsign="DL1HHH", module="Z")
    with on_module(m17, station), service("rundspruch") as s:
        assert s.announce("Z", tone(1))["state"] == "up"
        time.sleep(6)
        assert [x.src.split()[0] for x in m17.stop_capture().streams] == ["DL1PPP"]
        m17.start_capture()
        station.send_pcm(tone(1))
        time.sleep(6)
        assert len(m17.stop_capture().streams) == 2


@ambe
def test_listen():
    """The transmissions of its modules, who talks and their audio; nothing else."""
    dstar = DExtraClient(HOST, callsign="DL1CCC", module="A")
    m17 = M17Client(HOST, callsign="DL1GGG", module="A")
    other = M17Client(HOST, callsign="DL1HHH", module="B")
    hidden = M17Client(HOST, callsign="N0CALL", module="E")
    pcm = speech(2)
    with hotspot(ALICE, send_options="TS2=9001") as dmr, on_module(dstar, m17, other, hidden), \
            service("studio") as s, service("rundspruch") as deaf, service("echo") as echo:
        node = [n for n in ws_snapshot()["links"] if n["callsign"].strip().startswith("DL1OOO")]
        assert len(node) == 1 and node[0]["modules"] == "AE" and "ip" not in node[0], node
        beside = background(other.send_pcm, pcm)
        for c, call, mode in ((dmr, "DL1AAA", "MMDVM"), (dstar, "DL1CCC", "DExtra"), (m17, "DL1GGG", "M17")):
            c.send_pcm(pcm)
            m = s.wait("module_start")
            assert m == {"type": "module_start", "module": "A", "stream": m["stream"], "from": m["from"]}
            assert m["from"]["callsign"] == call and m["from"]["mode"] == mode, m
            assert s.wait("module_end") == {"type": "module_end", "module": "A", "stream": m["stream"]}
            q = audio.quality(pcm, s.pcm(m["stream"]))
            assert q["coverage"] > 0.9 and q["env_corr"] > 0.8, (mode, q)
            time.sleep(2.0)
        beside.join()
        n = len(s.audio)
        radio_call(dmr, 4713, speech(0.5))
        assert echo.wait("call_start")
        time.sleep(0.5)
        assert len(s.audio) == n
        hidden.send_pcm(tone(0.5))
        m = s.wait("module_start")
        assert m == {"type": "module_start", "module": "E", "stream": m["stream"]}
        assert s.wait("module_end")
        assert not [x for _, x in s.messages if x["type"] != "module_free"]
        assert not deaf.audio and not deaf.wait("module_start", 0.1)
    assert wait_for(lambda: not [n for n in ws_snapshot()["links"] if n["callsign"].strip().startswith("DL1OOO")])


def test_announce_example_bulletin():
    """docs/examples/bulletin.py asks, plays the file in pieces, and lets a station in between."""
    pcm = speech(4)
    audio.save_wav("/tmp/bulletin.wav", pcm)
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-i", "/tmp/bulletin.wav", "/tmp/bulletin.mp3"], check=True)
    log = open("/tmp/bulletin.log", "w+")
    m17 = M17Client(HOST, callsign="DL1GGG", module="B")
    station = M17Client(HOST, callsign="DL1HHH", module="B")
    with hotspot() as h, on_module(m17, station):
        program = subprocess.Popen(
            [sys.executable, "/examples/bulletin.py", f"ws://{HOST}:10102/service", "rundspruch", "--file", "file:///tmp/bulletin.mp3",
             "--module", "B", "--piece", "3", "--ask", str(ALICE), "--state", "/tmp/bulletin.last", "--now"],
            env={**os.environ, "URFD_TOKEN": TOKENS["rundspruch"]}, stdout=log, stderr=log)
        try:
            radio = Radio(h, 4716)
            assert "START or STOP?" in radio.wait()["text"]
            time.sleep(1)
            assert not m17.streams
            radio.write("start")
            assert wait_for(lambda: len(m17.streams) == 1 and m17.streams[0].ended, 15)
            station.send_pcm(speech(1))
            assert program.wait(30) == 0
            time.sleep(1.0)
            got = m17.stop_capture()
        finally:
            program.kill()
            program.wait(5)
            log.seek(0)
            out = log.read()
    assert [x.src.split()[0] for x in got.streams] == ["DL1PPP", "DL1HHH", "DL1PPP"], (got.summary(), out)
    first, talk, second = got.streams
    assert second.t_start - talk.t_end > 4.5
    assert abs(len(first.frames) + len(second.frames) - len(pcm) / 160) < 25, got.summary()
    assert "Traceback" not in out and "error" not in out and "bulletin: done" in out, out


@contextlib.contextmanager
def restarted(patch):
    """urfd-a started again with its urfd.ini patched (what a reload does not take over), and back"""
    path = RELOAD.ini()
    with open(path) as f:
        orig = f.read()

    def restart(text):
        with open(path, "w") as f:
            f.write(text)
        RELOAD.ask("term")
        time.sleep(2)

        def started():
            try:
                return len(connected()) == len(TOKENS)
            except (OSError, KeyError, ValueError):
                return False
        assert wait_for(started, 20)
    try:
        restart(ini_patch.apply(orig, patch))
        yield
    finally:
        restart(orig)


@ambe
def test_call_one_channel():
    """Channels = 1: a talk that is over leaves the channel at once, to the answer and to the next talk."""
    with restarted("[Private]\nChannels = 1"), hotspot() as h, service("echo") as s:
        made = []       # up once tcd is there again
        assert wait_for(lambda: made.append(calls(s, ALICE)) or made[-1]["state"] == "up", 20), made[-1]
        call = made[-1]["call"]
        s.talk(call, tone(1), ahead=0)
        assert wait_for(lambda: h.streams)      # she has its end
        time.sleep(0.1)
        radio_call(h, 4713, speech(1))
        assert s.wait("talk_start", call=call) and s.wait("talk_end", call=call)
        assert len(s.pcm(call)) >= 7000
        heard(h)

        # the next talk while the last one is on its way through tcd
        for gap in (0.03, 0.05):
            for _ in range(2):
                s.talk(call, tone(1), ahead=0)
                time.sleep(gap)
        # one that starts before the last one's audio is out goes on in the same transmission
        h.wait_quiet(1.0, timeout=20)
        got = h.stop_capture()
        assert 2 <= len(got.streams) <= 4 and all(x.ended for x in got.streams), got.summary()
        assert sum(len(x.frames) for x in got.streams) >= 4 * 49, got.summary()
        assert not s.messages, s.messages
        assert not log_lines("it talks itself")


@ambe
def test_call_no_tcd():
    """Without tcd there is no voice, either way; texts go on (last of the calls: tcd starts again)."""
    try:
        RELOAD.ask("stop tcd-a-1")
        with hotspot() as h, service("echo") as s:
            radio_call(h, 4713, speech(0.5))
            assert wait_for(lambda: log_lines("to 4713 dropped: no transcoder channel free"))
            assert calls(s, ALICE) == {"type": "call_state", "ref": 1, "state": "unreachable", "reason": "no transcoder channel free"}
            assert not s.messages
    finally:
        RELOAD.ask("start tcd-a-1")


def test_first_service_by_reload(no_text_logged):
    """urfd started without a service: the reload that brings the first one is enough."""
    path = RELOAD.ini()
    with open(path) as f:
        orig = f.read()
    head, _, rest = orig.partition("[Service.status]")
    try:
        with open(path, "w") as f:
            f.write(head + rest[rest.index("[MMDVMClient.NET1]"):])
        RELOAD.ask("term")
        time.sleep(2)

        def started():
            try:
                return Admin(HOST).cmd("services_status")["services"] == []
            except (OSError, KeyError, ValueError):
                return False
        assert wait_for(started, 20)
    finally:
        with open(path, "w") as f:
            f.write(orig)
        RELOAD.sighup()
    assert wait_for(lambda: "status" in connected())
    with hotspot() as h, service("status") as s:
        Radio(h, 4711).write(SECRET + " first")
        came(s, 4711, SECRET + " first")
