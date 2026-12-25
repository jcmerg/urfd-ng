"""Group aprs: urfd-a's [APRS] upload to a pretend APRS-IS server in the runner.

Stack: E2E_VARIANT=aprs (config-variants/aprs): urfd-a logs in as N0CALL-10 to the runner on
port 14580, modules A (precision 3, the default) and B (exact, YSF and M17 too) report, the
reflector is an object. tools/aprs_run.sh runs these tests and sends urfd-a a SIGHUP when a
test asks for one (APRS_CTL), so it connects at once instead of after its backoff; a test that
changes [APRS] rewrites the stack's urfd.ini (out/stacks/<stack>/config/urfd-a, which urfd-a
mounts) and puts it back. Each test uses a station of its own (the DMR ones Q0APA ... in
dmrid.dat): a station reports at most once a minute. The stations send silence (DMR, D-Star)
or zeros (M17), no vocoder is needed. Results: /e2e/out/results/aprs/<test>.json.
"""
import contextlib
import json
import os
import re
import sys
import time

import pytest

sys.path.insert(0, "/e2e/tools")
from base import Admin, env_host, last_heard_list  # noqa: E402
from clients.dmr import MMDVMClient, load_dmrid  # noqa: E402
from clients.dstar import DExtraClient, NULL_AMBE, gpsa_line, nmea_line  # noqa: E402
from clients.m17 import M17Client  # noqa: E402
from clients.ysf import YSFClient, DMR_SILENCE  # noqa: E402
from fake_aprsis import FakeAprsIs  # noqa: E402
import ini_patch  # noqa: E402

HOST = env_host("URFD_A")
HOST_B = env_host("URFD_B")
OUT = "/e2e/out/results/aprs"
CTL = os.environ.get("APRS_CTL", "")
LOGIN = re.compile(r"user N0CALL-10 pass 13023 vers urfd \d+\.\d+\.\d+")     # any version
SILENCE = bytes.fromhex("b9e881526173002a6b")     # the AMBE+2 silence frame
GPS = (48.8583, 2.295)                            # 48 51.50 N, 2 17.70 E
GPS_LOCATOR = "JN18du"
OBJECT_SRC = "N0CALL-10>"                         # the reflector's object, no station's position
# YSF DN GPS in the data channel (DT1/DT2, FN 6 and 7) at 48 51.50 N 2 17.70 E (test_ysf_vw.py)
YSF_DCH = {6: bytes.fromhex("1b22625f355438555155"), 7: bytes.fromhex("30782d626c201c2003bc")}
YSF_DGID = {"A": 10, "B": 11}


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
    """The stations' packets from line 'start' on: no login, no object of the reflector."""
    return [line for line in srv.lines()[start:] if not line.startswith(("user ", OBJECT_SRC))]


def wait_position(srv, start, timeout=10.0):
    return srv.wait_for(lambda l: not l.startswith(("user ", OBJECT_SRC)), timeout, start)


def stack_ini():
    """The stack's urfd.ini of urfd-a (APRS_CTL is out/stacks/<stack>/aprs)."""
    return os.path.join(os.path.dirname(CTL.rstrip("/")), "config", "urfd-a", "urfd.ini")


@contextlib.contextmanager
def ini_changed(patch):
    """urfd-a with its urfd.ini patched (tools/ini_patch.py syntax) and reloaded; put back and
    reloaded at the end."""
    path = stack_ini()
    with open(path) as f:
        orig = f.read()
    try:
        with open(path, "w") as f:
            f.write(ini_patch.apply(orig, patch))
        sighup()
        time.sleep(0.5)
        yield
    finally:
        with open(path, "w") as f:
            f.write(orig)
        sighup()


def dstar_gps(call, module, lines, host=HOST, seconds=3.0):
    """A D-Star radio in GPS mode: 'lines' (GPS-A or NMEA) in the slow data of 'seconds' of silence."""
    tx = DExtraClient(host, callsign=call, module=module)
    tx.connect()
    try:
        time.sleep(0.5)
        tx.send_ambe([NULL_AMBE] * int(seconds / 0.02), my=call, gps=lines)
        time.sleep(1.0)
    finally:
        tx.disconnect()


