"""Common base for the protocol simulators (test clients) and helpers.

Every protocol client follows the same contract so the matrix tests can mix them:

    c = SomeClient(host, callsign="DL1AAA", module="A", **protocol_options)
    c.connect()                 # link/login, raises ConnectError on failure
    c.start_capture()           # from now on received voice is recorded
    c.send_pcm(pcm)             # encodes with the protocol's vocoder and transmits
                                # in real time (20 ms pacing), with header and end
    cap = c.stop_capture()      # -> Capture: decoded PCM + stream metadata
    c.disconnect()

A client runs its own receive thread (keepalives, voice). Encoding happens before
the first packet goes out, so pacing is not disturbed by the vocoder.
"""
import json
import ipaddress
import os
import socket
import threading
import time
from dataclasses import dataclass, field

import numpy as np

import audio


class ConnectError(Exception):
    pass


@dataclass
class Stream:
    """One received transmission."""
    src: str = ""                 # source callsign / id as received
    dst: str = ""                 # destination / module / tg as received
    t_start: float = 0.0          # monotonic time of the first packet
    t_end: float = 0.0            # monotonic time of the last packet
    frames: list = field(default_factory=list)   # codec frames in order (bytes) or PCM chunks
    arrivals: list = field(default_factory=list) # monotonic arrival time per frame
    ended: bool = False           # a proper end-of-stream marker arrived
    meta: dict = field(default_factory=dict)     # protocol specific (slow data text, talker alias, gps...)
    lost: int = 0                 # frames missing by sequence number, if the protocol has one


@dataclass
class Capture:
    codec: str                    # 'dstar','dmr','imbe','c2_3200','c2_1600','pcm','opus'
    streams: list                 # [Stream]

    def pcm(self, index=None):
        """Decoded PCM of one stream (default: the longest), or of all concatenated."""
        if not self.streams:
            return np.zeros(0, dtype=np.int16)
        if index is None:
            s = max(self.streams, key=lambda s: len(s.frames))
        else:
            s = self.streams[index]
        return decode_stream(self.codec, s)

    def summary(self):
        out = []
        for s in self.streams:
            gaps = np.diff(s.arrivals) * 1000 if len(s.arrivals) > 1 else np.zeros(0)
            out.append({
                "src": s.src, "dst": s.dst, "frames": len(s.frames), "ended": s.ended,
                "lost": s.lost, "duration_s": round(s.t_end - s.t_start, 2),
                "jitter_ms_p95": round(float(np.percentile(np.abs(gaps - 20), 95)), 1) if len(gaps) else None,
                "max_gap_ms": round(float(gaps.max()), 1) if len(gaps) else None,
                "meta": s.meta,
            })
        return out


def decode_stream(codec, s):
    if codec == "pcm":
        return np.concatenate(s.frames).astype(np.int16) if s.frames else np.zeros(0, dtype=np.int16)
    if codec == "opus":
        import opuslib
        dec = opuslib.Decoder(audio.FS, 1)
        out = [np.frombuffer(dec.decode(f, 160), dtype="<i2") for f in s.frames]
        return np.concatenate(out) if out else np.zeros(0, dtype=np.int16)
    return audio.decode(codec, s.frames)


class Pacer:
    """Sends at a fixed period without drift (absolute deadlines)."""

    def __init__(self, period=0.02):
        self.period = period
        self.next = time.monotonic()

    def wait(self):
        self.next += self.period
        d = self.next - time.monotonic()
        if d > 0:
            time.sleep(d)


