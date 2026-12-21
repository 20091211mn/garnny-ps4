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

def trs_mat(pos, rot, scale):
    px, py, pz = pos
    qx, qy, qz, qw = rot
    sx, sy, sz = scale
    # Normalize quaternion
    ql = math.sqrt(qx*qx + qy*qy + qz*qz + qw*qw)
    if ql > 1e-8:
        qx, qy, qz, qw = qx/ql, qy/ql, qz/ql, qw/ql
    else:
        qx, qy, qz, qw = 0.0, 0.0, 0.0, 1.0
    xx, yy, zz = qx*qx, qy*qy, qz*qz
    xy, xz, yz = qx*qy, qx*qz, qy*qz
    wx, wy, wz = qw*qx, qw*qy, qw*qz
    # Column-major 4x4 (OpenGL)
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

# Pass 1: collect level1 scene graph
transforms_by_tid = {}
transforms_by_gid = {}
mesh_filters = {}
mesh_renderers = {}
go_names = {}
go_active = {}
cam_pos = None

for obj in env.objects:
    af = str(getattr(obj.assets_file, "name", "") or "")
    if "level1" not in af.lower():
        continue
    tn = obj.type.name
    try:
        d = obj.read(check_read=False)
        if tn == "GameObject":
            go_names[obj.path_id] = getattr(d, "m_Name", "") or ""
            go_active[obj.path_id] = bool(getattr(d, "m_IsActive", True))
        elif tn == "Transform":
            gid = d.m_GameObject.path_id
            lp, lr, ls = d.m_LocalPosition, d.m_LocalRotation, d.m_LocalScale
            pos = (float(lp.x), float(lp.y), float(lp.z))
            rot = (float(lr.x), float(lr.y), float(lr.z), float(lr.w))
            sc  = (float(ls.x), float(ls.y), float(ls.z))
            father = d.m_Father.path_id if hasattr(d, "m_Father") else 0
            rec = (pos, rot, sc, father, gid)
            transforms_by_tid[obj.path_id] = rec
            transforms_by_gid[gid] = rec
        elif tn == "MeshFilter":
            gid = d.m_GameObject.path_id
            if getattr(d.m_Mesh, "path_id", 0) != 0:
                mesh_filters[gid] = d.m_Mesh
        elif tn == "MeshRenderer":
            gid = d.m_GameObject.path_id
            if d.m_Materials:
                mesh_renderers[gid] = d.m_Materials[0]
        elif tn == "Camera":
            cgid = d.m_GameObject.path_id
            cam_pos = cgid
    except Exception:
        pass

world_cache = {}
def get_world(tid, depth=0):
    if tid in world_cache:
        return world_cache[tid]
    if depth > 40 or tid not in transforms_by_tid:
        return [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1]
    pos, rot, sc, father, _ = transforms_by_tid[tid]
    local = trs_mat(pos, rot, sc)
    if father and father in transforms_by_tid:
        w = m4mul(get_world(father, depth+1), local)
    else:
        w = local
    world_cache[tid] = w
    return w

# Helper: extract mesh floats (cached by (file, path_id))
mesh_map = {}
mesh_list = []
MAX_TRIS_PER_MESH = 3500

def get_mesh_idx(pptr):
    key = (str(getattr(pptr, "file_id", 0)), int(getattr(pptr, "path_id", 0)))
    # Try read first for unique key by actual object
    pid = int(getattr(pptr, "path_id", 0))
    if pid == 10202:
        k = ("builtin", 10202)
        if k not in mesh_map:
            mesh_map[k] = len(mesh_list)
            mesh_list.append(make_cube())
        return mesh_map[k]
    try:
        m = pptr.read(check_read=False)
        mkey = (str(getattr(m, "object_reader", "")), pid, getattr(m, "m_Name", ""))
        if mkey in mesh_map:
            return mesh_map[mkey]
        txt = m.export()
        vs, vts = parse_obj_v_vt(txt)
        vs = smart_fix_vec3(vs)
        vts = smart_fix_vec2(vts)
        if not vs:
            return -1
        idx = read_indices_be(m, len(vs))
        out = []
        limit = min(len(idx) - (len(idx) % 3), MAX_TRIS_PER_MESH * 3)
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
                    ok = False; break
                tri.extend(vals)
            if ok:
                out.extend(tri)
        if len(out) < 15:
            return -1
        mesh_map[mkey] = len(mesh_list)
        mesh_list.append(out)
        return mesh_map[mkey]
    except Exception:
        return -1

