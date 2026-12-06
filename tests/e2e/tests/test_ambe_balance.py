"""DeviceChannels = balance without hardware (group ambemany, tcd 0.23.19).

tcd-a runs with four pretend DV3003 (tools/ambe_stack.sh up <stack> 4): 6 pairs of a
D-Star and a DMR channel, and the codec plugins of tcd-a that have D-Star and DMR.
With balance, new streams go round these lanes: a DVSI pair or one plugin, which
codes the whole stream (on a plugin also P25 and M17 when it has them); a module
keeps its lane while it pauses less than DeviceSticky.

Checked: the switch and its values, Save, each lane taken once in turn with the
whole stream on it, a module's QSO on one lane while the others take other lanes,
the lane given up after DeviceSticky, more streams at once than pairs, the
devices unplugged during a stream on a pair, and a device phased out: a pair left
with one channel on the devices sends the other mode to a plugin (tcd 0.23.21).
"""
import os
import time
import urllib.error

import pytest

import audio
from clients.dmr import MMDVMClient
from clients.dstar import DExtraClient
from test_ambe import api, stats, Module, wait_for, save, FRAMES_PER_S, HOST
from test_ambe_many import stick, stick_frames, at_once, MODULES, DEVICES

# a pretend AMBE device, the modules it does not take on the codec plugin (tcd refuses to
# start without one), AMBE frames from the runner's vocoder
pytestmark = pytest.mark.needs_ambe

INI = os.environ.get("AMBE_INI", "/e2e/out/stacks/ambemany/ambe/tcd.ini")
SECONDS = 2.0
N = int(SECONDS * FRAMES_PER_S)


def lanes():
    return stats()["lanes"]


def module_lane(m):
    return stats()["modules"][m]["lane"]


def is_pair(lane):
    return lane.startswith("dvsi")


def rows(name):
    """{codec: (decodes, encodes + transcodes)} of the plugin called name"""
    out = {}
    for x in stats()["swvocoders"]:
        if x["name"] == name and not x["builtin"]:
            out[x["codec"]] = (x["decodes"], x["encodes"] + x.get("transcodes", 0))
    return out


def transmit(module, seconds=SECONDS):
    with Module(module) as m:
        time.sleep(1.0)
        rx = m.start(seconds).join()
    return rx


@pytest.fixture(scope="module", autouse=True)
def ready():
    wait_for(lambda: stats()["reflector"]["connected"] and len(stats()["devices"]) == DEVICES
             and all(d["online"] for d in stats()["devices"]), 30, "tcd with the pretend sticks")
    yield
    api("pool", {"channels": "fixed", "sticky": 10})


@pytest.fixture(autouse=True)
def quiet():
    yield
    time.sleep(2.0)


def test_balance_switch():
    """balance and the sticky time switched in the monitor; pool still takes the old body"""
    assert api("pool", {"channels": "balance", "sticky": 0})["status"] == "ok"
    s = stats()
    assert s["balance_available"] is True
    assert s["config"]["device_pool"] == 2 and s["config"]["device_sticky"] == 0
    assert api("pool", {"pool": True})["status"] == "ok"
    assert stats()["config"]["device_pool"] == 1
    assert api("pool", {"channels": "fixed"})["status"] == "ok"
    assert stats()["config"]["device_pool"] == 0


def test_balance_bad_values():
    for body in ({"channels": "random"}, {"sticky": -1}, {"sticky": 301}):
        with pytest.raises(urllib.error.HTTPError) as e:
            api("pool", body)
        assert e.value.code == 400, body


def test_balance_saved():
    api("pool", {"channels": "balance", "sticky": 7})
    assert api("save", {})["status"] == "ok"
    ini = open(INI).read()
    assert "DeviceChannels = balance" in ini and "DeviceSticky = 7" in ini


def test_lanes_listed():
    """6 pairs first, then the plugins with D-Star and DMR"""
    ls = [x["name"] for x in lanes()]
    pairs = DEVICES * 3 // 2
    assert len(ls) > pairs, ls
    assert all(is_pair(x) for x in ls[:pairs]) and not any(is_pair(x) for x in ls[pairs:]), ls


