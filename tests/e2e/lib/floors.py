"""PESQ floors and limits that depend on the AMBE codec the stacks use.

get(name) is the first codec plugin's FLOORS[name] (its tests/e2e/floors.py, a dict
FLOORS = {name: value}; stack.sh puts its path in the runner's E2E_CODEC_FLOORS), else
DEFAULTS[name]. A plugin's floors.py names only the values it changes.

Codec-neutral limits (SVX/Opus, the bit-exact margins) stay constants in the tests.
"""
import importlib.util
import os

DEFAULTS = {
    # the mbelib-neo plugin's values; measured on the fixtures/ samples, each floor the lowest
    # PESQ of its tests minus the room it had before (the comments: that lowest PESQ)
    "dstar_exact": 2.73,          # test_dstar: D-Star bit-exact (2.98, S passthrough on en_male)
    "dstar_tc": 2.62,             # test_dstar: D-Star through tcd (re-encoded, 2.95)
    "ysfnxdn_exact": 2.88,        # test_ysf_nxdn: AMBE+2 bit-exact (2.94 on en_male, 3.07 on the RAN test's 4 s)
    "ysfnxdn_late": 2.66,         # test_ysf_nxdn: the late entry, bit-exact on 3 s of en_male (2.75)
    "ysfnxdn_tc": 2.48,           # test_ysf_nxdn: AMBE+2 through tcd (2.82)
    "dmr_loopback_margin": 0.5,   # test_dmr: DMR through tcd, floor = loopback - this
    "dmr_echo": 2.02,             # test_dmr: the echo (decode/re-encode tandem, 2.78)
    "obp_loopback_margin": 0.5,   # test_openbridge: DMR through tcd, floor = loopback - this
    "imbe": 2.62,                 # IMBE same codec (P25 -> P25, YSF VW; 2.98)
    "c2_3200": 2.74,              # Codec2 3200 same codec (M17 -> M17; 2.85)
    "cross": 2.33,                # one transcoding between two codecs (2.68)
    "ysfvw_dmr": 2.23,            # test_ysf_vw: YSF VW -> DMR (2.68)
    "ysfvw_dstar": 2.34,          # test_ysf_vw: YSF VW -> D-Star (2.73)
    "ysfvw_m17": 1.82,            # test_ysf_vw: YSF VW -> M17 (2.24)
    "ysfvw_ysfdn": 2.06,          # test_ysf_vw: YSF VW -> YSF DN (2.54)
    "dstar_dmr_tandem": 2.01,     # D-Star -> DMR through tcd (2.45, test_tcd_direct)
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
