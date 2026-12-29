"""Group private: private calls between two stations ([Private]) through urfd-a, by DMR and M17.

Stack: E2E_VARIANT=private (config-variants/private): urfd-a with [Private] on, tcd-a with 8
private channels. tools/private_run.sh runs this file once per phase (@pytest.mark.phase) and
does what a test asks of the host (PRIVATE_CTL): a SIGHUP for urfd-a, tcd-a stopped or paused.

On air in every test (class Air): Alice, Bob and Carol, each with a hotspot linked to module A
on TS2, a second hotspot of Bob that nobody was heard on, with A static, and a listen-only M17
client on A; the tests with M17 stations add those, on A as well. Every test ends with assert_private(): nobody but the stations it names heard anything,
neither party shows in the last heard list, in a WebSocket event or in the admin status, and
the log lines about the call, those alone, name both. Results: /e2e/out/results/private/<test>.json.
"""
import asyncio
import calendar
import contextlib
import json
import os
import re
import threading
import time
import urllib.error
import urllib.request

import pytest

import audio
import floors
from base import Admin, env_host, last_heard_list
from clients.dmr import (DT_CSBK, MMDVMClient, control_burst, csbk, data_burst, data_message, data_response, encode_pcm,
                         load_dmrid, SYNC_MS_DATA)
from clients.dmr_text import NACK_CRC, NACK_FINAL, Radio, confirmed, hdap, hytera, motorola, read_group, response, standard, tms, tms_ack, to_group, udp
from clients.m17 import M17Client, crc16, encode_callsign
from reload import Reload
from test_ambe import api, stick, Module

HOST, HOST_B = env_host("URFD_A"), env_host("URFD_B")
OUT = "/e2e/out/results/private"
RELOAD = Reload(os.environ.get("PRIVATE_CTL", ""))
ALICE, BOB, CAROL, DAVE = 1234001, 1234002, 1234003, 1234004
GRACE, HEIDI, MIKE = 1234007, 1234008, 1234013      # by M17
FRANK, IVAN, JUDY, KEN, LENA = 1234006, 1234009, 1234010, 1234011, 1234012   # radios of the tests on formats alone; Ivan never writes
NOBODY = 1234567
CALLSIGNS = {i: cs for i, (cs, _) in load_dmrid().items()}
DL1AAA, DL1BBB, DL1GGG, DL1HHH, DL1MMM = (CALLSIGNS[i] for i in (ALICE, BOB, GRACE, HEIDI, MIKE))
TEXT = "SECRETTEXT7"      # of the messages
HOLD = 1.9          # a stream closes 1.6 s after its last packet
HANG = 5.0          # MMDVM_SLOT_HANGTIME

# the DMR audio from the runner's AMBE vocoder
pytestmark = [pytest.mark.phase("voice"), pytest.mark.needs_ambe]

# a log line about a private call or message: channel, protocols, both stations, what happened
PRIVATE_LINE = re.compile(r"Private (?:call(?: P\d+)?|message) (\S+) -> (\S+) from (.+?) to (.+?)(?:,.*,)? "
                          r"(started, |ended after |dropped: |cut[: ]|delivered(?:$|, the radio confirmed it$)|"
                          r"(?:part \d+ of \d+ )?sent 3 times, the radio did not confirm it$|"
                          r"the same text again, not delivered twice$|goes on without)")
# others that name a hotspot, an M17 client or a group call's talker
PUBLIC_LINES = re.compile(
    r"MMDVM: (connect|auth|login|disconnect|config|options) |"
    r"MMDVM: call from \S+ +to TG\d+ .* without voice|"
    r"OpenBridge: voice from |"
    r"MMDVM: \S+ +TS\d (linking|switching|unlinking|static)|"
    r"M17 (connect|disconnect) packet |M17 parrot packet |"
    r"New client |Client .* removed |Opening stream on module [A-Z] ")


def speech(seconds, name="en_male"):
    """whole DMR bursts of speech"""
    n = int(seconds * audio.FS)
    return audio.load_fixture(name)[: n - n % (3 * audio.FRAME)]


class Events(threading.Thread):
    """Everything urfd-a's WebSocket (:10102) sends meanwhile."""

    def __init__(self):
        super().__init__(daemon=True)
        self.got = []
        self.ready = threading.Event()
        self.done = threading.Event()

    def run(self):
        asyncio.run(self.listen())

    async def listen(self):
        import websockets
        async with websockets.connect(f"ws://{HOST}:10102", open_timeout=5) as ws:
            self.ready.set()
            while not self.done.is_set():
                try:
                    self.got.append(json.loads(await asyncio.wait_for(ws.recv(), 0.2)))
                except asyncio.TimeoutError:
                    pass
                except websockets.ConnectionClosed:
                    return      # urfd-a was stopped by the test

    def stations(self):
        """the station_* events since the start (the snapshot at the start is none)"""
        return [e for e in self.got if str(e.get("event_type", "")).startswith("station")]


class Air:
    """The hotspots of a test, logged in and linked, and all that is seen of them."""

    def __init__(self, test, *more):
        self.test = test
        self.admin = Admin(HOST)
        self.alice, self.bob, self.carol = (self.hotspot(i) for i in (ALICE, BOB, CAROL))
        self.bob2 = self.hotspot(BOB, 123400202, send_options="TS2=9001")
        self.more = list(more)
        self.m17 = M17Client(HOST, callsign=DL1MMM, module="A", listen=True)
        self.m17s = [c for c in self.more if isinstance(c, M17Client)] + [self.m17]
        self.hotspots = [self.alice, self.bob, self.carol, self.bob2] + [c for c in self.more if c not in self.m17s]
        self.caps = {}

    @staticmethod
    def hotspot(dmrid, repeater_id=None, **kw):
        """one that links with a key-up, unless its modules come from its options"""
        kw.setdefault("autolink", "send_options" not in kw)
        return MMDVMClient(HOST, dmrid=dmrid, repeater_id=repeater_id, callsign=CALLSIGNS[dmrid], module="A", **kw)

    @staticmethod
    def station(callsign, module="A", **kw):
        return M17Client(HOST, callsign=callsign, module=module, **kw)

    def __enter__(self):
        try:
            return self.start()
        except BaseException:
            self.hang_up()      # no hotspot stays logged in for the next test
            raise

    def start(self):
        for h in self.hotspots:
            assert h.login() == "ok", h.repeater_id
        for c in self.m17s:
            c.connect()
        for h in self.hotspots:
            if h.autolink:
                h.link(wait=0.05)
        time.sleep(HOLD)
        self.admin.cmd("clear_users")
        self.log_seq = self.admin.cmd("log", lines=1)["seq"]
        self.events = Events()
        self.events.start()
        assert self.events.ready.wait(10), "no WebSocket"
        for c in self.clients():
            c.raw_rx = []
            c.start_capture()
        return self

    def __exit__(self, *a):
        self.events.done.set()
        self.events.join(5)
        self.hang_up()

    def hang_up(self):
        for c in self.clients():
            try:
                c.disconnect()
            except Exception:
                pass
        time.sleep(0.3)

    def clients(self):
        return self.hotspots + self.m17s

    def log(self):
        """urfd-a's log since the test began"""
        return self.admin.cmd("log", lines=1000, since=self.log_seq)["lines"]

    def private_log(self):
        return [line for line in self.log() if "rivate" in line]

    def quiet(self, *clients):
        """the end of what these hear (all without a name), and a moment for what may follow"""
        for c in clients or self.clients():
            c.wait_quiet(1.0, timeout=20)

    def on_air(self, client, seconds=0.0, timeout=20):
        """waits until this client hears someone (the caller's vocoder takes its time), and a while"""
        end = time.monotonic() + timeout
        while client.cur is None:
            assert time.monotonic() < end, f"{client.name} {client.callsign} hears nothing"
            time.sleep(0.01)
        time.sleep(seconds)

    def heard(self, client):
        """the streams a client got since the start, or since the last again()"""
        if client not in self.caps:
            self.caps[client] = client.stop_capture()
        return self.caps[client].streams

    def pcm(self, client, n=0):
        self.heard(client)
        return self.caps[client].pcm(n)

    def again(self):
        """the captures from here on"""
        self.caps = {}
        for c in self.clients():
            c.raw_rx = []
            c.start_capture()


def background(fn, *args, **kw):
    t = threading.Thread(target=fn, args=args, kwargs=kw)
    t.start()
    return t


def call(caller, to, pcm, **kw):
    """a private call by the radio of the caller's hotspot"""
    return caller.send_pcm(pcm, tg=to, private=True, **kw)


def key_up(hotspot, **kw):
    """a key-up without voice: the station is heard there"""
    hotspot.send_frames([], pace=False, **kw)


def assert_call(stream, src, dst, frames=None, slot=2):
    """a whole private call as a hotspot gets it"""
    m = stream.meta
    assert m["private"] and (m["src_id"], m["dst_id"], m["slot"]) == (src, dst, slot), m
    assert m.get("lc_ok") and (m["lc_flco"], m["lc_src"], m["lc_dst"]) == (3, src, dst), m
    assert stream.ended and m["term_lc_ok"], m
    assert (m["term_lc_flco"], m["term_lc_src"], m["term_lc_dst"], m["term_slot"]) == (3, src, dst, slot), m
    assert m["burst_seq_errors"] == 0 and stream.lost == 0, m
    if frames is not None:
        assert len(stream.frames) == frames, (len(stream.frames), frames)


def cut(air, why):
    return [line for line in air.private_log() if " cut " + why in line or " cut: " + why in line]


def terminators(hotspot):
    """the ends of transmission a hotspot got since the start, or since the last again()"""
    return len([p for _, p in hotspot.raw_rx if p[15] & 0x3F == 0x22])


def assert_private(air, parties, private=None, group=(), talked=()):
    """private: {client: number of private streams it must have, none for the others}.
    group: the clients that may hear a group call, the others hear nothing at all.
    talked: the stations that talked in a group as well, they show with that."""
    private = private or {}
    streams = {c: air.heard(c) for c in air.clients()}
    log = air.log()
    lh = last_heard_list(HOST)
    status = json.dumps(air.admin.cmd("status"))
    events = air.events.stations()
    os.makedirs(OUT, exist_ok=True)
    with open(f"{OUT}/{air.test}.json", "w") as f:
        json.dump({"streams": {f"{c.name} {getattr(c, 'repeater_id', c.callsign)}": air.caps[c].summary() for c in streams},
                   "log": log, "last_heard": lh, "events": events}, f, indent=1, default=str)

    # who heard it
    for c, got in streams.items():
        who = getattr(c, "repeater_id", c.callsign)
        mine = [s for s in got if s.meta.get("private")]
        assert len(mine) == private.get(c, 0), (who, air.caps[c].summary())
        assert len(got) == len(mine) or c in group, (who, air.caps[c].summary())
    # and where it shows
    def names_of(stations):
        """IDs, or callsigns of M17 stations without one"""
        return [str(p) for p in stations] + [CALLSIGNS[p] for p in stations if p in CALLSIGNS]
    names = names_of(parties)
    hidden = names_of([p for p in parties if p not in talked])
    def shown(entry):
        # via_node: the hotspot a group call came in on, which may be a party's
        text = json.dumps({k: v for k, v in entry.items() if k != "via_node" or not group})
        return any(n in text for n in hidden)

    assert not [e for e in lh if shown(e)], lh
    assert not [e for e in events if shown(e["payload"])], events
    assert talked or group or not events, events
    assert not [n for n in names if n in status], status
    calls = [line for line in log if re.search("Private (call|message) ", line)]
    for line in calls:
        m = PRIVATE_LINE.search(line)
        assert m and all(any(n in who for n in names) for who in (m[3], m[4])), line
    # a message's text, nor bytes of it
    secret = [TEXT.lower().replace(" ", "")] + [TEXT.encode(code).hex() for code in ("utf-8", "utf-16-le", "utf-16-be")]
    assert not [line for line in log if any(s in line.replace(" ", "").lower() for s in secret)], log
    bad = [line for line in log if line not in calls and any(n in line for n in names) and not PUBLIC_LINES.search(line)]
    assert not bad, bad
    # the rest of a call that was refused or cut
    assert not [line for line in log if "Orphaned" in line or "late entry" in line and not group], log


# ------------------------------------------------------------------ the call

def assert_coded(want, module=r"P\d+", timeout=5.0):
    """the codecs tcd-a's line (StreamLog) names for the last stream on the module: in and out, no other"""
    end = time.monotonic() + timeout
    while True:
        lines = [line for line in RELOAD.ask("logs tcd-a-1").splitlines() if re.search(rf"Stream 0x\w+ module {module}: ", line)]
        got = [" ".join(part.split()[:2]) for part in lines[-1].split("; ")[1:]] if lines else []
        if sorted(got) == sorted(want):
            return
        assert time.monotonic() < end, (want, lines[-3:])
        time.sleep(0.3)


def test_dmr_to_dmr():
    with Air("dmr_to_dmr") as air:
        pcm = speech(8)
        sent = call(air.alice, BOB, pcm)["sent_frames"]
        air.quiet(air.bob)
        assert_private(air, (ALICE, BOB), {air.bob: 1})
        s = air.heard(air.bob)[0]
        assert_call(s, ALICE, BOB, len(sent))
        assert all(p[1][15] & 0x40 for p in air.bob.raw_rx)
        assert terminators(air.bob) == 1
        assert s.meta["rptr_id"] == BOB
        # the embedded LC: the voice LC in turn with the talker alias
        m = s.meta
        assert (m["emb_lc_flco"], m["emb_lc_src"], m["emb_lc_dst"]) == (3, ALICE, BOB), m
        assert m["emb_voice_lcs"] > 5 and abs(m["emb_voice_lcs"] - m["ta_lcs"]) <= 1, m
        assert m["talker_alias"] == "DL1AAA Alice" and m["talker_alias_complete"], m
        started, ended = air.private_log()
        stations = r"Private call P\d MMDVM -> MMDVM from DL1AAA \(1234001\) to DL1BBB \(1234002\) "
        assert re.search(stations + "started, through tcd, level only$", started) and re.search(stations + r"ended after \d+ s$", ended), air.private_log()
        assert_coded(["DMR in"])
        private = audio.quality(pcm, air.pcm(air.bob), "private")

        # the same on module A
        time.sleep(HANG + 0.5)
        air.again()
        air.alice.send_pcm(pcm)
        air.quiet(air.bob)
        group = audio.quality(pcm, air.pcm(air.bob), "module")
        assert terminators(air.bob) == 1
        assert_coded(["DMR in", "D-Star out", "P25 out", "M17 out"], "A")
        assert [s.ended for s in air.heard(air.m17)] == [True], air.caps[air.m17].summary()
        floor = audio.quality(pcm, audio.decode("dmr", encode_pcm(pcm)))["pesq"] - floors.get("dmr_loopback_margin")
        assert private["pesq"] >= floor, (private, floor)
        assert abs(private["level_deg"] - group["level_deg"]) <= 2.0, (private, group)


def test_reply_within_hang():
    with Air("reply_within_hang") as air:
        pcm = speech(2)
        call(air.alice, BOB, pcm)
        time.sleep(1.0)
        n = len(call(air.bob, ALICE, pcm)["sent_frames"])
        air.quiet(air.alice)
        assert_private(air, (ALICE, BOB), {air.bob: 1, air.alice: 1})
        assert_call(air.heard(air.alice)[0], BOB, ALICE, n)


def test_partner_talks_over():
    """Bob keys up while Alice talks: she does not hear him, he hears her to the end."""
    with Air("partner_talks_over") as air:
        t = background(call, air.alice, BOB, speech(4))
        air.on_air(air.bob, 0.5)
        call(air.bob, ALICE, speech(1))
        t.join()
        air.quiet(air.bob)
        assert_private(air, (ALICE, BOB), {air.bob: 1})
        assert any("dropped: busy" in line for line in air.private_log()), air.private_log()


def test_slot():
    with Air("slot") as air:
        key_up(air.bob, slot=1, tg=9002)
        time.sleep(0.2)
        n = len(call(air.alice, BOB, speech(2))["sent_frames"])
        air.quiet(air.bob)
        assert_private(air, (ALICE, BOB), {air.bob: 1})
        assert_call(air.heard(air.bob)[0], ALICE, BOB, n, slot=1)


def test_late_entry():
    """The header got lost: a voice burst opens the call."""
    with Air("late_entry") as air:
        # but not burst A, which does not tell whether the call is encrypted
        n = len(call(air.alice, BOB, speech(2), header=False)["sent_frames"]) - 3
        air.quiet(air.bob)
        time.sleep(1.0)     # the lone burst's line would be out by now
        assert_private(air, (ALICE, BOB), {air.bob: 1})
        assert_call(air.heard(air.bob)[0], ALICE, BOB, n)
        assert len(air.private_log()) == 2, air.private_log()      # started, ended


def test_lost_terminator():
    with Air("lost_terminator") as air:
        call(air.alice, BOB, speech(2), terminator=False)
        air.quiet(air.bob)
        assert_private(air, (ALICE, BOB), {air.bob: 1})
        assert_call(air.heard(air.bob)[0], ALICE, BOB)


# ------------------------------------------------------------------ slots and group calls

