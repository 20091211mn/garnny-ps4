import os, sys, json, math, struct
import UnityPy

raw_dir = sys.argv[1]
print(f"Loading {raw_dir}...", flush=True)
env = UnityPy.load(raw_dir)

def bswap_f(x):
    try:
        v = struct.unpack('>f', struct.pack('<f', x))[0]
        return v if math.isfinite(v) else 0.0
    except Exception:
        return 0.0

def smart_fix_vec3(pts):
    if not pts:
        return pts, False
    good_raw = sum(1 for x,y,z in pts[:50] if all(math.isfinite(c) and abs(c) < 1e4 for c in (x,y,z)))
    sw = [(bswap_f(x), bswap_f(y), bswap_f(z)) for x,y,z in pts]
    good_sw = sum(1 for x,y,z in sw[:50] if all(math.isfinite(c) and abs(c) < 1e4 for c in (x,y,z)))
    # Check bounding spread
    def spread(a):
        xs = [p[0] for p in a[:200] if math.isfinite(p[0])]
        ys = [p[1] for p in a[:200] if math.isfinite(p[1])]
        if not xs or not ys: return 1e30
        return max(max(xs)-min(xs), max(ys)-min(ys))
    sr, ss = spread(pts), spread(sw)
    use_sw = (good_sw > good_raw) or (good_sw == good_raw and 1e-4 < ss < sr and sr > 1e3) or (sr > 1e5 and ss < 1e4)
    return (sw if use_sw else pts), use_sw

def read_indices_be(mesh_data, vcount):
    buf = mesh_data.m_IndexBuffer
    if not buf:
        return []
    if isinstance(buf, (bytes, bytearray)):
        b = bytes(buf)
    else:
        b = bytes(int(x) & 0xFF for x in buf)
    n = len(b) // 2
    idx_be = list(struct.unpack(f'>{n}H', b[:n*2]))
    idx_le = list(struct.unpack(f'<{n}H', b[:n*2]))
    ok_be = sum(1 for i in idx_be[:300] if i < vcount)
    ok_le = sum(1 for i in idx_le[:300] if i < vcount)
    return (idx_be, 'BE', ok_be) if ok_be >= ok_le else (idx_le, 'LE', ok_le)

def parse_obj_verts(text):
    vs, vts = [], []
    for line in text.splitlines():
        if line.startswith('v '):
            p = line.split()
            vs.append((float(p[1]), float(p[2]), float(p[3])))
        elif line.startswith('vt '):
            p = line.split()
            vts.append((float(p[1]), float(p[2])))
    return vs, vts

def get_mat_tex_name(mat_pptr):
    try:
        mat = mat_pptr.read()
        tex_envs = mat.m_SavedProperties.m_TexEnvs
        for k, v in tex_envs:
            if k == '_MainTex' and hasattr(v, 'm_Texture') and v.m_Texture.path_id != 0:
                t = v.m_Texture.read()
                return getattr(t, 'm_Name', '')
    except Exception:
        pass
    return ''

targets = ['Wheelchair', 'MomIsChained', 'MeatOnPlate']
mesh_report = {}
scene_samples = []
drawables = 0
matched_tex = 0

for obj in env.objects:
    tname = obj.type.name
    if tname == 'Mesh':
        try:
            d = obj.read(check_read=False)
            name = getattr(d, 'm_Name', '')
            if any(t in name for t in targets) and name not in mesh_report:
                txt = d.export()
                vs, vts = parse_obj_verts(txt)
                vs_f, sw = smart_fix_vec3(vs)
                vcount = len(vs_f)
                idx, mode, ok = read_indices_be(d, vcount)
                xs = [p[0] for p in vs_f]; ys = [p[1] for p in vs_f]; zs = [p[2] for p in vs_f]
                bbox = [round(min(xs),3), round(max(xs),3), round(min(ys),3), round(max(ys),3), round(min(zs),3), round(max(zs),3)] if vs_f else []
                mesh_report[name] = {
                    'verts': vcount, 'uvs': len(vts), 'swapped_v': sw,
                    'idx_len': len(idx), 'tris': len(idx)//3, 'idx_endian': mode,
                    'idx_valid_first300': ok, 'idx_max': max(idx) if idx else -1,
                    'idx_first9': idx[:9], 'bbox': bbox
                }
        except Exception as e:
            print(f"Mesh err: {e}", flush=True)
    elif tname == 'GameObject' and 'level1' in str(getattr(obj.assets_file, 'name', '')):
        try:
            go = obj.read(check_read=False)
            gname = getattr(go, 'm_Name', '')
            mesh_name = ''
            tex_name = ''
            pos = None
            for c in go.m_Component:
                comp = c.component.read(check_read=False)
                ct = comp.type.name if hasattr(comp, 'type') else type(comp).__name__
                if 'Transform' in ct:
                    lp = comp.m_LocalPosition
                    pos = (round(float(lp.x), 3), round(float(lp.y), 3), round(float(lp.z), 3))
                elif 'MeshFilter' in ct:
                    if comp.m_Mesh.path_id != 0:
                        m = comp.m_Mesh.read(check_read=False)
                        mesh_name = getattr(m, 'm_Name', '')
                elif 'MeshRenderer' in ct:
                    if comp.m_Materials:
                        tex_name = get_mat_tex_name(comp.m_Materials[0])
            if mesh_name:
                drawables += 1
                if tex_name:
                    matched_tex += 1
                if len(scene_samples) < 12 or any(t in gname or t in mesh_name for t in targets):
                    scene_samples.append({'go': gname, 'mesh': mesh_name, 'tex': tex_name, 'pos': pos})
        except Exception:
            pass

out = {
    'mesh_report': mesh_report,
    'level1_drawables': drawables,
    'level1_matched_tex': matched_tex,
    'scene_samples': scene_samples[:20],
}
print("CLEAN_CHECK_JSON=" + json.dumps(out, indent=2), flush=True)
