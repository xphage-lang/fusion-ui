// fusion_dl.wgsl -- Fusion display-list shader for WebGPU.
//
// WGSL port of Fusion's own GLES3 shell shader (the same port
// backends/vulkan/shaders/fusion_dl.{vert,frag} made for
// Vulkan). All DL v2 kinds 0..6 (docs/dl-spec.md): rect,
// gradient, SDF glyph, scroll fade, SDF shadow, decoded
// image, shaped cluster (packed RGBA atlas, colour emoji).
// No copied code.
//
// Coordinate notes: WebGPU clip-space y points UP (like GLES,
// unlike Vulkan), so the vertex y term is negated; fragment
// @builtin(position) origin is top-left (like Vulkan), so the
// logical point is position.xy / scale with no y flip.
//
// WGSL uniform-control-flow rule: textureSample may not sit
// inside the per-kind branch or after a discard, so all three
// textures are sampled unconditionally first and the kind
// branch only selects among the results. The pixels are the
// same as the GLSL original; the extra samples are the cost.

struct Push {
    res: vec2<f32>,
    scale: f32,
    offset_y: f32,
    logical_h: f32,
    pad: f32,
};

@group(0) @binding(0) var u_atlas: texture_2d<f32>;
@group(0) @binding(1) var u_image: texture_2d<f32>;
@group(0) @binding(2) var u_text: texture_2d<f32>;
@group(0) @binding(3) var u_sampler: sampler;
@group(0) @binding(4) var<uniform> pc: Push;

struct VsIn {
    @location(0) a_pos: vec2<f32>,
    @location(1) a_color: vec4<f32>,
    @location(2) a_color2: vec4<f32>,
    @location(3) a_rect: vec4<f32>,
    @location(4) a_misc: vec4<f32>,
    @location(5) a_clip: vec4<f32>,
    @location(6) a_mat0: vec2<f32>,
    @location(7) a_mat1: vec2<f32>,
    @location(8) a_trans: vec2<f32>,
    @location(9) a_uv: vec4<f32>,
};

struct VsOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) v_color: vec4<f32>,
    @location(1) v_color2: vec4<f32>,
    @location(2) v_rect: vec4<f32>,
    @location(3) v_misc: vec4<f32>,
    @location(4) v_clip: vec4<f32>,
    @location(5) v_uv: vec4<f32>,
};

@vertex
fn vs_main(in: VsIn) -> VsOut {
    var out: VsOut;
    let screen = vec2<f32>(
        in.a_mat0.x * in.a_pos.x + in.a_mat1.x * in.a_pos.y + in.a_trans.x,
        in.a_mat0.y * in.a_pos.x + in.a_mat1.y * in.a_pos.y + in.a_trans.y);
    let dev = vec2<f32>(screen.x, screen.y + pc.offset_y) * pc.scale;
    let ndc = dev / pc.res * 2.0 - 1.0;
    out.pos = vec4<f32>(ndc.x, -ndc.y, 0.0, 1.0);
    out.v_color = in.a_color;
    out.v_color2 = in.a_color2;
    out.v_rect = in.a_rect + vec4<f32>(0.0, pc.offset_y, 0.0, 0.0);
    out.v_misc = in.a_misc;
    out.v_clip = in.a_clip + vec4<f32>(0.0, pc.offset_y, 0.0, 0.0);
    out.v_uv = in.a_uv;
    return out;
}