def test_busy_group():
    """A group call has Bob's slot, and after it its hang time."""
    with Air("busy_group") as air:
        pcm = speech(4)
        listeners = [air.alice, air.bob, air.bob2, air.m17]
        t = background(air.carol.send_pcm, pcm)
        air.on_air(air.bob, 0.5)
        call(air.alice, BOB, speech(1))
        t.join()
        air.quiet(air.bob)
        time.sleep(1.0)
        call(air.alice, BOB, speech(1))         # in the hang time
        air.quiet(air.bob)
        assert_private(air, (ALICE, BOB), group=listeners)
        # the group call shows where the private ones must not: the check there sees something
        assert [e for e in air.events.stations() if CALLSIGNS[CAROL] in json.dumps(e["payload"])], air.events.got
        got = air.heard(air.bob)
        assert len(got) == 1 and got[0].ended and len(got[0].frames) == len(encode_pcm(pcm)), air.caps[air.bob].summary()
        assert len([line for line in air.private_log() if "dropped: busy" in line]) == 2, air.private_log()
        time.sleep(HANG)
        air.again()
        call(air.alice, BOB, speech(1))
        air.quiet(air.bob)
        assert_private(air, (ALICE, BOB), {air.bob: 1}, group=listeners)


def test_group_kept_off():
    """Neither of the two slots carries a group call during the private one and its hang time."""
    with Air("group_kept_off") as air:
        others = [air.bob2, air.m17]
        t = background(call, air.alice, BOB, speech(4))
        air.on_air(air.bob)
        air.carol.send_pcm(speech(2, "de_female"))
        t.join()
        air.quiet(air.bob)
        air.carol.send_pcm(speech(1, "de_female"))      # in the hang time
        air.quiet(air.bob2)
        assert_private(air, (ALICE, BOB), {air.bob: 1}, group=others)
        assert len(air.heard(air.bob2)) == 2
        time.sleep(HANG + 1)
        air.again()
        n = len(air.carol.send_pcm(speech(2, "de_female"))["sent_frames"])
        air.quiet(air.bob)
        assert_private(air, (ALICE, BOB), group=others + [air.alice, air.bob])
        assert [len(s.frames) for c in (air.alice, air.bob) for s in air.heard(c)] == [n, n]


def test_other_slot_group():
    """One hotspot: a group call on TS1 and a private one on TS2 at the same time."""
    with Air("other_slot_group") as air:
        key_up(air.alice, slot=1, src=DAVE)      # A moves to TS1
        time.sleep(HOLD)
        pcm, group = speech(4), speech(4, "de_female")
        t = background(air.alice.send_pcm, group, slot=1, src=DAVE)
        air.on_air(air.carol)
        call(air.alice, CAROL, pcm)
        t.join()
        air.quiet(air.carol, air.bob)
        # Carol's slot is taken by the group call: she gets that and nothing else
        assert_private(air, (ALICE, CAROL), group=[air.bob, air.bob2, air.carol, air.m17])
        # a station whose slot is free
        time.sleep(HANG + 1)
        key_up(air.carol, slot=1, tg=9002)
        time.sleep(HOLD)
        air.again()
        t = background(air.alice.send_pcm, group, slot=1, src=DAVE)
        air.on_air(air.bob)
        n = len(call(air.alice, CAROL, pcm)["sent_frames"])
        t.join()
        air.quiet(air.bob)
        assert_private(air, (ALICE, CAROL), {air.carol: 1}, group=[air.bob, air.bob2, air.carol, air.m17])
        s = [s for s in air.heard(air.carol) if s.meta.get("private")][0]
        assert_call(s, ALICE, CAROL, n, slot=1)
        got = air.heard(air.bob)
        assert len(got) == 1 and got[0].ended and len(got[0].frames) == len(encode_pcm(group)), air.caps[air.bob].summary()


def test_own_key_up_wins():
    """Bob talks in the group while a private call comes in: his slot is his."""
    with Air("own_key_up_wins") as air:
        frames = encode_pcm(speech(2, "de_female"))
        n = len(frames)
        t = background(call, air.alice, BOB, speech(5))
        air.on_air(air.bob, 1.5)
        air.bob.send_frames(frames)
        t.join()
        air.quiet()
        assert_private(air, (ALICE, BOB), {air.bob: 1}, group=[air.carol, air.bob2, air.m17], talked=[BOB])
        assert 60 <= len(air.heard(air.bob)[0].frames) <= 100, air.caps[air.bob].summary()
        assert len([line for line in air.private_log() if "goes on without the called station, it talks itself" in line]) == 1, air.private_log()
        assert [len(s.frames) for s in air.heard(air.carol)] == [n]


def test_same_client_cross_slot():
    with Air("same_client_cross_slot") as air:
        key_up(air.alice, slot=1, src=DAVE, tg=9002)
        time.sleep(0.2)
        n = len(call(air.alice, DAVE, speech(2))["sent_frames"])
        air.quiet(air.alice)
        assert_private(air, (ALICE, DAVE), {air.alice: 1})
        assert_call(air.heard(air.alice)[0], ALICE, DAVE, n, slot=1)


def test_same_client_same_slot():
    with Air("same_client_same_slot") as air:
        key_up(air.alice, src=DAVE)
        time.sleep(0.2)
        call(air.alice, DAVE, speech(1))
        air.quiet()
        assert_private(air, (ALICE, DAVE))
        assert any("same client and slot" in line for line in air.private_log()), air.private_log()


# ------------------------------------------------------------------ the target

def test_unknown_target():
    with Air("unknown_target") as air:
        call(air.alice, 1239999, speech(2))
        air.quiet()
        assert_private(air, (ALICE, 1239999))
        assert air.private_log()[0].endswith("MMDVM -> ? from DL1AAA (1234001) to 1239999 dropped: not reachable"), air.private_log()
        assert len(air.private_log()) == 1, "tried again"


def test_never_heard():
    """A hotspot logged in with the ID is the station's place until it is heard."""
    dave = Air.hotspot(DAVE, 123400401, autolink=False)
    with Air("never_heard", dave) as air:
        n = len(call(air.alice, DAVE, speech(1))["sent_frames"])
        air.quiet(dave)
        assert_private(air, (ALICE, DAVE), {dave: 1})
        assert_call(air.heard(dave)[0], ALICE, DAVE, n)
        assert air.heard(dave)[0].meta["rptr_id"] == 123400401


def test_station_moves():
    with Air("station_moves") as air:
        key_up(air.bob2)                        # Bob was heard at his first hotspot before
        time.sleep(0.2)
        call(air.alice, BOB, speech(1))
        air.quiet(air.bob2)
        assert_private(air, (ALICE, BOB), {air.bob2: 1})


def test_same_id_twice():
    """Two hotspots of one ID (01 and 02): the one the station was heard on, not both."""
    first = Air.hotspot(DAVE, 123400401)
    second = Air.hotspot(DAVE, 123400402)
    with Air("same_id_twice", first, second) as air:
        call(air.alice, DAVE, speech(1))
        air.quiet(second)
        assert_private(air, (ALICE, DAVE), {second: 1})


def test_target_gone():
    with Air("target_gone") as air:
        t = background(call, air.alice, BOB, speech(4))
        air.on_air(air.bob, 0.5)
        air.heard(air.bob)
        air.bob.disconnect()
        t.join()
        air.quiet(*[c for c in air.clients() if c is not air.bob])
        assert_private(air, (ALICE, BOB), {air.bob: 1})
        assert len(cut(air, "the called station's client is gone")) == 1, air.private_log()
        time.sleep(HOLD)
        air.again()
        n = len(call(air.alice, CAROL, speech(1))["sent_frames"])
        air.quiet(air.carol)
        assert_private(air, (ALICE, BOB, CAROL), {air.carol: 1})
        assert_call(air.heard(air.carol)[0], ALICE, CAROL, n)


def test_air_login_fails():
    """a test whose last login fails leaves no hotspot logged in (the next test starts clean)"""
    bad = Air.hotspot(DAVE)
    bad.login = lambda: "refused"
    with pytest.raises(AssertionError):
        with Air("air_login_fails", bad):
            pass
    time.sleep(1.0)
    ids = [p["callsign"] for p in Admin(HOST).cmd("mmdvm_peer_list")["peers"]]
    assert not [c for c in ids if c.startswith(("DL1AAA", "DL1BBB", "DL1CCC"))], ids


def test_caller_logs_out():
    """The caller's hotspot logs out while it talks: gone at once, Bob's call ends properly."""
    with Air("caller_logs_out") as air:
        t = background(call, air.alice, BOB, speech(4))
        air.on_air(air.bob, 1.0)
        air.alice.send(b"RPTCL" + ALICE.to_bytes(4, "big"))
        time.sleep(1.0)
        ids = [p["callsign"] for p in air.admin.cmd("mmdvm_peer_list")["peers"]]
        t.join()
        air.quiet(air.bob)
        assert not [c for c in ids if c.startswith("DL1AAA")], ids
        assert_private(air, (ALICE, BOB), {air.bob: 1})
        s = air.heard(air.bob)[0]
        assert_call(s, ALICE, BOB)
        assert len(s.frames) < 110, len(s.frames)
        assert len(cut(air, "the caller's client is gone")) == 1, air.private_log()


# ------------------------------------------------------------------ cut and refused

def test_maxtx():
    with RELOAD.ini_changed("[Private]\nMaxTx = 3\n"), Air("maxtx") as air:
        call(air.alice, BOB, speech(8))
        air.quiet()
        assert_private(air, (ALICE, BOB), {air.bob: 1})
        s = air.heard(air.bob)[0]
        assert_call(s, ALICE, BOB)
        assert 130 <= len(s.frames) <= 160, len(s.frames)
        assert len([line for line in air.private_log() if "started" in line]) == 1, air.private_log()
        assert len(cut(air, "after 3 s (MaxTx)")) == 1, air.private_log()


def test_switched_off_in_call():
    """[Private] off by a reload: the call ends, its rest goes nowhere, tcd's channels are given
    back; on again it has them, and a call goes through it."""
    with Air("switched_off_in_call") as air:
        t = background(call, air.alice, BOB, speech(6))
        air.on_air(air.bob, 1.0)
        with RELOAD.ini_changed("[Private]\nEnable = false\n"):
            t.join()
            air.quiet()
            assert_private(air, (ALICE, BOB), {air.bob: 1})
            assert_call(air.heard(air.bob)[0], ALICE, BOB)
            assert len(air.heard(air.bob)[0].frames) < 200
            assert len(cut(air, "private calls were switched off")) == 1, air.private_log()
            wait_channels(0)
        wait_channels(8)
        air.again()
        assert_transcoded(air, air.alice, air.m17)


def test_switched_off_and_on_in_call():
    """... and stays cut when the feature is on again before the caller ends."""
    with Air("switched_off_and_on_in_call") as air:
        t = background(call, air.alice, BOB, speech(10))
        air.on_air(air.bob, 0.5)
        with RELOAD.ini_changed("[Private]\nEnable = false\n"):
            time.sleep(2.5)     # its stream has closed
        assert t.is_alive()
        t.join()
        air.quiet()
        assert_private(air, (ALICE, BOB), {air.bob: 1})


@pytest.mark.parametrize("how, got", [
    ({"so": 0x40}, 0), ({"so": 0x40, "privacy_header": True}, 0),
    ({"privacy_header": True}, 1), ({"privacy_header": True, "header": False}, 0),
    ({"privacy_emb": True, "header": False}, 0)])
def test_encrypted(how, got):
    """The privacy bit or header: no voice goes out, at most a header with its end."""
    with Air("encrypted_" + "_".join(how)) as air:
        call(air.alice, BOB, speech(1), **how)
        air.quiet()
        assert_private(air, (ALICE, BOB), {air.bob: got})
        assert not [s for s in air.heard(air.bob) if s.frames or not s.ended]
        assert len(cut(air, "encrypted") if got else dropped(air, "encrypted")) == 1, air.private_log()


def test_only_the_end():
    """All of a call but its end was lost: nothing goes out, the log says so."""
    with Air("only_the_end") as air:
        burst = data_burst(bytes(12), 1, 2, SYNC_MS_DATA)
        for _ in range(2):
            air.alice.send(air.alice._dmrd(0, ALICE, BOB, 0x80 | 0x40 | (2 << 4) | 2, b"\x01\x02\x03\x04", burst))
        time.sleep(1.0)
        assert_private(air, (ALICE, BOB))
        assert len(air.private_log()) == 1 and dropped(air, "only its end came"), air.private_log()


def test_lone_burst():
    """Of a call only burst A arrived, once or again: one line. None beside that of the refusal
    when the next burst comes, and none for a command."""
    with Air("lone_burst") as air:
        def burst_a(to, sid, n=1, **kw):
            pkts, _ = air.alice.build_stream(encode_pcm(speech(0.5)), tg=to, private=True, header=False, terminator=False, sid=sid, **kw)
            for _, p in pkts[:n]:
                air.alice.send(p)
                time.sleep(0.06)
        burst_a(BOB, b"\x01\x02\x03\x11")
        burst_a(BOB, b"\x01\x02\x03\x11")
        burst_a(4000, b"\x01\x02\x03\x12")
        time.sleep(2.5)
        assert len(air.private_log()) == 1 and dropped(air, "only one voice burst came"), air.private_log()
        burst_a(BOB, b"\x01\x02\x03\x13", n=4, privacy_emb=True)
        time.sleep(2.5)
        assert_private(air, (ALICE, BOB))
        assert len(air.private_log()) == 2 and len(dropped(air, "encrypted")) == 1, air.private_log()


def test_not_logged_in():
    """A call and a message of a hotspot that is not logged in: one line an hour."""
    with Air("not_logged_in") as air:
        stray = Air.hotspot(DAVE)
        stray.start()
        try:
            call(stray, BOB, speech(1))
            stray.send_data(BOB, message(DAVE, BOB))
        finally:
            stray.stop()
        air.quiet()
        assert_private(air, (DAVE, BOB))
        assert len(air.private_log()) == 1 and dropped(air, "its hotspot is not logged in"), air.private_log()


# ------------------------------------------------------------------ DMR text messages

def message(src, dst, blocks=4, rate="1/2", **kw):
    """a message of that many blocks, its text at the begin and the end"""
    size = {"1/2": 12, "3/4": 18, "1": 24}[rate]
    text = TEXT.encode()
    return data_message(src, dst, text + bytes(size * blocks - 7 - 2 * len(text)) + text, rate, **kw)


def carried(bursts):
    """what goes out of them: one preamble of several in a row, the first (a hotspot makes 15 of each)"""
    return [b for before, b in zip([None] + bursts, bursts) if not (before and before[0] == b[0] == DT_CSBK)]


def assert_message(client, src, dst, sent, slot=2, rptr=None, network=False):
    """the client got these bursts on the slot, one message, and nothing on the other slot. A network
    gets every preamble, a hotspot what carried() has"""
    got = client.data_packets(slot)
    sent = sent if network else carried(sent)
    assert [(p["dt"], p["burst"]) for p in got] == sent, [(p["dt"], p["burst"].hex()) for p in got]
    assert {(p["src"], p["dst"], p["rptr"], p["private"]) for p in got} == {(src, dst, rptr or client.repeater_id, True)}, got
    assert [p["seq"] for p in got] == list(range(len(sent))) and len({p["sid"] for p in got}) == 1, got
    assert not client.data_packets(3 - slot)


def assert_silent(air, *but):
    """no other hotspot got a packet"""
    assert not [(c.repeater_id, d) for c in air.hotspots if c not in but for _, d in c.raw_rx]


def assert_message_log(air, *ends):
    """the lines on messages, in their order: (caller, called, how it ended)"""
    names = {i: f"{CALLSIGNS[i]} ({i})" for i in (ALICE, BOB, CAROL, DAVE)}
    lines = [line[line.index("Private message MMDVM -> "):].split(" from ", 1)[1] for line in message_log(air)]
    assert lines == [f"{names[a]} to {names[b]}{end}" for a, b, end in ends], air.private_log()


def assert_lines(air, *ends):
    """the lines on messages, in their order: (the two sides, caller, called, how it ended). A station is
    an ID, or the callsign of one that is called by it"""
    def name(i):
        return i if isinstance(i, str) else f"{CALLSIGNS[i]} ({i})" if i in CALLSIGNS else str(i)
    lines = [line[line.index("Private message"):] for line in message_log(air)]
    assert lines == [f"Private message {sides} from {name(a)} to {name(b)}{end}" for sides, a, b, end in ends], lines


def test_dmr_message():
    """A message goes to the called station alone, its header and blocks as they were sent, whatever
    their rate, after one preamble of the 16 a radio sends."""
    with Air("dmr_message") as air:
        for rate in ("1/2", "3/4", "1"):
            air.bob.raw_rx = []
            sent = message(ALICE, BOB, 5, rate, preambles=16)
            air.alice.send_data(BOB, sent)
            time.sleep(HOLD)
            assert_message(air.bob, ALICE, BOB, sent)
            assert [(p["dt"], p["burst"]) for p in air.bob.data_packets()] == sent[:1] + sent[16:]
        air.quiet()
        assert_private(air, (ALICE, BOB))
        assert_silent(air, air.bob)
        assert_message_log(air, *[(ALICE, BOB, ", data, 5 blocks, delivered")] * 3)
        assert "MMDVM -> MMDVM" in message_log(air)[0]


