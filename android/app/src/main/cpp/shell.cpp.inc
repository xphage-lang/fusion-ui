// shell.cpp.inc -- Fusion UI Android shell (thin platform layer).
//
// This file is APPENDED to the C++ the XPhage transpiler emits for
// android/app_xp/main.xp + the engine modules (see build-apk.sh),
// because the transpiler emits one translation unit with no
// header. It therefore sees the engine types (Fusion, app_*
// pulses) directly. The generated `int main` is renamed away by
// the build script; the GLSurfaceView renderer JNI below is
// the real entry (regular Activity, NOT NativeActivity:
// NativeActivity windows never reliably raised Gboard).
//
// The shell owns ONLY: GLSurfaceView GLES3 drawing, turning
// the engine display list (dl_* arrays) into GPU triangles, and
// forwarding touch / hardware keys / clock into the XPhage app.
// All layout, widgets, hit-testing and paint decisions are the
// XPhage engine's. One draw call per scene (app + keyboard
// overlay); rounded corners and drop shadows are SDFs in the
// fragment shader, each command carries the engine transform
// matrix (rotate/scale/translate), scroll/text clipping is a
// per-command clip rect discard, the procedural image is a
// gradient+checker shader command and decoded PNG/JPEG/BMP
// assets sample an uploaded texture -- matching the software
// oracle's pixels by construction.
//
// The Java bridge (FusionActivity, the only Java in the app)
// owns the system IME editor and the AccessibilityNodeProvider;
// it talks to this shell through JNI. Bridge calls arrive on the
// UI thread, so they are queued and applied on the frame thread;
// the accessibility tree + field state are snapshotted after
// each frame for the bridge to read. When the bridge is active
// the system keyboard (Gboard) is the ONLY keyboard --
// there is no engine-scene keyboard.
#include <android/log.h>
#include <GLES3/gl3.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <jni.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "FusionUI", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FusionUI", __VA_ARGS__)

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* One GPU vertex: layout-space pos, colours, command rect, misc
 * (radius, kind, seed, unused), clip rect, and the command
 * affine (ma, mb, mc, md, mtx, mty: screen = M * pos + t). */
struct GpuVert {
    float x, y;
    float r, g, b, a;
    float r2, g2, b2, a2;
    float rx, ry, rw, rh;
    float radius, kind, seed, pad;
    float cx, cy, cw, ch;
    float ma, mb, mc, md, mtx, mty;
    /* Packed shaped-atlas UV rect (u0, v0, u1, v1); zero for
     * non-text commands. */
    float u0, v0, u1, v1;
};

static const char *VERT_SRC =
    "#version 300 es\n"
    "layout(location=0) in vec2 a_pos;\n"
    "layout(location=1) in vec4 a_color;\n"
    "layout(location=2) in vec4 a_color2;\n"
    "layout(location=3) in vec4 a_rect;\n"
    "layout(location=4) in vec4 a_misc;\n"
    "layout(location=5) in vec4 a_clip;\n"
    "layout(location=6) in vec2 a_mat0;\n"
    "layout(location=7) in vec2 a_mat1;\n"
    "layout(location=8) in vec2 a_trans;\n"
    "layout(location=9) in vec4 a_uv;\n"
    "uniform vec2 u_res;\n"
    "uniform float u_scale;\n"
    "uniform float u_offset_y;\n"
    "out vec4 v_color;\n"
    "out vec4 v_color2;\n"
    "out vec4 v_rect;\n"
    "out vec4 v_misc;\n"
    "out vec4 v_clip;\n"
    "out vec2 v_local;\n"
    "out vec4 v_uv;\n"
    "void main() {\n"
    "  vec2 screen = vec2(a_mat0.x * a_pos.x + a_mat1.x * a_pos.y + a_trans.x,\n"
    "                     a_mat0.y * a_pos.x + a_mat1.y * a_pos.y + a_trans.y);\n"
    "  vec2 dev = vec2(screen.x, screen.y + u_offset_y) * u_scale;\n"
    "  vec2 ndc = dev / u_res * 2.0 - 1.0;\n"
    "  gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);\n"
    "  v_color = a_color;\n"
    "  v_color2 = a_color2;\n"
    "  v_rect = a_rect + vec4(0.0, u_offset_y, 0.0, 0.0);\n"
    "  v_misc = a_misc;\n"
    "  v_clip = a_clip + vec4(0.0, u_offset_y, 0.0, 0.0);\n"
    "  v_local = a_pos;\n"
    "  v_uv = a_uv;\n"
    "}\n";

