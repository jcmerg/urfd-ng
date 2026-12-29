"""A pretend APRS-IS server for the aprs group (tests/test_aprs.py): TCP on 0.0.0.0:14580.

It greets with "# fake aprsis", answers the login ("user ...") with
"# logresp <call> verified, server FAKE" and, as the real servers do, sends a
comment line every 20 s. Every line a client sends is kept with its arrival time.

    srv = FakeAprsIs().start()
    srv.wait_for(lambda l: l.startswith("user "), 10)   # the line, or None
    srv.lines()          # every line so far, in order
    srv.timed()          # (time.monotonic(), line) of each
    srv.say("...")       # a line to every client
    srv.drop_clients()   # closes the connections (urfd connects again)
    srv.stop()

    python3 tools/fake_aprsis.py [port]   prints what arrives
"""
import socket
import sys
import threading
import time

KEEPALIVE = 20.0


class FakeAprsIs:
    def __init__(self, host="0.0.0.0", port=14580):
        self.addr = (host, port)
        self._lines = []                 # (monotonic, line)
        self._clients = []
        self._lock = threading.Lock()
        self._cond = threading.Condition(self._lock)
        self._sock = None
        self._run = False

    def start(self):
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._sock.bind(self.addr)
        self._sock.listen(8)
        self._sock.settimeout(0.2)
        self._run = True
        self._thread = threading.Thread(target=self._accept, daemon=True)
        self._thread.start()
        return self

    def stop(self):
        self._run = False
        self.drop_clients()
        if self._sock:
            self._thread.join()              # else the port is not free yet
            self._sock.close()
            self._sock = None

    def __enter__(self):
        return self.start()

    def __exit__(self, *a):
        self.stop()

    # -- for the tests ----------------------------------------------------------
    def lines(self):
        with self._lock:
            return [line for _, line in self._lines]

    def timed(self):
        with self._lock:
            return list(self._lines)

    def wait_for(self, pred, timeout, start=0):
        """The first line from index 'start' on for which pred(line) is true, None after timeout."""
        end = time.monotonic() + timeout
        with self._cond:
            while True:
                for _, line in self._lines[start:]:
                    if pred(line):
                        return line
                left = end - time.monotonic()
                if left <= 0:
                    return None
                self._cond.wait(left)

    def drop_clients(self):
        with self._lock:
            clients, self._clients = self._clients, []
        for c in clients:
            try:
                c.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            c.close()

    def say(self, line):
        """a line to every client"""
        with self._lock:
            clients = list(self._clients)
        for c in clients:
            self._send(c, line + "\r\n")

    def connections(self):
        with self._lock:
            return len(self._clients)

    # -- server -----------------------------------------------------------------
    def _accept(self):
        while self._run:
            try:
                c, _ = self._sock.accept()
            except (socket.timeout, OSError):
                continue
            with self._lock:
                self._clients.append(c)
            threading.Thread(target=self._serve, args=(c,), daemon=True).start()

    def _send(self, c, text):
        try:
            c.sendall(text.encode())
            return True
        except OSError:
            return False

    def _serve(self, c):
        c.settimeout(0.5)
        self._send(c, "# fake aprsis\r\n")
        buf = b""
        last = time.monotonic()
        while self._run:
            if time.monotonic() - last >= KEEPALIVE:
                last = time.monotonic()
                if not self._send(c, "# fake aprsis keepalive\r\n"):
                    break
            try:
                data = c.recv(4096)
            except socket.timeout:
                continue
            except OSError:
                break
            if not data:
                break
            buf += data
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.rstrip(b"\r").decode("utf-8", "replace")
                with self._cond:
                    self._lines.append((time.monotonic(), line))
                    self._cond.notify_all()
                if line.startswith("user "):
                    call = line.split()[1] if len(line.split()) > 1 else "?"
                    self._send(c, f"# logresp {call} verified, server FAKE\r\n")
        with self._lock:
            if c in self._clients:
                self._clients.remove(c)
        c.close()


if __name__ == "__main__":
    srv = FakeAprsIs(port=int(sys.argv[1]) if len(sys.argv) > 1 else 14580).start()
    seen = 0
    try:
        while True:
            time.sleep(0.5)
            lines = srv.lines()
            for line in lines[seen:]:
                print(line, flush=True)
            seen = len(lines)
    except KeyboardInterrupt:
        srv.stop()
