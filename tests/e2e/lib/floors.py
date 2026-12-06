"""PESQ floors and limits that depend on the AMBE codec the stacks use.

get(name) is the first codec plugin's FLOORS[name] (its tests/e2e/floors.py, a dict
FLOORS = {name: value}; stack.sh puts its path in the runner's E2E_CODEC_FLOORS), else
DEFAULTS[name]. A plugin's floors.py names only the values it changes.

Codec-neutral limits (SVX/Opus, the bit-exact margins) stay constants in the tests.
"""
import importlib.util
import os

DEFAULTS = {
    "dstar_exact": 3.0,           # test_dstar: D-Star bit-exact (loopback 3.06 on en_male)
    "dstar_tc": 2.8,              # test_dstar: D-Star through tcd (re-encoded)
    "ysfnxdn_exact": 2.95,        # test_ysf_nxdn: AMBE+2 bit-exact (loopback 3.05)
    "ysfnxdn_tc": 2.7,            # test_ysf_nxdn: AMBE+2 through tcd
    "dmr_loopback_margin": 0.5,   # test_dmr: DMR through tcd, floor = loopback - this
    "dmr_echo": 2.4,              # test_dmr: the echo (decode/re-encode tandem)
    "obp_loopback_margin": 0.5,   # test_openbridge: DMR through tcd, floor = loopback - this
    "imbe": 2.85,                 # IMBE same codec (P25 -> P25, YSF VW)
    "c2_3200": 2.85,              # Codec2 3200 same codec (M17 -> M17)
    "cross": 2.4,                 # one transcoding between two codecs
    "ysfvw_dmr": 2.1,             # test_ysf_vw: YSF VW -> DMR
    "ysfvw_dstar": 2.5,           # test_ysf_vw: YSF VW -> D-Star
    "ysfvw_m17": 2.1,             # test_ysf_vw: YSF VW -> M17
    "ysfvw_ysfdn": 2.0,           # test_ysf_vw: YSF VW -> YSF DN
    "dstar_dmr_tandem": 2.4,      # D-Star -> DMR through tcd (2.77 measured, a margin)
    "clip_percent": 2,            # test_stream_report: clipped samples of a clean stream, at most
}

_floors = None


def _plugin_floors():
    global _floors
    if _floors is None:
        _floors = {}
        path = os.environ.get("E2E_CODEC_FLOORS", "")
        if path and os.path.isfile(path):
            spec = importlib.util.spec_from_file_location("e2e_codec_floors", path)
            mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(mod)
            _floors = dict(getattr(mod, "FLOORS", {}))
    return _floors


def get(name):
    """The floor `name` of the first codec plugin, else the default (KeyError for a name
    that is not in DEFAULTS)."""
    if name not in DEFAULTS:
        raise KeyError(f"floors: unknown name {name}")
    return _plugin_floors().get(name, DEFAULTS[name])
