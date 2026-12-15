#!/usr/bin/env bash
# Fusion UI Android — manual APK build, no Gradle.
#
# The app + engine are XPhage (app_xp/main.xp + ../src/*.xp): the
# transpiler emits one C++ TU, the thin GLES3 shell
# (app/src/main/cpp/shell.cpp.inc) is appended to it, and the
# result + the XPhage runtime (xprt.c) cross-compile per ABI.
# The one Java file (FusionActivity: regular Activity +
# GLSurfaceView + real EditText system IME editor +
# AccessibilityNodeProvider bridge, no UI logic) compiles with
# javac + d8 into classes.dex -- still no Gradle.
# Needs: $XPHAGE compiler binary (default: sibling checkout build)
# and $XPHAGE_REPO for xprt/xprt.c (default: sibling checkout).
#
# Toolchain layout (downloaded once, kept outside the app skeleton):
#   ~/workspace/tools/android/jdk/                 Temurin JDK 17
#   ~/workspace/tools/android/sdk/cmdline-tools/   Android cmdline-tools
#   ~/workspace/tools/android/sdk/platforms/android-34/
#   ~/workspace/tools/android/sdk/build-tools/34.0.0/
#   ~/workspace/tools/android/sdk/ndk/27.2.12479018/  (NDK r27c)
#   ~/workspace/tools/android/sdk/platform-tools/  (adb, optional)
#
# NOTE: sdkmanager could not be used in this environment (its Java HTTP
# stack fails on the authenticated proxy), so the SDK components were
# fetched as the same official zips from dl.google.com with curl and
# unpacked into the standard SDK layout. See README.md.
#
# Backend: GLES3 by default. FUSION_BACKEND=vulkan appends the
# Vulkan swapchain shell (backends/vulkan/android_shell.cpp.inc),
# stamps BACKEND=vulkan meta-data, and links -landroid; the app
# still falls back to GLES3 loudly if Vulkan init/present fails
# on the device. Default build is byte-for-byte the GLES3 path.
#
# Output: ./fusion-ui-proof.apk  (debug-signed, installable)
set -euo pipefail
cd "$(dirname "$0")"

TOOLCHAIN="${ANDROID_TOOLCHAIN:-$HOME/workspace/tools/android}"
export JAVA_HOME="$TOOLCHAIN/jdk"
export ANDROID_HOME="$TOOLCHAIN/sdk"
export PATH="$JAVA_HOME/bin:$PATH"

NDK="$ANDROID_HOME/ndk/27.2.12479018"
BT="$ANDROID_HOME/build-tools/34.0.0"
PLATFORM_JAR="$ANDROID_HOME/platforms/android-34/android.jar"
CLANG_DIR="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
API=24
OUT="${OUT:-fusion-ui-proof.apk}"
WORK="build"
KEYSTORE="debug.keystore"

for p in "$JAVA_HOME/bin/java" "$JAVA_HOME/bin/javac" "$BT/aapt2" \
         "$BT/zipalign" "$BT/apksigner" "$BT/d8" \
         "$PLATFORM_JAR"; do
    [ -e "$p" ] || { echo "MISSING: $p" >&2; exit 1; }
done

XPHAGE_BIN="${XPHAGE:-$HOME/workspace/xphage_analysis/X-Phage/build/xphage}"
XPHAGE_REPO="${XPHAGE_REPO:-$HOME/workspace/xphage_analysis/X-Phage}"
[ -x "$XPHAGE_BIN" ] || { echo "MISSING compiler: $XPHAGE_BIN" >&2; exit 1; }
[ -e "$XPHAGE_REPO/xprt/xprt.c" ] || { echo "MISSING xprt.c in $XPHAGE_REPO" >&2; exit 1; }

rm -rf "$WORK"
mkdir -p "$WORK/lib"

