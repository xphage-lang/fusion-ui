// shell.cpp.inc -- Fusion desktop shell, Linux/X11 first.
//
// Appended to the generated engine TU by build.sh (the same
// TU shape as the Android shell: XPhage engine C++ with its
// main renamed, then this file). The scene is
// examples/widgets.xp (build_Widgets/absorb_event/
// update_Widgets); the shell owns only the window, input
// forwarding and presentation -- no widget logic in C++.
//
// Presentation: X11 window + VK_KHR_xlib_surface through the
// shared Vulkan core (backends/vulkan/fusion_vulkan.hpp) and
// the portable DL vertex builder
// (backends/common/fusion_dl_vertex.hpp). No SDL/GLFW: Xlib
// is the platform window API, Vulkan is dlopen()ed by the
// core, so the only link dependency is -lX11 -ldl.
//
// Modes:
//   (default)        window, run until closed / q / Escape
//   --frames N       present N frames then exit 0 (CI proof)
//   --capture f.ppm  XGetImage the window after the last
//                    --frames frame and write a PPM
//   --offscreen f.ppm  no window: render one frame to an
//                    offscreen Vulkan image, read back, PPM
//                    (headless runner; needs only a Vulkan ICD)
//   --width/--height window size (logical scene stays
//                    420x760, uniform scale, centred vertically)
//
// When the Vulkan ICD has no Xlib surface/swapchain (e.g.
// Chrome's SwiftShader), the shell falls back LOUDLY to
// rendering the same DL offscreen and blitting the readback
// into the X11 window (XPutImage) -- window, input and DL
// rendering stay real, presentation is labelled
// blit-fallback in the log, never claimed as swapchain.
//
// Honest limits: Wayland surface is not wired yet (XWayland
// runs this shell); shaped text (DL kind 6) has no desktop
// rasteriser yet -- clusters are counted and logged loudly
// once and paint nothing, never silently wrong glyphs (the
// widgets scene is ASCII SDF text, kind 2, fully rendered);
// IME/compose and clipboard are not wired; macOS/Windows
// shells are future roadmap (../macos, ../windows READMEs).
// Android remains the product focus; this is the desktop
// proof slice, not a release.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <map>
#include <string>
#include <vector>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#define VK_USE_PLATFORM_XLIB_KHR
#include "backends/vulkan/fusion_vulkan.hpp"
#include "backends/common/fusion_dl_vertex.hpp"

static_assert(sizeof(fusion_dl::Vertex) == sizeof(fusion_vk::Vertex),
              "DL vertex layouts must match");
static_assert(offsetof(fusion_dl::Vertex, u0) ==
                  offsetof(fusion_vk::Vertex, u0),
              "DL vertex layouts must match");

