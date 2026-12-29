"""Group service: services, [Access], texts between radios of different formats and positions to
APRS-IS together.

Runs behind tests/test_service.py in the same stack (tools/service_run.sh). [Access] and [APRS]
come with a reload; the runner is the APRS-IS server (tools/fake_aprsis.py). Texts only, no
vocoder is needed. Each test reports the position of a radio of its own: urfd sends one that did not
move again after half an hour only, so a second run needs a stack started again.
"""
import contextlib
import os
import subprocess
import sys
import threading
import time

from clients.dmr_text import ACK, Radio, motorola, standard
from clients.service import ServiceClient
from fake_aprsis import FakeAprsIs
from reload import Reload
from test_aprs import NUMBER, PLACE_APRS, REGISTER, STOP_REQUEST, DataRadio, positions, reflector_name, report, start_request
from test_private import HANG, m17_packets
from test_service import (ALICE, BOB, GRACE, HOST, SECRET, TOKENS, background, came, confirm, connected, hotspot, log_lines, m17,
                          no_text_logged, packets, result, service, wait_for, write)  # noqa: F401

RELOAD = Reload(os.environ.get("SERVICE_CTL", ""))
CAROL = 1234003
REFUSED = "dropped: the station may not talk (Access)"
REGISTERED = (4005, bytes.fromhex("0002bf01"))
APRS = f"[APRS]\nEnable = true\nCallsign = N0CALL-10\nPasscode = 13023\nServer = {os.environ.get('RUNNER_IP')}:14580\nModules = A\n"
APRS_NUMBER = f"[APRS]\nNumbers = {NUMBER}\n"


@contextlib.contextmanager
def aprs_ini(patch):
    """urfd-a with [APRS] and the patch, logged in to the runner"""
    with FakeAprsIs() as srv, RELOAD.ini_changed(APRS + patch):
        assert srv.wait_for(lambda line: line.startswith("user "), 10), "urfd-a did not log in"
        yield srv


def logins(srv):
    return len([line for line in srv.lines() if line.startswith("user ")])


def acknowledged(radio, text):
    """a text of a Motorola radio, and both acknowledgements of it"""
    radio.write(text)
    p, ack = radio.wait(), radio.wait()
    assert p and p.get("response") == ACK and ack and ack.get("tms_ack"), (p, ack)
    radio.respond(ack)


def took(radio, text):
    """a Motorola radio gets this text, and an answer to its acknowledgement"""
    confirm(radio, text)
    p = radio.wait()
    assert p and p.get("response") == ACK, p


def register(r, seconds=300):
    assert r.data(4005, REGISTER) == ACK
    r.expects(REGISTERED, (4001, start_request(seconds)))


def reports(r, srv, call, mark=0):
    """a position of the radio, at APRS-IS once"""
    assert r.data(4001, report()) == ACK
    assert wait_for(lambda: positions(srv, mark)), "no position"
    assert positions(srv, mark) == [f"{call}-10>APURFD,TCPIP*:!{PLACE_APRS}270/021/A=001032via {reflector_name()}"]


def test_deny_and_one_rule(no_text_logged):
    """Default = deny: the radio with a rule and a service write to each other, in the radio's format.
    One without a rule gets nothing through, and what the service writes to it."""
    with RELOAD.ini_changed(f"[Access]\nDefault = deny\nRule1 = {ALICE}\n"), hotspot() as h, hotspot(BOB) as other, service("status") as s:
        def refused():
            return len([line for line in log_lines(REFUSED) if f"from DL1BBB ({BOB})" in line])

        before = refused()
        alice, bob, to_alice = Radio(h, 4711), Radio(other, 4711), Radio(other, ALICE)
        bob.write(SECRET + " refused", motorola)
        to_alice.write(SECRET + " refused", motorola)
        assert wait_for(lambda: refused() == before + 2), log_lines(REFUSED)

        alice.write(SECRET, standard)
        came(s, 4711, SECRET)
        assert alice.wait()["response"] == ACK
        write(s, 4711, ALICE, "answer " + SECRET, "a")
        write(s, 4711, BOB, SECRET + " to Bob", "b")
        confirm(alice, "answer " + SECRET)
        assert result(s, "a") == ("confirmed", None)
        confirm(bob, SECRET + " to Bob")
        assert result(s, "b") == ("confirmed", None)
        assert alice.got()[-1]["port"] == 5016 and [p["port"] for p in bob.got() if "text" in p] == [4007]
        assert not s.messages and not to_alice.got() and {p["src"] for p in h.data_packets()} == {4711}


def test_one_radio_in_one_session(no_text_logged):
    """A Motorola radio on one slot: its position to APRS, a text to M17, one to a radio of the standard
    format, a command to the APRS number, and the answers of both stations."""
    with aprs_ini(APRS_NUMBER) as srv, hotspot() as h, hotspot(BOB) as other, m17() as grace:
        Radio(other, GRACE).write("so his format is known", standard)
        packets(grace, *m17_packets("DL1BBB", "DL1GGG", "so his format is known"))
        r, to_grace, to_bob, bob = DataRadio(h), Radio(h, GRACE), Radio(h, BOB), Radio(other, ALICE)
        register(r)
        reports(r, srv, "DL1AAA")

        grace.packets.clear()
        acknowledged(to_grace, SECRET + " to M17")
        packets(grace, *m17_packets("DL1AAA", "DL1GGG", SECRET + " to M17"))
        acknowledged(to_bob, SECRET + " to Bob")
        confirm(bob, SECRET + " to Bob")
        assert bob.got()[-1]["port"] == 5016
        r.command("APRS SSID 10", f"APRS on, every 5 min, DL1AAA-10, via {reflector_name()}")

        time.sleep(HANG)    # the slot is kept for an answer of the last one
        bob.write(SECRET + " from Bob", standard)
        assert bob.wait()["response"] == ACK
        took(to_bob, SECRET + " from Bob")
        assert [p["port"] for p in to_bob.got() if "text" in p] == [4007]
        time.sleep(HANG)
        grace.send_packet((SECRET + " from M17").encode() + b"\0", dst="DL1AAA")
        took(to_grace, SECRET + " from M17")

        time.sleep(2)
        r.expects(timeout=0)
        assert {p["src"] for p in h.data_packets()} == {NUMBER, GRACE, BOB}
        texts = [[p["text"].strip() for p in radio.got() if "text" in p] for radio in (to_grace, to_bob, bob)]
        assert texts == [[SECRET + " from M17"], [SECRET + " from Bob"], [SECRET + " to Bob"]], texts
        assert len(positions(srv)) == 1 and len(grace.packets) == 1


