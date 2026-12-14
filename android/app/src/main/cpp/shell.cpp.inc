// shell.cpp.inc -- Fusion UI Android shell (thin platform layer).
//
// This file is APPENDED to the C++ the XPhage transpiler emits for
// android/app_xp/main.xp + the engine modules (see build-apk.sh),
// because the transpiler emits one translation unit with no
// header. It therefore sees the engine types (Fusion, app_*
// pulses) directly. The generated `int main` is renamed away by
// the build script; android_main below is the real entry.
//
// The shell owns ONLY: NativeActivity window, EGL/GLES3, turning
// the engine display list (dl_* arrays) into GPU triangles, and
// forwarding touch / hardware keys / clock into the XPhage app.
// All layout, widgets, hit-testing and paint decisions are the
// XPhage engine's. One draw call per scene (app + keyboard
// overlay); rounded corners are an SDF in the fragment shader,
// scroll/text clipping is a per-command clip rect discard, and
// the procedural image is a gradient+checker shader command --
// matching the software oracle's pixels by construction.
#include <android/log.h>
#include <android/native_activity.h>
#include <android_native_app_glue.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vector>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "FusionUI", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FusionUI", __VA_ARGS__)

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* One GPU vertex: logical pos, colours, command rect, misc
 * (radius, kind, seed, unused), clip rect. */
struct GpuVert {
    float x, y;
    float r, g, b, a;
    float r2, g2, b2, a2;
    float rx, ry, rw, rh;
    float radius, kind, seed, pad;
    float cx, cy, cw, ch;
};

static const char *VERT_SRC =
    "#version 300 es\n"
    "layout(location=0) in vec2 a_pos;\n"
    "layout(location=1) in vec4 a_color;\n"
    "layout(location=2) in vec4 a_color2;\n"
    "layout(location=3) in vec4 a_rect;\n"
    "layout(location=4) in vec4 a_misc;\n"
    "layout(location=5) in vec4 a_clip;\n"
    "uniform vec2 u_res;\n"
    "uniform float u_scale;\n"
    "uniform float u_offset_y;\n"
    "out vec4 v_color;\n"
    "out vec4 v_color2;\n"
    "out vec4 v_rect;\n"
    "out vec4 v_misc;\n"
    "out vec4 v_clip;\n"
    "void main() {\n"
    "  vec2 dev = vec2(a_pos.x, a_pos.y + u_offset_y) * u_scale;\n"
    "  vec2 ndc = dev / u_res * 2.0 - 1.0;\n"
    "  gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);\n"
    "  v_color = a_color;\n"
    "  v_color2 = a_color2;\n"
    "  v_rect = a_rect + vec4(0.0, u_offset_y, 0.0, 0.0);\n"
    "  v_misc = a_misc;\n"
    "  v_clip = a_clip + vec4(0.0, u_offset_y, 0.0, 0.0);\n"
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
    "uniform float u_scale;\n"
    "uniform float u_logical_h;\n"
    "uniform sampler2D u_atlas;\n"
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
    "  if (d > 0.7) discard;\n"
    "  float aa = clamp(0.7 - d, 0.0, 1.0);\n"
    "  if (v_misc.x < 0.5) aa = 1.0;\n" /* square rects (glyph runs): no SDF fade, match oracle */
    "  vec4 col = v_color;\n"
    "  if (v_misc.y > 1.5 && v_misc.y < 2.5) {\n" /* glyph: atlas coverage */
    "    float gi = clamp(v_misc.z, 32.0, 126.0) - 32.0;\n"
    "    vec2 cell = vec2(mod(gi, 16.0), floor(gi / 16.0));\n"
    "    vec2 uv = (cell + clamp((p - v_rect.xy) / v_rect.zw, 0.0, 1.0))"
    "              / vec2(16.0, 6.0);\n"
    "    col.a *= texture(u_atlas, uv).r;\n"
    "    if (col.a < 0.004) discard;\n"
    "  } else if (v_misc.y > 2.5) {\n" /* scroll edge fade */
    "    float t = clamp((p.y - v_rect.y) / max(v_rect.w, 1.0), 0.0, 1.0);\n"
    "    col.a *= (v_misc.z > 0.5) ? t : (1.0 - t);\n"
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
    struct android_app *app = nullptr;
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLContext context = EGL_NO_CONTEXT;
    int32_t width = 0, height = 0;
    bool has_window = false;
    bool focused = false;
    GLuint program = 0, vbo = 0, atlas = 0;
    GLint u_res = -1, u_scale = -1, u_offset_y = -1, u_logical_h = -1, u_atlas = -1;
    /* Logical canvas: 360 wide, height follows aspect. */
    int logical_w = 360;
    int logical_h = 800;
    float scale = 2.0f;
    Fusion *engine = nullptr;
    Fusion *keyboard = nullptr;
    bool engine_built = false;
    double start_time = 0;
    double last_frame = 0;
    double ema_ms = 0;
    long frames = 0;
    long last_fps_push = 0;
    long long last_cmds = 0;
    bool logged_gl = false;
};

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
    s->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (s->display == EGL_NO_DISPLAY) return false;
    if (!eglInitialize(s->display, nullptr, nullptr)) return false;
    const EGLint config_attrs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0,
        EGL_NONE
    };
    EGLConfig config;
    EGLint num = 0;
    if (!eglChooseConfig(s->display, config_attrs, &config, 1, &num) || num < 1)
        return false;
    s->surface = eglCreateWindowSurface(s->display, config, s->app->window, nullptr);
    if (s->surface == EGL_NO_SURFACE) return false;
    const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    s->context = eglCreateContext(s->display, config, EGL_NO_CONTEXT, ctx_attrs);
    if (s->context == EGL_NO_CONTEXT) return false;
    if (!eglMakeCurrent(s->display, s->surface, s->surface, s->context))
        return false;
    eglQuerySurface(s->display, s->surface, EGL_WIDTH, &s->width);
    eglQuerySurface(s->display, s->surface, EGL_HEIGHT, &s->height);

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
    LOGI("EGL/GLES3 initialised: %dx%d", s->width, s->height);
    return true;
}

