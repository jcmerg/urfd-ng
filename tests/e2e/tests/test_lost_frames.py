"""Lost voice frames (urfd 4.32.0): urfd fills short gaps in D-Star and DMR streams.

D-Star numbers its voice frames 0..20, DMR its bursts A..F with three frames each.
When a frame is missing on the way to the reflector, urfd puts up to 6 frames
in its place, each with its vocoder's own lost-frame code (D-Star b0 127, AMBE+2
b0 120, FEC included), so every decoder repeats the last frame and mutes after
three, and the stream keeps its frame count, D-Star sync and DMR bursts. A
longer gap stays a gap.

The sender drops frames on purpose; the receiver checks that the short gaps
arrive filled, with the right sequence numbers and D-Star slow data, and the
long gap does not.
"""
import json
import os
import time

import pytest

import audio
from test_dstar import mk as dstar_mk, Linked, fixture, longest
from test_dmr import mk as dmr_mk, Session, transmit

# D-Star and DMR frames from the runner's AMBE vocoder
pytestmark = pytest.mark.needs_ambe

OUT = "/e2e/out/results/lost_frames"
DSTAR_LOST = bytes([0xE3, 0x0B, 0x2C, 0xC3, 0x42, 0x18, 0x20, 0x40, 0x11])
DMR_LOST = bytes([0xAC, 0xAA, 0x40, 0x20, 0x00, 0x44, 0x40, 0x80, 0x80])
SYNC = bytes([0x55, 0x2D, 0x16])
FILLER = bytes([0x16, 0x29, 0xF5])

# D-Star: 2 lost, 3 lost over the sync frame (105 = 5 * 21), 8 lost (too many to fill)
DSTAR_DROP = {50, 51, 104, 105, 106} | set(range(200, 208))
DSTAR_FILLED = {50, 51, 104, 105, 106}
# DMR bursts: 1 lost (3 frames), a lost burst A (voice sync, 12 = 2 * 6),
# 2 lost (6 frames), 3 lost (9 frames, too many to fill)
DMR_DROP = {10, 12, 20, 21, 30, 31, 32}
DMR_FILLED = {10, 12, 20, 21}


def save(test, data):
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, test + ".json"), "w") as f:
        json.dump(data, f, indent=1, default=str)


def dstar_run(module, test):
    tx, rx = dstar_mk("dextra", module=module), dstar_mk("dextra", module=module)
    pcm = fixture(6)
    with Linked(tx, rx):
        rx.start_capture()
        sent = tx.send_ambe(audio.encode("dstar", pcm), drop=DSTAR_DROP)
        rx.wait_quiet(quiet=1.5, timeout=20)
        cap = rx.stop_capture()
    st = longest(cap)
    assert st is not None, "nothing received"
    n_sent = len(sent["frames"])
    lost_positions = [i for i, f in enumerate(st.frames) if f == DSTAR_LOST]
    res = {"module": module, "sent": n_sent, "received": len(st.frames), "lost_counted_by_rx": st.lost,
           "lost_code_frames": len(lost_positions), "sync_errors": st.meta.get("sync_errors"),
           "seqs_at_lost_code": [st.seqs[i] for i in lost_positions]}
    filler_ok = all(st.slow[i] == (SYNC if st.seqs[i] == 0 else FILLER) for i in lost_positions)
    res["slow_data_ok"] = filler_ok
    save(test, res)
    return res


def check_dstar(res):
    # the short gaps arrive filled, the long one (8 frames) stays a gap
    assert res["lost_code_frames"] == len(DSTAR_FILLED), res
    assert res["received"] == res["sent"] + len(DSTAR_FILLED), res
    assert res["lost_counted_by_rx"] == 8, res
    assert sorted(res["seqs_at_lost_code"]) == sorted(i % 21 for i in DSTAR_FILLED), res
    assert res["slow_data_ok"] and res["sync_errors"] == 0, res


def test_dstar_gaps_filled_S():
    """Not transcoded: the lost-frame code goes on as it is."""
    check_dstar(dstar_run("S", "dstar_S"))


def test_dstar_gaps_filled_A():
    """Transcoded: the D-Star side keeps the lost-frame code, tcd conceals it for the other codecs."""
    check_dstar(dstar_run("A", "dstar_A"))


