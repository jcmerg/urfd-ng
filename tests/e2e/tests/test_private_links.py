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
from clients.dmr import data_response, encode_pcm
from clients.dmr_master import DmrMaster, SharedMaster
from clients.dmr_text import Radio, motorola, standard
from clients.ysf import YSFClient
from test_private import (ALICE, BOB, CALLSIGNS, CAROL, CONFIRMED, DL1AAA, DL1GGG, DL1HHH, GRACE, HANG, HEIDI, HOLD, HOST,
                          RELOAD, SMILE, STANDARD, TEXT, UNCONFIRMED, Air, Texts, assert_call, assert_lines, assert_m17, assert_message,
                          assert_paced, assert_private, assert_silent, background, call, carried, confirm, cut, dropped, got_packets, key_up,
                          m17_call, m17_packets, message, message_log, sms, speech, terminators, to_dmr, to_m17,
                          translated)

NINA, OTTO, PAUL = 1234014, 1234015, 1234016
JUDY = 1234010          # heard nowhere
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
        assert re.search(stations + "started, through tcd, level only$", started) and re.search(stations + r"ended after \d+ s$", ended), air.private_log()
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

@contextlib.contextmanager
def link_ini(patch):
    """the connections with other keys, logged in anew before and after"""
    with RELOAD.ini_changed(patch):
        time.sleep(1.0)
        yield
    time.sleep(1.0)


def test_link_private_ids(masters):
    """PrivateIds: a whole ID goes to its network though the station was heard on the other one, one
    of a pattern only when it was heard nowhere; with its connection down it goes nowhere."""
    with link_ini(f"[MMDVMClient.NET2]\nPrivateIds = {NINA},12340??\n"):
        with Net("private_ids", masters) as air:
            key_up(air.net1, tg=TG1)            # Nina, on the first network
            time.sleep(HANG + 1)                # one at a time on the module
            key_up(air.net1, tg=TG1, src=PAUL)
            time.sleep(HANG + 1)
            for to, net in ((NINA, air.net2), (PAUL, air.net1), (JUDY, air.net2), (NOBODY, air.net1)):
                air.again()
                call(air.alice, to, speech(1))
                air.quiet(net)
                other = air.net1 if net is air.net2 else air.net2
                assert (len(air.heard(net)), len(air.heard(other))) == (1, 0), to
                time.sleep(HANG)
            try:
                air.net2.go_down()
                time.sleep(1.0)
                air.again()
                call(air.alice, NINA, speech(1))
                air.quiet()
                assert not air.heard(air.net1)
                assert len(dropped(air, "not reachable: the connection with this ID in its PrivateIds is down")) == 1, air.private_log()
            finally:
                air.net2.come_up()
            assert air.net2.login() == "ok"


def test_link_private_in(masters):
    """PrivateCalls = in: no station that is known nowhere, but one heard there and calls from there."""
    with link_ini("[MMDVMClient.NET1]\nPrivateCalls = in\n"):
        with Net("private_in", masters) as air:
            call(air.alice, NOBODY, speech(1))
            air.quiet(air.net2)
            assert (len(air.heard(air.net1)), len(air.heard(air.net2))) == (0, 1)
            time.sleep(HANG)
            air.again()
            call(air.net1, ALICE, speech(1), src=PAUL)
            air.quiet(air.alice)
            assert len(air.heard(air.alice)) == 1
            time.sleep(HANG)
            air.again()
            call(air.alice, PAUL, speech(1))
            air.quiet(air.net1)
            assert (len(air.heard(air.net1)), len(air.heard(air.net2))) == (1, 0)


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


# ------------------------------------------------------------------ text messages

OUT, IN = "MMDVM -> MMDVMClient.NET1", "MMDVMClient.NET1 -> MMDVM"
NOT_ON = " dropped: not reachable: it came in on a link and does not go out on one"


def link_texts(test, masters):
    """Grace by M17 and the radios of the networks"""
    return Texts("link_" + test, lambda name, *more: Net(name.removeprefix("link_"), masters, *more), (NINA, PAUL, GRACE))