static const char *FRAG_SRC =
    "#version 300 es\n"
    /* highp must match the vertex shader: u_scale is declared in
     * both stages, and mismatched precision qualifiers for a
     * shared uniform are a link error (black screen, 2026-12-14
     * phone proof). */
    "precision highp float;\n"
    "in vec4 v_color;\n"
    "in vec4 v_color2;\n"
    "in vec4 v_rect;\n"
    "in vec4 v_misc;\n"
    "in vec4 v_clip;\n"
    "in vec2 v_local;\n"
    "in vec4 v_uv;\n"
    "uniform float u_scale;\n"
    "uniform float u_logical_h;\n"
    "uniform sampler2D u_atlas;\n"
    "uniform sampler2D u_image;\n"
    "uniform sampler2D u_text;\n"
    "out vec4 frag;\n"
    "void main() {\n"
    "  vec2 p = vec2(gl_FragCoord.x / u_scale,\n"
    "                u_logical_h - gl_FragCoord.y / u_scale);\n"
    "  if (p.x < v_clip.x || p.y < v_clip.y ||\n"
    "      p.x >= v_clip.x + v_clip.z || p.y >= v_clip.y + v_clip.w)\n"
    "    discard;\n"
    "  vec2 half_sz = v_rect.zw * 0.5;\n"
    "  vec2 centre = v_rect.xy + half_sz;\n"
    "  float radius = min(v_misc.x, min(half_sz.x, half_sz.y));\n"
    "  vec2 q = abs(p - centre) - (half_sz - radius);\n"
    "  float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;\n"
    "  if (v_misc.y < 3.5 || v_misc.y > 4.5) { if (d > 0.7) discard; }\n"
    "  float aa = clamp(0.7 - d, 0.0, 1.0);\n"
    "  if (v_misc.x < 0.5) aa = 1.0;\n" /* square rects (glyph runs): no SDF fade, match oracle */
    "  vec4 col = v_color;\n"
    "  if (v_misc.y > 1.5 && v_misc.y < 2.5) {\n" /* glyph: SDF atlas, seed = face*128+code */
    "    float face = floor(v_misc.z / 128.0);\n"
    "    float gi = clamp(mod(v_misc.z, 128.0), 32.0, 126.0) - 32.0;\n"
    /* Half-texel inset: sample texel centres, never the cell
     * boundary (the old uv averaged the neighbouring glyph's
     * edge texels in and shifted every glyph half a texel --
     * 1.5 physical px at phone scale 3, a visible softness). */
    "    vec2 origin = vec2(mod(gi, 16.0) * 40.0,"
    "                       (face * 6.0 + floor(gi / 16.0)) * 48.0);\n"
    "    vec2 frac = clamp((p - v_rect.xy) / v_rect.zw, 0.0, 1.0);\n"
    "    vec2 uv = (origin + 0.5 + frac * vec2(39.0, 47.0))"
    "              / vec2(640.0, 1152.0);\n"
    "    float dist = (texture(u_atlas, uv).r * 15.0 - 7.5) / 5.0"
    "                 + 0.04;\n"
    /* One physical pixel of AA transition, not two: the old
     * +-fwidth window spread the edge over 2px and thinned
     * stems to grey. +0.04 logical px bias compensates
     * sRGB-space blending, matching native text weight. */
    "    float aa_w = max(fwidth(dist) * 0.5, 0.01);\n"
    "    col.a *= smoothstep(-aa_w, aa_w, dist);\n"
    "    if (col.a < 0.004) discard;\n"
    "  } else if (v_misc.y > 2.5 && v_misc.y < 3.5) {\n" /* scroll edge fade: opaque mask first, then dissolve (no ghost rows) */
    "    float t = clamp((p.y - v_rect.y) / max(v_rect.w, 1.0), 0.0, 1.0);\n"
    "    float f = (v_misc.z > 0.5) ? t : (1.0 - t);\n"
    "    col.a *= clamp(f * 1.6, 0.0, 1.0);\n"
    "  } else if (v_misc.y > 3.5 && v_misc.y < 4.5) {\n" /* SDF shadow: seed = blur */
    "    float t = clamp(1.0 - d / max(v_misc.z, 1.0), 0.0, 1.0);\n"
    "    aa = t * t * (3.0 - 2.0 * t);\n"
    "    if (aa < 0.004) discard;\n"
    "  } else if (v_misc.y > 5.5) {\n" /* shaped cluster: packed RGBA atlas (P2 colour emoji) */
    "    vec2 frac = clamp((p - v_rect.xy) / v_rect.zw, 0.0, 1.0);\n"
    "    vec2 uv = mix(v_uv.xy, v_uv.zw, frac);\n"
    /* Atlas texels are premultiplied RGBA. Monochrome clusters
     * rasterise white (unpremultiplied rgb = white, saturation
     * ~0) and take the DL text colour; colour emoji carry
     * saturated RGB and keep it. Grey/white emoji parts take
     * the tint -- stated limit of the saturation test. */
    "    vec4 tex = texture(u_text, uv);\n"
    "    if (tex.a < 0.004) discard;\n"
    "    vec3 rgb = clamp(tex.rgb / max(tex.a, 0.004), 0.0, 1.0);\n"
    "    float sat = max(rgb.r, max(rgb.g, rgb.b))\n"
    "              - min(rgb.r, min(rgb.g, rgb.b));\n"
    "    col.rgb = mix(col.rgb, rgb, smoothstep(0.06, 0.18, sat));\n"
    "    col.a *= tex.a;\n"
    "  } else if (v_misc.y > 4.5) {\n" /* decoded image texture, v_color = hue tint */
    "    vec2 uv = clamp((p - v_rect.xy) / v_rect.zw, 0.0, 1.0);\n"
    "    vec4 tex = texture(u_image, uv);\n"
    "    col = vec4(tex.rgb * v_color.rgb, tex.a * v_color.a);\n"
    "  } else if (v_misc.y > 0.5) {\n" /* gradient + checker image */
    "    vec2 lpos = p - v_rect.xy;\n"
    "    float t = (lpos.x + lpos.y) / max(v_rect.z + v_rect.w, 1.0);\n"
    "    col = mix(v_color, v_color2, clamp(t, 0.0, 1.0));\n"
    "    float phase = mod(v_misc.z, 8.0);\n"
    "    vec2 cell = floor((lpos + phase) / 8.0);\n"
    "    if (mod(cell.x + cell.y, 2.0) > 0.5) col.rgb *= 0.78;\n"
    "  }\n"
    "  frag = vec4(col.rgb, col.a * aa);\n"
    "}\n";

struct Shell {
    int32_t width = 0, height = 0;
    bool has_window = false;
    GLuint program = 0, vbo = 0, atlas = 0;
    /* Multi-asset texture cache (P1-5): one GPU texture per
     * DL image seed (-2 decoded, 1000+asset cached), LRU
     * eviction under a byte budget mirroring the engine
     * resource cache. Cleared wholesale on context loss --
     * texture ids from a dead context are invalid. */
    struct ImageTex {
        GLuint tex = 0;
        long long w = 0, h = 0, hash = 0;
        long last_used = 0;
    };
    std::map<long long, ImageTex> image_texes;
    long long image_tex_bytes = 0;
    static const long long IMAGE_TEX_BUDGET = 67108864LL;
    GLint u_res = -1, u_scale = -1, u_offset_y = -1, u_logical_h = -1, u_atlas = -1, u_image = -1, u_text = -1;
    /* Packed dynamic shaped-glyph atlas (P0-3, RGBA since
     * P2): ONE texture, shelf-packed premultiplied-RGBA
     * cluster bitmaps rasterised by Java Paint (HarfBuzz
     * shaping + FreeType) at natural size, LRU eviction with
     * a free-rect list under an entry budget. Colour emoji
     * keep their RGB; monochrome clusters are white and the
     * shader tints them. All shaped text in a frame binds
     * this texture once. Cleared on new GL context. */
    GLuint text_atlas = 0;
    static const int TEXT_ATLAS_W = 2048;
    static const int TEXT_ATLAS_H = 1024;
    static const size_t TEXT_ATLAS_MAX_ENTRIES = 1024;
    struct TextEntry {
        int x, y, w, h, pad;
        float adv_px, ascent_px;
        long last_used;
    };
    std::map<std::string, TextEntry> text_entries;
    struct FreeRect { int x, y, w, h; };
    std::vector<FreeRect> text_free;
    int shelf_x = 0, shelf_y = 0, shelf_h = 0;
    long text_binds_last = 0;
    long text_cmds_last = 0;
    /* Logical canvas: 360 wide, height follows aspect. */
    int logical_w = 360;
    int logical_h = 800;
    float scale = 2.0f;
    Fusion *engine = nullptr;
    bool engine_built = false;
    double start_time = 0;
    double last_frame = 0;
    double ema_ms = 0;
    long frames = 0;
    long last_fps_push = 0;
    long long last_cmds = 0;
    bool logged_gl = false;
    /* No inset offset: the Activity content view already sits
     * BELOW the status bar (not edge-to-edge), so the title
     * can never overlap the clock/icons. */
    int inset_top_px = 0;
    int inset_bottom_px = 0;
    bool insets_dirty = false;
    /* Scene pan for Gboard (adjustNothing): pixels the scene
     * shifts UP so the focused field clears the keyboard.
     * Written on the GL thread (bridge queue), read on the UI
     * thread for pointer conversion -- hence atomic. Drawing
     * uses it as a negative u_offset_y; the scene itself is
     * never rebuilt or relaid out for the keyboard. */
    std::atomic<int> pan_px{0};
    /* Vulkan backend (backends/vulkan, selectable, GLES3 is
     * the default + fallback): when true, shaped-cluster
     * rasterisation queues RGBA subimage uploads here instead
     * of touching GL, and the Vulkan shell drains them into
     * its packed atlas texture before presenting. */
    bool vulkan_mode = false;
    struct TextUpload {
        int x, y, w, h;
        std::vector<unsigned char> rgba;
    };
    std::vector<TextUpload> text_uploads;
};


/* ---- Java bridge (system IME + accessibility) ----
 * Commands queue from the UI thread; snapshots publish back.
 * The engine itself is only touched on the frame thread. */
