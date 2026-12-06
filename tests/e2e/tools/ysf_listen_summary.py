"""Sums up a log of tools/ysf_listen.py: transmissions, how many from real radios (with a radio id),
the data types, V/D mode 1 and VW streams by reflector and gateway, decoded positions, busy reflectors.

  python3 tools/ysf_listen_summary.py out/ysf-scout.log [more logs ...]
"""
import collections
import re
import sys

LINE = re.compile(r"\[(.*?)\] (.*?): (\d+) frames (\{.*?\}) gw=(\S*) radio_id=(.*?) position=(\S+)")
types, per, vw, pos = collections.Counter(), collections.Counter(), collections.Counter(), collections.Counter()
vd1, n, real = [], 0, 0
for path in sys.argv[1:]:
    for line in open(path, errors="replace"):
        m = LINE.search(line)
        if not m:
            continue
        refl, src, frames, ty, gw, rid, p = m.groups()
        ty = dict((k.strip("' "), int(v)) for k, v in (x.split(":") for x in ty.strip("{}").split(",") if ":" in x))
        n += 1
        real += rid.strip() not in ("None", "")
        for k in ty:
            types[k] += 1
        if "VD1" in ty:
            vd1.append((refl, src.strip(), gw))
        if "VW" in ty:
            vw[(refl, gw)] += 1
        if p != "None":
            pos[(src.strip(), p)] += 1
        per[refl] += 1
print(f"transmissions {n}, from radios with a radio id {real}")
print("transmissions containing", dict(types))
print("V/D mode 1:", vd1 or "none")
print("VW by reflector and gateway:", vw.most_common(10) or "none")
print(f"stations with a position: {len(pos)}", sorted(pos))
print("busiest reflectors:", per.most_common(10))