namespace {

const int kLogicalW = 420;
const int kLogicalH = 760;

void log_line(const char *msg) { printf("desktop: %s\n", msg); }

struct Shell {
    Fusion engine = fusion_new(kLogicalW, kLogicalH);
    fusion_vk::Renderer renderer;
    fusion_vk::Texture atlas;
    fusion_vk::Texture text_dummy; // transparent: kind 6 paints nothing
    std::map<long long, fusion_vk::Texture> image_texes;
    std::map<long long, long long> image_hashes;
    bool shaped_warned = false;
    long long shaped_cmds = 0;
    long long dl_cmds = 0;
};

bool upload_atlas(Shell *s) {
    const int AW = 16 * 40, AH = 4 * 6 * 48;
    std::vector<unsigned char> tex((size_t)AW * AH, 0);
    for (int face = 0; face < 4; face++)
        for (int code = 32; code <= 126; code++) {
            int gi = code - 32;
            int ox = (gi % 16) * 40, oy = (face * 6 + gi / 16) * 48;
            for (int r = 0; r < 48; r++)
                for (int c = 0; c < 40; c++)
                    tex[((size_t)oy + r) * AW + ox + c] =
                        (unsigned char)(fusion_font_sdf(
                                            s->engine.font, face, code,
                                            c, r) *
                                        17);
        }
    if (!s->renderer.upload_texture(&s->atlas, AW, AH,
                                    VK_FORMAT_R8_UNORM, tex.data()))
        return false;
    const unsigned char transparent[4] = {0, 0, 0, 0};
    return s->renderer.upload_texture(&s->text_dummy, 1, 1,
                                      VK_FORMAT_R8G8B8A8_UNORM,
                                      transparent);
}

// Kind-5 texture for one seed, uploaded from the engine arena
// on first use / content change (same contract as Android).
const fusion_vk::Texture *image_texture(Shell *s, long long seed) {
    Fusion &e = s->engine;
    long long w = 0, h = 0, off = 0;
    const _xp_vec<long long> *pixels = nullptr;
    if (seed == -2) {
        w = e.img_w; h = e.img_h; pixels = &e.img_pixels;
    } else if (seed >= 1000) {
        long long asset = seed - 1000;
        if (asset < (long long)e.asset_w.size() &&
            e.asset_w[(size_t)asset] > 0) {
            w = e.asset_w[(size_t)asset];
            h = e.asset_h[(size_t)asset];
            off = e.asset_off[(size_t)asset];
            pixels = &e.asset_pixels;
        }
    }
    if (!pixels || w <= 0 || h <= 0 ||
        (long long)pixels->size() < off + w * h)
        return nullptr;
    long long hash = w * 1315423911LL + h + seed;
    for (long long pi = 0; pi < w * h; pi += 97)
        hash = hash * 31 + (*pixels)[(size_t)(off + pi)];
    auto it = s->image_texes.find(seed);
    if (it != s->image_texes.end() && it->second.valid() &&
        s->image_hashes[seed] == hash)
        return &it->second;
    std::vector<unsigned char> rgba((size_t)w * (size_t)h * 4);
    for (long long pi = 0; pi < w * h; pi++) {
        long long packed = (*pixels)[(size_t)(off + pi)];
        rgba[(size_t)pi * 4 + 0] = (unsigned char)((packed >> 24) & 255);
        rgba[(size_t)pi * 4 + 1] = (unsigned char)((packed >> 16) & 255);
        rgba[(size_t)pi * 4 + 2] = (unsigned char)((packed >> 8) & 255);
        rgba[(size_t)pi * 4 + 3] = (unsigned char)(packed & 255);
    }
    fusion_vk::Texture tex;
    if (!s->renderer.upload_texture(&tex, (uint32_t)w, (uint32_t)h,
                                    VK_FORMAT_R8G8B8A8_UNORM,
                                    rgba.data()))
        return nullptr;
    if (it != s->image_texes.end()) {
        s->renderer.wait_idle();
        s->renderer.destroy_texture(&it->second);
        s->renderer.invalidate_descriptor_cache();
    }
    s->image_texes[seed] = tex;
    s->image_hashes[seed] = hash;
    return &s->image_texes[seed];
}

// One engine frame -> vertices + descriptor segments.
// Returns false with a named error (DL version/kind, Vulkan).
bool build_frame(Shell *s, std::vector<fusion_dl::Vertex> *verts,
                 std::vector<fusion_vk::Segment> *segments,
                 std::string *error) {
    Fusion &e = s->engine;
    update_Widgets(e);
    fusion_render_dl(e, fusion_color(std::string("#12121E", 7)));
    size_t n = e.dl_kind.size();
    s->dl_cmds = (long long)n;
    std::vector<fusion_dl::Command> commands;
    commands.reserve(n);
    s->shaped_cmds = 0;
    for (size_t i = 0; i < n; i++) {
        fusion_dl::Command c;
        c.kind = e.dl_kind[i];
        c.x = e.dl_x[i]; c.y = e.dl_y[i];
        c.w = e.dl_w[i]; c.h = e.dl_h[i];
        c.radius = e.dl_radius[i];
        c.color = e.dl_color[i];
        c.color2 = e.dl_color2[i];
        c.alpha = e.dl_alpha[i];
        c.seed = e.dl_seed[i];
        c.clip_x = e.dl_clip_x[i]; c.clip_y = e.dl_clip_y[i];
        c.clip_w = e.dl_clip_w[i]; c.clip_h = e.dl_clip_h[i];
        c.ma = e.dl_ma[i]; c.mb = e.dl_mb[i];
        c.mc = e.dl_mc[i]; c.md = e.dl_md[i];
        c.mtx = e.dl_mtx[i]; c.mty = e.dl_mty[i];
        if (c.kind == fusion_dl::kKindText) s->shaped_cmds++;
        commands.push_back(c);
    }
    if (s->shaped_cmds > 0 && !s->shaped_warned) {
        s->shaped_warned = true;
        printf("desktop: WARNING %lld shaped-text (kind 6) commands "
               "not rasterised on desktop yet (no HarfBuzz/FreeType "
               "shell wired); they paint nothing. ASCII SDF text "
               "is unaffected.\n",
               s->shaped_cmds);
    }
    std::vector<long long> image_seeds;
    if (!fusion_dl::build_vertices((int)FUSION_DL_VERSION, commands,
                                   verts, &image_seeds, error))
        return false;
    segments->clear();
    for (const fusion_dl::Segment &seg :
         fusion_dl::image_segments(image_seeds)) {
        const fusion_vk::Texture *image = &s->renderer.dummy();
        if (seg.image_seed != fusion_dl::kNoImageSeed) {
            const fusion_vk::Texture *tex =
                image_texture(s, seg.image_seed);
            if (tex) image = tex;
        }
        VkDescriptorSet set = s->renderer.descriptor_set(
            s->atlas, *image, s->text_dummy);
        if (set == VK_NULL_HANDLE) {
            *error = s->renderer.last_error;
            return false;
        }
        segments->push_back(fusion_vk::Segment{
            (uint32_t)(seg.first_cmd * 6),
            (uint32_t)((seg.end_cmd - seg.first_cmd) * 6), set});
    }
    return true;
}

void drain_events(Shell *s) {
    long long ev = fusion_poll_event(s->engine);
    while (ev != -1) {
        absorb_event(s->engine, ev);
        ev = fusion_poll_event(s->engine);
    }
}

bool write_ppm(const char *path, const std::vector<unsigned char> &rgba,
               int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (size_t i = 0; i + 3 < rgba.size(); i += 4)
        fwrite(&rgba[i], 1, 3, f);
    fclose(f);
    return true;
}

int run_offscreen(Shell *s, const char *ppm_path) {
    if (!s->renderer.init_instance({}) ||
        !s->renderer.init_device(VK_NULL_HANDLE)) {
        printf("desktop: OFFSCREEN-SKIP no Vulkan device: %s\n",
               s->renderer.last_error.c_str());
        return 3;
    }
    printf("desktop: device %s\n", s->renderer.device_name.c_str());
    if (!upload_atlas(s) ||
        !s->renderer.create_offscreen(kLogicalW, kLogicalH,
                                      VK_FORMAT_R8G8B8A8_UNORM)) {
        printf("desktop: offscreen setup failed: %s\n",
               s->renderer.last_error.c_str());
        return 1;
    }
    std::vector<fusion_dl::Vertex> verts;
    std::vector<fusion_vk::Segment> segments;
    std::string error;
    if (!build_frame(s, &verts, &segments, &error)) {
        printf("desktop: frame build failed: %s\n", error.c_str());
        return 1;
    }
    fusion_vk::PushConstants push{(float)kLogicalW, (float)kLogicalH,
                                  1.0f, 0.0f, (float)kLogicalH, 0.0f};
    if (!s->renderer.render_offscreen(
            reinterpret_cast<const fusion_vk::Vertex *>(verts.data()),
            (uint32_t)verts.size(), segments, push,
            0.05f, 0.05f, 0.10f)) {
        printf("desktop: offscreen render failed: %s\n",
               s->renderer.last_error.c_str());
        return 1;
    }
    std::vector<unsigned char> rgba;
    if (!s->renderer.readback_offscreen(&rgba)) {
        printf("desktop: offscreen readback failed: %s\n",
               s->renderer.last_error.c_str());
        return 1;
    }
    if (!write_ppm(ppm_path, rgba, kLogicalW, kLogicalH)) {
        printf("desktop: cannot write %s\n", ppm_path);
        return 1;
    }
    printf("desktop: OFFSCREEN-OK %s dl_cmds=%lld shaped_cmds=%lld "
           "on %s\n",
           ppm_path, s->dl_cmds, s->shaped_cmds,
           s->renderer.device_name.c_str());
    return 0;
}

// X keysym -> engine key code (core.xp FUSION_KEY_*), or the
// ASCII/control code fusion_key expects. -1 = unmapped.
long long map_key(XKeyEvent *ev) {
    char buf[8] = {0};
    KeySym sym = NoSymbol;
    int len = XLookupString(ev, buf, sizeof(buf) - 1, &sym, nullptr);
    bool ctrl = (ev->state & ControlMask) != 0;
    bool shift = (ev->state & ShiftMask) != 0;
    switch (sym) {
        case XK_Escape: return 1010;
        case XK_Tab: return shift ? 1008 : 9;
        case XK_ISO_Left_Tab: return 1008;
        case XK_Return: case XK_KP_Enter: return 13;
        case XK_BackSpace: return 8;
        case XK_Delete: return 1007;
        case XK_Left: return ctrl ? 1022 : (shift ? 1014 : 1001);
        case XK_Right: return ctrl ? 1023 : (shift ? 1015 : 1002);
        case XK_Up: return shift ? 1016 : 1003;
        case XK_Down: return shift ? 1017 : 1004;
        case XK_Home: return ctrl ? 1020 : (shift ? 1018 : 1005);
        case XK_End: return ctrl ? 1021 : (shift ? 1019 : 1006);
        case XK_Page_Up: return 1012;
        case XK_Page_Down: return 1013;
        default: break;
    }
    if (ctrl && sym >= XK_a && sym <= XK_z) return (long long)(sym - XK_a + 1);
    if (ctrl && sym >= XK_A && sym <= XK_Z) return (long long)(sym - XK_A + 1);
    if (len == 1 && buf[0] >= 32 && buf[0] < 127)
        return (unsigned char)buf[0];
    return -1;
}

bool capture_window(Display *dpy, Window win, int w, int h,
                    const char *path) {
    XSync(dpy, False);
    usleep(50000); // let the present land in the X server
    XImage *img = XGetImage(dpy, win, 0, 0, (unsigned)w, (unsigned)h,
                            AllPlanes, ZPixmap);
    if (!img) {
        printf("desktop: XGetImage failed (capture unavailable)\n");
        return false;
    }
    std::vector<unsigned char> rgba((size_t)w * h * 4);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            unsigned long px = XGetPixel(img, x, y);
            size_t at = ((size_t)y * w + x) * 4;
            rgba[at] = (unsigned char)((px & img->red_mask) >>
                                       __builtin_ctzl(img->red_mask));
            rgba[at + 1] = (unsigned char)((px & img->green_mask) >>
                                           __builtin_ctzl(img->green_mask));
            rgba[at + 2] = (unsigned char)((px & img->blue_mask) >>
                                           __builtin_ctzl(img->blue_mask));
            rgba[at + 3] = 255;
        }
    XDestroyImage(img);
    if (!write_ppm(path, rgba, w, h)) {
        printf("desktop: cannot write %s\n", path);
        return false;
    }
    printf("desktop: CAPTURE-OK %s %dx%d\n", path, w, h);
    return true;
}