struct BridgeCmd {
    int type;
    std::string text;
    long long a = 0, b = 0;
};
enum {
    BRIDGE_SET_ACTIVE = 1, BRIDGE_IME_BEGIN, BRIDGE_IME_UPDATE,
    BRIDGE_IME_COMMIT, BRIDGE_IME_CANCEL, BRIDGE_IME_SET_TEXT,
    BRIDGE_IME_DELETE, BRIDGE_A11Y_ACTION, BRIDGE_UNFOCUS,
    BRIDGE_IME_VISIBLE, BRIDGE_FOCUS_FIELD, BRIDGE_INSETS,
    BRIDGE_IME_PAN,
    BRIDGE_POINTER, BRIDGE_KEY, BRIDGE_CLIPBOARD_SYNC,
    BRIDGE_LONG_PRESS, BRIDGE_POINTER_ID, BRIDGE_STORE_PROVIDE,
    BRIDGE_LIFECYCLE
};
static std::mutex g_bridge_mu;
static std::vector<BridgeCmd> g_bridge_queue;
static std::string g_a11y_snapshot;
static std::string g_field_text;
static bool g_field_focused = false;
/* Engine theme background (RGBA packed), published each frame
 * so Java can paint system bars in the app theme instead of
 * flashing dark bars around a light scene. */
static long long g_theme_bg = 0x0D0D1AFFLL;
static std::vector<std::string> g_hooks_out;
static bool g_ime_bridge_active = false;
/* True only when the SYSTEM keyboard is actually on screen
 * (window-insets report from Java). Until then the engine
 * keyboard exists any more; visibility only gates retries. */
static bool g_system_ime_visible = false;
/* Persisted app blob from Java (app-private storage, P1-7),
 * handed to app_store_restore once after the first build. */
static std::string g_store_blob;
static bool g_store_restored = false;

static void bridge_push(int type, const std::string &text,
                        long long a, long long b) {
    std::lock_guard<std::mutex> lock(g_bridge_mu);
    g_bridge_queue.push_back(BridgeCmd{type, text, a, b});
}

static GLuint compile_shader(GLenum type, const char *src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char buf[512];
        glGetShaderInfoLog(sh, sizeof(buf), nullptr, buf);
        LOGE("shader compile failed: %s", buf);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

static bool shell_init_gl(Shell *s) {
    /* GLSurfaceView owns EGL/context/surface; we only build
     * our program. Called on every onSurfaceCreated: GL
     * object ids from a dead context are invalid. */
    s->program = 0; s->vbo = 0; s->atlas = 0;
    s->image_texes.clear();
    s->image_tex_bytes = 0;
    GLuint vs = compile_shader(GL_VERTEX_SHADER, VERT_SRC);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, FRAG_SRC);
    if (!vs || !fs) return false;
    s->program = glCreateProgram();
    glAttachShader(s->program, vs);
    glAttachShader(s->program, fs);
    glLinkProgram(s->program);
    GLint linked = 0;
    glGetProgramiv(s->program, GL_LINK_STATUS, &linked);
    glDeleteShader(vs);
    glDeleteShader(fs);
    if (!linked) { char buf[512]; glGetProgramInfoLog(s->program, sizeof(buf), nullptr, buf); LOGE("program link failed: %s", buf); return false; }
    s->u_res = glGetUniformLocation(s->program, "u_res");
    s->u_scale = glGetUniformLocation(s->program, "u_scale");
    s->u_offset_y = glGetUniformLocation(s->program, "u_offset_y");
    s->u_logical_h = glGetUniformLocation(s->program, "u_logical_h");
    s->u_atlas = glGetUniformLocation(s->program, "u_atlas");
    s->u_image = glGetUniformLocation(s->program, "u_image");
    s->u_text = glGetUniformLocation(s->program, "u_text");
    s->text_atlas = 0;
    s->text_entries.clear();
    s->text_free.clear();
    s->shelf_x = 0; s->shelf_y = 0; s->shelf_h = 0;
    glGenBuffers(1, &s->vbo);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (!s->logged_gl) {
        LOGI("GL_VENDOR=%s GL_RENDERER=%s GL_VERSION=%s surface=%dx%d",
             glGetString(GL_VENDOR), glGetString(GL_RENDERER),
             glGetString(GL_VERSION), s->width, s->height);
        s->logged_gl = true;
    }
    LOGI("GLES3 program initialised: %dx%d", s->width, s->height);
    return true;
}

static void shell_term_gl(Shell *s) {
    s->program = 0; s->vbo = 0; s->atlas = 0;
    s->image_texes.clear();
    s->image_tex_bytes = 0;
    s->text_atlas = 0; s->text_entries.clear(); s->text_free.clear();
    s->has_window = false;
}

/* (Re)build the XPhage scenes for the current surface aspect. */
static void shell_build_scenes(Shell *s) {
    s->scale = (float)s->width / (float)s->logical_w;
    if (s->scale < 0.5f) s->scale = 0.5f;
    int avail_h = s->height - s->inset_top_px - s->inset_bottom_px;
    if (avail_h < 320) avail_h = s->height;
    int lh = (int)((float)avail_h / s->scale + 0.5f);
    /* No independent 480..960 clamp: clamping logical_h away
     * from height/scale made vertex and fragment mappings
     * disagree, squashing/clipping all text whenever a
     * transient surface size (screenshot shrink animation,
     * system-bar change) crossed the clamp (phone report
     * 2026-12-15). Logical size must track the surface. */
    if (lh < 240) lh = 240;
    s->logical_h = lh;
    std::string saved_field;
    bool saved_focus = false;
    if (s->engine) {
        saved_field = app_field_text(*s->engine);
        saved_focus = app_field_focused(*s->engine) != 0;
    }
    if (s->engine) {
        /* Resize in place: deleting the engine on every
         * surface change (screenshot, rotation, bar toggle)
         * lost caret/scroll/selection and restored the field
         * caret-to-end. Scene rebuild keeps glue state. */
        fusion_resize(*s->engine, s->logical_w, s->logical_h);
    } else {
        s->engine = new Fusion(fusion_new(s->logical_w, s->logical_h));
    }
    app_build(*s->engine);
    if (!saved_field.empty() || saved_focus)
        app_restore_field(*s->engine, saved_field, saved_focus ? 1 : 0);
    if (!g_store_restored && !g_store_blob.empty()) {
        g_store_restored = true;
        app_store_restore(*s->engine, g_store_blob);
        LOGI("store restored: %zu bytes", g_store_blob.size());
    }
    /* SDF glyph atlas texture from the engine font table:
     * 16 cols x 6 rows per face, 4 faces stacked (Inter
     * Regular/Medium/SemiBold + mono), 40x48 distance texels
     * per glyph (2 per logical px, spread +-1.5px), linear
     * filtering + shader smoothstep = crisp text at phone
     * scale. */
    if (!s->atlas && !s->vulkan_mode) {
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
        glGenTextures(1, &s->atlas);
        glBindTexture(GL_TEXTURE_2D, s->atlas);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, AW, AH, 0, GL_RED,
                     GL_UNSIGNED_BYTE, tex.data());
        LOGI("glyph atlas uploaded: %dx%d", AW, AH);
    }
    s->engine_built = true;
    LOGI("XPhage engine scene built: logical %dx%d scale %.2f",
         s->logical_w, s->logical_h, s->scale);
}

static void unpack(long long packed, long long alpha,
                   float *r, float *g, float *b, float *a) {
    *r = ((packed >> 24) & 255) / 255.0f;
    *g = ((packed >> 16) & 255) / 255.0f;
    *b = ((packed >> 8) & 255) / 255.0f;
    *a = ((packed & 255) / 255.0f) * (alpha / 255.0f);
}

/* JNI helpers defined below; the GL thread env + activity class
 * are captured in nativeDrawFrame for the shaped-text atlas. */
static jstring jni_from_utf8(JNIEnv *env, const std::string &utf8);
static JNIEnv *g_gl_env = nullptr;
static jclass g_activity_class = nullptr;
static jmethodID g_render_cluster = nullptr;
static jmethodID g_measure_run = nullptr;

