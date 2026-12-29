"""A program of the operator ([Service.<id>]) on urfd's WebSocket path /service.

    with ServiceClient(host, "status", token) as s:     # logs in, s.welcome is the answer
        s.send({"type": "send_text", ...})
        s.wait("text_result")
"""
import json
import struct
import threading
import time

import numpy as np

from websockets.exceptions import ConnectionClosed
from websockets.sync.client import connect

from base import ConnectError

PORT = 10102


class ServiceClient:
    """hello: another first message, None for no login at all; path: another path."""

    def __init__(self, host, service="", token="", port=PORT, path="/service", hello=True):
        self.url = f"ws://{host}:{port}{path}"
        self.service, self.token, self.hello = service, token, hello
        self.messages = []      # (monotonic time, message)
        self.audio = []         # (monotonic time, call, 320 bytes)
        self.closed = None      # (code, reason) once the connection is over
        self.welcome = None
        self.ws = None
        self.cv = threading.Condition()

    def __enter__(self):
        self.connect()
        return self

    def __exit__(self, *exc):
        self.disconnect()

    def connect(self, timeout=5.0):
        self.ws = connect(self.url, open_timeout=timeout, close_timeout=1, max_size=None).__enter__()
        self.rx = threading.Thread(target=self._receive, daemon=True)
        self.rx.start()
        if self.hello is None:
            return
        self.send({"type": "hello", "version": 1, "service": self.service, "token": self.token})
        self.welcome = self.wait("welcome", timeout)
        if not self.welcome:
            raise ConnectError(f"{self.service}: no welcome, closed: {self.closed}")

    def disconnect(self):
        if self.ws:
            self.ws.close()

    def _receive(self):
        try:
            while True:
                data = self.ws.recv()
                with self.cv:
                    if isinstance(data, bytes):
                        self.audio.append((time.monotonic(), struct.unpack("<I", data[:4])[0], data[4:]))
                    else:
                        self.messages.append((time.monotonic(), json.loads(data)))
                    self.cv.notify_all()
        except ConnectionClosed as e:
            with self.cv:
                self.closed = (e.rcvd.code, e.rcvd.reason) if e.rcvd else (1006, "")
                self.cv.notify_all()

    def send(self, message):
        """A dict as JSON, text and bytes as they are."""
        self.ws.send(json.dumps(message) if isinstance(message, dict) else message)

    def send_audio(self, call, pcm):
        """20 ms: 160 samples, 16 bit."""
        self.ws.send(struct.pack("<I", call) + pcm.astype("<i2").tobytes())

    def talk(self, call, pcm, ahead=1.0):
        """A whole transmission in real time, up to `ahead` seconds early."""
        self.send({"type": "talk_start", "call": call})
        self._audio(call, pcm, ahead)
        self.send({"type": "talk_end", "call": call})

    def _audio(self, call, pcm, ahead):
        t0 = time.monotonic()
        for n in range(len(pcm) // 160):
            time.sleep(max(0.0, t0 + n * 0.02 - ahead - time.monotonic()))
            self.send_audio(call, pcm[n * 160:(n + 1) * 160])

    def announce(self, module, pcm=None, ref=1, end=True, timeout=5.0, **fields):
        """announce_start, and when it is up all of pcm in real time; the answer."""
        self.send({"type": "announce_start", "ref": ref, "module": module, **fields})
        m = self.wait("announce_state", timeout, ref=ref)
        if m and m["state"] == "up" and pcm is not None:
            self._audio(m["call"], pcm, 1.0)
            if end:
                self.send({"type": "announce_end", "call": m["call"]})
        return m

    def pcm(self, call):
        """All audio of the call so far."""
        with self.cv:
            return np.frombuffer(b"".join(data for _, c, data in self.audio if c == call), dtype="<i2")

    def wait(self, kind, timeout=5.0, **fields):
        """The first message of that type with those fields, taken out of messages; None without one."""
        end = time.monotonic() + timeout
        with self.cv:
            while True:
                for i, (_, m) in enumerate(self.messages):
                    if m.get("type") == kind and all(m.get(k) == v for k, v in fields.items()):
                        return self.messages.pop(i)[1]
                left = end - time.monotonic()
                if left <= 0 or self.closed:
                    return None
                self.cv.wait(left)

    def wait_closed(self, timeout=5.0):
        """(code, reason) of the end of the connection, None when it stays."""
        with self.cv:
            self.cv.wait_for(lambda: self.closed, timeout)
            return self.closed
