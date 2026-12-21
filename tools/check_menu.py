import sys, json
import UnityPy

env = UnityPy.load(sys.argv[1])
menu_tex = []
lvl0_objs = []

for obj in env.objects:
    af = str(getattr(obj.assets_file, "name", "") or "").lower()
    tn = obj.type.name
    if "sharedassets0" in af and tn == "Texture2D":
        try:
            d = obj.read(check_read=False)
            nm = getattr(d, "m_Name", "") or ""
            w, h = getattr(d, "m_Width", 0), getattr(d, "m_Height", 0)
            if w >= 64 and h >= 32:
                menu_tex.append({"name": nm, "w": w, "h": h})
        except Exception:
            pass
    elif "level0" in af and tn == "GameObject":
        try:
            d = obj.read(check_read=False)
            nm = getattr(d, "m_Name", "") or ""
            if nm: lvl0_objs.append(nm)
        except Exception:
            pass

out = {
    "shared0_tex_count": len(menu_tex),
    "shared0_tex_sample": sorted(menu_tex, key=lambda x: -(x["w"]*x["h"]))[:25],
    "level0_go_count": len(lvl0_objs),
    "level0_go_sample": lvl0_objs[:30],
}
print("MENU_JSON=" + json.dumps(out, indent=2), flush=True)