/* Decode DL_TEXT seed (docs/dl-spec.md v2). */
static void shell_text_style(long long seed, int *milli, int *weight,
                             int *family, int *font_id) {
    *milli = (int)(seed % 10000);
    if (*milli <= 0) *milli = 1000;
    long long style = seed / 10000;
    int wc = (int)(style % 4);
    *weight = 400 + wc * 100;
    *family = (int)((style / 4) % 2);
    *font_id = (int)(style / 8);
}

static bool shell_ensure_text_atlas(Shell *s) {
    if (s->vulkan_mode) return true; /* Vulkan shell owns its atlas */
    if (s->text_atlas) return true;
    glGenTextures(1, &s->text_atlas);
    glBindTexture(GL_TEXTURE_2D, s->text_atlas);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    std::vector<unsigned char> zeros(
        (size_t)Shell::TEXT_ATLAS_W * Shell::TEXT_ATLAS_H * 4, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, Shell::TEXT_ATLAS_W,
                 Shell::TEXT_ATLAS_H, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 zeros.data());
    LOGI("packed shaped RGBA atlas created: %dx%d",
         Shell::TEXT_ATLAS_W, Shell::TEXT_ATLAS_H);
    return true;
}

/* Allocate a w*h cell: free-rect first-fit, else shelf pack,
 * else evict the LRU entry (never one used this frame) and
 * retry. Returns false only if the bitmap exceeds the atlas. */
static bool shell_atlas_alloc(Shell *s, int w, int h, int *ox, int *oy) {
    if (w > Shell::TEXT_ATLAS_W || h > Shell::TEXT_ATLAS_H) return false;
    for (int attempt = 0; attempt < 4096; attempt++) {
        for (size_t i = 0; i < s->text_free.size(); i++) {
            Shell::FreeRect r = s->text_free[i];
            if (w <= r.w && h <= r.h) {
                *ox = r.x; *oy = r.y;
                s->text_free.erase(s->text_free.begin() + (long)i);
                if (r.w - w > 8)
                    s->text_free.push_back({r.x + w, r.y, r.w - w, h});
                if (r.h - h > 8)
                    s->text_free.push_back({r.x, r.y + h, r.w, r.h - h});
                return true;
            }
        }
        if (s->shelf_x + w > Shell::TEXT_ATLAS_W) {
            s->shelf_y += s->shelf_h;
            s->shelf_x = 0;
            s->shelf_h = 0;
        }
        if (s->shelf_y + h <= Shell::TEXT_ATLAS_H) {
            *ox = s->shelf_x; *oy = s->shelf_y;
            s->shelf_x += w;
            if (h > s->shelf_h) s->shelf_h = h;
            return true;
        }
        /* Atlas full: evict LRU entry not used this frame. */
        auto lru = s->text_entries.end();
        for (auto it = s->text_entries.begin();
             it != s->text_entries.end(); ++it) {
            if (it->second.last_used >= s->frames) continue;
            if (lru == s->text_entries.end() ||
                it->second.last_used < lru->second.last_used)
                lru = it;
        }
        if (lru == s->text_entries.end()) return false;
        s->text_free.push_back({lru->second.x, lru->second.y,
                                lru->second.w, lru->second.h});
        s->text_entries.erase(lru);
    }
    return false;
}

/* Ensure a packed-atlas entry for one shaped cluster at its
 * natural size. Key includes style so weights/fonts never
 * share a bitmap. Returns nullptr on rasterise failure. */
static const Shell::TextEntry *shell_text_entry(
        Shell *s, const std::string &cluster, long long seed) {
    int milli, weight, family, font_id;
    shell_text_style(seed, &milli, &weight, &family, &font_id);
    std::string key = cluster + "|" + std::to_string(seed) + "|" +
                      std::to_string((int)(s->scale * 100));
    auto it = s->text_entries.find(key);
    if (it != s->text_entries.end()) {
        it->second.last_used = s->frames;
        return &it->second;
    }
    if (!g_gl_env || !g_activity_class || !g_render_cluster ||
        !g_measure_run) {
        /* Never silent: a missing bridge method once made all
         * shaped text invisible (wrong JNI signature, phone
         * report 2026-12-15). Log once, loudly. */
        static bool logged = false;
        if (!logged) {
            logged = true;
            LOGE("shaped text bridge missing (render=%p measure=%p): "
                 "non-ASCII text will not paint",
                 (void *)g_render_cluster, (void *)g_measure_run);
        }
        return nullptr;
    }
    float text_size_px = 16.0f * (milli / 1000.0f) * s->scale;
    jstring jtext = jni_from_utf8(g_gl_env, cluster);
    jintArray metrics = (jintArray)g_gl_env->CallStaticObjectMethod(
        g_activity_class, g_measure_run, jtext, text_size_px,
        weight, family, font_id);
    if (!metrics || g_gl_env->ExceptionCheck()) {
        if (g_gl_env->ExceptionCheck()) g_gl_env->ExceptionClear();
        g_gl_env->DeleteLocalRef(jtext);
        LOGE("shaped cluster measure failed");
        return nullptr;
    }
    jint m[3] = {0, 0, 0};
    g_gl_env->GetIntArrayRegion(metrics, 0, 3, m);
    g_gl_env->DeleteLocalRef(metrics);
    float adv_px = m[0] / 1000.0f;
    float ascent_px = m[1] / 1000.0f;
    float descent_px = m[2] / 1000.0f;
    int pad = (int)(4.0f * s->scale) + 2;
    int w = (int)(adv_px + 0.999f) + pad * 2;
    int h = (int)(ascent_px + descent_px + 0.999f) + pad * 2;
    if (w < 4) w = 4;
    if (h < 4) h = 4;
    jbyteArray rgba = (jbyteArray)g_gl_env->CallStaticObjectMethod(
        g_activity_class, g_render_cluster, jtext, text_size_px,
        weight, family, font_id, w, h, pad);
    g_gl_env->DeleteLocalRef(jtext);
    if (!rgba || g_gl_env->ExceptionCheck()) {
        if (g_gl_env->ExceptionCheck()) g_gl_env->ExceptionClear();
        LOGE("shaped cluster rasterise failed");
        return nullptr;
    }
    std::vector<unsigned char> tex((size_t)w * h * 4, 0);
    g_gl_env->GetByteArrayRegion(rgba, 0, (jsize)tex.size(),
                                 (jbyte *)tex.data());
    g_gl_env->DeleteLocalRef(rgba);
    if (!shell_ensure_text_atlas(s)) return nullptr;
    int ox = 0, oy = 0;
    if (!shell_atlas_alloc(s, w, h, &ox, &oy)) {
        LOGE("packed atlas alloc failed %dx%d entries=%zu", w, h,
             s->text_entries.size());
        return nullptr;
    }
    if (s->vulkan_mode) {
        s->text_uploads.push_back(
            Shell::TextUpload{ox, oy, w, h, tex});
    } else {
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, s->text_atlas);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, ox, oy, w, h, GL_RGBA,
                        GL_UNSIGNED_BYTE, tex.data());
    }
    /* Entry budget: evict LRU beyond the cap. */
    while (s->text_entries.size() >= Shell::TEXT_ATLAS_MAX_ENTRIES) {
        auto lru = s->text_entries.begin();
        for (auto itr = s->text_entries.begin();
             itr != s->text_entries.end(); ++itr)
            if (itr->second.last_used < lru->second.last_used)
                lru = itr;
        s->text_free.push_back({lru->second.x, lru->second.y,
                                lru->second.w, lru->second.h});
        s->text_entries.erase(lru);
    }
    Shell::TextEntry entry{ox, oy, w, h, pad, adv_px, ascent_px,
                           s->frames};
    auto inserted = s->text_entries.emplace(key, entry);
    return &inserted.first->second;
}