def ysf_gps(call, module, seconds=3.0):
    """A YSF DN radio with GPS on the module (DG-ID), DMR silence as the voice."""
    tx = YSFClient(HOST, callsign=call, dgid=YSF_DGID[module])
    tx.connect()
    try:
        time.sleep(0.5)
        tx.send_frames([DMR_SILENCE] * (int(seconds / 0.1) * 5), dch=YSF_DCH)
        time.sleep(1.0)
    finally:
        tx.disconnect()


def m17_gps(call, module, gps=GPS, seconds=3.0):
    """An M17 radio with GNSS META on the module; the voice is zeros."""
    tx = M17Client(HOST, callsign=call, module=module)
    tx.connect()
    try:
        time.sleep(0.5)
        tx.send_frames([b"\0" * 8] * int(seconds / 0.02), gnss=gps)
        time.sleep(1.0)
    finally:
        tx.disconnect()


def lh_entry(host, callsign, timeout=10.0):
    """The callsign's last heard entry of 'host' once it has a locator, else None."""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        for e in last_heard_list(host):
            if e.get("callsign", "").strip() == callsign and e.get("locator"):
                return e
        time.sleep(0.5)
    return None


def test_login(aprsis):
    """The first line is the login with the callsign, the passcode and urfd's version."""
    first = aprsis.lines()[0]
    save("login", {"lines": aprsis.lines()})
    assert LOGIN.fullmatch(first), first


def test_object(aprsis):
    """Right after the login the reflector itself: an object named after [Names] Callsign at
    [APRS] Latitude/Longitude, always exact, with the reporting modules."""
    timed = aprsis.timed()
    login = next(t for t, line in timed if line.startswith("user "))
    head = OBJECT_SRC + "APURFD,TCPIP*:;" + reflector_name().ljust(9) + "*"
    objects = [(t, line) for t, line in timed if line.startswith(head)]
    save("object", {"login": login, "objects": objects})
    assert objects, timed
    t, line = objects[0]
    assert t - login <= 10.0, (t - login, line)
    assert "4851.50N\\00217.70E&Modules AB" in line, line
    assert re.fullmatch(re.escape(head) + r"\d{6}z4851\.50N\\00217\.70E&Modules AB( \S+)?", line), line


def test_dmr_gps_module_a(aprsis):
    """A DMR radio known to dmrid.dat on module A: its position at precision 3 (10 minutes),
    from its callsign with SSID 10, the comment naming the reflector and the module."""
    start = len(aprsis.lines())
    dmr_gps(1234101, "A")
    want = f"Q0APA-10>APURFD,TCPIP*:!485 .  N/0021 .  E[via {reflector_name()} A"
    got = wait_position(aprsis, start)
    time.sleep(1.0)
    sent = positions(aprsis, start)
    save("dmr_gps_module_a", {"want": want, "sent": sent})
    assert got == want, sent
    assert sent == [want], sent


def test_dmr_unknown_id(aprsis):
    """A radio whose DMR ID is not in dmrid.dat (on a known hotspot): no packet. The control: the
    hotspot's own ID (Q0APB in dmrid.dat) on the same path right after is sent."""
    start = len(aprsis.lines())
    dmr_gps(1234190, "A", repeater_id=1234102)
    got = wait_position(aprsis, start)
    mid = len(aprsis.lines())
    dmr_gps(1234102, "A", repeater_id=1234102)
    control = wait_position(aprsis, mid)
    save("dmr_unknown_id", {"sent": positions(aprsis, start), "control": control})
    assert got is None, got
    assert control == f"Q0APB-10>APURFD,TCPIP*:!485 .  N/0021 .  E[via {reflector_name()} A", control


def test_precision_exact_b(aprsis):
    """Module B has PrecisionB = 0: the exact position."""
    start = len(aprsis.lines())
    dmr_gps(1234103, "B")
    want = f"Q0APC-10>APURFD,TCPIP*:!4851.50N/00217.70E[via {reflector_name()} B"
    got = wait_position(aprsis, start)
    time.sleep(1.0)
    sent = positions(aprsis, start)
    save("precision_exact_b", {"want": want, "sent": sent})
    assert got == want, sent
    assert sent == [want], sent


