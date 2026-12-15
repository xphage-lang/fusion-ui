// android_shell.cpp.inc -- Fusion Vulkan Android shell.
//
// APPENDED after android/app/src/main/cpp/shell.cpp.inc by
// build-apk.sh ONLY when FUSION_BACKEND=vulkan (the default
// GLES3 APK does not contain this code at all). It reuses the
// GLES shell's engine frame advance, DL->vertex building,
// shaped-text rasterisation queue and bridge, and presents
// the same display list through a real Vulkan swapchain
// (VK_KHR_android_surface -> instance/device/swapchain/
// renderpass/pipeline in fusion_vulkan.hpp, SPIR-V embedded).
//
// Fallback contract: any init/present failure returns false
// to Java, which logs loudly and swaps in the GLES3
// GLSurfaceView. Vulkan is never a silent black screen.
// Proof honesty: compile/link-verified for 3 ABIs + host
// offscreen exact-pixel test; on-device swapchain present is
// claimed only after a phone runs this build.
#define VK_USE_PLATFORM_ANDROID_KHR
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include "backends/vulkan/fusion_vulkan.hpp"

namespace {

fusion_vk::Renderer g_vk;
ANativeWindow *g_vk_window = nullptr;
bool g_vk_started = false;
bool g_vk_recreate = false;
int g_vk_pending_w = 0, g_vk_pending_h = 0;
fusion_vk::Texture g_vk_atlas;
fusion_vk::Texture g_vk_text_atlas;
struct VkImageEntry {
    fusion_vk::Texture tex;
    long long w = 0, h = 0, hash = 0;
    long last_used = 0;
};
std::map<long long, VkImageEntry> g_vk_images;
long long g_vk_image_bytes = 0;
const long long VK_IMAGE_BUDGET = 67108864LL;

void vk_log(const char *msg) { LOGI("vulkan: %s", msg); }

bool vk_ensure_atlas(Shell *s) {
    if (g_vk_atlas.valid()) return true;
    const int AW = 16 * 40, AH = 4 * 6 * 48;
    std::vector<unsigned char> tex(AW * AH, 0);
    for (int face = 0; face < 4; face++)
    for (int code = 32; code <= 126; code++) {
        int gi = code - 32;
        int ox = (gi % 16) * 40, oy = (face * 6 + gi / 16) * 48;
        for (int r = 0; r < 48; r++)
            for (int c = 0; c < 40; c++)
                tex[(oy + r) * AW + ox + c] = (unsigned char)(
                    fusion_font_sdf(s->engine->font, face, code, c, r) * 17);
    }
    if (!g_vk.upload_texture(&g_vk_atlas, AW, AH,
                             VK_FORMAT_R8_UNORM, tex.data())) {
        LOGE("vulkan: SDF atlas upload failed: %s",
             g_vk.last_error.c_str());
        return false;
    }
    LOGI("vulkan: glyph atlas uploaded %dx%d", AW, AH);
    return true;
}

bool vk_ensure_text_atlas() {
    if (g_vk_text_atlas.valid()) return true;
    std::vector<unsigned char> zeros(
        (size_t)Shell::TEXT_ATLAS_W * Shell::TEXT_ATLAS_H * 4, 0);
    if (!g_vk.upload_texture(&g_vk_text_atlas, Shell::TEXT_ATLAS_W,
                             Shell::TEXT_ATLAS_H,
                             VK_FORMAT_R8G8B8A8_UNORM, zeros.data())) {
        LOGE("vulkan: shaped atlas create failed: %s",
             g_vk.last_error.c_str());
        return false;
    }
    LOGI("vulkan: packed shaped RGBA atlas created %dx%d",
         Shell::TEXT_ATLAS_W, Shell::TEXT_ATLAS_H);
    return true;
}

/* Drain shaped-cluster uploads queued by shell_text_entry
 * (vulkan_mode) into the packed atlas texture. */
bool vk_drain_text_uploads(Shell *s) {
    if (s->text_uploads.empty()) return true;
    if (!vk_ensure_text_atlas()) return false;
    for (auto &up : s->text_uploads) {
        if (!g_vk.upload_texture_region(g_vk_text_atlas, up.x, up.y,
                                        up.w, up.h, up.rgba.data())) {
            LOGE("vulkan: shaped cluster upload failed: %s",
                 g_vk.last_error.c_str());
            s->text_uploads.clear();
            return false;
        }
    }
    s->text_uploads.clear();
    return true;
}

/* Image texture for one DL seed, mirroring the GLES cache:
 * upload on first use / content change, LRU byte budget. */
const fusion_vk::Texture &vk_image_texture(Shell *s, Fusion &e,
                                           long long seed) {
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
        return g_vk.dummy();
    long long hash = w * 1315423911LL + h + seed;
    for (long long pi = 0; pi < w * h; pi += 97)
        hash = hash * 31 + (*pixels)[(size_t)(off + pi)];
    auto it = g_vk_images.find(seed);
    if (it != g_vk_images.end() && it->second.tex.valid() &&
        it->second.w == w && it->second.h == h &&
        it->second.hash == hash) {
        it->second.last_used = s->frames;
        return it->second.tex;
    }
    std::vector<unsigned char> rgba((size_t)w * (size_t)h * 4);
    for (long long pi = 0; pi < w * h; pi++) {
        long long packed = (*pixels)[(size_t)(off + pi)];
        rgba[pi * 4 + 0] = (unsigned char)((packed >> 24) & 255);
        rgba[pi * 4 + 1] = (unsigned char)((packed >> 16) & 255);
        rgba[pi * 4 + 2] = (unsigned char)((packed >> 8) & 255);
        rgba[pi * 4 + 3] = (unsigned char)(packed & 255);
    }
    VkImageEntry &entry = g_vk_images[seed];
    if (entry.tex.valid()) {
        g_vk_image_bytes -= entry.w * entry.h * 4;
        g_vk.wait_idle(); /* sets may be in flight */
        g_vk.invalidate_descriptor_cache();
    }
    if (!g_vk.upload_texture(&entry.tex, (uint32_t)w, (uint32_t)h,
                             VK_FORMAT_R8G8B8A8_UNORM, rgba.data())) {
        LOGE("vulkan: image upload seed=%lld failed: %s", seed,
             g_vk.last_error.c_str());
        g_vk_images.erase(seed);
        return g_vk.dummy();
    }
    entry.w = w; entry.h = h; entry.hash = hash;
    entry.last_used = s->frames;
    g_vk_image_bytes += w * h * 4;
    LOGI("vulkan: image texture seed=%lld %lldx%lld cache=%zu bytes=%lld",
         seed, w, h, g_vk_images.size(), g_vk_image_bytes);
    while (g_vk_image_bytes > VK_IMAGE_BUDGET &&
           g_vk_images.size() > 1) {
        auto lru = g_vk_images.end();
        for (auto itr = g_vk_images.begin();
             itr != g_vk_images.end(); ++itr) {
            if (itr->first == seed) continue;
            /* Never evict a texture a segment of THIS frame
             * already references (draws submit after build). */
            if (itr->second.last_used >= s->frames) continue;
            if (lru == g_vk_images.end() ||
                itr->second.last_used < lru->second.last_used)
                lru = itr;
        }
        if (lru == g_vk_images.end()) break;
        g_vk.wait_idle();
        g_vk.invalidate_descriptor_cache();
        g_vk_image_bytes -= lru->second.w * lru->second.h * 4;
        g_vk.destroy_texture(&lru->second.tex);
        LOGI("vulkan: image texture evicted seed=%lld", lru->first);
        g_vk_images.erase(lru);
    }
    return g_vk_images[seed].tex;
}

void vk_teardown() {
    for (auto &kv : g_vk_images) g_vk.destroy_texture(&kv.second.tex);
    g_vk_images.clear();
    g_vk_image_bytes = 0;
    g_vk.destroy_texture(&g_vk_atlas);
    g_vk.destroy_texture(&g_vk_text_atlas);
    g_vk.shutdown();
    if (g_vk_window) {
        ANativeWindow_release(g_vk_window);
        g_vk_window = nullptr;
    }
    g_vk_started = false;
    g_vk_recreate = false;
    /* Shaped-atlas entries point into a dead texture. */
    g_shell.text_entries.clear();
    g_shell.text_free.clear();
    g_shell.text_uploads.clear();
    g_shell.shelf_x = g_shell.shelf_y = g_shell.shelf_h = 0;
}

} // namespace

