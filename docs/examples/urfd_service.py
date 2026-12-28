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
import time

from websockets.exceptions import ConnectionClosed, InvalidHandshake
from websockets.sync.client import connect


class Service:
    """Its on_... functions are called one after the other, while one runs nothing else comes in."""

    def __init__(self, url, name, token):
        self.url, self.name, self.token = url, name, token
        self.ws = None
        self.ref = 0            # counts what we send, a result names it
        self.welcome = {}       # what urfd says at the login: numbers, allow, ...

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
                self.welcome = {}
                with connect(self.url) as self.ws:
                    self.ws.send(json.dumps({"type": "hello", "version": 1, "service": self.name, "token": self.token}))
                    ticked = time.monotonic()
                    while True:
                        try:
                            self._message(self.ws.recv(timeout=1))
                        except TimeoutError:
                            pass
                        if self.welcome and time.monotonic() - ticked >= 1:
                            ticked = time.monotonic()
                            self.on_tick()
            except ConnectionClosed as e:
                why = e.rcvd.reason if e.rcvd else "connection lost"    # urfd says why
            except (OSError, InvalidHandshake) as e:
                why = str(e)
            print(f"{self.name}: {why}, next try in 5 s", flush=True)
            time.sleep(5)

    def _message(self, data):
        if isinstance(data, bytes):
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
        elif kind == "access":
            self.on_access(message)
        elif kind == "credential":
            self.on_credential(message)
        elif kind == "error":
            print(f"error on {message.get('ref')}: {message['reason']}", flush=True)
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