def test_dstar_gaps_to_dmr_A():
    """D-Star with gaps into DMR through tcd: DMR gets a frame for every filled one."""
    tx = dstar_mk("dextra", module="A")
    rx = dmr_mk(1234002, module="A")
    pcm = fixture(6)
    with Linked(tx):
        with Session(rx):
            rx.raw_rx = []
            rx.start_capture()
            sent = tx.send_ambe(audio.encode("dstar", pcm), drop=DSTAR_DROP)
            rx.wait_quiet(1.5, timeout=20)
            cap = rx.stop_capture()
    st = longest(cap)
    assert st is not None, "nothing received on DMR"
    res = {"sent": len(sent["frames"]), "received_dmr_frames": len(st.frames)}
    # 287 + 5 = 292 frames make 97 whole bursts and one frame over, which DMR
    # does not send; with another drop set the last burst may round differently
    q = audio.quality(pcm, cap.pcm(), label="dstar gaps -> dmr")
    res["quality"] = q
    save("dstar_to_dmr_A", res)
    # every D-Star frame, sent or filled, becomes a DMR frame; DMR sends whole
    # bursts of three, so an incomplete last burst does not go out
    assert res["received_dmr_frames"] == 3 * ((res["sent"] + len(DSTAR_FILLED)) // 3), res
    assert q.get("ok") and q["coverage"] > 0.85, res


def dmr_run(module, test):
    tx, rx = dmr_mk(1234001, module=module), dmr_mk(1234002, module=module)
    pcm = fixture(6)
    with Session(tx, rx):
        info, caps = transmit(tx, [rx], pcm, drop_bursts=DMR_DROP)
    st = longest(caps[0])
    assert st is not None, "nothing received"
    frames = st.frames
    lost_bursts = sorted({i // 3 for i, f in enumerate(frames) if f == DMR_LOST})
    res = {"module": module, "sent_frames": info["frames"] - 3 * len(DMR_DROP), "received": len(frames),
           "lost_counted_by_rx": st.lost, "lost_code_bursts_rx": lost_bursts,
           "burst_seq_errors": st.meta.get("burst_seq_errors"),
           "lost_code_frames": sum(f == DMR_LOST for f in frames)}
    save(test, res)
    return res


def check_dmr(res):
    assert res["lost_code_frames"] == 3 * len(DMR_FILLED), res
    # the long gap stays one: nothing beyond the filled bursts arrives, and the
    # receiver sees the burst letters jump once (urfd keeps the sender's A..F;
    # it numbers only the DMRD sequence byte anew, so `lost` stays 0)
    assert res["received"] == res["sent_frames"] + 3 * len(DMR_FILLED), res
    assert res["burst_seq_errors"] == 1 and res["lost_counted_by_rx"] == 0, res
    assert res["lost_code_bursts_rx"] == sorted(DMR_FILLED), res


def test_dmr_gaps_filled_D():
    """DMR, not transcoded (TG 262 -> D)."""
    check_dmr(dmr_run("D", "dmr_D"))


def test_dmr_gaps_filled_A():
    """DMR, transcoded (TG 9001 -> A)."""
    check_dmr(dmr_run("A", "dmr_A"))


def dstar_sequence(test, **kw):
    """D-Star on S with the sender's late=/repeat=/drop= options."""
    tx, rx = dstar_mk("dextra", module="S"), dstar_mk("dextra", module="S")
    pcm = fixture(4)
    with Linked(tx, rx):
        rx.start_capture()
        sent = tx.send_ambe(audio.encode("dstar", pcm), **kw)
        rx.wait_quiet(quiet=1.5, timeout=20)
        cap = rx.stop_capture()
    st = longest(cap)
    assert st is not None, "nothing received"
    res = {"sent": len(sent["frames"]), "received": len(st.frames), "lost_counted_by_rx": st.lost,
           "lost_code_frames": sum(f == DSTAR_LOST for f in st.frames),
           "sync_errors": st.meta.get("sync_errors"), "seqs": st.seqs}
    save(test, {k: v for k, v in res.items() if k != "seqs"})
    return res


def in_order(seqs):
    return all((b - a) % 21 == 1 for a, b in zip(seqs, seqs[1:]))


def test_dstar_late_frames_S():
    """Frames that come after their successor: their positions are filled when
    the successor arrives, the late frames themselves are dropped."""
    res = dstar_sequence("dstar_late_S", late={60: 1, 130: 1})
    assert res["received"] == res["sent"] and res["lost_code_frames"] == 2, res
    assert res["lost_counted_by_rx"] == 0 and in_order(res["seqs"]), res


def test_dstar_jitter_two_late_S():
    """5,7,9,6,8: two fills, then both late frames dropped, nothing out of order."""
    res = dstar_sequence("dstar_jitter_S", late={50: 3, 52: 1})
    assert res["received"] == res["sent"] and res["lost_code_frames"] == 2, res
    assert res["lost_counted_by_rx"] == 0 and in_order(res["seqs"]), res


def test_dstar_duplicate_dropped_S():
    """A frame that comes twice goes out once, and nothing is filled."""
    res = dstar_sequence("dstar_duplicate_S", repeat={70, 140})
    assert res["received"] == res["sent"] and res["lost_code_frames"] == 0, res
    assert in_order(res["seqs"]), res


def test_dstar_gap_of_7_not_filled_S():
    """7 lost frames, one more than urfd fills: the gap stays."""
    res = dstar_sequence("dstar_gap7_S", drop=set(range(100, 107)))
    assert res["received"] == res["sent"] and res["lost_code_frames"] == 0, res
    assert res["lost_counted_by_rx"] == 7 and res["sync_errors"] == 0, res


def test_dmr_late_burst_D():
    """A burst that comes after its successor: filled, the late one dropped."""
    tx, rx = dmr_mk(1234001, module="D"), dmr_mk(1234002, module="D")
    pcm = fixture(4)
    with Session(tx, rx):
        info, caps = transmit(tx, [rx], pcm, late_bursts={10: 1, 25: 1})
    st = longest(caps[0])
    assert st is not None, "nothing received"
    res = {"sent_frames": info["frames"], "received": len(st.frames),
           "lost_code_frames": sum(f == DMR_LOST for f in st.frames),
           "burst_seq_errors": st.meta.get("burst_seq_errors")}
    save("dmr_late_D", res)
    assert res["received"] == res["sent_frames"] and res["lost_code_frames"] == 6, res
    assert res["burst_seq_errors"] == 0, res


# Repeated frames (urfd 4.35.0): some radios and hotspots end a DMR transmission
# with the same AMBE+2 frame 6 to 30 times; on BrandMeister it is mostly this one
# (TG 262, 2026-11-01). From the third in a row urfd sends AMBE+2 silence instead.
DMR_FILLER = bytes.fromhex("220002040220404400")
# a tone frame (b0 126: DTMF, a beep) repeats by design and must stay
DMR_TONE = bytes.fromhex("acaa40310044408080")
DMR_SILENCE = bytes.fromhex("b9e881526173002a6b")


def dmr_repeated(module, test, tail=12, frame=DMR_FILLER):
    from clients.dmr import encode_pcm
    tx, rx = dmr_mk(1234001, module=module), dmr_mk(1234002, module=module)
    speech = encode_pcm(fixture(3))
    frames = speech + [frame] * tail
    with Session(tx, rx):
        rx.raw_rx = []
        rx.start_capture()
        info = tx.send_frames(frames)
        rx.wait_quiet(1.5, timeout=15)
        cap = rx.stop_capture()
    st = longest(cap)
    assert st is not None, "nothing received"
    out = st.frames
    res = {"module": module, "sent_frames": len(frames), "received": len(out),
           "filler_out": sum(f == frame for f in out),
           "silence_at_end": sum(1 for f in out[len(speech):] if f == DMR_SILENCE),
           # the first frame of the tail as it went out (through tcd its level changes
           # the bits), and how often the tail has it
           "first_of_tail_out": sum(1 for f in out[len(speech):] if f == out[len(speech)])}
    save(test, res)
    return res


def test_dmr_repeated_frames_muted_D():
    """12 times the same frame at the end (not transcoded, TG 262 -> D): two go out,
    the other ten as silence."""
    res = dmr_repeated("D", "dmr_repeated_D")
    assert res["received"] == res["sent_frames"], res
    assert res["filler_out"] == 2 and res["first_of_tail_out"] == 2 and res["silence_at_end"] == 10, res


def test_dmr_repeated_frames_muted_A():
    """The same through the transcoder (TG 9001 -> A): tcd changes the level in the
    bitstream, so the frames go out altered, but still only two of them repeat."""
    res = dmr_repeated("A", "dmr_repeated_A")
    assert res["received"] == res["sent_frames"], res
    assert res["first_of_tail_out"] == 2, res


def test_dmr_repeated_tone_kept_D():
    """12 times the same tone frame (b0 126, a held DTMF tone): all twelve go out."""
    res = dmr_repeated("D", "dmr_repeated_tone_D", frame=DMR_TONE)
    assert res["received"] == res["sent_frames"], res
    assert res["filler_out"] == 12 and res["silence_at_end"] == 0, res
