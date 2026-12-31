import os, sys, math, struct
import UnityPy
from PIL import Image

raw_dir = sys.argv[1]
out_bin = sys.argv[2]

def bswap_f(x):
    try:
        v = struct.unpack('>f', struct.pack('<f', x))[0]
        return v if math.isfinite(v) else 0.0
    except Exception:
        return 0.0

def smart_fix_vec3(pts):
    if not pts: return pts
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
    if not pts: return pts
    sw = [(bswap_f(u), bswap_f(v)) for u,v in pts]
    def good(a):
        return sum(1 for u,v in a[:80] if math.isfinite(u) and math.isfinite(v) and abs(u) < 20.0 and abs(v) < 20.0)
    return sw if good(sw) >= good(pts) else pts

def parse_obj_v_vt(text):
    vs, vts = [], []
    for line in text.splitlines():
        if line.startswith("v "):
            p = line.split()
            if len(p) >= 4: vs.append((float(p[1]), float(p[2]), float(p[3])))
        elif line.startswith("vt "):
            p = line.split()
            if len(p) >= 3: vts.append((float(p[1]), float(p[2])))
    return vs, vts

def read_indices_be(mesh_data, vcount):
    buf = mesh_data.m_IndexBuffer
    if not buf: return []
    b = bytes(buf) if isinstance(buf, (bytes, bytearray)) else bytes(int(x) & 0xFF for x in buf)
    n = len(b) // 2
    idx_be = list(struct.unpack(f'>{n}H', b[:n*2]))
    idx_le = list(struct.unpack(f'<{n}H', b[:n*2]))
    ok_be = sum(1 for i in idx_be[:300] if i < vcount)
    ok_le = sum(1 for i in idx_le[:300] if i < vcount)
    return idx_be if ok_be >= ok_le else idx_le

def trs_mat(pos, rot, scale):
    px, py, pz = pos
    qx, qy, qz, qw = rot
    sx, sy, sz = scale
    ql = math.sqrt(qx*qx + qy*qy + qz*qz + qw*qw)
    if ql > 1e-8: qx, qy, qz, qw = qx/ql, qy/ql, qz/ql, qw/ql
    else: qx, qy, qz, qw = 0.0, 0.0, 0.0, 1.0
    xx, yy, zz = qx*qx, qy*qy, qz*qz
    xy, xz, yz = qx*qy, qx*qz, qy*qz
    wx, wy, wz = qw*qx, qw*qy, qw*qz
    m = [0.0]*16
    m[0]  = (1.0 - 2.0*(yy + zz)) * sx
    m[1]  = (2.0*(xy + wz)) * sx
    m[2]  = (2.0*(xz - wy)) * sx
    m[4]  = (2.0*(xy - wz)) * sy
    m[5]  = (1.0 - 2.0*(xx + zz)) * sy
    m[6]  = (2.0*(yz + wx)) * sy
    m[8]  = (2.0*(xz + wy)) * sz
    m[9]  = (2.0*(yz - wx)) * sz
    m[10] = (1.0 - 2.0*(xx + yy)) * sz
    m[12] = px; m[13] = py; m[14] = pz; m[15] = 1.0
    return m

def m4mul(a, b):
    r = [0.0]*16
    for c in range(4):
        for row in range(4):
            r[c*4+row] = (a[0*4+row]*b[c*4+0] + a[1*4+row]*b[c*4+1] +
                          a[2*4+row]*b[c*4+2] + a[3*4+row]*b[c*4+3])
    return r

def mat_det3(m):
    a, b, c = m[0], m[4], m[8]
    d, e, f = m[1], m[5], m[9]
    g, h, i = m[2], m[6], m[10]
    return a*(e*i - f*h) - b*(d*i - f*g) + c*(d*h - e*g)

