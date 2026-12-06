"""Cross-protocol transcoding matrix on one module.

Every protocol client links to the module at the same time; each one in turn
transmits a speech fixture while all others record. Each received transmission is
scored against the fixture (audio.quality). Results:
    /e2e/out/results/matrix/<label>/matrix.json   (all cells)
    /e2e/out/results/matrix/<label>/<src>__<dst>.wav

    python3 tests/matrix.py [--module A] [--fixture en_male] [--label A] [--only dextra,mmdvm]
                            [--parallel B]   (a second source talks on module B at the same time)
"""
import argparse
import json
import os
import sys
import threading
import time
import traceback

sys.path.insert(0, "/e2e/lib")
import audio  # noqa: E402
import plugins  # noqa: E402
from base import env_host  # noqa: E402

HOST = env_host()

# module letter -> talkgroup / group / dg-id used by the protocols that select by number
TG = {"A": 9001, "B": 9002, "Z": 4026}


def make_clients(module, exclude=()):
    """name -> factory. Callsigns/IDs are distinct per protocol (dmrid.dat / nxdn.dat)."""
    from clients.dstar import DExtraClient, DPlusClient, DCSClient
    from clients.dmr import MMDVMClient, DMRPlusClient
    from clients.ysf import YSFClient
    from clients.nxdn import NXDNClient
    from clients.p25 import P25Client
    from clients.m17 import M17Client
    from clients.usrp import USRPClient
    from clients.svx import SvxClient
    f = {
        "dextra": lambda: DExtraClient(HOST, callsign="DL1AAA", module=module),
        "dplus":  lambda: DPlusClient(HOST, callsign="DL1III", module=module),
        "dcs":    lambda: DCSClient(HOST, callsign="DL1CCC", module=module),
        # the module's TG static on TS2 (RPTO), so urfd-a's DynamicTimeout = 1 does not
        # unlink it during the matrix
        "mmdvm":  lambda: MMDVMClient(HOST, dmrid=1234004, callsign="DL1DDD", password="secret",
                                      module=module, tg=TG.get(module), autolink=False,
                                      send_options=f"TS2={TG.get(module)}"),
        "dmrplus": lambda: DMRPlusClient(HOST, dmrid=1234010, callsign="DL1JJJ", module=module),
        "ysf":    lambda: YSFClient(HOST, callsign="DL1EEE", module=module,
                                    dgid=10 + ord(module) - ord("A")),
        "nxdn":   lambda: NXDNClient(HOST, callsign="DL1FFF", nxdn_id=10006, module=module),
        "p25":    lambda: P25Client(HOST, callsign="DL1GGG", src_id=1234007, module=module,
                                    dst_id=TG.get(module, 9001)),
        "m17":    lambda: M17Client(HOST, callsign="DL1HHH", module=module),
        "svx":    lambda: SvxClient(HOST, callsign="DL1BBB", password="secret", tg=TG.get(module)),
    }
    if module == "A":   # [USRP] Module = A
        # with SET_INFO as DVSwitch sends it, a callsign and DMR ID from the databases:
        # ALLSTAR alone has none and is dropped for DMR, DMR+, NXDN and P25 (what
        # test_p25_m17_usrp and test_ysf_nxdn check), which left those cells empty
        class USRPInfoClient(USRPClient):
            def send_pcm(self, pcm, **kw):
                kw.setdefault("text", {"callsign": "DL1KKK", "dmrid": 1234011})
                return super().send_pcm(pcm, **kw)
        f["usrp"] = lambda: USRPInfoClient(HOST, module=module)
    # the plugins' clients (lib/plugins.py), numbered like the other callsigns/IDs
    for proto, cls in plugins.matrix_clients():
        f[proto] = lambda cls=cls: cls(HOST, number="1234003", password="secret", callsign="DL1CCC",
                                       module=module, group=str(TG.get(module, 9001)))
    return {k: v for k, v in f.items() if k not in exclude}


def connect_all(factories):
    clients, errors = {}, {}
    for name, fac in factories.items():
        try:
            c = fac()
            c.connect()
            clients[name] = c
        except Exception as e:
            errors[name] = repr(e)
            print(f"  connect {name}: FAILED {e!r}", flush=True)
    return clients, errors