def test_ysf_only_on_b(aprsis):
    """YSF reports only where Sources<M> switches it on (SourcesB = YSF,M17): nothing from A, one
    packet from B, with SSID 10."""
    start = len(aprsis.lines())
    ysf_gps("Q0APK", "A")
    none = wait_position(aprsis, start, 5.0)
    mid = len(aprsis.lines())
    ysf_gps("Q0APK", "B")
    want = f"Q0APK-10>APURFD,TCPIP*:!4851.50N/00217.70E[via {reflector_name()} B"
    got = wait_position(aprsis, mid)
    time.sleep(1.0)
    sent = positions(aprsis, start)
    save("ysf_only_on_b", {"want": want, "sent": sent, "heard_a": lh_entry(HOST, "Q0APK", 1.0)})
    assert none is None, none
    assert got == want, sent
    assert sent == [want], sent


def test_m17_only_on_b(aprsis):
    """M17 as YSF: nothing from A, one packet from B."""
    start = len(aprsis.lines())
    m17_gps("Q0APL", "A")
    none = wait_position(aprsis, start, 5.0)
    mid = len(aprsis.lines())
    m17_gps("Q0APL", "B")
    want = f"Q0APL-10>APURFD,TCPIP*:!4851.50N/00217.70E[via {reflector_name()} B"
    got = wait_position(aprsis, mid)
    time.sleep(1.0)
    sent = positions(aprsis, start)
    save("m17_only_on_b", {"want": want, "sent": sent})
    assert none is None, none
    assert got == want, sent
    assert sent == [want], sent


def test_dstar_passthrough(aprsis):
    """D-Star GPS-A on an exact module: the radio's own packet, only the path is TCPIP*."""
    start = len(aprsis.lines())
    dstar_gps("Q0API", "B", [gpsa_line("Q0API-9>API51,DSTAR*:!4851.50N/00217.70E>")])
    want = "Q0API-9>API51,TCPIP*:!4851.50N/00217.70E>"
    got = wait_position(aprsis, start)
    time.sleep(1.0)
    sent = positions(aprsis, start)
    save("dstar_passthrough", {"want": want, "sent": sent})
    assert got == want, sent
    assert sent == [want], sent


def test_dstar_passthrough_no_ssid(aprsis):
    """A GPS-A source without SSID is the talker too: passed through unchanged."""
    start = len(aprsis.lines())
    dstar_gps("Q0APR", "B", [gpsa_line("Q0APR>API51,DSTAR*:!4851.50N/00217.70E>")])
    want = "Q0APR>API51,TCPIP*:!4851.50N/00217.70E>"
    got = wait_position(aprsis, start)
    time.sleep(1.0)
    sent = positions(aprsis, start)
    save("dstar_passthrough_no_ssid", {"want": want, "sent": sent})
    assert got == want, sent
    assert sent == [want], sent


def test_dstar_foreign_source(aprsis):
    """A GPS-A packet whose source is not the talker (header Q0APP, packet Q0APQ-9) is not passed
    through on an exact module: rebuilt from the header's callsign with SSID 10."""
    start = len(aprsis.lines())
    dstar_gps("Q0APP", "B", [gpsa_line("Q0APQ-9>API51,DSTAR*:!4851.50N/00217.70E>")])
    want = f"Q0APP-10>APURFD,TCPIP*:!4851.50N/00217.70E[via {reflector_name()} B"
    got = wait_position(aprsis, start)
    time.sleep(1.0)
    sent = positions(aprsis, start)
    save("dstar_foreign_source", {"want": want, "sent": sent})
    assert got == want, sent
    assert sent == [want], sent


