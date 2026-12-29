"""Decides who may listen and talk, from a file, and asks the operator where the file says so. It
can check the passwords of hotspots and nodes as well.

In urfd.ini:

    [Service.gate]
    Token = <at least 16 characters, for example from: openssl rand -hex 16>
    Allow = access,text,credentials
    Numbers = 9990101          # text: the operator gets the questions from this number

    [Access]
    Backend = api
    Service = gate
    Rule1 = N0CALL             # your own station gets in without this program, too

    [Credentials]
    Backend = api
    Service = gate

Without --ask leave out text and Numbers, without passwords.json credentials and [Credentials].
Numbers needs [Private] Enable = true. Then

    URFD_TOKEN=<token> python3 gate.py ws://127.0.0.1:10102/service gate --ask 1234567

gate.json (gate.json.example shows one) has the rules, the first one that fits counts and nobody
gets in without one:

    who             DMR ID, callsign without a suffix, a beginning as "DL1*", or "*"
    mode            the protocol as in [Access], several with commas: "M17,MMDVM" (SVX for the
                    SVXServer); "*" when missing
    modules         letters, "-" for private calls and texts; "*" when missing
    listen, talk    "yes" (when missing), "no" or "ask" for the operator
    until           UTC, "2030-01-10T18:00"

It is read again when it changes, and what changed counts at once. An open question stands on the
terminal. With --ask the station with that ID gets it as a text and answers YES 12 or NO 12. That
counts for a day or until this program starts again, and only from a station whose own hotspot
logged in with its ID and its own password: anyone can send with a foreign ID. A rule in the file
for that station answers it too. While a question is open the station is out, also one that was
linked. "login" in a question: that hotspot is logged in with a password of its own.

passwords.json, readable by you alone (chmod 600), since the logins need the passwords themselves:

    {"mmdvm": {"1234567": "secret"}, "svx": {"N0CALL": "secret"}}

A changed password counts once urfd has forgotten the old one: after [Credentials] CacheTTL, or
with "Flush cache" on the admin page.

The program keeps the open questions and nothing else, no list of who came when.
"""
import argparse
import calendar
import json
import os
import re
import stat
import sys
import time

from urfd_service import Service, main

DAY = 86400
OPEN = 600      # seconds urfd waits for an answer
ERRORS = (OSError, ValueError, KeyError, TypeError, AttributeError)     # of a file


def fits(who, station):
    """Whether who of a rule is this station."""
    who, names = str(who).upper(), (str(station["id"]), station["call"])
    return any(name.startswith(who[:-1]) if who.endswith("*") else name == who for name in names)


def read_rules(path):
    with open(path) as f:
        rules = json.load(f)["rules"]
    for rule in rules:
        unknown = set(rule) - {"who", "mode", "modules", "listen", "talk", "until"}
        if unknown or "who" not in rule or {rule.get("listen", "yes"), rule.get("talk", "yes")} - {"yes", "no", "ask"}:
            raise ValueError(f"no rule: {rule}")
        if "until" in rule:
            calendar.timegm(time.strptime(rule["until"], "%Y-%m-%dT%H:%M"))
    return rules


def read_passwords(path):
    if stat.S_IMODE(os.stat(path).st_mode) & 0o077:
        raise ValueError("others may read it: chmod 600")
    with open(path) as f:
        return json.load(f)


class File:
    """A file that is read again when it changes; one that cannot be read leaves the last content."""

    def __init__(self, path, read):
        self.path, self.read = path, read
        self.seen = self.state()
        self.content = read(path)

    def state(self):
        s = os.stat(self.path)
        return s.st_mtime_ns, s.st_size, s.st_ino, s.st_mode

    def changed(self):
        try:
            state = self.state()
        except OSError:
            state = None        # it is gone
        if state == self.seen:
            return False
        self.seen = state
        try:
            self.content = self.read(self.path)
            return True
        except ERRORS as e:
            print(f"{self.path}: {e!r}, the last content stays", flush=True)
            return False