def test_link_message(masters):
    """A message of a radio to a station of the network, with every preamble, and the network's
    acknowledgement back; then one from the network, of which a hotspot gets one preamble."""
    with Net("message", masters) as air:
        sent, ack, answer = message(ALICE, NINA, 5, preambles=16), data_response(NINA, ALICE), message(NINA, ALICE, 3, "3/4", preambles=16)
        air.alice.send_data(NINA, sent)
        time.sleep(0.15)
        air.net1.send_data(ALICE, ack)
        time.sleep(0.3)
        assert_message(air.net1, ALICE, NINA, sent, network=True)
        assert_message(air.alice, NINA, ALICE, ack)
        time.sleep(HOLD)
        assert_lines(air, (OUT, ALICE, NINA, ", data, 5 blocks, delivered"))
        air.alice.raw_rx = []
        air.net1.send_data(ALICE, answer)
        time.sleep(HOLD)
        assert_message(air.alice, NINA, ALICE, answer)
        assert_private(air, (ALICE, NINA))
        assert_silent(air, air.alice, air.net1)
        assert_lines(air, (OUT, ALICE, NINA, ", data, 5 blocks, delivered"), (IN, NINA, ALICE, ", data, 3 blocks, delivered"))


def test_link_message_in(masters):
    """On the other timeslot, with a stream ID in each packet. To nobody here, to the number of a mapped
    TG or to a hotspot command: nowhere, one line."""
    with Net("message_in", masters) as air:
        sent = message(PAUL, BOB, 4)
        air.net1.send_data(BOB, sent, src=PAUL, slot=1, new_stream_ids=True)
        time.sleep(HOLD)
        assert_message(air.bob, PAUL, BOB, sent)
        for to in (NOBODY, TG1, 4000):
            air.net1.send_data(to, message(PAUL, to), src=PAUL)
        time.sleep(HOLD)
        assert_private(air, (PAUL, BOB, NOBODY, TG1, 4000))
        assert_silent(air, air.bob)
        assert_lines(air, (IN, PAUL, BOB, ", data, 4 blocks, delivered"),
                     *[("MMDVMClient.NET1 -> ?", PAUL, to, " dropped: not reachable") for to in (NOBODY, TG1, 4000)])


@pytest.mark.parametrize("sid", ["same", "new"])
def test_link_message_no_loop(masters, sid):
    """The network sends all that goes to it back: nothing of it is delivered or answered."""
    with link_texts(f"message_no_loop_{sid}", masters) as t:
        air = t.air
        air.net1.echo = sid
        try:
            sent = message(ALICE, NINA)
            air.alice.send_data(NINA, sent)
            time.sleep(HOLD)
            assert_message(air.net1, ALICE, NINA, sent, network=True)
            radio = Radio(air.net1, GRACE)
            text = f"Echo {sid}"    # the same one again within 30 s would be a repeat
            radio.write(text)
            assert radio.wait()["response"] == 0x08 and radio.wait()["tms_ack"]
            time.sleep(HANG + 1)
            sms(t.grace, CALLSIGNS[NINA])
            p = radio.wait()
            assert p and p["text"] == TEXT, p
            radio.respond(p)
            assert not radio.wait(HANG + 2)
        finally:
            air.net1.echo = None
        assert got_packets(air) == {t.grace: m17_packets(CALLSIGNS[NINA], DL1GGG, text)}
        assert_silent(air, air.net1)
        assert_private(air, (ALICE, NINA, GRACE))
        back = [line for line in message_log(air) if NOT_ON in line]
        assert 3 <= len(back) <= 4 and len(message_log(air)) == 3 + len(back), message_log(air)


def test_link_message_formats(masters):
    """To a network a text goes as it came, it translates itself; one from there is translated for the
    radio here, and the network's radio gets the acknowledgement."""
    ini = f"[Private]\nFormat{ALICE} = standard\nFormat{NINA} = motorola\n"
    with link_ini(ini), Net("message_formats", masters) as air:
        sent = standard(ALICE, NINA, SMILE)
        air.alice.send_data(NINA, sent)
        time.sleep(HOLD)
        assert_message(air.net1, ALICE, NINA, sent, network=True)
        assert not air.alice.data_packets()
        nina, alice = Radio(air.net1, ALICE), Radio(air.alice, NINA)
        air.net1.raw_rx = []
        nina.write(SMILE, number=9)
        p, ack = nina.wait(), nina.wait()
        assert p and p["response"] == 0x08 and ack and ack["tms_ack"] and ack["number"] == 9, (p, ack)
        confirm(alice, 5016)
        time.sleep(HOLD)
        assert_private(air, (ALICE, NINA))
        assert_silent(air, air.alice, air.net1)
        first = message_log(air)[0]
        assert first.endswith(" delivered") and "standard" not in first, first
        assert_lines(air, (OUT, ALICE, NINA, first.split(")")[-1]), (IN, NINA, ALICE, translated(STANDARD, CONFIRMED)))


