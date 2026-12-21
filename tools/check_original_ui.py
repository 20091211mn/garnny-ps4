import sys, json
import UnityPy

env = UnityPy.load(sys.argv[1])

sprites = []
fonts = []
ui_tex = []
keys = ("menu", "play", "btn", "button", "logo", "title", "granny", "option", "setting", "quit", "exit", "continue", "day", "night", "bg", "back", "font", "hud", "cross", "eye", "blood", "hand", "pick", "drop", "crouch", "sound", "music", "diff", "easy", "normal", "hard", "extreme", "practice", "loading", "pause")

for obj in env.objects:
    tn = obj.type.name
    try:
        d = obj.read(check_read=False)
        nm = getattr(d, "m_Name", "") or ""
        nl = nm.lower()
        if tn == "Sprite":
            sprites.append(nm)
        elif tn == "Font":
            fonts.append(nm)
        elif tn == "Texture2D":
            if any(k in nl for k in keys):
                ui_tex.append({"name": nm, "w": getattr(d, "m_Width", 0), "h": getattr(d, "m_Height", 0)})
    except Exception:
        pass

out = {
    "sprite_count": len(sprites),
    "sprites_sample": sorted(set(sprites))[:60],
    "fonts": sorted(set(fonts)),
    "ui_tex_count": len(ui_tex),
    "ui_tex": sorted(ui_tex, key=lambda x: x["name"].lower())[:60],
}
print("ORIG_UI_JSON=" + json.dumps(out, indent=2), flush=True)
