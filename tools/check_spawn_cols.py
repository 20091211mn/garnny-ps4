import sys, json, math
import UnityPy

env = UnityPy.load(sys.argv[1])
t_by_tid, t_by_gid, g_names = {}, {}, {}
spawns, col_errs, col_ok = [], [], 0
sample_col = None

for obj in env.objects:
    af = str(getattr(obj.assets_file, "name", "") or "").lower()
    if "level1" not in af:
        continue
    tn = obj.type.name
    try:
        d = obj.read(check_read=False)
        if tn == "GameObject":
            g_names[int(obj.path_id)] = getattr(d, "m_Name", "") or ""
        elif tn == "Transform":
            gid = int(d.m_GameObject.path_id)
            lp = d.m_LocalPosition
            ls = d.m_LocalScale
            father = int(d.m_Father.path_id) if hasattr(d, "m_Father") else 0
            rec = ((float(lp.x), float(lp.y), float(lp.z)), (float(ls.x), float(ls.y), float(ls.z)), father, gid)
            t_by_tid[int(obj.path_id)] = rec
            t_by_gid[gid] = (rec, int(obj.path_id))
        elif tn == "BoxCollider":
            if sample_col is None:
                sample_col = [a for a in dir(d) if not a.startswith("_")][:25]
            c = getattr(d, "m_Center", None)
            sz = getattr(d, "m_Size", None)
            if c is not None and sz is not None:
                col_ok += 1
    except Exception as e:
        if tn == "BoxCollider" and len(col_errs) < 5:
            col_errs.append(str(e))

def wpos(tid, depth=0):
    if depth > 40 or tid not in t_by_tid: return (0.0, 0.0, 0.0)
    (px,py,pz), (sx,sy,sz), father, _ = t_by_tid[tid]
    if father and father in t_by_tid:
        fx,fy,fz = wpos(father, depth+1)
        return (fx+px, fy+py, fz+pz)
    return (px,py,pz)

keys = ("player", "start", "spawn", "bed", "pillow", "säng", "camera", "wake")
for gid, nm in g_names.items():
    nl = nm.lower()
    if any(k in nl for k in keys) and gid in t_by_gid:
        _, tid = t_by_gid[gid]
        x, y, z = wpos(tid)
        if all(math.isfinite(v) and abs(v) < 500 for v in (x,y,z)):
            spawns.append({"name": nm, "pos": [round(x,2), round(y,2), round(z,2)]})

print("SPAWN_COL_JSON=" + json.dumps({
    "box_col_ok": col_ok,
    "box_col_errs": col_errs,
    "box_col_attrs": sample_col,
    "spawns": spawns[:35],
}, indent=2), flush=True)
