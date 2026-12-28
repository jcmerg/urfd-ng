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
import json
import os
import sys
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

    # ---- the connection

    def run(self):
        """For ever: a lost connection comes back after some seconds."""
        while True:
            try:
                with connect(self.url) as self.ws:
                    self.ws.send(json.dumps({"type": "hello", "version": 1, "service": self.name, "token": self.token}))
                    while True:
                        self._message(self.ws.recv())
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
        elif kind == "text":
            self.on_text(message)
        elif kind == "text_result":
            self.on_text_result(message)
        elif kind == "error":
            print(f"error on {message.get('ref')}: {message['reason']}", flush=True)
        # anything else is of a newer urfd


def main(cls):
    if len(sys.argv) != 3 or not os.environ.get("URFD_TOKEN"):
        sys.exit(f"URFD_TOKEN=<token> python3 {sys.argv[0]} ws://<urfd>:<port>/service <service>")
    try:
        cls(sys.argv[1], sys.argv[2], os.environ["URFD_TOKEN"]).run()
    except KeyboardInterrupt:
        pass