# Helper: extract texture RGBA 64x64 or 128x128 (cached)
TEX_SIZE = 128
tex_map = {}
tex_list = []

def get_tex_idx(mat_pptr):
    if mat_pptr is None:
        return -1
    try:
        mat = mat_pptr.read(check_read=False)
        sp = getattr(mat, "m_SavedProperties", None)
        if not sp:
            return -1
        for k, v in getattr(sp, "m_TexEnvs", []):
            if k == "_MainTex" and getattr(v, "m_Texture", None) and v.m_Texture.path_id != 0:
                tp = v.m_Texture
                tkey = int(tp.path_id)
                if tkey in tex_map:
                    return tex_map[tkey]
                t = tp.read(check_read=False)
                tname = getattr(t, "m_Name", "") or ""
                if len(tex_list) >= 180:
                    return -1
                img = t.image.convert("RGBA").resize((TEX_SIZE, TEX_SIZE))
                tex_map[tkey] = len(tex_list)
                tex_list.append((tname, img.tobytes()))
                return tex_map[tkey]
    except Exception:
        pass
    return -1

# Build instances (skip UI/buttons/far-away menu junk)
instances = []
skip_words = ("about", "button", "canvas", "text", "logo", "credit", "font")
pos_xs, pos_ys, pos_zs = [], [], []

# Build tid lookup by gid
tid_by_gid = {rec[4]: tid for tid, rec in transforms_by_tid.items()}

for gid, mpptr in mesh_filters.items():
    if gid not in transforms_by_gid:
        continue
    name = (go_names.get(gid, "") or "").lower()
    if any(w in name for w in skip_words):
        continue
    if not go_active.get(gid, True):
        continue
    wmat = get_world(tid_by_gid[gid])
    wx, wy, wz = wmat[12], wmat[13], wmat[14]
    if not (math.isfinite(wx) and math.isfinite(wy) and math.isfinite(wz)):
        continue
    # Skip far-off menu/debug cubes
    if abs(wx) > 500 or abs(wy) > 500 or abs(wz) > 500:
        continue
    mi = get_mesh_idx(mpptr)
    if mi < 0:
        continue
    ti = get_tex_idx(mesh_renderers.get(gid))
    instances.append((mi, ti, wmat))
    pos_xs.append(wx); pos_ys.append(wy); pos_zs.append(wz)

# Compute spawn center
if pos_xs:
    pos_xs.sort(); pos_ys.sort(); pos_zs.sort()
    mid = len(pos_xs) // 2
    sx, sy, sz = pos_xs[mid], pos_ys[mid] + 1.5, pos_zs[mid]
else:
    sx, sy, sz = 0.0, 2.0, 5.0

os.makedirs(os.path.dirname(out_bin), exist_ok=True)
with open(out_bin, "wb") as f:
    # Header: magic(4) + numTex + numMesh + numInst + spawnX,Y,Z (3 floats)
    f.write(struct.pack("<4sIIIfff", b"GHSE", len(tex_list), len(mesh_list), len(instances), sx, sy, sz))
    for tname, rgba in tex_list:
        f.write(struct.pack("<II", TEX_SIZE, TEX_SIZE))
        f.write(rgba)
    for verts in mesh_list:
        vc = len(verts) // 5
        f.write(struct.pack("<I", vc))
        f.write(struct.pack(f"<{len(verts)}f", *verts))
    for mi, ti, wmat in instances:
        f.write(struct.pack("<ii16f", mi, ti, *wmat))

sz_mb = os.path.getsize(out_bin) / (1024*1024)
print(f"PACK_HOUSE_DONE tex={len(tex_list)} mesh={len(mesh_list)} inst={len(instances)} spawn=({sx:.2f},{sy:.2f},{sz:.2f}) size={sz_mb:.2f}MB", flush=True)
