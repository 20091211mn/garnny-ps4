import os, sys, math, struct
import UnityPy
from PIL import Image

raw_dir = sys.argv[1]
out_h = sys.argv[2]

def bswap_f(x):
    try:
        v = struct.unpack('>f', struct.pack('<f', x))[0]
        return v if math.isfinite(v) else 0.0
    except Exception:
        return 0.0

def smart_fix_vec3(pts):
    if not pts:
        return pts
    sw = [(bswap_f(x), bswap_f(y), bswap_f(z)) for x,y,z in pts]
    def good(a):
        return sum(1 for x,y,z in a[:80] if all(math.isfinite(c) and abs(c) < 1e4 for c in (x,y,z)))
    def spread(a):
        xs = [p[0] for p in a[:200] if math.isfinite(p[0])]
        ys = [p[1] for p in a[:200] if math.isfinite(p[1])]
        if not xs or not ys: return 1e30
        return max(max(xs)-min(xs), max(ys)-min(ys))
    gr, gs = good(pts), good(sw)
    sr, ss = spread(pts), spread(sw)
    use_sw = (gs > gr) or (gs == gr and 1e-4 < ss < sr and sr > 1e3) or (sr > 1e5 and ss < 1e4)
    return sw if use_sw else pts

def smart_fix_vec2(pts):
    if not pts:
        return pts
    sw = [(bswap_f(u), bswap_f(v)) for u,v in pts]
    def good(a):
        return sum(1 for u,v in a[:80] if math.isfinite(u) and math.isfinite(v) and abs(u) < 20.0 and abs(v) < 20.0)
    return sw if good(sw) >= good(pts) else pts

def parse_obj_v_vt(text):
    vs, vts = [], []
    for line in text.splitlines():
        if line.startswith("v "):
            p = line.split()
            if len(p) >= 4:
                vs.append((float(p[1]), float(p[2]), float(p[3])))
        elif line.startswith("vt "):
            p = line.split()
            if len(p) >= 3:
                vts.append((float(p[1]), float(p[2])))
    return vs, vts

def read_indices_be(mesh_data, vcount):
    buf = mesh_data.m_IndexBuffer
    if not buf:
        return []
    b = bytes(buf) if isinstance(buf, (bytes, bytearray)) else bytes(int(x) & 0xFF for x in buf)
    n = len(b) // 2
    idx_be = list(struct.unpack(f'>{n}H', b[:n*2]))
    idx_le = list(struct.unpack(f'<{n}H', b[:n*2]))
    ok_be = sum(1 for i in idx_be[:300] if i < vcount)
    ok_le = sum(1 for i in idx_le[:300] if i < vcount)
    return idx_be if ok_be >= ok_le else idx_le

print(f"Loading raw PS3 assets from {raw_dir}...", flush=True)
env = UnityPy.load(raw_dir)

preferred = ["Wheelchair", "MomIsChained", "MeatOnPlate", "ShotGun", "MetalLockerDoor", "BearTrap"]
found_meshes = {}
tex_candidates = []

for obj in env.objects:
    tname = obj.type.name
    if tname == "Mesh":
        try:
            d = obj.read(check_read=False)
            name = getattr(d, "m_Name", "") or ""
            for key in preferred:
                if key.lower() in name.lower() and key not in found_meshes:
                    txt = d.export()
                    vs, vts = parse_obj_v_vt(txt)
                    vs = smart_fix_vec3(vs)
                    vts = smart_fix_vec2(vts)
                    if not vs:
                        continue
                    idx = read_indices_be(d, len(vs))
                    out = []
                    limit = min(len(idx) - (len(idx) % 3), 12000 * 3)
                    for i in range(0, limit, 3):
                        i0, i1, i2 = idx[i], idx[i+1], idx[i+2]
                        if i0 >= len(vs) or i1 >= len(vs) or i2 >= len(vs):
                            continue
                        tri = []
                        ok = True
                        for vi in (i0, i1, i2):
                            x, y, z = vs[vi]
                            u, v = vts[vi] if vi < len(vts) else (0.0, 0.0)
                            vals = (x, y, z, u, 1.0 - v)
                            if not all(math.isfinite(val) for val in vals):
                                ok = False
                                break
                            tri.append(vals)
                        if ok:
                            out.extend(tri)
                    if len(out) >= 3:
                        xs = [p[0] for p in out]; ys = [p[1] for p in out]; zs = [p[2] for p in out]
                        cx = (min(xs)+max(xs))*0.5; cy = (min(ys)+max(ys))*0.5; cz = (min(zs)+max(zs))*0.5
                        span = max(max(xs)-min(xs), max(ys)-min(ys), max(zs)-min(zs), 1e-4)
                        sc = 2.6 / span
                        norm = [((x-cx)*sc, (y-cy)*sc, (z-cz)*sc, u, v) for x,y,z,u,v in out]
                        found_meshes[key] = (name, norm)
                        print(f"OK mesh [{key}] {name}: {len(norm)//3} tris ({len(norm)} verts)", flush=True)
        except Exception as e:
            print(f"Mesh skip: {e}", flush=True)
    elif tname == "Texture2D":
        try:
            d = obj.read(check_read=False)
            name = getattr(d, "m_Name", "") or ""
            if any(k in name.lower() for k in ["wheelchair", "momspider", "houseupdategolv", "woodplanks"]):
                tex_candidates.append((name, d))
        except Exception:
            pass

meshes = [found_meshes[k] for k in preferred if k in found_meshes]

chosen_tex_name = "none"
tw, th = 256, 256
tex_bytes = bytes([160, 120, 90, 255] * (tw * th))
for key in ["wheelchair2", "wheelchair", "houseupdategolv", "woodplanks"]:
    for name, d in tex_candidates:
        if key in name.lower():
            try:
                img = d.image.convert("RGBA").resize((tw, th))
                tex_bytes = img.tobytes()
                chosen_tex_name = name
                break
            except Exception:
                pass
    if chosen_tex_name != "none":
        break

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
            f.write(f"{x:.4f}f,{y:.4f}f,{z:.4f}f,{u:.4f}f,{v:.4f}f,\n")
        f.write("};\n")
    f.write("struct GrMesh { const char* name; const float* data; int count; };\n")
    f.write(f"static const GrMesh GR_MESHES[{len(meshes)}] = {{\n")
    for mi, (name, verts) in enumerate(meshes):
        f.write(f'  {{"{name}", GR_MESH_{mi}, {len(verts)}}},\n')
    f.write("};\n")
    f.write(f"static const int GR_MESH_COUNT = {len(meshes)};\n")

print(f"Packed {len(meshes)} clean BE-fixed meshes, tex={chosen_tex_name}", flush=True)
