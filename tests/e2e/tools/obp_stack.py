"""urfd-a's [OpenBridge] section for one phase of the obp group (tests/test_openbridge.py):
which peer it links to and how. Run by tools/obp_run.sh before it restarts urfd-a.
  python3 -I tools/obp_stack.py <stack name> <phase>
Every phase: NetworkId 26299 (5 digits: FreeDMR takes 4 to 7 as source server),
LocalPort/TargetPort 62035, passphrase obp-secret unless said otherwise."""
import re
import sys

LONG = "obp-secret-0123456789-xyz"     # 25 characters, as tools/obp_peers.sh's hblink3-long
PHASES = {
    # real peers (tools/obp_peers.sh)
    "hblink3":      {"Target": 31, "PeerId": "31001", "TGs": "auto"},
    "hblink4":      {"Target": 32, "TG9001": "A", "TG9002": "B"},       # preserve_source_peer: no PeerId
    "freedmr":      {"Target": 33, "Dialect": "freedmr", "PeerId": "2622", "Modules": "AB"},
    "freedmr-up":   {"Target": 33, "PeerId": "2622", "TG9001": "A", "TG9002": "B"},   # classic, upgrades
    "freedmr1":     {"Target": 34, "PeerId": "2622", "AutoUpgrade": "false", "TG9001": "A", "TG9002": "B"},
    "freedmr4":     {"Target": 36, "Dialect": "freedmr", "PeerId": "2622", "TG9001": "A", "TG9002": "B"},
    "hblink3-long": {"Target": 35, "Passphrase": LONG, "TG9001": "A", "TG9002": "B"},
    # the Python peer in the runner (lib/clients/openbridge.py)
    "py-classic":   {"Target": 100, "PeerId": "777", "PreserveSourcePeer": "true", "TG9001": "A", "TG9002": "B"},
    "py-freedmr":   {"Target": 100, "PeerId": "777", "Dialect": "freedmr", "SourceServer": "26300", "TG9001": "A", "TG9002": "B"},
    # the same with private calls ([Private], PrivateCalls), and an MMDVMClient connection to a
    # master in the runner beside the link (lib/clients/dmr_master.py)
    "py-private-classic": {"Target": 100, "PeerId": "777", "PreserveSourcePeer": "true", "PrivateCalls": "true", "TG9001": "A"},
    "py-private-freedmr": {"Target": 100, "PeerId": "777", "Dialect": "freedmr", "PrivateCalls": "true", "TG9001": "A"},
    "py-long":      {"Target": 100, "Passphrase": LONG, "TG9001": "A", "TG9002": "B"},
}

if __name__ == "__main__":
    name, phase = sys.argv[1], sys.argv[2]
    p = dict(PHASES[phase])
    base = f"out/stacks/{name}"
    net = open(f"{base}/net").read().strip()
    ini = f"{base}/config/urfd-a/urfd.ini"
    text = open(ini).read()
    text = re.sub(r"\n\[(OpenBridge|Private|MMDVMClient\.NET1)\].*?(?=\n\[|\Z)", "", text, flags=re.S).rstrip("\n") + "\n"
    # the hotspots of the phase (rxA on A, rxB on B) link once for all its tests: their
    # dynamic module must not expire after urfd-a's DynamicTimeout = 1 (test_dmr's)
    text = re.sub(r"^DynamicTimeout\s*=.*$", "DynamicTimeout = 0", text, flags=re.M)
    lines = ["", f"# obp phase {phase} (tools/obp_stack.py)", "[OpenBridge]", "Enable = true",
             f"TargetAddress = {net}.{p.pop('Target')}", "TargetPort = 62035", "LocalPort = 62035",
             "NetworkId = 26299", f"Passphrase = {p.pop('Passphrase', 'obp-secret')}"]
    lines += [f"{k} = {v}" for k, v in p.items()]
    if "PrivateCalls" in p:
        lines += ["", "[Private]", "Enable = true", "", "[MMDVMClient.NET1]", f"MasterAddress = {net}.100", "MasterPort = 62041",
                  "DmrId = 1234018", "Network = net1", "PrivateCalls = true", "TG9101 = B,TS2"]
    open(ini, "w").write(text + "\n".join(lines) + "\n")
    print(f"obp phase {phase} written for {name}")