/* Batched text-run measure (P0-3): drain the engine request
 * queue once per frame, measure each cluster with Paint, and
 * provide logical milli-px advances back. The next frame then
 * lays out with measured geometry. */
static void shell_drain_measure_requests(Shell *s, Fusion &e) {
    if (e.tm_req_text.empty()) return;
    if (!g_gl_env || !g_activity_class || !g_measure_run) return;
    struct Req { std::string text; long long milli, weight, family, font; };
    std::vector<Req> reqs;
    for (size_t i = 0; i < e.tm_req_text.size(); i++)
        reqs.push_back({e.tm_req_text[i], e.tm_req_milli[i],
                        e.tm_req_weight[i], e.tm_req_family[i],
                        e.tm_req_font[i]});
    for (const Req &r : reqs) {
        float text_size_px =
            16.0f * ((float)r.milli / 1000.0f) * s->scale;
        jstring jtext = jni_from_utf8(g_gl_env, r.text);
        jintArray metrics = (jintArray)g_gl_env->CallStaticObjectMethod(
            g_activity_class, g_measure_run, jtext, text_size_px,
            (jint)r.weight, (jint)r.family, (jint)r.font);
        g_gl_env->DeleteLocalRef(jtext);
        if (!metrics || g_gl_env->ExceptionCheck()) {
            if (g_gl_env->ExceptionCheck()) g_gl_env->ExceptionClear();
            continue;
        }
        jint m[3] = {0, 0, 0};
        g_gl_env->GetIntArrayRegion(metrics, 0, 3, m);
        g_gl_env->DeleteLocalRef(metrics);
        float inv = s->scale > 0 ? 1.0f / s->scale : 1.0f;
        fusion_text_metrics_provide(
            e, r.text, r.milli, r.weight, r.family, r.font,
            (long long)(m[0] * inv + 0.5f),
            (long long)(m[1] * inv + 0.5f),
            (long long)(m[2] * inv + 0.5f));
    }
    LOGI("text metrics: provided=%zu cache=%zu pending=%zu",
         reqs.size(), e.tm_text.size(), e.tm_req_text.size());
}

/* Multi-asset texture cache (P1-5): texture for one DL image
 * seed, uploaded from the engine arena on first use / content
 * change, LRU-evicted under the byte budget. Seed -2 = the
 * single decoded image, 1000+id = resource-cache asset.
 * Returns 0 when the asset is evicted/unknown (shader then
 * samples nothing; engine paint falls back procedurally for
 * evicted assets, so this is only a race guard). */
static GLuint shell_image_texture(Shell *s, Fusion &e,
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
        return 0;
    long long hash = w * 1315423911LL + h + seed;
    for (long long pi = 0; pi < w * h; pi += 97)
        hash = hash * 31 + (*pixels)[(size_t)(off + pi)];
    auto it = s->image_texes.find(seed);
    if (it != s->image_texes.end() && it->second.tex &&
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
    Shell::ImageTex entry;
    if (it != s->image_texes.end()) {
        entry = it->second;
        s->image_tex_bytes -= entry.w * entry.h * 4;
    }
    if (!entry.tex) glGenTextures(1, &entry.tex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, entry.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)w,
                 (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 rgba.data());
    entry.w = w; entry.h = h; entry.hash = hash;
    entry.last_used = s->frames;
    s->image_texes[seed] = entry;
    s->image_tex_bytes += w * h * 4;
    LOGI("image texture uploaded seed=%lld %lldx%lld cache=%zu bytes=%lld",
         seed, w, h, s->image_texes.size(), s->image_tex_bytes);
    /* LRU eviction under budget, never the just-used entry. */
    while (s->image_tex_bytes > Shell::IMAGE_TEX_BUDGET &&
           s->image_texes.size() > 1) {
        auto lru = s->image_texes.end();
        for (auto itr = s->image_texes.begin();
             itr != s->image_texes.end(); ++itr) {
            if (itr->first == seed) continue;
            if (lru == s->image_texes.end() ||
                itr->second.last_used < lru->second.last_used)
                lru = itr;
        }
        if (lru == s->image_texes.end()) break;
        glDeleteTextures(1, &lru->second.tex);
        s->image_tex_bytes -= lru->second.w * lru->second.h * 4;
        LOGI("image texture evicted seed=%lld", lru->first);
        s->image_texes.erase(lru);
    }
    return entry.tex;
}

/* Display list -> GPU vertices, shared by the GLES3 and
 * Vulkan backends (identical GpuVert layout): one quad per
 * command plus the per-command image seed (-4 = none) the
 * segmented draw splits on. Returns false on DL version
 * mismatch (refuse loudly, never guess kind numbers). */
static bool shell_build_verts(Shell *s, Fusion &e,
                              std::vector<GpuVert> &verts,
                              std::vector<long long> &cmd_image_seed) {
    if (FUSION_DL_VERSION != 2) {
        LOGE("unsupported DL version %lld (shell implements 2)", (long long)FUSION_DL_VERSION);
        return false;
    }
    size_t n = e.dl_kind.size();
    verts.reserve(n * 6);
    cmd_image_seed.reserve(n);
    for (size_t i = 0; i < n; i++) {
        if (e.dl_kind[i] < 0 || e.dl_kind[i] > 6) {
            LOGE("unknown DL kind %lld skipped", (long long)e.dl_kind[i]);
            continue;
        }
        GpuVert base{};
        float x = (float)e.dl_x[i], y = (float)e.dl_y[i];
        float w = (float)e.dl_w[i], h = (float)e.dl_h[i];
        unpack(e.dl_color[i], e.dl_alpha[i], &base.r, &base.g, &base.b, &base.a);
        unpack(e.dl_color2[i], e.dl_alpha[i], &base.r2, &base.g2, &base.b2, &base.a2);
        base.rx = x; base.ry = y; base.rw = w; base.rh = h;
        base.radius = (float)e.dl_radius[i];
        base.kind = (float)e.dl_kind[i];
        base.seed = (float)e.dl_seed[i];
        base.cx = (float)e.dl_clip_x[i];
        base.cy = (float)e.dl_clip_y[i];
        base.cw = (float)e.dl_clip_w[i];
        base.ch = (float)e.dl_clip_h[i];
        base.ma = (float)e.dl_ma[i];
        base.mb = (float)e.dl_mb[i];
        base.mc = (float)e.dl_mc[i];
        base.md = (float)e.dl_md[i];
        base.mtx = (float)e.dl_mtx[i];
        base.mty = (float)e.dl_mty[i];
        base.u0 = base.v0 = base.u1 = base.v1 = 0.0f;
        if (e.dl_kind[i] == 6 && i < e.dl_text.size()) {
            const Shell::TextEntry *entry =
                shell_text_entry(s, e.dl_text[i], e.dl_seed[i]);
            if (entry) {
                int milli, weight, family, font_id;
                shell_text_style(e.dl_seed[i], &milli, &weight,
                                 &family, &font_id);
                /* Quad = advance box (w x line_h logical). Map
                 * it into the bitmap: pen at pad, baseline at
                 * pad+ascent, engine baseline 13/16 em below
                 * the line top. */
                float bx0 = entry->pad;
                float bx1 = entry->pad + w * s->scale;
                float baseline = entry->pad + entry->ascent_px;
                float by0 = baseline -
                    13.0f * (milli / 1000.0f) * s->scale;
                float by1 = by0 + h * s->scale;
                base.u0 = (entry->x + bx0) / Shell::TEXT_ATLAS_W;
                base.u1 = (entry->x + bx1) / Shell::TEXT_ATLAS_W;
                base.v0 = (entry->y + by0) / Shell::TEXT_ATLAS_H;
                base.v1 = (entry->y + by1) / Shell::TEXT_ATLAS_H;
            }
        }
        /* Shadow quads grow by the blur so the SDF falloff has
         * room to fade; every other kind is exactly its rect. */
        float pad = (e.dl_kind[i] == 4) ? (float)e.dl_seed[i] + 1.0f : 0.0f;
        float qx = x - pad, qy = y - pad, qw = w + pad * 2, qh = h + pad * 2;
        const float px[6] = {qx, qx + qw, qx, qx + qw, qx + qw, qx};
        const float py[6] = {qy, qy, qy + qh, qy, qy + qh, qy + qh};
        for (int k = 0; k < 6; k++) {
            GpuVert v = base;
            v.x = px[k];
            v.y = py[k];
            verts.push_back(v);
        }
        cmd_image_seed.push_back(
            e.dl_kind[i] == 5 ? e.dl_seed[i] : (-4LL));
    }
    return true;
}

/* GLES3 draw: segmented draws split only where the image
 * texture changes (painter order preserved); shaped text
 * samples the packed atlas (bound once). */
static void shell_draw_dl(Shell *s, Fusion &e, float offset_y) {
    std::vector<GpuVert> verts;
    std::vector<long long> cmd_image_seed;
    if (!shell_build_verts(s, e, verts, cmd_image_seed)) return;
    glUseProgram(s->program);
    glUniform2f(s->u_res, (float)s->width, (float)s->height);
    glUniform1f(s->u_scale, s->scale);
    glUniform1f(s->u_offset_y, offset_y);
    /* Fragment p.y = u_logical_h - fragY/scale must invert
     * the vertex map dev = logical*scale over u_res=height,
     * so the uniform is height/scale, NOT the scene logical_h
     * (they differ by the system insets / transient sizes;
     * using logical_h shifted and squashed glyphs). */
    glUniform1f(s->u_logical_h, (float)s->height / s->scale);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, s->atlas);
    glUniform1i(s->u_atlas, 0);
    glUniform1i(s->u_image, 1);
    shell_ensure_text_atlas(s);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, s->text_atlas);
    glUniform1i(s->u_text, 2);
    s->text_binds_last = 1;
    s->text_cmds_last = 0;
    for (size_t i = 0; i < e.dl_kind.size(); i++)
        if (e.dl_kind[i] == 6) s->text_cmds_last++;
    glActiveTexture(GL_TEXTURE0);
    glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 (GLsizeiptr)(verts.size() * sizeof(GpuVert)),
                 verts.data(), GL_DYNAMIC_DRAW);
    const GLsizei stride = sizeof(GpuVert);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, stride, (void *)offsetof(GpuVert, x));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, stride, (void *)offsetof(GpuVert, r));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride, (void *)offsetof(GpuVert, r2));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, stride, (void *)offsetof(GpuVert, rx));
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, stride, (void *)offsetof(GpuVert, radius));
    glEnableVertexAttribArray(5);
    glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, stride, (void *)offsetof(GpuVert, cx));
    glEnableVertexAttribArray(6);
    glVertexAttribPointer(6, 2, GL_FLOAT, GL_FALSE, stride, (void *)offsetof(GpuVert, ma));
    glEnableVertexAttribArray(7);
    glVertexAttribPointer(7, 2, GL_FLOAT, GL_FALSE, stride, (void *)offsetof(GpuVert, mc));
    glEnableVertexAttribArray(8);
    glVertexAttribPointer(8, 2, GL_FLOAT, GL_FALSE, stride, (void *)offsetof(GpuVert, mtx));
    glEnableVertexAttribArray(9);
    glVertexAttribPointer(9, 4, GL_FLOAT, GL_FALSE, stride, (void *)offsetof(GpuVert, u0));
    /* Segmented draws: split only where the image texture
     * seed changes, binding that asset's texture (unit 1).
     * Non-image segments keep the previous binding (shader
     * samples u_image only for kind 5). Painter order exact. */
    {
        size_t cmd = 0;
        long long bound_seed = -4;
        bool bound = false;
        while (cmd < cmd_image_seed.size()) {
            long long seed = cmd_image_seed[cmd];
            size_t seg_end = cmd + 1;
            if (seed == -4) {
                while (seg_end < cmd_image_seed.size() &&
                       cmd_image_seed[seg_end] == -4)
                    seg_end++;
            } else {
                while (seg_end < cmd_image_seed.size() &&
                       cmd_image_seed[seg_end] == seed)
                    seg_end++;
                if (!bound || bound_seed != seed) {
                    GLuint tex = shell_image_texture(s, e, seed);
                    glActiveTexture(GL_TEXTURE1);
                    glBindTexture(GL_TEXTURE_2D, tex);
                    bound_seed = seed;
                    bound = true;
                }
            }
            glDrawArrays(GL_TRIANGLES, (GLsizei)(cmd * 6),
                         (GLsizei)((seg_end - cmd) * 6));
            cmd = seg_end;
        }
    }
}