def flip_mesh_winding(verts):
    out = []
    for i in range(0, len(verts) - (len(verts) % 15), 15):
        # Swap triangle vertices 1 and 2 (each vertex has 5 floats: x,y,z,u,v)
        out.extend(verts[i:i+5])
        out.extend(verts[i+10:i+15])
        out.extend(verts[i+5:i+10])
    return out

def make_cube():
    faces = [
        ((-0.5,-0.5, 0.5),( 0.5,-0.5, 0.5),( 0.5, 0.5, 0.5),(-0.5, 0.5, 0.5)),
        (( 0.5,-0.5,-0.5),(-0.5,-0.5,-0.5),(-0.5, 0.5,-0.5),( 0.5, 0.5,-0.5)),
        ((-0.5,-0.5,-0.5),(-0.5,-0.5, 0.5),(-0.5, 0.5, 0.5),(-0.5, 0.5,-0.5)),
        (( 0.5,-0.5, 0.5),( 0.5,-0.5,-0.5),( 0.5, 0.5,-0.5),( 0.5, 0.5, 0.5)),
        ((-0.5, 0.5, 0.5),( 0.5, 0.5, 0.5),( 0.5, 0.5,-0.5),(-0.5, 0.5,-0.5)),
        ((-0.5,-0.5,-0.5),( 0.5,-0.5,-0.5),( 0.5,-0.5, 0.5),(-0.5,-0.5, 0.5)),
    ]
    out = []
    for a, b, c, d in faces:
        out.extend([a[0],a[1],a[2],0,0, b[0],b[1],b[2],1,0, c[0],c[1],c[2],1,1,
                    a[0],a[1],a[2],0,0, c[0],c[1],c[2],1,1, d[0],d[1],d[2],0,1])
    return out

print(f"Loading raw PS3 assets from {raw_dir}...", flush=True)
env = UnityPy.load(raw_dir)

# Pass 1: index ALL Mesh, Material, Texture2D ObjectReaders by path_id
mesh_objs_by_pid = {}
mat_objs_by_pid = {}
tex_objs_by_pid = {}
transforms_by_tid = {}
transforms_by_gid = {}
mesh_filters = {}
mesh_renderers = {}
mr_enabled = {}
skinned_renderers = {}  # gid -> (mpid, mat_pptr)
go_names = {}
go_active = {}

for obj in env.objects:
    af = str(getattr(obj.assets_file, "name", "") or "")
    tn = obj.type.name
    pid = int(obj.path_id)
    if tn == "Mesh":
        if pid not in mesh_objs_by_pid or "sharedassets3" in af:
            mesh_objs_by_pid[pid] = obj
    elif tn == "Material":
        if pid not in mat_objs_by_pid or "sharedassets3" in af:
            mat_objs_by_pid[pid] = obj
    elif tn == "Texture2D":
        if pid not in tex_objs_by_pid or "sharedassets3" in af:
            tex_objs_by_pid[pid] = obj
    if "level3" not in af.lower():
        continue
    try:
        d = obj.read(check_read=False)
        if tn == "GameObject":
            go_names[pid] = getattr(d, "m_Name", "") or ""
            go_active[pid] = bool(getattr(d, "m_IsActive", True))
        elif tn == "Transform":
            gid = int(d.m_GameObject.path_id)
            lp, lr, ls = d.m_LocalPosition, d.m_LocalRotation, d.m_LocalScale
            pos = (float(lp.x), float(lp.y), float(lp.z))
            rot = (float(lr.x), float(lr.y), float(lr.z), float(lr.w))
            sc  = (float(ls.x), float(ls.y), float(ls.z))
            father = int(d.m_Father.path_id) if hasattr(d, "m_Father") else 0
            rec = (pos, rot, sc, father, gid)
            transforms_by_tid[pid] = rec
            transforms_by_gid[gid] = rec
        elif tn == "MeshFilter":
            gid = int(d.m_GameObject.path_id)
            mpid = int(getattr(d.m_Mesh, "path_id", 0))
            if mpid != 0:
                mesh_filters[gid] = mpid
        elif tn == "MeshRenderer":
            gid = int(d.m_GameObject.path_id)
            mr_enabled[gid] = bool(getattr(d, "m_Enabled", True))
            if d.m_Materials:
                if getattr(d.m_Materials[0], "path_id", 0) != 0:
                    mesh_renderers[gid] = d.m_Materials[0]
        elif tn == "SkinnedMeshRenderer":
            gid = int(d.m_GameObject.path_id)
            mpid = int(getattr(d.m_Mesh, "path_id", 0))
            matp = d.m_Materials[0] if (d.m_Materials and getattr(d.m_Materials[0], "path_id", 0) != 0) else None
            if mpid != 0:
                skinned_renderers[gid] = (mpid, matp)
    except Exception:
        pass

