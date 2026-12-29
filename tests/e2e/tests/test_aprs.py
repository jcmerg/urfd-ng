"""Group aprs: urfd-a's [APRS] upload to a pretend APRS-IS server in the runner.

Stack: E2E_VARIANT=aprs (config-variants/aprs): urfd-a logs in as N0CALL-10 to the runner on
port 14580, modules A (precision 3, the default) and B (exact, YSF and M17 too) report, the
reflector is an object. tools/aprs_run.sh runs these tests and sends urfd-a a SIGHUP when a
test asks for one (APRS_CTL), so it connects at once instead of after its backoff; a test that
changes [APRS] rewrites the stack's urfd.ini (out/stacks/<stack>/config/urfd-a, which urfd-a
mounts) and puts it back. Each test uses a station of its own (the DMR ones Q0APA ... in
dmrid.dat): a station reports at most once a minute. The stations send silence (DMR, D-Star)
or zeros (M17), no vocoder is needed. The last tests are the positions DMR radios send as data to
the number 262999. Results: /e2e/out/results/aprs/<test>.json.
"""
import contextlib
import json
import os
import re
import struct
import sys
import time

import pytest

sys.path.insert(0, "/e2e/tools")
from base import Admin, env_host, last_heard_list  # noqa: E402
from clients.dmr import MMDVMClient, data_message, load_dmrid  # noqa: E402
from clients.dmr_master import DmrMaster  # noqa: E402
from clients.dmr_text import ACK, NACK_CRC, Radio, confirmed, motorola, response, udp  # noqa: E402
from clients.dstar import DExtraClient, NULL_AMBE, gpsa_line, nmea_line  # noqa: E402
from clients.m17 import M17Client  # noqa: E402
from clients.service import ServiceClient  # noqa: E402
from clients.ysf import YSFClient, DMR_SILENCE  # noqa: E402
from fake_aprsis import FakeAprsIs  # noqa: E402
from reload import Reload  # noqa: E402

HOST = env_host("URFD_A")
HOST_B = env_host("URFD_B")
OUT = "/e2e/out/results/aprs"
RELOAD = Reload(os.environ.get("APRS_CTL", ""))
sighup, ini_changed = RELOAD.sighup, RELOAD.ini_changed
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
    """The stations' packets from line 'start' on: no login, no filter, no object of the reflector."""
    return [line for line in srv.lines()[start:] if not line.startswith(("user ", "#", OBJECT_SRC))]


def wait_position(srv, start, timeout=10.0):
    return srv.wait_for(lambda l: not l.startswith(("user ", "#", OBJECT_SRC)), timeout, start)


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
    dstar_gps("Q0APS", "A", [gpsa_line("Q0APS-9>API51,DSTAR*:!4851.50N/00217.70E>")])
    want = f"Q0APS-10>APURFD,TCPIP*:!485 .  N/0021 .  E[via {reflector_name()} A"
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
    with open(RELOAD.ini()) as f:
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
    end = time.monotonic() + 20         # the reload is done
    while not aprsis.connections() and time.monotonic() < end:
        time.sleep(0.1)
    assert aprsis.connections()


# ------------------------------------------------------------------ positions as data (Numbers)

NUMBER = 262999
NET_RADIO = 1234014                               # DL1NNN, on the simulated network
PLACE = (-12.34567, -45.67891)                    # made up, 12 20.74 S, 45 40.73 W
PLACE_APRS = "1220.74S/04540.73W["
# any of these in a log, a list or a message would be the place
PLACE_TEXTS = ("12.345", "45.678", "1220.7", "4540.7", "12 20", "45 40")
REQUEST = "22047fffffff"
REGISTER = bytes.fromhex("000cf020") + b"\x071234567" + bytes(2)


def start_request(seconds):
    interval = bytes([seconds]) if seconds < 128 else bytes([0x80 | seconds >> 7, seconds & 0x7F])
    body = bytes.fromhex(REQUEST + "5462573431") + interval
    return bytes([0x09, len(body)]) + body


STOP_REQUEST = bytes.fromhex("0f06" + REQUEST)


def coordinates(place=PLACE):
    lat = round(abs(place[0]) * 2 ** 31 / 90) | (0x80000000 if place[0] < 0 else 0)
    return struct.pack(">II", lat, round(place[1] * 2 ** 32 / 360) & 0xFFFFFFFF)