def test_link_message_answer_unchanged(masters):
    """The radio here writes back while the translated text from the network still waits for its confirmation:
    that goes to the network as it was sent."""
    ini = f"[Private]\nFormat{ALICE} = motorola\nFormat{NINA} = standard\n"
    with link_ini(ini), Net("message_answer_unchanged", masters) as air:
        nina, alice = Radio(air.net1, ALICE), Radio(air.alice, NINA)
        nina.write(SMILE, standard)
        assert nina.wait()["response"] == 0x08
        p = alice.wait()
        assert p and (p["port"], p["text"]) == (4007, SMILE), p
        air.net1.raw_rx = []
        sent = motorola(ALICE, NINA, "answer")
        air.alice.send_data(NINA, sent)
        time.sleep(3)
        assert_message(air.net1, ALICE, NINA, sent, network=True)
        time.sleep(18)
        assert len(alice.got()) == 3 and {q.get("text") for q in alice.got()} == {SMILE}, alice.got()
        assert_private(air, (ALICE, NINA))
        assert_silent(air, air.alice, air.net1)
        log = message_log(air)
        assert len(log) == 2 and "text, " in log[0] and log[0].endswith(" blocks, delivered") and "standard" not in log[0], log
        assert log[1].endswith(", text, standard to motorola, " + UNCONFIRMED), log


def test_link_message_to_link(masters):
    """Never from one network to the other, also when the station was heard there."""
    with Net("message_to_link", masters) as air:
        air.net2.send_data(NOBODY, message(OTTO, NOBODY), src=OTTO)
        air.net1.send_data(OTTO, message(PAUL, OTTO), src=PAUL)
        time.sleep(HOLD)
        assert_private(air, (OTTO, PAUL, NOBODY))
        assert_silent(air)
        assert_lines(air, ("MMDVMClient.NET2 -> ?", OTTO, NOBODY, " dropped: not reachable"),
                     ("MMDVMClient.NET1 -> MMDVMClient.NET2", PAUL, OTTO, NOT_ON))


def test_link_message_to_m17(masters):
    """A text of a network's radio reaches the M17 station, the radio gets what it waits for."""
    with link_texts("message_to_m17", masters) as t:
        radio = Radio(t.air.net1, GRACE)
        radio.write(SMILE, number=9)
        p, ack = radio.wait(), radio.wait()
        assert p and (p["response"], p["ns"]) == (0x08, 0), p
        assert ack and ack.get("tms_ack") and ack["number"] == 9, ack
        assert_paced(p)
        assert_paced(ack)
        radio.respond(ack)
        time.sleep(HOLD)
        t.check([SMILE], to_m17(f"{len(SMILE)} characters, delivered", NINA, "MMDVMClient.NET1"), but=[t.air.net1], sender=NINA)


def test_link_message_from_m17(masters):
    """A text to a radio on the network, which confirms it, and a second one behind it that waits for
    that; then one that nobody confirms: three tries, one line."""
    with link_texts("message_from_m17", masters) as t:
        radio = Radio(t.air.net1, GRACE)
        for text in (SMILE, TEXT):
            sms(t.grace, CALLSIGNS[NINA], text)
        for text in (SMILE, TEXT):
            p = radio.wait()
            assert p and p["text"] == text and p["port"] == 4007, p
            assert_paced(p)
            radio.respond(p)
            time.sleep(1.0)
            radio.ack_text(p)
            assert radio.wait()["response"] == 0x08
        time.sleep(HOLD)
        assert {g["rptr"] for g in t.air.net1.data_packets()} == {NET1_ID}
        sms(t.grace, CALLSIGNS[NINA])
        tries = [radio.wait() for _ in range(3)]
        assert all(tries) and [p["text"] for p in tries] == [TEXT] * 3, tries
        assert not radio.wait(7)
        t.check([], *[to_dmr(end, NINA, n, "MMDVMClient.NET1") for end, n in ((CONFIRMED, len(SMILE)), (CONFIRMED, len(TEXT)), (UNCONFIRMED, len(TEXT)))],
                but=[t.air.net1])


