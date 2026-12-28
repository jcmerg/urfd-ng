"""Group access: [Access] of urfd-a, who may listen and talk (rules in urfd.ini and a SQLite file).

Stack: E2E_VARIANT=access (config-variants/access). tools/access_run.sh runs this file and sends
urfd-a the SIGHUP a test asks for (ACCESS_CTL). S and T are not transcoded; the tests on A and
those with DMR audio need an AMBE codec plugin. Results: /e2e/out/results/access/<test>.json.
"""
import asyncio
import json
import os
import sqlite3
import threading
import time

import numpy as np
import pytest

import audio
from base import Admin, ConnectError, env_host
from clients.dmr import DMRPlusClient, MMDVMClient
from clients.dstar import DCSClient, DExtraClient, DPlusClient
from clients.m17 import M17Client
from clients.nxdn import NXDNClient
from clients.p25 import P25Client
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
    with RELOAD.ini_changed("[Access]\n+Rule20 = DL1AAA; talk=ask\n"):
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
        st = table.status()
        assert (st["backend"], st["connected"], st["rules"]) == ("ini", True, 8)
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
