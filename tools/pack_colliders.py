import os, sys, math, struct
import UnityPy

raw_dir = sys.argv[1]
out_bin = sys.argv[2]
env = UnityPy.load(raw_dir)

transforms_by_tid = {}
transforms_by_gid = {}
boxes = []

for obj in env.objects:
    af = str(getattr(obj.assets_file, "name", "") or "").lower()
    if "level1" not in af:
        continue
    tn = obj.type.name
    try:
        d = obj.read(check_read=False)
        if tn == "Transform":
            gid = int(d.m_GameObject.path_id)
            lp, ls = d.m_LocalPosition, d.m_LocalScale
            pos = (float(lp.x), float(lp.y), float(lp.z))
            sc  = (float(ls.x), float(ls.y), float(ls.z))
            father = int(d.m_Father.path_id) if hasattr(d, "m_Father") else 0
            transforms_by_tid[int(obj.path_id)] = (pos, sc, father, gid)
            transforms_by_gid[gid] = (pos, sc, father, int(obj.path_id))
        elif tn == "BoxCollider":
            if not getattr(d, "m_Enabled", True):
                continue
            if getattr(d, "m_IsTrigger", False):
                continue
            gid = int(d.m_GameObject.path_id)
            c = d.m_Center
            sz = d.m_Size
            boxes.append((gid, float(c.x), float(c.y), float(c.z), abs(float(sz.x)), abs(float(sz.y)), abs(float(sz.z))))
    except Exception:
        pass

def get_pos_scale(tid, depth=0):
    if depth > 40 or tid not in transforms_by_tid:
        return (0.0,0.0,0.0), (1.0,1.0,1.0)
    (px,py,pz), (sx,sy,sz), father, _ = transforms_by_tid[tid]
    if father and father in transforms_by_tid:
        (fpx,fpy,fpz), (fsx,fsy,fsz) = get_pos_scale(father, depth+1)
        return (fpx + px*fsx, fpy + py*fsy, fpz + pz*fsz), (fsx*sx, fsy*sy, fsz*sz)
    return (px,py,pz), (sx,sy,sz)

aabbs = []
for gid, cx, cy, cz, sx, sy, sz in boxes:
    if gid not in transforms_by_gid:
        continue
    _, _, _, tid = transforms_by_gid[gid]
    (wpx,wpy,wpz), (wsx,wsy,wsz) = get_pos_scale(tid)
    wx = wpx + cx * wsx
    wy = wpy + cy * wsy
    wz = wpz + cz * wsz
    hx = abs(sx * wsx) * 0.5
    hy = abs(sy * wsy) * 0.5
    hz = abs(sz * wsz) * 0.5
    vals = (wx-hx, wy-hy, wz-hz, wx+hx, wy+hy, wz+hz)
    if all(math.isfinite(v) and abs(v) < 500.0 for v in vals) and hx > 0.05 and hy > 0.05 and hz > 0.05:
        aabbs.append(vals)

os.makedirs(os.path.dirname(out_bin), exist_ok=True)
with open(out_bin, "wb") as f:
    f.write(struct.pack("<4sI", b"GCOL", len(aabbs)))
    for b in aabbs:
        f.write(struct.pack("<6f", *b))
print(f"COLLIDERS_OK count={len(aabbs)} size={os.path.getsize(out_bin)}B", flush=True)
