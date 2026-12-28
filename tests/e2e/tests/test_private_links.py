"""Group private: private calls over the [MMDVMClient] connections of urfd-a.

Stack: E2E_VARIANT=private, urfd-a logged in to two simulated masters in the runner
(lib/clients/dmr_master.py): NET1 with module A as TG 9101 and NET2 with B as TG 9102, both with
PrivateCalls. Class Net is Air of test_private.py with those two. Nina, Otto and Paul are stations
of the networks. A result of assert_private(): the stations a network hears count as well.
"""
import contextlib
import json
import re
import time

import pytest

import audio
import floors
from base import last_heard_list
from clients.dmr import data_message, encode_pcm
from clients.dmr_master import DmrMaster
from clients.ysf import YSFClient
from test_private import (ALICE, BOB, CALLSIGNS, CAROL, DL1AAA, DL1GGG, DL1HHH, GRACE, HANG, HEIDI, HOLD, HOST, RELOAD,
                          Air, assert_call, assert_m17, assert_private, background, call, cut, dropped, key_up, m17_call,
                          speech, terminators)

NINA, OTTO, PAUL = 1234014, 1234015, 1234016
NOBODY = 1234567
TG1, TG2 = 9101, 9102
NET1_ID, NET2_ID = 1234018, 1234019

pytestmark = [pytest.mark.phase("voice"), pytest.mark.needs_ambe]


@pytest.fixture(scope="module")
def masters():
    nets = DmrMaster(62041, NINA, TG1), DmrMaster(62042, OTTO, TG2)
    yield nets
    for n in nets:
        n.close()


class Net(Air):
    """the hotspots of Air and the two networks"""

    def __init__(self, test, masters, *more):
        super().__init__("link_" + test, *masters, *more)
        self.net1, self.net2 = masters


@contextlib.contextmanager
def private_calls_off():
    """PrivateCalls off by a reload, which logs both connections in anew, and on again"""
    with RELOAD.ini_changed("[MMDVMClient.NET1]\nPrivateCalls = false\n[MMDVMClient.NET2]\nPrivateCalls = false\n"):
        yield
    time.sleep(1.0)     # the login of now is gone, Net waits for the next


def silent(air, *but):
    for c in air.clients():
        assert c in but or not air.heard(c), (c.name, getattr(c, "repeater_id", c.callsign), air.caps[c].summary())


# ------------------------------------------------------------------ out

def test_link_out(masters):
    """A station known nowhere: the call goes to the first network alone."""
    with Net("out", masters) as air:
        pcm = speech(8)
        n = len(call(air.alice, NINA, pcm)["sent_frames"])
        air.quiet(air.net1)
        assert_private(air, (ALICE, NINA), {air.net1: 1})
        s = air.heard(air.net1)[0]
        assert_call(s, ALICE, NINA, n)
        assert s.meta["rptr_id"] == NET1_ID and s.meta["sync"] == "bs_data", s.meta
        assert all(p[15] & 0x40 for _, p in air.net1.raw_rx)
        assert terminators(air.net1) == 1
        m = s.meta
        assert (m["emb_lc_flco"], m["emb_lc_src"], m["emb_lc_dst"]) == (3, ALICE, NINA), m
        started, ended = air.private_log()
        stations = r"Private call P\d MMDVM -> MMDVMClient\.NET1 from DL1AAA \(1234001\) to DL1NNN \(1234014\) "
        assert re.search(stations + "started, transcoded$", started) and re.search(stations + r"ended after \d+ s$", ended), air.private_log()
        floor = audio.quality(pcm, audio.decode("dmr", encode_pcm(pcm)))["pesq"] - floors.get("dmr_loopback_margin")
        assert audio.quality(pcm, air.pcm(air.net1), "link")["pesq"] >= floor


def test_link_answer(masters):
    with Net("answer", masters) as air:
        call(air.alice, NINA, speech(2))
        time.sleep(1.0)
        n = len(call(air.net1, ALICE, speech(2))["sent_frames"])
        air.quiet(air.alice)
        assert_private(air, (ALICE, NINA), {air.net1: 1, air.alice: 1})
        assert_call(air.heard(air.alice)[0], NINA, ALICE, n)


def test_link_answer_finds_caller(masters):
    """Alice calls from Carol's hotspot: the answer goes there, though she has one of her own."""
    with Net("answer_finds_caller", masters) as air:
        call(air.carol, NINA, speech(1), src=ALICE)
        time.sleep(0.5)
        key_up(air.alice)
        time.sleep(HANG + 1)
        air.again()
        call(air.net1, ALICE, speech(1))
        air.quiet(air.carol)
        assert_private(air, (ALICE, NINA), {air.carol: 1}, group=[air.bob, air.bob2, air.m17, air.net1], talked=[ALICE])


