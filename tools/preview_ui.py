import os, sys
import UnityPy
from PIL import Image

out = sys.argv[2]
os.makedirs(out, exist_ok=True)
env = UnityPy.load(sys.argv[1])
targets = ("menupre1ps3", "dvloper", "button", "uiarrow")
for obj in env.objects:
    if obj.type.name == "Texture2D":
        try:
            d = obj.read(check_read=False)
            nm = (getattr(d, "m_Name", "") or "")
            if any(k in nm.lower() for k in targets):
                safe = "".join(c if c.isalnum() or c in "_-" else "_" for c in nm)
                d.image.save(os.path.join(out, safe + ".png"))
                print("SAVED", safe + ".png", flush=True)
        except Exception:
            pass
