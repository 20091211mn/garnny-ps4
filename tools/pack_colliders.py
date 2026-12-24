import os, sys, math, struct
import UnityPy

raw_dir = sys.argv[1]
out_bin = sys.argv[2]
env = UnityPy.load(raw_dir)

transforms_by_tid = {}
transforms_by_gid = {}
boxes = []
spawn_targets = {}

for obj in env.objects:
    af = str(getattr(obj.assets_file, "name", "") or "").lower()
    if "level3" not in af:
        continue
    tn = obj.type.name
    try:
        if tn == "GameObject":
            d = obj.read()
            nm = str(getattr(d, "m_Name", "") or "")
            if nm in ("PlayerOutsideBed1", "BedCam1", "BedSovrum1", "bedHead1"):
                spawn_targets[int(obj.path_id)] = nm
        elif tn == "Transform":
            d = obj.read()
            gid = int(d.m_GameObject.path_id)
            lp, lr, ls = d.m_LocalPosition, d.m_LocalRotation, d.m_LocalScale
            pos = (float(lp.x), float(lp.y), float(lp.z))
            rot = (float(lr.x), float(lr.y), float(lr.z), float(lr.w))
            sc  = (float(ls.x), float(ls.y), float(ls.z))
            father = int(d.m_Father.path_id) if hasattr(d, "m_Father") else 0
            transforms_by_tid[int(obj.path_id)] = (pos, rot, sc, father, gid)
            transforms_by_gid[gid] = (pos, rot, sc, father, int(obj.path_id))
        elif tn == "BoxCollider":
            d = obj.read()
            if not getattr(d, "m_Enabled", True):
                continue
            if getattr(d, "m_IsTrigger", False):
                continue
            gid = int(d.m_GameObject.path_id)
            c, sz = d.m_Center, d.m_Size
            boxes.append((gid, float(c.x), float(c.y), float(c.z), abs(float(sz.x)), abs(float(sz.y)), abs(float(sz.z))))
    except Exception:
        pass

def qmul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (
        aw*bx + ax*bw + ay*bz - az*by,
        aw*by - ax*bz + ay*bw + az*bx,
        aw*bz + ax*by - ay*bx + az*bw,
        aw*bw - ax*bx - ay*by - az*bz,
    )

def qrot(q, v):
    x, y, z, w = q
    vx, vy, vz = v
    tx = 2.0 * (y*vz - z*vy)
    ty = 2.0 * (z*vx - x*vz)
    tz = 2.0 * (x*vy - y*vx)
    return (
        vx + w*tx + (y*tz - z*ty),
        vy + w*ty + (z*tx - x*tz),
        vz + w*tz + (x*ty - y*tx),
    )

def mat4_trs(pos, rot, sc):
    # columns of basis vectors + translation
    rx = qrot(rot, (sc[0], 0.0, 0.0))
    ry = qrot(rot, (0.0, sc[1], 0.0))
    rz = qrot(rot, (0.0, 0.0, sc[2]))
    return (rx, ry, rz, pos)

def mat4_mul(a, b):
    # apply a to b
    def xf_vec(m, v):
        rx, ry, rz, _ = m
        return (
            rx[0]*v[0] + ry[0]*v[1] + rz[0]*v[2],
            rx[1]*v[0] + ry[1]*v[1] + rz[1]*v[2],
            rx[2]*v[0] + ry[2]*v[1] + rz[2]*v[2],
        )
    def xf_pt(m, p):
        v = xf_vec(m, p)
        return (v[0]+m[3][0], v[1]+m[3][1], v[2]+m[3][2])
    return (xf_vec(a, b[0]), xf_vec(a, b[1]), xf_vec(a, b[2]), xf_pt(a, b[3]))

world_cache = {}
def get_world(tid, depth=0):
    if depth > 40 or tid not in transforms_by_tid:
        return ((1.0,0.0,0.0),(0.0,1.0,0.0),(0.0,0.0,1.0),(0.0,0.0,0.0))
    if tid in world_cache:
        return world_cache[tid]
    pos, rot, sc, father, _ = transforms_by_tid[tid]
    local = mat4_trs(pos, rot, sc)
    if father and father in transforms_by_tid:
        res = mat4_mul(get_world(father, depth+1), local)
    else:
        res = local
    world_cache[tid] = res
    return res

