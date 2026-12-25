#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
SDK_DIR="${ANDROID_SDK_ROOT:-/home/piyush-a-patel/.gemini/antigravity/scratch/esp32-rain-sensor/android-sdk}"
BUILD_TOOLS="$SDK_DIR/build-tools/34.0.0"
ANDROID_JAR="$SDK_DIR/platforms/android-34/android.jar"

BUILD_DIR="$PROJECT_ROOT/build/android"
DIST_APK="$BUILD_DIR/Audio-Muxora.apk"
LOGO_SRC="$PROJECT_ROOT/assets/logo.png"

rm -rf "$BUILD_DIR/gen" "$BUILD_DIR/classes" "$BUILD_DIR/dex" "$BUILD_DIR/res.zip" "$BUILD_DIR/unaligned.apk" "$BUILD_DIR/aligned.apk"
mkdir -p "$BUILD_DIR/gen" "$BUILD_DIR/classes" "$BUILD_DIR/dex" \
  "$SCRIPT_DIR/res/mipmap-mdpi" "$SCRIPT_DIR/res/mipmap-hdpi" \
  "$SCRIPT_DIR/res/mipmap-xhdpi" "$SCRIPT_DIR/res/mipmap-xxhdpi" "$SCRIPT_DIR/res/mipmap-xxxhdpi"

echo "[1/6] Generating launcher icons from assets/logo.png..."
python3 - <<PY
from PIL import Image
src = Image.open("$LOGO_SRC").convert("RGBA")
sizes = {
    "mipmap-mdpi": 48,
    "mipmap-hdpi": 72,
    "mipmap-xhdpi": 96,
    "mipmap-xxhdpi": 144,
    "mipmap-xxxhdpi": 192,
}
for folder, sz in sizes.items():
    icon = src.resize((sz, sz), Image.Resampling.LANCZOS)
    icon.save(f"$SCRIPT_DIR/res/{folder}/ic_launcher.png", format="PNG")
PY

echo "[2/6] Compiling resources with aapt2..."
"$BUILD_TOOLS/aapt2" compile --dir "$SCRIPT_DIR/res" -o "$BUILD_DIR/res.zip"

echo "[3/6] Linking resources & generating R.java..."
"$BUILD_TOOLS/aapt2" link \
  -o "$BUILD_DIR/unaligned.apk" \
  -I "$ANDROID_JAR" \
  --manifest "$SCRIPT_DIR/AndroidManifest.xml" \
  --java "$BUILD_DIR/gen" \
  --auto-add-overlay \
  -A "$SCRIPT_DIR/assets" \
  "$BUILD_DIR/res.zip"

echo "[4/6] Compiling Java sources..."
mapfile -t JAVA_FILES < <(find "$SCRIPT_DIR/src" "$BUILD_DIR/gen" -name '*.java')
javac -source 11 -target 11 \
  -classpath "$ANDROID_JAR" \
  -d "$BUILD_DIR/classes" \
  "${JAVA_FILES[@]}"

echo "[5/6] Converting bytecode to DEX & aligning APK..."
mapfile -t CLASS_FILES < <(find "$BUILD_DIR/classes" -name '*.class')
"$BUILD_TOOLS/d8" --lib "$ANDROID_JAR" --min-api 29 --output "$BUILD_DIR/dex" "${CLASS_FILES[@]}"

python3 - <<PY
import zipfile
with zipfile.ZipFile("$BUILD_DIR/unaligned.apk", "a", compression=zipfile.ZIP_DEFLATED) as zf:
    zf.write("$BUILD_DIR/dex/classes.dex", "classes.dex")
PY

"$BUILD_TOOLS/zipalign" -f -p 4 "$BUILD_DIR/unaligned.apk" "$BUILD_DIR/aligned.apk"

echo "[6/6] Signing & verifying Audio-Muxora.apk..."
KS="$BUILD_DIR/audiomuxora-debug.keystore"
if [ ! -f "$KS" ]; then
  keytool -genkeypair -v \
    -keystore "$KS" \
    -storepass android -keypass android \
    -alias androiddebugkey \
    -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=Audio-Muxora,O=Piyush,C=IN" >/dev/null 2>&1
fi

"$BUILD_TOOLS/apksigner" sign \
  --ks "$KS" \
  --ks-pass pass:android \
  --key-pass pass:android \
  --ks-key-alias androiddebugkey \
  --out "$DIST_APK" \
  "$BUILD_DIR/aligned.apk"

"$BUILD_TOOLS/apksigner" verify --print-certs "$DIST_APK"
sha256sum "$DIST_APK"
ls -lh "$DIST_APK"
echo "SUCCESS: Built $DIST_APK"
