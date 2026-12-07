"""Many AMBE devices without hardware (groups ambemany and ambe3000, tcd 0.18).

ambemany: tcd-a runs with four pretend DV3003 (tools/ambe_stack.sh up <stack> 4),
as on a USB-3012 board: 12 channels, which tcd splits into 6 for D-Star and 6 for
DMR, in turn, a pair mostly on one chip. ambe3000 (AMBE_DEVICES=6, AMBE_KIND=3000):
six single channel DV3000 clones in a hub, 3 for D-Star and 3 for DMR, a pair on
two sticks. Checked: all devices in use, as many transmissions at once as pairs
on the devices (pool and fixed channels), one more at the same time on the codec
plugin.
"""
import json
import os
import socket
import time

import pytest

from test_ambe import api, stats, plugin, Module, wait_for, save, FRAMES_PER_S, HOST

# a pretend AMBE device, the modules it does not take on the codec plugin (tcd refuses to
# start without one), AMBE frames from the runner's vocoder
pytestmark = pytest.mark.needs_ambe

DEVICES = int(os.environ.get("AMBE_DEVICES") or 4)
KIND = os.environ.get("AMBE_KIND") or "3003"
PAIRS = DEVICES * (1 if KIND == "3000" else 3) // 2
# transcoded modules (tcd-a Modules = ABCEFHIVYZ) a local D-Star client can use (E
# is a client connector's); fixed channels go to the first six, A B C E F H
MODULES = ["A", "B", "C", "F", "H", "I", "Y"]
# without E, the client connector's
FIXED = [m for m in ["A", "B", "C", "E", "F", "H"][:PAIRS] if m != "E"]


def stick(i, cmd="stats"):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(3)
    s.sendto(cmd.encode(), (HOST, 4999 + i))
    try:
        return json.loads(s.recvfrom(4096)[0].decode())
    finally:
        s.close()


def stick_frames():
    """AMBE in (decoded) and PCM in (encoded), summed over the channels of all devices"""
    dec = enc = 0
    for i in range(DEVICES):
        for d, e in stick(i)["counts"]:
            dec += d
            enc += e
    return dec, enc


def at_once(modules, seconds=4):
    """D-Star on every module at the same time; the frames each receiver got"""
    ms = [Module(m) for m in modules]
    for m in ms:
        m.__enter__()
    try:
        time.sleep(1.0)
        for m in ms:
            m.start(seconds)
        return [m.join() for m in ms]
    finally:
        for m in ms:
            m.__exit__()


@pytest.fixture(scope="module", autouse=True)
def ready():
    wait_for(lambda: stats()["reflector"]["connected"] and len(stats()["devices"]) == DEVICES
             and all(d["online"] for d in stats()["devices"]), 30, "tcd with the pretend sticks")
    yield
    api("pool", {"pool": False})


@pytest.fixture(autouse=True)
def quiet():
    yield
    time.sleep(2.0)


def test_four_devices_in_use():
    """every device is up, and each has channels of both codecs or of one"""
    devs = stats()["devices"]
    assert len(devs) == DEVICES, devs
    assert all(d["type"] == "DV" + KIND and d["online"] for d in devs), devs
    save("many_devices", {"devices": devs})


@pytest.mark.parametrize("pool", [True, False])
def test_at_once_on_the_devices(pool):
    """as many transmissions at once as the devices have pairs, all on them: six on any
    modules with the pool, with fixed channels five of the first six modules"""
    api("pool", {"pool": pool})
    mods = MODULES[:PAIRS] if pool else FIXED
    s0, p0 = stick_frames(), plugin("dstar")
    rx = at_once(mods)
    s1, p1 = stick_frames(), plugin("dstar")
    n = 4 * FRAMES_PER_S
    save(f"many_at_once_{'pool' if pool else 'fixed'}", {"rx": rx, "stick": [s0, s1], "plugin": [p0, p1]})
    assert min(rx) >= 0.95 * n, rx
    assert s1[0] - s0[0] >= 0.95 * len(mods) * n      # every D-Star decode on a device
    assert p1[0] == p0[0]                                # none on the plugin


def test_seventh_on_the_plugin():
    """seven at once in the pool: six on the devices, one on the plugin"""
    api("pool", {"pool": True})
    s0, p0 = stick_frames(), plugin("dstar")
    rx = at_once(MODULES[:PAIRS + 1])
    s1, p1 = stick_frames(), plugin("dstar")
    n = 4 * FRAMES_PER_S
    save("many_seven", {"rx": rx, "stick": [s0, s1], "plugin": [p0, p1]})
    assert min(rx) >= 0.95 * n, rx
    assert 0.95 * PAIRS * n <= s1[0] - s0[0] <= 1.05 * PAIRS * n + 10
    assert 0.95 * n <= p1[0] - p0[0] <= 1.05 * n + 5