static void shell_term_gl(Shell *s) {
    if (s->display != EGL_NO_DISPLAY) {
        eglMakeCurrent(s->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (s->context != EGL_NO_CONTEXT) eglDestroyContext(s->display, s->context);
        if (s->surface != EGL_NO_SURFACE) eglDestroySurface(s->display, s->surface);
        eglTerminate(s->display);
    }
    s->display = EGL_NO_DISPLAY;
    s->surface = EGL_NO_SURFACE;
    s->context = EGL_NO_CONTEXT;
    s->program = 0;
    s->vbo = 0;
    s->atlas = 0;
    s->has_window = false;
}

/* (Re)build the XPhage scenes for the current surface aspect. */
static void shell_build_scenes(Shell *s) {
    s->scale = (float)s->width / (float)s->logical_w;
    if (s->scale < 0.5f) s->scale = 0.5f;
    int lh = (int)((float)s->height / s->scale + 0.5f);
    if (lh < 560) lh = 560;
    if (lh > 960) lh = 960;
    s->logical_h = lh;
    delete s->engine;
    delete s->keyboard;
    s->engine = new Fusion(fusion_new(s->logical_w, s->logical_h));
    app_build(*s->engine);
    s->keyboard = new Fusion(fusion_new(s->logical_w, 216));
    app_build_keyboard(*s->keyboard);
    /* Glyph atlas texture from the engine font table: 16x6 grid
     * of 18x32 coverage cells, linear filtering = smooth text. */
    if (!s->atlas) {
        const int AW = 16 * 18, AH = 6 * 32;
        std::vector<unsigned char> tex(AW * AH, 0);
        for (int code = 32; code <= 126; code++) {
            int gi = code - 32;
            int ox = (gi % 16) * 18, oy = (gi / 16) * 32;
            for (int r = 0; r < 32; r++)
                for (int c = 0; c < 18; c++)
                    tex[(oy + r) * AW + ox + c] = (unsigned char)(
                        fusion_font_cov(s->engine->font, code, c, r) * 17);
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

/* Display list -> one GPU draw call. */
static void shell_draw_dl(Shell *s, Fusion &e, float offset_y) {
    std::vector<GpuVert> verts;
    size_t n = e.dl_kind.size();
    verts.reserve(n * 6);
    for (size_t i = 0; i < n; i++) {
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
        const float px[6] = {x, x + w, x, x + w, x + w, x};
        const float py[6] = {y, y, y + h, y, y + h, y + h};
        for (int k = 0; k < 6; k++) {
            GpuVert v = base;
            v.x = px[k];
            v.y = py[k];
            verts.push_back(v);
        }
    }
    glUseProgram(s->program);
    glUniform2f(s->u_res, (float)s->width, (float)s->height);
    glUniform1f(s->u_scale, s->scale);
    glUniform1f(s->u_offset_y, offset_y);
    glUniform1f(s->u_logical_h, (float)s->logical_h);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, s->atlas);
    glUniform1i(s->u_atlas, 0);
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
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)verts.size());
}

static void shell_draw(Shell *s) {
    if (!s->has_window || s->display == EGL_NO_DISPLAY) return;
    int32_t w = 0, h = 0;
    eglQuerySurface(s->display, s->surface, EGL_WIDTH, &w);
    eglQuerySurface(s->display, s->surface, EGL_HEIGHT, &h);
    if (w > 0 && h > 0 && (w != s->width || h != s->height)) {
        s->width = w;
        s->height = h;
        shell_build_scenes(s);
        LOGI("surface resized: %dx%d", w, h);
    }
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
        LOGI("frame timing: ema=%.2fms fps=%.1f dl_cmds=%lld frames=%ld",
             s->ema_ms, 1000.0 / s->ema_ms, s->last_cmds, s->frames);
    }

    long long now_ms = (long long)((now - s->start_time) * 1000.0);
    s->last_cmds = app_frame(*s->engine, now_ms);

    glViewport(0, 0, s->width, s->height);
    glClearColor(0.05f, 0.05f, 0.10f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    shell_draw_dl(s, *s->engine, 0.0f);
    if (app_field_focused(*s->engine)) {
        app_keyboard_frame(*s->keyboard);
        shell_draw_dl(s, *s->keyboard, (float)(s->logical_h - 216));
    }
    if (!eglSwapBuffers(s->display, s->surface))
        LOGE("eglSwapBuffers failed: 0x%x", eglGetError());
}

static int32_t on_input(struct android_app *app, AInputEvent *event) {
    Shell *s = (Shell *)app->userData;
    if (!s->engine_built) return 0;
    if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_KEY) {
        if (AKeyEvent_getAction(event) != AKEY_EVENT_ACTION_DOWN) return 0;
        int32_t code = AKeyEvent_getKeyCode(event);
        long long key = -1;
        if (code >= AKEYCODE_A && code <= AKEYCODE_Z) key = 'A' + code - AKEYCODE_A;
        else if (code >= AKEYCODE_0 && code <= AKEYCODE_9) key = '0' + code - AKEYCODE_0;
        else if (code == AKEYCODE_SPACE) key = 32;
        else if (code == AKEYCODE_DEL) key = 8;
        else if (code == AKEYCODE_ENTER) key = 13;
        else if (code == AKEYCODE_TAB) key = 9;
        if (key < 0) return 0;
        if (key == 13 && app_field_focused(*s->engine)) app_unfocus(*s->engine);
        else app_key(*s->engine, key);
        return 1;
    }
    if (AInputEvent_getType(event) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int32_t action = AMotionEvent_getAction(event) & AMOTION_EVENT_ACTION_MASK;
    float lx = AMotionEvent_getX(event, 0) / s->scale;
    float ly = AMotionEvent_getY(event, 0) / s->scale;
    long long kind = -1;
    if (action == AMOTION_EVENT_ACTION_DOWN) kind = 0;
    else if (action == AMOTION_EVENT_ACTION_MOVE) kind = 1;
    else if (action == AMOTION_EVENT_ACTION_UP ||
             action == AMOTION_EVENT_ACTION_CANCEL) kind = 2;
    if (kind < 0) return 0;

    /* Keyboard overlay first while the field is focused; a tap
     * above the sheet dismisses it, like a real IME. */
    if (app_field_focused(*s->engine) && ly >= s->logical_h - 216) {
        long long key = app_keyboard_pointer(
            *s->keyboard, kind, (long long)lx,
            (long long)(ly - (s->logical_h - 216)));
        if (key == 13) app_unfocus(*s->engine);
        else if (key >= 0) app_key(*s->engine, key);
        return 1;
    }
    if (kind == 0 && app_field_focused(*s->engine) &&
        ly < s->logical_h - 216) {
        /* Let the app decide: tapping the field keeps focus,
         * tapping elsewhere moves/clears it via hit-testing. */
    }
    app_pointer(*s->engine, kind, (long long)lx, (long long)ly);
    return 1;
}

static void on_cmd(struct android_app *app, int32_t cmd) {
    Shell *s = (Shell *)app->userData;
    switch (cmd) {
    case APP_CMD_INIT_WINDOW:
        if (app->window != nullptr) {
            s->has_window = shell_init_gl(s);
            if (s->has_window) shell_build_scenes(s);
            s->last_frame = 0;
        }
        break;
    case APP_CMD_TERM_WINDOW:
        shell_term_gl(s);
        break;
    case APP_CMD_GAINED_FOCUS:
        s->focused = true;
        s->last_frame = 0;
        break;
    case APP_CMD_LOST_FOCUS:
        s->focused = false;
        break;
    case APP_CMD_DESTROY:
        LOGI("destroy: frames=%ld", s->frames);
        break;
    default:
        break;
    }
}

void android_main(struct android_app *app) {
    Shell shell;
    shell.app = app;
    shell.start_time = now_seconds();
    app->userData = &shell;
    app->onAppCmd = on_cmd;
    app->onInputEvent = on_input;
    LOGI("Fusion UI starting (XPhage engine + GLES3 display list)");
    while (!app->destroyRequested) {
        int events = 0;
        struct android_poll_source *source = nullptr;
        int timeout = (shell.has_window && shell.focused) ? 0 : -1;
        if (ALooper_pollOnce(timeout, nullptr, &events, (void **)&source) >= 0 &&
            source != nullptr)
            source->process(app, source);
        if (shell.has_window && shell.focused) shell_draw(&shell);
    }
    shell_term_gl(&shell);
    LOGI("Fusion UI exiting");
}