def xf_pt(m, p):
    rx, ry, rz, t = m
    return (
        rx[0]*p[0] + ry[0]*p[1] + rz[0]*p[2] + t[0],
        rx[1]*p[0] + ry[1]*p[1] + rz[1]*p[2] + t[1],
        rx[2]*p[0] + ry[2]*p[1] + rz[2]*p[2] + t[2],
    )

aabbs = []
d_notr = d_nan = d_far = d_thin = d_huge = 0
samples = []
for gid, cx, cy, cz, sx, sy, sz in boxes:
    if gid not in transforms_by_gid:
        d_notr += 1
        continue
    _, _, _, _, tid = transforms_by_gid[gid]
    m = get_world(tid)
    hx, hy, hz = sx*0.5, sy*0.5, sz*0.5
    pts = [
        xf_pt(m, (cx + dx*hx, cy + dy*hy, cz + dz*hz))
        for dx in (-1.0, 1.0) for dy in (-1.0, 1.0) for dz in (-1.0, 1.0)
    ]
    xs, ys, zs = [p[0] for p in pts], [p[1] for p in pts], [p[2] for p in pts]
    mnx, mxx = min(xs), max(xs)
    mny, mxy = min(ys), max(ys)
    mnz, mxz = min(zs), max(zs)
    dx_, dy_, dz_ = (mxx-mnx), (mxy-mny), (mxz-mnz)
    vals = (mnx, mny, mnz, mxx, mxy, mxz)
    if not all(math.isfinite(v) for v in vals):
        d_nan += 1
    elif not all(abs(v) < 2000.0 for v in vals):
        d_far += 1
        if len(samples) < 5: samples.append(("far", round(mnx,1), round(mny,1), round(mnz,1), round(dx_,1), round(dy_,1), round(dz_,1)))
    elif dx_ > 150.0 or dy_ > 150.0 or dz_ > 150.0:
        d_huge += 1
    elif max(dx_, dy_, dz_) < 0.05:
        d_thin += 1
    else:
        # Thicken flat Unity quads/walls (0.0 thickness) to solid 0.15m slab
        if dx_ < 0.15:
            mid = (mnx + mxx) * 0.5; mnx, mxx = mid - 0.075, mid + 0.075
        if dy_ < 0.15:
            mid = (mny + mxy) * 0.5; mny, mxy = mid - 0.075, mid + 0.075
        if dz_ < 0.15:
            mid = (mnz + mxz) * 0.5; mnz, mxz = mid - 0.075, mid + 0.075
        aabbs.append((mnx, mny, mnz, mxx, mxy, mxz))
print(f"COL_DROP no_tr={d_notr} nan={d_nan} far={d_far} huge={d_huge} thin={d_thin} kept={len(aabbs)} samples={samples}", flush=True)

for gid, nm in spawn_targets.items():
    if gid in transforms_by_gid:
        _, _, _, _, tid = transforms_by_gid[gid]
        wx, wy, wz = get_world(tid)[3]
        print(f"WORLD_SPAWN {nm}=({wx:.2f},{wy:.2f},{wz:.2f})", flush=True)

total_bc = 0; dis_bc = 0; trig_bc = 0
for obj in env.objects:
    af = str(getattr(obj.assets_file, "name", "") or "").lower()
    if "level3" not in af:
        continue
    tn = obj.type.name
    try:
        if tn == "BoxCollider":
            total_bc += 1
            d = obj.read()
            if not getattr(d, "m_Enabled", True):
                dis_bc += 1
            elif getattr(d, "m_IsTrigger", False):
                trig_bc += 1
    except Exception:
        pass
print(f"BC_STATS total={total_bc} disabled={dis_bc} trigger={trig_bc} boxes_kept={len(boxes)}", flush=True)
os.makedirs(os.path.dirname(out_bin), exist_ok=True)
with open(out_bin, "wb") as f:
    f.write(struct.pack("<4sI", b"GCOL", len(aabbs)))
    for b in aabbs:
        f.write(struct.pack("<6f", *b))
print(f"COLLIDERS_OK count={len(aabbs)} size={os.path.getsize(out_bin)}B", flush=True)
