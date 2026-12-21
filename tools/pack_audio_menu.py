import os, sys, subprocess, glob
import UnityPy
from PIL import Image

raw_dir = sys.argv[1]
audio_dir = sys.argv[2]
pic1_path = sys.argv[3]
out_dir = sys.argv[4]
os.makedirs(out_dir, exist_ok=True)

def find_wav(*keys):
    for key in keys:
        matches = glob.glob(os.path.join(audio_dir, "**", f"*{key}*.wav"), recursive=True)
        if matches:
            return matches[0]
    return None

def to_pcm(wav_path, out_pcm, max_sec=25):
    if not wav_path:
        print(f"MISSING wav for {os.path.basename(out_pcm)}", flush=True)
        return
    cmd = [
        "ffmpeg", "-y", "-i", wav_path,
        "-t", str(max_sec),
        "-f", "s16le", "-acodec", "pcm_s16le",
        "-ar", "48000", "-ac", "2", out_pcm
    ]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    print(f"PCM_OK {os.path.basename(out_pcm)} <- {os.path.basename(wav_path)} ({os.path.getsize(out_pcm)//1024} KB)", flush=True)

to_pcm(find_wav("Menu_(1)", "Menu"), os.path.join(out_dir, "menu.pcm"), 25)
to_pcm(find_wav("OutsideBGsound", "BackgroundMusic"), os.path.join(out_dir, "ambient.pcm"), 25)
to_pcm(find_wav("Golvknarr2", "PlayerLand3", "Step"), os.path.join(out_dir, "step.pcm"), 1)
to_pcm(find_wav("ui-bubble", "ui-tuping", "Ta1"), os.path.join(out_dir, "ui.pcm"), 1)

# Extract DVloper splash texture from sharedassets0
env = UnityPy.load(raw_dir)
splash_img = None
for obj in env.objects:
    af = str(getattr(obj.assets_file, "name", "") or "").lower()
    if "sharedassets0" in af and obj.type.name == "Texture2D":
        try:
            d = obj.read(check_read=False)
            nm = (getattr(d, "m_Name", "") or "").lower()
            if "dvloper" in nm:
                splash_img = d.image.convert("RGBA").resize((1024, 512), Image.BILINEAR)
                break
        except Exception:
            pass

if splash_img is None:
    splash_img = Image.new("RGBA", (1024, 512), (10, 10, 10, 255))
with open(os.path.join(out_dir, "splash.rgba"), "wb") as f:
    f.write(splash_img.tobytes())
print("SPLASH_OK splash.rgba (1024x512)", flush=True)