print(f"Indexed mr={len(mesh_renderers)} meshes={len(mesh_objs_by_pid)} mats={len(mat_objs_by_pid)} tex={len(tex_objs_by_pid)} lvl3_mf={len(mesh_filters)}", flush=True)

tid_by_gid = {rec[4]: tid for tid, rec in transforms_by_tid.items()}

# Check full ancestor chain for m_IsActive (fixes ~284 hidden/duplicate meshes from Build #57)
active_cache = {}
def is_active_in_hierarchy(gid):
    if gid in active_cache:
        return active_cache[gid]
    cur = gid
    res = True
    for _ in range(40):
        if not go_active.get(cur, True):
            res = False
            break
        tid = tid_by_gid.get(cur)
        if not tid or tid not in transforms_by_tid:
            break
        father = transforms_by_tid[tid][3]
        if not father or father not in transforms_by_tid:
            break
        cur = transforms_by_tid[father][4]
    active_cache[gid] = res
    return res

world_cache = {}
def get_world(tid, depth=0):
    if tid in world_cache: return world_cache[tid]
    if depth > 40 or tid not in transforms_by_tid:
        return [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1]
    pos, rot, sc, father, _ = transforms_by_tid[tid]
    local = trs_mat(pos, rot, sc)
    w = m4mul(get_world(father, depth+1), local) if (father and father in transforms_by_tid) else local
    world_cache[tid] = w
    return w

mesh_map = {}
mesh_flip_map = {}
mesh_list = []
MAX_TRIS_PER_MESH = 12000

def get_mesh_idx(mpid, flip_winding=False):
    if flip_winding and mpid in mesh_flip_map:
        return mesh_flip_map[mpid]
    if not flip_winding and mpid in mesh_map:
        return mesh_map[mpid]

    if mpid in mesh_map:
        base_idx = mesh_map[mpid]
    elif mpid == 10202:
        base_idx = len(mesh_list)
        mesh_map[mpid] = base_idx
        mesh_list.append(make_cube())
    else:
        obj = mesh_objs_by_pid.get(mpid)
        if obj is None:
            return -1
        try:
            m = obj.read(check_read=False)
            txt = m.export()
            vs, vts = parse_obj_v_vt(txt)
            vs = smart_fix_vec3(vs)
            vts = smart_fix_vec2(vts)
            if not vs: return -1
            idx = read_indices_be(m, len(vs))
            out = []
            limit = min(len(idx) - (len(idx) % 3), MAX_TRIS_PER_MESH * 3)
            for i in range(0, limit, 3):
                i0, i1, i2 = idx[i], idx[i+1], idx[i+2]
                if i0 >= len(vs) or i1 >= len(vs) or i2 >= len(vs): continue
                tri = []
                ok = True
                for vi in (i0, i1, i2):
                    x, y, z = vs[vi]
                    u, v = vts[vi] if vi < len(vts) else (0.0, 0.0)
                    vals = (x, y, z, u, 1.0 - v)
                    if not all(math.isfinite(val) for val in vals):
                        ok = False; break
                    tri.extend(vals)
                if ok: out.extend(tri)
            if len(out) < 15: return -1
            base_idx = len(mesh_list)
            mesh_map[mpid] = base_idx
            mesh_list.append(out)
        except Exception:
            return -1

    if not flip_winding:
        return base_idx
    flipped_idx = len(mesh_list)
    mesh_list.append(flip_mesh_winding(mesh_list[base_idx]))
    mesh_flip_map[mpid] = flipped_idx
    return flipped_idx