int run_window(Shell *s, int win_w, int win_h, long long max_frames,
               const char *capture_path) {
    Display *dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        printf("desktop: cannot open X display (DISPLAY unset?); "
               "use --offscreen for the headless runner\n");
        return 3;
    }
    int screen = DefaultScreen(dpy);
    Window win = XCreateSimpleWindow(
        dpy, RootWindow(dpy, screen), 0, 0, (unsigned)win_w,
        (unsigned)win_h, 0, BlackPixel(dpy, screen),
        BlackPixel(dpy, screen));
    XStoreName(dpy, win, "Fusion UI (desktop shell)");
    XSelectInput(dpy, win,
                 ExposureMask | StructureNotifyMask | KeyPressMask |
                     ButtonPressMask | ButtonReleaseMask |
                     PointerMotionMask);
    Atom wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wm_delete, 1);
    XMapWindow(dpy, win);
    XSync(dpy, False);

    std::vector<const char *> exts = {VK_KHR_SURFACE_EXTENSION_NAME,
                                      VK_KHR_XLIB_SURFACE_EXTENSION_NAME};
    bool blit_fallback = false;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    bool swapchain_ok = s->renderer.init_instance(exts);
    if (swapchain_ok) {
        surface = s->renderer.create_xlib_surface(dpy, win);
        swapchain_ok = surface != VK_NULL_HANDLE &&
                       s->renderer.init_device(surface);
    }
    if (swapchain_ok) {
        swapchain_ok = upload_atlas(s) &&
                       s->renderer.create_swapchain(
                           surface, (uint32_t)win_w, (uint32_t)win_h);
    }
    if (!swapchain_ok) {
        printf("desktop: Vulkan swapchain unavailable (%s); "
               "falling back to offscreen-render + XPutImage blit "
               "(presentation is NOT swapchain in this mode)\n",
               s->renderer.last_error.c_str());
        s->renderer.shutdown();
        s->atlas = fusion_vk::Texture{};
        s->text_dummy = fusion_vk::Texture{};
        s->image_texes.clear();
        s->image_hashes.clear();
        if (!s->renderer.init_instance({}) ||
            !s->renderer.init_device(VK_NULL_HANDLE) ||
            !upload_atlas(s) ||
            !s->renderer.create_offscreen(kLogicalW, kLogicalH,
                                          VK_FORMAT_R8G8B8A8_UNORM)) {
            printf("desktop: no Vulkan device for blit fallback "
                   "either: %s\n",
                   s->renderer.last_error.c_str());
            XCloseDisplay(dpy);
            return 3;
        }
        blit_fallback = true;
    }
    printf("desktop: device %s mode=%s\n",
           s->renderer.device_name.c_str(),
           blit_fallback ? "blit-fallback" : "swapchain");

    bool running = true;
    long long presented = 0;
    int cur_w = win_w, cur_h = win_h;
    while (running) {
        while (XPending(dpy) > 0) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            float scale = (float)cur_w / kLogicalW;
            float scale_h = (float)cur_h / kLogicalH;
            if (scale_h < scale) scale = scale_h;
            float offset_y = ((float)cur_h / scale - kLogicalH) / 2.0f;
            auto logical = [&](int px, int py, long long *lx,
                               long long *ly) {
                *lx = (long long)(px / scale);
                *ly = (long long)(py / scale - offset_y);
            };
            if (ev.type == ClientMessage &&
                (Atom)ev.xclient.data.l[0] == wm_delete) {
                running = false;
            } else if (ev.type == ConfigureNotify) {
                if (ev.xconfigure.width != cur_w ||
                    ev.xconfigure.height != cur_h) {
                    cur_w = ev.xconfigure.width;
                    cur_h = ev.xconfigure.height;
                    if (!blit_fallback && cur_w > 0 && cur_h > 0)
                        s->renderer.recreate_swapchain((uint32_t)cur_w,
                                                       (uint32_t)cur_h);
                }
            } else if (ev.type == ButtonPress ||
                       ev.type == ButtonRelease) {
                long long lx, ly;
                logical(ev.xbutton.x, ev.xbutton.y, &lx, &ly);
                if (ev.xbutton.button == 4 || ev.xbutton.button == 5) {
                    if (ev.type == ButtonPress) {
                        long long id = fusion_scroll_at(s->engine, lx, ly);
                        if (id >= 0)
                            fusion_scroll_by(
                                s->engine, id,
                                ev.xbutton.button == 4 ? -48 : 48);
                    }
                } else if (ev.xbutton.button == 1) {
                    if (ev.type == ButtonPress) {
                        fusion_pointer_move(s->engine, lx, ly);
                        fusion_pointer_down(s->engine, lx, ly);
                    } else {
                        fusion_pointer_up(s->engine, lx, ly);
                        drain_events(s);
                    }
                }
            } else if (ev.type == MotionNotify) {
                long long lx, ly;
                logical(ev.xmotion.x, ev.xmotion.y, &lx, &ly);
                fusion_pointer_move(s->engine, lx, ly);
            } else if (ev.type == KeyPress) {
                long long code = map_key(&ev.xkey);
                if (code == 1010 && max_frames == 0) {
                    // Escape first goes to the engine (overlay
                    // dismiss); q quits the shell.
                    fusion_key(s->engine, code);
                } else if (code == 'q' && max_frames == 0) {
                    running = false;
                } else if (code >= 0) {
                    fusion_key(s->engine, code);
                    drain_events(s);
                }
            }
        }
        if (!running) break;

        std::vector<fusion_dl::Vertex> verts;
        std::vector<fusion_vk::Segment> segments;
        std::string error;
        if (!build_frame(s, &verts, &segments, &error)) {
            printf("desktop: frame build failed: %s\n", error.c_str());
            XCloseDisplay(dpy);
            return 1;
        }
        if (blit_fallback) {
            fusion_vk::PushConstants push{
                (float)kLogicalW, (float)kLogicalH, 1.0f, 0.0f,
                (float)kLogicalH, 0.0f};
            std::vector<unsigned char> rgba;
            if (!s->renderer.render_offscreen(
                    reinterpret_cast<const fusion_vk::Vertex *>(
                        verts.data()),
                    (uint32_t)verts.size(), segments, push,
                    0.05f, 0.05f, 0.10f) ||
                !s->renderer.readback_offscreen(&rgba)) {
                printf("desktop: blit render failed: %s\n",
                       s->renderer.last_error.c_str());
                XCloseDisplay(dpy);
                return 1;
            }
            // Nearest-neighbour scale logical -> window (the
            // swapchain path scales in the shader; this is
            // only the no-swapchain fallback presentation).
            float scale = (float)cur_w / kLogicalW;
            float scale_h = (float)cur_h / kLogicalH;
            if (scale_h < scale) scale = scale_h;
            float offset_y = ((float)cur_h / scale - kLogicalH) / 2.0f;
            std::vector<unsigned char> img((size_t)cur_w * cur_h * 4, 0);
            for (int y = 0; y < cur_h; y++) {
                int ly = (int)(y / scale - offset_y);
                if (ly < 0 || ly >= kLogicalH) continue;
                for (int x = 0; x < cur_w; x++) {
                    int lx = (int)(x / scale);
                    if (lx < 0 || lx >= kLogicalW) continue;
                    const unsigned char *src =
                        &rgba[((size_t)ly * kLogicalW + lx) * 4];
                    unsigned char *dst = &img[((size_t)y * cur_w + x) * 4];
                    dst[0] = src[2]; dst[1] = src[1];
                    dst[2] = src[0]; dst[3] = 255; // BGRA for XImage
                }
            }
            XImage *ximg = XCreateImage(
                dpy, DefaultVisual(dpy, screen), 24, ZPixmap, 0,
                (char *)img.data(), (unsigned)cur_w, (unsigned)cur_h,
                32, 0);
            if (!ximg) {
                printf("desktop: XCreateImage failed\n");
                XCloseDisplay(dpy);
                return 1;
            }
            XPutImage(dpy, win, DefaultGC(dpy, screen), ximg, 0, 0, 0,
                      0, (unsigned)cur_w, (unsigned)cur_h);
            ximg->data = nullptr; // img vector owns the pixels
            XDestroyImage(ximg);
            XFlush(dpy);
            presented++;
        } else {
            float scale = (float)cur_w / kLogicalW;
            float scale_h = (float)cur_h / kLogicalH;
            if (scale_h < scale) scale = scale_h;
            float offset_y = ((float)cur_h / scale - kLogicalH) / 2.0f;
            fusion_vk::PushConstants push{
                (float)s->renderer.swapchain_width(),
                (float)s->renderer.swapchain_height(), scale, offset_y,
                (float)kLogicalH, 0.0f};
            fusion_vk::PresentResult result =
                s->renderer.present_frame(
                    reinterpret_cast<const fusion_vk::Vertex *>(
                        verts.data()),
                    (uint32_t)verts.size(), segments, push,
                    0.05f, 0.05f, 0.10f);
            if (result == fusion_vk::PresentResult::kRecreate) {
                if (cur_w > 0 && cur_h > 0)
                    s->renderer.recreate_swapchain((uint32_t)cur_w,
                                                   (uint32_t)cur_h);
                continue;
            }
            if (result == fusion_vk::PresentResult::kError) {
                printf("desktop: present failed: %s\n",
                       s->renderer.last_error.c_str());
                XCloseDisplay(dpy);
                return 1;
            }
            presented++;
        }
        if (max_frames > 0 && presented >= max_frames) {
            if (capture_path)
                capture_window(dpy, win, cur_w, cur_h, capture_path);
            break;
        }
        if (max_frames == 0) usleep(8000); // ~120 Hz cap, no busy spin
    }
    s->renderer.wait_idle();
    printf("desktop: WINDOW-OK presented=%lld dl_cmds=%lld "
           "shaped_cmds=%lld mode=%s on %s\n",
           presented, s->dl_cmds, s->shaped_cmds,
           blit_fallback ? "blit-fallback" : "swapchain",
           s->renderer.device_name.c_str());
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    int win_w = kLogicalW, win_h = kLogicalH;
    long long max_frames = 0;
    const char *offscreen_path = nullptr;
    const char *capture_path = nullptr;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
            max_frames = atoll(argv[++i]);
        else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc)
            win_w = atoi(argv[++i]);
        else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc)
            win_h = atoi(argv[++i]);
        else if (strcmp(argv[i], "--offscreen") == 0 && i + 1 < argc)
            offscreen_path = argv[++i];
        else if (strcmp(argv[i], "--capture") == 0 && i + 1 < argc)
            capture_path = argv[++i];
        else {
            printf("usage: fusion-desktop [--width N] [--height N] "
                   "[--frames N] [--capture out.ppm] "
                   "[--offscreen out.ppm]\n");
            return 2;
        }
    }
    Shell shell;
    shell.renderer.log_fn = log_line;
    fusion_set_root(shell.engine, build_Widgets(shell.engine));
    int rc = offscreen_path
                 ? run_offscreen(&shell, offscreen_path)
                 : run_window(&shell, win_w, win_h, max_frames,
                              capture_path);
    // Textures die before the device (renderer dtor shuts down).
    shell.renderer.wait_idle();
    shell.renderer.destroy_texture(&shell.atlas);
    shell.renderer.destroy_texture(&shell.text_dummy);
    for (auto &kv : shell.image_texes)
        shell.renderer.destroy_texture(&kv.second);
    shell.renderer.shutdown();
    return rc;
}
