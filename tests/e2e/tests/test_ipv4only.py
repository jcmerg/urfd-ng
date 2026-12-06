"""Without IPv6Binding (config-variants/ipv4only): urfd and the dashboard's nginx
stay on IPv4, as before IPv6 came to all protocols.

Run with E2E_VARIANT=ipv4only (run_all.sh group ipv4only).
"""
import os
import socket

import pytest

from base import ConnectError, canon, env_host
from clients.m17 import M17Client

A = canon(env_host("URFD_A"))
A6 = canon(os.environ.get("URFD_A6", "fd00:30:0::10"))


def test_m17_ipv4_only():
    """M17 answers over IPv4, nothing over IPv6."""
    c4 = M17Client(A, callsign="DL1AAA", module="M")
    c6 = M17Client(A6, callsign="DL1BBB", module="M")
    try:
        c4.connect(timeout=3)
        assert c4.sources == {A}
        with pytest.raises(ConnectError):
            c6.connect(timeout=2)
        assert not c6.sources
    finally:
        c4.disconnect()
        c6.stop()


@pytest.mark.parametrize("port", [5300, 8363])
def test_tcp_ipv4_only(port):
    """SVXServer (5300) and the dashboard's nginx (8363): IPv4 yes, IPv6 refused."""
    socket.create_connection((A, port), timeout=3).close()
    with pytest.raises(OSError):
        socket.create_connection((A6, port), timeout=3).close()
