import math
import os, sys, glob
from PIL import Image

assets_dir = sys.argv[1]
out_h = sys.argv[2]

mesh_dir = os.path.join(assets_dir, "meshes")
tex_dir = os.path.join(assets_dir, "textures")

def load_obj(path, max_tris=12000):
    vs, vts, out = [], [], []
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        for line in f:
            if line.startswith("v "):
                p = line.split()
                if len(p) >= 4: vs.append((float(p[1]), float(p[2]), float(p[3])))
            elif line.startswith("vt "):
                p = line.split()
                if len(p) >= 3: vts.append((float(p[1]), 1.0 - float(p[2])))
            elif line.startswith("f "):
                if len(out) >= max_tris * 3: break
                pts = line.split()[1:]
                idx = []
                for pt in pts:
                    sp = pt.split("/")
                    vi = int(sp[0]) - 1 if sp[0] else 0
                    ti = int(sp[1]) - 1 if len(sp) > 1 and sp[1] else -1
                    if 0 <= vi < len(vs):
                        vx, vy, vz = vs[vi]
                        u, v = vts[ti] if 0 <= ti < len(vts) else (0.0, 0.0)
                        idx.append((vx, vy, vz, u, v))
                for i in range(1, len(idx) - 1):
                    tri = (idx[0], idx[i], idx[i+1])
                    if all(math.isfinite(val) for v in tri for val in v):
                        out.extend(tri)
    if not out:
        return None
    xs = [p[0] for p in out]; ys = [p[1] for p in out]; zs = [p[2] for p in out]
    cx = (min(xs)+max(xs))*0.5; cy = (min(ys)+max(ys))*0.5; cz = (min(zs)+max(zs))*0.5
    span = max(max(xs)-min(xs), max(ys)-min(ys), max(zs)-min(zs), 1e-4)
    sc = 2.6 / span
    return [((x-cx)*sc, (y-cy)*sc, (z-cz)*sc, u, v) for x,y,z,u,v in out]

# Pick up to 6 iconic / solid Granny meshes
preferred = ["MomIsChained", "ShotGun", "MetalLockerDoor", "Wheelchair", "BearTrap", "MeatOnPlate", "Melon", "Door"]
all_objs = sorted(glob.glob(os.path.join(mesh_dir, "*.obj")))
chosen = []
for key in preferred:
    for p in all_objs:
        if key.lower() in os.path.basename(p).lower() and p not in chosen:
            chosen.append(p)
            break
    if len(chosen) >= 6: break
for p in all_objs:
    if len(chosen) >= 6: break
    if p not in chosen and os.path.getsize(p) > 20000:
        chosen.append(p)

meshes = []
for p in chosen:
    verts = load_obj(p)
    if verts and len(verts) >= 3:
        meshes.append((os.path.basename(p), verts))

# Pick one real Granny wood/house texture (256x256 RGBA)
tex_candidates = sorted(glob.glob(os.path.join(tex_dir, "*.png")))
tex_path = None
for key in ["HouseUpdateGolv", "WoodPlanks", "Dpadlock", "WallLamp", "Wheelchair"]:
    for p in tex_candidates:
        if key.lower() in os.path.basename(p).lower():
            tex_path = p; break
    if tex_path: break
if not tex_path and tex_candidates:
    tex_path = tex_candidates[0]

tw, th = 256, 256
if tex_path:
    img = Image.open(tex_path).convert("RGBA").resize((tw, th))
    tex_bytes = img.tobytes()
else:
    tex_bytes = bytes([160, 120, 90, 255] * (tw * th))

with open(out_h, "w", encoding="utf-8") as f:
    f.write("#pragma once\n#include <stdint.h>\n")
    f.write(f"static const int GR_TEX_W = {tw};\nstatic const int GR_TEX_H = {th};\n")
    f.write(f"static const uint8_t GR_TEX_RGBA[{len(tex_bytes)}] = {{\n")
    for i in range(0, len(tex_bytes), 24):
        f.write(",".join(str(b) for b in tex_bytes[i:i+24]) + ",\n")
    f.write("};\n\n")
    for mi, (name, verts) in enumerate(meshes):
        f.write(f"// {name} ({len(verts)} verts)\n")
        f.write(f"static const float GR_MESH_{mi}[] = {{\n")
        for x,y,z,u,v in verts:
            f.write(f"{(x if math.isfinite(x) else 0):.4f}f,{(y if math.isfinite(y) else 0):.4f}f,{(z if math.isfinite(z) else 0):.4f}f,{(u if math.isfinite(u) else 0):.4f}f,{(v if math.isfinite(v) else 0):.4f}f,\n")
        f.write("};\n")
    f.write(f"struct GrMesh {{ const char* name; const float* data; int count; }};\n")
    f.write(f"static const GrMesh GR_MESHES[{len(meshes)}] = {{\n")
    for mi, (name, verts) in enumerate(meshes):
        f.write(f'  {{"{name}", GR_MESH_{mi}, {len(verts)}}},\n')
    f.write("};\n")
    f.write(f"static const int GR_MESH_COUNT = {len(meshes)};\n")

print(f"Packed {len(meshes)} meshes, tex={os.path.basename(tex_path) if tex_path else 'none'}")
for name, verts in meshes:
    print(f"  {name}: {len(verts)} verts")


for name, verts in meshes:
    xs=[v[0] for v in verts]; ys=[v[1] for v in verts]; zs=[v[2] for v in verts]
    print(f"STATS {name}: x=[{min(xs):.3f},{max(xs):.3f}] y=[{min(ys):.3f},{max(ys):.3f}] z=[{min(zs):.3f},{max(zs):.3f}]")
    print("  sample:", verts[:3])