def test_link_from_m17(masters):
    grace = Air.station(DL1GGG)
    with Net("from_m17", masters, grace) as air:
        m17_call(grace, CALLSIGNS[NINA], speech(3))
        air.quiet(air.net1)
        assert_private(air, (GRACE, NINA), {air.net1: 1})
        assert_call(air.heard(air.net1)[0], GRACE, NINA)


# ------------------------------------------------------------------ in

@pytest.mark.parametrize("slot", [1, 2])
def test_link_in(masters, slot):
    with Net(f"in_{slot}", masters) as air:
        n = len(call(air.net1, BOB, speech(3), src=PAUL, slot=slot)["sent_frames"])
        air.quiet(air.bob)
        assert_private(air, (PAUL, BOB), {air.bob: 1})
        assert_call(air.heard(air.bob)[0], PAUL, BOB, n)
        assert all(re.search(r"Private call P\d MMDVMClient\.NET1 -> MMDVM from ", line) for line in air.private_log()), air.private_log()


def test_link_in_m17(masters):
    heidi = Air.station(DL1HHH)
    with Net("in_m17", masters, heidi) as air:
        call(air.net1, HEIDI, speech(3), src=PAUL)
        air.quiet(heidi)
        assert_private(air, (PAUL, HEIDI), {heidi: 1})
        assert_m17(heidi, air.heard(heidi)[0], CALLSIGNS[PAUL], DL1HHH)


@pytest.mark.parametrize("to", [NOBODY, TG1, 4000, 4001])
def test_link_unknown_in(masters, to):
    """also to the number of a mapped TG and to a hotspot command: not on a module"""
    with Net(f"unknown_in_{to}", masters) as air:
        call(air.net1, to, speech(2), src=PAUL)
        time.sleep(HOLD)
        assert_private(air, (PAUL, to))
        assert len(dropped(air, "not reachable")) == 1 == len(air.private_log()), air.private_log()


@pytest.mark.parametrize("sid", ["same", "new"])
def test_link_no_loop(masters, sid):
    """The network sends the call back: it goes nowhere, and Alice stays where she is."""
    with Net(f"no_loop_{sid}", masters) as air:
        air.net1.echo = sid
        try:
            n = len(call(air.alice, NINA, speech(3))["sent_frames"])
        finally:
            air.net1.echo = None
        air.quiet(air.net1)
        assert_private(air, (ALICE, NINA), {air.net1: 1})
        assert_call(air.heard(air.net1)[0], ALICE, NINA, n)
        assert len(dropped(air, "not reachable")) == 1 and len(air.private_log()) == 3, air.private_log()
        time.sleep(HANG)
        air.again()
        call(air.bob, ALICE, speech(1))
        air.quiet(air.alice)
        assert_private(air, (ALICE, BOB, NINA), {air.alice: 1})


def test_link_to_link(masters):
    """A call never goes from one network to the other, also when the station was heard there."""
    with Net("to_link", masters) as air:
        call(air.net2, NOBODY, speech(1), src=OTTO)
        call(air.net1, OTTO, speech(1), src=PAUL)
        call(air.net1, PAUL, speech(1), src=NINA)       # nor back into the same one
        time.sleep(HOLD)
        assert_private(air, (OTTO, PAUL, NINA, NOBODY))
        assert len(dropped(air, "not reachable")) == 3 == len(air.private_log()), air.private_log()
        to_link = dropped(air, "not reachable: it came in on a link")
        assert [re.search(r"call (\S+ -> \S+) ", line)[1] for line in to_link] == [
            "MMDVMClient.NET1 -> MMDVMClient.NET2", "MMDVMClient.NET1 -> MMDVMClient.NET1"], air.private_log()


def test_link_heard_place(masters):
    """A station heard on the second network is called there, on the slot it was heard on."""
    with Net("heard_place", masters) as air:
        key_up(air.net2, slot=1, tg=TG2)
        time.sleep(HANG + 1)
        air.again()
        n = len(call(air.alice, OTTO, speech(1))["sent_frames"])
        air.quiet(air.net2)
        assert [len(air.heard(c)) for c in (air.net1, air.net2)] == [0, 1]
        assert_call(air.heard(air.net2)[0], ALICE, OTTO, n, slot=1)