/* Advance one frame (timing, bridge queue, engine frame,
 * metrics, hooks, snapshots) shared by both backends.
 * Returns false when there is nothing to present. */
static bool shell_advance_frame(Shell *s, float *offset_y_out) {
    if (!s->has_window || s->width <= 0 || s->height <= 0
            || (!s->vulkan_mode && !s->program)) return false;
    if (!s->engine_built) shell_build_scenes(s);

    double now = now_seconds();
    if (s->last_frame > 0) {
        double dt_ms = (now - s->last_frame) * 1000.0;
        if (dt_ms > 0 && dt_ms < 1000.0)
            s->ema_ms = s->ema_ms == 0 ? dt_ms : s->ema_ms * 0.92 + dt_ms * 0.08;
    }
    s->last_frame = now;
    s->frames++;
    if (s->frames - s->last_fps_push >= 30 && s->ema_ms > 0) {
        s->last_fps_push = s->frames;
        app_set_fps(*s->engine, (long long)(1000.0 / s->ema_ms + 0.5),
                    (long long)(s->ema_ms * 10.0 + 0.5), s->last_cmds);
        LOGI("frame timing: ema=%.2fms fps=%.1f dl_cmds=%lld frames=%ld shaped_cmds=%ld atlas_binds=%ld atlas_entries=%zu tm_cache=%zu tm_pending=%zu",
             s->ema_ms, 1000.0 / s->ema_ms, s->last_cmds, s->frames,
             s->text_cmds_last, s->text_binds_last,
             s->text_entries.size(), s->engine->tm_text.size(),
             s->engine->tm_req_text.size());
        LOGI("image cache: textures=%zu bytes=%lld ctx_gen=%lld",
             s->image_texes.size(), s->image_tex_bytes,
             (long long)s->engine->res_context_gen);
    }

    /* Apply queued Java-bridge commands on the frame thread. */
    {
        std::vector<BridgeCmd> cmds;
        {
            std::lock_guard<std::mutex> lock(g_bridge_mu);
            cmds.swap(g_bridge_queue);
        }
        for (const BridgeCmd &cmd : cmds) {
            switch (cmd.type) {
            case BRIDGE_SET_ACTIVE:
                g_ime_bridge_active = true;
                LOGI("system IME/accessibility bridge active");
                break;
            case BRIDGE_IME_BEGIN: fusion_ime_begin(*s->engine); break;
            case BRIDGE_IME_UPDATE:
                fusion_ime_update(*s->engine, cmd.text); break;
            case BRIDGE_IME_COMMIT:
                fusion_ime_commit(*s->engine, cmd.text); break;
            case BRIDGE_IME_CANCEL: fusion_ime_cancel(*s->engine); break;
            case BRIDGE_IME_SET_TEXT:
                fusion_ime_set_text(*s->engine, cmd.text, cmd.a); break;
            case BRIDGE_IME_DELETE:
                fusion_ime_delete_surrounding(*s->engine, cmd.a, cmd.b);
                break;
            case BRIDGE_A11Y_ACTION:
                fusion_a11y_action(*s->engine, cmd.a, cmd.b); break;
            case BRIDGE_UNFOCUS: app_unfocus(*s->engine); break;
            case BRIDGE_IME_VISIBLE:
                g_system_ime_visible = cmd.a != 0;
                LOGI("system IME visible=%d", (int)g_system_ime_visible);
                break;
            case BRIDGE_FOCUS_FIELD:
                app_focus_field(*s->engine);
                break;
            case BRIDGE_POINTER:
                app_pointer(*s->engine, cmd.a,
                    (long long)(cmd.b >> 32),
                    (long long)(cmd.b & 0xffffffffLL));
                break;
            case BRIDGE_KEY:
                if (cmd.a == 13 && app_field_focused(*s->engine))
                    app_unfocus(*s->engine);
                else app_key(*s->engine, cmd.a);
                break;
            case BRIDGE_IME_PAN:
                s->pan_px.store((int)cmd.a);
                LOGI("scene pan px=%d", (int)cmd.a);
                break;
            case BRIDGE_CLIPBOARD_SYNC:
                fusion_clipboard_sync(*s->engine, cmd.text);
                break;
            case BRIDGE_POINTER_ID:
                app_pointer_id(*s->engine,
                    (long long)(cmd.a >> 32),
                    (long long)(cmd.a & 0xffffffffLL),
                    (long long)(cmd.b >> 32),
                    (long long)(cmd.b & 0xffffffffLL));
                break;
            case BRIDGE_STORE_PROVIDE:
                g_store_blob = cmd.text;
                if (!g_store_restored && s->engine) {
                    g_store_restored = true;
                    app_store_restore(*s->engine, g_store_blob);
                    LOGI("store restored (bridge): %zu bytes",
                         g_store_blob.size());
                }
                break;
            case BRIDGE_LIFECYCLE:
                fusion_lifecycle(*s->engine, cmd.a);
                LOGI("lifecycle event=%lld", cmd.a);
                break;
            case BRIDGE_LONG_PRESS:
                fusion_long_press(*s->engine,
                    (long long)(cmd.b >> 32),
                    (long long)(cmd.b & 0xffffffffLL));
                app_drain(*s->engine);
                break;
            case BRIDGE_INSETS:
                if ((int)cmd.a != s->inset_top_px ||
                    (int)cmd.b != s->inset_bottom_px) {
                    s->inset_top_px = (int)cmd.a;
                    s->inset_bottom_px = (int)cmd.b;
                    s->insets_dirty = true;
                    LOGI("system insets top=%d bottom=%d",
                         s->inset_top_px, s->inset_bottom_px);
                }
                break;
            }
        }
    }

    if (s->insets_dirty) {
        s->insets_dirty = false;
        shell_build_scenes(s);
    }
    long long now_ms = (long long)((now - s->start_time) * 1000.0);
    s->last_cmds = app_frame(*s->engine, now_ms);
    /* Answer batched shaped-text measure requests; measured
     * geometry lands next frame via tm_version. */
    shell_drain_measure_requests(s, *s->engine);
    /* Publish platform hooks for the Java bridge poll. */
    {
        std::vector<std::string> hooks;
        std::string hook = fusion_poll_hook(*s->engine);
        while (!hook.empty()) {
            hooks.push_back(hook);
            hook = fusion_poll_hook(*s->engine);
        }
        if (!hooks.empty()) {
            std::lock_guard<std::mutex> lock(g_bridge_mu);
            for (const std::string &h : hooks) g_hooks_out.push_back(h);
        }
    }

    /* Publish bridge snapshots (accessibility tree + field). */
    {
        char header[128];
        snprintf(header, sizeof(header),
                 "fusion-a11y %d %d %d %lld\n", s->logical_w,
                 s->logical_h, (int)(s->scale * 1000.0f + 0.5f),
                 s->engine->focus);
        std::lock_guard<std::mutex> lock(g_bridge_mu);
        g_a11y_snapshot = header + fusion_a11y_tree(*s->engine);
        g_field_text = app_field_text(*s->engine);
        g_field_focused = app_field_focused(*s->engine) != 0;
        g_theme_bg = s->engine->th_bg;
    }

    *offset_y_out = -(float)s->pan_px.load() / s->scale;
    return true;
}

