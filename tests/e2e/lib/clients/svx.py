"""SvxLink node (ReflectorLogic) talking to an SvxReflector, protocol V2.

Written from SvxLink's ReflectorMsg.h / ReflectorLogic.cpp as known:

TCP: every message is a 4 byte big-endian length + payload; payload starts with
the 16 bit message type, fields are big-endian, strings and vectors carry a 16
bit length prefix, std::set<uint32_t> a 16 bit count.

    MsgHeartbeat        1
    MsgProtoVer         5   major(16) minor(16)
    MsgProtoVerDowngrade 6  major(16) minor(16)
    MsgAuthChallenge   10   nonce(vector<u8>, 20 bytes)
    MsgAuthResponse    11   callsign(string) digest(vector<u8>) = HMAC-SHA1(key=password, msg=nonce)
    MsgAuthOk          12
    MsgError           13   message(string)
    MsgServerInfo     100   reserved(16) client_id(16) nodes(vector<string>) codecs(vector<string>)
    MsgNodeList       101   nodes(vector<string>)
    MsgNodeJoined     102   callsign(string)
    MsgNodeLeft       103   callsign(string)
    MsgTalkerStart    104   tg(32) callsign(string)
    MsgTalkerStop     105   tg(32) callsign(string)
    MsgSelectTG       106   tg(32)
    MsgTgMonitor      107   tgs(set<u32>)
    MsgNodeInfo       111   json(string)

UDP (V2): type(16) client_id(16) seq(16) + payload
    MsgUdpHeartbeat     1
    MsgUdpAudio       101   audio(vector<u8>) = one OPUS packet
    MsgUdpFlushSamples 102
    MsgUdpAllSamplesFlushed 103

SvxLink sends its heartbeats every 10 s (TCP) and 15 s (UDP); this client does
the same from the receive thread unless keepalive=False.

urfd encodes OPUS at 8 kHz / 20 ms; SvxLink itself encodes at its internal 16 kHz
rate. send_pcm() encodes at `enc_rate` (default 16000, like SvxLink), received
packets are stored as they came and decoded at 8 kHz (OPUS decodes any packet at
any rate), so Capture codec 'opus' works for both.
"""
import hashlib
import hmac
import json
import socket
import struct
import threading
import time

import numpy as np

import audio
from base import UdpClient, ConnectError, Pacer

# TCP
HEARTBEAT, PROTO_VER, PROTO_VER_DOWNGRADE = 1, 5, 6
AUTH_CHALLENGE, AUTH_RESPONSE, AUTH_OK, ERROR = 10, 11, 12, 13
SERVER_INFO, NODE_LIST, NODE_JOINED, NODE_LEFT = 100, 101, 102, 103
TALKER_START, TALKER_STOP, SELECT_TG, TG_MONITOR = 104, 105, 106, 107
NODE_INFO = 111
# UDP
U_HEARTBEAT, U_AUDIO, U_FLUSH, U_ALL_FLUSHED = 1, 101, 102, 103

TCP_NAMES = {1: "heartbeat", 5: "proto_ver", 6: "proto_ver_downgrade", 10: "auth_challenge",
             12: "auth_ok", 13: "error", 100: "server_info", 101: "node_list", 102: "node_joined",
             103: "node_left", 104: "talker_start", 105: "talker_stop"}


def p16(v):
    return struct.pack(">H", v & 0xFFFF)


def p32(v):
    return struct.pack(">I", v & 0xFFFFFFFF)


def pstr(s):
    b = s.encode() if isinstance(s, str) else bytes(s)
    return p16(len(b)) + b


class Reader:
    def __init__(self, data, pos=2):
        self.d, self.p = data, pos

    def u16(self):
        v = struct.unpack_from(">H", self.d, self.p)[0]
        self.p += 2
        return v

    def u32(self):
        v = struct.unpack_from(">I", self.d, self.p)[0]
        self.p += 4
        return v

    def bytes_(self):
        n = self.u16()
        v = self.d[self.p:self.p + n]
        if len(v) != n:
            raise ValueError("short")
        self.p += n
        return v

    def str_(self):
        return self.bytes_().decode(errors="replace")

    def strs(self):
        return [self.str_() for _ in range(self.u16())]