def test_dmr_message_kinds():
    """The log says what a message is as far as urfd knows it, and nothing of what is in it."""
    def compressed(port_id, payload):
        """behind the compressed header of a Motorola radio, both ports by their id"""
        return confirmed(ALICE, BOB, bytes([0x12, 0x34, 1, port_id, port_id]) + payload, sap=3)

    place = bytes.fromhex("0d0e22047fffffff69") + b"PLACE-01"
    text = motorola(ALICE, BOB, TEXT)
    torn = [(dt, bytes(b ^ 0xFF for b in burst[:10]) + burst[10:]) if i == 18 else (dt, burst) for i, (dt, burst) in enumerate(text)]
    with Air("dmr_message_kinds") as air:
        ends = []
        for kind, sent in (("text", text), ("text", standard(ALICE, BOB, TEXT)),
                           ("position", compressed(0x5F, place)), ("position", confirmed(ALICE, BOB, udp(ALICE, BOB, 4001, place))),
                           ("registration", compressed(0x61, bytes.fromhex("000cf02007") + str(ALICE).encode() + bytes(2))),
                           ("response", confirmed(ALICE, BOB, udp(ALICE, BOB, 4007, tms_ack(1)))),
                           ("data", compressed(0x62, bytes(4))), ("damaged", torn), ("damaged", text[:-1])):
            air.bob.raw_rx = []
            air.alice.send_data(BOB, sent)
            time.sleep(HOLD)
            assert_message(air.bob, ALICE, BOB, sent)
            n = len(sent) - 17
            ends.append((ALICE, BOB, f", {kind}, {n} block{'s' * (n > 1)}, delivered"))
        assert_private(air, (ALICE, BOB))
        assert_silent(air, air.bob)
        assert_message_log(air, *ends)
        assert not [line for line in air.log() if "PLACE" in line or place[-8:].hex() in line.lower()]


def test_dmr_message_slot():
    """It goes out on the slot the station was heard on."""
    with Air("dmr_message_slot") as air:
        key_up(air.bob, slot=1, tg=9002)
        time.sleep(HANG + 0.5)      # Bob's slot is his until then
        air.bob.raw_rx = []
        sent = message(ALICE, BOB)
        air.alice.send_data(BOB, sent)
        time.sleep(HOLD)
        assert_message(air.bob, ALICE, BOB, sent, slot=1)
        assert_message_log(air, (ALICE, BOB, ", data, 4 blocks, delivered"))


def test_dmr_message_repeated():
    """The same packet again at once: with its preamble."""
    with Air("dmr_message_repeated") as air:
        sent = message(ALICE, BOB)
        air.alice.send_data(BOB, sent * 2)
        time.sleep(HOLD)
        assert [(p["dt"], p["burst"]) for p in air.bob.data_packets()] == (sent[:1] + sent[3:]) * 2
        assert_message_log(air, (ALICE, BOB, ", data, 8 blocks, delivered"))


def test_dmr_message_reply():
    """The acknowledgement goes back at once and has no line of its own; so does what the sender
    repeats after it, and the other station's own message."""
    with Air("dmr_message_reply") as air:
        sent, ack, answer = message(ALICE, BOB), data_response(BOB, ALICE), message(BOB, ALICE, 3)
        air.alice.send_data(BOB, sent)
        time.sleep(0.15)
        air.bob.send_data(ALICE, ack)
        time.sleep(0.3)
        assert_message(air.alice, BOB, ALICE, ack)
        air.alice.send_data(BOB, sent[-2:])     # the blocks that were lost on the air
        time.sleep(0.3)
        assert_message(air.bob, ALICE, BOB, sent + sent[-2:])
        time.sleep(HOLD)
        assert_message_log(air, (ALICE, BOB, ", data, 6 blocks, delivered"))
        air.alice.raw_rx = []
        air.bob.send_data(ALICE, answer)
        time.sleep(HOLD)
        assert_message(air.alice, BOB, ALICE, answer)
        assert_private(air, (ALICE, BOB))
        assert_silent(air, air.alice, air.bob)
        assert_message_log(air, (ALICE, BOB, ", data, 6 blocks, delivered"), (BOB, ALICE, ", data, 3 blocks, delivered"))


def test_dmr_message_reply_dropped():
    """An acknowledgement that goes nowhere has its line, and so has the same once more."""
    with Air("dmr_message_reply_dropped") as air:
        air.alice.send_data(DAVE, data_response(ALICE, DAVE) * 2)
        time.sleep(HOLD)
        assert_private(air, (ALICE, DAVE))
        assert_silent(air)
        assert_message_log(air, *[(ALICE, DAVE, ", response, dropped: not reachable")] * 2)


def test_dmr_message_stream_ids():
    """A stream id of its own in every packet: one message with one line."""
    with Air("dmr_message_stream_ids") as air:
        sent = message(ALICE, BOB, 6)
        air.alice.send_data(BOB, sent, new_stream_ids=True)
        time.sleep(HOLD)
        assert_message(air.bob, ALICE, BOB, sent)
        assert_private(air, (ALICE, BOB))
        assert_silent(air, air.bob)
        assert_message_log(air, (ALICE, BOB, ", data, 6 blocks, delivered"))


def test_dmr_message_busy():
    """The called slot has a call: a message is dropped, and so is the next one right after it, each
    with its line. The call is whole."""
    with Air("dmr_message_busy") as air:
        t = background(call, air.carol, BOB, speech(3))
        air.on_air(air.bob, 1.0)
        air.alice.send_data(BOB, message(ALICE, BOB) * 2)
        t.join()
        air.quiet(air.bob)
        assert not air.bob.data_packets()
        assert_message_log(air, *[(ALICE, BOB, " dropped: busy")] * 2)
        assert_private(air, (ALICE, BOB, CAROL), {air.bob: 1})
        assert_call(air.heard(air.bob)[0], CAROL, BOB, len(encode_pcm(speech(3))))


def test_dmr_message_then_call():
    """A call of the same station does not go into its message: busy, and the message is whole."""
    with Air("dmr_message_then_call") as air:
        sent = message(ALICE, BOB, blocks=30)
        t = background(air.alice.send_data, BOB, sent)
        time.sleep(0.8)
        call(air.alice, BOB, speech(0.4), slot=1)
        t.join()
        time.sleep(HOLD)
        assert_message(air.bob, ALICE, BOB, carried(sent))
        assert len(dropped(air, "busy")) == 1, air.private_log()
        assert_private(air, (ALICE, BOB))


def test_dmr_message_own_call():
    """Not into the call that runs between the same two stations either."""
    with Air("dmr_message_own_call") as air:
        t = background(call, air.alice, BOB, speech(3))
        air.on_air(air.bob, 1.0)
        air.alice.send_data(BOB, message(ALICE, BOB), slot=1)
        t.join()
        air.quiet(air.bob)
        assert not air.bob.data_packets()
        assert_message_log(air, (ALICE, BOB, " dropped: busy"))
        assert_private(air, (ALICE, BOB), {air.bob: 1})
        assert_call(air.heard(air.bob)[0], ALICE, BOB, len(encode_pcm(speech(3))))
        assert not [line for line in air.private_log() if "goes on without" in line]


def test_dmr_message_two():
    """Two messages to one slot at once: the first arrives whole, the second is dropped."""
    with Air("dmr_message_two") as air:
        first = message(ALICE, BOB, 20)
        t = background(air.alice.send_data, BOB, first)
        time.sleep(0.5)
        air.carol.send_data(BOB, message(CAROL, BOB))
        t.join()
        time.sleep(HOLD)
        assert_message(air.bob, ALICE, BOB, first)
        assert_silent(air, air.bob)
        assert_private(air, (ALICE, BOB, CAROL))
        assert_message_log(air, (CAROL, BOB, " dropped: busy"), (ALICE, BOB, ", data, 20 blocks, delivered"))


def test_dmr_message_target_talks():
    """The called station sends itself meanwhile: the rest does not go out to it, one line."""
    with Air("dmr_message_target_talks") as air:
        first, other = message(ALICE, BOB, 25), message(BOB, CAROL)
        t = background(air.alice.send_data, BOB, first)
        time.sleep(0.6)
        air.bob.send_data(CAROL, other)
        t.join()
        time.sleep(HOLD)
        got = [(p["dt"], p["burst"]) for p in air.bob.data_packets()]
        assert 5 <= len(got) <= 15 and got == carried(first)[:len(got)], len(got)
        assert_message(air.carol, BOB, CAROL, other)
        assert_private(air, (ALICE, BOB, CAROL))
        assert_message_log(air, (ALICE, BOB, " dropped: the called station talks itself"), (BOB, CAROL, ", data, 4 blocks, delivered"))


def test_dmr_message_target_gone():
    """The called hotspot logs out meanwhile: the rest goes nowhere, not to another one of the station either."""
    with Air("dmr_message_target_gone") as air:
        first = message(ALICE, BOB, 25)
        t = background(air.alice.send_data, BOB, first)
        time.sleep(0.6)
        air.bob.send(b"RPTCL" + air.bob._id())
        t.join()
        time.sleep(HOLD)
        assert 5 <= len(air.bob.data_packets()) <= 15
        assert_silent(air, air.bob)
        assert_private(air, (ALICE, BOB))
        assert_message_log(air, (ALICE, BOB, " dropped: the called station's client is gone"))


def test_dmr_message_unknown():
    """Nobody has the ID: one line. A command's ID or a module's talkgroup: none, as before."""
    with Air("dmr_message_unknown") as air:
        air.alice.send_data(DAVE, message(ALICE, DAVE))
        for dst in (4000, 9001):
            air.alice.send_data(dst, message(ALICE, dst))
        time.sleep(HOLD)
        assert_private(air, (ALICE, DAVE))
        assert_silent(air)
        assert_message_log(air, (ALICE, DAVE, " dropped: not reachable"))


# ------------------------------------------------------------------ DMR text messages to and from M17

SMILE = f"{TEXT} Gr\u00fc\u00dfe \U0001f600"      # umlauts and an emoji
AGAIN = "the same text again, not delivered twice"
CONFIRMED, UNCONFIRMED = "delivered, the radio confirmed it", "sent 3 times, the radio did not confirm it"


def m17_packets(src, dst, *texts):
    """the texts as an M17 client gets them: SMS packets from src, by callsign"""
    setup = encode_callsign(dst) + encode_callsign(src) + b"\0\2" + bytes(14)
    bodies = [b"\5" + t.encode() + b"\0" for t in texts]
    return [b"M17P" + setup + crc16(setup).to_bytes(2, "big") + b + crc16(b).to_bytes(2, "big") for b in bodies]


class Texts:
    """Grace by M17 and the radios of Air: all that a test on texts between them looks at."""

    def __init__(self, test, air=Air, parties=(ALICE, BOB, GRACE)):
        """air: makes the Air of the test"""
        self.grace = Air.station(DL1GGG)
        self.air = air(test, self.grace)
        self.parties = parties

    def __enter__(self):
        self.air.start()
        for c in self.air.m17s:
            c.packets.clear()
        return self

    def __exit__(self, *a):
        self.air.__exit__(*a)

    def check(self, texts, *lines, but=(), sender=ALICE):
        """what Grace got, nobody else anything (but: hotspots a radio got something at), and the log lines' ends"""
        got = got_packets(self.air)
        assert got.pop(self.grace, []) == m17_packets(CALLSIGNS[sender], DL1GGG, *texts), got
        assert not got
        assert_silent(self.air, *but)
        assert_private(self.air, self.parties)
        log = [line[line.index("Private message"):] for line in message_log(self.air)]
        assert log == ["Private message " + line for line in lines], log


def to_m17(end, frm=ALICE, side="MMDVM"):
    """end: with the length in front, unless the text was not read"""
    return f"{side} -> M17 from {CALLSIGNS[frm]} ({frm}) to {DL1GGG}" + ("" if end.startswith("dropped") else ",") + f" {end}"


def to_dmr(end, to=BOB, n=len(TEXT), side="MMDVM"):
    return f"M17 -> {side} from {DL1GGG} to {CALLSIGNS[to]} ({to}), {n} characters, {end}"


def assert_paced(p):
    """one preamble, a hotspot makes the others, and the bursts not faster than the slot"""
    assert p["preambles"] == 1, p
    assert p["end"] - p["begin"] >= 0.06 * len(p["gaps"]) - 0.015 and min(p["gaps"]) > 0.03 and max(p["gaps"]) < 0.15, p["gaps"]


def translated(way, end):
    return f", text, {way}, {end}"


STANDARD, MOTOROLA = "motorola to standard", "standard to motorola"
BOTH = "MMDVM -> MMDVM"


def formats(alice, bob, more=""):
    """urfd-a with the formats of their radios set"""
    return RELOAD.ini_changed(f"[Private]\nFormat{ALICE} = {alice}\nFormat{BOB} = {bob}\n{more}")


def confirm(radio, port):
    """the radio gets the text there and confirms it as its kind does"""
    p = radio.wait()
    assert p and (p["port"], p["text"]) == (port, SMILE), p
    assert_paced(p)
    radio.respond(p)
    if port == 4007:
        time.sleep(1.5)
        radio.ack_text(p)
        assert radio.wait()["response"] == 0x08
    return p


def test_group_text():
    """A text to a talkgroup goes to every other hotspot on the module, on its own slot and talkgroup, in the
    sender's format. No other data does, and no hotspot off the module sends or gets one."""
    slot1 = Air.hotspot(DAVE, send_options="TS1=9001")
    other = MMDVMClient(HOST, dmrid=DAVE, repeater_id=123400402, callsign=CALLSIGNS[DAVE], module="B", autolink=True)
    with Air("group_text", slot1, other) as air:
        tg, others = air.alice.tg, [air.bob, air.carol, air.bob2, slot1]
        for port in (4007, 5016):
            for c in air.hotspots:
                c.raw_rx = []
            time.sleep(HANG + 0.5)
            air.alice.send_data(tg, to_group(ALICE, tg, SMILE, port), private=False)
            time.sleep(4)
            for c in others:
                slot = 1 if c is slot1 else 2
                assert read_group(c.data_packets(slot)) == {"src": ALICE, "tg": tg, "port": port, "text": SMILE}
                assert not c.data_packets(3 - slot)
            assert_silent(air, *others)
        for c in air.hotspots:
            c.raw_rx = []
        air.alice.send_data(tg, data_message(ALICE, tg, udp(ALICE, tg, 4001, b"\x0d\0" + TEXT.encode(), net=225, snet=12), group=True), private=False)
        air.alice.send_data(tg, to_group(ALICE, tg, TEXT)[:-1], private=False)
        time.sleep(4)
        assert_silent(air)
        log = [line for line in air.log() if "Group message" in line]
        assert [line.rsplit(", ", 1)[-1].rsplit(" dropped", 1)[-1] for line in log] == ["taken"] * 2 + [": not a text", ": blocks are missing"], log
        assert not [line for line in air.log() if TEXT in line or SMILE in line]


def test_dmr_message_translated():
    """What a radio reads is learned from its own texts and its registration. To one nobody knows the
    message goes as it came, to one of the other format as a text of that; the sender has its
    acknowledgement from the reflector."""
    with Air("dmr_message_translated") as air:
        ken, lena = Radio(air.alice, LENA, me=KEN), Radio(air.bob, KEN, me=LENA)
        key_up(air.bob, src=LENA)
        key_up(air.carol, src=JUDY)
        time.sleep(0.3)
        ken.write(SMILE, standard)
        assert lena.wait()["port"] == 5016      # not known: unchanged, and the response is the radio's
        assert not ken.wait(2)
        lena.write("first", number=11)          # nor is what she writes in, until this
        assert (ken.wait() or {}).get("port") == 4007
        time.sleep(HANG + 1)
        lena.write(SMILE, number=12)
        p, ack = lena.wait(), lena.wait()
        assert p and (p["response"], p["ns"]) == (0x08, 1) and ack and ack["tms_ack"] and ack["number"] == 12, (p, ack)
        lena.respond(ack)
        confirm(ken, 5016)
        time.sleep(1)
        ken.write(SMILE + "!", standard)
        p, q = ken.wait(), lena.wait()
        assert p and (p["response"], p["ns"]) == (0x08, 1), p
        assert q and (q["port"], q["text"]) == (4007, SMILE + "!"), q
        lena.respond(q)
        time.sleep(HANG + 1)
        # Judy's registers, with an ID nobody has
        air.carol.send_data(NOBODY, confirmed(JUDY, NOBODY, udp(JUDY, NOBODY, 4005, b"\0\1\xf0")), src=JUDY)
        time.sleep(HOLD)
        judy = Radio(air.carol, KEN, me=JUDY)
        to_judy = Radio(air.alice, JUDY, me=KEN)
        to_judy.write(SMILE, standard)
        assert to_judy.wait()["response"] == 0x08
        confirm(judy, 4007)
        time.sleep(HOLD)
        assert_private(air, (KEN, LENA, JUDY, NOBODY))
        assert_silent(air, air.alice, air.bob, air.carol)
        log = message_log(air)
        assert_lines(air, (BOTH, KEN, LENA, log[0].split(")")[-1]), (BOTH, LENA, KEN, log[1].split(")")[-1]), (BOTH, LENA, KEN, translated(STANDARD, CONFIRMED)),
                     (BOTH, KEN, LENA, translated(MOTOROLA, CONFIRMED)), ("MMDVM -> ?", JUDY, NOBODY, " dropped: not reachable"),
                     (BOTH, KEN, JUDY, translated(MOTOROLA, CONFIRMED)))
        assert all(line.endswith(" delivered") and "standard" not in line for line in log[:2]), log


