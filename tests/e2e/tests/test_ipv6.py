"""IPv6 (urfd-ng 4.42.4): every protocol links over IPv6, audio crosses between
IPv4 and IPv6 clients, and urfd answers from the address it was called on.

Run in the runner:  pytest -x tests/test_ipv6.py -s
Results: /e2e/out/results/ipv6/<test>.json (+ .wav of the received audio).

The stack is dual-stack (docker-compose.yml): urfd-a has URFD_A / URFD_A6 and a
second address of each family, URFD_A_2 / URFD_A6_2, on the same interface. The
kernel answers from the one it prefers unless urfd sets the source (for IPv4 the
first, for IPv6 the one added last); a client that calls the other one and hears
back from the preferred one drops the answer (a host with SLAAC or privacy
addresses next to the one its DNS name points to).
"""
import json
import os
import time

import numpy as np
import pytest

import audio
import floors
from base import ConnectError, canon, env_host
from clients.dmr import MMDVMClient, DMRPlusClient
from clients.dstar import DExtraClient, DPlusClient, DCSClient
from clients.m17 import M17Client
from clients.nxdn import NXDNClient
from clients.p25 import P25Client
from clients.svx import SvxClient
from clients.ysf import YSFClient

# addresses in the form a received packet gives them (fd00:30:0::10 -> fd00:30::10)
A = canon(env_host("URFD_A"))
A6 = canon(os.environ.get("URFD_A6", "fd00:30:0::10"))
A_2 = canon(os.environ.get("URFD_A_2", "172.30.0.11"))
A6_2 = canon(os.environ.get("URFD_A6_2", "fd00:30:0::11"))
GROUP = "ipv6"
RES = f"/e2e/out/results/{GROUP}"
FLOOR_C2 = floors.get("c2_3200")     # c2_3200 same codec pass-through (lib/floors.py)


def save(test, data):
    os.makedirs(RES, exist_ok=True)
    with open(os.path.join(RES, test + ".json"), "w") as f:
        json.dump(data, f, indent=1, default=lambda o: o.item() if hasattr(o, "item") else str(o))
    print(f"\n[{test}] {json.dumps(data, default=str)[:1500]}")


