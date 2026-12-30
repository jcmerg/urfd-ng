"""Group access: [Access] of urfd-a, who may listen and talk (rules in urfd.ini and a SQLite file,
a program that decides), and the logins of [Credentials] Backend = api.

Stack: E2E_VARIANT=access (config-variants/access). tools/access_run.sh runs this file and sends
urfd-a the SIGHUP a test asks for (ACCESS_CTL) and passes port 10112 of urfd-a on from loopback. S and T are not transcoded; the tests on A and
those with DMR audio need an AMBE codec plugin. Results: /e2e/out/results/access/<test>.json.
"""
import asyncio
import json
import os
import socket
import sqlite3
import subprocess
import sys
import threading
import time

import numpy as np
import pytest

import audio
from base import Admin, ConnectError, env_host
from clients.dmr import DMRPlusClient, MMDVMClient
from clients.dmr_text import ACK, Radio
from clients.dstar import DCSClient, DExtraClient, DPlusClient
from clients.m17 import M17Client, M17Reflector
from clients.nxdn import NXDNClient
from clients.openbridge import OBPPeer
from clients.p25 import P25Client
from clients.service import ServiceClient
from clients.svx import SvxClient
from clients.ysf import YSFClient
from reload import Reload

HOST = env_host("URFD_A")
OUT = "/e2e/out/results/access"
RELOAD = Reload(os.environ.get("ACCESS_CTL", ""))
TG_S, TG_T = 4019, 4020


def save(name, res):
    os.makedirs(OUT, exist_ok=True)
    with open(f"{OUT}/{name}.json", "w") as f:
        json.dump(res, f, indent=1, default=str)


