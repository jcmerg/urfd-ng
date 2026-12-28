"""Group service: the operator's own programs ([Service.<id>]) on the WebSocket path /service.

Stack: E2E_VARIANT=service (config-variants/service). tools/service_run.sh runs this file, sends
urfd-a the SIGHUP a test asks for (SERVICE_CTL) and passes port 10112 of urfd-a on from loopback.
"""
import asyncio
import json
import os
import socket
import time

import pytest
import websockets

from base import Admin, ConnectError, env_host
from clients.m17 import M17Client
from clients.service import ServiceClient
from reload import Reload

HOST = env_host("URFD_A")
LOCAL = 10112       # urfd takes a connection to this port for one from its own host
RELOAD = Reload(os.environ.get("SERVICE_CTL", ""))
TOKENS = {"status": "e2e-status-0123456789", "echo": "e2e-echo-0123456789", "gate": "e2e-gate-0123456789",
          "changing": "e2e-changing-0123456789"}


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
            {"name": "gate", "connected": False, "allow": ["access", "credentials"]},
            {"name": "status", "connected": True, "allow": ["text"]}]
        # what nobody knows, and a second hello, is nothing
        s.send({"type": "foo", "bar": 1})
        s.send({"type": "hello", "service": "gate", "token": "x"})
        s.send(bytes(324))
        assert s.wait_closed(1) is None
        assert not s.messages
    assert wait_for(lambda: not connected()["status"])
    assert log_lines("Service status connected from ") and log_lines("Service status disconnected")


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
    assert log_lines("Service status login refused from ") and log_lines("Service login refused from ")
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
    with pytest.raises(ConnectError, match="credentials need a connection from this host"):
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
