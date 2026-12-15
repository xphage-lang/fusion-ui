# Fusion UI — Android engine-on-GPU (Stage 4)

**Regular Activity + GLSurfaceView (OpenGL ES 3.0) + a real
EditText overlay for the system IME (Gboard)**, no Gradle.
NativeActivity was removed 2026-12-14: its window never
reliably raised Gboard and drew the title under the status
bar; a normal Activity content view sits below the status
bar and its EditText gets native IME focus (adjustNothing +
scene pan, so Gboard overlays instead of squishing the layout). The app and
engine are
XPhage (`app_xp/main.xp` + `../src/*.xp`): the transpiler emits
C++, the thin shell (`app/src/main/cpp/shell.cpp.inc`) is appended
to that TU, and both cross-compile with the XPhage runtime
(`xprt.c`). Layout/widgets/hit-testing/paint run in XPhage; paint
emits a display list the shell draws as GPU triangles.

## Install on the phone

1. Copy `fusion-ui-proof.apk` to the phone.
2. Tap it and allow "install unknown apps" for your file manager/browser
   if Android asks. It is **debug-signed** (standard `androiddebugkey`),
   so Play Protect may warn — this is expected for a sideloaded proof.
3. Open **Fusion UI Proof**. You should see:
   - `FUSION UI` header with a rotated purple **SDF** chip,
     `XPHAGE ENGINE - GLES3 GPU` subtitle,
   - tap counter card (SDF drop shadow) + purple **TAP BUTTON**,
   - text field (tap: the real system keyboard -- try a Bangla
     IME; composing text shows underlined in the field),
     Animation toggle with ON/OFF beside it, Image-hue slider
     with the percent in its label row, procedural image beside
     a decoded-JPEG image, drag scroll list,
   - live `FPS / MS / DL command count` at the bottom.

If it installs but shows a black screen or crashes, that is the exact
blocker to report back (phone model + Android version help).

## Frame-timing log (optional, needs adb)

```sh
adb logcat -s FusionUI
# GL_VENDOR=... GL_RENDERER=... GL_VERSION=OpenGL ES 3.x ...
# frame timing: avg=16.6ms worst=... fps=... taps=... res=... frames=...
```

## Layout

```
app/src/main/AndroidManifest.xml   FusionActivity, GLES3 required, minSdk 24
app_xp/main.xp                     XPhage app scene + fallback keyboard scene
app/src/main/cpp/shell.cpp.inc     thin EGL/GLES3 shell + JNI bridge (appended)
app/src/main/java/.../FusionActivity.java  system IME + accessibility bridge
app/src/main/cpp/main.c            retired Stage 2 skeleton proof (reference)
build-apk.sh                       3 ABIs + javac/d8 dex -> aapt2 -> sign
fusion-ui-proof.apk                built output (debug-signed)
debug.keystore                     debug signing key (not a release key)
```

ABIs in the APK: `arm64-v8a`, `armeabi-v7a`, `x86_64`.

## Toolchain (outside this folder)

`~/workspace/tools/android/` — Temurin JDK 17, Android cmdline-tools,
platform android-34, build-tools 34.0.0, NDK r27c (27.2.12479018),
platform-tools. `sdkmanager` could not download in this environment
(Java HTTP stack fails on the authenticated proxy:
`NoSuchElementException` in `HttpURLConnection.doTunneling`), so the
same official component zips were fetched from `dl.google.com` with
curl and unpacked into the standard SDK layout. Rebuild any time:

```sh
./build-apk.sh
```

## Honest scope

Engine-on-GPU: the XPhage engine runs on device and the GLES3
backend rasterises its display list, including SDF shadows,
per-command transforms and the decoded-JPEG texture. System IME
and TalkBack accessibility are bridged through FusionActivity
(engine-scene keyboard is the fallback). Still honest limits:
ASCII SDF atlas + packed RGBA shaped-cluster atlas via Paint
(platform HarfBuzz/FreeType — not embedded in the engine;
Bangla glyphs and colour emoji on device), baseline JPEG only (progressive rejected), one decoded
asset per engine, Metal/WebGPU backends roadmap. Vulkan:
selectable swapchain backend (`FUSION_BACKEND=vulkan
./build-apk.sh`, meta-data `org.aeoncorex.fusionui.BACKEND`,
intent extra `fusion_backend` overrides; any Vulkan
init/present failure falls back to GLES3 with log + toast).
Host offscreen exact-pixel verified and 3-ABI
compile/link-verified; on-device swapchain presentation
not yet phone-proven. The
IME/TalkBack bridge and the new rendering need real-phone
verification. APK is ~4.9 MB (full XPhage runtime + static C++
stdlib, 3 ABIs, classes.dex).