def test_dstar_rebuilt_a(aprsis):
    """D-Star GPS-A on a module with precision 3: rebuilt from the header's callsign with SSID 10,
    not under the radio's own source (its gateway may send that one exact: two places on aprs.fi)."""
    start = len(aprsis.lines())
    dstar_gps("Q0APJ", "A", [gpsa_line("Q0APJ-9>API51,DSTAR*:!4851.50N/00217.70E>")])
    want = f"Q0APJ-10>APURFD,TCPIP*:!485 .  N/0021 .  E[via {reflector_name()} A"
    got = wait_position(aprsis, start)
    time.sleep(1.0)
    sent = positions(aprsis, start)
    save("dstar_rebuilt_a", {"want": want, "sent": sent})
    assert got == want, sent
    assert sent == [want], sent


def test_dstar_nmea_b(aprsis):
    """D-Star NMEA ($GPRMC) has no APRS packet: built from the header's callsign with SSID 10."""
    start = len(aprsis.lines())
    dstar_gps("Q0APM", "B", [nmea_line("GPRMC,120000,A,4851.500,N,00217.700,E,0.0,0.0,191226,,")])
    want = f"Q0APM-10>APURFD,TCPIP*:!4851.50N/00217.70E[via {reflector_name()} B"
    got = wait_position(aprsis, start)
    time.sleep(1.0)
    sent = positions(aprsis, start)
    save("dstar_nmea_b", {"want": want, "sent": sent})
    assert got == want, sent
    assert sent == [want], sent


def test_rate_limit(aprsis):
    """Two transmissions of one station 5 s apart, the second in another 10' field: one packet
    (at most one a minute)."""
    start = len(aprsis.lines())
    dmr_gps(1234104, "A")
    first = wait_position(aprsis, start)
    time.sleep(5.0)
    dmr_gps(1234104, "A", gps=(48.70, 2.10))
    time.sleep(5.0)
    sent = positions(aprsis, start)
    save("rate_limit", {"sent": sent})
    assert first == f"Q0APD-10>APURFD,TCPIP*:!485 .  N/0021 .  E[via {reflector_name()} A", sent
    assert sent == [first], sent


def test_interlink_not_reported(aprsis):
    """A station heard over the URF interlink (module I, from urfd-b) is not reported: the
    reflector it talks on does that. Module I reports here (Modules = ABI): a station on
    urfd-a's I is sent, and the linked one reaches urfd-a's last heard with its locator.
    The reload changed Modules: the object goes out again at once, with I."""
    mark = len(aprsis.lines())
    with ini_changed("[APRS]\nModules = ABI\n"):
        obj = aprsis.wait_for(lambda l: l.startswith(OBJECT_SRC) and "&Modules ABI" in l, 5, mark)
        start = len(aprsis.lines())
        dstar_gps("Q0APO", "I", [gpsa_line("Q0APO-9>API51,DSTAR*:!4851.50N/00217.70E>")])
        local = wait_position(aprsis, start)
        mid = len(aprsis.lines())
        dstar_gps("Q0APN", "I", [gpsa_line("Q0APN-9>API51,DSTAR*:!4851.50N/00217.70E>")], host=HOST_B)
        heard = lh_entry(HOST, "Q0APN")
        linked = wait_position(aprsis, mid, 5.0)
        save("interlink_not_reported", {"object": obj, "local": local, "linked": linked, "heard": heard,
                                        "sent": positions(aprsis, start)})
    assert obj, "no object with Modules ABI after the reload"
    assert local == f"Q0APO-10>APURFD,TCPIP*:!485 .  N/0021 .  E[via {reflector_name()} I", local
    assert heard and heard.get("locator") == GPS_LOCATOR, heard
    assert linked is None, linked


PASSCODE = "13023"


def aprs_server():
    """[APRS] Server of urfd-a as it runs: 172.30.0.100:14580, its subnet moved in a parallel
    stack (the stack's urfd.ini has the address)."""
    section = None
    with open(stack_ini()) as f:
        for line in f:
            s = line.strip()
            m = re.fullmatch(r"\[([^\]]+)\]", s)
            if m:
                section = m.group(1)
            elif section == "APRS" and re.match(r"Server\s*=", s):
                return s.split("=", 1)[1].split("#")[0].strip()
    raise AssertionError("no [APRS] Server in urfd-a's urfd.ini")