def test_dmr_message_not_translated():
    """The same format, or TranslateMessages = false: burst by burst as it came."""
    with Air("dmr_message_not_translated") as air:
        sent = [motorola(ALICE, BOB, SMILE), standard(ALICE, BOB, SMILE)]
        for bursts, ini in ((sent[0], formats("motorola", "motorola")), (sent[1], formats("motorola", "standard", "TranslateMessages = false\n"))):
            with ini:
                air.bob.raw_rx = []
                air.alice.send_data(BOB, bursts)
                time.sleep(0.3)     # with the last burst it is all there
                assert_message(air.bob, ALICE, BOB, bursts)
                time.sleep(HOLD)
        assert_silent(air, air.bob)
        assert_private(air, (ALICE, BOB))
        assert len(message_log(air)) == 2 and all(line.endswith(" delivered") for line in message_log(air)), message_log(air)


def test_dmr_message_held_no_text():
    """Between two formats, but not to be translated: a text in the called radio's own format, an unconfirmed one
    with a block lost, no text and a response go on as they came."""
    with Air("dmr_message_held_no_text") as air, formats("motorola", "standard"):
        text = motorola(ALICE, BOB, SMILE)
        for bursts in (standard(ALICE, BOB, SMILE), message(ALICE, BOB, 5)[:-2] + message(ALICE, BOB, 5)[-1:], message(ALICE, BOB, 5, preambles=16), response(ALICE, BOB, 0x08, 0)):
            air.bob.raw_rx = []
            air.alice.send_data(BOB, bursts)
            time.sleep(2 + 0.06 * len(bursts))
            assert_message(air.bob, ALICE, BOB, bursts)
        assert not air.alice.data_packets()
        # and one that is translated is behind them
        radio, bob = Radio(air.alice, BOB), Radio(air.bob, ALICE)
        air.bob.raw_rx = []
        radio.send(text)
        assert radio.wait()["response"] == 0x08 and radio.wait()["tms_ack"]
        confirm(bob, 5016)
        time.sleep(HOLD)
        assert_silent(air, air.alice, air.bob)
        assert_private(air, (ALICE, BOB))
        assert message_log(air)[-1].endswith(translated(STANDARD, CONFIRMED)), message_log(air)


def test_dmr_message_held_lost_block():
    """A block of a held text is lost: its radio is asked for it again, nothing goes out until it is whole."""
    with Air("dmr_message_held_lost_block") as air, formats("motorola", "standard"):
        radio, bob = Radio(air.alice, BOB), Radio(air.bob, ALICE)
        bursts = motorola(ALICE, BOB, SMILE)
        for lost in (18, len(bursts) - 1):
            radio.send(bursts[:lost] + bursts[lost + 1:])
            p = radio.wait()
            assert p and p["response"] == NACK_CRC, p
        assert not air.bob.data_packets() and not message_log(air)
        radio.send(bursts)
        assert radio.wait()["response"] == 0x08 and radio.wait()["tms_ack"]
        confirm(bob, 5016)
        time.sleep(HOLD)
        assert_silent(air, air.alice, air.bob)
        assert_private(air, (ALICE, BOB))
        assert_message_log(air, (ALICE, BOB, translated(STANDARD, CONFIRMED)))


def test_dmr_message_held_lost_end():
    """An unconfirmed message without its last block, and the next one at once: it goes on as it came, ahead
    of the text."""
    with Air("dmr_message_held_lost_end") as air, formats("motorola", "standard"):
        first = message(ALICE, BOB, 5)[:-1]
        air.alice.send_data(BOB, first + motorola(ALICE, BOB, SMILE, preambles=6))
        first = carried(first)
        assert [(p["dt"], p["burst"]) for p in air.bob.data_packets()][:len(first)] == first
        air.bob.raw_rx = air.bob.raw_rx[len(first):]
        confirm(Radio(air.bob, ALICE), 5016)
        time.sleep(HOLD)
        assert_private(air, (ALICE, BOB))
        assert_silent(air, air.alice, air.bob)
        log = message_log(air)
        assert len(log) == 2 and any(line.endswith("damaged, 4 blocks, delivered") for line in log), log
        assert any(line.endswith(translated(STANDARD, CONFIRMED)) for line in log), log


def test_dmr_message_behind_held():
    """A radio that has changed to the called one's format: that text is held and goes on as it came. The
    message right behind it is not held, and does not get into it."""
    with Air("dmr_message_behind_held") as air:
        key_up(air.bob, src=LENA)
        for hotspot, me, fmt in ((air.alice, KEN, motorola), (air.bob, LENA, standard)):
            hotspot.send_data(NOBODY, fmt(me, NOBODY, SMILE, preambles=3), src=me)
        time.sleep(HOLD)
        air.bob.raw_rx = []
        first, second = standard(KEN, LENA, SMILE, preambles=3), message(KEN, LENA, 5, preambles=1)
        air.alice.send_data(LENA, first + second, src=KEN)
        time.sleep(2.5)
        got = air.bob.data_packets()
        assert [(p["dt"], p["burst"]) for p in got] == carried(first) + carried(second)
        gaps = [b["t"] - a["t"] for a, b in zip(got, got[1:])]
        assert min(gaps) > 0.03, gaps
        time.sleep(HOLD)
        assert_private(air, (KEN, LENA, NOBODY))
        assert_silent(air, air.bob)


def test_dmr_message_after_call_channel_reused():
    """Alice's call to Bob has ended and its channel is in another call: her message still reaches him."""
    dave = Air.hotspot(DAVE)
    with Air("dmr_message_after_call_channel_reused", dave) as air, RELOAD.ini_changed("[Private]\nReplyTimeout = 0\n"):
        call(air.alice, BOB, speech(1))
        time.sleep(0.5)
        c = background(call, air.carol, DAVE, speech(4))
        air.on_air(dave, 0.3)
        sent = message(ALICE, BOB)
        air.alice.send_data(BOB, sent)
        c.join()
        air.quiet()
        used = [re.search(r"Private call (P\d+)", line).group(1) for line in air.private_log() if "started" in line]
        assert len(used) == 2 and used[0] == used[1], used
        assert [(p["dt"], p["burst"]) for p in air.bob.data_packets()] == carried(sent), message_log(air)
        assert_private(air, (ALICE, BOB, CAROL, DAVE), {air.bob: 1, dave: 1})


def test_dmr_message_held_two():
    """Two at once to one radio: the first has its slot, the other is refused as with a call there. The
    radio does not confirm the first: three tries."""
    with Air("dmr_message_held_two") as air, formats("motorola", "standard", f"Format{CAROL} = motorola\n"):
        first, second, bob = Radio(air.alice, BOB), Radio(air.carol, BOB), Radio(air.bob, ALICE)
        a = background(first.write, SMILE)
        time.sleep(0.3)
        second.write(SMILE)
        a.join()
        assert first.wait()["response"] == 0x08 and first.wait()["tms_ack"]
        tries = [bob.wait() for _ in range(3)]
        assert all(tries) and [(p["port"], p["text"]) for p in tries] == [(5016, SMILE)] * 3, tries
        time.sleep(7)
        assert not second.got() and len(bob.got()) == 3
        assert_silent(air, air.alice, air.bob)
        assert_private(air, (ALICE, BOB, CAROL))
        assert_message_log(air, (CAROL, BOB, " dropped: busy"), (ALICE, BOB, translated(STANDARD, UNCONFIRMED)))


def test_dmr_message_held_caller_gone():
    """The sender's hotspot leaves while its text is held: one line, nothing goes out, and the called
    radio's slot is free again."""
    with Air("dmr_message_held_caller_gone") as air, formats("motorola", "standard", f"Format{CAROL} = motorola\n"):
        bursts = motorola(ALICE, BOB, SMILE)
        air.alice.send_data(BOB, bursts[:-3])
        air.alice.disconnect()
        time.sleep(HANG + 1)
        assert not air.bob.data_packets()
        carol, bob = Radio(air.carol, BOB), Radio(air.bob, CAROL)
        carol.write(SMILE)
        assert carol.wait()["response"] == 0x08 and carol.wait()["tms_ack"]
        confirm(bob, 5016)
        time.sleep(HOLD)
        assert_private(air, (ALICE, BOB, CAROL))
        assert_message_log(air, (ALICE, BOB, " dropped: the caller's client is gone"), (CAROL, BOB, translated(STANDARD, CONFIRMED)))


def test_dmr_message_to_m17():
    """A text in the DMR standard reaches the M17 station, umlauts and all, and the radio gets the
    response it waits for, nothing else."""
    with Texts("dmr_message_to_m17") as t:
        radio = Radio(t.air.alice, GRACE)
        radio.ns = 5
        radio.write(SMILE, standard)
        sent = time.monotonic()
        p = radio.wait()
        assert p and (p["response"], p["ns"], p["sap"]) == (0x08, 5, 4), p
        assert_paced(p)
        assert p["begin"] - sent < 1.0
        assert not radio.wait(5)
        t.check([SMILE], to_m17(f"{len(SMILE)} characters, delivered"), but=[t.air.alice])


def test_dmr_message_to_m17_motorola():
    """Motorola's: also its own acknowledgement, 1.5 s after the response. A text that comes again, with
    the same or another number, is acknowledged again and delivered once, with a line for each."""
    with Texts("dmr_message_to_m17_motorola") as t:
        radio = Radio(t.air.alice, GRACE)
        for number in (99, 99, 100):
            radio.write(SMILE, number=number)
            p, ack = radio.wait(), radio.wait()
            assert p and p["response"] == 0x08 and p["ns"] == (radio.ns - 1) % 8, p
            assert ack and ack.get("tms_ack") and ack["number"] == number, ack
            # from the end on the air, 14 preambles of the hotspot later
            assert 1.5 <= ack["begin"] - p["end"] - 14 * 0.06 < 1.8, ack["begin"] - p["end"]
            assert_paced(p)
            assert_paced(ack)
            radio.respond(ack)
        radio.write("other", number=101)
        assert radio.wait() and radio.wait()
        time.sleep(HOLD)
        assert len(radio.got()) == 8
        t.check([SMILE, "other"], to_m17(f"{len(SMILE)} characters, delivered"), *[to_m17(f"{len(SMILE)} characters, {AGAIN}")] * 2, to_m17("5 characters, delivered"), but=[t.air.alice])


def test_dmr_message_to_m17_hytera():
    """Hytera's: its acknowledgement goes to the ports the text came from and to, and so does the answer
    from M17, in the same format."""
    with Texts("dmr_message_to_m17_hytera", parties=(FRANK, GRACE)) as t:
        radio = Radio(t.air.alice, GRACE, me=FRANK)
        radio.write(SMILE, hytera, number=0x12345678, ports=(4100, 4200))
        p, ack = radio.wait(), radio.wait()
        assert p and (p["response"], p["ns"]) == (0x08, 0), p
        assert ack and ack["hdap_ack"] and ack["number"] == 0x12345678 and (ack["sport"], ack["port"]) == (4200, 4100), ack
        assert 1.5 <= ack["begin"] - p["end"] - 14 * 0.06 < 1.8, ack["begin"] - p["end"]
        radio.respond(ack)
        time.sleep(1)
        sms(t.grace, CALLSIGNS[FRANK], "answer")
        p = radio.wait()
        assert p and p["text"] == "answer" and (p["sport"], p["port"]) == (4200, 4100), p
        radio.respond(p)
        time.sleep(1.5)
        radio.send(confirmed(FRANK, GRACE, udp(FRANK, GRACE, 4200, hdap(0xA2, FRANK, GRACE, p["number"], b"\0"), 4100, net=10), 1, preambles=3))
        assert radio.wait()["response"] == 0x08
        time.sleep(HOLD)
        t.check([SMILE], to_m17(f"{len(SMILE)} characters, delivered", FRANK), to_dmr(CONFIRMED, FRANK, 6), but=[t.air.alice], sender=FRANK)


def test_dmr_message_to_m17_repeated_at_once():
    """It comes again ahead of urfd's own acknowledgement: that line names both sides as well."""
    with Texts("dmr_message_to_m17_repeated_at_once") as t:
        radio = Radio(t.air.alice, GRACE)
        radio.write(SMILE, number=5)
        assert radio.wait()["response"] == 0x08
        radio.write(SMILE, number=5, preambles=3)
        assert radio.wait()["response"] == 0x08 and radio.wait()["tms_ack"]
        time.sleep(HOLD)
        # it is not looked up again: named as the radio dialled it
        again = to_m17(f"{len(SMILE)} characters, {AGAIN}").replace(DL1GGG, f"{DL1GGG} ({GRACE})")
        t.check([SMILE], to_m17(f"{len(SMILE)} characters, delivered"), again, but=[t.air.alice])


def test_dmr_message_to_m17_lost_block():
    """A block is lost, once in the middle and once at the end: nothing is delivered and the radio is asked
    for the packet again. Then it is; one line for all."""
    with Texts("dmr_message_to_m17_lost_block") as t:
        radio = Radio(t.air.alice, GRACE)
        bursts = motorola(ALICE, GRACE, SMILE)
        for lost in (18, len(bursts) - 1):
            radio.send(bursts[:lost] + bursts[lost + 1:])
            p = radio.wait()
            assert p and p["response"] == NACK_CRC, p
        assert not got_packets(t.air) and not message_log(t.air)
        radio.send(bursts)
        assert radio.wait()["response"] == 0x08 and radio.wait()["tms_ack"]
        t.check([SMILE], to_m17(f"{len(SMILE)} characters, delivered"), but=[t.air.alice])


def test_dmr_message_to_m17_damaged():
    """The radio gives it up: one line once it does not come again. A damaged header behind its
    preambles is no message of its own."""
    with Texts("dmr_message_to_m17_damaged") as t:
        radio = Radio(t.air.alice, GRACE)
        bursts = motorola(ALICE, GRACE, SMILE)
        radio.send(bursts[:18] + bursts[19:])
        assert radio.wait()["response"] == NACK_CRC
        zeros = (6, data_burst(bytes(12), 1, 6, SYNC_MS_DATA))
        radio.send(bursts[:16] + [zeros] + bursts[17:])
        time.sleep(3)
        assert not message_log(t.air) and len(radio.got()) == 1
        time.sleep(6)
        t.check([], to_m17("dropped: damaged"), but=[t.air.alice])


def test_dmr_message_to_m17_unknown_format():
    """What is no text urfd reads: a line with what it was, not its bytes. No acknowledgement, and not
    for encrypted data either."""
    with Texts("dmr_message_to_m17_unknown_format") as t:
        radio = Radio(t.air.alice, GRACE)
        for ns in (0, 1):
            radio.send(confirmed(ALICE, GRACE, udp(ALICE, GRACE, 4005, tms(SMILE, 1)), ns))
        time.sleep(9)
        radio.send(confirmed(ALICE, GRACE, udp(ALICE, GRACE, 4007, tms(SMILE, 1)), 2, sap=9))
        time.sleep(HOLD)
        assert not radio.got()
        t.check([], to_m17("registration, dropped: unknown format (SAP 4, DPF 3, port 4005)"), to_m17("dropped: encrypted"))


def test_dmr_message_to_m17_split():
    """Longer than an M17 packet takes: in several."""
    with Texts("dmr_message_to_m17_split") as t:
        radio = Radio(t.air.alice, GRACE)
        text = TEXT + " \u00fc" * 300
        radio.write(text, standard)
        assert radio.wait()["response"] == 0x08
        packets = [p for _, p in t.grace.packets]
        parts = [p[35:-3].decode() for p in packets]
        assert len(parts) > 1 and "".join(parts) == text and max(map(len, packets)) <= 859
        t.check(parts, to_m17(f"{len(text)} characters, delivered"), but=[t.air.alice])


def test_dmr_message_to_m17_gone():
    """The M17 station has left: a line, no acknowledgement."""
    with Texts("dmr_message_to_m17_gone") as t:
        radio = Radio(t.air.alice, GRACE)
        t.grace.disconnect()
        radio.write(SMILE)
        time.sleep(HOLD)
        assert not radio.got()
        assert [line.split(", ")[-1].split(" ", 2)[-1] for line in message_log(t.air)][0].endswith("dropped: not reachable")
        assert len(message_log(t.air)) == 1
        assert_private(t.air, (ALICE, GRACE))


def test_m17_message_to_dmr():
    """A text to a radio, in Motorola's format as MessageFormat has it: once, confirmed by the radio's
    response; its own acknowledgement gets a response. The radio's answer goes back to M17."""
    with Texts("m17_message_to_dmr") as t:
        radio = Radio(t.air.bob, GRACE)
        key_up(t.air.carol, src=GRACE)        # Grace's radio, at Carol's hotspot
        time.sleep(0.2)
        sms(t.grace, DL1BBB, SMILE)
        p = radio.wait()
        assert p and p["text"] == SMILE and p["port"] == 4007, p
        assert_paced(p)
        assert not message_log(t.air)
        radio.respond(p)
        time.sleep(0.3)
        assert len(message_log(t.air)) == 1
        time.sleep(1.2)
        radio.ack_text(p)
        ack = radio.wait()
        assert ack and ack["response"] == 0x08 and ack["ns"] == 0, ack
        assert_paced(ack)
        radio.write("answer", number=7)
        assert radio.wait()["response"] == 0x08 and radio.wait()["number"] == 7
        time.sleep(6)
        assert len(radio.got()) == 4
        t.check(["answer"], to_dmr(CONFIRMED, n=len(SMILE)), to_m17("6 characters, delivered", BOB), but=[t.air.bob], sender=BOB)