TEX_SIZE = 256
HD_TEX_SIZE = 512
UHD_TEX_SIZE = 1024
HD_BUDGET = 120
hd_used = 0
uhd_used = 0
hd_keys = ("granny", "wall", "floor", "wood", "door", "plaster", "golv", "brick", "carpet", "rug", "bed", "kitchen", "ceil", "roof", "metal", "tile", "dirt", "stone", "stair", "rail", "table", "shelf", "drawer", "closet", "window", "frame", "paint", "picture", "concrete", "iron", "steel", "rust")
tex_map = {}
tex_list = []   # list of (tw, th, bytes)
MAX_TEX = 400

tex_errs = 0
def get_tex_idx(mat_pptr):
    global tex_errs, hd_used, uhd_used
    if mat_pptr is None: return -1
    try:
        mat = mat_pptr.read()
        sp = getattr(mat, "m_SavedProperties", None)
        if not sp: return -1
        for k, v in getattr(sp, "m_TexEnvs", []):
            if ("MainTex" in str(k) or len(tex_list) == 0) and getattr(v, "m_Texture", None) is not None and int(getattr(v.m_Texture, "path_id", 0)) != 0:
                tp = v.m_Texture
                t = tp.read()
                tname = getattr(t, "m_Name", "") or str(int(tp.path_id))
                if tname in tex_map: return tex_map[tname]
                if len(tex_list) >= MAX_TEX: return -1
                raw_img = t.image.convert("RGBA")
                nl = tname.lower()
                want_uhd = ("grannytexture1.8" in nl or "chapter_two_nightmare_texture" in nl) and (raw_img.width >= 1024 or raw_img.height >= 1024) and uhd_used < 2
                want_hd = (not want_uhd) and (hd_used < HD_BUDGET) and (raw_img.width >= 512 or raw_img.height >= 512) and any(k in nl for k in hd_keys)
                if want_uhd:
                    ts = UHD_TEX_SIZE
                    uhd_used += 1
                elif want_hd:
                    ts = HD_TEX_SIZE
                    hd_used += 1
                else:
                    ts = TEX_SIZE
                img = raw_img.resize((ts, ts), Image.LANCZOS)
                tex_map[tname] = len(tex_list)
                tex_list.append((ts, ts, img.tobytes()))
                if len(tex_list) <= 3: print(f"TEX_OK[{len(tex_list)-1}]={tname}", flush=True)
                return tex_map[tname]
    except Exception as e:
        if tex_errs < 5:
            print(f"tex_err: {e}", flush=True)
        tex_errs += 1
    return -1

instances = []
inst_gids = []
skip_words = ("about", "button", "canvas", "text", "logo", "credit", "font", "collider", "trigger", "hitbox", "raycast", "navmesh", "patrol", "blocker")
pos_xs, pos_ys, pos_zs = [], [], []
skipped_inactive = 0
skipped_disabled = 0
flipped_neg_scale = 0
bat_bloody_ok = 0

