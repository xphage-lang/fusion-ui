#version 450
// Fusion display-list vertex shader (Vulkan port of the GLES3
// shell shader in android/app/src/main/cpp/shell.cpp.inc).
// Vertex layout is the shell GpuVert: locations 0..9, 32 floats.
// Vulkan NDC y points down the framebuffer, so unlike GLES the
// y term is NOT negated: logical (0,0) is top-left in both.
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec4 a_color;
layout(location = 2) in vec4 a_color2;
layout(location = 3) in vec4 a_rect;
layout(location = 4) in vec4 a_misc;
layout(location = 5) in vec4 a_clip;
layout(location = 6) in vec2 a_mat0;
layout(location = 7) in vec2 a_mat1;
layout(location = 8) in vec2 a_trans;
layout(location = 9) in vec4 a_uv;

layout(push_constant) uniform Push {
    vec2 u_res;
    float u_scale;
    float u_offset_y;
    float u_logical_h;
    float u_pad;
} pc;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec4 v_color2;
layout(location = 2) out vec4 v_rect;
layout(location = 3) out vec4 v_misc;
layout(location = 4) out vec4 v_clip;
layout(location = 5) out vec4 v_uv;

void main() {
    vec2 screen = vec2(a_mat0.x * a_pos.x + a_mat1.x * a_pos.y + a_trans.x,
                       a_mat0.y * a_pos.x + a_mat1.y * a_pos.y + a_trans.y);
    vec2 dev = vec2(screen.x, screen.y + pc.u_offset_y) * pc.u_scale;
    vec2 ndc = dev / pc.u_res * 2.0 - 1.0;
    gl_Position = vec4(ndc.x, ndc.y, 0.0, 1.0);
    v_color = a_color;
    v_color2 = a_color2;
    v_rect = a_rect + vec4(0.0, pc.u_offset_y, 0.0, 0.0);
    v_misc = a_misc;
    v_clip = a_clip + vec4(0.0, pc.u_offset_y, 0.0, 0.0);
    v_uv = a_uv;
}