static void shell_draw(Shell *s) {
    float offset_y = 0;
    if (!shell_advance_frame(s, &offset_y)) return;
    glViewport(0, 0, s->width, s->height);
    /* Clear in the THEME background, not a fixed dark navy:
     * a light scene used to flash dark at the edges / during
     * theme switches (phone video 2026-12-15). */
    float cr = 0.05f, cg = 0.05f, cb = 0.10f, ca = 1.0f;
    if (s->engine) unpack(s->engine->th_bg, 255, &cr, &cg, &cb, &ca);
    glClearColor(cr, cg, cb, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    shell_draw_dl(s, *s->engine, offset_y);
    /* GLSurfaceView swaps buffers after onDrawFrame. */
}

/* One shell, driven by GLSurfaceView.Renderer callbacks on
 * the GL thread; touch/key/IME arrive via the bridge queue. */
static Shell g_shell;
static bool g_shell_started = false;

/* ---- JNI surface for FusionActivity (Java bridge) ---- */
static std::string jni_to_utf8(JNIEnv *env, jstring str) {
    if (!str) return std::string();
    const jchar *chars = env->GetStringChars(str, nullptr);
    jsize len = env->GetStringLength(str);
    std::string out;
    for (jsize i = 0; i < len; i++) {
        uint32_t cp = chars[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < len &&
            chars[i + 1] >= 0xDC00 && chars[i + 1] <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (chars[i + 1] - 0xDC00);
            i++;
        }
        if (cp < 0x80) {
            out += (char)cp;
        } else if (cp < 0x800) {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        } else {
            out += (char)(0xF0 | (cp >> 18));
            out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }
    env->ReleaseStringChars(str, chars);
    return out;
}

static jstring jni_from_utf8(JNIEnv *env, const std::string &utf8) {
    std::vector<jchar> out;
    size_t i = 0;
    while (i < utf8.size()) {
        unsigned char c = (unsigned char)utf8[i];
        uint32_t cp = 0xFFFD;
        size_t adv = 1;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
            cp = ((c & 0x1F) << 6) | ((unsigned char)utf8[i + 1] & 0x3F);
            adv = 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < utf8.size()) {
            cp = ((c & 0x0F) << 12) |
                 (((unsigned char)utf8[i + 1] & 0x3F) << 6) |
                 ((unsigned char)utf8[i + 2] & 0x3F);
            adv = 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < utf8.size()) {
            cp = ((c & 0x07) << 18) |
                 (((unsigned char)utf8[i + 1] & 0x3F) << 12) |
                 (((unsigned char)utf8[i + 2] & 0x3F) << 6) |
                 ((unsigned char)utf8[i + 3] & 0x3F);
            adv = 4;
        }
        i += adv;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out.push_back((jchar)(0xD800 + (cp >> 10)));
            out.push_back((jchar)(0xDC00 + (cp & 0x3FF)));
        } else {
            out.push_back((jchar)cp);
        }
    }
    return env->NewString(out.data(), (jsize)out.size());
}

/* Resolve the Java text-run bridge methods once (shared by
 * the GLES3 and Vulkan frame entries). */
static void shell_ensure_bridge_methods(JNIEnv *env, jobject thiz);