def ref_pcm(seconds=4.0):
    p = audio.load_fixture("en_male")
    return p[: int(seconds * audio.FS) // 320 * 320]


@pytest.fixture
def clients():
    made = []

    def make(cls, *a, **kw):
        c = cls(*a, **kw)
        made.append(c)
        return c

    yield make
    for c in made:
        try:
            c.disconnect()
        except Exception:
            pass


# protocol -> factory(host); module A (all modes, transcoded), TG 9001
LINKS = {
    "dextra":  lambda h: DExtraClient(h, callsign="DL1AAA", module="A"),
    "dplus":   lambda h: DPlusClient(h, callsign="DL1III", module="A"),
    "dcs":     lambda h: DCSClient(h, callsign="DL1CCC", module="A"),
    "mmdvm":   lambda h: MMDVMClient(h, dmrid=1234004, callsign="DL1DDD", password="secret", module="A",
                                     tg=9001, autolink=False, send_options="TS2=9001"),
    "dmrplus": lambda h: DMRPlusClient(h, dmrid=1234010, callsign="DL1JJJ", module="A"),
    "ysf":     lambda h: YSFClient(h, callsign="DL1EEE", module="A", dgid=10),
    "nxdn":    lambda h: NXDNClient(h, callsign="DL1FFF", nxdn_id=10006, module="A"),
    "p25":     lambda h: P25Client(h, callsign="DL1GGG", src_id=1234007, module="A", dst_id=9001),
    "m17":     lambda h: M17Client(h, callsign="DL1HHH", module="A"),
    "svx":     lambda h: SvxClient(h, callsign="DL1BBB", password="secret", tg=9001),
}


@pytest.mark.parametrize("proto", sorted(LINKS))
def test_link_over_ipv6(clients, proto):
    """The protocol links over IPv6, and every answer comes from urfd-a's IPv6 address."""
    c = clients(LINKS[proto], A6)
    c.connect()
    time.sleep(1.5)     # a keepalive or two
    res = {"sources": sorted(c.sources)}
    save(f"test_link_over_ipv6_{proto}", res)
    assert c.sources == {A6}, res


@pytest.mark.parametrize("host", ["A", "A_2", "A6", "A6_2"])
def test_answer_from_called_address(clients, host):
    """A client hears back from the address it called, whichever of urfd-a's two of
    the family it is (the kernel would pick one of them for every answer)."""
    addr = globals()[host]
    c = clients(M17Client, addr, callsign="DL1AAA", module="M")
    try:
        c.connect(timeout=3)
        linked = True
    except ConnectError:
        linked = False
    time.sleep(1.0)
    res = {"called": addr, "linked": linked, "reply": getattr(c, "reply", None), "sources": sorted(c.sources)}
    save(f"test_answer_from_called_address_{host}", res)
    assert c.sources == {addr}, res
    assert linked, res


@pytest.mark.parametrize("direction", ["6to4", "4to6"])
def test_audio_between_families(clients, direction):
    """M17 on module M (not transcoded): a talker on one family, a listener on the other."""
    tx_host, rx_host = (A6, A) if direction == "6to4" else (A, A6)
    tx = clients(M17Client, tx_host, callsign="DL1AAA", module="M")
    rx = clients(M17Client, rx_host, callsign="DL1BBB", module="M")
    tx.connect()
    rx.connect()
    time.sleep(0.5)
    ref = ref_pcm()
    rx.start_capture()
    tx.send_pcm(ref)
    rx.wait_quiet(1.0, timeout=10)
    cap = rx.stop_capture()
    deg = cap.pcm() if cap.streams else np.zeros(0, dtype=np.int16)
    q = audio.quality(ref, deg, f"m17 {direction}")
    res = {"quality": q, "streams": cap.summary(), "rx_sources": sorted(rx.sources)}
    save(f"test_audio_between_families_{direction}", res)
    if len(deg):
        audio.save_wav(os.path.join(RES, f"test_audio_between_families_{direction}.wav"), deg)
    assert q.get("ok"), q
    assert q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= FLOOR_C2, q
    assert cap.streams[0].src == "DL1AAA"
    assert rx.sources == {rx_host}


def test_svx_tcp_and_udp_over_ipv6(clients):
    """SVXServer: login over TCP/IPv6, audio over UDP/IPv6 to an IPv4 node on the TG."""
    a = clients(SvxClient, A6, callsign="DL1AAA", password="secret", tg=9001)
    b = clients(SvxClient, A, callsign="DL1BBB", password="secret", tg=9001)
    a.connect()
    b.connect()
    time.sleep(1.0)
    ref = ref_pcm()
    b.start_capture()
    a.send_pcm(ref)
    b.wait_quiet(1.5, timeout=12)
    cap = b.stop_capture()
    deg = cap.pcm() if cap.streams else np.zeros(0, dtype=np.int16)
    q = audio.quality(ref, deg, "svx 6to4")
    res = {"quality": q, "streams": cap.summary(), "a_sources": sorted(a.sources)}
    save("test_svx_tcp_and_udp_over_ipv6", res)
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert a.sources == {A6}, res


def _http(host, path, headers=None, timeout=5.0):
    """One HTTP/1.1 request to the dashboard's nginx (8363); the status line and headers."""
    import socket
    s = socket.create_connection((host, 8363), timeout=timeout)
    try:
        hdr = {"Host": f"[{host}]" if ":" in host else host, "Connection": "close"}
        hdr.update(headers or {})
        req = f"GET {path} HTTP/1.1\r\n" + "".join(f"{k}: {v}\r\n" for k, v in hdr.items()) + "\r\n"
        s.sendall(req.encode())
        data = b""
        while b"\r\n\r\n" not in data:
            chunk = s.recv(4096)
            if not chunk:
                break
            data += chunk
        return data.split(b"\r\n\r\n")[0].decode(errors="replace")
    finally:
        s.close()


@pytest.mark.parametrize("what", ["page", "ws", "tcd"])
def test_web_over_ipv6(what):
    """The container's nginx listens on IPv6 with IPv6Binding: the dashboard page, its
    WebSocket (/ws) and the tcd monitor (/tcd/) answer over IPv6 as over IPv4."""
    path, headers, want = {
        "page": ("/", None, " 200"),
        "ws": ("/ws", {"Connection": "Upgrade", "Upgrade": "websocket", "Sec-WebSocket-Version": "13",
                           "Sec-WebSocket-Key": "dGhlIHNhbXBsZSBub25jZQ=="}, " 101"),
        "tcd": ("/tcd/", None, " 200"),
    }[what]
    res = {}
    for fam, host in (("ipv4", A), ("ipv6", A6)):
        try:
            res[fam] = _http(host, path, headers).split("\r\n")[0]
        except OSError as e:
            res[fam] = f"error: {e}"
    save(f"test_web_over_ipv6_{what}", res)
    assert want in res["ipv4"], res     # the reference: IPv4 works
    assert want in res["ipv6"], res