def test_link_message_unanswered_group(masters):
    """A text that waits for its confirmation leaves the timeslot to a group call after the hang time. The
    call has it when the next try is due: that goes out after the call."""
    with link_texts("message_unanswered_group", masters) as t:
        air = t.air
        radio = Radio(air.net1, GRACE)
        sms(t.grace, CALLSIGNS[NINA])
        p = radio.wait()
        assert p and p["text"] == TEXT, p
        air.carol.send_pcm(speech(8))
        air.quiet(air.net1)
        assert not radio.wait(0.1)
        answer(radio)
        assert air.heard(air.net1), air.caps[air.net1].summary()
        assert_lines(air, ("M17 -> MMDVMClient.NET1", DL1GGG, NINA, f", {len(TEXT)} characters, {CONFIRMED}"))


def test_link_message_two_unconfirmed(masters):
    """Texts to two stations on one timeslot that nobody confirms: each has its three tries."""
    with link_texts("message_two_unconfirmed", masters) as t:
        radios = [Radio(t.air.net1, GRACE, me=who) for who in (NINA, PAUL)]
        for who in (NINA, PAUL):
            sms(t.grace, CALLSIGNS[who])
        end = time.monotonic() + 90
        while len(message_log(t.air)) < 2 and time.monotonic() < end:
            time.sleep(0.5)
        assert [len(r.got()) for r in radios] == [3, 3], message_log(t.air)
        assert all(line.endswith(UNCONFIRMED) for line in message_log(t.air)) and len(message_log(t.air)) == 2, message_log(t.air)


def answer(radio):
    """the next text there, which the radio confirms"""
    p = radio.wait(HANG + 6)
    assert p and p["text"] == TEXT, p
    radio.respond(p)
    time.sleep(1.0)
    radio.ack_text(p)
    assert radio.wait()["response"] == 0x08
    time.sleep(HOLD)


def take(net, *slots):
    """a group call from the master to a TG that is mapped nowhere: it only takes the timeslot"""
    for slot in slots:
        net.send_pcm(speech(0.4), src=PAUL, tg=9199, slot=slot)


BOTH_IDS = f"[MMDVMClient.NET1]\nPrivateIds = {NINA}\n[MMDVMClient.NET2]\nPrivateIds = {NINA}\n"


def test_link_message_free_timeslot(masters):
    """An ID in PrivateIds is a number of the network: with TS2 taken a text and a call go out on TS1. With that
    taken as well the text waits and the call is busy: the connection to another network never gets them,
    though it has the ID as well."""
    with link_ini(BOTH_IDS):
        with link_texts("message_free_timeslot", masters) as t:
            net1, net2 = t.air.net1, t.air.net2
            take(net1, 2)
            sms(t.grace, CALLSIGNS[NINA])
            answer(Radio(net1, GRACE, slot=1, me=NINA))
            assert not net1.data_packets(2) and not net2.data_packets(1) + net2.data_packets(2)
            time.sleep(HANG + 1)
            take(net1, 2)
            t.air.again()
            call(t.air.alice, NINA, speech(1))
            t.air.quiet(net1)
            assert len(t.air.heard(net1)) == 1 and not t.air.heard(net2)
            assert not any(p[15] & 0x80 for _, p in net1.raw_rx)    # all on TS1
            time.sleep(HANG + 1)
            take(net1, 1, 2)
            t.air.again()
            call(t.air.alice, NINA, speech(1))
            sms(t.grace, CALLSIGNS[NINA])
            time.sleep(2)
            assert not net1.data_packets(1) + net1.data_packets(2)
            t.air.quiet()
            assert not t.air.heard(net1) and len(dropped(t.air, "busy")) == 1, t.air.private_log()
            assert any(Radio(net1, GRACE, slot=slot, me=NINA).wait(HANG + 3) for slot in (1, 2)), message_log(t.air)
            assert not t.air.heard(net2) and not net2.data_packets(1) + net2.data_packets(2)
            time.sleep(3 * HANG + HOLD)     # its tries