@pytest.mark.phase("notcd")
def test_link_without_tcd(masters):
    """DMR both ways needs no transcoder."""
    with Net("without_tcd", masters) as air:
        for caller, src, listener, dst in ((air.alice, ALICE, air.net1, NINA), (air.net1, PAUL, air.bob, BOB)):
            sent = call(caller, dst, speech(1), src=src)["sent_frames"]
            air.quiet(listener)
            s = air.heard(listener)[0]
            assert_call(s, src, dst, len(sent))
            assert s.frames == sent
            time.sleep(HANG + 0.5)
        assert_private(air, (ALICE, NINA, PAUL, BOB), {air.net1: 1, air.bob: 1})
        assert len([line for line in air.private_log() if "started, without transcoder" in line]) == 2, air.private_log()


# ------------------------------------------------------------------ the timeslot

def test_link_busy_group(masters):
    with Net("busy_group", masters) as air:
        hear = [air.alice, air.bob, air.bob2, air.m17, air.net1]
        # the group call first: the private one is refused, also in the hang time
        t = background(air.carol.send_pcm, speech(4))
        air.on_air(air.net1, 0.5)
        call(air.alice, NINA, speech(1))
        t.join()
        time.sleep(1.0)
        call(air.alice, NINA, speech(1))
        air.quiet(air.net1)
        assert_private(air, (ALICE, NINA), group=hear)
        got = air.heard(air.net1)
        assert len(got) == 1 and got[0].ended and len(got[0].frames) == len(encode_pcm(speech(4))), air.caps[air.net1].summary()
        assert len(dropped(air, "busy")) == 2, air.private_log()
        # the private one first: no group call goes out
        time.sleep(HANG + 1)
        air.again()
        t = background(call, air.alice, NINA, speech(4))
        air.on_air(air.net1, 0.3)
        air.carol.send_pcm(speech(2, "de_female"))
        t.join()
        air.quiet(air.net1)
        assert_private(air, (ALICE, NINA), {air.net1: 1}, group=hear)
        assert len(air.heard(air.net1)) == 1 and len(air.heard(air.bob)) == 1
        assert_call(air.heard(air.net1)[0], ALICE, NINA, len(encode_pcm(speech(4))))
        # and after the hang time it does
        time.sleep(HANG + 1)
        air.again()
        n = len(air.carol.send_pcm(speech(1))["sent_frames"])
        air.quiet(air.net1)
        assert_private(air, (ALICE, NINA), group=hear)
        assert [len(s.frames) for s in air.heard(air.net1)] == [n]


@pytest.mark.parametrize("how", ["group", "other_tg", "private"])
def test_link_master_wins(masters, how):
    """A call from the master on its slot ends the private one going out."""
    with Net(f"master_wins_{how}", masters) as air:
        t = background(call, air.alice, NINA, speech(5))
        air.on_air(air.net1, 1.5)
        if how == "private":
            call(air.net1, CAROL, speech(1), src=PAUL)
        else:
            air.net1.send_pcm(speech(1), src=PAUL, tg=TG1 if how == "group" else 9199)
        t.join()
        air.quiet(air.net1)
        s = air.heard(air.net1)
        assert len(s) == 1, air.caps[air.net1].summary()
        assert_call(s[0], ALICE, NINA)
        assert 60 <= len(s[0].frames) <= 110 and terminators(air.net1) == 1, len(s[0].frames)
        assert len([line for line in air.private_log() if "goes on without the called station" in line]) == 1, air.private_log()
        got = {"group": [air.bob, air.carol, air.bob2, air.m17], "other_tg": [], "private": [air.carol]}[how]
        silent(air, air.net1, *got)
        assert all(len(air.heard(c)) == 1 for c in got), [len(air.heard(c)) for c in got]


# ------------------------------------------------------------------ down, off

def test_link_down(masters):
    """The connection goes down in a call: one line. The next call takes the other network, and
    without any the station is not reachable."""
    with Net("down", masters) as air:
        try:
            t = background(call, air.alice, NINA, speech(4))
            air.on_air(air.net1, 1.0)
            air.net1.go_down()
            t.join()
            air.quiet()
            assert len(cut(air, "the connection to the network went down")) == 1 and len(air.private_log()) == 3, air.private_log()
            assert_private(air, (ALICE, NINA), {air.net1: 1})
            time.sleep(HANG)
            air.again()
            n = len(call(air.alice, NINA, speech(1))["sent_frames"])
            air.quiet(air.net2)
            assert_private(air, (ALICE, NINA), {air.net2: 1})
            assert_call(air.heard(air.net2)[0], ALICE, NINA, n)
            assert air.heard(air.net2)[0].meta["rptr_id"] == NET2_ID
            air.net2.go_down()
            time.sleep(HANG)
            air.again()
            call(air.alice, NINA, speech(1))
            air.quiet()
            assert_private(air, (ALICE, NINA))
            assert len(dropped(air, "not reachable")) == 1, air.private_log()
        finally:
            air.net1.come_up()
            air.net2.come_up()
        # up again: nothing of the calls meanwhile goes out, and a call does
        assert air.net1.login() == "ok" and air.net2.login() == "ok"
        assert not air.net1.raw_rx
        air.again()
        call(air.alice, NINA, speech(1))
        air.quiet(air.net1)
        assert_private(air, (ALICE, NINA), {air.net1: 1})


