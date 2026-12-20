import os, sys, json, struct
import UnityPy

def world_trs(t_map, tid, depth=0):
    if tid not in t_map or depth > 32:
        return [0,0,0], [0,0,0,1], [1,1,1]
    t = t_map[tid]
    lp = t["pos"]; lr = t["rot"]; ls = t["scl"]
    pid = t["parent"]
    if not pid or pid not in t_map:
        return lp, lr, ls
    pp, pr, ps = world_trs(t_map, pid, depth+1)
    # Quaternion * vec
    def qmul(a, b):
        ax,ay,az,aw = a; bx,by,bz,bw = b
        return [
            aw*bx + ax*bw + ay*bz - az*by,
            aw*by - ax*bz + ay*bw + az*bx,
            aw*bz + ax*by - ay*bx + az*bw,
            aw*bw - ax*bx - ay*by - az*bz
        ]
    def qrot(q, v):
        vx,vy,vz = v
        qx,qy,qz,qw = q
        t2 = qmul(qmul([qx,qy,qz,qw], [vx,vy,vz,0.0]), [-qx,-qy,-qz,qw])
        return [t2[0], t2[1], t2[2]]
    sp = [lp[0]*ps[0], lp[1]*ps[1], lp[2]*ps[2]]
    rp = qrot(pr, sp)
    wp = [pp[0]+rp[0], pp[1]+rp[1], pp[2]+rp[2]]
    wr = qmul(pr, lr)
    ws = [ps[0]*ls[0], ps[1]*ls[1], ps[2]*ls[2]]
    return wp, wr, ws

def bswap_f(x):
    try: return struct.unpack('>f', struct.pack('<f', x))[0]
    except Exception: return 0.0

def main():
    raw_dir = sys.argv[1]
    out_dir = sys.argv[2]
    audio_dir = os.path.join(out_dir, "audio")
    scene_dir = os.path.join(out_dir, "scenes")
    for d in (audio_dir, scene_dir):
        os.makedirs(d, exist_ok=True)

    summary = {"audio": 0, "scenes": {}, "mesh_idx_sample": {}, "tex_map_count": 0}

    # Load entire directory so .assets + .resource + level* resolve cross-references!
    print("Loading Unity directory:", raw_dir)
    env = UnityPy.load(raw_dir)

    mat_tex = {}
    tex_names = {}
    mesh_names = {}
    mesh_idx_checked = 0

    for obj in env.objects:
        tn = obj.type.name
        try:
            if tn == "Texture2D":
                d = obj.read(check_read=False)
                tex_names[obj.path_id] = d.m_Name or f"tex_{obj.path_id}"
            elif tn == "Mesh":
                d = obj.read(check_read=False)
                mname = d.m_Name or f"mesh_{obj.path_id}"
                mesh_names[(obj.assets_file.name, obj.path_id)] = mname
                if mesh_idx_checked < 3 and any(k in mname.lower() for k in ("wheelchair", "momischained", "meatonplate")):
                    raw_idx = getattr(d, "m_IndexBuffer", None)
                    sample_raw = list(raw_idx[:12]) if raw_idx is not None else []
                    be_u16 = []
                    if isinstance(raw_idx, (bytes, bytearray)) and len(raw_idx) >= 12:
                        be_u16 = list(struct.unpack(">6H", raw_idx[:12]))
                        le_u16 = list(struct.unpack("<6H", raw_idx[:12]))
                    else:
                        le_u16 = sample_raw[:6]
                    summary["mesh_idx_sample"][mname] = {
                        "file": obj.assets_file.name,
                        "len_idx": len(raw_idx) if raw_idx is not None else 0,
                        "le_u16": le_u16,
                        "be_u16": be_u16,
                        "vertex_count": getattr(d.m_VertexData, "m_VertexCount", -1) if hasattr(d, "m_VertexData") else -1
                    }
                    mesh_idx_checked += 1
            elif tn == "Material":
                d = obj.read(check_read=False)
                sp = d.m_SavedProperties
                tname = ""
                for k, v in (getattr(sp, "m_TexEnvs", []) or []):
                    if k in ("_MainTex", "_BaseMap") and hasattr(v, "m_Texture"):
                        pid = v.m_Texture.path_id
                        if pid:
                            tname = tex_names.get(pid, f"pid_{pid}")
                            break
                if tname:
                    mat_tex[(obj.assets_file.name, obj.path_id)] = (d.m_Name, tname)
            elif tn == "AudioClip":
                d = obj.read(check_read=False)
                samples = getattr(d, "samples", None) or {}
                for aname, adata in samples.items():
                    safe = f"{obj.path_id}_{aname}".replace("/", "_").replace(" ", "_")
                    with open(os.path.join(audio_dir, safe), "wb") as fp:
                        fp.write(adata)
                    summary["audio"] += 1
        except Exception as e:
            if tn == "AudioClip":
                print(f"skip AudioClip {obj.path_id}: {e}")

    summary["tex_map_count"] = len(mat_tex)

    # Extract scene placement for level0..3
    for lvl in ("level0", "level1", "level2", "level3"):
        lpath = os.path.join(raw_dir, lvl)
        if not os.path.exists(lpath):
            continue
        lenv = UnityPy.load(lpath)
        gos, t_map, mfs, mrs = {}, {}, {}, {}
        for obj in lenv.objects:
            tn = obj.type.name
            try:
                if tn == "GameObject":
                    d = obj.read(check_read=False)
                    gos[obj.path_id] = d.m_Name
                elif tn == "Transform":
                    d = obj.read(check_read=False)
                    p = d.m_LocalPosition; r = d.m_LocalRotation; s = d.m_LocalScale
                    t_map[obj.path_id] = {
                        "go": d.m_GameObject.path_id,
                        "parent": d.m_Father.path_id if hasattr(d, "m_Father") else 0,
                        "pos": [float(p.x), float(p.y), float(p.z)],
                        "rot": [float(r.x), float(r.y), float(r.z), float(r.w)],
                        "scl": [float(s.x), float(s.y), float(s.z)]
                    }
                elif tn == "MeshFilter":
                    d = obj.read(check_read=False)
                    mfs[d.m_GameObject.path_id] = (d.m_Mesh.file_id, d.m_Mesh.path_id)
                elif tn == "MeshRenderer":
                    d = obj.read(check_read=False)
                    mats = getattr(d, "m_Materials", []) or []
                    mid = (mats[0].file_id, mats[0].path_id) if mats else (0, 0)
                    mrs[d.m_GameObject.path_id] = mid
            except Exception:
                pass
        nodes = []
        for tid, t in t_map.items():
            gid = t["go"]
            if gid not in mfs:
                continue
            wp, wr, ws = world_trs(t_map, tid)
            mfid, mpid = mfs[gid]
            matf, matp = mrs.get(gid, (0, 0))
            nodes.append({
                "name": gos.get(gid, f"go_{gid}"),
                "pos": [round(x, 4) for x in wp],
                "rot": [round(x, 4) for x in wr],
                "scl": [round(x, 4) for x in ws],
                "mesh_file_id": mfid,
                "mesh_path_id": mpid,
                "mat_path_id": matp
            })
        with open(os.path.join(scene_dir, f"{lvl}.json"), "w", encoding="utf-8") as fp:
            json.dump(nodes, fp)
        summary["scenes"][lvl] = len(nodes)

    with open(os.path.join(out_dir, "all_summary.json"), "w", encoding="utf-8") as fp:
        json.dump(summary, fp, indent=2)
    print(json.dumps(summary, indent=2))

if __name__ == "__main__":
    main()
