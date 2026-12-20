import os, glob, struct, sys

def bswap_f(x):
    try:
        return struct.unpack('>f', struct.pack('<f', x))[0]
    except Exception:
        return float('nan')

mesh_dir = os.path.join(sys.argv[1], "meshes")
objs = sorted(glob.glob(os.path.join(mesh_dir, "*.obj")))
for key in ["MomIsChained", "Wheelchair", "MeatOnPlate"]:
    matches = [p for p in objs if key.lower() in os.path.basename(p).lower()]
    if not matches: continue
    p = matches[0]
    print(f"=== {os.path.basename(p)} ===")
    vc = tc = 0
    with open(p, "r", encoding="utf-8", errors="ignore") as f:
        for line in f:
            if line.startswith("v ") and vc < 3:
                vals = [float(x) for x in line.split()[1:4]]
                print("  RAW v :", vals)
                print("  SWAP v:", [round(bswap_f(x), 4) for x in vals])
                vc += 1
            elif line.startswith("vt ") and tc < 3:
                vals = [float(x) for x in line.split()[1:3]]
                print("  RAW vt :", vals)
                print("  SWAP vt:", [round(bswap_f(x), 4) for x in vals])
                tc += 1
            if vc >= 3 and tc >= 3:
                break
