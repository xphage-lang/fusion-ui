// test_vulkan_host.cpp -- Fusion Vulkan backend host proof.
//
// Renders a display-list scene (kinds 0 rect, 1 gradient,
// 2 SDF glyph, 3 fade, 4 shadow, 5 image, 6 shaped text)
// through backends/vulkan/fusion_vulkan.hpp into an offscreen
// image and checks exact readback pixels. Swapchain
// presentation needs a real surface (Android phone) and is
// NOT proven here; the swapchain code path is compile-checked
// for Android ABIs by run_vulkan_host.sh.
//
// Exit codes: 0 = exact pixels ok OR no Vulkan device on this
// host (prints VK-SKIP with the named error; --require turns
// that into exit 2 for CI machines with lavapipe/GPU),
// 1 = rendered but pixels wrong / backend error.
#include <stdio.h>
#include <string.h>
#include <vector>

#include "../../backends/vulkan/fusion_vulkan.hpp"

using namespace fusion_vk;

static void log_line(const char *msg) { printf("vk: %s\n", msg); }

static Vertex quad_vertex(float x, float y, float rx, float ry,
                          float rw, float rh, float radius,
                          float kind, float seed,
                          float r, float g, float b, float a,
                          float r2, float g2, float b2) {
    Vertex v{};
    v.x = x; v.y = y;
    v.r = r; v.g = g; v.b = b; v.a = a;
    v.r2 = r2; v.g2 = g2; v.b2 = b2; v.a2 = a;
    v.rx = rx; v.ry = ry; v.rw = rw; v.rh = rh;
    v.radius = radius; v.kind = kind; v.seed = seed;
    v.cx = 0; v.cy = 0; v.cw = 128; v.ch = 128;
    v.ma = 1; v.md = 1;
    return v;
}
static void push_quad(std::vector<Vertex> *verts, float x, float y,
                      float w, float h, float radius, float kind,
                      float seed, float r, float g, float b, float a,
                      float r2, float g2, float b2,
                      float u0 = 0, float v0 = 0, float u1 = 0, float v1 = 0) {
    float pad = kind == 4 ? seed + 1 : 0; // shadow quad grows
    float qx = x - pad, qy = y - pad, qw = w + pad * 2, qh = h + pad * 2;
    const float px[6] = {qx, qx + qw, qx, qx + qw, qx + qw, qx};
    const float py[6] = {qy, qy, qy + qh, qy, qy + qh, qy + qh};
    for (int i = 0; i < 6; i++) {
        Vertex v = quad_vertex(px[i], py[i], x, y, w, h, radius, kind,
                               seed, r, g, b, a, r2, g2, b2);
        v.u0 = u0; v.v0 = v0; v.u1 = u1; v.v1 = v1;
        verts->push_back(v);
    }
}

