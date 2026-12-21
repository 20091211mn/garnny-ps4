import sys, json, math, struct
import UnityPy

raw_dir = sys.argv[1]
env = UnityPy.load(raw_dir)

def bswap_f(x):
    try:
        v = struct.unpack('>f', struct.pack('<f', x))[0]
        return v if math.isfinite(v) else 0.0
    except Exception:
        return 0.0

def fix_vec(vals):
    if all(math.isfinite(v) and abs(v) < 5000.0 for v in vals):
        return vals, False
    sw = [bswap_f(v) for v in vals]
    return sw, True

drawables = []
tex_matched = 0
comp_types = {}

for obj in env.objects:
    af = str(getattr(obj.assets_file, "name", "") or "")
    if obj.type.name == "GameObject" and ("level1" in af.lower() or af == ""):
        try:
            go = obj.read(check_read=False)
            gname = getattr(go, "m_Name", "") or ""
            pos = None
            rot = None
            scale = None
            mesh_name = ""
            tex_name = ""
            for pair in getattr(go, "m_Component", []):
                pptr = getattr(pair, "component", pair)
                ct = getattr(pptr, "type", None)
                ctn = ct.name if hasattr(ct, "name") else str(type(pptr).__name__)
                comp_types[ctn] = comp_types.get(ctn, 0) + 1
                try:
                    c = pptr.read(check_read=False)
                except Exception:
                    continue
                cn = type(c).__name__
                comp_types["obj:" + cn] = comp_types.get("obj:" + cn, 0) + 1
                if hasattr(c, "m_LocalPosition"):
                    lp = c.m_LocalPosition
                    pos, swp = fix_vec([float(lp.x), float(lp.y), float(lp.z)])
                    lr = c.m_LocalRotation
                    rot, _ = fix_vec([float(lr.x), float(lr.y), float(lr.z), float(lr.w)])
                    ls = c.m_LocalScale
                    scale, _ = fix_vec([float(ls.x), float(ls.y), float(ls.z)])
                elif hasattr(c, "m_Mesh") and getattr(c.m_Mesh, "path_id", 0) != 0:
                    try:
                        m = c.m_Mesh.read(check_read=False)
                        mesh_name = getattr(m, "m_Name", "") or ""
                    except Exception:
                        pass
                elif hasattr(c, "m_Materials") and c.m_Materials:
                    try:
                        mat = c.m_Materials[0].read(check_read=False)
                        sp = getattr(mat, "m_SavedProperties", None)
                        if sp:
                            for k, v in getattr(sp, "m_TexEnvs", []):
                                if k == "_MainTex" and getattr(v, "m_Texture", None) and v.m_Texture.path_id != 0:
                                    t = v.m_Texture.read(check_read=False)
                                    tex_name = getattr(t, "m_Name", "") or ""
                                    break
                    except Exception:
                        pass
            if mesh_name:
                if tex_name:
                    tex_matched += 1
                drawables.append({
                    "go": gname, "mesh": mesh_name, "tex": tex_name,
                    "pos": [round(x, 2) for x in pos] if pos else None,
                    "scale": [round(x, 2) for x in scale] if scale else None,
                })
        except Exception as e:
            pass

out = {
    "assets_files": sorted(set(str(getattr(o.assets_file, "name", "")) for o in env.objects))[:20],
    "level1_drawables": len(drawables),
    "tex_matched": tex_matched,
    "comp_types_top": dict(list(sorted(comp_types.items(), key=lambda x: -x[1]))[:12]),
    "samples": drawables[:15],
}
print("LEVEL1_JSON=" + json.dumps(out, indent=2), flush=True)