# --- 0. XPhage app + engine -> C++ TU + GLES3 shell ---
echo "== emitting XPhage app + engine (transpiler)"
mkdir -p "$WORK/gen"
ROOT="$(pwd)"
if [ "${APP_CAPSID:-0}" = "1" ]; then
    ENTRY1="$ROOT/app_capsid/capsid.xui"
    ENTRY2="$ROOT/app_capsid/glue.xp0"
    echo "== Capsid mobile .xui scene (compiler-native lowering)"
elif [ "${APP_XUI:-0}" = "1" ]; then
    ENTRY1="$ROOT/app_xui/proof.xui"
    ENTRY2="$ROOT/app_xui/glue.xp0"
    echo "== .xui proof scene (compiler-native lowering)"
else
    ENTRY1="$ROOT/app_xp/main.xp"
    ENTRY2=""
fi
(cd "$WORK/gen" && "$XPHAGE_BIN" --emit=cpp \
    "$ENTRY1" $ENTRY2 \
    "$ROOT/../src/aeoncorex/fusion/fusion.xp" "$ROOT/../src/aeoncorex/fusion/font/font.xp" \
    "$ROOT/../src/aeoncorex/fusion/core/core.xp" "$ROOT/../src/aeoncorex/fusion/widgets/widgets.xp" \
    "$ROOT/../src/aeoncorex/fusion/text/text.xp" "$ROOT/../src/aeoncorex/fusion/layout/layout.xp" \
    "$ROOT/../src/aeoncorex/fusion/input/input.xp" "$ROOT/../src/aeoncorex/fusion/animation/animation.xp" \
    "$ROOT/../src/aeoncorex/fusion/render/render.xp" "$ROOT/../src/aeoncorex/fusion/resource/resource.xp")
# The generated int main is the desktop entry; android_main in the
# shell is the real one.
sed 's/^int main(/int xp_unused_main(/' "$WORK/gen/a.out_gen.cpp" > "$WORK/gen/fusion_app.cpp"
cat app/src/main/cpp/shell.cpp.inc >> "$WORK/gen/fusion_app.cpp"
BACKEND="${FUSION_BACKEND:-gles3}"
EXTRA_LIBS=""
if [ "$BACKEND" = "vulkan" ]; then
    echo "== Vulkan swapchain backend (GLES3 fallback retained)"
    cat ../backends/vulkan/android_shell.cpp.inc >> "$WORK/gen/fusion_app.cpp"
    EXTRA_LIBS="-landroid"
elif [ "$BACKEND" != "gles3" ]; then
    echo "UNKNOWN FUSION_BACKEND=$BACKEND (gles3|vulkan)" >&2; exit 1
fi
wc -l "$WORK/gen/fusion_app.cpp"

# --- 1. Native libraries (arm64 for the phone, armv7 + x86_64 for cover) ---
declare -A TARGETS=(
    [arm64-v8a]="aarch64-linux-android${API}"
    [armeabi-v7a]="armv7a-linux-androideabi${API}"
    [x86_64]="x86_64-linux-android${API}"
)
for abi in "${!TARGETS[@]}"; do
    echo "== compiling $abi (${TARGETS[$abi]})"
    mkdir -p "$WORK/lib/$abi"
    "$CLANG_DIR/${TARGETS[$abi]}-clang" \
        -O2 -fPIC -c "$XPHAGE_REPO/xprt/xprt.c" \
        -o "$WORK/xprt-$abi.o"
    "$CLANG_DIR/${TARGETS[$abi]}-clang++" \
        -O2 -fPIC -shared -std=c++17 -static-libstdc++ \
        -I"$ROOT/.." \
        "$WORK/gen/fusion_app.cpp" \
        "$WORK/xprt-$abi.o" \
        -o "$WORK/lib/$abi/libfusion.so" \
        -lGLESv3 -llog -lm -ldl $EXTRA_LIBS
    "$CLANG_DIR/llvm-strip" "$WORK/lib/$abi/libfusion.so"
    ls -lh "$WORK/lib/$abi/libfusion.so"
