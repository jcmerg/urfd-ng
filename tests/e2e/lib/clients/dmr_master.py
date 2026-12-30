"""A simulated DMR master (Homebrew protocol) that a connection of urfd's [MMDVMClient] logs in to.

One master takes one connection, on a port of its own; several connections need several of them.
It sends and records DMRD packets as MMDVMClient of dmr.py does, with the framing made there,
independent of urfd's encoder: send_pcm, send_frames, send_data, start_capture, raw_rx. What it
sends carries the repeater ID of the connection.

    RPTL<id> -> RPTACK<salt:4>, RPTK<id><sha256(salt+pw)> -> RPTACK<id>,
    RPTC<id><config> -> RPTACK<id>, RPTO<id><options> -> RPTACK<id>, RPTPING<id> -> MSTPONG<id>
"""
import hashlib
import os
import struct
import threading
import time

from clients.dmr import MMDVMClient


class DmrMaster(MMDVMClient):
    name = "master"

    def __init__(self, port, dmrid, tg, slot=2, password="secret"):
        """dmrid: the station that talks there; tg, slot: of its group calls."""
        super().__init__("0.0.0.0", port, dmrid=dmrid, tg=tg, slot=slot, password=password, local_port=port,
                         duplex=True, autolink=False)
        self.salt = os.urandom(4)
        self.up = threading.Event()     # urfd is logged in
        self.refuse = False             # answers no login
        self.echo = None                # what comes in goes back: "same" stream ID or "new"
        self.logins = 0
        self.options = ""

    def login(self, timeout=30.0):
        """waits for urfd's login (it tries every 10 s)"""
        self.start()
        if not self.up.wait(timeout):
            return "timeout"
        time.sleep(0.3)
        return "ok"

    def go_down(self):
        """closes the connection and answers no login until come_up()"""
        self.refuse = True
        self.up.clear()
        self.send(b"MSTCL" + self._id())

    def come_up(self):
        self.refuse = False

    def disconnect(self):
        """stays there for the next test, urfd stays logged in"""

    def close(self):
        self.stop()

    def tick(self):
        pass

    def handle(self, data, addr):
        if data.startswith(b"DMRD") and len(data) >= 53:
            self.handle_dmrd(data)
            if self.echo:
                sid = data[16:20] if self.echo == "same" else bytes([data[16] ^ 0x5A]) + data[17:20]
                self.send(data[:16] + sid + data[20:])
            return
        if data.startswith(b"RPTPING"):
            self.send(b"MSTPONG" + data[7:11] if self.up.is_set() else b"MSTNAK" + data[7:11], addr)
            return
        if data.startswith(b"RPTCL"):
            self.up.clear()
            return
        if self.refuse:
            return
        self.addr = addr
        if data.startswith(b"RPTL"):
            self.up.clear()
            self.repeater_id = struct.unpack(">I", data[4:8])[0]
            self.send(b"RPTACK" + self.salt)
        elif data.startswith(b"RPTK"):
            good = data[8:40] == hashlib.sha256(self.salt + self.password.encode()).digest()
            self.send((b"RPTACK" if good else b"MSTNAK") + self._id())
        elif data.startswith(b"RPTC"):
            self.send(b"RPTACK" + self._id())
        elif data.startswith(b"RPTO"):
            self.options = data[8:].decode(errors="replace")
            self.send(b"RPTACK" + self._id())
            self.logins += 1
            self.up.set()
        else:
            self.unknown += 1


class SharedMaster(DmrMaster):
    """One master that several connections of urfd log in to: use() picks the one it talks to."""

    def __init__(self, *args, **kw):
        super().__init__(*args, **kw)
        self.links = {}     # repeater ID -> address

    def use(self, repeater_id, timeout=30.0):
        """from here on this connection, once it is logged in"""
        end = time.monotonic() + timeout
        while repeater_id not in self.links:
            assert time.monotonic() < end, f"{repeater_id} is not logged in"
            time.sleep(0.05)
        self.addr, self.repeater_id = self.links[repeater_id], repeater_id

    def handle(self, data, addr):
        if data.startswith(b"RPTPING"):
            known = addr in self.links.values()
            self.send((b"MSTPONG" if known else b"MSTNAK") + data[7:11], addr)
        elif data.startswith(b"DMRD"):
            if addr == self.addr:
                super().handle(data, addr)
        elif data.startswith(b"RPTCL"):
            self.links = {i: a for i, a in self.links.items() if a != addr}
        else:
            super().handle(data, addr)
            if data.startswith(b"RPTO"):
                self.links[struct.unpack(">I", data[4:8])[0]] = addr
