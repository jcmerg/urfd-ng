"""The connection of a program to urfd, shared by the examples beside this file.

A program is a service of the reflector: it has a section in urfd.ini, numbers a radio can write
to like to a station, and a token to log in with. Needs Python 3.8 and the package websockets
(pip install websockets).

A service of your own:

    from urfd_service import Service, main

    class Hello(Service):
        def on_text(self, message):
            self.answer(message, "Hello " + message["from"]["call"])

    main(Hello)

and to run it, with the token of its section in the environment, where no list of processes shows it:

    URFD_TOKEN=... python3 hello.py ws://127.0.0.1:10102/service hello

(the port is the one of [WebSocket]). It connects again by itself when urfd was restarted.
Over the internet use wss:// and a proxy with TLS in front of urfd, or a VPN.
"""
import argparse
import json
import os
import struct
import time

from websockets.exceptions import ConnectionClosed, InvalidHandshake
from websockets.sync.client import connect

FRAME = 320             # bytes of 20 ms: 160 samples, 8 kHz, 16 bit, little endian, mono
AHEAD = 1.0             # seconds of audio sent ahead of time, urfd takes up to 2


class Service:
    """Its on_... functions are called one after the other, while one runs nothing else comes in."""

    def __init__(self, url, name, token):
        self.url, self.name, self.token = url, name, token
        self.ws = None
        self.ref = 0            # counts what we send, a result names it
        self.welcome = {}       # what urfd says at the login: numbers, allow, ...
        self.playing = {}       # call: [audio, bytes of it sent, time it began, message at its end]
        self.announcing = {}    # ref: audio of an announcement that has no answer yet

    # ---- for your own service

    def on_text(self, message):
        """A station wrote: message["text"] to our number (or name) message["to"].

        message["from"] is the station: id (0 when not known), call, mode ("DMR", "M17"), via
        ("hotspot", "m17", "link" for another network) and auth. Anyone can send with a foreign ID:
        only auth "login" says that the station's own hotspot logged in with that ID and its own
        password."""

    def on_text_result(self, message):
        """What became of the text message["ref"]: message["result"] is "delivered", "confirmed" (by
        the radio), "unconfirmed" or "failed", the last two with a reason."""
        if message["result"] in ("unconfirmed", "failed"):
            print(f"text {message.get('ref')}: {message['result']}, {message.get('reason')}", flush=True)

    def on_call(self, message):
        """A station calls our number message["to"] and talks. message["call"] is the number of the
        call in all that follows, message["from"] as in on_text. The two take turns: talk after
        on_talk_end, not while the station talks."""

    def on_audio(self, call, pcm):
        """20 ms of what the station says, FRAME bytes."""

    def on_talk_start(self, message):
        """The station talks again in message["call"]. What we were playing ends."""

    def on_talk_end(self, message):
        """The station has released its key."""

    def on_played(self, call):
        """All of play() is on its way, the last second of it is still to be heard."""

    def on_call_state(self, message):
        """What became of call() message["ref"]: message["state"] is "up" (message["call"] is its
        number, now play() works; nobody has answered yet), "busy" or "unreachable" with a reason."""

    def on_call_end(self, message):
        """message["call"] is over: message["reason"] is "timeout" (20 s without talk), "hangup",
        "rejected" or "gone" (the station's hotspot or client)."""

    def on_module_free(self, message):
        """Allow = announce: may an announcement begin on message["module"]? message["free"] is False
        while somebody talks and for 5 s after it. Comes after the login and with each change."""

    def on_announce_state(self, message):
        """What became of announce(): message["state"] is "up" (message["call"] is its number), "busy"
        (not now, wait for on_module_free) or "ended". That one has a reason when it was not the end
        of the audio: "maxtx" (longer than the module allows), "operator" (stopped there), "no
        audio" or "cut". "operator" also comes when nothing is on the air, with call 0: leave out
        what was still to come."""

    def on_module_start(self, message):
        """Allow = listen: somebody talks on message["module"]. message["stream"] is the number of the
        transmission, on_audio gets it with that. message["from"] is the station: callsign and mode;
        it is missing where the reflector does not show who talks."""

    def on_module_end(self, message):
        """message["stream"] on message["module"] is over."""

    def on_error(self, message):
        """urfd did not take what we sent: message["reason"], with the ref or the call it is about."""
        about = f"on call {message['call']}" if "call" in message else f"on {message.get('ref')}"
        print(f"error {about}: {message['reason']}", flush=True)

    def on_access(self, message):
        """Allow = access: may message["from"] do message["ask"] ("listen" or "talk") on
        message["module"] ("-": private calls and texts)? mode is the protocol, as in a rule of
        [Access]. The answer is access_result, "wait" when it takes longer than a moment."""

    def on_credential(self, message):
        """Allow = credentials: the password of message["user"], who logs in to message["service"]
        ("mmdvm", "svx" or a plugin's). The answer is credential_result."""

    def on_welcome(self):
        """Logged in. urfd has forgotten what it asked before and asks again."""

    def on_tick(self):
        """About once a second while connected."""

    def setup(self, args):
        """The arguments of the command line, before the first connection."""

    # ---- what a service can do

    def send_text(self, to, text, sender=None):
        """A text to a station, by its DMR ID or its callsign, from one of our numbers (else the
        first). Gives the ref of its result."""
        self.ref += 1
        self.ws.send(json.dumps({"type": "send_text", "ref": self.ref, "from": sender or self.welcome["numbers"][0],
                                 "to": to, "text": text}))
        return self.ref

    def answer(self, message, text):
        """To the station that wrote, the way it came, from the number it wrote to."""
        station = message["from"]
        return self.send_text(station["id"] if station["mode"] == "DMR" else station["call"], text, message["to"])

    def call(self, to, sender=None):
        """Calls a station as send_text writes to it. Gives the ref for on_call_state."""
        self.ref += 1
        self.ws.send(json.dumps({"type": "call", "ref": self.ref, "from": sender or self.welcome["numbers"][0], "to": to}))
        return self.ref

    def play(self, call, pcm):
        """Talks: pcm (bytes, as in on_audio) goes out in real time while other messages come in."""
        pcm += bytes(-len(pcm) % FRAME)
        self.ws.send(json.dumps({"type": "talk_start", "call": call}))
        self.playing[call] = [pcm, 0, time.monotonic(), "talk_end"]

    def announce(self, module, pcm, analog=False):
        """Transmits pcm (as in play) on a module of ours, once urfd says "up". Gives the ref for
        on_announce_state. analog: a recording of FM, tcd takes its noise away."""
        self.ref += 1
        self.announcing[self.ref] = pcm + bytes(-len(pcm) % FRAME)
        self.ws.send(json.dumps({"type": "announce_start", "ref": self.ref, "module": module, "analog": analog}))
        return self.ref

    def end_announcement(self, call):
        """Ends it before its audio does; what urfd already has, up to a second, is still heard."""
        self.playing.pop(call, None)
        self.ws.send(json.dumps({"type": "announce_end", "call": call}))

    def hangup(self, call):
        """Ends the call at once, also what is still to be heard."""
        self.playing.pop(call, None)
        self.ws.send(json.dumps({"type": "hangup", "call": call}))

    def reject(self, call):
        """Does not take the call: what the station still says goes nowhere."""
        self.playing.pop(call, None)
        self.ws.send(json.dumps({"type": "reject", "call": call}))

    def access_result(self, ref, decision, ttl=86400):
        """decision: "allow", "deny" or "wait". urfd asks again after ttl seconds (10 to 86400)."""
        self.ws.send(json.dumps({"type": "access_result", "ref": ref, "decision": decision, "ttl": ttl}))

    def revoke(self, who, module=None):
        """Ends the answers about who (an ID, a callsign, a pattern as DL1*, or *): urfd asks again."""
        self.ws.send(json.dumps({"type": "revoke", "who": who, **({"module": module} if module else {})}))

    def credential_result(self, ref, password=None, callsign=""):
        """password None: there is no such user. An empty one lets a hotspot in with any password."""
        found = {} if password is None else {"password": password, "callsign": callsign}
        self.ws.send(json.dumps({"type": "credential_result", "ref": ref, "found": password is not None, **found}))

    # ---- the connection

    def run(self):
        """For ever: a lost connection comes back after some seconds."""
        while True:
            try:
                self.welcome, self.playing, self.announcing = {}, {}, {}
                with connect(self.url) as self.ws:
                    self.ws.send(json.dumps({"type": "hello", "version": 1, "service": self.name, "token": self.token}))
                    ticked = time.monotonic()
                    while True:
                        try:
                            self._message(self.ws.recv(timeout=0.1 if self.playing else 1))
                        except TimeoutError:
                            pass
                        self._play()
                        if self.welcome and time.monotonic() - ticked >= 1:
                            ticked = time.monotonic()
                            self.on_tick()
            except ConnectionClosed as e:
                why = e.rcvd.reason if e.rcvd else "connection lost"    # urfd says why
            except (OSError, InvalidHandshake) as e:
                why = str(e)
            print(f"{self.name}: {why}, next try in 5 s", flush=True)
            time.sleep(5)

    def _play(self):
        for call, playing in list(self.playing.items()):
            pcm, sent, began, end = playing
            while sent < len(pcm) and sent / FRAME * 0.02 < time.monotonic() - began + AHEAD:
                self.ws.send(struct.pack("<I", call) + pcm[sent:sent + FRAME])
                sent += FRAME
            playing[1] = sent
            if sent >= len(pcm):
                del self.playing[call]
                self.ws.send(json.dumps({"type": end, "call": call}))
                self.on_played(call)

    def _message(self, data):
        if isinstance(data, bytes):
            self.on_audio(struct.unpack("<I", data[:4])[0], data[4:])
            return
        message = json.loads(data)
        kind = message["type"]
        if kind == "welcome":
            self.welcome = message
            print(f"{self.name}: connected, numbers {message['numbers']}", flush=True)
            self.on_welcome()
        elif kind == "text":
            self.on_text(message)
        elif kind == "text_result":
            self.on_text_result(message)
        elif kind == "call_start":
            self.on_call(message)
        elif kind == "talk_start":
            self.playing.pop(message["call"], None)
            self.on_talk_start(message)
        elif kind == "talk_end":
            self.on_talk_end(message)
        elif kind == "call_state":
            self.on_call_state(message)
        elif kind == "call_end":
            self.playing.pop(message["call"], None)
            self.on_call_end(message)
        elif kind == "module_free":
            self.on_module_free(message)
        elif kind == "announce_state":
            pcm = self.announcing.pop(message.get("ref"), None)
            if message["state"] == "up":
                self.playing[message["call"]] = [pcm, 0, time.monotonic(), "announce_end"]
            elif message["state"] == "ended":
                self.playing.pop(message["call"], None)
            self.on_announce_state(message)
        elif kind == "module_start":
            self.on_module_start(message)
        elif kind == "module_end":
            self.on_module_end(message)
        elif kind == "access":
            self.on_access(message)
        elif kind == "credential":
            self.on_credential(message)
        elif kind == "error":
            if "call" in message and message["reason"] != "too fast":    # what we say there is over
                self.playing.pop(message["call"], None)
            self.announcing.pop(message.get("ref"), None)
            self.on_error(message)
        # anything else is of a newer urfd


def main(cls, parser=None):
    """parser: an argparse.ArgumentParser with the program's own options."""
    parser = parser or argparse.ArgumentParser()
    parser.add_argument("url", help="ws://<urfd>:<port>/service")
    parser.add_argument("service", help="its name in urfd.ini, without \"Service.\"")
    args = parser.parse_args()
    if not os.environ.get("URFD_TOKEN"):
        parser.error("the token has to be in the environment: URFD_TOKEN=<token>")
    service = cls(args.url, args.service, os.environ["URFD_TOKEN"])
    service.setup(args)
    try:
        service.run()
    except KeyboardInterrupt:
        pass