extern "C" {

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeSurfaceCreated(
    JNIEnv *, jobject) {
    if (!g_shell_started) {
        g_shell.start_time = now_seconds();
        g_shell_started = true;
    }
    if (g_shell.engine)
        fusion_resource_context_lost(*g_shell.engine);
    g_shell.has_window = shell_init_gl(&g_shell);
    if (g_shell.engine)
        fusion_resource_context_restored(*g_shell.engine);
    g_shell.engine_built = false; /* atlas texture is new-context */
    g_shell.last_frame = 0;
    LOGI("GLSurfaceView created, program ok=%d",
         (int)g_shell.has_window);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeSurfaceChanged(
    JNIEnv *, jobject, jint w, jint h) {
    if (w != g_shell.width || h != g_shell.height) {
        g_shell.width = w;
        g_shell.height = h;
        if (g_shell.has_window) shell_build_scenes(&g_shell);
        LOGI("GLSurfaceView resized: %dx%d", w, h);
    }
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeDrawFrame(
    JNIEnv *env, jobject thiz) {
    g_gl_env = env;
    shell_ensure_bridge_methods(env, thiz);
    shell_draw(&g_shell);
    g_gl_env = nullptr;
}

static void shell_ensure_bridge_methods(JNIEnv *env, jobject thiz) {
    if (!g_activity_class) {
        jclass cls = env->GetObjectClass(thiz);
        g_activity_class = (jclass)env->NewGlobalRef(cls);
        /* SIX int params (weight, family, fontId, w, h, pad).
         * Stage B declared five: lookup failed, the exception
         * was cleared below, and every shaped cluster painted
         * transparent (invisible Bangla search text, phone
         * report 2026-12-15). run_tests.sh derives this
         * signature from the Java declaration and compares. */
        g_render_cluster = env->GetStaticMethodID(
            g_activity_class, "renderRunRgba",
            "(Ljava/lang/String;FIIIIII)[B");
        g_measure_run = env->GetStaticMethodID(
            g_activity_class, "measureRun",
            "(Ljava/lang/String;FIII)[I");
        if (!g_render_cluster || !g_measure_run) {
            env->ExceptionClear();
            LOGE("text-run bridge methods not found "
                 "(render=%p measure=%p): shaped text disabled",
                 (void *)g_render_cluster, (void *)g_measure_run);
        }
    }
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativePointer(
    JNIEnv *, jobject, jint kind, jfloat px, jfloat py) {
    float scale = g_shell.scale > 0 ? g_shell.scale : 1.0f;
    long long lx = (long long)(px / scale);
    long long ly = (long long)((py + g_shell.pan_px.load())
                               / scale);
    bridge_push(BRIDGE_POINTER, "", kind, (lx << 32) | (ly & 0xffffffffLL));
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeKey(
    JNIEnv *, jobject, jint code) {
    bridge_push(BRIDGE_KEY, "", code, 0);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeSetImeBridge(
    JNIEnv *, jobject) {
    bridge_push(BRIDGE_SET_ACTIVE, "", 0, 0);
}

JNIEXPORT jstring JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeA11ySnapshot(
    JNIEnv *env, jobject) {
    std::lock_guard<std::mutex> lock(g_bridge_mu);
    return jni_from_utf8(env, g_a11y_snapshot);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeA11yAction(
    JNIEnv *, jobject, jint id, jint action) {
    bridge_push(BRIDGE_A11Y_ACTION, "", id, action);
}

JNIEXPORT jboolean JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeFieldFocused(
    JNIEnv *, jobject) {
    std::lock_guard<std::mutex> lock(g_bridge_mu);
    return g_field_focused ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeFieldText(
    JNIEnv *env, jobject) {
    std::lock_guard<std::mutex> lock(g_bridge_mu);
    return jni_from_utf8(env, g_field_text);
}

JNIEXPORT jint JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeThemeBg(
    JNIEnv *, jobject) {
    std::lock_guard<std::mutex> lock(g_bridge_mu);
    return (jint)g_theme_bg;
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeImeBegin(
    JNIEnv *, jobject) {
    bridge_push(BRIDGE_IME_BEGIN, "", 0, 0);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeImeUpdate(
    JNIEnv *env, jobject, jstring text) {
    bridge_push(BRIDGE_IME_UPDATE, jni_to_utf8(env, text), 0, 0);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeImeCommit(
    JNIEnv *env, jobject, jstring text) {
    bridge_push(BRIDGE_IME_COMMIT, jni_to_utf8(env, text), 0, 0);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeImeCancel(
    JNIEnv *, jobject) {
    bridge_push(BRIDGE_IME_CANCEL, "", 0, 0);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeImeSetText(
    JNIEnv *env, jobject, jstring text, jint caret_bytes) {
    bridge_push(BRIDGE_IME_SET_TEXT, jni_to_utf8(env, text),
                caret_bytes, 0);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeImeDelete(
    JNIEnv *, jobject, jint before, jint after) {
    bridge_push(BRIDGE_IME_DELETE, "", before, after);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeImeVisible(
    JNIEnv *, jobject, jboolean visible) {
    bridge_push(BRIDGE_IME_VISIBLE, "", visible ? 1 : 0, 0);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeFocusField(
    JNIEnv *, jobject) {
    bridge_push(BRIDGE_FOCUS_FIELD, "", 0, 0);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeInsets(
    JNIEnv *, jobject, jint top_px, jint bottom_px) {
    bridge_push(BRIDGE_INSETS, "", top_px, bottom_px);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeImePan(
    JNIEnv *, jobject, jint pan_px) {
    bridge_push(BRIDGE_IME_PAN, "", pan_px, 0);
}

JNIEXPORT jstring JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativePollHook(
    JNIEnv *env, jobject) {
    std::lock_guard<std::mutex> lock(g_bridge_mu);
    if (g_hooks_out.empty()) return jni_from_utf8(env, "");
    std::string hook = g_hooks_out.front();
    g_hooks_out.erase(g_hooks_out.begin());
    return jni_from_utf8(env, hook);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeClipboardSync(
    JNIEnv *env, jobject, jstring text) {
    bridge_push(BRIDGE_CLIPBOARD_SYNC, jni_to_utf8(env, text), 0, 0);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeLongPress(
    JNIEnv *, jobject, jfloat px, jfloat py) {
    float scale = g_shell.scale > 0 ? g_shell.scale : 1.0f;
    long long lx = (long long)(px / scale);
    long long ly = (long long)((py + g_shell.pan_px.load()) / scale);
    bridge_push(BRIDGE_LONG_PRESS, "", 0,
                (lx << 32) | (ly & 0xffffffffLL));
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeUnfocus(
    JNIEnv *, jobject) {
    bridge_push(BRIDGE_UNFOCUS, "", 0, 0);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativePointerId(
    JNIEnv *, jobject, jint kind, jint pid, jfloat px, jfloat py) {
    float scale = g_shell.scale > 0 ? g_shell.scale : 1.0f;
    long long lx = (long long)(px / scale);
    long long ly = (long long)((py + g_shell.pan_px.load())
                               / scale);
    bridge_push(BRIDGE_POINTER_ID, "",
                ((long long)kind << 32) | (pid & 0xffffffffLL),
                (lx << 32) | (ly & 0xffffffffLL));
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeStoreProvide(
    JNIEnv *env, jobject, jstring blob) {
    bridge_push(BRIDGE_STORE_PROVIDE, jni_to_utf8(env, blob), 0, 0);
}

JNIEXPORT void JNICALL
Java_org_aeoncorex_fusionui_FusionActivity_nativeLifecycle(
    JNIEnv *, jobject, jint event) {
    bridge_push(BRIDGE_LIFECYCLE, "", event, 0);
}

} /* extern "C" */
