# Fusion UI — Android engine-on-GPU (Stage 4)

**NativeActivity + OpenGL ES 3.0**, no Java/Kotlin UI
(`android:hasCode="false"`), no Gradle. The app and engine are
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
   - `FUSION UI` / `XPHAGE ENGINE - GLES3 GPU` header,
   - tap counter card + purple **TAP BUTTON**,
   - text field (tap: engine-scene on-screen keyboard), Animation
     toggle with ON/OFF beside it, Image-hue slider with the
     percent in its label row, procedural image, drag scroll list,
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
app/src/main/AndroidManifest.xml   NativeActivity, GLES3 required, minSdk 24
app_xp/main.xp                     XPhage app scene + keyboard scene
app/src/main/cpp/shell.cpp.inc     thin EGL/GLES3 shell (appended to emitted C++)
app/src/main/cpp/main.c            retired Stage 2 skeleton proof (reference)
build-apk.sh                       compile 3 ABIs -> aapt2 -> zipalign -> apksigner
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
backend rasterises its display list. Still honest limits: bitmap
font (no text shaping/Bangla yet), no system IME/accessibility
(on-screen keyboard is an engine scene), procedural image (no
asset decoding), Vulkan/Metal/WebGPU backends roadmap. APK is
~3.4 MB (full XPhage runtime + static C++ stdlib, 3 ABIs).
