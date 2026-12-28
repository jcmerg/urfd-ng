"""An OpenBridge (OBP) peer: the other end of urfd's [OpenBridge] link, server to server.

Written from the peers' sources (HBlink3 hblink.py OPENBRIDGE, HBlink4 hblink4/hblink.py
_handle_openbridge_packet/_obp_build_egress, FreeDMR hblink.py OPENBRIDGE), not from
urfd's OpenBridgeProtocol.cpp.

No login. Every packet is a 53 byte MMDVM DMRD (slot bit clear, the sender's network
ID in bytes 11-14) plus its authentication:

    classic   DMRD(53) + HMAC-SHA1(passphrase, DMRD)                         73 bytes
    FreeDMR   'DMRE' + DMRD[4:53] + BER + RSSI + version(5) + time_ns(8, BE)
              + source server(4) + source repeater(4) + hops(1)              73 bytes
              + keyed BLAKE2b(digest 16) over those 73                        89 bytes
              version 4: no source repeater, 69 + 16 = 85 bytes
              key: the passphrase cut or NUL padded to 20 bytes (FreeDMR config.py)
    BCKA + HMAC-SHA1('BCKA')                      keepalive, FreeDMR every 10 s
    BCVE + ver + HMAC-SHA1(ver)                   version, every 60 s (the HMAC covers the byte only)
    BCSQ + tg(3) + stream id(4) + HMAC(first 11)  source quench: stop sending that stream
    BCST + HMAC-SHA1('BCST')                      stun: send nothing any more

HBlink3 and FreeDMR cut the passphrase to 20 bytes and NUL pad it (the same HMAC key as
the passphrase itself when it is shorter); HBlink4 uses it whole.

The class reuses MMDVMClient's DMRD builder and decoder (lib/clients/dmr.py): send()
wraps every DMRD in the OBP framing, handle() checks the authentication and passes
the DMRD on. Everything received is kept in self.rx_raw [(time, bytes, addr, kind, auth_ok)].
"""
import hashlib
import hmac
import struct
import time

from clients.dmr import MMDVMClient

CLASSIC, FREEDMR = "classic", "freedmr"


def key20(passphrase):
    return passphrase.encode()[:20].ljust(20, b"\0")


def sha1(key, data):
    return hmac.new(key, data, hashlib.sha1).digest()


def blake(key, data):
    return hashlib.blake2b(data, key=key, digest_size=16).digest()