def speech(seconds=2.0):
    n = int(seconds * audio.FS)
    pcm = audio.load_fixture("en_male")
    pcm = np.tile(pcm, n // len(pcm) + 1)
    pcm = np.asarray(pcm[:n], dtype="int16")
    return pcm[: n - n % (6 * audio.FRAME)]


def log_lines(text, n=300):
    return [line for line in Admin(HOST).cmd("log", lines=n).get("lines", []) if text in line]


class Links:
    """The clients of a test, linked, and all of them gone at its end."""

    def __init__(self):
        self.clients = []

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        for c in self.clients:
            try:
                c.disconnect()
            except Exception:
                pass
        time.sleep(0.3)

    def add(self, client):
        self.clients.append(client)
        client.connect()
        return client

    def m17(self, callsign, module, listen=False):
        return self.add(M17Client(HOST, callsign=callsign, module=module, listen=listen))

    def hotspot(self, dmrid, callsign, module, **kw):
        kw.setdefault("autolink", False)
        return self.add(MMDVMClient(HOST, dmrid=dmrid, callsign=callsign, module=module, password="secret", **kw))


def heard(talk, *listeners):
    """What each of the listeners hears of a transmission: seconds of it, 0 for none."""
    time.sleep(0.3)
    for c in listeners:
        c.start_capture()
    talk()
    time.sleep(2.0)
    caps = [c.stop_capture() for c in listeners]
    return [round(sum(s.t_end - s.t_start for s in c.streams), 1) if any(len(s.frames) > 5 for s in c.streams) else 0
            for c in caps]


def test_m17_link():
    with Links() as on:
        with pytest.raises(ConnectError, match="NACK"):
            on.m17("DL1BBB", "S")
        on.m17("DL1BBB", "T")
    assert log_lines("DL1BBB") and log_lines("may not listen on module S")
    assert Admin(HOST).cmd("access_status")["rules"] == 8


@pytest.mark.parametrize("cls,kw", [(DExtraClient, {"gw_module": "E"}), (DCSClient, {"gw_module": "E"}),
                                    (DMRPlusClient, {"dmrid": 1234005})])
def test_other_links(cls, kw):
    with Links() as on:
        with pytest.raises(ConnectError):
            on.add(cls(HOST, module="S", callsign="DL1EEE", **kw))
        on.add(cls(HOST, module="T", callsign="DL1EEE", **kw))


def test_listener_does_not_talk():
    with Links() as on:
        listener, other = on.m17("DL1CCC", "T"), on.m17("DL1AAA", "T")
        hears = heard(lambda: other.send_pcm(speech()), listener)
        talks = heard(lambda: listener.send_pcm(speech()), other)
        other.packets.clear()
        listener.send_packet(b"hello\0")
        time.sleep(0.5)
        packets = len(other.packets)
        other.send_packet(b"hello\0")
        time.sleep(0.5)
        got = len(listener.packets)
    lines = log_lines("may not talk on module T")
    save("listener", {"hears": hears, "talks": talks, "packets": packets, "got": got, "log": lines})
    assert hears[0] > 1 and talks == [0] and packets == 0 and got == 1
    assert len(lines) == 1, lines


def test_private_message():
    with Links() as on:
        refused, allowed, to = on.m17("DL1GGG", "T"), on.m17("DL1AAA", "T"), on.m17("DL1HHH", "T")
        refused.send_packet(b"hello\0", dst="DL1HHH")
        time.sleep(0.5)
        none = len(to.packets)
        allowed.send_packet(b"hello\0", dst="DL1HHH")
        time.sleep(0.5)
        one = len(to.packets)
    assert (none, one) == (0, 1)
    assert log_lines("the station may not talk (Access)")


@pytest.mark.needs_ambe
@pytest.mark.parametrize("static", [True, False])
def test_hotspot_loses_one_module(static):
    """TGs on S and T: the rule against S takes S alone, and it hears S again once the rule is gone."""
    options = f"TS1={TG_S};TS2={TG_T}" if static else None
    with Links() as on:
        dave = on.hotspot(1234004, "DL1DDD", "T", send_options=options)
        bob = on.hotspot(1234002, "DL1BBB", "T")
        alice = on.hotspot(1234001, "DL1AAA", "S")
        if not static:
            dave.link(TG_S, 1)
            dave.link(TG_T, 2)
        s = heard(lambda: alice.send_pcm(speech(), tg=TG_S), dave)
        t = heard(lambda: bob.send_pcm(speech(), tg=TG_T), dave)
        # its call to S is dropped, it does not go out on T
        back = heard(lambda: dave.send_pcm(speech(), tg=TG_S, slot=2), alice, bob)
        res = {"s": s, "t": t, "back": back}
        if static:
            with RELOAD.ini_changed("[Access]\nRule3 = -\n"):
                time.sleep(2)
                res["without"] = heard(lambda: alice.send_pcm(speech(), tg=TG_S), dave)
            time.sleep(2)
            res["with"] = heard(lambda: alice.send_pcm(speech(), tg=TG_S), dave)
            res["t again"] = heard(lambda: bob.send_pcm(speech(), tg=TG_T), dave)
        save(f"hotspot_{'static' if static else 'dynamic'}", res)
        assert s == [0] and t[0] > 1 and back == [0, 0], res
        if static:
            assert res["without"][0] > 1 and res["with"] == [0] and res["t again"][0] > 1, res


def utc(seconds):
    return time.strftime("%Y-%m-%dT%H:%M:%S", time.gmtime(time.time() + seconds))


def test_until_cuts_the_talker():
    """Default = listen and a rule that lets the station talk until in the middle of its transmission."""
    with Links() as on:
        talker, listener = on.m17("DL1AAA", "T"), on.m17("DL1HHH", "T", listen=True)
        frames = speech(9.0)
        audio.encode("c2_3200", frames)
        with RELOAD.ini_changed(f"[Access]\nDefault = listen\n+Rule20 = DL1AAA; until={utc(6)}\n"):
            first = heard(lambda: talker.send_pcm(frames), listener)
            again = heard(lambda: talker.send_pcm(speech()), listener)
        time.sleep(1.5)
        after = heard(lambda: talker.send_pcm(speech()), listener)
    lines = log_lines("cut, not allowed any more (Access)")
    save("until", {"first": first, "again": again, "after": after, "log": lines})
    assert 2 < first[0] < 7.5 and again == [0] and after[0] > 1 and lines


def test_reload_unlinks():
    """A reload with a rule against linked stations: they are told, and a talker is cut."""
    with Links() as on:
        stations = [on.m17("DL1AAA", "T"),
                    on.add(DExtraClient(HOST, module="T", callsign="DL1FFF", gw_module="F")),
                    on.add(DCSClient(HOST, module="T", callsign="DL1FFF", gw_module="F"))]
        other = on.m17("DL1HHH", "T")
        with RELOAD.ini_changed("[Access]\n+Rule20 = DL1AAA; modules=T; listen=no\n+Rule21 = DL1FFF; modules=T; listen=no\n"):
            end = time.monotonic() + 12
            while time.monotonic() < end and (stations[0].linked or len(log_lines("DL1FFF")) == 0
                                              or len(log_lines("is no longer allowed to link")) < 3):
                time.sleep(0.3)
            gone = log_lines("is no longer allowed to link")
            assert not stations[0].linked and len(gone) >= 3, gone
            assert other.linked
            with pytest.raises(ConnectError, match="NACK"):
                on.m17("DL1AAA", "T")
        time.sleep(1.5)
        on.m17("DL1AAA", "T")


def test_bad_reload_keeps_the_rules():
    with RELOAD.ini_changed("[Access]\n+Rule20 = DL1AAA; talk=maybe\n"):
        assert Admin(HOST).cmd("access_status")["rules"] == 8
        with Links() as on, pytest.raises(ConnectError):
            on.m17("DL1BBB", "S")


LISTENERS = {
    "ysf": lambda cs: YSFClient(HOST, callsign=cs),
    "nxdn": lambda cs: NXDNClient(HOST, callsign=cs),
    "p25": lambda cs: P25Client(HOST, callsign=cs),
    "dplus": lambda cs: DPlusClient(HOST, callsign=cs, module="A", gw_module="I", filter_module=False),
    "svx": lambda cs: SvxClient(HOST, callsign=cs, tg=9001),
}


@pytest.mark.needs_ambe
@pytest.mark.parametrize("mode", LISTENERS)
def test_autolinked_does_not_hear(mode):
    """The ones that have no link request to refuse: silent on A, and heard again without the rule."""
    refused, allowed = ("DL1CCC", "DL1AAA") if mode == "svx" else ("DL1III", "DL1JJJ")
    rule = 6 if mode == "svx" else 7
    with Links() as on:
        clients = [on.add(LISTENERS[mode](cs)) for cs in (refused, allowed)]
        talker = on.m17("DL1HHH", "A")
        time.sleep(1)
        res = {"rule": heard(lambda: talker.send_pcm(speech()), *clients)}
        with RELOAD.ini_changed(f"[Access]\nRule{rule} = -\n"):
            time.sleep(2)
            res["without"] = heard(lambda: talker.send_pcm(speech()), *clients)
        time.sleep(2)
        res["again"] = heard(lambda: talker.send_pcm(speech()), *clients)
    save(f"autolink_{mode}", res)
    for when in ("rule", "again"):
        assert res[when][0] == 0 and res[when][1] > 1, res
    assert min(res["without"]) > 1, res


@pytest.mark.needs_ambe
def test_svx_node_does_not_talk():
    """A node that may not talk reaches neither the module nor the other nodes on the TG."""
    with Links() as on:
        node, other = (on.add(SvxClient(HOST, callsign=cs, tg=9001)) for cs in ("DL1CCC", "DL1AAA"))
        m17 = on.m17("DL1HHH", "A", listen=True)
        time.sleep(0.5)
        res = heard(lambda: node.send_pcm(speech()), other, m17)
    assert res == [0, 0], res


@pytest.mark.needs_ambe
def test_svx_talker_is_cut():
    """A reload that forbids it in the middle of its transmission: the other nodes lose it, too."""
    with Links() as on:
        node, other = (on.add(SvxClient(HOST, callsign=cs, tg=9001)) for cs in ("DL1BBB", "DL1AAA"))
        m17 = on.m17("DL1HHH", "A", listen=True)
        pcm = speech(12.0)
        time.sleep(0.5)
        for c in (other, m17):
            c.start_capture()
        talk = threading.Thread(target=node.send_pcm, args=(pcm,))
        talk.start()
        time.sleep(3)
        with RELOAD.ini_changed("[Access]\n+Rule20 = DL1BBB; mode=SVXServer; modules=A; talk=no\n"):
            talk.join()
            time.sleep(2)
            res = [round(sum(s.t_end - s.t_start for s in c.stop_capture().streams), 1) for c in (other, m17)]
    save("svx_cut", {"seconds": res})
    assert all(2 < r < 8 for r in res), res


LOGIN = "[Access]\n+Rule20 = *; modules=T; talk=login\n"


def test_talk_needs_a_login():
    """talk=login: M17 has no password; the same callsign's hotspot from the same address proves it."""
    pcm = speech()
    with RELOAD.ini_changed(LOGIN), Links() as on:
        listener = on.m17("DL1HHH", "T", listen=True)
        talker, stranger = on.m17("DL1BBB", "T"), on.m17("DL1KKK", "T")
        res = {"without": heard(lambda: talker.send_pcm(pcm), listener)}
        # 1234005 has an empty password: anybody may log in with it, that proves nothing
        on.hotspot(1234005, "DL1EEE", "T")
        other = on.m17("DL1EEE", "T")
        hotspot = on.hotspot(1234002, "DL1BBB", "T")
        time.sleep(2)
        res["with"] = heard(lambda: talker.send_pcm(pcm), listener)
        res["other callsign"] = heard(lambda: stranger.send_pcm(pcm), listener)
        res["empty password"] = heard(lambda: other.send_pcm(pcm), listener)
        hotspot.disconnect()
        time.sleep(2)
        res["after it"] = heard(lambda: talker.send_pcm(pcm), listener)
        linked = [c.linked for c in (talker, stranger, other)]
    lines = log_lines("has not logged in with a password, module T needs that to talk")
    save("login", {**res, "linked": linked, "log": lines})
    assert res["without"] == res["other callsign"] == res["empty password"] == [0], res
    assert res["with"][0] > 1 and res["after it"][0] > 1, res
    assert all(linked) and lines


def test_listen_needs_a_login():
    """listen=login: linked but silent, until the login is there, and then without linking again."""
    pcm = speech()
    # module I: transcoded, D-Star hears M17
    rule = "[Access]\n+Rule20 = *; modules=I; listen=login\n+Rule21 = DL1HHH; modules=I\n"
    with RELOAD.ini_changed(rule), Links() as on:
        free = on.m17("DL1HHH", "I")
        talker = on.m17("DL1DDD", "I")
        dcs = on.add(DCSClient(HOST, module="I", callsign="DL1DDD", gw_module="D"))
        time.sleep(3)
        res = {"linked": [talker.linked, dcs.linked], "hears without": heard(lambda: free.send_pcm(pcm), talker, dcs),
               "talks without": heard(lambda: talker.send_pcm(pcm), free)}
        time.sleep(12)     # the protocols look at their links meanwhile
        res["poll"] = getattr(dcs, "poll", b"")[7:8].decode()    # a gateway answers only for its module
        res["still"] = [len(nodes(p, "DL1DDD")) for p in ("M17", "DCS")]
        res["needed"] = [n.get("login_needed") for n in nodes("DCS", "DL1DDD")]
        on.hotspot(1234004, "DL1DDD", "I")
        time.sleep(3)
        res["needed"] += [n.get("login_needed") for n in nodes("DCS", "DL1DDD")]
        res["hears with"] = heard(lambda: free.send_pcm(pcm), talker, dcs)
        res["talks with"] = heard(lambda: talker.send_pcm(pcm), free)
    save("listen_login", res)
    assert res["linked"] == [True, True] and res["still"] == [1, 1] and res["poll"] == "I" and res["needed"] == ["I", None], res
    assert res["hears without"] == [0, 0] and res["talks without"] == [0], res
    assert min(res["hears with"]) > 1 and res["talks with"][0] > 1, res


def test_rule_with_modes():
    """mode= with several names: those and no others."""
    pcm = speech()
    with RELOAD.ini_changed("[Access]\n+Rule20 = *; mode=M17,DCS; modules=I; talk=no\n"), Links() as on:
        listener = on.m17("DL1HHH", "I", listen=True)
        m17 = on.m17("DL1KKK", "I")
        dcs = on.add(DCSClient(HOST, module="I", callsign="DL1JJJ", gw_module="J"))
        dextra = on.add(DExtraClient(HOST, module="I", callsign="DL1LLL", gw_module="L"))
        secs = [heard(lambda: c.send_pcm(pcm), listener)[0] for c in (m17, dcs, dextra)]
    assert secs[:2] == [0, 0] and secs[2] > 1, secs


@pytest.mark.needs_ambe
def test_rule_for_links():
    """link: what a link to another network gets and brings; Default is not for it."""
    pcm = speech()
    res = {}
    with Links() as on:
        alice = on.hotspot(1234001, "DL1AAA", "S")
        peer = on.add(OBPPeer(HOST, tg=9101))
        peer.dmrid = 1234002    # DL1BBB: the rules for a station on S are not for a link

        def both():
            t0 = time.monotonic()
            heard(lambda: alice.send_pcm(pcm, tg=TG_S), peer)
            out = len(peer.received("DMRD", "DMRE", since=t0)) > 5
            return out, heard(lambda: peer.send_pcm(pcm, tg=9101), alice)[0] > 1

        res["none"] = both()
        for name, rule in (("talk", "link; mode=OpenBridge; modules=S; talk=no"), ("listen", "link; modules=S; listen=no"),
                           ("other", "link; mode=URF,DCSClient; listen=no")):
            with RELOAD.ini_changed(f"[Access]\n+Rule20 = {rule}\n"):
                res[name] = both()
        with RELOAD.ini_changed("[Access]\nDefault = deny\n+Rule20 = 1234001\n"):
            res["deny"] = both()
    save("links", res)
    assert res == {"none": (True, True), "talk": (True, False), "listen": (False, False), "other": (True, True), "deny": (True, True)}, res


def test_rule_for_m17_links():
    """An M17 reflector linked by the protocol that has stations as well: voice and texts, both ways."""
    pcm = speech(1.0)
    res = {}
    interlink = os.path.join(os.path.dirname(RELOAD.ini()), "urfd.interlink")
    with open(interlink) as f:
        orig = f.read()
    try:
        with open(interlink, "a") as f:
            f.write(f"\nM17-TST {socket.gethostbyname(socket.gethostname())} T 17001\n")
        RELOAD.sighup()
        with Links() as on:
            peer = on.add(M17Reflector(HOST))
            alice, bob = on.m17("DL1AAA", "T"), on.m17("DL1HHH", "T")

            def ways():
                peer.voice.clear()
                peer.packets.clear()
                bob.packets.clear()
                hears = heard(lambda: alice.send_pcm(pcm), bob)[0] > 0.5
                alice.send_packet(b"hello\0")
                time.sleep(0.5)
                there = hears, len(bob.packets) == 1, len(peer.voice) > 5, len(peer.packets) == 1
                # and from it
                bob.packets.clear()
                hears = heard(lambda: peer.send_pcm(pcm, src="DL1PPP"), bob)[0] > 0.5
                peer.send_packet(b"hello\0", src="DL1PPP")
                time.sleep(0.5)
                return *there, hears, len(bob.packets) == 1

            res["none"] = ways()
            with RELOAD.ini_changed("[Access]\n+Rule20 = link; mode=M17; modules=T; listen=no\n"):
                res["listen"] = ways()
            with RELOAD.ini_changed("[Access]\n+Rule20 = link; modules=T; talk=no\n"):
                res["talk"] = ways()
    finally:
        with open(interlink, "w") as f:
            f.write(orig)
        RELOAD.sighup()
    save("m17_links", res)
    # the stations hear each other all the time; listen=no closes both ways
    assert res == {"none": (True,) * 6, "listen": (True, True, False, False, False, False),
                   "talk": (True, True, True, True, False, False)}, res


def test_rule_with_an_address():
    """ip=: the runner's own address is an exception to talk=login, another one is not."""
    pcm = speech()
    ip = socket.gethostbyname(socket.gethostname())
    for rule, hears in ((ip, True), (ip.rsplit(".", 1)[0] + ".0/24", True), ("192.0.2.7", False)):
        with RELOAD.ini_changed(LOGIN + f"+Rule21 = *; ip={rule}; modules=T\n"), Links() as on:
            listener, talker = on.m17("DL1HHH", "T", listen=True), on.m17("DL1KKK", "T")
            secs = heard(lambda: talker.send_pcm(pcm), listener)[0]
            assert (secs > 1) is hears, (rule, secs)


def test_login_page():
    """The dashboard's login: the MMDVM server's ID and password, then the link that is one's own."""
    from websockets.sync.client import connect
    pcm = speech()

    def ask(ws, cmd, **kw):
        ws.send(json.dumps({"cmd": cmd, "id": 7, **kw}))
        end = time.monotonic() + 8
        while time.monotonic() < end:
            m = json.loads(ws.recv(timeout=5))
            if m.get("event_type") == "reply" and m.get("id") == 7:
                return m["payload"]
        raise AssertionError("no answer")

    def offered(ws):
        return json.loads(ws.recv(timeout=5))["payload"]["dashboard"]["login_page"]

    url = f"ws://{HOST}:10102"
    with connect(url, max_size=None) as ws:
        assert offered(ws) is False     # no rule asks for a login
        assert ask(ws, "link_login", user="1234003", password="secret")["status"] == "error"
    with RELOAD.ini_changed(LOGIN + "LoginDays = 2\n"), Links() as on:
        listener = on.m17("DL1HHH", "T", listen=True)
        mine, foreign = on.m17("DL1CCC", "T"), on.m17("DL1KKK", "T")
        with RELOAD.ini_changed("[Access]\nRule2 = -\n"), connect(url, max_size=None) as ws:
            assert offered(ws) is True
            for kw in ({"ticket": ""}, {"ticket": "x", "link": 1}, {}):
                assert ask(ws, "link_allow", **kw)["code"] == "auth"
            # as the hotspot has it, with a suffix
            r = ask(ws, "link_login", user="123400301", password="secret")
            assert r["status"] == "ok" and r["callsign"] == "DL1CCC" and r["days"] == 2, r
            assert "secret" not in json.dumps(r)
            assert [(n["protocol"], n["proven"], n["until"], n["possible"]) for n in r["links"]] == [("M17", False, 0, True)], r
            ticket, link = r["ticket"], r["links"][0]["id"]
            res = {"before": heard(lambda: mine.send_pcm(pcm), listener)}
            others = [n["id"] for n in nodes("M17", "DL1KKK")]
            assert others and ask(ws, "link_allow", ticket=ticket, link=others[0])["status"] == "error"
            r = ask(ws, "link_allow", ticket=ticket, link=link)
            assert r["links"][0]["proven"] and not r["links"][0]["login"] and 0 < r["links"][0]["until"] - time.time() <= 2 * 86400, r
            res["allowed"] = heard(lambda: mine.send_pcm(pcm), listener)
            res["foreign"] = heard(lambda: foreign.send_pcm(pcm), listener)
            # the ticket on another connection, as after a reload of the page
            with connect(url, max_size=None) as other:
                again = ask(other, "link_list", ticket=ticket)
                assert (again["callsign"], again["days"], again["links"][0]["proven"]) == ("DL1CCC", 2, True), again
                second = ask(other, "link_login", user="1234003", password="secret")["ticket"]
                assert ask(other, "link_logout", ticket=second)["status"] == "ok"
                assert ask(other, "link_list", ticket=second)["code"] == "auth"
            time.sleep(1.5)
            stored = os.path.join(os.path.dirname(RELOAD.ini()), "logins.dat")
            res["stored"] = os.path.exists(stored)
            r = ask(ws, "link_end", ticket=ticket, link=link)
            assert not r["links"][0]["proven"], r
            res["taken back"] = heard(lambda: mine.send_pcm(pcm), listener)
            # a wrong password, an ID without one: refused, then a pause
            assert "wrong" in ask(ws, "link_login", user="1234003", password="wrong")["message"]
            assert "too many" in ask(ws, "link_login", user="1234003", password="secret")["message"]
            time.sleep(2.5)
            assert "wrong" in ask(ws, "link_login", user="1234005", password="x")["message"]
    save("login_page", res)
    assert res["before"] == res["foreign"] == res["taken back"] == [0] and res["allowed"][0] > 1, res


def test_dplus_login():
    """It names no module: refused only when the station may listen on none."""
    def login():
        with Links() as on:
            on.add(DPlusClient(HOST, callsign="DL1FFF", module="T", gw_module="F"))
    login()
    with RELOAD.ini_changed("[Access]\n+Rule20 = DL1FFF; mode=DPlus; listen=no\n"):
        with pytest.raises(ConnectError, match="login refused"):
            login()


def nodes(protocol, callsign):
    """The client in the snapshot of urfd's WebSocket (:10102): its JSON objects."""
    import websockets

    def find(o):
        if isinstance(o, dict):
            if o.get("protocol") == protocol and "reflector_module" in o and o["callsign"].startswith(callsign):
                return [o]
            o = list(o.values())
        return [n for v in o for n in find(v)] if isinstance(o, list) else []

    async def go():
        async with websockets.connect(f"ws://{HOST}:10102", open_timeout=5) as ws:
            end = time.monotonic() + 5
            while time.monotonic() < end:
                found = find(json.loads(await asyncio.wait_for(ws.recv(), 5)))
                if found:
                    return found
        return []
    return asyncio.run(go())


@pytest.mark.needs_ambe
def test_dplus_shows_no_refused_module():
    """A DPlus station has the module it talked on last, not one it may no longer listen on."""
    with Links() as on:
        c = on.add(DPlusClient(HOST, callsign="DL1KKK", module="S", gw_module="F"))
        c.send_pcm(speech())
        time.sleep(1)
        before = nodes("DPlus", "DL1KKK")
        gone = len(log_lines("may no longer listen on S", 1000))
        with RELOAD.ini_changed("[Access]\n+Rule20 = DL1KKK; modules=S; listen=no\n"):
            time.sleep(2)
            during = nodes("DPlus", "DL1KKK")
            gone = len(log_lines("may no longer listen on S", 1000)) - gone
        time.sleep(2)
        after = nodes("DPlus", "DL1KKK")
        linked = c.linked
    save("dplus_node", {"before": before, "during": during, "after": after, "lines": gone})
    assert [n["modules"] for n in before + during + after] == ["S", "", "S"]
    assert during[0]["reflector_module"] == " " and gone == 1 and linked


def test_two_refused_talkers():
    """At the same time, on one module each: one log line for each transmission. DL1VVV is refused
    by a rule for its other ID, which M17 does not send."""
    def refused():
        return {cs: len(log_lines(f"Access: {cs} may not talk on module", 1000)) for cs in ("DL1CCC", "DL1VVV")}
    with Links() as on:
        talkers = [on.m17("DL1CCC", "T"), on.m17("DL1VVV", "S")]
        listeners = [on.m17("DL1HHH", "T"), on.m17("DL1AAA", "S")]
        before = refused()

        def talk():
            threads = [threading.Thread(target=t.send_pcm, args=(speech(),)) for t in talkers]
            for t in threads:
                t.start()
            for t in threads:
                t.join()
        res = [heard(talk, *listeners) for _ in range(2)]
        lines = {cs: n - before[cs] for cs, n in refused().items()}
    save("two_refused", {"heard": res, "lines": lines})
    assert res == [[0, 0], [0, 0]] and lines == {"DL1CCC": 2, "DL1VVV": 2}


def test_id_database_loaded():
    """An ID that comes into the DMR ID database after its station has linked."""
    path = os.path.join(os.path.dirname(RELOAD.ini()), "dmrid.dat")
    with open(path) as f:
        orig = f.read()
    with Links() as on, RELOAD.ini_changed("[Access]\n+Rule20 = 1234033; modules=T; listen=no\n"):
        c = on.m17("DL1YYY", "T")
        time.sleep(3)
        assert c.linked
        try:
            with open(path, "w") as f:
                f.write(orig + "1234033;DL1YYY;Yuri;\n")
            end = time.monotonic() + 30     # urfd looks at the file every 10 s
            while time.monotonic() < end and c.linked:
                time.sleep(0.2)
            assert not c.linked, "still linked"
        finally:
            with open(path, "w") as f:
                f.write(orig)


class Table:
    """The rules' table in a SQLite file next to urfd.ini, read by urfd every 5 s."""
    PATCH = "[Access]\nBackend = sqlite\nPath = /usr/local/etc/urfd/access.db\nRefresh = 5\n"

    def __init__(self):
        self.path = os.path.join(os.path.dirname(RELOAD.ini()), "access.db")
        self.remove()

    def remove(self):
        for f in (self.path, self.path + ".away"):
            if os.path.exists(f):
                os.remove(f)

    def sql(self, text, rows=None):
        db = sqlite3.connect(self.path, timeout=10)
        try:
            with db:
                db.executemany(text, rows) if rows else db.execute(text)
        finally:
            db.close()

    @staticmethod
    def status():
        return Admin(HOST).cmd("access_status")

    def read(self, rules=None, connected=True, timeout=12):
        """Waits for a reading after now, with so many rules; the status then."""
        t0 = time.time()
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            st = self.status()
            if st["connected"] == connected and (not connected or st["last_read"] > t0) and rules in (None, st["rules"]):
                return st
            time.sleep(0.2)
        raise AssertionError(f"rules {rules}, connected {connected}: {self.status()}")


def test_database():
    """Rows added, changed, switched off, broken; the file away and back."""
    table = Table()

    def links(callsign="DL1AAA", module="T"):
        try:
            with Links() as on:
                on.m17(callsign, module)
            return True
        except ConnectError:
            return False

    def gone(client):
        end = time.monotonic() + 8
        while time.monotonic() < end and client.linked:
            time.sleep(0.2)
        return not client.linked
    broken = "Access: urfd_access: row 2 left out"
    down = "Access: cannot read urfd_access"
    try:
        with Links() as on, RELOAD.ini_changed(Table.PATCH):
            st = table.read(8)      # urfd has made the file and the table
            assert st["backend"] == "sqlite"
            c = on.m17("DL1AAA", "T")
            table.sql("INSERT INTO urfd_access (id, who, mode, modules, listen) VALUES (1, 'DL1AAA', 'm17', 'T', 'no')")
            table.read(9)
            assert gone(c) and not links()
            table.sql("UPDATE urfd_access SET modules = 'S'")
            table.read(9)
            assert links() and not links(module="S")
            table.sql("UPDATE urfd_access SET modules = 'T', enabled = 0")
            table.read(8)
            assert links()
            # a broken row, and one as exact as Rule4 of urfd.ini
            table.sql("UPDATE urfd_access SET enabled = 1")
            table.sql("INSERT INTO urfd_access (id, who, talk) VALUES (2, 'DL1AAA', 'maybe')")
            table.sql("INSERT INTO urfd_access (id, who, modules) VALUES (3, 'DL1EEE', 'S')")
            table.read(10)
            table.read(10)
            assert not links() and not links("DL1EEE", "S")
            assert len(log_lines(broken, 1000)) == 1, log_lines(broken, 1000)
            # the reason, not the station
            table.sql("INSERT INTO urfd_access (id, who, listen) VALUES (4, 'DL1 QQQ', 'yes')")
            table.sql("INSERT INTO urfd_access (id, who, talk) VALUES (5, 'DL1QQQ', 'perhaps')")
            table.read(10)
            st = table.read(10)
            assert st["left_out"] == [{"reason": "talk: yes, no, ask or login", "rows": 2}, {"reason": "who is no ID, callsign or pattern", "rows": 1}]
            assert "QQQ" not in json.dumps(st) and (st["default"], st["service"]) == ("allow", "gate")

            # an address; a table from before the column ip is read as well, and gets it from its owner
            here = socket.gethostbyname(socket.gethostname())
            table.sql("DELETE FROM urfd_access")
            for ip, linked in (("192.0.2.7", True), (here, False)):
                table.sql(f"INSERT INTO urfd_access (id, who, listen, modules, ip) VALUES (6, 'DL1KKK', 'no', 'T', '{ip}')")
                table.read(9)
                assert links("DL1KKK") is linked
                table.sql("DELETE FROM urfd_access")
            table.sql("ALTER TABLE urfd_access DROP COLUMN ip")
            table.sql("INSERT INTO urfd_access (id, who, listen, modules) VALUES (6, 'DL1KKK', 'no', 'T')")
            table.read(9)
            assert not links("DL1KKK")
            table.sql("ALTER TABLE urfd_access ADD COLUMN ip VARCHAR(64)")
            table.sql("UPDATE urfd_access SET ip = '192.0.2.7'")
            table.read(9)
            assert links("DL1KKK")
            table.sql("DELETE FROM urfd_access")
            table.sql("INSERT INTO urfd_access (id, who, listen) VALUES (1, 'DL1AAA', 'no'), (2, 'DL1EEE', 'yes')")
            table.read(10)

            os.rename(table.path, table.path + ".away")
            table.read(connected=False)
            time.sleep(6)
            assert table.status()["rules"] == 10 and not links()
            assert not os.path.exists(table.path)
            assert len(log_lines(down, 1000)) == 1 and "the rules read last stay" in log_lines(down, 1000)[0]
            os.rename(table.path + ".away", table.path)
            table.sql("DELETE FROM urfd_access")
            table.read(8)
            assert links()

            table.sql("INSERT INTO urfd_access (who, listen) VALUES (?, 'no')", [(f"N0C{i}",) for i in range(10001)])
            table.read(10008)
            table.read(10008)
            assert len(log_lines("more than 10000 rows", 1000)) == 1
            assert table.status()["left_out"] == [{"reason": "more than 10000 rows, only the first 10000 count", "rows": 0}]
        st = table.status()
        assert (st["backend"], st["connected"], st["rules"], st["left_out"]) == ("ini", True, 8, [])
    finally:
        table.remove()


def test_database_down_at_the_start():
    """The rules of urfd.ini and Default count, one error line."""
    text = "Access: cannot read urfd_access"
    before = len(log_lines(text, 1000))
    with Links() as on, RELOAD.ini_changed(Table.PATCH.replace("access.db", "none/access.db")):
        time.sleep(7)
        st = Table.status()
        assert (st["connected"], st["rules"], st["last_read"]) == (False, 8, 0)
        on.m17("DL1AAA", "T")
        with pytest.raises(ConnectError):
            on.m17("DL1BBB", "S")
        lines = log_lines(text, 1000)[before:]
        assert len(lines) == 1 and "only the rules of urfd.ini and Default count" in lines[0], lines


# ---- a program decides (Backend = api, or ask in a rule)

LOCAL = 10112       # urfd takes a connection to this port for one from its own host
GATE = "e2e-gate-0123456789"
API = "[Access]\nBackend = api\n"


class Gate:
    """The service gate. decide(message) says allow, deny, wait, or None for no answer."""

    def __init__(self, decide=lambda m: "allow", ttl=86400):
        self.decide, self.ttl = decide, ttl
        self.asked = []         # every question
        self.passwords = {}     # (service, user): password
        self.credentials = []   # who was looked up

    def __enter__(self):
        self.s = ServiceClient(HOST, "gate", GATE, port=LOCAL)
        self.s.connect()
        self.s.send({"type": "revoke", "who": "*"})     # what a test before this one left
        self.running = True
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()
        return self

    def __exit__(self, *exc):
        self.leave()

    def leave(self):
        if self.running:
            self.running = False
            self.thread.join()
            self.s.disconnect()
            assert wait_for(lambda: not connected("gate"))

    def run(self):
        while self.running:
            m = self.s.wait("access", 0.01)
            if m:
                self.asked.append(m)
                decision = self.decide(m)
                if decision:
                    self.answer(m, decision)
            m = self.s.wait("credential", 0.01)
            if m:
                who = (m["service"], m["user"])
                self.credentials.append(who)
                found = {"password": self.passwords[who]} if who in self.passwords else {}
                self.s.send({"type": "credential_result", "ref": m["ref"], "found": who in self.passwords, **found})

    def answer(self, m, decision):
        self.s.send({"type": "access_result", "ref": m["ref"], "decision": decision, "ttl": self.ttl})

    def questions(self, call, ask=None):
        return [m for m in self.asked if m["from"]["call"] == call and ask in (None, m["ask"])]


def wait_for(cond, timeout=5.0):
    end = time.monotonic() + timeout
    while not cond():
        if time.monotonic() > end:
            return False
        time.sleep(0.05)
    return True


def connected(name):
    return {s["name"]: s["connected"] for s in Admin(HOST).cmd("services_status")["services"]}[name]


def joins(on, callsign, module="T", timeout=6.0, **kw):
    """Asks for the link until there is an answer, as an M17 client does: it, "NACK", or None without one."""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        c = M17Client(HOST, callsign=callsign, module=module, **kw)
        on.clients.append(c)
        try:
            c.connect(timeout=0.4)
            return c
        except ConnectError as e:
            on.clients.remove(c)
            c.stop()
            if "NACK" in str(e):
                return "NACK"
    return None


def test_ask():
    """Allowed and refused stations; one question for each, whatever they do; the rules come first."""
    with RELOAD.ini_changed(API), Links() as on:
        st = Admin(HOST).cmd("access_status")
        assert (st["connected"], st["default"], st["service"], st["service_connected"]) == (False, "ask", "gate", False)
        with Gate(lambda m: "deny" if m["from"]["call"] == "DL1FFF" or (m["from"]["call"], m["ask"]) == ("DL1KKK", "talk") else "allow") as gate:
            st = Admin(HOST).cmd("access_status")
            assert (st["backend"], st["connected"], st["service_connected"], st["rules"]) == ("api", True, True, 8)
            listener, talker, silent = joins(on, "DL1HHH", listen=True), joins(on, "DL1AAA"), joins(on, "DL1KKK")
            assert listener.linked and talker.linked and silent.linked
            assert joins(on, "DL1FFF") == "NACK" and joins(on, "DL1FFF") == "NACK"
            q = gate.questions("DL1AAA")
            assert len(q) == 1 and isinstance(q[0].pop("ref"), int), q
            assert q[0] == {"type": "access", "ask": "listen", "module": "T",
                            "from": {"id": 1234001, "call": "DL1AAA", "mode": "M17", "via": "m17", "auth": "none"}}
            # the first transmission asks and is lost to its end
            res = {"allowed": [heard(lambda: talker.send_pcm(speech()), listener)[0] for _ in range(2)],
                   "refused": heard(lambda: [silent.send_pcm(speech(0.6)) for _ in range(10)], listener)}
            assert len(gate.questions("DL1AAA", "talk")) == len(gate.questions("DL1KKK", "talk")) == 1
            assert len(gate.questions("DL1FFF")) == 1
            # rules of urfd.ini: not asked
            asked = len(gate.asked)
            assert joins(on, "DL1BBB", "S") == "NACK" and len(gate.asked) == asked
            save("ask", res)
            assert res["allowed"][0] == 0 and res["allowed"][1] > 1 and res["refused"] == [0], res


def test_ask_late():
    """An answer after AskTimeout counts from then on, not in the middle of a transmission."""
    with RELOAD.ini_changed(API), Links() as on, Gate(lambda m: None if m["from"]["call"] == "DL1AAA" else "allow") as gate:
        listener = joins(on, "DL1HHH", listen=True)
        assert joins(on, "DL1AAA") == "NACK" and len(gate.asked) == 2
        gate.answer(gate.questions("DL1AAA")[0], "allow")
        talker = joins(on, "DL1AAA")
        assert talker.linked and len(gate.questions("DL1AAA")) == 1

        def talk():
            t = threading.Thread(target=talker.send_pcm, args=(speech(4.0),))
            t.start()
            assert wait_for(lambda: gate.questions("DL1AAA", "talk"))
            time.sleep(0.7)
            gate.answer(gate.questions("DL1AAA", "talk")[0], "allow")
            t.join()
        res = [heard(talk, listener), heard(lambda: talker.send_pcm(speech()), listener)]
    save("ask_late", res)
    assert res[0] == [0] and res[1][0] > 1, res


def test_ask_wait():
    """A rule that says ask; the answer takes its time, a hotspot's static talkgroup comes by itself then."""
    rules = "[Access]\n+Rule20 = DL1FFF; listen=ask\n+Rule21 = 1234001; mode=MMDVM; modules=S; listen=ask\n"
    with RELOAD.ini_changed(rules), Links() as on, Gate(lambda m: "wait") as gate:
        assert joins(on, "DL1FFF", timeout=4) is None and len(gate.asked) == 1
        gate.answer(gate.asked[0], "allow")
        assert joins(on, "DL1FFF").linked
        on.hotspot(1234001, "DL1AAA", "T", send_options=f"TS1={TG_S};TS2={TG_T}")
        time.sleep(2)
        before = nodes("MMDVM", "DL1AAA")[0]["modules"]
        q = gate.questions("DL1AAA")
        assert len(q) == 1 and q[0]["module"] == "S", q
        assert q[0]["from"] == {"id": 1234001, "call": "DL1AAA", "mode": "MMDVM", "via": "hotspot", "auth": "login"}
        gate.answer(q[0], "allow")
        assert wait_for(lambda: sorted(nodes("MMDVM", "DL1AAA")[0]["modules"]) == ["S", "T"]) and list(before) == ["T"]


@pytest.mark.needs_ambe
def test_ask_svx_and_dmr():
    """The first transmission asks and nobody hears it, not on the node's TG either; the second one is heard."""
    rules = "[Access]\n+Rule20 = DL1BBB; mode=SVXServer; modules=A; talk=ask\n+Rule21 = 1234001; mode=MMDVM; modules=A; talk=ask\n"
    with RELOAD.ini_changed(rules), Links() as on, Gate() as gate:
        node, other = (on.add(SvxClient(HOST, callsign=cs, tg=9001)) for cs in ("DL1BBB", "DL1AAA"))
        hotspot = on.hotspot(1234001, "DL1AAA", "A", autolink=True)
        m17 = on.m17("DL1KKK", "A", listen=True)
        time.sleep(1)
        res = {c: [heard(lambda: talker.send_pcm(speech()), other, m17) for _ in range(2)] for c, talker in (("svx", node), ("dmr", hotspot))}
        asked = [(m["from"]["call"], m["from"]["mode"], m["from"]["via"], m["from"]["auth"], m["ask"], m["module"]) for m in gate.asked]
    save("ask_svx_dmr", {"heard": res, "asked": asked})
    assert asked == [("DL1BBB", "SVX", "hotspot", "login", "talk", "A"), ("DL1AAA", "MMDVM", "hotspot", "login", "talk", "A")], asked
    for first, second in res.values():
        assert first == [0, 0] and min(second) > 1, res


def test_revoke():
    """The answers that a program takes back: a station that is linked, and one that talks."""
    denied = set()
    with RELOAD.ini_changed(API), Links() as on, Gate(lambda m: "deny" if (m["from"]["call"], m["ask"]) in denied else "allow") as gate:
        listener, talker, linked = joins(on, "DL1HHH", listen=True), joins(on, "DL1AAA"), joins(on, "DL1FFF")
        heard(lambda: talker.send_pcm(speech(0.6)), listener)       # asks

        def talk():
            t = threading.Thread(target=talker.send_pcm, args=(speech(8.0),))
            t.start()
            time.sleep(3)
            denied.add(("DL1AAA", "talk"))
            gate.s.send({"type": "revoke", "who": 1234001, "module": "T"})
            t.join()
        cut = heard(talk, listener)
        denied.add(("DL1FFF", "listen"))
        gate.s.send({"type": "revoke", "who": "DL1F*", "module": "S"})      # not this one
        time.sleep(2)
        assert len(gate.questions("DL1FFF")) == 1
        gate.s.send({"type": "revoke", "who": "DL1F*"})
        assert wait_for(lambda: not linked.linked, 12) and talker.linked and listener.linked
        assert joins(on, "DL1FFF") == "NACK"
        assert len(gate.questions("DL1FFF")) == 2
    save("revoke", cut)
    assert 2 < cut[0] < 6, cut


def test_revoke_wait():
    """A program that answers wait after the revoke: who talks and who is linked is out until it says yes."""
    waits = set()
    with RELOAD.ini_changed(API), Links() as on, Gate(lambda m: "wait" if (m["from"]["call"], m["ask"]) in waits else "allow") as gate:
        listener, talker, linked = joins(on, "DL1HHH", listen=True), joins(on, "DL1AAA"), joins(on, "DL1FFF")
        heard(lambda: talker.send_pcm(speech(0.6)), listener)       # asks

        def talk():
            t = threading.Thread(target=talker.send_pcm, args=(speech(10.0),))
            t.start()
            time.sleep(2)
            waits.add(("DL1AAA", "talk"))
            gate.s.send({"type": "revoke", "who": "DL1AAA"})
            t.join()
        cut = heard(talk, listener)
        waits.add(("DL1FFF", "listen"))
        gate.s.send({"type": "revoke", "who": "DL1FFF"})
        assert wait_for(lambda: not linked.linked, 12) and talker.linked and listener.linked
        gate.answer(gate.questions("DL1FFF")[-1], "allow")
        assert joins(on, "DL1FFF").linked
    save("revoke_wait", cut)
    assert 1 < cut[0] < 7, cut


@pytest.mark.needs_ambe
def test_ask_listen_while_talking():
    """P25 has no link request: the answer about the client comes while it talks, that transmission stays out."""
    rules = "[Access]\n+Rule20 = DL1FFF; mode=P25; modules=A; listen=ask\n"
    with RELOAD.ini_changed(rules), Links() as on, Gate(lambda m: "wait") as gate:
        m17 = on.m17("DL1HHH", "A", listen=True)
        talker = on.add(P25Client(HOST, callsign="DL1FFF"))
        assert wait_for(lambda: gate.asked)

        def talk():
            t = threading.Thread(target=talker.send_pcm, args=(speech(5.0),))
            t.start()
            time.sleep(1.5)
            gate.answer(gate.asked[0], "allow")
            t.join()
        res = [heard(talk, m17), heard(lambda: talker.send_pcm(speech()), m17)]
        assert [m["ask"] for m in gate.asked] == ["listen"]
    save("ask_listen_talking", res)
    assert res[0] == [0] and res[1][0] > 1, res


@pytest.mark.parametrize("policy", ["last", "deny", "allow"])
def test_program_gone(policy):
    """Answers count as long as they last, then OnTimeout."""
    with RELOAD.ini_changed(API + f"OnTimeout = {policy}\n"), Links() as on:
        with Gate(ttl=10) as gate:
            assert joins(on, "DL1AAA").linked
            t0 = time.monotonic()
        assert joins(on, "DL1AAA").linked
        unknown = joins(on, "DL1FFF")
        time.sleep(max(0, t0 + 11.5 - time.monotonic()))
        known = joins(on, "DL1AAA")
        res = [known != "NACK", unknown != "NACK"]
        with Gate(lambda m: "deny") as gate:        # it is back: everybody who is linked is asked again
            back = joins(on, "DL1AAA", timeout=3)
            assert back == "NACK" and gate.questions("DL1AAA")
    assert res == {"last": [True, False], "deny": [False, False], "allow": [True, True]}[policy], res


def test_ask_message():
    """Private messages are asked for as module "-"."""
    with RELOAD.ini_changed(API), Links() as on, Gate() as gate:
        sender, to = joins(on, "DL1AAA"), joins(on, "DL1HHH")
        for _ in range(2):
            sender.send_packet(b"hello\0", dst="DL1HHH")
            time.sleep(0.7)
        assert len(to.packets) == 1
        q = gate.questions("DL1AAA", "talk")
        assert len(q) == 1 and q[0]["module"] == "-"
    assert log_lines("not decided yet")


def test_ask_errors():
    def error(s, **message):
        s.send({"ref": 7, **message})
        return s.wait("error", ref=7)["reason"]
    with ServiceClient(HOST, "gate", GATE, port=LOCAL) as s:
        assert error(s, type="access_result", decision="allow") == "ref: no open question"
        assert error(s, type="access_result", decision="maybe") == "decision: allow, deny or wait"
        assert error(s, type="access_result", decision=1) == "access_result: a field of the wrong type"
        assert "is no ID, callsign or pattern" in error(s, type="revoke", who="DL1 AAA")
        assert error(s, type="credential_result", found=False) == "ref: no open question"
        # a password that is missing is not an empty one, which lets anyone in
        assert error(s, type="credential_result", found=True) == "credential_result: a field of the wrong type"
    with ServiceClient(HOST, "other", "e2e-other-0123456789") as s:
        assert error(s, type="access_result", decision="allow") == "not allowed (Allow = access)"
        assert error(s, type="revoke", who="*") == "not allowed (Allow = access)"
        assert error(s, type="credential_result", found=False) == "not allowed (Allow = credentials)"


# ---- logins from the program

SECRET = "SECRETWORD7"


def mmdvm_login(dmrid, password, tries=3):
    """The result of the last try; the answer of the program may miss the first one."""
    r = None
    for _ in range(tries):
        c = MMDVMClient(HOST, dmrid=dmrid, password=password, autolink=False)
        try:
            r = c.login()
        finally:
            c.disconnect()
        if r == "ok":
            break
        time.sleep(0.3)
    return r


def svx_login(callsign, password):
    c = SvxClient(HOST, callsign=callsign, password=password)
    try:
        c.connect()
        c.disconnect()
        return "ok"
    except ConnectError as e:
        return str(e)


def flush():
    assert Admin(HOST).cmd("credentials_flush")["status"] == "ok"


def reloaded():
    lines = [line for line in Admin(HOST).cmd("log", lines=300)["lines"] if "SIGHUP received" in line or "Reload complete" in line]
    return not lines or "Reload complete" in lines[-1]


@pytest.fixture
def no_password_shown():
    # the reload at the end of the test before may still run, and it forgets the logins, too
    time.sleep(0.5)
    assert wait_for(reloaded)
    flush()
    yield
    assert not log_lines("SECRETWORD", 2000)
    assert "SECRETWORD" not in json.dumps([Admin(HOST).cmd(c) for c in ("credentials_status", "services_status", "mmdvm_user_list", "svxs_user_list")])


def test_login_mmdvm(no_password_shown):
    with Gate() as gate:
        gate.passwords[("mmdvm", "1234006")] = SECRET
        assert mmdvm_login(1234006, SECRET) == "ok"
        assert mmdvm_login(1234006, "wrong") == "nak:RPTK"
        assert mmdvm_login(1234007, SECRET) == "nak:RPTK"       # no such user
        assert mmdvm_login(1234001, "secret") == "ok"           # in urfd.ini
        assert gate.credentials == [("mmdvm", "1234006"), ("mmdvm", "1234007")]
        # a changed password counts after a flush
        gate.passwords[("mmdvm", "1234006")] = SECRET + "B"
        assert mmdvm_login(1234006, SECRET) == "ok"
        assert Admin(HOST).cmd("credentials_flush", service="mmdvm", user="1234006")["status"] == "ok"
        assert mmdvm_login(1234006, SECRET) == "nak:RPTK" and mmdvm_login(1234006, SECRET + "B") == "ok"
    st = Admin(HOST).cmd("credentials_status")
    assert (st["backend"], st["service"], st["connected"], st["cached"]) == ("api", "gate", False, 2), st
    # the program is gone: the cached login goes on, until it is forgotten
    assert mmdvm_login(1234006, SECRET + "B") == "ok" and mmdvm_login(1234008, SECRET, 1) == "nak:RPTK"
    flush()
    assert mmdvm_login(1234006, SECRET + "B", 1) == "nak:RPTK"
    assert log_lines("the program is not connected")


def test_login_svx(no_password_shown):
    """A node names itself with its password's digest only: the first try asks, the second one gets in."""
    later = "MsgError: the login cannot be checked now, try again"
    with Gate() as gate:
        gate.passwords[("svx", "DL1DDD")] = SECRET
        assert svx_login("DL1DDD", SECRET) == later
        assert wait_for(lambda: gate.credentials)
        time.sleep(0.3)
        assert svx_login("DL1DDD", SECRET) == "ok"
        assert svx_login("DL1DDD", "wrong") == "MsgError: authentication failed"
        assert svx_login("DL1EEE", SECRET) == later
        time.sleep(0.5)
        assert svx_login("DL1EEE", SECRET) == "MsgError: unknown callsign"
        assert svx_login("DL1AAA", "secret") == "ok"
        assert gate.credentials == [("svx", "DL1DDD"), ("svx", "DL1EEE")]
        # a node with a password of its own is not measured by that of its base callsign
        gate.passwords[("svx", "DL1DDD-R")] = SECRET + "R"
        assert svx_login("DL1DDD-R", SECRET + "R") == later
        time.sleep(0.5)
        assert svx_login("DL1DDD-R", SECRET + "R") == "ok"
    assert svx_login("DL1DDD", SECRET) == "ok" and svx_login("DL1FFF", SECRET) == later


def test_users_managed():
    """The admin socket changes the users of urfd.ini only."""
    admin = Admin(HOST)
    for cmd, who in (("mmdvm_user", {"dmrid": 1234009}), ("svxs_user", {"callsign": "DL1III"})):
        for r in (admin.cmd(cmd + "_add", password="x", **who), admin.cmd(cmd + "_remove", **who)):
            assert r["status"] == "error" and "service gate manages the users" in r["message"], r
        users = admin.cmd(cmd + "_list")
        assert users["managed_by"] == "gate" and len(users["users"]) > 2


def test_example_gate(tmp_path, no_password_shown):
    """docs/examples/gate.py as its comments say how to run it"""
    rules, passwords = tmp_path / "gate.json", tmp_path / "passwords.json"
    keep = [{"who": "DL1J*", "listen": "ask"}, {"who": "DL1F*", "listen": "no"}]
    rules.write_text(json.dumps({"rules": [{"who": "DL1HHH", "mode": "M17,YSF", "modules": "T"}] + keep}))
    passwords.write_text(json.dumps({"mmdvm": {"1234006": SECRET}}))
    cmd = [sys.executable, "/examples/gate.py", f"ws://{HOST}:{LOCAL}/service", "gate", "--ask", "1234001"]
    env = {**os.environ, "URFD_TOKEN": GATE}

    # others may read the passwords
    passwords.chmod(0o644)
    r = subprocess.run(cmd, cwd=tmp_path, env=env, capture_output=True, text=True, timeout=10)
    assert r.returncode and "chmod 600" in r.stderr, r
    passwords.chmod(0o600)

    out = tmp_path / "log"
    with RELOAD.ini_changed(API + "+Rule20 = 1234001\n"), Links() as on, open(out, "w") as log:
        gate = subprocess.Popen(cmd, cwd=tmp_path, env=env, stdout=log, stderr=log)
        try:
            assert wait_for(lambda: connected("gate"))
            time.sleep(0.5)
            operator = on.hotspot(1234001, "DL1AAA", "T")
            operator.start_capture()
            radio = Radio(operator, 4711)
            listener = joins(on, "DL1HHH")
            assert listener.linked and joins(on, "DL1FFF") == "NACK" and joins(on, "DL1KKK") == "NACK"

            # the operator is asked
            assert joins(on, "DL1JJJ", timeout=1) is None
            p = radio.wait()
            assert p and p["text"].strip() == "DL1JJJ (M17) wants to listen on T: YES 1 or NO 1", p
            radio.respond(p)
            radio.ack_text(p)
            radio.write("Yes 1")
            assert radio.wait()["response"] == ACK
            ack = radio.wait()
            assert ack and ack.get("tms_ack"), ack
            radio.respond(ack)
            p = radio.wait()
            assert p and p["text"].strip() == "1: yes", p
            radio.respond(p)
            radio.ack_text(p)
            asked = joins(on, "DL1JJJ")
            assert asked.linked

            assert mmdvm_login(1234006, SECRET) == "ok" and mmdvm_login(1234007, SECRET) == "nak:RPTK"

            # a broken file changes nothing, then DL1HHH is taken out
            rules.write_text("{")
            time.sleep(2)
            assert listener.linked and joins(on, "DL1HHH").linked
            rules.write_text(json.dumps({"rules": keep}))
            assert wait_for(lambda: not listener.linked, 14) and asked.linked
            assert joins(on, "DL1HHH") == "NACK"
            assert gate.poll() is None
        finally:
            gate.terminate()
            gate.wait(5)
            text = out.read_text()
        assert "Traceback" not in text and "SECRETWORD" not in text and "error on" not in text, text
