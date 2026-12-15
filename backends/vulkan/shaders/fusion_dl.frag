#version 450
// Fusion display-list fragment shader (Vulkan port of the GLES3
// shell shader). All DL v2 kinds 0..6 (docs/dl-spec.md):
// rect, gradient, SDF glyph, scroll fade, SDF shadow, decoded
// image, shaped cluster (packed RGBA atlas, colour emoji).
// gl_FragCoord origin is top-left in Vulkan, so the logical
// point is fragcoord/scale with no y flip (GLES flips).
layout(location = 0) in vec4 v_color;
layout(location = 1) in vec4 v_color2;
layout(location = 2) in vec4 v_rect;
layout(location = 3) in vec4 v_misc;
layout(location = 4) in vec4 v_clip;
layout(location = 5) in vec4 v_uv;

layout(push_constant) uniform Push {
    vec2 u_res;
    float u_scale;
    float u_offset_y;
    float u_logical_h;
    float u_pad;
} pc;

layout(set = 0, binding = 0) uniform sampler2D u_atlas;
layout(set = 0, binding = 1) uniform sampler2D u_image;
layout(set = 0, binding = 2) uniform sampler2D u_text;

layout(location = 0) out vec4 frag;

void main() {
    vec2 p = gl_FragCoord.xy / pc.u_scale;
    if (p.x < v_clip.x || p.y < v_clip.y ||
        p.x >= v_clip.x + v_clip.z || p.y >= v_clip.y + v_clip.w)
        discard;
    vec2 half_sz = v_rect.zw * 0.5;
    vec2 centre = v_rect.xy + half_sz;
    float radius = min(v_misc.x, min(half_sz.x, half_sz.y));
    vec2 q = abs(p - centre) - (half_sz - radius);
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
    if (v_misc.y < 3.5 || v_misc.y > 4.5) { if (d > 0.7) discard; }
    float aa = clamp(0.7 - d, 0.0, 1.0);
    if (v_misc.x < 0.5) aa = 1.0; /* square rects: no SDF fade */
    vec4 col = v_color;
    if (v_misc.y > 1.5 && v_misc.y < 2.5) { /* glyph: SDF atlas */
        float face = floor(v_misc.z / 128.0);
        float gi = clamp(mod(v_misc.z, 128.0), 32.0, 126.0) - 32.0;
        vec2 origin = vec2(mod(gi, 16.0) * 40.0,
                           (face * 6.0 + floor(gi / 16.0)) * 48.0);
        vec2 frac = clamp((p - v_rect.xy) / v_rect.zw, 0.0, 1.0);
        vec2 uv = (origin + 0.5 + frac * vec2(39.0, 47.0))
                  / vec2(640.0, 1152.0);
        float dist = (texture(u_atlas, uv).r * 15.0 - 7.5) / 5.0
                     + 0.04;
        float aa_w = max(fwidth(dist) * 0.5, 0.01);
        col.a *= smoothstep(-aa_w, aa_w, dist);
        if (col.a < 0.004) discard;
    } else if (v_misc.y > 2.5 && v_misc.y < 3.5) { /* scroll fade */
        float t = clamp((p.y - v_rect.y) / max(v_rect.w, 1.0), 0.0, 1.0);
        float f = (v_misc.z > 0.5) ? t : (1.0 - t);
        col.a *= clamp(f * 1.6, 0.0, 1.0);
    } else if (v_misc.y > 3.5 && v_misc.y < 4.5) { /* SDF shadow */
        float t = clamp(1.0 - d / max(v_misc.z, 1.0), 0.0, 1.0);
        aa = t * t * (3.0 - 2.0 * t);
        if (aa < 0.004) discard;
    } else if (v_misc.y > 5.5) { /* shaped cluster: RGBA atlas */
        vec2 frac = clamp((p - v_rect.xy) / v_rect.zw, 0.0, 1.0);
        vec2 uv = mix(v_uv.xy, v_uv.zw, frac);
        vec4 tex = texture(u_text, uv);
        if (tex.a < 0.004) discard;
        vec3 rgb = clamp(tex.rgb / max(tex.a, 0.004), 0.0, 1.0);
        float sat = max(rgb.r, max(rgb.g, rgb.b))
                  - min(rgb.r, min(rgb.g, rgb.b));
        col.rgb = mix(col.rgb, rgb, smoothstep(0.06, 0.18, sat));
        col.a *= tex.a;
    } else if (v_misc.y > 4.5) { /* decoded image, hue tint */
        vec2 uv = clamp((p - v_rect.xy) / v_rect.zw, 0.0, 1.0);
        vec4 tex = texture(u_image, uv);
        col = vec4(tex.rgb * v_color.rgb, tex.a * v_color.a);
    } else if (v_misc.y > 0.5) { /* gradient + checker */
        vec2 lpos = p - v_rect.xy;
        float t = (lpos.x + lpos.y) / max(v_rect.z + v_rect.w, 1.0);
        col = mix(v_color, v_color2, clamp(t, 0.0, 1.0));
        float phase = mod(v_misc.z, 8.0);
        vec2 cell = floor((lpos + phase) / 8.0);
        if (mod(cell.x + cell.y, 2.0) > 0.5) col.rgb *= 0.78;
    }
    frag = vec4(col.rgb, col.a * aa);
}