def report(request=REQUEST, place=PLACE):
    """as an R7 has it: a point with 314.7 m, 11 m/s, 270 degrees and a vertical speed"""
    body = bytes.fromhex(request) + b"\x69" + coordinates(place) + bytes.fromhex("823a5d6c0b025687704003")
    return bytes([0x0D, len(body)]) + body


class DataRadio(Radio):
    """An R7 at a hotspot: compressed headers, it confirms and answers what it gets."""

    def __init__(self, hotspot, me=None):
        super().__init__(hotspot, NUMBER, me=me)
        self.heard = []                           # (port, data) or ("text", text), without repeats

    def data(self, port, payload, damaged=False):
        """one packet; the answer to it (the code of the response) once it is there, None: none came"""
        index = {4005: b"\x61\x61", 4001: b"\x5f\x5f"}[port]
        bursts = confirmed(self.me, NUMBER, b"\x12\x34\x01" + index + payload, self.ns, sap=3, preambles=3)
        if damaged:
            dt, burst = bursts[-1]
            bursts[-1] = dt, bytes(b ^ 0x5A for b in burst[:12]) + burst[12:]
        self.send(bursts)
        if not damaged:
            self.ns = (self.ns + 1) % 8
        return self.serve(lambda: False, 4.0, response_ends=True)

    def serve(self, done, timeout=25.0, response_ends=False):
        """takes what comes until done() or a response, and answers it as the radio does"""
        end = time.monotonic() + timeout
        while time.monotonic() < end and not done():
            p = self.wait(0.2)
            if not p:
                continue
            if "response" in p:
                if response_ends:
                    return p["response"]
                continue
            if p.get("tms_ack"):
                self.respond(p)
                continue
            self.respond(p)
            if "text" in p:
                self.heard.append(("text", p["text"].strip()))
                self.ack_text(p)
                continue
            user = p["data"][28:]
            self.heard.append((p["port"], user))
            if p["port"] == 4001 and user[0] == 0x09:
                self.send(confirmed(self.me, NUMBER, b"\x12\x34\x01\x5f\x5f" + bytes.fromhex("0b07" + REQUEST + "38"), self.ns, sap=3, preambles=3))
                self.ns = (self.ns + 1) % 8
        return None

    def expects(self, *want, timeout=25.0):
        """exactly these come next, and what follows from the answers to them"""
        self.serve(lambda: len(self.heard) >= len(want), timeout)
        self.serve(lambda: False, 1.0)
        got, self.heard = self.heard, []
        assert got == list(want), got

    def command(self, text, answer, *requests):
        """a text to the number: its answer, and what the radio is asked for then"""
        self.write(text, motorola, preambles=3)
        self.expects(("text", answer), *requests)


@contextlib.contextmanager
def data_radio(dmrid, me=None):
    hs = MMDVMClient(HOST, dmrid=dmrid, callsign="N0CALL", password="secret", autolink=False)
    hs.connect()
    hs.start_capture()
    try:
        yield DataRadio(hs, me)
    finally:
        hs.disconnect()


def wait_log(srv, text, start, timeout=5.0):
    return srv.wait_for(lambda l: text in l, timeout, start)


@pytest.fixture(scope="module")
def network(aprsis):
    net = DmrMaster(62041, NET_RADIO, 9101)
    assert net.login(30) == "ok"
    net.start_capture()
    yield net
    net.close()


@pytest.fixture
def no_place_told():
    """No position in urfd's log, on the WebSocket, in the admin answers and beside urfd.ini."""
    yield
    admin = Admin(HOST)
    found = [t for source in ([RELOAD.ask("logs urfd-a-1")], ws_messages(), [json.dumps(admin.cmd(c)) for c in ("aprs_list", "status", "log", "services_status")],
                              [aprs_dat()]) for text in source for t in PLACE_TEXTS if t in text]
    assert not found, found


def aprs_dat():
    path = os.path.join(os.path.dirname(RELOAD.ini()), "aprs.dat")
    if not os.path.exists(path):
        return ""
    with open(path) as f:
        return f.read()


def listed(dmrid):
    return next((s for s in Admin(HOST).cmd("aprs_list")["stations"] if s["dmrid"] == dmrid), None)