def test_m17_message_to_dmr_format_follows_radio():
    """In the format the radio wrote in last, one that wrote none (Ivan's) in MessageFormat, also after a reload."""
    with Texts("m17_message_to_dmr_format_follows_radio") as t:
        alice, ivan = Radio(t.air.alice, GRACE), Radio(t.air.carol, GRACE, me=IVAN)
        key_up(t.air.carol, src=IVAN)
        for fmt, port in ((motorola, 4007), (standard, 5016), (motorola, 4007)):
            alice.write(f"in {port} {time.monotonic()}", fmt)
            assert alice.wait()["response"] == 0x08
            if fmt == motorola:
                assert alice.wait()["tms_ack"]
            sms(t.grace, DL1AAA, SMILE)
            p = alice.wait()
            assert p and (p["port"], p["text"]) == (port, SMILE), p
            alice.respond(p)
            time.sleep(1.0)
            if fmt == motorola:
                alice.ack_text(p)
                assert alice.wait()["response"] == 0x08
        for value, port in (("Standard", 5016), ("MOTOROLA", 4007)):
            with RELOAD.ini_changed(f"[Private]\nMessageFormat = {value}\n"):
                sms(t.grace, CALLSIGNS[IVAN], SMILE)
                p = ivan.wait()
                assert p and (p["port"], p["text"]) == (port, SMILE), p
                ivan.respond(p)
                time.sleep(1.0)
        log = message_log(t.air)
        assert len([line for line in log if line.endswith(CONFIRMED)]) == 5 and len(log) == 8, log
        assert_silent(t.air, t.air.alice, t.air.carol)
        assert_private(t.air, (ALICE, IVAN, GRACE))


def test_m17_message_to_dmr_busy():
    """The radio's slot has a call, or another station's text: dropped with a line, what is there is whole."""
    with Texts("m17_message_to_dmr_busy") as t:
        c = background(call, t.air.carol, BOB, speech(2))
        t.air.on_air(t.air.bob, 0.5)
        sms(t.grace, DL1BBB)
        c.join()
        t.air.quiet(t.air.bob)
        assert not t.air.bob.data_packets()
        assert [line[line.index("Private message"):] for line in message_log(t.air)] == ["Private message " + to_dmr("dropped: busy")]
        time.sleep(HANG)
        # a text, and one of another station while the radio's response is waited for
        radio = Radio(t.air.bob, GRACE)
        sms(t.grace, DL1BBB)
        p = radio.wait()
        t.air.carol.send_data(BOB, message(CAROL, BOB))
        time.sleep(0.5)
        radio.respond(p)
        time.sleep(HOLD)
        ends = [line.split(f"({BOB})")[1].lstrip(",") for line in message_log(t.air)]
        assert ends == [f" {len(TEXT)} characters, dropped: busy", " dropped: busy", f" {len(TEXT)} characters, {CONFIRMED}"], ends
        assert len(radio.got()) == 1
        assert_call(t.air.heard(t.air.bob)[0], CAROL, BOB, len(encode_pcm(speech(2))))
        assert_private(t.air, (BOB, CAROL, GRACE), {t.air.bob: 1})


def test_m17_message_to_dmr_unconfirmed():
    """The radio does not answer: three packets with the same number, 5 s after each other, one line."""
    with Texts("m17_message_to_dmr_unconfirmed") as t:
        radio = Radio(t.air.bob, GRACE)
        sms(t.grace, DL1BBB)
        tries = [radio.wait() for _ in range(3)]
        assert all(tries) and [p["text"] for p in tries] == [TEXT] * 3 and len({p["number"] for p in tries}) == 1, tries
        assert [(p["ns"] - tries[0]["ns"]) % 8 for p in tries] == [0, 1, 2]
        for p, after in zip(tries, tries[1:]):
            assert_paced(after)
            assert 5.0 <= after["begin"] - p["end"] - 14 * 0.06 < 5.3, after["begin"] - p["end"]
        assert not message_log(t.air)
        assert not radio.wait(7)
        t.check([], to_dmr(UNCONFIRMED), but=[t.air.bob])


def test_m17_message_to_dmr_refused():
    """The radio answers that it cannot be delivered: no other try. That a block was damaged: another one."""
    with Texts("m17_message_to_dmr_refused") as t:
        radio = Radio(t.air.bob, GRACE)
        sms(t.grace, DL1BBB)
        radio.respond(radio.wait(), NACK_CRC)
        p = radio.wait()
        assert p and p["text"] == TEXT, p
        radio.respond(p, NACK_FINAL)
        assert not radio.wait(7)
        t.check([], to_dmr("dropped: the radio refused it"), but=[t.air.bob])


def test_m17_message_to_dmr_split():
    """Over 140 characters: in parts, one after another, and a second text behind them; a line for each."""
    with Texts("m17_message_to_dmr_split") as t:
        radio = Radio(t.air.bob, GRACE)
        text = f"{TEXT} \U0001f600 " * 15
        sms(t.grace, DL1BBB, text)
        sms(t.grace, DL1BBB)
        got, last = [], None
        while len("".join(got)) < len(text) + len(TEXT):
            p = radio.wait()
            assert p and len(p["text"].encode("utf-16-le")) <= 280, p
            assert_paced(p)
            # not into the radio's acknowledgement of the one before
            assert last is None or p["begin"] - last > 1.5
            got.append(p["text"])
            radio.respond(p)
            time.sleep(1.0)
            radio.ack_text(p)
            last = radio.wait()["end"]
        assert len(got) == 3 and "".join(got[:-1]) == text and got[-1] == TEXT, got
        t.check([], to_dmr(CONFIRMED, n=len(text)), to_dmr(CONFIRMED), but=[t.air.bob])


def test_m17_message_to_dmr_part_unconfirmed():
    """The second of three parts is not confirmed: the third does not go out, and the line says which it was."""
    with Texts("m17_message_to_dmr_part_unconfirmed") as t:
        radio = Radio(t.air.bob, GRACE)
        text = TEXT + "x" * 300
        sms(t.grace, DL1BBB, text)
        p = radio.wait()
        radio.respond(p)
        time.sleep(1.0)
        radio.ack_text(p)
        assert radio.wait()["response"] == 0x08
        tries = [radio.wait() for _ in range(3)]
        assert all(tries) and [q["text"] for q in tries] == [text[140:280]] * 3, tries
        assert not radio.wait(7)
        t.check([], to_dmr("part 2 of 3 " + UNCONFIRMED, n=len(text)), but=[t.air.bob])


def test_m17_message_to_dmr_waits():
    """A text that comes while the radio sends is not refused, it goes out after that: behind the radio's
    acknowledgement of the one before, and behind a text of the radio to the same station."""
    with Texts("m17_message_to_dmr_waits") as t:
        radio = Radio(t.air.bob, GRACE)
        key_up(t.air.carol, src=GRACE)
        time.sleep(0.2)

        def answered(p, text):
            assert p and p["text"] == text, p
            radio.respond(p)
            time.sleep(1.0)

        sms(t.grace, DL1BBB, "one")
        p = radio.wait()
        answered(p, "one")
        s = background(radio.ack_text, p)
        time.sleep(0.25)
        sms(t.grace, DL1BBB, "two")
        s.join()
        assert radio.wait()["response"] == 0x08
        p = radio.wait()
        answered(p, "two")
        radio.ack_text(p)
        assert radio.wait()["response"] == 0x08
        time.sleep(HOLD)
        s = background(radio.write, "answer", number=7)
        time.sleep(0.7)
        sms(t.grace, DL1BBB, "three")
        s.join()
        assert radio.wait()["response"] == 0x08 and radio.wait()["number"] == 7
        p = radio.wait()
        answered(p, "three")
        radio.ack_text(p)
        assert radio.wait()["response"] == 0x08
        t.check(["answer"], to_dmr(CONFIRMED, n=3), to_dmr(CONFIRMED, n=3), to_m17("6 characters, delivered", BOB),
                to_dmr(CONFIRMED, n=5), but=[t.air.bob], sender=BOB)


def test_m17_message_to_dmr_then_call():
    """A call of the same station does not go into its text, nor between two tries: busy. The text is whole,
    and when the radio has confirmed it the call goes through."""
    with Texts("m17_message_to_dmr_then_call") as t:
        radio = Radio(t.air.bob, GRACE)
        text = TEXT * 12
        sms(t.grace, DL1BBB, text)
        end = time.monotonic() + 5
        while not t.air.bob.data_packets() and time.monotonic() < end:
            time.sleep(0.01)
        m17_call(t.grace, DL1BBB, speech(0.4))
        p = radio.wait()
        assert p and p["text"] == text, p
        assert_paced(p)
        time.sleep(1)
        m17_call(t.grace, DL1BBB, speech(0.4))
        assert len(dropped(t.air, "busy")) == 2, t.air.private_log()
        p = radio.wait()
        assert p and p["text"] == text, p
        radio.respond(p)
        time.sleep(1.0)
        radio.ack_text(p)
        assert radio.wait()["response"] == 0x08
        time.sleep(HOLD)
        m17_call(t.grace, DL1BBB, speech(1))
        t.air.quiet(t.air.bob)
        assert [line[line.index("Private message"):] for line in message_log(t.air)] == ["Private message " + to_dmr(CONFIRMED, n=len(text))]
        assert_private(t.air, (BOB, GRACE), {t.air.bob: 1})
        assert_call(t.air.heard(t.air.bob)[0], GRACE, BOB)


def test_m17_message_to_dmr_damaged_ack():
    """The radio's own acknowledgement comes damaged and then whole, or a control block comes ahead of its
    response: nothing of it is a message, so there is no line."""
    with Texts("m17_message_to_dmr_damaged_ack") as t:
        radio = Radio(t.air.bob, GRACE)
        sms(t.grace, DL1BBB)
        p = radio.wait()
        radio.send([csbk(BOB, GRACE, 0x24)] + response(BOB, GRACE, 0x08, p["ns"], preambles=1))
        time.sleep(1.0)
        ack = confirmed(BOB, GRACE, udp(BOB, GRACE, 4007, tms_ack(p["number"])), 0, preambles=3)
        radio.send(ack[:4] + ack[5:])
        assert radio.wait()["response"] == NACK_CRC
        time.sleep(1.0)
        radio.send(ack)
        assert radio.wait()["response"] == 0x08
        time.sleep(9)
        t.check([], to_dmr(CONFIRMED), but=[t.air.bob])


def test_m17_message_to_dmr_cut():
    """The radio's hotspot leaves, or messages are switched off: the rest does not go out, one line."""
    with Texts("m17_message_to_dmr_cut") as t:
        radio = Radio(t.air.bob, GRACE)
        sms(t.grace, DL1BBB)
        assert radio.wait()
        with RELOAD.ini_changed("[Private]\nMessages = false\n"):
            assert not radio.wait(6)
        time.sleep(1.0)     # the reload that switches them on again
        sms(t.grace, DL1BBB, TEXT * 10)
        time.sleep(0.5)
        t.air.bob.send(b"RPTCL" + t.air.bob._id())
        time.sleep(HOLD)
        assert len(radio.got()) == 1 and 5 <= len(t.air.bob.data_packets()) < 25
        t.check([], to_dmr("dropped: messages were switched off"), to_dmr("dropped: the called station's client is gone", n=10 * len(TEXT)), but=[t.air.bob])


def test_m17_message_to_dmr_no_text():
    """Only texts go to a radio, no other packets."""
    with Texts("m17_message_to_dmr_no_text") as t:
        t.grace.send_packet(b"abcdefghij", ptype=0x07, dst=DL1BBB)
        time.sleep(HOLD)
        t.check([], to_dmr("", n=0).split(", ")[0] + ", type 7, 47 bytes, dropped: no text message, only those go to another protocol")


def test_dmr_message_control_block():
    """A manufacturer's control block (they disable a radio) goes nowhere: alone, after preambles,
    within a message or in a packet that calls it a block of one."""
    with Air("dmr_message_control_block") as air:
        control = csbk(ALICE, BOB, 0x24, fid=0x10)
        air.alice.send_data(BOB, [control] * 2)
        time.sleep(HOLD)
        assert_silent(air)
        ahead = message(ALICE, BOB)[:3]
        air.alice.send_data(BOB, ahead + [control] * 2)
        time.sleep(HOLD)
        assert_message(air.bob, ALICE, BOB, ahead)
        air.bob.raw_rx = []
        sent = message(ALICE, BOB)
        air.alice.send_data(BOB, sent[:5] + [control, (7, control[1]), (10, control[1])] + sent[5:])
        time.sleep(HOLD)
        assert_message(air.bob, ALICE, BOB, sent)
        # its own address is another station's
        air.bob.raw_rx = []
        air.alice.send_data(BOB, message(ALICE, CAROL))
        time.sleep(HOLD)
        assert_private(air, (ALICE, BOB))
        assert_silent(air)
        why = " dropped: a control block that is not carried"
        assert_message_log(air, (ALICE, BOB, why), (ALICE, BOB, why), (ALICE, BOB, ", data, 4 blocks, delivered"),
                           (ALICE, BOB, " dropped: addressed to another station"))


def test_dmr_message_encrypted():
    """A header with SAP 9 announces a second one, which says whether the data is encrypted: no block
    goes out without it (MMDVMHost never sends it on) or after one that is not known to be plain."""
    with Air("dmr_message_encrypted") as air:
        def second(*octets):
            return [control_burst(bytes(octets) + bytes(10 - len(octets)), 6)]
        announced = message(ALICE, BOB, sap=9)
        ahead, blocks = announced[:4], announced[4:]
        plain, privacy = second(0x1F, 0x10, 0x02), second(0x4F, 0x10, 0x11, 1, 0, 0, 1, 2, 3, 4)
        encrypted, delivered = " dropped: encrypted", ", data, 4 blocks, delivered"
        ends = []
        for sent, out, *end in (
                (announced, ahead, encrypted),
                (ahead + privacy + blocks, ahead, encrypted),
                (ahead + second(0x1F, 0x08) + blocks, ahead, " dropped: a second header of an unknown manufacturer"),
                (ahead + plain + blocks, ahead + plain + blocks, delivered),
                # the second header holds for its own packet alone
                (ahead + plain + blocks + ahead[3:] + blocks, ahead + plain + blocks + ahead[3:], encrypted),
                # a message right after a refused one
                (announced + message(ALICE, BOB), ahead + message(ALICE, BOB), encrypted, delivered)):
            air.bob.raw_rx = []
            air.alice.send_data(BOB, sent)
            time.sleep(HOLD)
            got = [(p["dt"], p["burst"]) for p in air.bob.data_packets()]
            assert got == carried(out), (end, [dt for dt, _ in got])
            ends += [(ALICE, BOB, e) for e in end]
        assert_private(air, (ALICE, BOB))
        assert_silent(air, air.bob)
        assert_message_log(air, *ends)


def test_dmr_message_damaged():
    """A header that cannot be read, or none at all: nothing goes out, one line each."""
    with Air("dmr_message_damaged") as air:
        zeros = [(dt, data_burst(bytes(12), 1, dt, SYNC_MS_DATA)) for dt in (6, 7)]
        air.alice.send_data(BOB, zeros)
        time.sleep(HOLD)
        air.alice.send_data(BOB, zeros[1:] * 3)
        time.sleep(HOLD)
        # what a hotspot makes of noise: no stations, no line
        air.alice.send_data(0, zeros[:1], src=0)
        time.sleep(HOLD)
        assert_private(air, (ALICE, BOB))
        assert_silent(air)
        assert_message_log(air, (ALICE, BOB, " dropped: damaged"), (ALICE, BOB, " dropped: its header did not come"))


def test_dmr_message_off():
    """Messages = false: one line a message, also for one that runs. Enable = false: as in 4.48.4, no line."""
    with Air("dmr_message_off") as air:
        first = message(ALICE, BOB, 100)
        t = background(air.alice.send_data, BOB, first)
        time.sleep(0.5)
        with RELOAD.ini_changed("[Private]\nMessages = false\n"):
            t.join()
            time.sleep(HOLD)
            got = [(p["dt"], p["burst"]) for p in air.bob.data_packets()]
            assert 5 <= len(got) < len(first) and got == carried(first)[:len(got)], len(got)
            air.bob.raw_rx = []
            air.alice.send_data(BOB, message(ALICE, BOB))
            time.sleep(HOLD)
        assert_message_log(air, (ALICE, BOB, " dropped: messages were switched off"), (ALICE, BOB, " dropped: messages are off"))
        with RELOAD.ini_changed("[Private]\nEnable = false\n"):
            air.alice.send_data(BOB, message(ALICE, BOB))
            time.sleep(HOLD)
        assert len(message_log(air)) == 2, air.private_log()
        assert_silent(air)
        assert_private(air, (ALICE, BOB))


# ------------------------------------------------------------------ the rest

