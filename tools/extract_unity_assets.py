import os
import sys
import json
import UnityPy

def main():
    raw_dir = sys.argv[1]
    out_dir = sys.argv[2]
    mesh_dir = os.path.join(out_dir, "meshes")
    tex_dir = os.path.join(out_dir, "textures")
    audio_dir = os.path.join(out_dir, "audio")
    for d in (mesh_dir, tex_dir, audio_dir):
        os.makedirs(d, exist_ok=True)

    summary = {"meshes": 0, "textures": 0, "audio": 0, "files": []}

    for fname in sorted(os.listdir(raw_dir)):
        if not fname.endswith(".assets"):
            continue
        path = os.path.join(raw_dir, fname)
        print(f"Loading {fname}...")
        env = UnityPy.load(path)
        fsum = {"file": fname, "meshes": 0, "textures": 0, "audio": 0}
        for obj in env.objects:
            tname = obj.type.name
            try:
                if tname == "Mesh":
                    data = obj.read(check_read=False)
                    name = f"{data.m_Name or 'mesh'}_{obj.path_id}.obj".replace("/", "_")
                    obj_text = data.export()
                    if obj_text:
                        with open(os.path.join(mesh_dir, name), "w", encoding="utf-8") as fp:
                            fp.write(obj_text)
                        summary["meshes"] += 1
                        fsum["meshes"] += 1
                elif tname == "Texture2D":
                    data = obj.read()
                    name = f"{data.m_Name or 'tex'}_{obj.path_id}.png".replace("/", "_")
                    data.image.save(os.path.join(tex_dir, name))
                    summary["textures"] += 1
                    fsum["textures"] += 1
                elif tname == "AudioClip":
                    data = obj.read()
                    for aname, adata in data.samples.items():
                        safe = f"{obj.path_id}_{aname}".replace("/", "_")
                        with open(os.path.join(audio_dir, safe), "wb") as fp:
                            fp.write(adata)
                        summary["audio"] += 1
                        fsum["audio"] += 1
            except Exception as exc:
                print(f"  skip {tname} {obj.path_id}: {exc}")
        summary["files"].append(fsum)

    with open(os.path.join(out_dir, "summary.json"), "w", encoding="utf-8") as fp:
        json.dump(summary, fp, indent=2)
    print(json.dumps(summary, indent=2))

if __name__ == "__main__":
    main()
