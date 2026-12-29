"""A bulletin: once a week it fetches an audio file and transmits it on a module, in pieces, so that
stations can break in between. It waits while somebody talks and goes on afterwards.

In urfd.ini (the module needs a tcd; Numbers, text and [Private] Enable = true only for --ask):

    [Service.bulletin]
    Token = <at least 16 characters, for example from: openssl rand -hex 16>
    Allow = announce,text
    Callsign = N0CALL
    Modules = A
    Numbers = 9990102

Then, for each Sunday at 19:00 (needs ffmpeg):

    URFD_TOKEN=<token> python3 bulletin.py ws://127.0.0.1:10102/service bulletin \\
        --file https://example.org/bulletin.mp3 --module A --day sun --time 19:00

A file that was already transmitted is left out: --state keeps the checksum of the last one. With
--ask 1234567 that station first gets a text and the bulletin starts only when it answers START;
STOP ends it, also in the middle. --analog is for a recording of FM, with noise in its pauses. A
MaxTx of the module has to be longer than a piece. The operator ends it with Stop on the admin page.
"""
import argparse
import datetime
import hashlib
import http.client
import subprocess
import urllib.request
from array import array

from urfd_service import FRAME, Service, main

DAYS = ["mon", "tue", "wed", "thu", "fri", "sat", "sun"]
SECOND = 16000                              # bytes
LATE = datetime.timedelta(hours=1)          # without a connection at its time it still starts so long after


def pieces(pcm, seconds):
    """The audio in pieces of up to that length, each ends at the quietest place near its end."""
    out = []
    while len(pcm) > seconds * SECOND:
        end = seconds * SECOND
        begin = end - min(10 * SECOND, end // 4 // FRAME * FRAME)
        samples = array("h", pcm[begin:end])
        loud = [sum(map(abs, samples[n:n + FRAME // 2])) for n in range(0, len(samples), FRAME // 2)]
        pause = min(range(len(loud) - 9), key=lambda n: sum(loud[n:n + 10]))    # of 0.2 s
        cut = begin + (pause + 5) * FRAME
        out.append(pcm[:cut])
        pcm = pcm[cut:]
    return out + [pcm] if pcm else out


class Bulletin(Service):
    def setup(self, args):
        if not args.now and None in (args.day, args.time):
            raise SystemExit("--day and --time, or --now")
        self.args = args
        self.seen = datetime.datetime.now()     # up to here no start was missed
        self.left = []          # the pieces still to come, the first one maybe on the air
        self.free = False       # the module
        self.on_air = None      # ref, then the number of the piece on the air
        self.asked = None       # until when we wait for START

    def on_welcome(self):
        self.free, self.on_air = False, None    # a piece that was on the air comes again
        if self.asked:
            self.send_text(self.args.ask, self.question)    # it may have been lost with the connection

    def on_tick(self):
        now = datetime.datetime.now()
        if self.args.now:
            self.args.now, self.once = False, True
            self.begin()
        elif self.args.time and not self.left:
            for day in (now.date(), now.date() - datetime.timedelta(days=1)):   # LATE may reach over midnight
                start = datetime.datetime.combine(day, self.args.time)
                if day.weekday() == self.args.day and max(self.seen, now - LATE) < start <= now:
                    self.begin()
        self.seen = now
        if self.asked and now > self.asked:
            self.finish("no answer, left out")
        self.next()

    once = False                # --now: ends after it

    def begin(self):
        """Nothing else happens until the file is here and decoded."""
        try:
            with urllib.request.urlopen(self.args.file, timeout=30) as f:
                data = f.read()
            digest = hashlib.sha256(data).hexdigest()
            if not self.once and digest == self.last():
                return self.finish("the file is the one of the last time, left out")
            pcm = subprocess.run(["ffmpeg", "-loglevel", "error", "-i", "pipe:0", "-f", "s16le", "-ar", "8000", "-ac", "1", "pipe:1"],
                                 input=data, stdout=subprocess.PIPE, check=True).stdout
        except (OSError, http.client.HTTPException, subprocess.CalledProcessError) as e:
            return self.finish(f"no file: {e}")
        self.digest = digest
        self.left = pieces(pcm, self.args.piece)
        if not self.left:
            return self.finish("no audio in the file")
        if self.args.ask:
            self.asked = datetime.datetime.now() + datetime.timedelta(minutes=self.args.wait)
            self.question = f"Bulletin on module {self.args.module}, {len(pcm) // SECOND // 60 + 1} min: START or STOP?"
            self.send_text(self.args.ask, self.question)

    def last(self):
        try:
            with open(self.args.state) as f:
                return f.read().strip()
        except FileNotFoundError:
            return None

    def next(self):
        if self.left and self.free and self.on_air is None and not self.asked:
            with open(self.args.state, "w") as f:
                f.write(self.digest + "\n")
            self.on_air = self.announce(self.args.module, self.left[0], self.args.analog)

    def finish(self, how):
        print(f"bulletin: {how}", flush=True)
        self.left, self.asked = [], None
        if self.once:
            raise SystemExit

    def on_module_free(self, message):
        if message["module"] == self.args.module:
            self.free = message["free"]
            self.next()

    def on_announce_state(self, message):
        if message["state"] == "up":
            self.on_air = message["call"]
            if not self.left:       # STOP was faster
                return self.end_announcement(self.on_air)
            print(f"bulletin: on the air, {len(self.left)} to go", flush=True)
        elif message["state"] == "busy":
            self.on_air, self.free = None, False
        elif self.left:
            self.on_air = None
            if "reason" in message:
                return self.finish("ended: " + message["reason"])
            del self.left[0]
            if not self.left:
                self.finish("done")
        else:
            self.on_air = None      # after STOP

    def on_error(self, message):
        super().on_error(message)
        if self.on_air is not None and message.get("ref") == self.on_air:
            self.on_air = None
            self.finish("not possible")

    def on_text(self, message):
        station, word = message["from"], message["text"].strip().upper()
        if station["id"] != self.args.ask or not self.left or (station["auth"] != "login" and not self.args.any_login):
            return
        if word == "START" and self.asked:
            self.asked = None
            self.next()
        elif word == "STOP":
            if self.on_air in self.playing:
                self.end_announcement(self.on_air)
            self.finish("stopped by text")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description="Transmits an audio file on a module, once a week.")
    p.add_argument("--file", required=True, help="its address, https://... or file:///...")
    p.add_argument("--module", required=True, help="one of the service's Modules")
    p.add_argument("--day", type=lambda s: DAYS.index(s.lower()), help="mon, tue, ... sun")
    p.add_argument("--time", type=datetime.time.fromisoformat, help="HH:MM of this computer's clock")
    p.add_argument("--piece", type=int, default=150, help="seconds, at most (150)")
    p.add_argument("--analog", action="store_true", help="the file is a recording of FM: tcd takes its noise away")
    p.add_argument("--ask", type=int, metavar="ID", help="the DMR ID of the station that has to answer START")
    p.add_argument("--wait", type=float, default=15, help="minutes to wait for it (15)")
    p.add_argument("--any-login", action="store_true", help="take its answer also when its hotspot has no password of its own")
    p.add_argument("--state", default="bulletin.last", help="file with the checksum of the last bulletin (bulletin.last)")
    p.add_argument("--now", action="store_true", help="at once and also an old file, then end")
    main(Bulletin, p)