@fragment
fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
    let p = in.pos.xy / pc.scale;
    let rect_wh = max(in.v_rect.zw, vec2<f32>(1.0, 1.0));
    let frac = clamp((p - in.v_rect.xy) / rect_wh,
                     vec2<f32>(0.0, 0.0), vec2<f32>(1.0, 1.0));

    // SDF glyph atlas UV (seed = face*128+code, half-texel inset).
    let face = floor(in.v_misc.z / 128.0);
    let gi = clamp(in.v_misc.z % 128.0, 32.0, 126.0) - 32.0;
    let origin = vec2<f32>((gi % 16.0) * 40.0,
                           (face * 6.0 + floor(gi / 16.0)) * 48.0);
    let glyph_uv = (origin + 0.5 + frac * vec2<f32>(39.0, 47.0))
                   / vec2<f32>(640.0, 1152.0);
    let text_uv = mix(in.v_uv.xy, in.v_uv.zw, frac);

    // Unconditional samples (uniform control flow, see header).
    let atlas_tex = textureSample(u_atlas, u_sampler, glyph_uv);
    let image_tex = textureSample(u_image, u_sampler, frac);
    let text_tex = textureSample(u_text, u_sampler, text_uv);
    // Glyph SDF distance + AA width: fwidth is a derivative,
    // so it too must be evaluated in uniform control flow,
    // before the per-kind branch and any discard.
    let glyph_dist = (atlas_tex.r * 15.0 - 7.5) / 5.0 + 0.04;
    let glyph_aa_w = max(fwidth(glyph_dist) * 0.5, 0.01);

    if (p.x < in.v_clip.x || p.y < in.v_clip.y ||
        p.x >= in.v_clip.x + in.v_clip.z ||
        p.y >= in.v_clip.y + in.v_clip.w) {
        discard;
    }
    let half_sz = in.v_rect.zw * 0.5;
    let centre = in.v_rect.xy + half_sz;
    let radius = min(in.v_misc.x, min(half_sz.x, half_sz.y));
    let q = abs(p - centre) - (half_sz - radius);
    let d = length(max(q, vec2<f32>(0.0, 0.0)))
          + min(max(q.x, q.y), 0.0) - radius;
    let kind = in.v_misc.y;
    if (kind < 3.5 || kind > 4.5) {
        if (d > 0.7) { discard; }
    }
    var aa = clamp(0.7 - d, 0.0, 1.0);
    if (in.v_misc.x < 0.5) { aa = 1.0; } // square rects: no SDF fade
    var col = in.v_color;
    if (kind > 1.5 && kind < 2.5) {
        // Glyph: SDF atlas, 1px AA transition + stem bias.
        col.a *= smoothstep(-glyph_aa_w, glyph_aa_w, glyph_dist);
        if (col.a < 0.004) { discard; }
    } else if (kind > 2.5 && kind < 3.5) {
        // Scroll edge fade.
        let t = clamp((p.y - in.v_rect.y) / max(in.v_rect.w, 1.0),
                      0.0, 1.0);
        var f = 1.0 - t;
        if (in.v_misc.z > 0.5) { f = t; }
        col.a *= clamp(f * 1.6, 0.0, 1.0);
    } else if (kind > 3.5 && kind < 4.5) {
        // SDF shadow: seed = blur radius.
        let t = clamp(1.0 - d / max(in.v_misc.z, 1.0), 0.0, 1.0);
        aa = t * t * (3.0 - 2.0 * t);
        if (aa < 0.004) { discard; }
    } else if (kind > 5.5) {
        // Shaped cluster: premultiplied RGBA atlas. Monochrome
        // clusters take the DL colour; saturated colour-emoji
        // RGB is kept (same saturation test as Android).
        if (text_tex.a < 0.004) { discard; }
        let rgb = clamp(text_tex.rgb / max(text_tex.a, 0.004),
                        vec3<f32>(0.0, 0.0, 0.0),
                        vec3<f32>(1.0, 1.0, 1.0));
        let sat = max(rgb.r, max(rgb.g, rgb.b))
                - min(rgb.r, min(rgb.g, rgb.b));
        col = vec4<f32>(mix(col.rgb, rgb, smoothstep(0.06, 0.18, sat)),
                        col.a * text_tex.a);
    } else if (kind > 4.5) {
        // Decoded image, v_color = hue tint.
        col = vec4<f32>(image_tex.rgb * in.v_color.rgb,
                        image_tex.a * in.v_color.a);
    } else if (kind > 0.5) {
        // Gradient + checker (procedural image).
        let lpos = p - in.v_rect.xy;
        let t = (lpos.x + lpos.y) / max(in.v_rect.z + in.v_rect.w, 1.0);
        col = mix(in.v_color, in.v_color2, clamp(t, 0.0, 1.0));
        let phase = in.v_misc.z % 8.0;
        let cell = floor((lpos + phase) / 8.0);
        if ((cell.x + cell.y) % 2.0 > 0.5) {
            col = vec4<f32>(col.rgb * 0.78, col.a);
        }
    }
    return vec4<f32>(col.rgb, col.a * aa);
}
