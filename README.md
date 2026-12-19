# Granny PS4 (OpenOrbis + Piglet GPU)

مشروع بداية نظيف لـ **`20091211mn/garnny-ps4-1`** يجمع بين:
- `.github/workflows/ps4-native.yml`: بناء **`.pkg` حقيقي أصلي** للـ PS4 باستخدام **OpenOrbis + Piglet (GPU)** (`TITLE_ID: BREW00791`).
- `.github/workflows/extract-assets.yml`: استخراج **كل المجسمات الأصلية (`.obj`) والصور (`.png`) والأصوات** من ملفات `sharedassets*.assets` المفكوكة عبر **UnityPy** على سيرفر GitHub بدون إجهاد الهاتف.
- `native/src/main.cpp`: شاشة إقلاع Piglet 1080p جاهزة ومرتبطة بيد تحكم DualShock 4، جاهزة لتحميل المجسمات المستخرجة.

## خطوات الرفع من Termux
```bash
cd ~/storage/downloads
unzip -o granny-ps4-starter.zip -d garnny-ps4-1
cp granny_meta/ICON0.PNG garnny-ps4-1/native/icon0.png
cp granny_meta/PIC1.PNG garnny-ps4-1/native/pic1.png
cd garnny-ps4-1
git init
git branch -M main
git add .
git commit -m "Initial Granny PS4 OpenOrbis + Piglet setup"
git remote add origin https://github.com/20091211mn/garnny-ps4-1.git
git push -u origin main
```