for gid, mpid in mesh_filters.items():
    if gid not in transforms_by_gid: continue
    name = (go_names.get(gid, "") or "").lower()
    if any(w in name for w in skip_words): continue
    if not is_active_in_hierarchy(gid):
        skipped_inactive += 1
        continue
    if not mr_enabled.get(gid, True):
        skipped_disabled += 1
        continue
    wmat = get_world(tid_by_gid[gid])
    wx, wy, wz = wmat[12], wmat[13], wmat[14]
    if not (math.isfinite(wx) and math.isfinite(wy) and math.isfinite(wz)): continue
    if abs(wx) > 500 or abs(wy) > 500 or abs(wz) > 500: continue
    neg = mat_det3(wmat) < 0.0
    mi = get_mesh_idx(mpid, flip_winding=neg)
    if mi < 0: continue
    if neg:
        flipped_neg_scale += 1
    ti = get_tex_idx(mesh_renderers.get(gid))
    instances.append((mi, ti, wmat)); inst_gids.append(gid)
    pos_xs.append(wx); pos_ys.append(wy); pos_zs.append(wz)
    if "batbloody" in name:
        bat_bloody_ok += 1

print(f"FILTER_STATS skipped_inactive={skipped_inactive} skipped_disabled={skipped_disabled} flipped_neg_scale={flipped_neg_scale} bat_bloody={bat_bloody_ok}", flush=True)

# Inject authentic SkinnedMeshRenderer Granny model (mesh_pid=800) right into scene
granny_added = 0
for gid, (mpid, matp) in skinned_renderers.items():
    nm = (go_names.get(gid, "") or "").lower()
    if nm != "granny" and mpid != 800:
        continue
    if gid not in tid_by_gid:
        continue
    wmat = get_world(tid_by_gid[gid])
    wx, wy, wz = wmat[12], wmat[13], wmat[14]
    if not (math.isfinite(wx) and math.isfinite(wy) and math.isfinite(wz)):
        continue
    mi = get_mesh_idx(mpid, flip_winding=(mat_det3(wmat) < 0.0))
    if mi < 0:
        print(f"GRANNY_MESH_FAIL gid={gid} mpid={mpid}", flush=True)
        continue
    ti = get_tex_idx(matp)
    instances.append((mi, ti, wmat)); inst_gids.append(gid)
    granny_added += 1
    print(f"GRANNY_MESH_OK inst={len(instances)-1} gid={gid} mpid={mpid} tex={ti} pos=({wx:.2f},{wy:.2f},{wz:.2f})", flush=True)
if granny_added == 0:
    print("GRANNY_MESH_WARN none_added", flush=True)

if pos_xs:
    pos_xs.sort(); pos_ys.sort(); pos_zs.sort()
    sx, sy, sz = -30.45, 11.62, 97.30  # fallback
    for _go in env.objects:
        if _go.type.name == "GameObject" and "level3" in str(getattr(_go.assets_file, "name", "") or "").lower():
            try:
                _nm = str(getattr(_go.read(), "m_Name", "") or "")
                if _nm == "PlayerOutsideBed1" and int(_go.path_id) in tid_by_gid:
                    _m = get_world(tid_by_gid[int(_go.path_id)])
                    sx, sy, sz = _m[12], _m[13] + 4.6, _m[14]
                    print(f"LVL3_SPAWN_FOUND {_nm}=({sx:.2f},{sy:.2f},{sz:.2f})", flush=True)
                    break
            except Exception:
                pass
else:
    sx, sy, sz = 0.0, 2.0, 5.0