def test_channel_reused():
    """Nine calls of two conversations: each target has its caller's only, and each conversation one channel."""
    dave = Air.hotspot(DAVE)
    with Air("channel_reused", dave) as air:
        calls = [(air.alice, ALICE, air.bob, BOB, speech(1.5)), (dave, DAVE, air.carol, CAROL, speech(1.5, "de_female"))]
        sent = {air.bob: [], air.carol: []}
        for i in range(9):
            tx, _, rx, to, pcm = calls[i % 2]
            sent[rx].append(len(call(tx, to, pcm)["sent_frames"]))
            time.sleep(0.3)
        air.quiet()
        assert_private(air, (ALICE, BOB, CAROL, DAVE), {air.bob: 5, air.carol: 4})
        for _, src, rx, dst, pcm in calls:
            for n, s in enumerate(air.heard(rx)):
                assert_call(s, src, dst, sent[rx][n])
                q = audio.quality(pcm, air.pcm(rx, n))
                assert q["env_corr"] > 0.8, (n, q)
        used = [re.search(r"Private call (P\d+)", line).group(1) for line in air.private_log() if "started" in line]
        assert len(used) == 9 and len(set(used[::2])) == len(set(used[1::2])) == 1 and used[0] != used[1], used


def test_link_commands_kept():
    """Private calls to 4001-4026 and 4000 link and unlink as ever, with voice after them too."""
    with Air("link_commands_kept") as air:
        def ts2():
            return [p.get("ts2", "") for p in air.admin.cmd("mmdvm_peer_list")["peers"] if p["callsign"].startswith("DL1AAA")]
        air.alice.link(4000, private=True)
        assert ts2() == [""]
        call(air.alice, 4001, speech(0.5))
        time.sleep(0.5)
        linked = ts2()
        air.alice.link(4000, private=True)
        assert linked == ["A"] and ts2() == [""], linked
        air.quiet()
        assert_private(air, (ALICE,))
        assert not air.private_log(), air.private_log()


# ------------------------------------------------------------------ M17

def m17_call(caller, to, pcm, **kw):
    """a stream of an M17 client to a callsign"""
    return caller.send_pcm(pcm, dst=to, **kw)


def assert_m17(client, stream, src, dst, frames=None):
    """a whole private call as an M17 client gets it"""
    assert (stream.src, stream.dst) == (src, dst), stream.meta
    assert stream.ended and stream.lost == 0 and client.bad_crc == 0, (stream.ended, stream.lost, client.bad_crc)
    if frames is not None:
        assert len(stream.frames) == frames, (len(stream.frames), frames)


def dropped(air, why):
    return [line for line in air.private_log() if "dropped: " + why in line]


def assert_level(air, listener, pcm, on_module, pesq):
    """what the listener got of a private call sounds as the same on module A (on_module sends it)"""
    private = audio.quality(pcm, air.pcm(listener), "private")
    time.sleep(HANG + 0.5)
    air.again()
    on_module()
    air.quiet(listener)
    module = audio.quality(pcm, air.pcm(listener), "module")
    with open(f"{OUT}/{air.test}_quality.json", "w") as f:
        json.dump({"private": private, "module": module}, f, indent=1)
    assert private["pesq"] >= pesq, (private, module)
    assert abs(private["level_deg"] - module["level_deg"]) <= 2.0, (private, module)


def test_m17_to_m17():
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_to_m17", grace, heidi) as air:
        pcm = speech(6)
        n = len(m17_call(grace, DL1HHH, pcm, gnss=(50.0, 8.0)))
        air.quiet(heidi)
        assert_private(air, (GRACE, HEIDI), {heidi: 1})
        s = air.heard(heidi)[0]
        assert_m17(heidi, s, DL1GGG, DL1HHH, n)
        assert abs(s.meta["gnss"][0] - 50.0) < 0.01, s.meta        # his radio gets it, no list does
        assert any(re.search(r"P\d M17 -> M17 from DL1GGG to DL1HHH started, through tcd, level only$", line) for line in air.private_log()), air.private_log()
        assert_coded(["M17 in"])
        assert_level(air, heidi, pcm, lambda: grace.send_pcm(pcm), floors.get("c2_3200"))


def test_m17_reply_within_hang():
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_reply_within_hang", grace, heidi) as air:
        n = len(m17_call(grace, DL1HHH, speech(2)))
        time.sleep(1.0)
        k = len(m17_call(heidi, DL1GGG, speech(1)))
        air.quiet(grace)
        assert_private(air, (GRACE, HEIDI), {heidi: 1, grace: 1})
        assert_m17(heidi, air.heard(heidi)[0], DL1GGG, DL1HHH, n)
        assert_m17(grace, air.heard(grace)[0], DL1HHH, DL1GGG, k)


def test_m17_suffix():
    """The exact callsign first, then the base; a module behind it does not matter."""
    portable, home, heidi = Air.station("DL1GGG-P"), Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_suffix", portable, home, heidi) as air:
        for to, rx in (("DL1GGG-P", portable), (DL1GGG, home)):
            m17_call(heidi, to, speech(1))
            air.quiet(rx)
            assert_private(air, (GRACE, HEIDI), {rx: 1})
            assert_m17(rx, air.heard(rx)[0], DL1HHH, to)
            air.again()
        m17_call(portable, DL1HHH + " D", speech(1))
        air.quiet(heidi)
        assert_private(air, (GRACE, HEIDI), {heidi: 1})
        assert_m17(heidi, air.heard(heidi)[0], "DL1GGG-P", DL1HHH)
    portable, heidi = Air.station("DL1GGG-P"), Air.station(DL1HHH)
    with Air("m17_suffix_base", portable, heidi) as air:
        m17_call(heidi, DL1GGG, speech(1))
        air.quiet(portable)
        assert_private(air, (GRACE, HEIDI), {portable: 1})
        assert_m17(portable, air.heard(portable)[0], DL1HHH, "DL1GGG-P")
        assert any("from DL1HHH to DL1GGG-P started" in line for line in air.private_log()), air.private_log()


def test_dmr_to_m17():
    grace = Air.station(DL1GGG)
    with Air("dmr_to_m17", grace) as air:
        pcm = speech(8)
        call(air.alice, GRACE, pcm)
        air.quiet(grace)
        assert_private(air, (ALICE, GRACE), {grace: 1})
        assert_m17(grace, air.heard(grace)[0], DL1AAA, DL1GGG)
        assert any(re.search(r"P\d MMDVM -> M17 from DL1AAA \(1234001\) to DL1GGG started, transcoded DMR to M17$", line) for line in air.private_log()), air.private_log()
        assert_coded(["DMR in", "M17 out"])
        assert_level(air, grace, pcm, lambda: air.alice.send_pcm(pcm), 2.0)


def test_m17_to_dmr():
    grace = Air.station(DL1GGG)
    with Air("m17_to_dmr", grace) as air:
        pcm = speech(8)
        m17_call(grace, DL1BBB, pcm)
        air.quiet(air.bob)
        assert_private(air, (GRACE, BOB), {air.bob: 1})
        s = air.heard(air.bob)[0]
        assert_call(s, GRACE, BOB)
        assert s.meta["talker_alias"] == "DL1GGG Grace" and s.meta["talker_alias_complete"], s.meta
        assert any(re.search(r"P\d M17 -> MMDVM from DL1GGG to DL1BBB \(1234002\) started, transcoded M17 to DMR$", line) for line in air.private_log()), air.private_log()
        assert_coded(["M17 in", "DMR out"])
        assert_level(air, air.bob, pcm, lambda: grace.send_pcm(pcm), 2.0)


def test_reply_to_m17_with_hotspot():
    """Alice calls from her M17 client: the answer goes there, not to her hotspot."""
    alice = Air.station(DL1AAA)
    with Air("reply_to_m17_with_hotspot", alice) as air:
        m17_call(alice, DL1BBB, speech(1))
        time.sleep(1.0)
        call(air.bob, ALICE, speech(1))
        air.quiet(alice)
        assert_private(air, (ALICE, BOB), {air.bob: 1, alice: 1})
        assert_m17(alice, air.heard(alice)[0], DL1BBB, DL1AAA)


def test_no_id():
    """Between DMR and M17 both need an ID and a callsign, [MMDVM] FallbackDmrId is none."""
    nobody, grace = Air.station("DL9ZZZ"), Air.station(DL1GGG)
    with Air("no_id", nobody, grace) as air:
        m17_call(nobody, DL1BBB, speech(1))
        call(air.alice, GRACE, speech(1), src=1239998)
        air.quiet()
        assert_private(air, ("DL9ZZZ", BOB, GRACE, 1239998))
        assert len(dropped(air, "the caller has no DMR ID")) == 1, air.private_log()
        assert len(dropped(air, "the caller's ID has no callsign")) == 1, air.private_log()


@pytest.mark.phase("blocked")
def test_blocked_protocols():
    grace = Air.station(DL1GGG)
    with Air("blocked_protocols", grace) as air:
        call(air.alice, GRACE, speech(1))
        m17_call(grace, DL1BBB, speech(1))
        n = len(call(air.alice, BOB, speech(1))["sent_frames"])
        air.quiet()
        assert_private(air, (ALICE, BOB, GRACE), {air.bob: 1})
        assert_call(air.heard(air.bob)[0], ALICE, BOB, n)
        assert len(dropped(air, "blocked")) == 2, air.private_log()


def test_m17_busy():
    """Grace hears her module, and after it its hang time."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_busy", grace, heidi) as air:
        listeners = [air.alice, air.bob, air.bob2, air.m17, grace, heidi]
        pcm = speech(5)
        t = background(air.carol.send_pcm, pcm)
        air.on_air(grace, 0.5)
        call(air.alice, GRACE, speech(1))
        m17_call(heidi, DL1GGG, speech(1))
        t.join()
        air.quiet(grace)
        m17_call(heidi, DL1GGG, speech(1))         # in the hang time
        air.quiet(grace)
        assert_private(air, (ALICE, GRACE, HEIDI), group=listeners)
        got, all_of_it = air.heard(grace), air.heard(air.m17)
        assert len(got) == 1 and got[0].ended and got[0].lost == 0, air.caps[grace].summary()
        assert got[0].frames == all_of_it[0].frames and len(got[0].frames) >= 240
        assert len(dropped(air, "busy")) == 3, air.private_log()
        time.sleep(HANG)
        air.again()
        m17_call(heidi, DL1GGG, speech(1))
        air.quiet(grace)
        assert_private(air, (ALICE, GRACE, HEIDI), {grace: 1}, group=listeners)


def test_m17_partner_talks_over():
    """Heidi keys up while Grace talks to her: Grace does not hear her, Heidi hears Grace to the end."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_partner_talks_over", grace, heidi) as air:
        t = background(m17_call, grace, DL1HHH, speech(4))
        air.on_air(heidi, 0.5)
        m17_call(heidi, DL1GGG, speech(1))
        t.join()
        air.quiet(heidi)
        assert_private(air, (GRACE, HEIDI), {heidi: 1})
        assert len(dropped(air, "busy")) == 1, air.private_log()


def test_m17_bad_source():
    """A call or message to a station from a source that is no callsign is refused."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_bad_source", grace, heidi) as air:
        grace.send_frames(audio.encode("c2_3200", speech(1)), dst=DL1HHH, src="BADSRC")
        grace.send_packet(TEXT.encode() + b"\0", dst=DL1HHH, src="BADSRC")
        air.quiet()
        assert_private(air, ("BADSRC", HEIDI))
        log = air.private_log()
        assert len(log) == 2 and len(dropped(air, "the caller's name is no callsign")) == 2, log
        assert "Private call M17 -> ? from BADSRC to DL1HHH dropped" in log[0], log


def test_m17_refused_streams():
    """Encrypted, without voice, or only its end: one line each."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_refused_streams", grace, heidi) as air:
        for sid, typ, fns in ((0x101, 0x0005 | 1 << 3, range(5)), (0x102, 0x0003, range(5)), (0x103, 0x0005, [0x8009])):
            for fn in fns:
                grace.send(grace.build_frame(sid, fn, bytes(16), dst=DL1HHH, typ=typ, eos=fn > 0x7FFF))
                time.sleep(0.04)
        air.quiet()
        assert_private(air, (GRACE, HEIDI))
        log = air.private_log()
        assert len(log) == 3, log
        for why in ("encrypted", "no Codec2 voice", "only its end came"):
            assert len(dropped(air, why)) == 1, (why, log)


def test_m17_not_linked():
    """A call and a message of a client that is not linked: one line an hour."""
    heidi = Air.station(DL1HHH)
    with Air("m17_not_linked", heidi) as air:
        stray = Air.station(DL1GGG)
        stray.start()
        try:
            m17_call(stray, DL1HHH, speech(0.5))
            for _ in range(2):
                sms(stray, DL1HHH)
        finally:
            stray.stop()
        air.quiet()
        assert_private(air, (GRACE, HEIDI))
        assert len(air.private_log()) == 1 and dropped(air, "its client is not linked"), air.private_log()


def test_m17_parrot_notes_station():
    """A packet to PARROT notes the station like any accepted packet: it is reachable by that name."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_parrot_notes_station", grace, heidi) as air:
        grace.send_packet(b"test\0", dst="PARROT", src="DL1PPP")
        time.sleep(0.5)
        n = len(m17_call(heidi, "DL1PPP", speech(1)))
        air.quiet(grace)
        assert_private(air, ("DL1PPP", HEIDI), {grace: 1})
        assert_m17(grace, air.heard(grace)[0], DL1HHH, "DL1PPP", n)


def test_m17_group_kept_off():
    """Neither of the two gets their module during the private call and its hang time."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_group_kept_off", grace, heidi) as air:
        others = [air.alice, air.bob, air.bob2, air.m17]
        t = background(m17_call, grace, DL1HHH, speech(7))
        air.on_air(heidi)
        air.carol.send_pcm(speech(1, "de_female"))
        t.join()
        air.quiet(heidi)
        air.carol.send_pcm(speech(1, "de_female"))      # in the hang time
        air.quiet(air.m17)
        assert_private(air, (GRACE, HEIDI), {heidi: 1}, group=others)
        assert len(air.heard(air.m17)) == 2
        time.sleep(HANG + 1)
        air.again()
        air.carol.send_pcm(speech(1, "de_female"))
        air.quiet(air.m17)
        assert_private(air, (GRACE, HEIDI), group=others + [grace, heidi])
        assert [len(air.heard(c)) for c in (grace, heidi)] == [1, 1]


def test_m17_own_key_up_wins():
    """Grace talks on her module while a private call comes in: that ends for her."""
    grace = Air.station(DL1GGG)
    with Air("m17_own_key_up_wins", grace) as air:
        frames = audio.encode("c2_3200", speech(2, "de_female"))
        t = background(call, air.alice, GRACE, speech(6))
        air.on_air(grace, 1.5)
        grace.send_frames(frames)
        t.join()
        air.quiet()
        assert_private(air, (ALICE, GRACE), {grace: 1}, group=[air.bob, air.carol, air.bob2, air.m17], talked=[GRACE])
        assert 60 <= len(air.heard(grace)[0].frames) <= 110, air.caps[grace].summary()
        assert len([line for line in air.private_log() if "goes on without the called station, it talks itself" in line]) == 1, air.private_log()
        assert [s.src for s in air.heard(air.m17)] == [DL1GGG]


# also names no M17 client may link with, or only a listen-only one
@pytest.mark.parametrize("to", ["DL9ZZZ", "DL100ABC", "DL100A-P", "SWL1234"])
def test_m17_unknown_callsign(to):
    grace = Air.station(DL1GGG)
    with Air("m17_unknown_callsign_" + to, grace) as air:
        m17_call(grace, to, speech(2))
        air.quiet()
        assert_private(air, (GRACE, to))
        assert len(air.private_log()) == 1 and dropped(air, "not reachable"), air.private_log()


@pytest.mark.parametrize("dst", ["@ALL", "URF001 A", "XLX363 C", "XRF001 B", "DCS001 C", "REF001C", "M17-M17 C", "M17-123",
                                 "CQCQCQ", "ECHO"])
def test_m17_public_destinations(dst):
    """No station: on the module, or the echo, as without private calls."""
    grace = Air.station(DL1GGG)
    with Air("m17_public_" + dst.strip("@").replace(" ", "_"), grace) as air:
        m17_call(grace, dst, speech(2))
        if dst == "ECHO":
            air.on_air(grace)
            air.quiet(grace)
            assert air.heard(grace)[-1].src.startswith("ECHO"), air.caps[grace].summary()
            assert not air.heard(air.m17)
        else:
            air.quiet(air.m17)
            got = air.heard(air.m17)
            assert [(s.src, s.dst, s.ended) for s in got] == [(DL1GGG, "@ALL", True)], air.caps[air.m17].summary()
            assert not air.heard(grace)
        assert not air.private_log(), air.private_log()
        assert [e for e in last_heard_list(HOST) if DL1GGG in json.dumps(e)]


def test_m17_module_after_private():
    grace = Air.station(DL1GGG)
    with Air("m17_module_after_private", grace) as air:
        m17_call(grace, "DL9ZZZ", speech(1))
        time.sleep(2.0)
        n = len(grace.send_pcm(speech(1)))
        air.quiet(air.m17)
        assert_private(air, (GRACE, "DL9ZZZ"), group=[air.alice, air.bob, air.carol, air.bob2, air.m17], talked=[GRACE])
        assert [len(s.frames) for s in air.heard(air.m17)] == [n]