def ws_messages(timeout=5.0):
    """The raw text of the WebSocket's (:10102) first messages: initial_connect and state_snapshot."""
    import asyncio
    import websockets

    async def go():
        texts = []
        async with websockets.connect(f"ws://{HOST}:10102", open_timeout=timeout) as ws:
            end = time.monotonic() + timeout
            while time.monotonic() < end and len(texts) < 2:
                texts.append(await asyncio.wait_for(ws.recv(), timeout))
        return texts
    return asyncio.run(go())


def test_admin_status(aprsis):
    """The admin status says APRS is connected, to which server and how many packets went out;
    the passcode is nowhere in the reply."""
    admin, end = Admin(HOST), time.monotonic() + 10
    raw = admin.cmd("status")
    while not raw.get("aprs", {}).get("connected") and time.monotonic() < end:
        time.sleep(0.5)
        raw = admin.cmd("status")
    text = json.dumps(raw)
    aprs = raw.get("aprs", {})
    save("admin_status", {"aprs": aprs, "passcode_in_reply": PASSCODE in text})
    assert raw.get("status") == "ok", raw
    assert aprs.get("enabled") is True, aprs
    assert aprs.get("connected") is True, aprs
    assert re.fullmatch(r"172\.30\.\d+\.100:14580", aprs.get("server", "")), aprs
    assert aprs.get("server") == aprs_server(), aprs
    assert aprs.get("sent", 0) >= 1, aprs
    assert isinstance(aprs.get("last_sent"), int), aprs
    assert PASSCODE not in text, "the passcode is in the admin status"


def test_dashboard_flag(aprsis):
    """The WebSocket's modules: A and B report to APRS-IS, C does not; the top-level "aprs" says
    it is connected; the passcode is in no message."""
    texts = ws_messages()
    msgs = [json.loads(t) for t in texts]
    init = next((m["payload"] for m in msgs if m.get("event_type") == "initial_connect"), None)
    assert init is not None, [m.get("event_type") for m in msgs]
    mods = {m["name"]: m for m in init["modules"]}
    save("dashboard_flag", {"aprs": init.get("aprs"), "modules": {k: v.get("aprs") for k, v in mods.items()},
                            "passcode_in_messages": any(PASSCODE in t for t in texts)})
    assert mods["A"].get("aprs") is True, mods["A"]
    assert mods["B"].get("aprs") is True, mods["B"]
    assert mods["C"].get("aprs") is False, mods["C"]
    assert init.get("aprs") == {"connected": True}, init.get("aprs")
    assert not any(PASSCODE in t for t in texts), "the passcode is in a WebSocket message"


def test_reconnect(aprsis):
    """The server drops urfd-a: it logs in again within 10 s (the first login reset its backoff
    to 5 s), and the next position arrives."""
    logins = len([l for l in aprsis.lines() if l.startswith("user ")])
    mark = len(aprsis.lines())
    aprsis.drop_clients()
    again = aprsis.wait_for(lambda l: l.startswith("user "), 10, mark)
    time.sleep(0.5)
    start = len(aprsis.lines())
    dmr_gps(1234105, "A")
    got = wait_position(aprsis, start)
    save("reconnect", {"logins_before": logins, "login": again, "position": got})
    assert again and LOGIN.fullmatch(again), again
    assert got == f"Q0APE-10>APURFD,TCPIP*:!485 .  N/0021 .  E[via {reflector_name()} A", got


def test_reload_disable(aprsis):
    """[APRS] Enable = false and a SIGHUP close the connection; a position is not sent.
    Enable = true is put back (and reloaded) at the end."""
    with ini_changed("[APRS]\nEnable = false\n"):
        end = time.monotonic() + 5
        while aprsis.connections() and time.monotonic() < end:
            time.sleep(0.1)
        conns = aprsis.connections()
        start = len(aprsis.lines())
        dmr_gps(1234106, "A")
        got = aprsis.wait_for(lambda l: True, 5, start)
        save("reload_disable", {"connections": conns, "sent": aprsis.lines()[start:]})
    assert conns == 0, conns
    assert got is None, got