def test_round_robin_whole_stream_on_its_lane():
    """sticky 0: as many transmissions on A as lanes, each lane once; a stream on a pair
    decodes D-Star and encodes DMR on the devices, on a plugin lane that plugin does both
    (and P25 when it has it), the other side untouched"""
    api("pool", {"channels": "balance", "sticky": 0})
    names = [x["name"] for x in lanes()]
    before = [x["streams"] for x in lanes()]
    seen, results = [], []
    for _ in names:
        s0, r0 = stick_frames(), {n: rows(n) for n in names if not is_pair(n)}
        rx = transmit("A")
        s1, r1 = stick_frames(), {n: rows(n) for n in names if not is_pair(n)}
        lane = module_lane("A")
        seen.append(lane)
        results.append({"lane": lane, "rx": rx, "stick": [s0, s1], "plugins": [r0, r1]})
        assert rx >= 0.95 * N, (lane, rx)
        if is_pair(lane):
            assert s1[0] - s0[0] >= 0.95 * N and s1[1] - s0[1] >= 0.95 * N, (lane, s0, s1)
            for n in r0:
                assert r1[n]["dstar"][0] == r0[n]["dstar"][0], (lane, n)
                assert r1[n]["dmr"][1] == r0[n]["dmr"][1], (lane, n)
        else:
            assert s1 == s0, (lane, s0, s1)
            assert r1[lane]["dstar"][0] - r0[lane]["dstar"][0] >= 0.95 * N, (lane, r0, r1)
            assert r1[lane]["dmr"][1] - r0[lane]["dmr"][1] >= 0.95 * N, (lane, r0, r1)
            if "p25" in r0[lane]:
                assert r1[lane]["p25"][1] - r0[lane]["p25"][1] >= 0.95 * N, (lane, r0, r1)
            for n in r0:
                if n != lane:
                    assert r1[n]["dstar"][0] == r0[n]["dstar"][0], (lane, n)
        time.sleep(2.0)
    after = [x["streams"] for x in lanes()]
    shown = [x["name"] for x in lanes() if x["module"] == "A"]
    save("balance_round_robin", {"lanes": names, "seen": seen, "results": results, "shown_A": shown})
    assert sorted(seen) == sorted(names), seen
    assert [a - b for a, b in zip(after, before)] == [1] * len(names)
    # the monitor shows A on its last lane only, not on every lane it had
    assert len(shown) <= 1, shown