def test_link_off(masters):
    """PrivateCalls = false: nothing goes out, what comes in goes nowhere and has no line."""
    with private_calls_off(), Net("off", masters) as air:
        call(air.alice, NINA, speech(1))
        air.quiet()
        assert_private(air, (ALICE, NINA))
        assert len(dropped(air, "not reachable")) == 1 == len(air.private_log()), air.private_log()
        time.sleep(HANG)
        for to in (BOB, TG1):
            call(air.net1, to, speech(1), src=PAUL)
            time.sleep(HOLD)
        assert_private(air, (ALICE, NINA, PAUL))
        assert len(air.private_log()) == 1, air.private_log()
        # group calls as ever
        air.again()
        air.carol.send_pcm(speech(1))
        air.quiet(air.net1)
        time.sleep(HOLD)
        air.net1.send_pcm(speech(1), src=PAUL)
        air.quiet(air.bob)
        assert [len(air.heard(c)) for c in (air.net1, air.net2, air.bob)] == [1, 0, 2]


@pytest.mark.parametrize("way", ["out", "in"])
def test_link_reload_off_during_call(masters, way):
    with Net(f"reload_off_{way}", masters) as air:
        caller, to, listener, src = ((air.alice, NINA, air.net1, ALICE) if way == "out" else (air.net1, BOB, air.bob, PAUL))
        t = background(call, caller, to, speech(6), src=src)
        air.on_air(listener, 1.0)
        with private_calls_off():
            t.join()
            air.quiet()
            assert_private(air, (src, to), {listener: 1})
            s = air.heard(listener)[0]
            assert_call(s, src, to)
            assert len(s.frames) < 200 and terminators(listener) == 1, len(s.frames)
            assert len([line for line in air.private_log() if " cut: " in line]) == 1, air.private_log()
        # on again the slot is free
        assert air.net1.login() == "ok"
        air.again()
        call(air.alice, NINA, speech(1))
        air.quiet(air.net1)
        assert_private(air, (ALICE, NINA, src, to), {air.net1: 1})


def test_link_message(masters):
    """A text message goes neither to a network nor from it, one line each."""
    with Net("message", masters) as air:
        air.alice.send_data(NINA, data_message(ALICE, NINA, bytes(48)))
        air.net1.send_data(BOB, data_message(PAUL, BOB, bytes(48)), src=PAUL)
        time.sleep(HOLD + 1)
        assert_private(air, (ALICE, NINA, PAUL, BOB))
        assert not [c for c in air.clients() for s in (1, 2) if hasattr(c, "data_packets") and c.data_packets(s)]
        assert len([line for line in air.private_log() if "dropped: " in line]) == 2 == len(air.private_log()), air.private_log()


def test_link_not_listed(masters):
    """The connection's client for private calls shows in no list."""
    with Net("not_listed", masters) as air:
        call(air.alice, NINA, speech(1))
        air.quiet(air.net1)
        assert_private(air, (ALICE, NINA), {air.net1: 1})
        seen = {"status": air.admin.cmd("status"), "peers": air.admin.cmd("mmdvm_peer_list"), "live": air.events.got,
                "last_heard": last_heard_list(HOST)}
        # the connections show with their talkgroups only
        nodes = [e for part in ("peers", "live", "last_heard") for e in walk(seen[part])
                 if "timeslot" not in e and any(str(v).startswith("MMDVMClient") for k, v in e.items() if "protocol" in k.lower())]
        assert not nodes, nodes
        assert DL1AAA not in json.dumps(seen["status"])
        for i in (NET1_ID, NET2_ID):
            assert str(i) not in json.dumps([seen["peers"], seen["live"], seen["last_heard"]])


def test_link_not_counted(masters):
    """The number of clients that YSF hotspots are told is the same with and without PrivateCalls."""
    def count():
        ysf = YSFClient(HOST, callsign=DL1AAA)
        ysf.start()
        ysf.send(b"YSFS")
        time.sleep(0.5)
        ysf.stop()
        return int([d for d in ysf.other if d[:4] == b"YSFS"][0][-3:])
    with Net("not_counted", masters) as air:
        on = count()
        with private_calls_off():
            off = count()
        assert on == off >= len(air.clients()) - len(masters), (on, off)


def walk(x):
    """every object in a JSON value"""
    if isinstance(x, dict):
        yield x
        x = list(x.values())
    if isinstance(x, list):
        for v in x:
            yield from walk(v)