def test_m17_lost_end():
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_lost_end", grace, heidi) as air:
        m17_call(grace, DL1HHH, speech(1), end=False)
        air.quiet(heidi)
        assert_private(air, (GRACE, HEIDI), {heidi: 1})
        assert_m17(heidi, air.heard(heidi)[0], DL1GGG, DL1HHH)


def test_m17_listen_only():
    """A listen-only client is called as any other, but does not call."""
    grace = Air.station(DL1GGG)
    with Air("m17_listen_only", grace) as air:
        m17_call(grace, DL1MMM, speech(1))
        air.quiet(air.m17)
        m17_call(air.m17, DL1GGG, speech(1))
        air.quiet()
        assert_private(air, (GRACE, MIKE), {air.m17: 1})
        assert_m17(air.m17, air.heard(air.m17)[0], DL1GGG, DL1MMM)
        assert len(dropped(air, "a listen-only client")) == 1, air.private_log()


def test_m17_listen_only_name():
    """A listen-only client under a name only those may have."""
    grace, swl = Air.station(DL1GGG), Air.station("SWL1234", listen=True)
    with Air("m17_listen_only_name", grace, swl) as air:
        n = len(m17_call(grace, "SWL1234", speech(1)))
        air.quiet(swl)
        assert_private(air, (GRACE, "SWL1234"), {swl: 1})
        assert_m17(swl, air.heard(swl)[0], DL1GGG, "SWL1234", n)


def test_m17_long_callsign():
    """Eight characters: urfd keeps seven of them, so it must not reach the station of those."""
    grace, other = Air.station(DL1GGG), Air.station("DL100AB", listen=True)
    with Air("m17_long_callsign", grace, other) as air:
        m17_call(grace, "DL100ABC", speech(1))
        air.quiet()
        assert_private(air, (GRACE, "DL100AB"))
        assert len(dropped(air, "not reachable")) == 1 and "from DL1GGG to DL100ABC dropped" in air.private_log()[0], air.private_log()


@pytest.mark.parametrize("how", ["relink", "unlink"])
def test_m17_caller_goes(how):
    """The caller's client links to another module or unlinks while it talks: the old one is gone
    at once, Heidi's call ends properly and its rest is on no module."""
    grace, heidi, listener = Air.station(DL1GGG), Air.station(DL1HHH), Air.station("DL1LLL", "M", listen=True)
    with Air("m17_caller_goes_" + how, grace, heidi, listener) as air:
        t = background(m17_call, grace, DL1HHH, speech(5))
        air.on_air(heidi, 1.0)
        address = encode_callsign(DL1GGG)
        grace.send(b"CONN" + address + b"M" if how == "relink" else b"DISC" + address)
        t.join()
        air.quiet()
        assert_private(air, (GRACE, HEIDI), {heidi: 1})
        s = air.heard(heidi)[0]
        assert_m17(heidi, s, DL1GGG, DL1HHH)
        assert len(s.frames) < 130, len(s.frames)
        clients = [line for line in air.log() if DL1GGG in line and re.search("New client|removed", line)]
        assert len(cut(air, "the caller's client is gone")) == 1, air.private_log()
        assert len(clients) == (2 if how == "relink" else 1) and "removed" in clients[0], clients


def test_m17_target_gone():
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_target_gone", grace, heidi) as air:
        t = background(m17_call, grace, DL1HHH, speech(4))
        air.on_air(heidi, 0.5)
        air.heard(heidi)
        heidi.disconnect()
        # the call is cut at once, not run on to the gone client until Grace stops
        end = time.monotonic() + 1.5
        while time.monotonic() < end and not [line for line in air.private_log() if "ended" in line]:
            time.sleep(0.1)
        assert t.is_alive() and [line for line in air.private_log() if "ended" in line], air.private_log()
        t.join()
        air.quiet(*[c for c in air.clients() if c is not heidi])
        assert_private(air, (GRACE, HEIDI), {heidi: 1})


def test_m17_switched_off_in_call():
    """[Private] off by a reload: the rest of the call goes nowhere; a stream after that is on the
    module whatever its destination, as without the feature."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_switched_off_in_call", grace, heidi) as air:
        t = background(m17_call, grace, DL1HHH, speech(6))
        air.on_air(heidi, 1.0)
        with RELOAD.ini_changed("[Private]\nEnable = false\n"):
            t.join()
            air.quiet()
            assert_private(air, (GRACE, HEIDI), {heidi: 1})
            assert_m17(heidi, air.heard(heidi)[0], DL1GGG, DL1HHH)
            assert len(air.heard(heidi)[0].frames) < 200
            time.sleep(HANG)
            air.again()
            m17_call(grace, DL1HHH, speech(1))
            air.quiet(heidi)
            assert [(s.src, s.dst) for c in (heidi, air.m17) for s in air.heard(c)] == [(DL1GGG, "@ALL")] * 2


# ------------------------------------------------------------------ M17 text messages

def sms(sender, to, text=TEXT):
    """a text message of an M17 client, as it goes out on the air"""
    return sender.send_packet(text.encode() + b"\0", dst=to)


def message_log(air):
    """what the log says of private messages: never their text (assert_private)"""
    return [line for line in air.private_log() if "essage" in line]


def got_packets(air):
    """who got a message: {client: [packets]} of the M17 clients"""
    return {c: [p for _, p in c.packets] for c in air.m17s if c.packets}


def test_m17_message():
    """A message to a station goes to that station alone, unchanged; no list or event has it, the log has no text."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_message", grace, heidi) as air:
        for c in air.m17s:
            c.packets.clear()
        sent = sms(grace, DL1HHH)
        time.sleep(1.0)
        sms(air.m17, DL1GGG)            # a listen-only client sends none
        time.sleep(0.5)
        assert got_packets(air) == {heidi: [sent]}
        grace.send_packet(b"abcdefghij", ptype=0x07, dst=DL1HHH)
        time.sleep(0.5)
        assert_private(air, (GRACE, HEIDI, MIKE))
        log = message_log(air)
        assert [line[line.index("Private"):] for line in log] == [
            "Private message M17 -> M17 from DL1GGG to DL1HHH, 11 characters, delivered",
            "Private message M17 -> ? from DL1MMM to DL1GGG, 11 characters, dropped: a listen-only client",
            "Private message M17 -> M17 from DL1GGG to DL1HHH, type 7, 47 bytes, delivered"], log
        assert not [e for e in last_heard_list(HOST) if DL1GGG in json.dumps(e)]


def test_m17_message_reply():
    """The answer goes back, both ways, like a call."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_message_reply", grace, heidi) as air:
        for c in air.m17s:
            c.packets.clear()
        first = sms(grace, DL1HHH)
        second = sms(heidi, DL1GGG, "answer")
        time.sleep(1.0)
        assert got_packets(air) == {heidi: [first], grace: [second]}
        assert_private(air, (GRACE, HEIDI))


def test_m17_message_unknown():
    grace = Air.station(DL1GGG)
    with Air("m17_message_unknown", grace) as air:
        for c in air.m17s:
            c.packets.clear()
        sms(grace, "DL9ZZZ")
        time.sleep(1.0)
        assert not got_packets(air)
        assert_private(air, (GRACE, "DL9ZZZ"))
        assert len([line for line in message_log(air) if "dropped: not reachable" in line]) == 1, air.private_log()


def test_m17_message_long_callsign():
    """Eight characters: not the station of their first seven."""
    grace, other = Air.station(DL1GGG), Air.station("DL100AB", listen=True)
    with Air("m17_message_long_callsign", grace, other) as air:
        for c in air.m17s:
            c.packets.clear()
        sms(grace, "DL100ABC")
        time.sleep(1.0)
        assert not got_packets(air)
        assert_private(air, (GRACE, "DL100AB"))
        assert len([line for line in message_log(air) if "dropped: not reachable" in line]) == 1, air.private_log()


def test_m17_message_all():
    """To @ALL as before: the module, not the sender; the log has the text."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_message_all", grace, heidi) as air:
        for c in air.m17s:
            c.packets.clear()
        sent = sms(grace, "@ALL")
        time.sleep(1.0)
        assert got_packets(air) == {heidi: [sent], air.m17: [sent]}
        assert len([line for line in air.log() if f'M17 packet mode data (type 5) on module A from DL1GGG: "{TEXT}"' in line]) == 1, air.log()
        assert not message_log(air), air.private_log()


def test_m17_message_off():
    """[Private] Messages = false: a message to a station is dropped, one to @ALL is not."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_message_off", grace, heidi) as air, RELOAD.ini_changed("[Private]\nMessages = false\n"):
        for c in air.m17s:
            c.packets.clear()
        sms(grace, DL1HHH)
        time.sleep(1.0)
        assert not got_packets(air)
        assert_private(air, (GRACE, HEIDI))
        assert len([line for line in message_log(air) if "dropped: messages are off" in line]) == 1, air.private_log()
        sent = sms(grace, "@ALL")
        time.sleep(1.0)
        assert got_packets(air) == {heidi: [sent], air.m17: [sent]}


def test_m17_message_disabled():
    """[Private] Enable = false: as in 4.48.4, a packet to a station goes to the module."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_message_disabled", grace, heidi) as air, RELOAD.ini_changed("[Private]\nEnable = false\n"):
        for c in air.m17s:
            c.packets.clear()
        sent = sms(grace, DL1HHH)
        time.sleep(1.0)
        assert got_packets(air) == {heidi: [sent], air.m17: [sent]}
        assert not message_log(air), air.private_log()


def test_m17_message_damaged():
    """A message with a wrong CRC or size goes nowhere. One line each time with what is wrong; what
    came is dumped only when it was surely for @ALL."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("m17_message_damaged", grace, heidi) as air:
        def flip(pkt, i):
            return pkt[:i] + bytes([pkt[i] ^ 0xFF]) + pkt[i + 1:]
        good = sms(grace, DL1HHH)
        toall = sms(grace, "@ALL")
        time.sleep(0.5)
        for c in air.m17s:
            c.packets.clear()
        payload, setup = good[-2:].hex().upper(), good[32:34].hex().upper()
        wrong = f"{good[-2] ^ 0xFF:02X}{good[-1]:02X}"
        for pkt in (flip(good, len(good) - 2), flip(good, len(good) - 2), flip(good, 32), good[:34] + good[34:36],
                    good + bytes(859 - len(good) + 1), flip(toall, 32)):
            grace.send(pkt)
            time.sleep(0.05)
        time.sleep(1.0)
        lines = [line.split(" refused: ")[1] for line in air.log() if "M17 message from " in line]
        who = f"DL1GGG to DL1HHH, type 5, {len(good)} bytes, "
        assert lines == [who + f"payload CRC {wrong}, expected {payload}"] * 2 + [
            who + f"link setup CRC {good[32] ^ 0xFF:02X}{good[33]:02X}, expected {setup}",
            "DL1GGG to DL1HHH, type 5, 36 bytes, wrong size (37 to 859)",
            "DL1GGG to DL1HHH, type 5, 860 bytes, wrong size (37 to 859)",
            f"DL1GGG to @ALL, type 5, {len(toall)} bytes, link setup CRC {toall[32] ^ 0xFF:02X}{toall[33]:02X}, expected {toall[32:34].hex().upper()}"], lines
        log = air.log()
        assert not got_packets(air) and not [line for line in log if "nknown M17 packet" in line], log
        # the text of the good one to @ALL alone
        assert len([line for line in log if TEXT in line]) == 1, log
        # surely to @ALL: the line, and what came
        n = len(log)
        grace.send(flip(toall, len(toall) - 2))
        time.sleep(1.0)
        more = air.log()[n:]
        assert "DL1GGG to @ALL" in more[0] and "payload CRC" in more[0] and len(more) > 1, more
        assert TEXT[:8] in "".join(more[1:]).replace(" ", ""), more
        # the dump once an hour, the line every time
        n += len(more)
        grace.send(flip(toall, len(toall) - 2))
        time.sleep(1.0)
        more = air.log()[n:]
        assert len(more) == 1 and "DL1GGG to @ALL" in more[0] and "payload CRC" in more[0], more


# ------------------------------------------------------------------ the transcoder

def tcd_stats(port=8080):
    """a tcd's monitor (tcd-a's, the standby one's on 8090)"""
    with urllib.request.urlopen(f"http://{HOST}:{port}/api/stats", timeout=5) as r:
        return json.loads(r.read().decode())


def wait_channels(n, timeout=15.0, port=8080):
    """waits until a tcd has n private channels; the seconds it took"""
    t0 = time.monotonic()
    got = None
    while time.monotonic() - t0 < timeout:
        try:
            got = [m for m in tcd_stats(port)["modules"] if re.search(r"(^|/)P\d+$", m)]
        except OSError:
            got = None      # not started yet
        if got is not None and len(got) == n:
            return time.monotonic() - t0
        time.sleep(0.2)
    raise AssertionError(f"{n} private channels expected, tcd has {got}")


def wait_log(air, pattern, n=1, timeout=10.0):
    """waits for n lines of urfd-a's log since the test began"""
    end = time.monotonic() + timeout
    while True:
        lines = [line for line in air.log() if re.search(pattern, line)]
        if len(lines) >= n:
            return lines
        assert time.monotonic() < end, (pattern, n, lines)
        time.sleep(0.2)


@contextlib.contextmanager
def without_tcd(away="stop", back="start"):
    """tcd-a stopped or frozen meanwhile, and back with its private channels after"""
    RELOAD.ask(away + " tcd-a-1")
    try:
        yield
    finally:
        RELOAD.ask(back + " tcd-a-1")
        wait_channels(8, 30)


def assert_direct(air, caller, src, listener, dst):
    """a DMR call that passes without a transcoder: bit for bit"""
    seen = len(air.private_log())
    sent = call(caller, dst, speech(1))["sent_frames"]
    air.quiet(listener)
    s = air.heard(listener)[-1]
    assert_call(s, src, dst, len(sent))
    assert s.frames == sent
    assert [line for line in air.private_log()[seen:] if "started, without transcoder" in line], air.private_log()


def assert_transcoded(air, caller, listener):
    """a call from a hotspot to an M17 client, which only a tcd makes possible"""
    seen = len(air.private_log())
    to = next(i for i, cs in CALLSIGNS.items() if cs == listener.callsign)
    pcm = speech(2)
    call(caller, to, pcm)
    air.quiet(listener)
    assert [line for line in air.private_log()[seen:] if re.search("MMDVM -> M17 from .* started, transcoded DMR to M17$", line)], air.private_log()
    s = air.heard(listener)[-1]
    assert_m17(listener, s, CALLSIGNS[caller.dmrid], listener.callsign)
    q = audio.quality(pcm, air.pcm(listener, -1))
    assert q["env_corr"] > 0.8, q


@pytest.mark.phase("notcd")
def test_without_tcd():
    """The same codec on both sides passes as it is, between DMR and M17 there is no call."""
    grace, heidi = Air.station(DL1GGG), Air.station(DL1HHH)
    with Air("without_tcd", grace, heidi) as air:
        assert_direct(air, air.alice, ALICE, air.bob, BOB)
        frames = m17_call(grace, DL1HHH, speech(2))
        air.quiet(heidi)
        assert_m17(heidi, air.heard(heidi)[0], DL1GGG, DL1HHH)
        assert air.heard(heidi)[0].frames == frames
        call(air.carol, GRACE, speech(1))
        m17_call(grace, CALLSIGNS[CAROL], speech(1))
        air.quiet()
        assert_private(air, (ALICE, BOB, CAROL, GRACE, HEIDI), {air.bob: 1, heidi: 1})
        assert len(dropped(air, "no transcoder channel free")) == 2, air.private_log()


def test_tcd_lost_in_call():
    with Air("tcd_lost_in_call") as air:
        t = background(call, air.alice, BOB, speech(5))
        air.on_air(air.bob, 1.0)
        with without_tcd():
            assert t.is_alive()
            t.join()
            wait_log(air, r"Private call P\d+ .* ended")
            air.quiet()
            assert_private(air, (ALICE, BOB), {air.bob: 1})
            s = air.heard(air.bob)[0]
            assert 40 <= len(s.frames) < 200, air.caps[air.bob].summary()
            assert s.ended and terminators(air.bob) == 1, air.caps[air.bob].summary()
            air.again()
            assert_direct(air, air.alice, ALICE, air.bob, BOB)
            assert_private(air, (ALICE, BOB), {air.bob: 1})


def test_save_without_devices():
    """a tcd without AMBE devices keeps the device lines of its ini as they are when it saves:
    each once, however often (they count only with a device, so Save leaves them alone)"""
    ini = os.path.join(os.path.dirname(os.environ["PRIVATE_CTL"]), "config", "tcd-a", "tcd.ini")
    orig = open(ini).read()
    lines = ["PrivateDevices = on", "DeviceCompand = ulaw", "DeviceChannels = pool"]
    try:
        open(ini, "w").write(orig.rstrip("\n") + "\n" + "\n".join(lines) + "\n")
        RELOAD.ask("stop tcd-a-1")
        RELOAD.ask("start tcd-a-1")
        wait_channels(8, 30)
        want = open(ini).read().splitlines()
        for _ in range(2):
            assert api("save", {})["status"] == "ok"
            saved = open(ini).read().splitlines()
            for line in lines:
                assert saved.count(line) == 1, (line, saved.count(line))
            assert [x for x in saved if x in want] == want, [x for x in saved if x not in want]
    finally:
        open(ini, "w").write(orig)
        RELOAD.ask("stop tcd-a-1")
        RELOAD.ask("start tcd-a-1")
        wait_channels(8, 30)