@pytest.mark.phase("samenet")
def test_link_message_free_connection(masters):
    """With both timeslots taken a text goes out on another connection to the same network; with all of them
    taken on the first that gets free."""
    with link_ini(BOTH_IDS):
        with link_texts("message_free_connection", masters) as t:
            net1, net2 = t.air.net1, t.air.net2
            take(net1, 1, 2)
            sms(t.grace, CALLSIGNS[NINA])
            answer(Radio(net2, GRACE, me=NINA))
            assert not net1.data_packets(1) + net1.data_packets(2)
            # all are taken: the first that gets free has it, not the one it waited for
            time.sleep(HANG + 1)
            t.air.again()
            frames = encode_pcm(speech(4)) * 5
            c = [background(n.send_frames, frames, src=PAUL, tg=9199, slot=s) for n, s in ((net1, 2), (net2, 2), (net2, 1))]
            take(net1, 1)
            sms(t.grace, CALLSIGNS[NINA])
            answer(Radio(net1, GRACE, slot=1, me=NINA))
            assert all(b.is_alive() for b in c)
            for b in c:
                b.join()
            assert not net1.data_packets(2) and not net2.data_packets(1) + net2.data_packets(2)


@pytest.mark.slow
def test_link_message_waits_too_long(masters):
    """The timeslot is taken all the time: a text is dropped after a minute."""
    with link_texts("message_waits_too_long", masters) as t:
        c = background(t.air.net1.send_frames, encode_pcm(speech(4)) * 17, src=PAUL, tg=9199)
        time.sleep(0.5)
        sms(t.grace, CALLSIGNS[NINA])
        c.join()
        assert not t.air.net1.data_packets()
        assert_lines(t.air, ("M17 -> MMDVMClient.NET1", DL1GGG, NINA, f", {len(TEXT)} characters, dropped: busy for 60 s"))


def test_link_message_busy(masters):
    """A group call has the timeslot: a message is dropped, a text waits. A message has it: neither a group
    call nor a call of the same station goes out, and the message is whole."""
    with link_texts("message_busy", masters) as t:
        air, hear = t.air, [t.air.alice, t.air.bob, t.air.bob2, t.air.m17, t.grace, t.air.net1]
        c = background(air.carol.send_pcm, speech(4))
        air.on_air(air.net1, 0.5)
        air.alice.send_data(NINA, message(ALICE, NINA))
        sms(t.grace, CALLSIGNS[NINA])
        c.join()
        air.quiet(air.net1)
        assert not air.net1.data_packets()
        assert_lines(air, (OUT, ALICE, NINA, " dropped: busy"))
        answer(Radio(air.net1, GRACE))
        time.sleep(HANG + 1)
        assert_private(air, (ALICE, NINA, GRACE), group=hear)
        air.again()
        sent = message(ALICE, NINA, 40)
        c = background(air.alice.send_data, NINA, sent)
        time.sleep(0.5)
        call(air.alice, NINA, speech(0.4), slot=1)
        air.carol.send_pcm(speech(1))
        c.join()
        time.sleep(HOLD)
        assert_message(air.net1, ALICE, NINA, sent, network=True)
        assert not air.heard(air.net1), air.caps[air.net1].summary()
        assert len(dropped(air, "busy")) == 2 and message_log(air)[-1].endswith(", data, 40 blocks, delivered"), air.private_log()


def test_link_message_master_wins(masters):
    """A group call from the master takes the timeslot: the rest of the message does not go out."""
    with Net("message_master_wins", masters) as air:
        sent = message(ALICE, NINA, 30)
        t = background(air.alice.send_data, NINA, sent)
        time.sleep(0.6)
        air.net1.send_pcm(speech(1), src=PAUL)
        t.join()
        time.sleep(HOLD)
        got = [(p["dt"], p["burst"]) for p in air.net1.data_packets()]
        assert 5 <= len(got) < 30 and got == sent[:len(got)], len(got)
        assert_lines(air, (OUT, ALICE, NINA, " dropped: the called station talks itself"))


@pytest.mark.parametrize("way", ["out", "in"])
def test_link_message_encrypted(masters, way):
    with Net(f"message_encrypted_{way}", masters) as air:
        src, dst, caller, called, sides = ((ALICE, NINA, air.alice, air.net1, OUT) if way == "out" else (PAUL, BOB, air.net1, air.bob, IN))
        sent = message(src, dst, sap=9)
        caller.send_data(dst, sent, src=src)
        time.sleep(HOLD)
        # as far as the header, which announces the one that is missing
        assert_message(called, src, dst, sent[:4], network=way == "out")
        assert_private(air, (src, dst))
        assert_lines(air, (sides, src, dst, " dropped: encrypted"))


