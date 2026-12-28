"""Checks by hand whether a DMR network takes private calls from a hotspot login and answers them.

It logs in to the master as a hotspot (MMDVM protocol), makes a private call of about 3 seconds
to 9990 (the parrot) on timeslot 2 and waits for the answer: a private call from 9990 to your
ID. Then it logs out, also on Ctrl-C and on errors. It logs in to a REAL network: run it by
hand, never in a test.

  python3 tools/bm_private.py --config ~/bm.conf [--seconds 3] [--wait 15]

The config file must not be readable by group or others (chmod 600 FILE); one "key = value"
per line, "#" starts a comment:

  master     = master.example.org
  port       = 62031
  hotspot_id = 123456701
  dmr_id     = 1234567
  callsign   = N0CALL
  password   = secret

Exit code 0 only when the answer came, as a private call that ended with its terminator.
Needs numpy; speech is encoded with the runner's vocoder when there is one, else the call
carries AMBE silence."""
import argparse
import os
import stat
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "lib"))
os.environ.setdefault("E2E_DIR", os.path.join(HERE, ".."))

import audio  # noqa: E402
from clients.dmr import MMDVMClient, encode_pcm  # noqa: E402

PARROT = 9990
SILENCE = bytes.fromhex("b9e881526173002a6b")      # the AMBE frame of silence, as MMDVMHost sends it
KEYS = ("master", "port", "hotspot_id", "dmr_id", "callsign", "password")
REFUSED = {"RPTL": "the hotspot ID", "RPTK": "the password", "RPTC": "the configuration packet"}


class Problem(Exception):
    pass


class Hotspot(MMDVMClient):
    def config_packet(self):
        """RPTC as urfd's [MMDVMClient] sends it, which BrandMeister takes: duplex, RX and TX
        apart, coordinates with their sign"""
        return b"RPTC" + self._id() + (
            "%-8.8s%09u%09u%02u%02u%+08.4f%+09.4f%03d%-20.20s%-19.19s%c%-124.124s%-40.40s%-40.40s" % (
                self.callsign, 430412500, 439812500, 1, 1, 0.0, 0.0, 0, "private call check",
                "private call check", "3", "", "20261203_URFD", "MMDVM_URFD_Virtual")).encode()


def read_config(path):
    try:
        mode = os.stat(path).st_mode
    except OSError as e:
        raise Problem(f"cannot read {path}: {e.strerror}")
    if mode & (stat.S_IRWXG | stat.S_IRWXO):
        raise Problem(f"{path} is readable by group or others; it has the password. Change that with: chmod 600 {path}")
    conf = {}
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#") and "=" in line:
                k, v = line.split("=", 1)
                conf[k.strip().lower()] = v.strip()
    missing = [k for k in KEYS if k not in conf]
    if missing:
        raise Problem(f"{path} lacks: {', '.join(missing)}")
    try:
        for k in ("port", "hotspot_id", "dmr_id"):
            conf[k] = int(conf[k])
    except ValueError:
        raise Problem("port, hotspot_id and dmr_id must be numbers")
    return conf


def voice(seconds):
    """AMBE frames (whole bursts) of speech, or of silence when there is no vocoder"""
    n = int(seconds * audio.FS)
    try:
        return encode_pcm(audio.load_fixture("en_male")[: n - n % (3 * audio.FRAME)]), ""
    except Exception:
        return [SILENCE] * (int(seconds * 50) // 3 * 3), " (no vocoder here: AMBE silence)"


def check(c, conf, seconds, wait):
    """Login, call, wait: (ok, text)"""
    r = c.login(timeout=5.0)
    if r != "ok":
        what, step = r.split(":")[:2]
        if what == "nak":
            return False, f"login refused at {step}: the master does not accept {REFUSED[step]}"
        return False, f"no answer to the login ({step}): wrong master or port, or the network is blocked"
    frames, note = voice(seconds)
    c.start_capture()
    c.send_frames(frames, tg=PARROT, slot=2, private=True)
    sent = time.monotonic()
    while True:
        streams = list(c.streams) + ([c.cur] if c.cur is not None else [])
        mine = [s for s in streams if s.meta.get("src_id") == PARROT]
        now = time.monotonic()
        if mine:
            a = mine[0]
            if a.ended:
                break
            if now - a.t_end > 2.0:
                return False, f"the answer began, but ended without a terminator ({len(a.frames)} frames)"
        elif now - sent > wait:
            if streams:
                m = streams[0].meta
                return False, f"no answer from {PARROT}; a call from {m.get('src_id')} to {m.get('dst_id')} came instead"
            return False, f"no answer within {wait:g} s"
        time.sleep(0.1)
    m = a.meta
    if not m["private"]:
        return False, f"{PARROT} answered with a group call to TG {m['dst_id']}, not a private call"
    if m["dst_id"] != conf["dmr_id"]:
        return False, f"{PARROT} answered with a private call to {m['dst_id']}, not to {conf['dmr_id']}"
    return True, f"ok: the private call to {PARROT} was answered, {len(a.frames)} frames, beginning {a.t_start - sent:.1f} s after ours{note}"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--config", required=True, help="file with master, port, hotspot_id, dmr_id, callsign, password")
    ap.add_argument("--seconds", type=float, default=3.0, help="length of our call (default 3)")
    ap.add_argument("--wait", type=float, default=15.0, help="seconds to wait for the answer (default 15)")
    a = ap.parse_args(argv)
    try:
        conf = read_config(a.config)
    except Problem as e:
        print(e)
        return 2
    c = Hotspot(conf["master"], conf["port"], callsign=conf["callsign"], dmrid=conf["dmr_id"],
                    repeater_id=conf["hotspot_id"], password=conf["password"], slot=2, duplex=True, autolink=False)
    try:
        ok, text = check(c, conf, a.seconds, a.wait)
    except KeyboardInterrupt:
        ok, text = False, "interrupted"
    except OSError as e:
        ok, text = False, f"cannot reach {conf['master']}:{conf['port']}: {e.strerror or e}"
    finally:
        c.disconnect()
    print(text)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
