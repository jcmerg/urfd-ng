"""A text service: it sends each text back with who it came from. Good for testing, and the start
for a service of your own.

In urfd.ini, with [Private] Enable = true:

    [Service.echo]
    Token = <at least 16 characters, for example from: openssl rand -hex 16>
    Allow = text
    Numbers = 9990100
    Name = TEXTBOT

The number is one that no station has. M17 radios write to the Name. Then

    URFD_TOKEN=<token> python3 echo.py ws://127.0.0.1:10102/service echo

A text "Test 1" to 9990100 comes back as "Echo: Test 1 (N0CALL, DMR)".
The same text of a radio within 30 seconds counts as its repeat and gets no second answer.
"""
import time

from urfd_service import Service, main

ANSWER = "Echo: "


class Echo(Service):
    def on_text(self, message):
        text, station = message["text"].strip(), message["from"]
        # our own answer, sent back by a program or a radio that answers by itself: no end otherwise
        if text.startswith(ANSWER):
            return
        word = text.lower()
        if word == "help":
            self.answer(message, "help, ping, time, anything else comes back")
        elif word == "ping":
            self.answer(message, "pong")
        elif word == "time":
            self.answer(message, time.strftime("%H:%M:%S"))
        else:
            self.answer(message, f"{ANSWER}{text} ({station['call'] or station['id']}, {station['mode']})")


if __name__ == "__main__":
    main(Echo)