def test_reload_adds_all(no_text_logged):
    """One reload with a new service, a rule and the APRS number; who is connected stays connected."""
    deny = "[Access]\nDefault = deny\nRule1 = DL1GGG\n"
    more = f"[Access]\n+Rule2 = {BOB}\n[Service.new]\nToken = e2e-new-0123456789\nAllow = text\nNumbers = 4720\n" + APRS_NUMBER
    with aprs_ini(deny) as srv, hotspot(BOB) as h, m17() as grace, service("status") as status:
        Radio(h, 4711).write(SECRET + " refused")
        assert wait_for(lambda: any(f"from DL1BBB ({BOB}) to 4711" in line for line in log_lines(REFUSED)[-1:]))
        with RELOAD.ini_changed(more):
            assert wait_for(lambda: "new" in connected())
            with ServiceClient(HOST, "new", "e2e-new-0123456789") as new:
                radio, r = Radio(h, 4720), DataRadio(h)
                acknowledged(radio, SECRET + " new")
                came(new, 4720, SECRET + " new", BOB, "DL1BBB")
                write(new, 4720, BOB, "answer " + SECRET)
                took(radio, "answer " + SECRET)
                assert result(new) == ("confirmed", None)
                register(r)
                reports(r, srv, "DL1BBB")
                grace.send_packet(SECRET.encode() + b"\0", dst="STATUS")
                came(status, "STATUS", SECRET, GRACE, "DL1GGG", "M17", "m17", "none")
                time.sleep(5.5)     # a ping of the hotspot
                assert h.logged_in and not h.naks_after_login and time.monotonic() - h.last_pong < 6
                assert grace.linked and not status.closed and not status.messages and not new.messages
                assert logins(srv) == 1 and srv.connections() == 1


@contextlib.contextmanager
def logs_in_again(h, silence=15.0):
    """as a hotspot does whose pings nobody answers (MMDVMHost waits a minute)"""
    stop = threading.Event()

    def watch():
        while not stop.wait(0.5):
            if not h.logged_in or time.monotonic() - h.last_pong > silence:
                h.logged_in = False
                h.login()
    t = background(watch)
    try:
        yield
    finally:
        stop.set()
        t.join()


def test_restart(no_text_logged):
    """urfd starts again while a radio writes: hotspot, program and radio go on by themselves, and the
    interval the radio has set by text is still there."""
    log = open("/tmp/together.log", "w+")
    echo = subprocess.Popen([sys.executable, "/examples/echo.py", f"ws://{HOST}:10102/service", "echo"],
                            env={**os.environ, "URFD_TOKEN": TOKENS["echo"]}, stdout=log, stderr=log)
    try:
        with aprs_ini(f"[Access]\nDefault = deny\nRule1 = {CAROL}\n" + APRS_NUMBER) as srv, hotspot(CAROL) as h, logs_in_again(h):
            assert wait_for(lambda: connected()["echo"], 10)
            radio, r = Radio(h, 4713), DataRadio(h)
            on = f"APRS on, every 10 min, DL1CCC-10, via {reflector_name()}"
            r.command("APRS INT 10", on)
            register(r, 600)
            reports(r, srv, "DL1CCC")
            acknowledged(radio, SECRET)
            took(radio, f"Echo: {SECRET} (DL1CCC, DMR)")
            time.sleep(2)

            mark, seen = len(srv.lines()), len(radio.got())
            term = background(RELOAD.ask, "term")
            text = motorola(CAROL, 4713, SECRET + " again", number=7, ns=radio.ns)
            t0 = time.monotonic()
            while True:             # the radio sends it until it is acknowledged
                radio.send(text)
                p = radio.wait(4)
                if p:
                    break
                assert time.monotonic() - t0 < 60, "no answer after the restart"
            term.join()
            radio.ns = (radio.ns + 1) % 8
            assert p["response"] == ACK, p
            ack = radio.wait()
            assert ack and ack.get("tms_ack"), ack
            radio.respond(ack)
            took(radio, f"Echo: {SECRET} again (DL1CCC, DMR)")
            assert srv.wait_for(lambda line: line.startswith("user "), 30, mark), "urfd-a did not log in again"

            # its next report: urfd does not know what it was asked for, and asks again
            time.sleep(1)
            reports(r, srv, "DL1CCC", mark)
            r.expects((4001, STOP_REQUEST), (4001, start_request(600)))
            r.command("APRS", on)
            assert len([p for p in radio.got()[seen:] if "text" in p]) == 1
            assert echo.poll() is None
    finally:
        echo.terminate()
        echo.wait(5)
        log.seek(0)
        out = log.read()
    assert out.count("connected, numbers") == 2 and "Traceback" not in out and "SECRETTEXT7" not in out, out
