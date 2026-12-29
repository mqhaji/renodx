"""Readers of the fog atlas and the sky, cloud and atmosphere draws in each exported RenderDoc capture.
python -I fog_readers.py [key ...]"""
import collections
import importlib.util
import os
import sys

RDC = os.environ.get("MGSV_RDC_DIR")
if not RDC:
    raise SystemExit("set MGSV_RDC_DIR to the folder containing outline.py and exports/")
spec = importlib.util.spec_from_file_location("o", os.path.join(RDC, "outline.py"))
o = importlib.util.module_from_spec(spec)
spec.loader.exec_module(o)

FOG_WRITER = "99BEE81F"
KEYS = sys.argv[1:] or sorted(f[:-5] for f in os.listdir(os.path.join(RDC, "exports")) if f.endswith(".json") and "." not in f[:-5])

for key in KEYS:
    d = o.load(key)
    events = [(ev, d["states"][ev["state"]]) for ev in d["events"]]
    atlas = None
    writer_eid = None
    for ev, st in events:
        if st["kind"] != "Draw":
            continue
        ps = st["stages"].get("PS", {}).get("shader")
        if ps in d["shaders"] and d["shaders"][ps]["crc32"].upper().endswith(FOG_WRITER):
            atlas = st["outputs"][0]["resource"]
            writer_eid = ev["eid"]
            break
    print(f"=== {key}: fog atlas {o.tex(d, atlas) if atlas else None}, written at eid {writer_eid}, last eid {events[-1][0]['eid']}")
    if atlas is None:
        continue
    readers = collections.OrderedDict()
    for ev, st in events:
        for label, stage in st["stages"].items():
            for s in stage.get("srvs", []):
                if s["resource"] == atlas:
                    k = (label, d["sname"](stage.get("shader")), s["bind"])
                    a = readers.setdefault(k, [ev["eid"], ev["eid"], 0])
                    a[1] = ev["eid"]
                    a[2] += 1
    for (label, name, bind), (a, b, c) in readers.items():
        print(f"   {label} t{bind:<2d} {name:<52} x{c:<5d} eid {a}-{b}")
    print("   -- sky, cloud and atmosphere draws:")
    seen = collections.OrderedDict()
    for ev, st in events:
        if st["kind"] != "Draw":
            continue
        name = d["sname"](st["stages"].get("PS", {}).get("shader"))
        if any(w in name.lower() for w in ("sky", "cloud", "star", "moon", "sun_", "atmos", "volfog", "fog_")):
            targets = ",".join(o.tex(d, x["resource"]) for x in st["outputs"] if x["resource"] != "ResourceId::0")
            a = seen.setdefault((name, targets), [ev["eid"], ev["eid"], 0])
            a[1] = ev["eid"]
            a[2] += 1
    for (name, targets), (a, b, c) in seen.items():
        print(f"   {name:<52} x{c:<4d} eid {a}-{b} -> {targets}")