def test_data_radio(aprsis, no_place_told):
    """A radio registers (its first try is damaged), is asked for its position and sends it: exact on
    APRS-IS with course, speed and altitude, and the same to the service with "position". Its texts
    change interval, SSID, comment; APRS OFF stops the requests and the reports of its calls on a
    module, holds over a restart of urfd and against the operator."""
    name = reflector_name()
    with ServiceClient(HOST, "map", "e2e-map-0123456789") as maps, ServiceClient(HOST, "texts", "e2e-texts-0123456789") as others:
        with data_radio(1234109) as r:
            assert r.data(4005, REGISTER, damaged=True) == NACK_CRC
            assert r.data(4005, REGISTER) == ACK
            r.expects((4005, bytes.fromhex("0002bf01")), (4001, start_request(300)))
            mark = len(aprsis.lines())
            assert r.data(4001, bytes.fromhex("0b08" + REQUEST + "3710")) == ACK      # no fix yet, the request runs
            r.expects(timeout=4)
            assert r.data(4001, bytes.fromhex("0b08" + REQUEST + "3716")) == ACK      # it still has an earlier one
            r.expects((4001, STOP_REQUEST), (4001, start_request(300)))
            assert r.data(4001, bytes.fromhex("0d08" + REQUEST + "3710")) == ACK      # no fix yet
            assert r.data(4001, report(), damaged=True) == NACK_CRC
            assert not positions(aprsis, mark)
            assert r.data(4001, report()) == ACK
            assert wait_position(aprsis, mark) == f"Q0API-10>APURFD,TCPIP*:!{PLACE_APRS}270/021/A=001032via {name}"
            m = maps.wait("position", 3)
            assert m and m["from"] == {"id": 1234109, "call": "Q0API-10"} and m["precision"] == 0 and set(m) == {"type", "from", "lat", "lon", "precision"}, m
            assert abs(m["lat"] - PLACE[0]) < 1e-4 and abs(m["lon"] - PLACE[1]) < 1e-4, m

            assert r.data(4001, report(place=(PLACE[0] + 0.0001, PLACE[1]))) == ACK      # it has not moved: only the log has it
            log = [l for l in Admin(HOST).cmd("log", lines=200)["lines"] if "Q0API-10 (1234109): its position" in l]
            assert len(log) == 1 and log[0].endswith("goes out, from MMDVM"), log
            dmr_gps(1234109, "B", repeater_id=1234102)      # the same station from elsewhere: not sent, and the log says why
            time.sleep(1)
            log = [l for l in Admin(HOST).cmd("log", lines=200)["lines"] if "Q0API-10 (1234109): its position" in l]
            assert len(log) == 2 and re.search(r"from a call on module B does not go out, it was sent \d+ s ago from MMDVM$", log[1]), log

            r.command("APRS", f"APRS on, every 5 min, Q0API-10, via {name}")
            r.command("aprs int 10", f"APRS on, every 10 min, Q0API-10, via {name}", (4001, STOP_REQUEST), (4001, start_request(600)))
            r.command("APRS SSID 7", f"APRS on, every 10 min, Q0API-7, via {name}")
            r.command("APRS TXT On the road", "APRS on, every 10 min, Q0API-7, On the road")
            mark = len(aprsis.lines())
            assert r.data(4001, report()) == ACK
            assert wait_position(aprsis, mark) == f"Q0API-7>APURFD,TCPIP*:!{PLACE_APRS}270/021/A=001032On the road"

            r.command("APRS OFF", "APRS off", (4001, STOP_REQUEST))
            time.sleep(1)
            assert json.loads(aprs_dat())["stations"]["1234109"] == {"station": {"on": False, "interval": 600, "ssid": 7, "text": "On the road"}}
        assert not [m for _, m in others.messages if m["type"] == "position"], others.messages

    admin = Admin(HOST)
    assert admin.cmd("aprs_set", dmrid=1234109, on=True, interval=900)["status"] == "ok"
    s = listed(1234109)
    assert (s["on"], s["on_by"], s["interval"], s["interval_by"], s["call"], s["admin"]) == (False, "station", 900, "admin", "Q0API", True), s
    logins = len(aprsis.lines())
    RELOAD.ask("term")
    assert aprsis.wait_for(lambda l: l.startswith("user "), 30, logins), "urfd did not come back"
    time.sleep(1)
    mark = len(aprsis.lines())
    with data_radio(1234109) as r:
        r.command("APRS", "APRS off")
        assert r.data(4001, report()) == ACK      # it still sends: asked once more to stop
        r.expects((4001, STOP_REQUEST))
    dmr_gps(1234109, "B")
    time.sleep(1)
    assert not positions(aprsis, mark), positions(aprsis, mark)
    assert Admin(HOST).cmd("aprs_unset", dmrid=1234109)["status"] == "ok"