class SvxClient(UdpClient):
    codec = "opus"
    name = "svx"

    def __init__(self, host, port=5300, callsign="DL1AAA", module=None, password="secret",
                 tg=None, monitor=(), proto=(2, 0), node_info=None, keepalive=True,
                 enc_rate=16000, bitrate=20000, **kw):
        super().__init__(host, port, callsign=callsign, module=module or "", **kw)
        self.password = password
        self.tg = tg if tg is not None else 0
        self.monitor_tgs = set(monitor)
        self.proto = proto
        self.node_info = node_info if node_info is not None else {
            "sw": "SvxLink", "swVer": "e2e-1.0", "nodeLocation": "e2e test bench",
            "qth": [{"name": "Testlab", "rx": {"Rx1": {"name": "RxSite"}},
                     "tx": {"Tx1": {"name": "TxSite"}}}]}
        self.keepalive_tcp = self.keepalive_udp = keepalive
        self.enc_rate = enc_rate
        self.bitrate = bitrate
        self.tcp = None
        self.tcp_lock = threading.Lock()
        self.tcp_thread = None
        self.client_id = None
        self.server_nodes = []
        self.codecs = []
        self.udp_seq = 0
        self.events = []            # (monotonic, name, fields...) of TCP messages and UDP control
        self.ev_cond = threading.Condition()
        self.closed = False         # server closed the TCP connection
        self.error = None           # text of MsgError
        self.talker = {}            # tg -> callsign of the current talker
        self.flushes = 0
        self.all_flushed = 0
        self.udp_rx_hb = 0
        self.last_tcp_tx = self.last_udp_tx = 0.0

    # -- TCP -----------------------------------------------------------------
    def tcp_send(self, payload):
        with self.tcp_lock:
            if self.tcp is None:
                return False
            try:
                self.tcp.sendall(p32(len(payload)) + payload)
            except OSError as e:
                self.debug(f"tcp send failed: {e}")
                return False
        self.last_tcp_tx = time.monotonic()
        return True

    def _recv_exact(self, n, deadline=None):
        buf = b""
        while len(buf) < n:
            if deadline is not None:
                left = deadline - time.monotonic()
                if left <= 0:
                    raise socket.timeout()
                self.tcp.settimeout(left)
            chunk = self.tcp.recv(n - len(buf))
            if not chunk:
                raise EOFError()
            buf += chunk
        return buf

    def _recv_frame(self, deadline=None):
        n = struct.unpack(">I", self._recv_exact(4, deadline))[0]
        return self._recv_exact(n, deadline) if n else b""

    def _event(self, name, **f):
        with self.ev_cond:
            self.events.append((time.monotonic(), name, f))
            self.ev_cond.notify_all()
        self.debug(f"{name} {f}")

    def wait_event(self, name, timeout=5.0, since=0.0, **match):
        """First event `name` after `since` whose fields match; None on timeout."""
        end = time.monotonic() + timeout
        with self.ev_cond:
            while True:
                for t, n, f in self.events:
                    if n == name and t >= since and all(f.get(k) == v for k, v in match.items()):
                        return dict(f, t=t)
                left = end - time.monotonic()
                if left <= 0:
                    return None
                self.ev_cond.wait(left)

    def events_named(self, name, since=0.0):
        with self.ev_cond:
            return [dict(f, t=t) for t, n, f in self.events if n == name and t >= since]

    # -- connect / disconnect -------------------------------------------------
    def connect(self, timeout=5.0):
        deadline = time.monotonic() + timeout
        try:
            self.tcp = socket.create_connection((self.host, self.port), timeout=timeout)
        except OSError as e:
            raise ConnectError(f"tcp connect: {e}")
        self.tcp.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.tcp_send(p16(PROTO_VER) + p16(self.proto[0]) + p16(self.proto[1]))
        try:
            while True:
                msg = self._recv_frame(deadline)
                if len(msg) < 2:
                    continue
                t = struct.unpack_from(">H", msg)[0]
                r = Reader(msg)
                if t == AUTH_CHALLENGE:
                    nonce = r.bytes_()
                    digest = hmac.new(self.password.encode(), nonce, hashlib.sha1).digest()
                    self.tcp_send(p16(AUTH_RESPONSE) + pstr(self.callsign) + pstr(digest))
                elif t == AUTH_OK:
                    self._event("auth_ok")
                elif t == SERVER_INFO:
                    r.u16()
                    self.client_id = r.u16()
                    self.server_nodes = r.strs()
                    self.codecs = r.strs()
                    self._event("server_info", client_id=self.client_id, nodes=self.server_nodes,
                                codecs=self.codecs)
                    break
                elif t == ERROR:
                    self.error = r.str_()
                    raise ConnectError(f"MsgError: {self.error}")
                elif t == PROTO_VER_DOWNGRADE:
                    v = (r.u16(), r.u16())
                    self._event("proto_ver_downgrade", major=v[0], minor=v[1])
                    raise ConnectError(f"protocol downgrade to {v[0]}.{v[1]} requested")
                else:
                    self._event(TCP_NAMES.get(t, f"tcp_{t}"), raw=msg.hex())
        except (socket.timeout, EOFError, OSError) as e:
            self._close_tcp()
            if isinstance(e, ConnectError):
                raise
            raise ConnectError(f"login failed: {type(e).__name__} {e}" + (f" ({self.error})" if self.error else ""))
        except ConnectError:
            self._close_tcp()
            raise

        # like ReflectorLogic::handleMsgServerInfo: node info, monitor, select TG, UDP heartbeat
        self.tcp.settimeout(0.2)
        if self.node_info:
            self.tcp_send(p16(NODE_INFO) + pstr(json.dumps(self.node_info)))
        self.send_monitor(self.monitor_tgs)
        if self.tg:
            self.select_tg(self.tg)
        self.start()
        self.tcp_thread = threading.Thread(target=self._tcp_loop, daemon=True, name="svx-tcp")
        self.tcp_thread.start()
        self.udp_heartbeat()
        # the server answers the UDP heartbeat: proves the UDP path
        t0 = time.monotonic()
        while time.monotonic() - t0 < max(1.0, deadline - t0) and not self.udp_rx_hb:
            time.sleep(0.02)
        if not self.udp_rx_hb:
            self.debug("no UDP heartbeat answer")
        return True

    def _close_tcp(self):
        with self.tcp_lock:
            if self.tcp is not None:
                try:
                    self.tcp.close()
                except OSError:
                    pass
                self.tcp = None

    def disconnect(self):
        self._close_tcp()
        self.stop()
        if self.tcp_thread:
            self.tcp_thread.join(timeout=2)

    def abort(self):
        """Drop the connection without anything else (node crash / network loss)."""
        with self.tcp_lock:
            if self.tcp is not None:
                try:
                    self.tcp.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
                except OSError:
                    pass
        self.disconnect()

    # -- TCP receive thread ----------------------------------------------------
    def _tcp_loop(self):
        buf = b""
        while self.running and self.tcp is not None:
            try:
                chunk = self.tcp.recv(65536)
            except socket.timeout:
                continue
            except (OSError, AttributeError):
                break
            if not chunk:
                self.closed = True
                self._event("tcp_closed")
                break
            buf += chunk
            while len(buf) >= 4:
                n = struct.unpack_from(">I", buf)[0]
                if len(buf) < 4 + n:
                    break
                msg, buf = buf[4:4 + n], buf[4 + n:]
                try:
                    self._tcp_msg(msg)
                except Exception as e:
                    self.debug(f"tcp msg error {e!r} {msg[:16].hex()}")
        if self.running and not self.closed:
            self.closed = True
            self._event("tcp_closed")

    def _tcp_msg(self, msg):
        if len(msg) < 2:
            return
        t = struct.unpack_from(">H", msg)[0]
        r = Reader(msg)
        if t == HEARTBEAT:
            self._event("heartbeat")
        elif t in (TALKER_START, TALKER_STOP):
            tg = r.u32()
            cs = r.str_()
            if t == TALKER_START:
                self.talker[tg] = cs
                # UDP audio and TCP messages come on different sockets/threads: the
                # first packets of a talk may be handled before its talker start
                with self.lock:
                    if (self.cur is not None and tg == self.tg and
                            (not self.cur.src or time.monotonic() - self.cur.t_start < 0.3)):
                        self.cur.src = cs
            else:
                self.talker.pop(tg, None)
            self._event(TCP_NAMES[t], tg=tg, callsign=cs)
        elif t in (NODE_JOINED, NODE_LEFT):
            self._event(TCP_NAMES[t], callsign=r.str_())
        elif t == NODE_LIST:
            self._event("node_list", nodes=r.strs())
        elif t == ERROR:
            self.error = r.str_()
            self._event("error", text=self.error)
        else:
            self._event(TCP_NAMES.get(t, f"tcp_{t}"), raw=msg[:32].hex())

    # -- TG handling -------------------------------------------------------------
    def select_tg(self, tg):
        self.tg = tg
        return self.tcp_send(p16(SELECT_TG) + p32(tg))

    def send_monitor(self, tgs):
        self.monitor_tgs = set(tgs)
        tgs = sorted(self.monitor_tgs)
        return self.tcp_send(p16(TG_MONITOR) + p16(len(tgs)) + b"".join(p32(t) for t in tgs))

    def tcp_heartbeat(self):
        return self.tcp_send(p16(HEARTBEAT))

    # -- UDP -------------------------------------------------------------------
    def udp_send(self, type_, payload=b""):
        hdr = p16(type_) + p16(self.client_id or 0) + p16(self.udp_seq)
        self.udp_seq = (self.udp_seq + 1) & 0xFFFF
        self.send(hdr + payload)
        self.last_udp_tx = time.monotonic()

    def udp_heartbeat(self):
        self.udp_send(U_HEARTBEAT)

    def tick(self):
        if self.client_id is None:
            return
        now = time.monotonic()
        if self.keepalive_tcp and now - self.last_tcp_tx >= 10:
            self.tcp_heartbeat()
        if self.keepalive_udp and now - self.last_udp_tx >= 15:
            self.udp_heartbeat()

    def handle(self, data, addr):
        if len(data) < 6:
            return
        t, cid, seq = struct.unpack_from(">HHH", data)
        if t == U_HEARTBEAT:
            self.udp_rx_hb += 1
        elif t == U_AUDIO:
            n = struct.unpack_from(">H", data, 6)[0]
            frame = bytes(data[8:8 + n])
            with self.lock:
                need = self.capturing and self.cur is None
            if need:
                self.rx_begin(src=self.talker.get(self.tg, ""), dst=str(self.tg))
            self.rx_frame(frame)
        elif t == U_FLUSH:
            self.flushes += 1
            self._event("udp_flush")
            self.rx_end()
            self.udp_send(U_ALL_FLUSHED)
        elif t == U_ALL_FLUSHED:
            self.all_flushed += 1
            self._event("udp_all_flushed")
        else:
            self._event(f"udp_{t}", raw=data[:16].hex())

    # -- transmit ----------------------------------------------------------------
    def encode_pcm(self, pcm):
        import opuslib
        from scipy.signal import resample_poly
        pcm = np.asarray(pcm, dtype=np.int16)
        rate = self.enc_rate
        if rate != audio.FS:
            x = resample_poly(pcm.astype(float), rate // audio.FS, 1)
            pcm = np.clip(np.round(x), -32768, 32767).astype(np.int16)
        n = rate // 50
        if len(pcm) % n:
            pcm = np.concatenate([pcm, np.zeros(n - len(pcm) % n, dtype=np.int16)])
        enc = opuslib.Encoder(rate, 1, opuslib.APPLICATION_VOIP)
        enc.bitrate = self.bitrate
        enc.complexity = 10
        return [enc.encode(pcm[i:i + n].tobytes(), n) for i in range(0, len(pcm), n)]

    def send_pcm(self, pcm, flush=True, stop_after=None, on_frame=None, **kw):
        """Encode, then send paced at 20 ms; MsgUdpFlushSamples at the end.
        stop_after: frames to send before stopping (simulated loss of the rest);
        on_frame(i): called before frame i (to trigger actions mid transmission)."""
        frames = self.encode_pcm(pcm)
        if stop_after is not None:
            frames = frames[:stop_after]
        pacer = Pacer(0.02)
        for i, f in enumerate(frames):
            if on_frame is not None and on_frame(i) is False:
                return i
            self.udp_send(U_AUDIO, pstr(f))
            pacer.wait()
        if flush:
            self.udp_send(U_FLUSH)
        return len(frames)
