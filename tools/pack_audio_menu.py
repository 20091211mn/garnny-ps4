import os, sys, subprocess, glob
import UnityPy
from PIL import Image, ImageDraw, ImageFont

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

# Extract ORIGINAL Granny font (WBX_GT__), DVloper splash, MenuPRE1PS3, button, UIarrow
env = UnityPy.load(raw_dir)
splash_img = None
menu_bg = None
btn_img = None
arrow_img = None
font_path = os.path.join(out_dir, "granny_orig.ttf")
has_font = False

for obj in env.objects:
    tn = obj.type.name
    try:
        if tn == "Font":
            d = obj.read(check_read=False)
            nm = getattr(d, "m_Name", "") or ""
            fdata = getattr(d, "m_FontData", None)
            if fdata and len(fdata) > 1000:
                with open(font_path, "wb") as f:
                    f.write(bytes(fdata))
                has_font = True
                print(f"FONT_OK {nm} ({len(fdata)//1024} KB)", flush=True)
        elif tn == "Texture2D":
            d = obj.read(check_read=False)
            nm = (getattr(d, "m_Name", "") or "").lower()
            if "dvloper" in nm and splash_img is None:
                splash_img = d.image.convert("RGBA")
                print("IMG_OK splash=DVloper", flush=True)
            elif "menupre1ps3" in nm and menu_bg is None:
                menu_bg = d.image.convert("RGBA")
                print("IMG_OK menu_bg=MenuPRE1PS3", flush=True)
            elif nm == "button" and btn_img is None:
                btn_img = d.image.convert("RGBA")
                print("IMG_OK btn=button", flush=True)
            elif "uiarrow" in nm and arrow_img is None:
                arrow_img = d.image.convert("RGBA")
                print("IMG_OK arrow=UIarrow", flush=True)
    except Exception:
        pass

if splash_img is None:
    splash_img = Image.new("RGBA", (1024, 512), (8, 8, 8, 255))
sp_canvas = Image.new("RGBA", (1024, 512), (0, 0, 0, 255))
sw, sh = splash_img.size
scale = min(920 / max(sw,1), 420 / max(sh,1))
nw, nh = int(sw * scale), int(sh * scale)
sp_res = splash_img.resize((nw, nh), Image.BILINEAR)
sp_canvas.paste(sp_res, ((1024 - nw)//2, (512 - nh)//2), sp_res)
with open(os.path.join(out_dir, "splash.rgba"), "wb") as f:
    f.write(sp_canvas.tobytes())

# Build authentic Granny menu screens (1024x512 RGBA) using ORIGINAL MenuPRE1PS3 + button + UIarrow + WBX_GT__ font
W, H = 1024, 512
if menu_bg is None and os.path.exists(pic1_path):
    menu_bg = Image.open(pic1_path).convert("RGBA")
if menu_bg is None:
    menu_bg = Image.new("RGBA", (W, H), (15, 10, 10, 255))
base_bg = menu_bg.resize((W, H), Image.BILINEAR)

def load_font(sz):
    if has_font:
        try: return ImageFont.truetype(font_path, sz)
        except Exception: pass
    return ImageFont.load_default()

f_title = load_font(92)
f_btn   = load_font(44)
f_small = load_font(24)

def render_menu(sel, fname):
    img = base_bg.copy()
    # Subtle dark vignette for crisp readability while preserving original art
    ov = Image.new("RGBA", (W, H), (0, 0, 0, 85))
    img = Image.alpha_composite(img, ov)
    dr = ImageDraw.Draw(img)
    # Title in original Granny font
    # removed dup title
    # removed dup title

    labels = ["PLAY", "AUDIO: ON/OFF", "MODE: WALK/FLY"]
    for i, lbl in enumerate(labels):
        y = 190 + i * 86
        if btn_img is not None:
            b = btn_img.resize((360, 74), Image.BILINEAR)
            img.paste(b, (70, y), b)
        else:
            dr.rectangle([70, y, 430, y+70], fill=(30, 15, 15, 210), outline=(180, 170, 160, 255), width=2)
        if i == sel:
            if arrow_img is not None:
                a = arrow_img.transpose(Image.FLIP_LEFT_RIGHT).resize((40, 40), Image.BILINEAR)
                img.paste(a, (18, y + 14), a)
            else:
                dr.text((28, y + 12), ">", font=f_btn, fill=(210, 40, 40, 255))
            col = (255, 240, 220, 255)
        else:
            col = (195, 190, 182, 220)
        dr.text((100, y + 12), lbl, font=f_btn, fill=(0,0,0,220))
        dr.text((97, y + 9), lbl, font=f_btn, fill=col)

    dr.text((74, 462), "X : SELECT   |   O : MENU", font=f_small, fill=(210, 205, 195, 220))
    with open(os.path.join(out_dir, fname), "wb") as f:
        f.write(img.tobytes())
    print(f"MENU_RENDERED {fname}", flush=True)

render_menu(0, "menu_0.rgba")
render_menu(1, "menu_1.rgba")
render_menu(2, "menu_2.rgba")

# Authentic DAY 1 overlay in original WBX_GT__ font
day_img = Image.new("RGBA", (W, H), (0, 0, 0, 0))
ddr = ImageDraw.Draw(day_img)
f_day = load_font(76)
bb = ddr.textbbox((0, 0), "Day 1", font=f_day)
tw, th = bb[2] - bb[0], bb[3] - bb[1]
dx, dy = (W - tw) // 2, (H - th) // 2
ddr.text((dx + 3, dy + 3), "Day 1", font=f_day, fill=(0,0,0,230))
ddr.text((dx, dy), "Day 1", font=f_day, fill=(235, 228, 215, 255))
with open(os.path.join(out_dir, "day1.rgba"), "wb") as f:
    f.write(day_img.tobytes())
print("HUD_OK day1.rgba", flush=True)
