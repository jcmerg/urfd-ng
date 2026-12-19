"""Group aprs: urfd-a's [APRS] upload to a pretend APRS-IS server in the runner.

Stack: E2E_VARIANT=aprs (config-variants/aprs): urfd-a logs in as N0CALL-10 to the runner on
port 14580, modules A (precision 3, the default) and B report. tools/aprs_run.sh runs these
tests and sends urfd-a a SIGHUP when a test asks for one (APRS_CTL), so it connects at once
instead of after its backoff. Each test uses a station of its own (Q0APA ... in dmrid.dat):
a station reports at most once a minute. The DMR stations send AMBE silence, no vocoder is
needed. Results: /e2e/out/results/aprs/<test>.json.
"""
import json
import os
import re
import sys
import time

import pytest

sys.path.insert(0, "/e2e/tools")
from base import env_host  # noqa: E402
from clients.dmr import MMDVMClient, load_dmrid  # noqa: E402
from fake_aprsis import FakeAprsIs  # noqa: E402

HOST = env_host("URFD_A")
OUT = "/e2e/out/results/aprs"
CTL = os.environ.get("APRS_CTL", "")
LOGIN = "user N0CALL-10 pass 13023 vers urfd 4.48.1"
SILENCE = bytes.fromhex("b9e881526173002a6b")     # the AMBE+2 silence frame
GPS = (48.8583, 2.295)                            # 48 51.50 N, 2 17.70 E


def save(name, res):
    os.makedirs(OUT, exist_ok=True)
    with open(f"{OUT}/{name}.json", "w") as f:
        json.dump(res, f, indent=1, default=str)


def reflector_name():
    """[Names] Callsign of urfd-a's base configuration: the name in the comments."""
    section = None
    with open("/e2e/config/urfd-a/urfd.ini") as f:
        for line in f:
            s = line.strip()
            m = re.fullmatch(r"\[([^\]]+)\]", s)
            if m:
                section = m.group(1)
            elif section == "Names" and re.match(r"Callsign\s*=", s):
                return s.split("=", 1)[1].split("#")[0].strip()
    raise AssertionError("no [Names] Callsign in urfd-a's urfd.ini")


def sighup(timeout=10.0):
    """urfd-a reloads its configuration (tools/aprs_run.sh sends the signal)."""
    assert CTL, "APRS_CTL is not set: run the group with ./run_all.sh aprs"
    req = os.path.join(CTL, f"{time.time_ns()}.hup")
    open(req, "w").close()
    done = req[:-4] + ".done"
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if os.path.exists(done):
            return
        time.sleep(0.1)
    raise AssertionError("no SIGHUP for urfd-a within %.0f s" % timeout)


@pytest.fixture(scope="module")
def aprsis():
    srv = FakeAprsIs().start()
    try:
        sighup()
        assert srv.wait_for(lambda l: l.startswith("user "), 10), "urfd-a did not log in within 10 s"
        yield srv
    finally:
        srv.stop()


def dmr_gps(dmrid, module, repeater_id=None, gps=GPS, seconds=3.0):
    """A hotspot on the module: a radio sends its GPS Info LC along with 'seconds' of silence."""
    cs = load_dmrid().get(repeater_id or dmrid, ("N0CALL", ""))[0]
    hs = MMDVMClient(HOST, dmrid=dmrid, repeater_id=repeater_id, callsign=cs, password="secret", module=module)
    hs.connect()
    try:
        hs.send_frames([SILENCE] * int(seconds / 0.02), gps=gps)
        time.sleep(MMDVMClient.STREAM_HOLD)
    finally:
        hs.disconnect()


def positions(srv, start=0):
    return [line for line in srv.lines()[start:] if not line.startswith("user ")]


def test_login(aprsis):
    """The first line is the login with the callsign, the passcode and urfd's version."""
    first = aprsis.lines()[0]
    save("login", {"lines": aprsis.lines()})
    assert first == LOGIN, first


def test_dmr_gps_module_a(aprsis):
    """A DMR radio known to dmrid.dat on module A: its position at precision 3 (10 minutes),
    from its callsign with SSID 10, the comment naming the reflector and the module."""
    start = len(aprsis.lines())
    dmr_gps(1234101, "A")
    want = f"Q0APA-10>APURFD,TCPIP*:!485 .  N/0021 .  E[via {reflector_name()} A"
    got = aprsis.wait_for(lambda l: "APURFD" in l, 10, start)
    time.sleep(1.0)
    sent = positions(aprsis, start)
    save("dmr_gps_module_a", {"want": want, "sent": sent})
    assert got == want, sent
    assert sent == [want], sent


def test_dmr_unknown_id(aprsis):
    """A radio whose DMR ID is not in dmrid.dat (on a known hotspot): no packet."""
    start = len(aprsis.lines())
    dmr_gps(1234190, "A", repeater_id=1234102)
    got = aprsis.wait_for(lambda l: not l.startswith("user "), 10, start)
    save("dmr_unknown_id", {"sent": positions(aprsis, start)})
    assert got is None, got