class UdpClient:
    """Base for UDP based protocol clients: a socket, a receive thread, capture."""

    codec = "pcm"
    name = "base"

    def __init__(self, host, port, callsign="DL1AAA", module="A", local_port=0, bind="0.0.0.0"):
        self.host, self.port = host, port
        self.addr = (host, port)
        self.callsign = callsign
        self.module = module
        # an IPv6 address of the reflector: the client talks IPv6
        self.family = socket.AF_INET6 if ":" in host else socket.AF_INET
        if self.family == socket.AF_INET6 and bind == "0.0.0.0":
            bind = "::"
        self.sock = socket.socket(self.family, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind((bind, local_port))
        self.sources = set()      # addresses the packets came from (test_ipv6)
        self.sock.settimeout(0.2)
        self.running = False
        self.capturing = False
        self.streams = []
        self.cur = None           # current Stream being received
        self.lock = threading.Lock()
        self.log = []             # (time, text) for debugging
        self.rx_thread = None
        self.unknown = 0

    # -- to implement ---------------------------------------------------------
    def connect(self, timeout=5.0):
        raise NotImplementedError

    def disconnect(self):
        self.stop()

    def send_pcm(self, pcm, **kw):
        raise NotImplementedError

    def handle(self, data, addr):
        """One received datagram; voice goes through self.rx_frame/rx_end."""
        raise NotImplementedError

    # -- helpers -------------------------------------------------------------
    def send(self, data, addr=None):
        self.sock.sendto(data, addr or self.addr)

    def start(self):
        if self.running:
            return
        self.running = True
        self.rx_thread = threading.Thread(target=self._rx_loop, daemon=True, name=f"{self.name}-rx")
        self.rx_thread.start()

    def stop(self):
        self.running = False
        if self.rx_thread:
            self.rx_thread.join(timeout=2)
        try:
            self.sock.close()
        except OSError:
            pass

    def _rx_loop(self):
        while self.running:
            try:
                data, addr = self.sock.recvfrom(65536)
            except socket.timeout:
                self.tick()
                continue
            except OSError:
                break
            self.sources.add(canon(addr[0]))
            try:
                self.handle(data, addr)
            except Exception as e:  # keep the thread alive, but note it
                self.debug(f"handle error: {e!r} on {data[:16].hex()}")
            self.tick()

    def tick(self):
        """Called at least every 200 ms from the receive thread (keepalives)."""
        pass

    def debug(self, text):
        self.log.append((time.monotonic(), text))
        if os.environ.get("E2E_DEBUG"):
            print(f"[{self.name} {self.callsign}] {text}", flush=True)

    # -- capture ---------------------------------------------------------------
    def start_capture(self):
        with self.lock:
            self.streams = []
            self.cur = None
            self.capturing = True

    def stop_capture(self):
        with self.lock:
            self.capturing = False
            if self.cur is not None:
                self.streams.append(self.cur)
                self.cur = None
            return Capture(self.codec, list(self.streams))

    def rx_begin(self, src="", dst="", **meta):
        with self.lock:
            if not self.capturing:
                return
            if self.cur is not None:
                self.streams.append(self.cur)
            now = time.monotonic()
            self.cur = Stream(src=src, dst=dst, t_start=now, t_end=now, meta=dict(meta))

    def rx_frame(self, frame, src="", dst=""):
        with self.lock:
            if not self.capturing:
                return
            now = time.monotonic()
            if self.cur is None:  # voice without a header: start a stream anyway
                self.cur = Stream(src=src, dst=dst, t_start=now, t_end=now)
                self.cur.meta["no_header"] = True
            self.cur.frames.append(frame)
            self.cur.arrivals.append(now)
            self.cur.t_end = now

    def rx_meta(self, **meta):
        with self.lock:
            if self.cur is not None:
                self.cur.meta.update(meta)

    def rx_end(self):
        with self.lock:
            if self.cur is not None:
                self.cur.ended = True
                self.cur.t_end = time.monotonic()
                self.streams.append(self.cur)
                self.cur = None

    def wait_quiet(self, quiet=1.0, timeout=30.0):
        """Wait until no voice arrived for `quiet` seconds (and a stream ended or never began)."""
        t0 = time.monotonic()
        while time.monotonic() - t0 < timeout:
            with self.lock:
                last = self.cur.t_end if self.cur else (self.streams[-1].t_end if self.streams else 0)
                busy = self.cur is not None
            if not busy and time.monotonic() - max(last, t0) >= quiet:
                return True
            if busy and time.monotonic() - last >= quiet + 1.0:
                return True   # stream without an end marker
            time.sleep(0.05)
        return False


# ---------------------------------------------------------------- admin socket

class Admin:
    """urfd's JSON admin socket (TCP, one JSON object per line)."""

    # the user goes along everywhere: a urfd without [Admin] User (urfd-b) ignores it
    def __init__(self, host, port=10101, password="e2e-admin", user="admin"):
        self.host, self.port, self.password, self.user = host, port, password, user
        self.token = None

    def _call(self, obj):
        with socket.create_connection((self.host, self.port), timeout=5) as s:
            s.sendall((json.dumps(obj) + "\n").encode())
            buf = b""
            while True:
                chunk = s.recv(65536)
                if not chunk:
                    break
                buf += chunk
                try:
                    return json.loads(buf.decode())
                except ValueError:
                    continue
            return json.loads(buf.decode()) if buf else None

    def login(self):
        r = self._call({"cmd": "auth", "user": self.user, "password": self.password})
        self.token = (r or {}).get("token")
        return r

    def cmd(self, cmd, **kw):
        if self.token is None:
            self.login()
        return self._call({"cmd": cmd, "token": self.token, **kw})


def canon(addr):
    """An IP address in its canonical text form (as recvfrom gives it), else as it is."""
    try:
        return str(ipaddress.ip_address(addr))
    except ValueError:
        return addr


def env_host(name="URFD_A"):
    return os.environ.get(name, "172.30.0.10")


def last_heard_list(host, timeout=5.0):
    """The last heard list of urfd's WebSocket (:10102) snapshot, newest first."""
    import asyncio
    import websockets

    def find(o):
        if isinstance(o, dict):
            if "last_heard" in o:
                return o["last_heard"]
            for v in o.values():
                r = find(v)
                if r is not None:
                    return r
        return None

    async def go():
        async with websockets.connect(f"ws://{host}:10102", open_timeout=timeout) as ws:
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                lh = find(json.loads(await asyncio.wait_for(ws.recv(), timeout)))
                if lh is not None:
                    return lh
        return []
    return asyncio.run(go())


def last_heard(host, callsign, timeout=5.0):
    """The callsign's entry of the last heard list in urfd's WebSocket (:10102) snapshot."""
    for e in last_heard_list(host, timeout):
        if e.get("callsign", "").strip() == callsign:
            return e
    return None