def test_data_others(aprsis, network, no_place_told):
    """The operator's settings before those of urfd.ini. A radio that reports by itself (unconfirmed,
    a circle, no registration) is taken and asked for nothing. An ID without a callsign is not, nor
    a position that comes over a network, nor a damaged one."""
    own = bytes.fromhex("0d0e22010151") + coordinates() + b"\x0a\0"
    unconfirmed = data_message(1234110, NUMBER, udp(1234110, NUMBER, 4001, own))
    admin = Admin(HOST)
    with data_radio(1234110) as r:
        mark = len(aprsis.lines())
        r.send(unconfirmed)
        time.sleep(2)
        assert listed(1234110)["on_by"] == "ini" and not positions(aprsis, mark)
        assert admin.cmd("aprs_set", dmrid=1234110, on=True, ssid=0, text="By the operator")["status"] == "ok"
        assert admin.cmd("aprs_set", dmrid=1234110, interval=10)["status"] == "error"
        time.sleep(3)                             # the first one has ended
        dt, burst = unconfirmed[-1]
        r.send(unconfirmed[:-1] + [(dt, bytes(b ^ 0x5A for b in burst))])
        time.sleep(4)
        assert not positions(aprsis, mark)
        r.send(unconfirmed)
        assert wait_position(aprsis, mark) == f"Q0APJ>APURFD,TCPIP*:!{PLACE_APRS}By the operator"
        r.serve(lambda: False, 4)
        assert not r.heard, r.heard

        # two IDs of one callsign: what is sent as data goes by the ID
        mark = len(aprsis.lines())
        assert admin.cmd("aprs_set", dmrid=1234031, on=False)["status"] == "ok"
        for dmrid in (1234031, 1234032):
            DataRadio(r.hotspot, me=dmrid).send(data_message(dmrid, NUMBER, udp(dmrid, NUMBER, 4001, own)))
            time.sleep(2)
            assert len(positions(aprsis, mark)) == dmrid - 1234031, positions(aprsis, mark)
        assert positions(aprsis, mark)[0].startswith("DL1VVV-10>")
        assert admin.cmd("aprs_unset", dmrid=1234031)["status"] == "ok"

        mark = len(aprsis.lines())
        stranger = DataRadio(r.hotspot, me=1234190)
        assert stranger.data(4005, REGISTER) is None
        network.send_data(NUMBER, data_message(NET_RADIO, NUMBER, udp(NET_RADIO, NUMBER, 4001, own)))
        time.sleep(2)
        assert not positions(aprsis, mark), positions(aprsis, mark)
    assert admin.cmd("aprs_default", on=False)["status"] == "ok"
    assert admin.cmd("aprs_list")["default"] == {"on": False, "on_by": "admin", "interval": 300, "interval_by": "ini"}
    assert admin.cmd("aprs_default")["status"] == admin.cmd("aprs_unset", dmrid=1234110)["status"] == "ok"
    log = RELOAD.ask("logs urfd-a-1")
    assert "to 262999, registration, dropped: the ID has no callsign" in log


