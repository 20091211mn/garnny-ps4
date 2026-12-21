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
    return [bswap_f(v) for v in vals], True

counts = {}
go_names = {}
transforms = {}
mesh_filters = {}
mesh_renderers = {}
errors = []

for obj in env.objects:
    af = str(getattr(obj.assets_file, "name", "") or "")
    if "level1" not in af.lower():
        continue
    tn = obj.type.name
    counts[tn] = counts.get(tn, 0) + 1
    try:
        d = obj.read(check_read=False)
        if tn == "GameObject":
            go_names[obj.path_id] = getattr(d, "m_Name", "") or ""
        elif tn == "Transform":
            gpid = d.m_GameObject.path_id
            lp = d.m_LocalPosition
            ls = d.m_LocalScale
            pos, sw = fix_vec([float(lp.x), float(lp.y), float(lp.z)])
            sc, _ = fix_vec([float(ls.x), float(ls.y), float(ls.z)])
            transforms[gpid] = (pos, sc, sw, d.m_Father.path_id if hasattr(d, "m_Father") else 0)
        elif tn == "MeshFilter":
            gpid = d.m_GameObject.path_id
            if getattr(d.m_Mesh, "path_id", 0) != 0:
                try:
                    m = d.m_Mesh.read()
                    mesh_filters[gpid] = getattr(m, "m_Name", "") or ""
                except Exception:
                    mesh_filters[gpid] = f"pid:{d.m_Mesh.path_id}"
        elif tn == "MeshRenderer":
            gpid = d.m_GameObject.path_id
            if d.m_Materials:
                try:
                    mat = d.m_Materials[0].read()
                    tex_name = ""
                    sp = getattr(mat, "m_SavedProperties", None)
                    if sp:
                        for k, v in getattr(sp, "m_TexEnvs", []):
                            if k == "_MainTex" and getattr(v, "m_Texture", None) and v.m_Texture.path_id != 0:
                                t = v.m_Texture.read()
                                tex_name = getattr(t, "m_Name", "") or ""
                                break
                    mesh_renderers[gpid] = tex_name or getattr(mat, "m_Name", "")
                except Exception as e:
                    mesh_renderers[gpid] = f"err:{e}"
    except Exception as e:
        if len(errors) < 5:
            errors.append(f"{tn}: {e}")

drawables = []
for gpid, mname in mesh_filters.items():
    t = transforms.get(gpid)
    drawables.append({
        "go": go_names.get(gpid, ""),
        "mesh": mname,
        "tex": mesh_renderers.get(gpid, ""),
        "pos": [round(x, 2) for x in t[0]] if t else None,
        "swapped": t[2] if t else None,
    })

out = {
    "level1_type_counts": counts,
    "transforms": len(transforms),
    "mesh_filters": len(mesh_filters),
    "mesh_renderers": len(mesh_renderers),
    "drawables": len(drawables),
    "unique_meshes": len(set(d["mesh"] for d in drawables)),
    "unique_tex": len(set(d["tex"] for d in drawables if d["tex"])),
    "errors": errors,
    "samples": drawables[:15],
}
print("LEVEL1_JSON=" + json.dumps(out, indent=2), flush=True)
