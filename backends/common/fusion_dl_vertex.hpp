// fusion_dl_vertex.hpp -- portable Fusion display-list -> GPU
// vertex builder, shared by the desktop shell (and mirrored
// field-for-field by the WebGPU renderer's JS builder, which
// tests/webgpu checks against the same expectations).
//
// The Android GLES3/Vulkan shells have their own builder in
// android/app/src/main/cpp/shell.cpp.inc (shell_build_verts);
// this header is the same contract without Android/JNI types
// so new shells do not copy it a third time. Migrating the
// Android shell onto this header is a deliberate follow-up,
// not done here to avoid touching the phone-verified path.
//
// Contract: docs/dl-spec.md, DL version 2, kinds 0..6.
// Vertex layout is byte-identical to the GLES GpuVert and the
// Vulkan fusion_vk::Vertex: 32 floats, locations 0..9
// (pos, color, color2, rect, misc(radius,kind,seed,pad),
// clip, mat0, mat1, trans, uv). A shell implementing a
// different DL version must refuse loudly, never guess.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace fusion_dl {

static const int kDlVersion = 2;
static const int kKindRect = 0;
static const int kKindGradient = 1;
static const int kKindGlyph = 2;
static const int kKindFade = 3;
static const int kKindShadow = 4;
static const int kKindImage = 5;
static const int kKindText = 6;
// Image-seed segment marker for "no image texture needed";
// matches the Android shell's segmented-draw convention.
static const long long kNoImageSeed = -4;

struct Vertex {
    float x, y;
    float r, g, b, a;
    float r2, g2, b2, a2;
    float rx, ry, rw, rh;
    float radius, kind, seed, pad;
    float cx, cy, cw, ch;
    float ma, mb, mc, md, mtx, mty;
    float u0, v0, u1, v1;
};
static_assert(sizeof(Vertex) == 32 * sizeof(float), "DL vertex layout");
static_assert(offsetof(Vertex, r) == 2 * sizeof(float), "DL vertex layout");
static_assert(offsetof(Vertex, rx) == 10 * sizeof(float), "DL vertex layout");
static_assert(offsetof(Vertex, radius) == 14 * sizeof(float),
              "DL vertex layout");
static_assert(offsetof(Vertex, cx) == 18 * sizeof(float), "DL vertex layout");
static_assert(offsetof(Vertex, ma) == 22 * sizeof(float), "DL vertex layout");
static_assert(offsetof(Vertex, u0) == 28 * sizeof(float), "DL vertex layout");

// One display-list command, engine field names (dl_* arrays).
// color/color2 are packed RGBA (r<<24|g<<16|b<<8|a); alpha is
// the separate 0..255 command alpha multiplied in, exactly as
// the Android shell's unpack() does. u0..v1 is the shaped-text
// atlas UV rect for kind 6 (zero otherwise); the shell that
// rasterises clusters fills it before building.
struct Command {
    long long kind = 0;
    long long x = 0, y = 0, w = 0, h = 0;
    long long radius = 0;
    long long color = 0, color2 = 0;
    long long alpha = 255;
    long long seed = 0;
    long long clip_x = 0, clip_y = 0, clip_w = 0, clip_h = 0;
    double ma = 1, mb = 0, mc = 0, md = 1, mtx = 0, mty = 0;
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0;
};

inline void unpack_color(long long packed, long long alpha,
                         float *r, float *g, float *b, float *a) {
    *r = ((packed >> 24) & 255) / 255.0f;
    *g = ((packed >> 16) & 255) / 255.0f;
    *b = ((packed >> 8) & 255) / 255.0f;
    *a = ((packed & 255) / 255.0f) * (alpha / 255.0f);
}

// Build 6 vertices (two triangles, painter order) per command.
// Returns false with a named error on DL version mismatch or
// an unknown kind: the caller must surface it and fall back,
// never silently drop or guess. On success image_seeds[i] is
// the kind-5 texture seed of command i, or kNoImageSeed; a
// segmented draw splits only where that seed changes.
inline bool build_vertices(int dl_version,
                           const std::vector<Command> &commands,
                           std::vector<Vertex> *verts,
                           std::vector<long long> *image_seeds,
                           std::string *error) {
    verts->clear();
    image_seeds->clear();
    if (dl_version != kDlVersion) {
        if (error)
            *error = "unsupported DL version " +
                     std::to_string(dl_version) +
                     " (this shell implements " +
                     std::to_string(kDlVersion) + ")";
        return false;
    }
    verts->reserve(commands.size() * 6);
    image_seeds->reserve(commands.size());
    for (size_t i = 0; i < commands.size(); i++) {
        const Command &c = commands[i];
        if (c.kind < 0 || c.kind > 6) {
            if (error)
                *error = "unknown DL kind " + std::to_string(c.kind) +
                         " at command " + std::to_string(i);
            verts->clear();
            image_seeds->clear();
            return false;
        }
        Vertex base{};
        float x = (float)c.x, y = (float)c.y;
        float w = (float)c.w, h = (float)c.h;
        unpack_color(c.color, c.alpha, &base.r, &base.g, &base.b, &base.a);
        unpack_color(c.color2, c.alpha, &base.r2, &base.g2, &base.b2,
                     &base.a2);
        base.rx = x; base.ry = y; base.rw = w; base.rh = h;
        base.radius = (float)c.radius;
        base.kind = (float)c.kind;
        base.seed = (float)c.seed;
        base.pad = 0.0f;
        base.cx = (float)c.clip_x;
        base.cy = (float)c.clip_y;
        base.cw = (float)c.clip_w;
        base.ch = (float)c.clip_h;
        base.ma = (float)c.ma;
        base.mb = (float)c.mb;
        base.mc = (float)c.mc;
        base.md = (float)c.md;
        base.mtx = (float)c.mtx;
        base.mty = (float)c.mty;
        base.u0 = c.u0; base.v0 = c.v0; base.u1 = c.u1; base.v1 = c.v1;
        // Shadow quads grow by the blur so the SDF falloff has
        // room to fade; every other kind is exactly its rect.
        float pad = (c.kind == kKindShadow) ? (float)c.seed + 1.0f : 0.0f;
        float qx = x - pad, qy = y - pad, qw = w + pad * 2, qh = h + pad * 2;
        const float px[6] = {qx, qx + qw, qx, qx + qw, qx + qw, qx};
        const float py[6] = {qy, qy, qy + qh, qy, qy + qh, qy + qh};
        for (int k = 0; k < 6; k++) {
            Vertex v = base;
            v.x = px[k];
            v.y = py[k];
            verts->push_back(v);
        }
        image_seeds->push_back(c.kind == kKindImage ? c.seed : kNoImageSeed);
    }
    return true;
}

// Segment [first_cmd, end_cmd) runs sharing one image seed,
// painter order preserved. Shells map each run to one draw
// with that seed's texture bound (kNoImageSeed = keep any).
struct Segment {
    size_t first_cmd;
    size_t end_cmd;
    long long image_seed;
};

inline std::vector<Segment> image_segments(
    const std::vector<long long> &image_seeds) {
    std::vector<Segment> out;
    size_t i = 0;
    while (i < image_seeds.size()) {
        size_t j = i + 1;
        while (j < image_seeds.size() && image_seeds[j] == image_seeds[i])
            j++;
        out.push_back(Segment{i, j, image_seeds[i]});
        i = j;
    }
    return out;
}

} // namespace fusion_dl
