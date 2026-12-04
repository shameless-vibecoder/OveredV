import sys, json, hashlib, re, subprocess
from collections import defaultdict
SUFFIX = bytes([0x67,0x59,0x65,0x99,0x04,0x25,0x04,0x90,0x56,0x64,0x27,0x49,0x94,0x89,0x74,0x1A])
def nid(name): return int.from_bytes(hashlib.sha1(name.encode()+SUFFIX).digest()[:4],"little")
host, acv, des = sys.argv[1:4]
names = set(re.findall(rb"\b(?:_?cell|_?sce|_?sys|_sys|sys)[A-Za-z0-9_]{3,}\b", open(host,"rb").read()))
names = {n.decode() for n in names}
table = {}
for n in names: table.setdefault(nid(n), n)
print(f"runtime candidate names in host binary: {len(names)}")
def cover(path, label):
    imps = json.load(open(path))
    by = defaultdict(lambda: [0,0,[]])
    for e in imps:
        lib, v = e["library"], int(e["nid"],16)
        by[lib][0]+=1
        if v in table: by[lib][1]+=1
        else: by[lib][2].append(e["nid"])
    tot = sum(v[0] for v in by.values()); hit = sum(v[1] for v in by.values())
    print(f"\n== {label}: {hit}/{tot} imports have a matching name in the runtime ({100*hit//tot}%) ==")
    for lib,(t,h,miss) in sorted(by.items(), key=lambda kv:-(kv[1][0]-kv[1][1])):
        flag = "" if h==t else f"   missing {t-h}: {' '.join(miss[:6])}{' ...' if len(miss)>6 else ''}"
        print(f"  {lib:26s} {h:3d}/{t:<3d}{flag}")
    return {e['library'] for e in imps}
a = cover(acv, "ACV 01.03"); d = cover(des, "Demon's Souls (calibration)")
print("\nlibraries ACV uses that Demon's Souls does not:", sorted(a-d))
print("libraries Demon's Souls uses that ACV does not:", sorted(d-a))