def test_tcd_lost_on_module():
    """The same on a module: the listeners get one end of transmission, though the frame with
    the source's went to the tcd that is gone."""
    with Air("tcd_lost_on_module") as air:
        t = background(air.alice.send_pcm, speech(5))
        air.on_air(air.bob, 1.0)
        with without_tcd():
            assert t.is_alive()
            t.join()
            wait_log(air, "Closing stream of module A")
            air.quiet(air.bob, air.m17)
            for c in (air.bob, air.m17):
                got = air.heard(c)
                assert len(got) == 1 and got[0].ended and 40 <= len(got[0].frames) < 200, air.caps[c].summary()
            assert terminators(air.bob) == 1


@pytest.mark.slow
def test_tcd_frozen():
    """tcd-a frozen during a call, its connections open: a module without a transcoder, the
    hotspots and the logins go on, the call ends, and once urfd has given that tcd up (20 s
    without its pings) the next one passes directly."""
    grace, ken, lena = Air.station(DL1GGG), Air.station("DL1KKK", "M"), Air.station("DL1LLL", "M")
    with Air("tcd_frozen", grace, ken, lena) as air:
        t = background(call, air.alice, BOB, speech(4))
        air.on_air(air.bob, 1.0)
        with without_tcd("pause", "unpause"):
            assert t.is_alive()
            sent = ken.send_pcm(speech(3))
            dave = Air.hotspot(DAVE)
            t0 = time.monotonic()
            assert dave.login() == "ok" and air.admin.cmd("status")
            assert time.monotonic() - t0 < 1.0
            dave.disconnect()
            t.join()
            last = time.time()
            wait_log(air, r"Private call P\d+ .* ended", timeout=5)
            # 1.6 s until the stream times out, 1 s for tcd's answers, once: the end is out by
            # then and CloseStream does not wait for them again
            ended = log_times("urfd-a-1", last - 2, r"Private call P\d+ .* ended")[0]
            assert ended - last < 3.0, ended - last
            air.quiet(lena)
            assert [(s.frames, s.ended) for s in air.heard(lena)] == [(sent, True)], air.caps[lena].summary()
            assert_private(air, (ALICE, BOB), {air.bob: 1}, group=[lena])
            assert air.heard(air.bob)[0].ended and terminators(air.bob) == 1, air.caps[air.bob].summary()
            late = [round(time.monotonic() - h.last_pong, 1) for h in air.hotspots]
            assert max(late) < 6.5, late        # they ping every 5 s
            wait_log(air, r"module 'P\d+' sent nothing", 8, timeout=30)
            air.again()
            assert_direct(air, air.alice, ALICE, air.bob, BOB)
            call(air.carol, GRACE, speech(1))
            air.quiet()
            assert_private(air, (ALICE, BOB, CAROL, GRACE), {air.bob: 1}, group=[lena])
            assert len(dropped(air, "no transcoder channel free")) == 1, air.private_log()
        air.again()
        assert_transcoded(air, air.alice, grace)


def log_times(container, since, *patterns):
    """when (seconds since the epoch) a container's log first matched each pattern after since"""
    times = [None] * len(patterns)
    for line in RELOAD.ask("logs " + container).splitlines():
        m = re.match(r"(\S+T[\d:]+)(\.\d+)?Z (.*)", line)
        if not m:
            continue
        at = calendar.timegm(time.strptime(m.group(1), "%Y-%m-%dT%H:%M:%S")) + float(m.group(2) or 0)
        for i, p in enumerate(patterns):
            if at >= since and times[i] is None and re.search(p, m.group(3)):
                times[i] = at
    return times


def test_shutdown_in_call():
    """urfd ended by a SIGTERM during a call: at once and cleanly; supervisord starts it again."""
    grace = Air.station(DL1GGG)
    with Air("shutdown_in_call", grace) as air:
        t = background(call, air.alice, GRACE, speech(4))
        air.on_air(grace, 1.0)
        since = time.time()
        RELOAD.ask("term")
        t.join()
    asked, stopped, exited, status0 = log_times(
        "urfd-a-1", since, "Signal 15 received", "Reflector stopped", "exited: urfd", r"exited: urfd \(exit status 0; expected\)")
    assert asked and stopped and exited and exited == status0, (asked, stopped, exited, status0)
    assert exited - asked < 3.0, exited - asked
    wait_channels(8, 20)
    grace = Air.station(DL1GGG)
    with Air("shutdown_in_call_after", grace) as air:
        assert_transcoded(air, air.alice, grace)
        assert_private(air, (ALICE, GRACE), {grace: 1})


@pytest.mark.phase("off")
def test_started_off():
    """urfd started with [Private] Enable = false: nothing, as without the feature; a reload
    switches it on, and tcd gets its channel (it offers one here)."""
    grace = Air.station(DL1GGG)
    with Air("started_off", grace) as air:
        call(air.alice, BOB, speech(1))
        air.quiet()
        assert_private(air, (ALICE, BOB))
        assert not air.private_log(), air.private_log()
        wait_channels(0)
        with RELOAD.ini_changed("[Private]\nEnable = true\n"):
            wait_channels(1)
            air.again()
            assert_transcoded(air, air.alice, grace)
        wait_channels(0)


@pytest.mark.phase("off")
def test_channels_used_up():
    """One channel in tcd and a call on it: a DMR call at the same time passes without tcd,
    one from DMR to M17 is dropped."""
    grace, dave = Air.station(DL1GGG), Air.hotspot(DAVE)
    with Air("channels_used_up", grace, dave) as air, RELOAD.ini_changed("[Private]\nEnable = true\n"):
        wait_channels(1)
        for h in (air.alice, air.bob, air.carol, dave):
            key_up(h)
        time.sleep(0.2)
        t = background(call, air.alice, BOB, speech(8))
        air.on_air(air.bob)
        assert_direct(air, air.carol, CAROL, dave, DAVE)
        call(air.carol, GRACE, speech(1))
        assert t.is_alive()
        t.join()
        air.quiet()
        assert_private(air, (ALICE, BOB, CAROL, DAVE, GRACE), {air.bob: 1, dave: 1})
        assert_call(air.heard(air.bob)[0], ALICE, BOB)
        assert len([line for line in air.private_log() if "started, through tcd" in line]) == 1, air.private_log()
        assert len(dropped(air, "no transcoder channel free")) == 1, air.private_log()


def coded(port):
    """the frames a tcd's codec plugins decoded, encoded and transcoded so far"""
    return sum(x.get(k, 0) for x in tcd_stats(port)["swvocoders"] for k in ("decodes", "encodes", "transcodes"))


@pytest.mark.phase("standby")
def test_standby_takes_over():
    """A main and a standby tcd, both with a password: the standby one is told busy, has the
    channels while the main one is stopped and gives them back. The main one's modules do not
    wait for its private channels when it returns."""
    grace = Air.station(DL1GGG)
    with Air("standby_takes_over", grace) as air:
        assert "password required" in RELOAD.ask("logs urfd-a-1")
        busy = "Private channels P1 P2 P3 P4 P5 P6 P7 P8: another transcoder has them"
        end = time.monotonic() + 15
        while busy not in RELOAD.ask("logs standby"):
            assert time.monotonic() < end, "the standby tcd was not told"
            time.sleep(0.5)
        wait_channels(8)
        wait_channels(0, port=8090)
        assert_transcoded(air, air.alice, grace)
        assert coded(8090) == 0

        t0 = time.monotonic()
        RELOAD.ask("stop tcd-a-1")
        since = None
        try:
            wait_channels(8, port=8090)
            took = time.monotonic() - t0
            assert took < 10, took
            air.again()
            assert_transcoded(air, air.alice, grace)
            assert coded(8090) > 100
        finally:
            since = time.time()
            RELOAD.ask("start tcd-a-1")
        wait_channels(8, 20)
        wait_channels(0, port=8090)
        time.sleep(2)   # tcd joins the lines of a second
        first, *modules = log_times("tcd-a-1", since, ".", *(f"Connected to the reflector at .*: modules? [A-Z]*{m}" for m in "ABCEFHIVYZ"))
        assert None not in modules and max(modules) - first < 5, [m and m - first for m in modules]
        before = coded(8090)
        air.again()
        assert_transcoded(air, air.alice, grace)
        assert_private(air, (ALICE, GRACE), {grace: 1})
        assert coded(8090) == before


@pytest.mark.phase("multiref")
def test_two_reflectors():
    """One tcd for urfd-a and urfd-b, with private channels for urfd-a alone: a call between DMR
    and M17 works there; on urfd-b it is dropped, and one between hotspots passes without tcd."""
    grace = Air.station(DL1GGG)
    with Air("two_reflectors", grace) as air:
        wait_channels(2)
        assert {"ra/P1", "ra/P2", "rb/A"} <= set(tcd_stats()["modules"])
        assert_transcoded(air, air.alice, grace)
        assert_private(air, (ALICE, GRACE), {grace: 1})
    alice, bob = (MMDVMClient(HOST_B, dmrid=i, callsign=CALLSIGNS[i], autolink=False) for i in (ALICE, BOB))
    grace = M17Client(HOST_B, callsign=DL1GGG, module="A")
    clients = (alice, bob, grace)
    try:
        for c in clients:
            c.connect()
            c.start_capture()
        admin = Admin(HOST_B)
        seq = admin.cmd("log", lines=1)["seq"]
        sent = call(alice, BOB, speech(1))["sent_frames"]
        call(alice, GRACE, speech(1))
        bob.wait_quiet(1.0)
        heard = bob.stop_capture().streams
        assert len(heard) == 1 and heard[0].frames == sent, heard
        assert not grace.stop_capture().streams
        log = [line for line in admin.cmd("log", lines=1000, since=seq)["lines"] if "rivate" in line]
        assert [line for line in log if re.search("MMDVM -> MMDVM from .* started, without transcoder", line)], log
        assert [line for line in log if re.search("MMDVM -> M17 from .* dropped: no transcoder channel free", line)], log
    finally:
        for c in clients:
            c.disconnect()


# ------------------------------------------------------------------ AMBE devices

def stick_frames():
    """the frames the pretend DV3003 decoded and encoded, all channels"""
    return sum(sum(ch) for ch in stick()["counts"])


def on_the_stick(fn):
    """fn() during a D-Star stream of 3 s on module B: the frames the stick got meanwhile"""
    before = stick_frames()
    with Module("B") as m:
        time.sleep(1.0)
        m.start(3)
        time.sleep(0.5)
        fn()
        assert m.join() >= 0.95 * 150
    time.sleep(0.5)
    return stick_frames() - before


@pytest.mark.phase("devices_off")
def test_devices_off():
    """PrivateDevices = off: the module's frames go to the stick, those of a call at the same
    time do not, with fixed channels and with the pool."""
    grace = Air.station(DL1GGG)
    with Air("devices_off", grace) as air:
        wait_channels(8)
        got = {}
        for channels in ("fixed", "pool"):
            api("pool", {"channels": channels})
            alone = on_the_stick(lambda: None)
            both = on_the_stick(lambda: assert_transcoded(air, air.alice, grace))
            got[channels] = (alone, both)
            air.again()
        assert all(alone >= 140 and abs(both - alone) <= 6 for alone, both in got.values()), got


@pytest.mark.phase("devices_off")
def test_devices_balance():
    """DeviceChannels = balance: module B is on the plugin's lane; a private call in its pause,
    on the same plugin, does not take that lane from it."""
    def transmit():
        with Module("B") as m:
            time.sleep(1.0)
            assert m.start(1).join() >= 45
        time.sleep(2.0)
        return tcd_stats()["modules"]["B"]["lane"]

    grace = Air.station(DL1GGG)
    with Air("devices_balance", grace) as air:
        wait_channels(8)
        api("pool", {"channels": "balance", "sticky": 0})
        lanes = [x["name"] for x in tcd_stats()["lanes"]]
        assert len([x for x in lanes if not x.startswith("dvsi")]) == 1 and len(lanes) > 1, lanes
        for _ in lanes:
            lane = transmit()
            if not lane.startswith("dvsi"):
                break
        assert not lane.startswith("dvsi"), lane
        api("pool", {"sticky": 60})
        before = stick_frames()
        assert_transcoded(air, air.alice, grace)
        time.sleep(0.5)
        assert transmit() == lane
        assert stick_frames() == before


@pytest.mark.phase("devices_on")
def test_devices_on():
    """PrivateDevices = on, with the pool: the call takes a channel the module leaves free."""
    with Air("devices_on") as air:
        wait_channels(8)
        api("pool", {"channels": "pool"})
        alone = on_the_stick(lambda: None)
        n = []
        both = on_the_stick(lambda: n.append(len(call(air.alice, BOB, speech(2))["sent_frames"])))
        air.quiet(air.bob)
        assert len(air.heard(air.bob)) == 1, air.caps[air.bob].summary()
        assert_call(air.heard(air.bob)[0], ALICE, BOB, n[0])
        assert [line for line in air.private_log() if "started, through tcd, level only" in line], air.private_log()
        # decoded there for the AGC; from DMR to DMR nothing is encoded, the level is set in the frame
        assert both - alone >= 0.95 * n[0], (alone, both, n)


def tcd_stats_text(port=8080):
    with urllib.request.urlopen(f"http://{HOST}:{port}/api/stats", timeout=5) as r:
        return r.read().decode()


@pytest.mark.phase("devices_off")
def test_monitor_private():
    """tcd's monitor: the private channels are marked, show nothing of who talks, and
    PrivateDevices is switched for new streams and saved like the pool."""
    ini = os.path.join(os.path.dirname(os.environ["PRIVATE_CTL"]), "ambe", "tcd.ini")
    grace = Air.station(DL1GGG)
    with Air("monitor_private", grace) as air:
        wait_channels(8)
        mods = tcd_stats()["modules"]
        assert sorted(k for k, m in mods.items() if m["private"]) == [f"P{i}" for i in range(1, 9)]
        assert all(not m["private"] for k, m in mods.items() if not re.match(r"P\d", k)), mods.keys()
        assert tcd_stats()["config"]["private_devices"] is False

        # a call: a private channel is on the air, and nothing in the JSON says who talks
        t = background(assert_transcoded, air, air.alice, grace)
        busy, texts = set(), []
        while t.is_alive():
            text = tcd_stats_text()
            texts.append(text)
            busy |= {k for k, m in json.loads(text)["modules"].items() if m["private"] and m["codec_in"] != "none"}
            time.sleep(0.1)
        t.join()
        assert len(busy) == 1 and len(texts) > 5, (busy, len(texts))
        for text in texts:
            for who in (DL1AAA.strip(), DL1BBB.strip(), DL1GGG.strip(), str(ALICE), str(BOB), str(GRACE)):
                assert who not in text, who
            assert all(m["stream_id"] == 0 for m in json.loads(text)["modules"].values() if m["private"])

        # the switch: refused without a value, then on for the next stream
        with pytest.raises(urllib.error.HTTPError) as e:
            api("private", {"on": True})
        assert e.value.code == 400
        before = open(ini).read().splitlines()
        assert "PrivateDevices = off" in before
        api("pool", {"channels": "pool"})
        alone = on_the_stick(lambda: None)
        assert api("private", {"devices": True})["status"] == "ok"
        assert tcd_stats()["config"]["private_devices"] is True
        both = on_the_stick(lambda: assert_transcoded(air, air.alice, grace))
        assert both - alone >= 100, (alone, both)
        api("pool", {"channels": "fixed"})

        # Save: that line and nothing else; a missing one is added once
        assert api("save", {})["status"] == "ok"
        want = [("PrivateDevices = on" if x == "PrivateDevices = off" else x) for x in before]
        saved = open(ini).read().splitlines()
        # (the lines Save adds for the settings of the vocoders are not what is asked here)
        assert [x for x in saved if x in want] == want, [x for x in saved if x not in want]
        open(ini, "w").write("\n".join(x for x in saved if not x.startswith("PrivateDevices")) + "\n")
        assert api("save", {})["status"] == "ok"
        assert [x for x in open(ini).read().splitlines() if x.startswith("PrivateDevices")] == ["PrivateDevices = on"]
        # and off again (the next phases start from their own ini)
        assert api("private", {"devices": False})["status"] == "ok"
        assert tcd_stats()["config"]["private_devices"] is False
        assert api("save", {})["status"] == "ok"
        assert [x for x in open(ini).read().splitlines() if x.startswith("PrivateDevices")] == ["PrivateDevices = off"]


@pytest.mark.phase("devices_noplugin")
def test_devices_off_without_plugin():
    """PrivateDevices = off and DMR only on the stick: tcd has no DMR for the private channels,
    a call between hotspots passes as it is, one to M17 is dropped."""
    grace = Air.station(DL1GGG)
    with Air("devices_noplugin", grace) as air:
        wait_channels(8)
        time.sleep(1.0)
        before = stick_frames()
        assert_direct(air, air.alice, ALICE, air.bob, BOB)
        call(air.carol, GRACE, speech(1))
        air.quiet()
        assert_private(air, (ALICE, BOB, CAROL, GRACE), {air.bob: 1})
        assert len(dropped(air, "no transcoder channel free")) == 1, air.private_log()
        assert stick_frames() == before
