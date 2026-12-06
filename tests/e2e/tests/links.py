"""Paths between the two reflectors: URF interlink (module I) and urfd-a's client
connectors to urfd-b (C DCS, E DExtra, F DPlus, Y YSF, H MMDVM, V SvxReflector).

For every link module, both directions: an M17 client talks on one reflector,
an M17 and a DExtra client listen on the other. Without a codec plugin for AMBE
(E2E_AMBE not 1) the D-Star, DMR and YSF connectors (C, E, F, H, Y) are left out and an M17
client listens in place of the DExtra one. Also checks that no other module
of the far side gets the stream (cross-talk, e.g. the DPlusClient finding).

    python3 tests/links.py   -> /e2e/out/results/links/links.json
"""
import json
import os
import sys
import time

sys.path.insert(0, "/e2e/lib")
import audio  # noqa: E402
import plugins  # noqa: E402
from base import env_host  # noqa: E402
from clients.m17 import M17Client  # noqa: E402
from clients.dstar import DExtraClient  # noqa: E402

A, B = env_host("URFD_A"), env_host("URFD_B")
SKIP = set(os.environ.get("LINKS_SKIP", "").split(","))
LINKS = {"I": "URF", "C": "DCSClient", "E": "DExtraClient", "F": "DPlusClient",
         "Y": "YSFClient", "H": "MMDVMClient", "V": "SvxReflector"}
OUT = "/e2e/out/results/links" + os.environ.get("LINKS_LABEL", "")
AMBE = os.environ.get("E2E_AMBE") == "1"
# the links that carry D-Star, DMR or YSF DN (AMBE) between the reflectors
AMBE_LINKS = ("C", "E", "F", "H", "Y")
RX = "dextra" if AMBE else "m17"   # the listener on the far side


def main():
    os.makedirs(OUT, exist_ok=True)
    if not AMBE:
        print("no AMBE codec plugin (see tests/e2e/README.md): left out the links "
              + ", ".join(f"{m} {LINKS[m]}" for m in AMBE_LINKS) + ", an M17 listener in place of DExtra", flush=True)
    ref = audio.load_fixture("en_female")
    results = []
    import itertools
    calls = ("DL1" + "".join(t) for t in itertools.product("ABCDEFGHJK", repeat=3) if len(set(t)) > 1)
    # one silent watcher per link module on each side, to see cross-talk
    watchers = {}
    for side, host in (("a", A), ("b", B)):
        for m in LINKS:
            w = M17Client(host, callsign=next(calls), module=m)
            w.connect()
            watchers[(side, m)] = w
    time.sleep(2)
    for m, kind in LINKS.items():
        if kind in SKIP or m in SKIP or (not AMBE and m in AMBE_LINKS):
            continue
        for src_side, dst_side in (("a", "b"), ("b", "a")):
            src_host = A if src_side == "a" else B
            dst_host = A if dst_side == "a" else B
            tx = M17Client(src_host, callsign=next(calls), module=m)
            rx = (DExtraClient if AMBE else M17Client)(dst_host, callsign=next(calls), module=m)
            try:
                tx.connect()
                rx.connect()
            except Exception as e:
                print(f"{kind:13s} {m} {src_side}->{dst_side}: connect failed {e!r}", flush=True)
                results.append({"module": m, "link": kind, "dir": f"{src_side}->{dst_side}", "error": repr(e)})
                continue
            # the plugins' clients listen on the far side too (reported, not a failure)
            prx = {}
            for proto, cls in plugins.matrix_clients():
                if getattr(cls, "IPV4_ONLY", False) and ":" in dst_host:
                    continue
                try:
                    c = cls(dst_host, number="1234003", password="secret", callsign=next(calls),
                            module=m, group="9001")
                    c.connect()
                    prx[proto] = c
                except Exception as e:
                    print(f"{kind:13s} {m} {proto} connect failed {e!r}", flush=True)
            time.sleep(1)
            for c in prx.values():
                c.start_capture()
            for w in watchers.values():
                w.start_capture()
            rx.start_capture()
            tx.send_pcm(ref)
            rx.wait_quiet(1.0, 15)
            time.sleep(2.5)
            cap_rx = rx.stop_capture()
            plug = {proto: len(c.stop_capture().streams) for proto, c in prx.items()}
            for c in prx.values():
                c.disconnect()
            heard = {}
            for (side, wm), w in watchers.items():
                cap = w.stop_capture()
                if cap.streams:
                    heard[f"{side}:{wm}"] = sum(len(s.frames) for s in cap.streams)
            m17_dst = heard.get(f"{dst_side}:{m}", 0)
            qd = audio.quality(ref, cap_rx.pcm(), f"{kind} {src_side}->{dst_side} {RX}")
            pcm_m17 = watchers[(dst_side, m)]
            res = {"module": m, "link": kind, "dir": f"{src_side}->{dst_side}",
                   "rx_client": RX, "rx": qd, "rx_streams": cap_rx.summary(),
                   "m17_frames_far": m17_dst, "heard_by": heard,
                   "crosstalk": sorted(k for k in heard if k not in (f"{src_side}:{m}", f"{dst_side}:{m}")),
                   "plugin_streams": plug}
            if qd.get("ok") and len(cap_rx.streams):
                audio.save_wav(f"{OUT}/{m}_{src_side}{dst_side}.wav", cap_rx.pcm())
            print(f"{kind:13s} {m} {src_side}->{dst_side}: {RX} pesq={qd.get('pesq')} cov={qd.get('coverage')} "
                  f"delay={qd.get('delay_ms')} streams={len(cap_rx.streams)} "
                  f"src={[s['src'] for s in cap_rx.summary()]} m17far={m17_dst} crosstalk={res['crosstalk']}",
                  flush=True)
            results.append(res)
            tx.disconnect()
            rx.disconnect()
            time.sleep(0.5)
    for w in watchers.values():
        w.disconnect()
    with open(f"{OUT}/links.json", "w") as f:
        json.dump(results, f, indent=1, default=str)
    # a link without audio fails the run (run_all.sh)
    dead = [f"{r['link']} {r['module']} {r['dir']}" for r in results
            if not r.get("rx", {}).get("ok") or not r.get("rx_streams")]
    if dead:
        print(f"links without audio: {dead}", flush=True)
    return 1 if dead else 0


if __name__ == "__main__":
    sys.exit(main())