done

# --- 1b. Java bridge -> classes.dex (javac + d8, no Gradle) ---
echo "== compiling Java bridge (FusionActivity)"
mkdir -p "$WORK/classes" "$WORK/dex"
"$JAVA_HOME/bin/javac" -cp "$PLATFORM_JAR" -d "$WORK/classes" \
    app/src/main/java/org/aeoncorex/fusionui/FusionActivity.java
"$BT/d8" --lib "$PLATFORM_JAR" --min-api "$API" \
    --output "$WORK/dex" \
    $(find "$WORK/classes" -name '*.class' | sort)
ls -lh "$WORK/dex/classes.dex"

# --- 2. Package: aapt2 links the manifest, then add native libs ---
echo "== packaging APK"
MANIFEST=app/src/main/AndroidManifest.xml
if [ "${APP_CAPSID:-0}" = "1" ]; then
    MANIFEST="$WORK/AndroidManifest.xml"
    sed -e 's/android:versionCode="12"/android:versionCode="31"/' \
        -e 's/android:versionName="0.1.11-proof"/android:versionName="0.1.15-capsid-mobile"/' \
        -e 's/android:label="Fusion UI Proof"/android:label="Capsid"/' \
        -e 's/package="org.aeoncorex.fusionui.proof"/package="org.aeoncorex.capsid"/' \
        app/src/main/AndroidManifest.xml > "$MANIFEST"
elif [ "${APP_XUI:-0}" = "1" ]; then
    MANIFEST="$WORK/AndroidManifest.xml"
    sed -e 's/android:versionCode="12"/android:versionCode="15"/' \
        -e 's/android:versionName="0.1.11-proof"/android:versionName="0.1.14-xui-proof"/' \
        -e 's/android:label="Fusion UI Proof"/android:label="Fusion .xui Proof"/' \
        app/src/main/AndroidManifest.xml > "$MANIFEST"
fi
if [ "$BACKEND" = "vulkan" ]; then
    VK_MANIFEST="$WORK/AndroidManifest-vulkan.xml"
    sed 's/android:value="gles3"/android:value="vulkan"/' \
        "$MANIFEST" > "$VK_MANIFEST"
    MANIFEST="$VK_MANIFEST"
    grep -q 'android:value="vulkan"' "$MANIFEST" || {
        echo "BACKEND meta-data stamp failed" >&2; exit 1; }
fi
"$BT/aapt2" link \
    -o "$WORK/unsigned.apk" \
    -I "$PLATFORM_JAR" \
    --manifest "$MANIFEST" \
    --min-sdk-version "$API" \
    --target-sdk-version 34

# Native libs stored uncompressed so zipalign -p can page-align them.
(cd "$WORK" && zip -q -0 -r unsigned.apk lib)
(cd "$WORK/dex" && zip -q ../unsigned.apk classes.dex)

"$BT/zipalign" -f -p 4 "$WORK/unsigned.apk" "$WORK/aligned.apk"

# --- 3. Debug signing (standard android debug key; NOT a release key) ---
if [ ! -f "$KEYSTORE" ]; then
    echo "== generating debug keystore"
    keytool -genkeypair -v \
        -keystore "$KEYSTORE" \
        -alias androiddebugkey \
        -keyalg RSA -keysize 2048 -validity 10000 \
        -storepass android -keypass android \
        -dname "CN=Android Debug,O=Android,C=US"
fi

"$BT/apksigner" sign \
    --ks "$KEYSTORE" \
    --ks-pass pass:android \
    --key-pass pass:android \
    --out "$OUT" \
    "$WORK/aligned.apk"

echo "== verifying"
"$BT/apksigner" verify --verbose --print-certs "$OUT"
"$BT/aapt2" dump badging "$OUT" | head -n 12
unzip -l "$OUT"
ls -lh "$OUT"
sha256sum "$OUT"
echo "APK READY: $(pwd)/$OUT"