@pytest.mark.parametrize("way", ["out", "in"])
def test_link_message_cut(masters, way):
    """The connection goes down, and private calls are switched off, in the middle of a message: one line each."""
    with Net(f"message_cut_{way}", masters) as air:
        src, dst, caller, called, sides = ((ALICE, NINA, air.alice, air.net1, OUT) if way == "out" else (PAUL, BOB, air.net1, air.bob, IN))
        sent = message(src, dst, 100)

        def assert_cut():
            got = [(p["dt"], p["burst"]) for p in called.data_packets()]
            assert 5 <= len(got) < 80 and got == (sent if way == "out" else carried(sent))[:len(got)], len(got)
            called.raw_rx = []
        t = background(caller.send_data, dst, sent, src=src)
        time.sleep(1.0)
        air.net1.go_down()
        t.join()
        air.net1.come_up()
        assert_cut()
        assert air.net1.login() == "ok"
        time.sleep(HANG)
        t = background(caller.send_data, dst, sent, src=src)
        time.sleep(1.0)
        with private_calls_off():
            t.join()
            time.sleep(HOLD)
            assert_cut()
            # off: what goes out is not reachable, what comes in has no line
            assert air.net1.login() == "ok"
            air.alice.send_data(NINA, message(ALICE, NINA))
            air.net1.send_data(BOB, message(PAUL, BOB), src=PAUL)
            time.sleep(HOLD)
        assert_private(air, (ALICE, NINA, PAUL, BOB))
        assert_silent(air)
        ends = ((" dropped: the called station's client is gone",) * 2 if way == "out" else
                (" dropped: the connection to the network went down", " dropped: private calls were switched off"))
        assert_lines(air, *[(sides, src, dst, end) for end in ends], ("MMDVM -> ?", ALICE, NINA, " dropped: not reachable"))


def test_link_message_off(masters):
    """Messages = false: one line, both ways."""
    with RELOAD.ini_changed("[Private]\nMessages = false\n"):
        time.sleep(1.0)     # the login of before is gone
        with Net("message_off", masters) as air:
            air.alice.send_data(NINA, message(ALICE, NINA))
            air.net1.send_data(BOB, message(PAUL, BOB), src=PAUL)
            time.sleep(HOLD)
            assert_private(air, (ALICE, NINA, PAUL, BOB))
            assert_silent(air)
            assert_lines(air, ("MMDVM -> ?", ALICE, NINA, " dropped: messages are off"), ("MMDVMClient.NET1 -> ?", PAUL, BOB, " dropped: messages are off"))
    time.sleep(1.0)


# ------------------------------------------------------------------ not shown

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


# ------------------------------------------------------------------ one master for both

@pytest.mark.phase("samemaster")
def test_link_moved_talkgroup():
    """Two connections to one master have the same callsign and address: a talkgroup moved from one to the other
    on the admin page, and back, still opens a stream on its module."""
    tg, master = 9555, SharedMaster(62041, NINA, 9555)
    try:
        assert master.login() == "ok"
        with Air("link_moved_talkgroup") as air:
            for n, (client, link) in enumerate((("MMDVMClient.NET1", NET1_ID), ("MMDVMClient.NET2", NET2_ID),
                                                ("MMDVMClient.NET1", NET1_ID))):
                r = air.admin.cmd("tg_add", protocol="mmdvmclient", client=client, tg=tg, module="A", ts=1, ttl=300)
                assert r.get("status") == "ok", r
                time.sleep(3)       # the connection logs in again
                master.use(link)
                air.again()
                master.send_pcm(speech(2), tg=tg, slot=1)
                air.quiet(air.alice)
                r = air.admin.cmd("tg_remove", protocol="mmdvmclient", client=client, tg=tg)
                assert r.get("status") == "ok", r
                got = air.heard(air.alice)
                assert len(got) == 1 and got[0].meta["src_id"] == NINA, (n, client, air.log())
                time.sleep(3)
    finally:
        master.close()