class OBPPeer(MMDVMClient):
    """The peer. dialect: how it sends voice (classic DMRD or FreeDMR DMRE); it reads both."""

    name = "obp"

    def __init__(self, host, port=62035, network_id=777, passphrase="obp-secret", dialect=CLASSIC,
                 local_port=62035, tg=9001, key_mode="hblink3", keepalives=None, **kw):
        kw.setdefault("callsign", "OBP")
        super().__init__(host, port, dmrid=1234001, repeater_id=network_id, password="",
                         tg=tg, slot=1, autolink=False, local_port=local_port, **kw)
        self.network_id = network_id
        self.passphrase = passphrase
        self.dialect = dialect
        # the HMAC-SHA1 key: HBlink3/FreeDMR use the first 20 characters, HBlink4 all
        self.key_mode = key_mode
        self.keepalives = (dialect == FREEDMR) if keepalives is None else keepalives
        self.last_bcka = 0.0
        self.last_bcve = 0.0
        self.rx_raw = []
        # how the next DMRE packets go out (edge cases)
        self.dmre_version = 5
        self.age_s = 0.0               # timestamp this much in the past
        self.hops = 0                  # hops field as sent (the receiver adds one)
        self.source_server = network_id
        self.source_rptr = 0
        self.bad_auth = False          # a wrong HMAC / BLAKE2b
        self.via = None                # (ip, port): send through the relay instead
        self.peer_id = None            # bytes 11-14 as sent, None: network_id
        self.slot_bit = False          # leaves the timeslot bit as it is
        self.echo = None               # what comes in goes back: "same" stream ID or "new"

    # -- authentication ------------------------------------------------------------
    def sha1_key(self):
        return key20(self.passphrase) if self.key_mode == "hblink3" else self.passphrase.encode()

    def wrap(self, dmrd53):
        d = bytearray(dmrd53[:53])
        if not self.slot_bit:
            d[15] &= 0x7F                                       # no timeslot on the wire
        d[11:15] = struct.pack(">I", self.network_id if self.peer_id is None else self.peer_id)
        if self.dialect == CLASSIC:
            mac = sha1(self.sha1_key(), bytes(d))
            if self.bad_auth:
                mac = bytes([mac[0] ^ 0xFF]) + mac[1:]
            return bytes(d) + mac
        ts = time.time_ns() - int(self.age_s * 1e9)
        p = b"DMRE" + bytes(d[4:53]) + b"\0\0" + bytes([self.dmre_version]) + ts.to_bytes(8, "big") \
            + struct.pack(">I", self.source_server)
        if self.dmre_version > 4:
            p += struct.pack(">I", self.source_rptr)
        p += bytes([self.hops & 0xFF])
        mac = blake(key20(self.passphrase), p)
        if self.bad_auth:
            mac = bytes([mac[0] ^ 0xFF]) + mac[1:]
        return p + mac

    def control(self, opcode, data=b"", hash_opcode=True):
        body = opcode + data
        mac = sha1(key20(self.passphrase), body if hash_opcode else data)
        return body + mac

    def send_control(self, opcode, data=b"", hash_opcode=True):
        self.send_raw(self.control(opcode, data, hash_opcode))

    def bcka(self):
        self.send_control(b"BCKA")

    def bcve(self, version=5):
        self.send_control(b"BCVE", bytes([version]), hash_opcode=False)

    def bcsq(self, tg, sid):
        self.send_control(b"BCSQ", tg.to_bytes(3, "big") + sid)

    def bcst(self):
        self.send_control(b"BCST")

    # -- sending -------------------------------------------------------------------
    def send_raw(self, data):
        self.sock.sendto(data, self.via or self.addr)

    def send(self, data, addr=None):
        if data[:4] == b"DMRD":
            data = self.wrap(data)
        self.send_raw(data)

    # -- link ----------------------------------------------------------------------
    def connect(self, timeout=5.0):
        self.start()
        if self.keepalives:
            self.bcka()
            self.bcve()
            self.last_bcka = self.last_bcve = time.monotonic()
        return self

    def disconnect(self):
        time.sleep(0.1)
        self.stop()

    def login(self, timeout=3.0):
        return "ok"

    def tick(self):
        if not self.keepalives:
            return
        now = time.monotonic()
        if now - self.last_bcka >= 10:
            self.last_bcka = now
            self.bcka()
        if now - self.last_bcve >= 60:
            self.last_bcve = now
            self.bcve()

    # -- receiving -----------------------------------------------------------------
    def check(self, data):
        """(kind, auth ok, dmrd53 or None, extra) of one datagram from urfd."""
        k20 = key20(self.passphrase)
        full = self.passphrase.encode()
        ok_sha = lambda body, mac: mac in (sha1(k20, body), sha1(full, body))
        if data[:4] == b"DMRD" and len(data) == 73:
            return "DMRD", ok_sha(data[:53], data[53:]), data[:53], {}
        if data[:4] == b"DMRE" and len(data) >= 56:
            ver = data[55]
            n = 89 if ver > 4 else 85
            if len(data) != n:
                return "DMRE", False, None, {"len": len(data), "ver": ver}
            ok = blake(k20, data[:n - 16]) == data[n - 16:]
            extra = {"ver": ver, "ber": data[53], "rssi": data[54],
                     "time_ns": int.from_bytes(data[56:64], "big"),
                     "source_server": int.from_bytes(data[64:68], "big")}
            if ver > 4:
                extra["source_rptr"] = int.from_bytes(data[68:72], "big")
                extra["hops"] = data[72]
            else:
                extra["hops"] = data[68]
            return "DMRE", ok, b"DMRD" + data[4:53], extra
        if data[:4] in (b"BCKA", b"BCST") and len(data) == 24:
            return data[:4].decode(), ok_sha(data[:4], data[4:]), None, {}
        if data[:4] == b"BCVE" and len(data) == 25:
            return "BCVE", ok_sha(data[4:5], data[5:]), None, {"ver": data[4]}
        if data[:4] == b"BCSQ" and len(data) == 31:
            return "BCSQ", ok_sha(data[:11], data[11:]), None, {"tg": int.from_bytes(data[4:7], "big"),
                                                                 "sid": data[7:11].hex()}
        return data[:4].decode(errors="replace"), False, None, {"len": len(data)}

    def handle(self, data, addr):
        kind, ok, dmrd, extra = self.check(data)
        self.rx_raw.append((time.monotonic(), bytes(data), addr, kind, ok, extra))
        if dmrd is not None and ok:
            self.handle_dmrd(dmrd + b"\0\0")
            if self.echo:
                sid = dmrd[16:20] if self.echo == "same" else bytes([dmrd[16] ^ 0x5A]) + dmrd[17:20]
                self.send(dmrd[:16] + sid + dmrd[20:] + b"\0\0")

    def received(self, *kinds, since=0.0):
        return [r for r in self.rx_raw if r[0] >= since and (not kinds or r[3] in kinds)]
