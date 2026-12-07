"""A master's echo of a call's end (seen on BrandMeister TG 262): right after a call,
a new stream from the same ID with the call's last second again (36 to 66 frames,
0.6 to 1.2 s after the call, a bit or two different per frame). urfd-a's
MMDVMClient drops it, also when another ID keyed up briefly between the call and
its echo; a new call from that ID right after, with other speech, and a call from
another ID go through. The way without transcoding (urfd-b X, TG 9010
-> urfd-a D, TG 262), so the echo reaches urfd-a as close to the call as from
BrandMeister: a transcoder would encode it anew, from another encoder state.
"""
import sys
import time

import pytest

sys.path.insert(0, "/e2e/lib")
import audio  # noqa: E402
from base import env_host  # noqa: E402
from clients.dmr import MMDVMClient, encode_pcm  # noqa: E402

# DMR frames from the runner's AMBE vocoder
pytestmark = pytest.mark.needs_ambe

A, B = env_host("URFD_A"), env_host("URFD_B")
SRC = 1234001
ECHO = 54            # frames of the call's end again, as BrandMeister sends them


def flip(frame, bit):
    """the frame with one bit changed, as the echo has them"""
    b = bytearray(frame)
    b[bit // 8] ^= 0x80 >> (bit % 8)
    return bytes(b)


def calls(hs, rx, parts, gap=0.7):
    """the parts as calls one after the other, gap seconds apart; the streams rx got"""
    rx.start_capture()
    for i, (frames, src) in enumerate(parts):
        if i:
            time.sleep(gap)
        hs.send_frames(frames, src=src)
    rx.wait_quiet(1.5, 20)
    time.sleep(1.0)
    return rx.stop_capture()


def test_echo_of_the_end_dropped():
    pcm = audio.load_fixture("en_male")
    call = encode_pcm(pcm[: int(5 * audio.FS)])
    other = encode_pcm(pcm[int(6 * audio.FS): int(8 * audio.FS)])
    # the end again, with a bit changed in every third frame (the echo is not bit exact)
    echo = [flip(f, 71) if i % 3 == 0 else f for i, f in enumerate(call[-ECHO:])]
    hs = MMDVMClient(B, dmrid=SRC, callsign="DL1AAA", password="secret", module="X", tg=9010, slot=1)
    rx = MMDVMClient(A, dmrid=1234004, callsign="DL1DDD", password="secret", module="D")
    try:
        assert hs.login() == "ok" and rx.login() == "ok"
        hs.link(wait=0.05)
        rx.link(wait=0.05)
        # urfd-b links the connector on its TG with the connector's first call
        rx.send_pcm(pcm[: audio.FS])
        time.sleep(3)
        # and the way back with the first call from urfd-b (out of the echo window)
        hs.send_pcm(pcm[: audio.FS])
        time.sleep(4)
        with_echo = calls(hs, rx, [(call, SRC), (echo, SRC)])
        time.sleep(4)
        # another ID keys up briefly between the call and its echo
        between = calls(hs, rx, [(call, SRC), (other[:18], 1234002), (echo, SRC)], gap=0.25)
        time.sleep(4)
        # the same ID again right after, with other speech: a new call
        again = calls(hs, rx, [(call, SRC), (other, SRC)])
        time.sleep(4)
        # another ID with the end of the call before: not an echo of its own
        foreign = calls(hs, rx, [(call, SRC), (echo, 1234002)])
    finally:
        for c in (hs, rx):
            try:
                c.disconnect()
            except Exception:
                pass
    n = [[len(s.frames) for s in c.streams] for c in (with_echo, again, foreign, between)]
    print("streams (frames) with echo:", n[0], "again:", n[1], "another ID:", n[2], "another ID between:", n[3])
    assert len(n[0]) == 1 and n[0][0] >= 0.95 * len(call), n[0]
    assert len(n[1]) == 2 and n[1][1] >= 0.95 * len(other), n[1]
    assert len(n[2]) == 2 and n[2][1] >= 0.95 * ECHO, n[2]
    assert len(n[3]) == 2 and n[3][0] >= 0.95 * len(call) and n[3][1] <= 30, n[3]
