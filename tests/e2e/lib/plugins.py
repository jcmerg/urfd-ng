"""Protocol clients that plugins bring into the cross-protocol matrix (tests/matrix.py).

run_all.sh/stack.sh export E2E_MATRIX_CLIENTS="module:Class@dir ..." into the runner, one entry
per plugin with E2E_MATRIX_CLIENT in its e2e.conf (module in the plugin's clients/, which is on
PYTHONPATH; dir is the plugin's directory name). A client class has the interface of the core
clients in lib/clients/:

    PROTOCOL = "name"      class attribute, the protocol's name in the matrix (cell labels)
    IPV4_ONLY = True       optional class attribute: left out of a matrix over IPv6
    __init__(host, number=..., password=..., callsign=..., module=..., group=...)
                           all as keywords; group is the talkgroup of the module (a string)
    connect()              link to the module; raises when it fails
    start_capture() / stop_capture() / wait_quiet(quiet, timeout)   as lib/base.py
    send_pcm(pcm)          transmit 8 kHz speech
    disconnect()           unlink
    codec                  attribute, the codec the protocol uses (reported per matrix cell)
"""
import importlib
import os


def matrix_clients():
    """[(protocol name, client class)] of the plugins present; one that does not import is skipped."""
    out = []
    for entry in os.environ.get("E2E_MATRIX_CLIENTS", "").split():
        spec = entry.split("@")[0]
        try:
            mod, cls = spec.split(":")
            c = getattr(importlib.import_module(mod), cls)
            out.append((c.PROTOCOL, c))
        except Exception as e:
            print(f"plugins: matrix client {entry} skipped: {e!r}", flush=True)
    return out