def test_data_texts(aprsis, network):
    """A text to the number that is no command goes to the network as it came, the network's answer
    and its text to the radio; a command does not. Without the network the answer is the list of
    commands. Without Numbers the network gets the registration, as before."""
    def at_network():
        return [(p["dt"], p["burst"]) for p in network.data_packets() if (p["src"], p["dst"]) == (1234111, NUMBER)]

    def settle(n):
        end = time.monotonic() + 6
        while len(at_network()) < n and time.monotonic() < end:
            time.sleep(0.05)
        time.sleep(0.5)
        return at_network()

    with data_radio(1234111) as r:
        network.raw_rx = []
        r.command("APRS INT 20", f"APRS on, every 20 min, Q0APK-10, via {reflector_name()}")
        assert not at_network()
        sent = motorola(1234111, NUMBER, "Hello network", number=9, ns=5, preambles=3)
        r.send(sent)
        assert settle(len(sent)) == sent
        network.send_data(1234111, response(NUMBER, 1234111, ACK, 5, preambles=3), src=NUMBER)
        p = r.wait()
        assert p and (p.get("response"), p["ns"]) == (ACK, 5), p
        time.sleep(4)                             # else the text belongs to the same message
        network.send_data(1234111, motorola(NUMBER, 1234111, "From the network", number=3, preambles=3), src=NUMBER)
        p = r.wait()
        assert p and p.get("text", "").strip() == "From the network", p
        network.raw_rx = []
        r.respond(p)
        assert len(settle(4)) == 4
        time.sleep(4)
        network.raw_rx = []
        r.ack_text(p)
        ack = r.wait(3)                           # none of urfd's: the network's comes below
        got = Radio(network, 1234111, me=NUMBER).got()
        assert ack is None and len(got) == 1 and got[0].get("tms_ack") and got[0]["number"] == 3, (ack, got)

        with ini_changed("[APRS]\nNumbers = -\n"):
            assert network.login(30) == "ok"
            time.sleep(4)                         # what the radio said before has ended
            network.raw_rx = []
            sent = confirmed(1234111, NUMBER, b"\x12\x34\x01\x61\x61" + REGISTER, 6, sap=3, preambles=3)
            r.send(sent)
            assert settle(len(sent)) == sent
        time.sleep(4)
        network.go_down()
        time.sleep(1)
        r.command("Hello again", "APRS, APRS ON, APRS OFF, APRS INT 1-60 (minutes), APRS SSID 0-15, APRS TXT <text>, APRS RESET")
        network.come_up()


def test_messages(aprsis):
    """A text that begins with a callsign goes to that station on APRS, again until it is acknowledged.
    One for the radio comes to it once and is acknowledged when the radio has it. Neither with APRS OFF.
    The log has no text of them."""
    def packet(src, to, text):
        return f"{src}>APURFD,TCPIP*::{to:<9}:{text}"

    def sent(start, *parts):
        return [l for l in aprsis.lines()[start:] if "::" in l and all(p in l for p in parts)]

    start = len(aprsis.lines())
    with data_radio(1234108) as r:
        r.write("q0apz-9 Sesame opens", motorola, preambles=3)
        line = aprsis.wait_for(lambda l: "Sesame" in l, 10, start)
        assert line, aprsis.lines()[start:]
        number = line.rsplit("{", 1)[1]
        assert line == packet("Q0APH-10", "Q0APZ-9", "Sesame opens{" + number)
        assert aprsis.wait_for(lambda l: l.startswith("#filter g/") and "/Q0APH-10" in l, 10, start), aprsis.lines()[start:]
        r.serve(lambda: False, 3)
        assert not r.heard, r.heard
        aprsis.say(f"Q0APZ-9>APRS,TCPIP*,qAC,T2TEST::Q0APH-10 :ack{number}")

        for _ in range(2):                        # the second time as if our acknowledgement was lost
            mark = len(aprsis.lines())
            aprsis.say("Q0APZ-9>APRS,TCPIP*,qAC,T2TEST::Q0APH-10 :Close it{7")
            r.serve(lambda: sent(mark, ":ack7"), 20)
            assert sent(mark, ":ack7") == [packet("Q0APH-10", "Q0APZ-9", "ack7")]
        r.expects(("text", "Q0APZ-9: Close it"))

        aprsis.say("Q0APZ-9>APRS,TCPIP*,qAC,T2TEST::Q0APH-7  :Not for this one{8")
        r.serve(lambda: False, 30)                # the first one would have been sent again
        assert not r.heard and len(sent(start, "Sesame")) == 1, (r.heard, sent(start))

        r.command("APRS OFF", "APRS off")
        mark = len(aprsis.lines())
        r.command("Q0APZ-9 Sesame", "Not sent, your APRS is off. APRS ON switches it on")
        aprsis.say("Q0APZ-9>APRS,TCPIP*,qAC,T2TEST::Q0APH-10 :Nobody home{9")
        r.serve(lambda: False, 5)
        assert not r.heard and not sent(mark), (r.heard, sent(mark))
        r.command("APRS RESET", f"APRS on, every 5 min, Q0APH-10, via {reflector_name()}")
    log = RELOAD.ask("logs urfd-a-1")
    assert "Sesame" not in log and "Close it" not in log and "taken" in log