extern "C" {

JNIEXPORT jboolean JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeVulkanStart(
    JNIEnv *env, jobject thiz, jobject surface, jint w, jint h) {
    (void)thiz;
    if (g_vk_started) vk_teardown();
    if (!g_shell_started) {
        g_shell.start_time = now_seconds();
        g_shell_started = true;
    }
    g_shell.vulkan_mode = true;
    g_vk.log_fn = vk_log;
    std::vector<const char *> exts = {
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    g_vk_window = ANativeWindow_fromSurface(env, surface);
    VkSurfaceKHR vk_surface = VK_NULL_HANDLE;
    bool ok = g_vk_window != nullptr &&
              g_vk.init_instance(exts) &&
              (vk_surface = g_vk.create_android_surface(g_vk_window)) !=
                  VK_NULL_HANDLE &&
              g_vk.init_device(vk_surface) &&
              g_vk.create_swapchain(vk_surface, (uint32_t)w, (uint32_t)h);
    if (!ok) {
        LOGE("vulkan: start failed (%s) -- falling back to GLES3",
             g_vk.last_error.empty() ? "no ANativeWindow"
                                     : g_vk.last_error.c_str());
        vk_teardown();
        g_shell.vulkan_mode = false;
        g_shell.has_window = false;
        return JNI_FALSE;
    }
    g_shell.width = (int)g_vk.swapchain_width();
    g_shell.height = (int)g_vk.swapchain_height();
    if (g_shell.engine)
        fusion_resource_context_lost(*g_shell.engine);
    g_shell.has_window = true;
    g_shell.engine_built = false;
    g_shell.last_frame = 0;
    g_vk_started = true;
    LOGI("vulkan: swapchain presenting %dx%d on %s",
         g_shell.width, g_shell.height, g_vk.device_name.c_str());
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeVulkanResize(
    JNIEnv *, jobject, jint w, jint h) {
    /* UI thread: record only. The render thread applies it
     * (rebuilding scenes here would race app_frame). */
    if (w != g_shell.width || h != g_shell.height) {
        g_vk_pending_w = w;
        g_vk_pending_h = h;
        g_vk_recreate = true;
        LOGI("vulkan: surface resize pending %dx%d", w, h);
    }
}

JNIEXPORT jboolean JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeVulkanDrawFrame(
    JNIEnv *env, jobject thiz) {
    if (!g_vk_started) return JNI_FALSE;
    g_gl_env = env;
    shell_ensure_bridge_methods(env, thiz);
    if (g_vk_recreate) {
        g_vk_recreate = false;
        if (g_vk_pending_w > 0 &&
            (g_vk_pending_w != g_shell.width ||
             g_vk_pending_h != g_shell.height)) {
            g_shell.width = g_vk_pending_w;
            g_shell.height = g_vk_pending_h;
            shell_build_scenes(&g_shell);
        }
        g_vk_pending_w = g_vk_pending_h = 0;
        if (!g_vk.recreate_swapchain((uint32_t)g_shell.width,
                                     (uint32_t)g_shell.height)) {
            LOGE("vulkan: swapchain recreate failed (%s) -- "
                 "falling back to GLES3", g_vk.last_error.c_str());
            g_gl_env = nullptr;
            return JNI_FALSE;
        }
        g_shell.width = (int)g_vk.swapchain_width();
        g_shell.height = (int)g_vk.swapchain_height();
    }
    float offset_y = 0;
    bool advanced = shell_advance_frame(&g_shell, &offset_y);
    if (!advanced) { g_gl_env = nullptr; return JNI_TRUE; }
    std::vector<GpuVert> verts;
    std::vector<long long> cmd_image_seed;
    bool ok = shell_build_verts(&g_shell, *g_shell.engine, verts,
                                cmd_image_seed) &&
              vk_ensure_atlas(&g_shell) && vk_ensure_text_atlas() &&
              vk_drain_text_uploads(&g_shell);
    g_shell.text_binds_last = 1;
    g_shell.text_cmds_last = 0;
    for (size_t i = 0; i < g_shell.engine->dl_kind.size(); i++)
        if (g_shell.engine->dl_kind[i] == 6) g_shell.text_cmds_last++;
    if (!ok) {
        LOGE("vulkan: frame build failed (%s) -- falling back to GLES3",
             g_vk.last_error.c_str());
        g_gl_env = nullptr;
        return JNI_FALSE;
    }
    /* Segmented draws, painter order exact (as GLES). */
    std::vector<fusion_vk::Segment> segments;
    size_t cmd = 0;
    while (cmd < cmd_image_seed.size()) {
        long long seed = cmd_image_seed[cmd];
        size_t seg_end = cmd + 1;
        while (seg_end < cmd_image_seed.size() &&
               cmd_image_seed[seg_end] == seed)
            seg_end++;
        const fusion_vk::Texture &image =
            seed == -4 ? g_vk.dummy()
                       : vk_image_texture(&g_shell, *g_shell.engine, seed);
        VkDescriptorSet set =
            g_vk.descriptor_set(g_vk_atlas, image, g_vk_text_atlas);
        segments.push_back(fusion_vk::Segment{
            (uint32_t)(cmd * 6), (uint32_t)((seg_end - cmd) * 6), set});
        cmd = seg_end;
    }
    fusion_vk::PushConstants push{
        (float)g_shell.width, (float)g_shell.height, g_shell.scale,
        offset_y, (float)g_shell.logical_h, 0.0f};
    static_assert(sizeof(GpuVert) == sizeof(fusion_vk::Vertex),
                  "GLES/Vulkan vertex layout must match");
    /* Clear in the theme background (no dark flash in light). */
    float cr = 0.05f, cg = 0.05f, cb = 0.10f, ca = 1.0f;
    if (g_shell.engine)
        unpack(g_shell.engine->th_bg, 255, &cr, &cg, &cb, &ca);
    fusion_vk::PresentResult result = g_vk.present_frame(
        (const fusion_vk::Vertex *)verts.data(),
        (uint32_t)verts.size(), segments, push,
        cr, cg, cb);
    g_gl_env = nullptr;
    if (result == fusion_vk::PresentResult::kRecreate) {
        g_vk_recreate = true;
        return JNI_TRUE;
    }
    if (result == fusion_vk::PresentResult::kError) {
        LOGE("vulkan: present failed (%s) -- falling back to GLES3",
             g_vk.last_error.c_str());
        return JNI_FALSE;
    }
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeVulkanStop(
    JNIEnv *, jobject) {
    if (g_vk_started) {
        vk_teardown();
        g_shell.vulkan_mode = false;
        g_shell.has_window = false;
        g_shell.engine_built = false;
        LOGI("vulkan: stopped");
    }
}

} // extern "C"
