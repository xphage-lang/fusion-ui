# Fusion Vulkan backend

Real Vulkan presentation for the Fusion display list
(`docs/dl-spec.md` v2, kinds 0–6: rect, gradient, SDF glyph,
scroll fade, SDF shadow, decoded image, shaped cluster with
colour emoji), selectable on Android with GLES3 retained as
the default and the loud fallback. No copied code; the
shaders are a port of Fusion's own GLES3 shell shader.

## Layout

```
fusion_vulkan.hpp        renderer core (header-only, dlopen-loaded)
fusion_dl_spirv.h        embedded SPIR-V (generated, committed)
shaders/fusion_dl.vert   DL vertex shader (GpuVert layout)
shaders/fusion_dl.frag   DL fragment shader (all kinds)
build_shaders.sh         glslc -> spirv-val -> fusion_dl_spirv.h
android_shell.cpp.inc    Android swapchain shell (appended TU)
../../tests/vulkan/      host exact-pixel test + runner
```

## Design

- **No link-time Vulkan dependency.** `libvulkan.so` is
  `dlopen()`ed and every entry point resolved at runtime, so
  a device without Vulkan, without a graphics+present queue,
  or without `VK_KHR_swapchain` fails with a named error and
  the Activity swaps in the GLES3 `GLSurfaceView` (log +
  toast). Never a silent black screen.
- **Same display list, same vertices.** The Android shell
  reuses the GLES shell's frame advance, DL→vertex building,
  shaped-text rasterisation (queued RGBA atlas uploads),
  image-seed segmented draws (painter order exact), SDF
  glyph atlas and packed shaped-text atlas. Only the
  presentation differs: `VK_KHR_android_surface` →
  instance/device/swapchain/renderpass/graphics pipeline,
  2 frames in flight, recreate on resize/out-of-date/
  suboptimal, UNORM swapchain preferred so shader colours
  (already sRGB-space, like the GLES default framebuffer)
  are not double-converted.
- **Offscreen mode** shares pipeline/descriptors/vertex
  format and renders to an image with readback — that is
  what the host test proves pixel-exactly.

## Build / select

```sh
cd android
./build-apk.sh                          # GLES3 (default, unchanged)
FUSION_BACKEND=vulkan ./build-apk.sh    # Vulkan + GLES3 fallback
```

Selection is manifest meta-data
`org.aeoncorex.fusionui.BACKEND` (`gles3` default, stamped
`vulkan` by the build) with a runtime intent-extra override
`fusion_backend`. Asking a GLES3-only build for Vulkan also
falls back loudly (`UnsatisfiedLinkError` is caught).

## Proof (honest levels)

- Shaders compile with `glslc --target-env=vulkan1.0` and
  pass `spirv-val`; the embedded header is diff-checked
  against recompilation in `tests/run_tests.sh`.
- Host offscreen exact-pixel test
  (`tests/vulkan/test_vulkan_host.cpp`): kinds 0,1,2,3,4,5,6
  rendered and read back — verified on SwiftShader
  (`VK-OK ... on SwiftShader Device (Subzero)`); on a host
  with no ICD it prints `VK-SKIP` with the loader error
  (`--require` makes absence fail, for lavapipe/GPU CI).
- Android full shell TU (engine + GLES shell + Vulkan shell)
  compile/link-verified for arm64-v8a, armeabi-v7a and
  x86_64; the default GLES3 TU still builds and exports no
  Vulkan symbols; `FusionActivity` javac-clean.
- Desktop Linux shell (`backends/desktop/`) reuses this core
  with `VK_KHR_xlib_surface`; on this host's SwiftShader ICD
  (no Xlib surface extension) it runs in labelled
  blit-fallback mode with window capture pixel-identical to
  the offscreen render — desktop swapchain presentation on a
  real GPU/driver is not yet proven (see
  `backends/desktop/README.md`).
- **Not yet proven:** on-device Android swapchain
  presentation (needs the Vulkan APK on a real phone: first
  frame, IME pan, resize/rotation, shaped Bangla/emoji,
  FPS). No Fusion release is implied — the release hold
  stands.
