# Fusion desktop shell

Linux-first native window shell consuming the same Fusion
display list (DL v2, kinds 0–6) as Android GLES3/Vulkan and
WebGPU. Android remains the product focus (Mac/Windows are
future roadmap per the user); this is the desktop proof
slice, not a release — the Fusion release hold stands.

## Layout

```
linux/shell.cpp.inc  X11 window + Vulkan presentation shell
                     (appended to the generated engine TU)
linux/build.sh       build -> fusion-desktop binary
macos/README.md      future: Metal/AppKit status, no code yet
windows/README.md    future: D3D12/Win32 status, no code yet
../common/           portable DL -> vertex builder (shared)
../vulkan/           Vulkan renderer core (shared with Android)
../../tests/desktop/ vertex unit test + build/offscreen/window checks
```

## Design

- **Scene is XPhage.** `examples/widgets.xp`
  (`build_Widgets`/`absorb_event`/`update_Widgets`) + the
  canonical engine modules, generated to C++ by the XPhage
  compiler with its `main` renamed, shell appended — the
  same TU shape as the Android shell. No widget logic in C++.
- **Presentation is the shared Vulkan core** with an Xlib
  surface (`VK_KHR_xlib_surface`, dynamically resolved like
  the Android surface), the portable vertex builder in
  `../common/fusion_dl_vertex.hpp`, SDF glyph atlas upload,
  per-seed decoded-image textures with segmented draws, and
  swapchain recreate on resize/out-of-date. No SDL/GLFW:
  Xlib is the platform window API and Vulkan is `dlopen()`ed,
  so the link line is `-lX11 -ldl`.
- **Input:** mouse move/down/up into the engine pointer
  pulses, wheel into `fusion_scroll_at`/`fusion_scroll_by`,
  keys mapped to the engine `FUSION_KEY_*`/ASCII/control
  codes (Tab/Shift-Tab, arrows with Shift/Ctrl variants,
  Home/End/PageUp/PageDown, Ctrl-letter chords), `q` quits,
  Escape goes to the engine (overlay dismiss).
- **Loud fallback:** when the Vulkan ICD has no Xlib
  surface/swapchain (e.g. Chrome's SwiftShader), the shell
  logs the named error and falls back to rendering the same
  DL offscreen + `XPutImage` blit into the window, labelled
  `mode=blit-fallback` — window, input and DL rendering stay
  real, presentation is never claimed as swapchain.
  `--offscreen out.ppm` is the headless runner (no window,
  Vulkan readback to PPM); `--frames N --capture out.ppm`
  presents N frames and captures the window via `XGetImage`.

## Build / run

```sh
sh backends/desktop/linux/build.sh            # -> linux/fusion-desktop
backends/desktop/linux/fusion-desktop         # window (q quits)
backends/desktop/linux/fusion-desktop --offscreen /tmp/out.ppm
sh tests/desktop/run_desktop.sh               # full checks
```

## Proof (honest levels)

- Builds clean (generated-engine warnings pre-exist) and the
  DL vertex builder unit test passes against the same
  expectations as the WebGPU JS builder.
- Offscreen render of the real widgets scene (204 DL
  commands) on SwiftShader: exact readback, app-bar primary
  corner, 1874 distinct colours — matching the WebGPU
  headless render of the same DL.
- X11 window under Xvfb: 30 frames presented, window capture
  pixel-identical to the offscreen render at scale 1 — in
  `blit-fallback` mode on this host, because Chrome's
  SwiftShader ICD exposes no `VK_KHR_xlib_surface`
  (`vkCreateInstance` extension-not-present, named in the
  log). The swapchain path is compile-checked and shares
  the Android-proven core, but desktop swapchain
  presentation on a real GPU/driver is **not yet proven**.
- **Not yet:** Wayland surface (XWayland runs this shell),
  shaped-text rasterisation on desktop (kind-6 clusters are
  counted, logged loudly once, and paint nothing — no
  HarfBuzz/FreeType shell wired yet; ASCII SDF text is fully
  rendered), IME/compose, clipboard, HiDPI scale reporting
  beyond window-size scaling, macOS/Windows shells.