# the clients whose frames are AMBE (D-Star, DMR/YSF/NXDN): the runner's vocoder needs a
# codec plugin for them; without one (E2E_AMBE not 1) they are left out of the matrix
AMBE_CLIENTS = ("dextra", "dplus", "dcs", "mmdvm", "dmrplus", "ysf", "nxdn")
NO_AMBE = () if os.environ.get("E2E_AMBE") == "1" else AMBE_CLIENTS

# protocols that stay on IPv4: left out of a matrix over IPv6 (plugin clients with IPV4_ONLY = True)
IPV4_ONLY = tuple(p for p, c in plugins.matrix_clients() if getattr(c, "IPV4_ONLY", False))


def run(module, fixture, label, only=None, parallel=None, settle=2.5, exclude=()):
    outdir = f"/e2e/out/results/matrix/{label}"
    os.makedirs(outdir, exist_ok=True)
    ref = audio.load_fixture(fixture)
    clients, errors = connect_all(make_clients(module, exclude))
    par = None
    if parallel:
        par_f = make_clients(parallel)
        par_clients, _ = connect_all({"m17": par_f["m17"], "p25": par_f["p25"]})
        par = par_clients
    time.sleep(3)
    cells = []
    sources = [s for s in clients if not only or s in only]
    for src in sources:
        print(f"== {src} -> * on {module}", flush=True)
        for c in clients.values():
            c.start_capture()
        if par:
            for c in par.values():
                c.start_capture()
        t = None
        if par:  # a second talker on the other module at the same time (DMR->... on B, via P25 here)
            t = threading.Thread(target=lambda: par["m17"].send_pcm(audio.load_fixture("de_female")), daemon=True)
            t.start()
        t0 = time.monotonic()
        try:
            clients[src].send_pcm(ref)
        except Exception as e:
            print(f"  send {src} failed: {e!r}", flush=True)
            traceback.print_exc()
        if t:
            t.join()
        for c in clients.values():
            c.wait_quiet(quiet=1.0, timeout=10)
        time.sleep(settle)
        for dst, c in clients.items():
            cap = c.stop_capture()
            if dst == src:
                continue
            cell = {"src": src, "dst": dst, "module": module, "codec_dst": c.codec,
                    "streams": cap.summary()}
            try:
                pcm = cap.pcm()
                cell["quality"] = audio.quality(ref, pcm, f"{src}->{dst}")
                if len(pcm):
                    audio.save_wav(f"{outdir}/{src}__{dst}.wav", pcm)
            except Exception as e:
                cell["quality"] = {"ok": False, "error": repr(e)}
            q = cell["quality"]
            print(f"  {src:8s} -> {dst:8s} streams={len(cap.streams)} pesq={q.get('pesq')} "
                  f"cov={q.get('coverage')} gain={q.get('gain_db')} delay={q.get('delay_ms')} "
                  f"{q.get('error', '')}", flush=True)
            cells.append(cell)
        if par:
            for name, c in par.items():
                cap = c.stop_capture()
                if name != "m17":
                    cells.append({"src": "m17(par)", "dst": name + f"@{parallel}", "module": parallel,
                                  "quality": audio.quality(audio.load_fixture("de_female"), cap.pcm())})
    for c in list(clients.values()) + list((par or {}).values()):
        try:
            c.disconnect()
        except Exception:
            pass
    res = {"module": module, "fixture": fixture, "connect_errors": errors, "cells": cells,
           "time": time.strftime("%Y-%m-%d %H:%M:%S")}
    with open(f"{outdir}/matrix.json", "w") as f:
        json.dump(res, f, indent=1, default=str)
    return res


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--module", default="A")
    ap.add_argument("--fixture", default="en_male")
    ap.add_argument("--label", default=None)
    ap.add_argument("--only", default=None)
    ap.add_argument("--parallel", default=None)
    ap.add_argument("--ipv6", action="store_true", help="the clients talk to urfd-a over IPv6 (URFD_A6)")
    a = ap.parse_args()
    if a.ipv6:
        HOST = env_host("URFD_A6")
    if NO_AMBE:
        print(f"no AMBE codec plugin (see tests/e2e/README.md): left out {', '.join(NO_AMBE)}", flush=True)
    run(a.module, a.fixture, a.label or a.module, a.only.split(",") if a.only else None, a.parallel,
        exclude=(IPV4_ONLY if a.ipv6 else ()) + NO_AMBE)