class Gate(Service):
    def setup(self, args):
        self.operator = args.ask
        self.open = {}          # number of a question: (when, urfd's message)
        self.number = 0
        self.started = False
        self.passwords = None
        try:
            self.rules = File(args.rules, read_rules)
            if args.passwords or os.path.exists("passwords.json"):
                self.passwords = File(args.passwords or "passwords.json", read_passwords)
        except ERRORS as e:
            sys.exit(repr(e))

    def on_welcome(self):
        self.open.clear()
        if not self.started:
            self.revoke("*")    # the file may have changed since urfd got its answers
        self.started = True

    # ---- who may listen and talk

    def decide(self, message):
        """("yes", "no" or "ask", seconds it counts)"""
        station, now = message["from"], time.time()
        for rule in self.rules.content:
            if not fits(rule["who"], station):
                continue
            if rule.get("mode", "*") != "*" and station["mode"].lower() not in re.split(r"[, ]+", rule["mode"].lower()):
                continue
            if rule.get("modules", "*") != "*" and message["module"] not in rule["modules"].upper():
                continue
            left = DAY
            if "until" in rule:
                left = calendar.timegm(time.strptime(rule["until"], "%Y-%m-%dT%H:%M")) - now
                if left <= 0:
                    continue
            return rule.get(message["ask"], "yes"), min(DAY, int(left) + 1)
        return "no", DAY

    def answer_access(self, message):
        """Gives the answer of the file; False when the operator has to."""
        answer, seconds = self.decide(message)
        if answer == "ask":
            return False
        self.access_result(message["ref"], "allow" if answer == "yes" else "deny", seconds)
        return True

    def on_access(self, message):
        if self.answer_access(message):
            return
        self.access_result(message["ref"], "wait")
        self.number += 1
        self.open[self.number] = (time.monotonic(), message)
        station = message["from"]
        where = "make private calls" if message["module"] == "-" else f"{message['ask']} on {message['module']}"
        login = ", login" if station["auth"] == "login" else ""
        text = f"{station['call'] or station['id']} ({station['mode']}{login}) wants to {where}: YES {self.number} or NO {self.number}"
        print(text, flush=True)
        if self.operator:
            self.send_text(self.operator, text)

    def on_text(self, message):
        station = message["from"]
        words = message["text"].strip().upper().split()
        if not self.operator or station["id"] != self.operator or station["auth"] != "login":
            return
        if len(words) != 2 or words[0] not in ("YES", "NO") or not words[1].isdigit():
            self.answer(message, "YES or NO and the number of the question")
        elif int(words[1]) not in self.open:
            self.answer(message, f"{words[1]} is not open")
        else:
            _, question = self.open.pop(int(words[1]))
            self.access_result(question["ref"], "allow" if words[0] == "YES" else "deny")
            self.answer(message, f"{words[1]}: {words[0].lower()}")

    def on_tick(self):
        old = self.rules.content
        if self.rules.changed():
            new = self.rules.content
            # who stands in a rule that is new, gone or in another place
            while old and new and old[0] == new[0]:
                old, new = old[1:], new[1:]
            while old and new and old[-1] == new[-1]:
                old, new = old[:-1], new[:-1]
            for who in {str(rule["who"]) for rule in old + new}:
                self.revoke(who)
            for number, (_, question) in list(self.open.items()):
                if self.answer_access(question):
                    del self.open[number]
            print(f"{self.rules.path}: {len(self.rules.content)} rules", flush=True)
        for number, (since, _) in list(self.open.items()):
            if time.monotonic() - since > OPEN:
                del self.open[number]
        if self.passwords:
            self.passwords.changed()

    # ---- the passwords

    def on_credential(self, message):
        users = self.passwords.content.get(message["service"], {}) if self.passwords else {}
        self.credential_result(message["ref"], users.get(message["user"]))


if __name__ == "__main__":
    options = argparse.ArgumentParser(description="Who may listen and talk, for urfd's [Access]")
    options.add_argument("--ask", type=int, metavar="ID", help="the operator's DMR ID, for the questions")
    options.add_argument("--rules", default="gate.json", help="default: %(default)s")
    options.add_argument("--passwords", help="default: passwords.json when it is there")
    main(Gate, options)