def dmr_to_dstar(seconds=SECONDS):
    """DMR into module A (TG 9001), the D-Star frames a receiver on A got"""
    tx = MMDVMClient(HOST, dmrid=1234004, callsign="DL1DDD", password="secret", module="A", tg=9001)
    rx = DExtraClient(HOST, callsign="DL1AAA", module="A")
    assert tx.login() == "ok"
    tx.link(wait=0.05)
    rx.connect()
    try:
        time.sleep(1.0)
        rx.start_capture()
        fx = audio.load_fixture("en_male")
        tx.send_pcm(fx[: int(seconds * audio.FS) // 320 * 320])
        rx.wait_quiet(1.5, timeout=15)
        return sum(len(s.frames) for s in rx.stop_capture().streams)
    finally:
        for c in (tx, rx):
            try:
                c.disconnect()
            except Exception:
                pass


def test_dmr_source_whole_stream_on_its_lane():
    """the DMR decode picked first: DMR in, D-Star out on one lane, a pair or a plugin"""
    api("pool", {"channels": "balance", "sticky": 0})
    names = [x["name"] for x in lanes()]
    results = []
    for _ in names:
        s0, r0 = stick_frames(), {n: rows(n) for n in names if not is_pair(n)}
        rx = dmr_to_dstar()
        s1, r1 = stick_frames(), {n: rows(n) for n in names if not is_pair(n)}
        lane = module_lane("A")
        results.append({"lane": lane, "rx": rx, "stick": [s0, s1], "plugins": [r0, r1]})
        assert rx >= 0.9 * N, (lane, rx)
        if is_pair(lane):
            assert s1[0] - s0[0] >= 0.9 * N and s1[1] - s0[1] >= 0.9 * N, (lane, s0, s1)
            for n in r0:
                assert r1[n]["dmr"][0] == r0[n]["dmr"][0] and r1[n]["dstar"][1] == r0[n]["dstar"][1], (lane, n)
        else:
            assert s1 == s0, (lane, s0, s1)
            assert r1[lane]["dmr"][0] - r0[lane]["dmr"][0] >= 0.9 * N, (lane, r0, r1)
            assert r1[lane]["dstar"][1] - r0[lane]["dstar"][1] >= 0.9 * N, (lane, r0, r1)
        time.sleep(2.0)
    save("balance_dmr_source", {"results": results})
    assert sorted(r["lane"] for r in results) == sorted(names)


def a_on_a_pair():
    """sticky 0 until A's last transmission was on a pair; its lane"""
    api("pool", {"channels": "balance", "sticky": 0})
    for _ in range(len(lanes())):
        transmit("A", 1.0)
        if is_pair(module_lane("A")):
            return module_lane("A")
        time.sleep(2.0)
    raise AssertionError("A never on a pair")


def test_replugged_device_gives_the_lane_up():
    """A on a pair, its devices unplugged during a transmission and back before A's
    next one (within DeviceSticky): A does not go back to the pair it lost"""
    kept = a_on_a_pair()
    api("pool", {"sticky": 60})
    try:
        with Module("A") as m:
            time.sleep(1.0)
            m.start(5)
            time.sleep(2)
            for i in range(DEVICES):
                stick(i, "unplug")
            rx = m.join()
    finally:
        for i in range(DEVICES):
            stick(i, "plug")
        wait_for(lambda: all(d["online"] for d in stats()["devices"]), 30, "the sticks back")
    # runs before test_burst_passes_a_kept_pair_over: no other module keeps a lane yet
    ls = lanes()
    assert next(x for x in ls if x["name"] == kept)["module"].strip() != "A", ("the lost lane is still A's (not given up)", ls)
    free = [x["name"] for x in ls if x["name"] != kept and x["module"].strip() in ("", "A")]
    assert free, ("no other lane free, the test needs one (another module keeps every lane?)", ls)
    transmit("A")
    again = module_lane("A")
    save("balance_replug", {"kept": kept, "rx": rx, "again": again})
    assert rx >= 0.9 * 5 * FRAMES_PER_S, rx
    assert again != kept, (kept, again)


def test_burst_passes_a_kept_pair_over():
    """A keeps its pair (sticky 120); six streams at once on the other modules, more
    than the free pairs: none takes A's pair, and A's next transmission has it again"""
    kept = a_on_a_pair()
    api("pool", {"sticky": 120})
    others = [m for m in MODULES if m != "A"]
    rx = at_once(others)
    got = {m: module_lane(m) for m in others}
    transmit("A")
    again = module_lane("A")
    save("balance_burst", {"kept": kept, "others": got, "rx": rx, "again": again})
    assert min(rx) >= 0.95 * 4 * FRAMES_PER_S, rx
    assert kept not in got.values(), (kept, got)
    assert again == kept, (kept, again)


def test_sticky_keeps_the_qso_on_its_lane():
    """sticky 120: A three times with short pauses on one lane; six other modules in
    between take six other lanes, none A's"""
    api("pool", {"channels": "balance", "sticky": 120})
    transmit("A")
    first = module_lane("A")
    others = {}
    for m in MODULES:
        if m == "A":
            continue
        transmit(m)
        others[m] = module_lane(m)
        time.sleep(0.5)
    transmit("A")
    again = module_lane("A")
    save("balance_sticky", {"A": [first, again], "others": others})
    assert again == first, (first, again)
    assert first not in others.values(), (first, others)
    assert len(set(others.values())) == len(others), others


def test_sticky_expires():
    """sticky 2: after a longer pause A takes the next lane"""
    api("pool", {"channels": "balance", "sticky": 2})
    transmit("A")
    first = module_lane("A")
    time.sleep(4.0)
    transmit("A")
    assert module_lane("A") != first


def test_more_streams_than_pairs():
    """seven at once: six on the pairs or plugin lanes, all received"""
    api("pool", {"channels": "balance", "sticky": 0})
    rx = at_once(MODULES[:7])
    save("balance_seven", {"rx": rx})
    assert min(rx) >= 0.95 * 4 * FRAMES_PER_S, rx


def test_unplugged_during_a_stream_on_a_pair():
    """A on a pair, the devices unplugged during its transmission: the stream goes on,
    A's lane is given up, its next transmission goes to a plugin lane"""
    api("pool", {"channels": "balance", "sticky": 0})
    for _ in range(len(lanes())):
        transmit("A", 1.0)
        if is_pair(module_lane("A")):
            break
        time.sleep(2.0)
    assert is_pair(module_lane("A"))
    # A keeps its pair from here on
    api("pool", {"sticky": 30})
    try:
        with Module("A") as m:
            time.sleep(1.0)
            m.start(6)
            time.sleep(2)
            lane = module_lane("A")
            for i in range(DEVICES):
                stick(i, "unplug")
            rx = m.join()
        time.sleep(2.0)
        rx2 = transmit("A")
        lane2 = module_lane("A")
    finally:
        for i in range(DEVICES):
            stick(i, "plug")
        wait_for(lambda: all(d["online"] for d in stats()["devices"]), 30, "the sticks back")
    save("balance_unplug", {"lane": lane, "rx": rx, "lane_after": lane2, "rx_after": rx2})
    assert rx >= 0.9 * 6 * FRAMES_PER_S, rx
    assert rx2 >= 0.95 * N, rx2
    assert is_pair(lane) and not is_pair(lane2), (lane, lane2)


def test_phased_out_device_half_pairs_go_on():
    """a device phased out (the pretend sticks are mixed: D-Star and DMR in turn): a pair
    with both channels on it takes no stream; a pair with only its D-Star channel on it
    stays in the round and decodes D-Star in a plugin, DMR on the devices; taken back,
    that pair codes both on the devices again (tcd 0.23.21)"""
    api("pool", {"channels": "balance", "sticky": 0})
    node = os.path.basename(stats()["devices"][0]["serial"])
    names = [x["name"] for x in lanes()]
    plugins = [n for n in names if not is_pair(n)]

    def on_dev(part):
        return (" " + node + " ") in (" " + part + " ")

    def parts(lane):
        # "dvsi DV3003 ttyUSB20 ch0+DV3003 ttyUSB21 ch1": the D-Star channel, then DMR
        return lane[len("dvsi "):].split("+")

    gone = [n for n in names if is_pair(n) and all(on_dev(x) for x in parts(n))]
    half = [n for n in names if is_pair(n) and on_dev(parts(n)[0]) and not on_dev(parts(n)[1])]
    assert gone and half, (node, names)
    results = []
    try:
        assert api("device", {"device": 0, "out": True})["status"] == "ok"
        wait_for(lambda: stats()["devices"][0]["phase"] == 2, 15, "the stick closed")
        for _ in names:
            s0, r0 = stick_frames(), {n: rows(n) for n in plugins}
            rx = transmit("A")
            s1, r1 = stick_frames(), {n: rows(n) for n in plugins}
            lane = module_lane("A")
            results.append({"lane": lane, "rx": rx, "stick": [s0, s1], "plugins": [r0, r1]})
            assert rx >= 0.95 * N, (lane, rx)
            assert lane not in gone, (lane, gone)
            if lane in half:
                assert s1[0] == s0[0], (lane, s0, s1)
                assert s1[1] - s0[1] >= 0.95 * N, (lane, s0, s1)
                assert sum(r1[n]["dstar"][0] - r0[n]["dstar"][0] for n in plugins) >= 0.95 * N, (lane, r0, r1)
            time.sleep(2.0)
    finally:
        api("device", {"device": 0, "out": False})
        wait_for(lambda: stats()["devices"][0]["online"] and stats()["devices"][0]["phase"] == 0, 30, "the stick taken back")
    back = None
    for _ in names:
        s0 = stick_frames()
        transmit("A")
        s1 = stick_frames()
        if module_lane("A") in half:
            back = [s0, s1]
            break
        time.sleep(2.0)
    save("balance_phase_out", {"node": node, "gone": gone, "half": half, "results": results, "back": back})
    assert any(r["lane"] in half for r in results), [r["lane"] for r in results]
    assert back and back[1][0] - back[0][0] >= 0.95 * N and back[1][1] - back[0][1] >= 0.95 * N, back
