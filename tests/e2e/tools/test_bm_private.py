"""tools/bm_private.py against the simulated master of lib/clients/dmr_master.py, on localhost.
Needs no urfd and no Docker (python3 -m pytest tools/test_bm_private.py; numpy and pytest)."""
import os
import subprocess
import sys
import threading

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "lib"))
os.environ.setdefault("E2E_DIR", os.path.join(HERE, ".."))

from clients.dmr import DT_TERMINATOR_WITH_LC, FT_DATASYNC, split_voice_burst  # noqa: E402
from clients.dmr_master import DmrMaster  # noqa: E402

ME, HOTSPOT, PORT = 1234567, 123456701, 62931


class Parrot(DmrMaster):
    """answers a call as 9990 does: it plays back what it got, as how (private, group, cut)"""

    def __init__(self, port, how="private", password="secret"):
        super().__init__(port, 9990, ME, password=password)
        self.how, self.frames = how, []

    def handle(self, data, addr):
        super().handle(data, addr)
        if not (data.startswith(b"DMRD") and len(data) >= 53) or not self.how:
            return
        flags = data[15]
        if (flags >> 4) & 3 != FT_DATASYNC:
            self.frames += split_voice_burst(data[20:53])[0]
        elif flags & 0x0F == DT_TERMINATOR_WITH_LC:
            frames, self.frames = self.frames, []
            threading.Thread(target=self.answer, args=(frames,), daemon=True).start()

    def answer(self, frames):
        self.send_frames(frames, tg=ME, src=9990, slot=2, private=self.how != "group", terminator=self.how != "cut")


def run(tmp_path, master, mode=0o600, password="secret", *args):
    conf = tmp_path / "bm.conf"
    conf.write_text(f"# test\nmaster = 127.0.0.1\nport = {PORT}\nhotspot_id = {HOTSPOT}\ndmr_id = {ME}\n"
                    f"callsign = N0CALL\npassword = {password}\n")
    conf.chmod(mode)
    return subprocess.run([sys.executable, os.path.join(HERE, "bm_private.py"), "--config", str(conf),
                           "--seconds", "1", "--wait", "2", *args], capture_output=True, text=True, timeout=60)


@pytest.fixture
def master():
    made = []

    def make(**kw):
        m = Parrot(PORT, **kw)
        m.start()
        made.append(m)
        return m
    yield make
    for m in made:
        m.close()


def test_answered(tmp_path, master):
    m = master()
    r = run(tmp_path, m)
    assert r.returncode == 0 and r.stdout.startswith("ok: "), r.stdout + r.stderr
    assert "frames" in r.stdout and "secret" not in r.stdout + r.stderr


def test_password_refused(tmp_path, master):
    r = run(tmp_path, master(), password="wrong")
    assert r.returncode == 1 and "login refused at RPTK" in r.stdout and "wrong" not in r.stdout + r.stderr, r.stdout


def test_no_answer(tmp_path, master):
    r = run(tmp_path, master(how=None))
    assert r.returncode == 1 and "no answer within 2 s" in r.stdout, r.stdout


def test_group_call_instead(tmp_path, master):
    r = run(tmp_path, master(how="group"))
    assert r.returncode == 1 and "group call" in r.stdout, r.stdout


def test_no_terminator(tmp_path, master):
    r = run(tmp_path, master(how="cut"))
    assert r.returncode == 1 and "without a terminator" in r.stdout, r.stdout


@pytest.mark.parametrize("mode", [0o640, 0o604, 0o644])
def test_open_permissions_refused(tmp_path, master, mode):
    m = master()
    r = run(tmp_path, m, mode)
    assert r.returncode == 2 and "chmod 600" in r.stdout and "secret" not in r.stdout + r.stderr, r.stdout
    assert m.repeater_id != HOTSPOT     # it did not even log in