os.makedirs(os.path.dirname(out_bin), exist_ok=True)
with open(out_bin, "wb") as f:
    f.write(struct.pack("<4sIIIfff", b"GHSE", len(tex_list), len(mesh_list), len(instances), sx, sy, sz))
    for tw, th, rgba in tex_list:
        f.write(struct.pack("<II", tw, th))
        f.write(rgba)
    print(f"TEX_HD1024={uhd_used} TEX_HD512={hd_used} TOTAL={len(tex_list)}", flush=True)
    for verts in mesh_list:
        f.write(struct.pack("<I", len(verts) // 5))
        f.write(struct.pack(f"<{len(verts)}f", *verts))
    for mi, ti, wmat in instances:
        f.write(struct.pack("<ii16f", mi, ti, *wmat))

    # --- GEXT footer: real level3 BedCam1 + GrannyPos + separated Doors vs Drawers ---
    _go_names = go_names
    _bed_x, _bed_y, _bed_z = sx - 1.94, sy - 1.35, sz - 0.66
    _gr_x, _gr_y, _gr_z = 0.0, 0.0, 0.0
    for _gid, _nm in _go_names.items():
        if _gid not in tid_by_gid:
            continue
        _nml = _nm.lower()
        if _nm == "BedCam1":
            _bm = get_world(tid_by_gid[_gid])
            _bed_x, _bed_y, _bed_z = float(_bm[12]), float(_bm[13]) + 0.5, float(_bm[14])
            print(f"GEXT_BEDCAM1=({_bed_x:.2f},{_bed_y:.2f},{_bed_z:.2f})", flush=True)
        elif "grannystart" in _nml or _nm == "Granny":
            _gm = get_world(tid_by_gid[_gid])
            _gr_x, _gr_y, _gr_z = float(_gm[12]), float(_gm[13]), float(_gm[14])
            print(f"GEXT_GRANNY=({_gr_x:.2f},{_gr_y:.2f},{_gr_z:.2f})", flush=True)

    # Separate real DoorController (script_pid=183) & DrawerInteract (script_pid=99)
    _real_door_gids = set()
    _real_drawer_gids = set()
    for _mb in env.objects:
        if _mb.type.name == "MonoBehaviour" and "level3" in str(getattr(_mb.assets_file, "name", "") or "").lower():
            try:
                _raw = _mb.get_raw_data()
                if len(_raw) >= 32:
                    _spid = struct.unpack(">q", _raw[20:28])[0]
                    _ggid = struct.unpack(">q", _raw[4:12])[0]
                    if _spid == 183:
                        _real_door_gids.add(_ggid)
                    elif _spid == 99:
                        _real_drawer_gids.add(_ggid)
            except Exception:
                pass
    print(f"REAL_DOOR_CTRL={len(_real_door_gids)} REAL_DRAWER_CTRL={len(_real_drawer_gids)}", flush=True)

    _door_idxs = []
    _drawer_cnt = 0
    if "inst_gids" in locals() and len(inst_gids) == len(instances):
        for _ii, _gid in enumerate(inst_gids):
            _nm = _go_names.get(_gid, "").lower()
            _is_drawer_ctrl = (_gid in _real_drawer_gids)
            _is_door_ctrl = (_gid in _real_door_gids)
            _is_drawer_name = any(w in _nm for w in ("drawer", "byroloda", "loda"))
            _is_door_name = any(good in _nm for good in ("door", "puerta", "lucka", "baklucka", "planka")) and not any(bad in _nm for bad in ("frame", "trigger", "lock", "keypad", "handle", "knob", "sensor", "stopper", "button", "text", "parent", "holder", "all_"))
            if _is_drawer_ctrl or _is_drawer_name:
                # High bit 0x80000000 marks authentic sliding DrawerInteract
                _door_idxs.append(_ii | 0x80000000)
                _drawer_cnt += 1
            elif _is_door_ctrl or _is_door_name:
                _door_idxs.append(_ii)
    f.write(struct.pack("<4s6fI", b"GEXT", _bed_x, _bed_y, _bed_z, _gr_x, _gr_y, _gr_z, len(_door_idxs)))
    for _ii in _door_idxs:
        f.write(struct.pack("<I", _ii))
    print(f"GEXT_DONE total={len(_door_idxs)} doors={len(_door_idxs)-_drawer_cnt} drawers={_drawer_cnt}", flush=True)

sz_mb = os.path.getsize(out_bin) / (1024*1024)
print(f"PACK_HOUSE_DONE tex={len(tex_list)} mesh={len(mesh_list)} inst={len(instances)} spawn=({sx:.2f},{sy:.2f},{sz:.2f}) size={sz_mb:.2f}MB", flush=True)