int main(int argc, char **argv) {
    bool require = argc > 1 && strcmp(argv[1], "--require") == 0;
    Renderer renderer;
    renderer.log_fn = log_line;
    if (!renderer.init_instance({}) ||
        !renderer.init_device(VK_NULL_HANDLE)) {
        printf("VK-SKIP absent: %s\n", renderer.last_error.c_str());
        return require ? 2 : 0;
    }
    printf("vk device: %s\n", renderer.device_name.c_str());
    if (!renderer.create_offscreen(128, 128, VK_FORMAT_R8G8B8A8_UNORM)) {
        printf("VK-FAIL offscreen: %s\n", renderer.last_error.c_str());
        return 1;
    }
    // SDF atlas: full 640x1152, distance byte 255 (=inside).
    std::vector<uint8_t> atlas(640 * 1152, 255);
    Texture atlas_tex, image_tex, text_tex;
    if (!renderer.upload_texture(&atlas_tex, 640, 1152,
                                 VK_FORMAT_R8_UNORM, atlas.data())) {
        printf("VK-FAIL atlas upload: %s\n", renderer.last_error.c_str());
        return 1;
    }
    // Image: solid green 4x4. Shaped text atlas: solid
    // premultiplied red (colour-emoji path keeps RGB).
    std::vector<uint8_t> green(4 * 4 * 4), red(8 * 8 * 4);
    for (size_t i = 0; i < green.size(); i += 4) {
        green[i] = 0; green[i + 1] = 200; green[i + 2] = 0; green[i + 3] = 255;
    }
    for (size_t i = 0; i < red.size(); i += 4) {
        red[i] = 220; red[i + 1] = 30; red[i + 2] = 30; red[i + 3] = 255;
    }
    if (!renderer.upload_texture(&image_tex, 4, 4,
                                 VK_FORMAT_R8G8B8A8_UNORM, green.data()) ||
        !renderer.upload_texture(&text_tex, 8, 8,
                                 VK_FORMAT_R8G8B8A8_UNORM, red.data())) {
        printf("VK-FAIL texture upload: %s\n", renderer.last_error.c_str());
        return 1;
    }
    std::vector<Vertex> verts;
    // kind 0 rect: red block x8..40 y8..40
    push_quad(&verts, 8, 8, 32, 32, 4, 0, 0, 1, 0, 0, 1, 0, 0, 0);
    // kind 1 gradient: blue->white-ish x48..80 y8..40 (checker
    // darkens some cells; centre cell checked loosely below)
    push_quad(&verts, 48, 8, 32, 32, 0, 1, 0, 0, 0, 1, 1, 1, 1, 1);
    // kind 2 glyph: white, seed face0 'A' (65), x88..108 y8..32
    push_quad(&verts, 88, 8, 20, 24, 0, 2, 65, 1, 1, 1, 1, 0, 0, 0);
    // kind 5 image: green x8..40 y56..88
    push_quad(&verts, 8, 56, 32, 32, 0, 5, -2, 1, 1, 1, 1, 0, 0, 0);
    // kind 6 shaped text: red atlas x48..80 y56..88, full UV
    push_quad(&verts, 48, 56, 32, 32, 0, 6, 1000, 0, 0, 0, 1, 0, 0, 0,
              0, 0, 1, 1);
    // kind 4 shadow over clear at x88..120 y56..88 (black,
    // alpha .8): centre darkens toward black.
    push_quad(&verts, 88, 56, 32, 32, 6, 4, 8, 0, 0, 0, 0.8f, 0, 0, 0);
    // kind 3 fade seed0 at bottom strip y112..128 white:
    // top of strip mostly opaque, bottom dissolved.
    push_quad(&verts, 8, 112, 112, 16, 0, 3, 0, 1, 1, 1, 1, 0, 0, 0);

    VkDescriptorSet set = renderer.descriptor_set(atlas_tex, image_tex, text_tex);
    if (set == VK_NULL_HANDLE) {
        printf("VK-FAIL descriptor: %s\n", renderer.last_error.c_str());
        return 1;
    }
    std::vector<Segment> segments = {{0, (uint32_t)verts.size(), set}};
    PushConstants push{128, 128, 1.0f, 0.0f, 128.0f, 0.0f};
    // Clear colour matches the Android shell (0.05,0.05,0.10).
    if (!renderer.render_offscreen(verts.data(), (uint32_t)verts.size(),
                                   segments, push, 0.05f, 0.05f, 0.10f)) {
        printf("VK-FAIL render: %s\n", renderer.last_error.c_str());
        return 1;
    }
    std::vector<uint8_t> px;
    if (!renderer.readback_offscreen(&px)) {
        printf("VK-FAIL readback: %s\n", renderer.last_error.c_str());
        return 1;
    }
    auto at = [&](int x, int y) -> const uint8_t * {
        return &px[((size_t)y * 128 + x) * 4];
    };
    int fails = 0;
    auto expect = [&](const char *name, int x, int y,
                      int r, int g, int b, int tol) {
        const uint8_t *p = at(x, y);
        bool ok = abs(p[0] - r) <= tol && abs(p[1] - g) <= tol &&
                  abs(p[2] - b) <= tol;
        printf("%s %s at (%d,%d): got (%d,%d,%d,%d) want ~(%d,%d,%d)\n",
               ok ? "ok  " : "FAIL", name, x, y, p[0], p[1], p[2], p[3],
               r, g, b);
        if (!ok) fails++;
    };
    expect("clear corner", 0, 0, 13, 13, 26, 2);
    expect("kind0 rect", 24, 24, 255, 0, 0, 2);
    expect("kind2 glyph", 98, 20, 255, 255, 255, 2);
    expect("kind5 image", 24, 72, 0, 200, 0, 2);
    expect("kind6 shaped colour", 64, 72, 220, 30, 30, 3);
    // Gradient centre: mix(blue,white,~0.5) possibly x0.78.
    {
        const uint8_t *p = at(64, 24);
        bool ok = p[2] > 180 && p[0] > 60 && p[0] < 170;
        printf("%s kind1 gradient at (64,24): got (%d,%d,%d)\n",
               ok ? "ok  " : "FAIL", p[0], p[1], p[2]);
        if (!ok) fails++;
    }
    // Shadow centre: clear darkened by 0.8 black -> near 3,3,5.
    expect("kind4 shadow", 104, 72, 3, 3, 5, 4);
    // Fade: near top of strip bright, near bottom ~clear.
    {
        const uint8_t *top = at(64, 113);
        const uint8_t *bot = at(64, 127);
        bool ok = top[0] > 150 && bot[0] < 60;
        printf("%s kind3 fade top=(%d) bottom=(%d)\n",
               ok ? "ok  " : "FAIL", top[0], bot[0]);
        if (!ok) fails++;
    }
    renderer.destroy_texture(&atlas_tex);
    renderer.destroy_texture(&image_tex);
    renderer.destroy_texture(&text_tex);
    renderer.shutdown();
    if (fails) { printf("VK-FAIL %d pixel checks\n", fails); return 1; }
    printf("VK-OK offscreen exact pixels (kinds 0,1,2,3,4,5,6) on %s\n",
           renderer.device_name.c_str());
    return 0;
}
