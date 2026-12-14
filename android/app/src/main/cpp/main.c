/*
 * Fusion UI — Stage 2 mobile GPU proof (Android, NativeActivity + OpenGL ES 3.0)
 *
 * What this proves on a real phone:
 *   1. A pure-native activity (no Java/Kotlin code, hasCode=false) can own
 *      the window and render with GLES3 through EGL.
 *   2. Rects + bitmap-font text drawn as GPU triangles (one dynamic VBO,
 *      one shader program, one draw call per frame).
 *   3. Touch input hitting a button rect -> tap counter.
 *   4. Interactive widgets mirroring the engine set: text field (tap to
 *      focus; NativeActivity has no IME, so an on-screen A-Z keyboard
 *      sheet is drawn by the app itself, and hardware key events are
 *      also accepted), toggle switch (tap to flip), slider (drag; it
 *      shifts the image hue), and a procedural-gradient image panel.
 *      The toggle pauses/resumes animation and desaturates the image.
 *   5. Frame timing measured every frame, shown on screen and logged
 *      (logcat tag "FusionUI") every 120 frames.
 *
 * This is a proof skeleton, NOT the Fusion UI runtime: no layout engine,
 * no widget tree, no text shaping. The 5x7 font is a placeholder so the
 * proof is readable without a font rasteriser.
 */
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

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "FusionUI", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FusionUI", __VA_ARGS__)

/* ------------------------------------------------------------------ */
/* 5x7 bitmap font: each glyph is 7 rows of 5 bits ('1' = pixel on).   */
/* ------------------------------------------------------------------ */
static const char *glyph_for(char c) {
    /* Rows are concatenated: 7 rows x 5 chars = 35 chars. */
    switch (c) {
    case 'A': return "01110100011000111111100011000110001";
    case 'B': return "11110100011000111110100011000111110";
    case 'C': return "01110100011000010000100001000101110";
    case 'D': return "11100100101000110001100011001011100";
    case 'E': return "11111100001000011110100001000011111";
    case 'F': return "11111100001000011110100001000010000";
    case 'G': return "01110100011000010111100011000101111";
    case 'H': return "10001100011000111111100011000110001";
    case 'I': return "01110001000010000100001000010001110";
    case 'J': return "00111000100001000010000101001001100";
    case 'K': return "10001100101010011000101001001010001";
    case 'L': return "10000100001000010000100001000011111";
    case 'M': return "10001110111010110101100011000110001";
    case 'N': return "10001110011010110011100011000110001";
    case 'O': return "01110100011000110001100011000101110";
    case 'P': return "11110100011000111110100001000010000";
    case 'Q': return "01110100011000110001101011001001101";
    case 'R': return "11110100011000111110101001001010001";
    case 'S': return "01111100001000001110000010000111110";
    case 'T': return "11111001000010000100001000010000100";
    case 'U': return "10001100011000110001100011000101110";
    case 'V': return "10001100011000110001100010101000100";
    case 'W': return "10001100011000110101101011010101010";
    case 'X': return "10001010100010000100001000101010001";
    case 'Y': return "10001010100010000100001000010000100";
    case 'Z': return "11111000010001000100010001000011111";
    case '0': return "01110100011001110101110011000101110";
    case '1': return "00100011000010000100001000010001110";
    case '2': return "01110100010000100110010001000011111";
    case '3': return "11111000100010000010000011000101110";
    case '4': return "00010001100101010010111110001000010";
    case '5': return "11111100001111000001000011000101110";
    case '6': return "00110010001000011110100011000101110";
    case '7': return "11111000010001000100010000100001000";
    case '8': return "01110100011000101110100011000101110";
    case '9': return "01110100011000101111000010001001100";
    case ':': return "00000001000010000000001000010000000";
    case '.': return "00000000000000000000000000110001100";
    case '/': return "00001000100001000100010000100010000";
    case '-': return "00000000000000011111000000000000000";
    case '+': return "00000001000010001110001000010000000";
    case '%': return "11001110100001000100010000101110011";
    case '(': return "00010001000100001000010000010000010";
    case ')': return "01000001000001000010000100010001000";
    case '!': return "00100001000010000100001000000000100";
    case '?': return "01110100010000100110001000000000100";
    case '_': return "00000000000000000000000000000011111";
    default:  return "00000000000000000000000000000000000";
    }
}

/* ------------------------------------------------------------------ */
/* Tiny immediate-mode vertex builder: pixel coords + RGBA per vertex. */
/* ------------------------------------------------------------------ */
#define MAX_VERTS 131072
typedef struct { float x, y, r, g, b, a; } Vertex;
static Vertex g_verts[MAX_VERTS];
static int g_vert_count;

static void push_vert(float x, float y, float r, float g, float b, float a) {
    if (g_vert_count >= MAX_VERTS) return;
    g_verts[g_vert_count++] = (Vertex){x, y, r, g, b, a};
}

static void rect(float x, float y, float w, float h,
                 float r, float g, float b, float a) {
    push_vert(x,     y,     r, g, b, a);
    push_vert(x + w, y,     r, g, b, a);
    push_vert(x,     y + h, r, g, b, a);
    push_vert(x + w, y,     r, g, b, a);
    push_vert(x + w, y + h, r, g, b, a);
    push_vert(x,     y + h, r, g, b, a);
}

/* Rect with a colour per corner (TL, TR, BL, BR): GPU-interpolated
 * gradient, used for the procedural image panel. */
static void rect_grad(float x, float y, float w, float h,
                      float r0, float g0, float b0,
                      float r1, float g1, float b1,
                      float r2, float g2, float b2,
                      float r3, float g3, float b3) {
    push_vert(x,     y,     r0, g0, b0, 1.0f);
    push_vert(x + w, y,     r1, g1, b1, 1.0f);
    push_vert(x,     y + h, r2, g2, b2, 1.0f);
    push_vert(x + w, y,     r1, g1, b1, 1.0f);
    push_vert(x + w, y + h, r3, g3, b3, 1.0f);
    push_vert(x,     y + h, r2, g2, b2, 1.0f);
}

/* Filled circle approximated by horizontal strips (toggle/slider knobs). */
static void circle(float cx, float cy, float rad,
                   float r, float g, float b, float a) {
    int strips = 24;
    for (int i = 0; i < strips; i++) {
        float y0 = cy - rad + 2.0f * rad * i / strips;
        float ym = y0 + rad / strips;
        float dy = ym - cy;
        float half = sqrtf(rad * rad - dy * dy > 0 ? rad * rad - dy * dy : 0);
        rect(cx - half, y0, 2.0f * half, 2.0f * rad / strips + 1.0f,
             r, g, b, a);
    }
}

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}
static float lerpf(float a, float b, float t) { return a + (b - a) * t; }

/* Bordered rect: outer colour, then inner colour inset by `border` px. */
static void panel(float x, float y, float w, float h, float border,
                  float or_, float og, float ob,
                  float ir, float ig, float ib) {
    rect(x, y, w, h, or_, og, ob, 1.0f);
    rect(x + border, y + border, w - 2 * border, h - 2 * border,
         ir, ig, ib, 1.0f);
}

static float text_width(const char *s, float px) {
    return (float)strlen(s) * 6.0f * px - px;
}

/* Draw uppercase text; px = size of one font pixel. Returns width. */
static float draw_text(float x, float y, float px, const char *s,
                       float r, float g, float b) {
    float cx = x;
    for (const char *p = s; *p; p++) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        const char *glyph = glyph_for(c);
        for (int row = 0; row < 7; row++)
            for (int col = 0; col < 5; col++)
                if (glyph[row * 5 + col] == '1')
                    rect(cx + col * px, y + row * px, px, px, r, g, b, 1.0f);
        cx += 6.0f * px;
    }
    return text_width(s, px);
}

static void draw_text_centered(float center_x, float y, float px,
                               const char *s, float r, float g, float b) {
    draw_text(center_x - text_width(s, px) / 2.0f, y, px, s, r, g, b);
}

/* Fit-to-width text: shrink font pixel size so the line never
 * overflows max_w (phone-proof title/FPS edge-clip fix). */
static float fit_px(const char *s, float desired_px, float max_w) {
    float units = (float)strlen(s) * 6.0f - 1.0f;
    if (units <= 0) return desired_px;
    float px = max_w / units;
    return px < desired_px ? px : desired_px;
}

static void draw_text_fit_centered(float center_x, float y, float desired_px,
                                   float max_w, const char *s,
                                   float r, float g, float b) {
    float px = fit_px(s, desired_px, max_w);
    draw_text_centered(center_x, y, px, s, r, g, b);
}

static void draw_text_fit(float x, float y, float desired_px, float max_w,
                          const char *s, float r, float g, float b) {
    draw_text(x, y, fit_px(s, desired_px, max_w), s, r, g, b);
}

/* ------------------------------------------------------------------ */
/* App state                                                           */
/* ------------------------------------------------------------------ */
typedef struct {
    struct android_app *app;
    EGLDisplay display;
    EGLSurface surface;
    EGLContext context;
    int32_t width, height;
    bool has_window;
    bool focused;
    GLuint program, vbo;
    GLint u_res;
    int taps;
    /* Interactive widgets. */
    char text[25];          /* text-field contents (max 24 chars) */
    int text_len;
    bool field_focused;     /* on-screen keyboard sheet visible */
    char key_flash;         /* last keyboard key tapped, for flash */
    double key_flash_time;
    bool toggle_on;         /* animation toggle */
    float toggle_anim;      /* knob position 0..1, eases to toggle_on */
    float slider;           /* 0..1, shifts image hue */
    bool dragging_slider;
    double anim_time;       /* advances only while toggle is on */
    float scroll_y;
    bool dragging_scroll;
    float last_touch_y;
    float touch_x, touch_y;
    double touch_time;      /* monotonic seconds of last touch */
    double press_time;      /* monotonic seconds of last button press */
    double start_time;
    double last_frame_time;
    double ema_frame_ms;    /* exponential moving average frame time */
    double worst_ms_window; /* worst frame in current log window */
    double sum_ms_window;
    long frame_count;
    long window_frames;
    bool logged_gl_info;
} Engine;

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* Widget geometry, shared by rendering and hit-testing. All positions
 * are fractions of the surface so the stack fits a portrait phone (and
 * degrades gracefully in landscape): header, counter, button, text
 * field, toggle, slider, image, scroll list, FPS footer. The keyboard
 * sheet overlays the bottom (scroll list + footer) while focused. */
typedef struct { float x, y, w, h; } Rect;
static Rect mkrect(float x, float y, float w, float h) {
    return (Rect){x, y, w, h};
}
static bool in_rect(Rect r, float x, float y) {
    return x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
}
static Rect card_rect(const Engine *e) {
    float W = (float)e->width, H = (float)e->height;
    return mkrect(W * 0.08f, H * 0.105f, W * 0.84f, H * 0.105f);
}
static Rect button_rect(const Engine *e) {
    float W = (float)e->width, H = (float)e->height;
    return mkrect(W * 0.14f, H * 0.222f, W * 0.72f, H * 0.052f);
}
static Rect field_rect(const Engine *e) {
    float W = (float)e->width, H = (float)e->height;
    return mkrect(W * 0.08f, H * 0.308f, W * 0.84f, H * 0.052f);
}
static Rect toggle_rect(const Engine *e) { /* switch track, right side */
    float W = (float)e->width, H = (float)e->height;
    return mkrect(W * 0.68f, H * 0.378f, W * 0.24f, H * 0.042f);
}
static Rect slider_rect(const Engine *e) { /* track hit area */
    float W = (float)e->width, H = (float)e->height;
    return mkrect(W * 0.08f, H * 0.458f, W * 0.84f, H * 0.042f);
}
static Rect image_rect(const Engine *e) {
    float W = (float)e->width, H = (float)e->height;
    return mkrect(W * 0.08f, H * 0.52f, W * 0.84f, H * 0.135f);
}
static Rect list_rect(const Engine *e) {
    float W = (float)e->width, H = (float)e->height;
    return mkrect(W * 0.08f, H * 0.67f, W * 0.84f, H * 0.155f);
}
static Rect keyboard_rect(const Engine *e) { /* bottom sheet */
    float W = (float)e->width, H = (float)e->height;
    return mkrect(0, H * 0.68f, W, H * 0.32f);
}

/* On-screen keyboard: 4 rows on a 10-column grid.
 * Rows 0-1: A-J, K-T. Row 2: U-Z + DEL (4 cols). Row 3: SPACE (7) + DONE (3).
 * Key codes: 'A'..'Z', ' ' for space, '\b' for DEL, '\n' for DONE. */
static const char *KB_ROWS[2] = {"ABCDEFGHIJ", "KLMNOPQRST"};
static bool kb_key_rect(const Engine *e, int row, int col, Rect *out,
                        char *code) {
    Rect sheet = keyboard_rect(e);
    float pad = sheet.w * 0.02f;
    float gap = sheet.w * 0.012f;
    float kw = (sheet.w - 2 * pad - 9 * gap) / 10.0f;
    float kh = (sheet.h - 2 * pad - 3 * gap) / 4.0f;
    float x = pad + col * (kw + gap);
    float y = sheet.y + pad + row * (kh + gap);
    if (row < 2) {
        if (col > 9) return false;
        *code = KB_ROWS[row][col];
        *out = mkrect(x, y, kw, kh);
    } else if (row == 2) {
        if (col < 6) { *code = (char)('U' + col); *out = mkrect(x, y, kw, kh); }
        else if (col == 6) {
            *code = '\b';
            *out = mkrect(x, y, 4 * kw + 3 * gap, kh);
        } else return false;
    } else if (row == 3) {
        if (col == 0) { *code = ' '; *out = mkrect(x, y, 7 * kw + 6 * gap, kh); }
        else if (col == 7) {
            *code = '\n';
            *out = mkrect(x, y, 3 * kw + 2 * gap, kh);
        } else return false;
    } else return false;
    return true;
}

/* ------------------------------------------------------------------ */
/* EGL / GL setup                                                      */
/* ------------------------------------------------------------------ */
static const char *VERT_SRC =
    "#version 300 es\n"
    "layout(location=0) in vec2 a_pos;\n"
    "layout(location=1) in vec4 a_color;\n"
    "uniform vec2 u_res;\n"
    "out vec4 v_color;\n"
    "void main() {\n"
    "  vec2 ndc = a_pos / u_res * 2.0 - 1.0;\n"
    "  gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);\n"
    "  v_color = a_color;\n"
    "}\n";

static const char *FRAG_SRC =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec4 v_color;\n"
    "out vec4 frag;\n"
    "void main() { frag = v_color; }\n";

static GLuint compile_shader(GLenum type, const char *src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char buf[512];
        glGetShaderInfoLog(sh, sizeof(buf), NULL, buf);
        LOGE("shader compile failed: %s", buf);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

static bool engine_init_gl(Engine *e) {
    e->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (e->display == EGL_NO_DISPLAY) { LOGE("eglGetDisplay failed"); return false; }
    if (!eglInitialize(e->display, NULL, NULL)) { LOGE("eglInitialize failed"); return false; }

    const EGLint config_attrs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0,
        EGL_NONE
    };
    EGLConfig config;
    EGLint num_configs = 0;
    if (!eglChooseConfig(e->display, config_attrs, &config, 1, &num_configs)
        || num_configs < 1) {
        LOGE("eglChooseConfig: no ES3 config");
        return false;
    }

    e->surface = eglCreateWindowSurface(e->display, config,
                                        e->app->window, NULL);
    if (e->surface == EGL_NO_SURFACE) { LOGE("eglCreateWindowSurface failed"); return false; }

    const EGLint context_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    e->context = eglCreateContext(e->display, config,
                                  EGL_NO_CONTEXT, context_attrs);
    if (e->context == EGL_NO_CONTEXT) { LOGE("eglCreateContext failed"); return false; }
    if (!eglMakeCurrent(e->display, e->surface, e->surface, e->context)) {
        LOGE("eglMakeCurrent failed");
        return false;
    }

    eglQuerySurface(e->display, e->surface, EGL_WIDTH, &e->width);
    eglQuerySurface(e->display, e->surface, EGL_HEIGHT, &e->height);

    GLuint vs = compile_shader(GL_VERTEX_SHADER, VERT_SRC);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, FRAG_SRC);
    if (!vs || !fs) return false;
    e->program = glCreateProgram();
    glAttachShader(e->program, vs);
    glAttachShader(e->program, fs);
    glLinkProgram(e->program);
    GLint linked = 0;
    glGetProgramiv(e->program, GL_LINK_STATUS, &linked);
    glDeleteShader(vs);
    glDeleteShader(fs);
    if (!linked) { LOGE("program link failed"); return false; }
    e->u_res = glGetUniformLocation(e->program, "u_res");

    glGenBuffers(1, &e->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, e->vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(g_verts), NULL, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                          (void *)offsetof(Vertex, x));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                          (void *)offsetof(Vertex, r));
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    if (!e->logged_gl_info) {
        LOGI("GL_VENDOR=%s GL_RENDERER=%s GL_VERSION=%s GLSL=%s surface=%dx%d",
             glGetString(GL_VENDOR), glGetString(GL_RENDERER),
             glGetString(GL_VERSION), glGetString(GL_SHADING_LANGUAGE_VERSION),
             e->width, e->height);
        e->logged_gl_info = true;
    }
    LOGI("EGL/GLES3 initialised: %dx%d", e->width, e->height);
    return true;
}

static void engine_term_gl(Engine *e) {
    if (e->display != EGL_NO_DISPLAY) {
        eglMakeCurrent(e->display, EGL_NO_SURFACE, EGL_NO_SURFACE,
                       EGL_NO_CONTEXT);
        if (e->context != EGL_NO_CONTEXT) eglDestroyContext(e->display, e->context);
        if (e->surface != EGL_NO_SURFACE) eglDestroySurface(e->display, e->surface);
        eglTerminate(e->display);
    }
    e->display = EGL_NO_DISPLAY;
    e->surface = EGL_NO_SURFACE;
    e->context = EGL_NO_CONTEXT;
    e->program = 0;
    e->vbo = 0;
    e->has_window = false;
}

/* ------------------------------------------------------------------ */
/* Frame                                                               */
/* ------------------------------------------------------------------ */
static void flush_verts(Engine *e, float W, float H) {
    glUseProgram(e->program);
    glUniform2f(e->u_res, W, H);
    glBindBuffer(GL_ARRAY_BUFFER, e->vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0,
                    g_vert_count * (GLsizeiptr)sizeof(Vertex), g_verts);
    glDrawArrays(GL_TRIANGLES, 0, g_vert_count);
    g_vert_count = 0;
}

static void draw_keyboard(Engine *e, float u, double now) {
    Rect sheet = keyboard_rect(e);
    rect(sheet.x, sheet.y, sheet.w, sheet.h, 0.09f, 0.10f, 0.16f, 1.0f);
    rect(sheet.x, sheet.y, sheet.w, 3 * u, 0.55f, 0.30f, 0.95f, 1.0f);
    for (int row = 0; row < 4; row++) {
        for (int col = 0; col < 10; col++) {
            Rect k; char code;
            if (!kb_key_rect(e, row, col, &k, &code)) continue;
            bool flash = code == e->key_flash &&
                         (now - e->key_flash_time) < 0.15;
            if (flash)
                panel(k.x, k.y, k.w, k.h, 2 * u, 0.20f, 0.95f, 0.85f,
                      0.10f, 0.60f, 0.55f);
            else if (code == '\n')
                panel(k.x, k.y, k.w, k.h, 2 * u, 0.20f, 0.90f, 0.85f,
                      0.12f, 0.45f, 0.48f);
            else
                panel(k.x, k.y, k.w, k.h, 2 * u, 0.35f, 0.32f, 0.60f,
                      0.16f, 0.17f, 0.28f);
            char label[8];
            if (code == '\b') snprintf(label, sizeof(label), "DEL");
            else if (code == '\n') snprintf(label, sizeof(label), "DONE");
            else if (code == ' ') snprintf(label, sizeof(label), "SPACE");
            else snprintf(label, sizeof(label), "%c", code);
            float px = fit_px(label, 3.4f * u, k.w * 0.85f);
            if (px * 7.0f > k.h * 0.7f) px = k.h * 0.7f / 7.0f;
            draw_text_centered(k.x + k.w / 2, k.y + k.h / 2 - 3.5f * px,
                               px, label, 0.95f, 0.96f, 1.0f);
        }
    }
}

static void engine_draw(Engine *e) {
    if (!e->has_window || e->display == EGL_NO_DISPLAY) return;

    /* Surface may have been resized (rotation / split-screen). */
    int32_t w = 0, h = 0;
    eglQuerySurface(e->display, e->surface, EGL_WIDTH, &w);
    eglQuerySurface(e->display, e->surface, EGL_HEIGHT, &h);
    if (w > 0 && h > 0 && (w != e->width || h != e->height)) {
        e->width = w;
        e->height = h;
        LOGI("surface resized: %dx%d", w, h);
    }

    double now = now_seconds();
    double dt_ms = (now - e->last_frame_time) * 1000.0;
    if (e->last_frame_time > 0 && dt_ms > 0 && dt_ms < 1000.0) {
        e->ema_frame_ms = e->ema_frame_ms == 0
            ? dt_ms : e->ema_frame_ms * 0.92 + dt_ms * 0.08;
        e->sum_ms_window += dt_ms;
        if (dt_ms > e->worst_ms_window) e->worst_ms_window = dt_ms;
        e->window_frames++;
        if (e->toggle_on) e->anim_time += dt_ms / 1000.0;
        /* Ease the toggle knob toward its target. */
        float target = e->toggle_on ? 1.0f : 0.0f;
        float step = (float)(dt_ms / 120.0);
        if (e->toggle_anim < target)
            e->toggle_anim = clampf(e->toggle_anim + step, 0, target);
        else if (e->toggle_anim > target)
            e->toggle_anim = clampf(e->toggle_anim - step, target, 1);
    }
    e->last_frame_time = now;
    e->frame_count++;

    if (e->window_frames >= 120) {
        double avg = e->sum_ms_window / (double)e->window_frames;
        LOGI("frame timing: avg=%.2fms worst=%.2fms fps=%.1f taps=%d res=%dx%d frames=%ld",
             avg, e->worst_ms_window, avg > 0 ? 1000.0 / avg : 0.0,
             e->taps, e->width, e->height, e->frame_count);
        e->sum_ms_window = 0;
        e->worst_ms_window = 0;
        e->window_frames = 0;
    }

    float W = (float)e->width, H = (float)e->height;
    float u = (W < H ? W : H) / 360.0f; /* layout unit ~ dp */
    if (u < 1.0f) u = 1.0f;
    double t = e->anim_time;

    g_vert_count = 0;

    /* Background + header band (purple -> cyan brand-ish blocks). */
    rect(0, 0, W, H, 0.05f, 0.06f, 0.10f, 1.0f);
    rect(0, 0, W * 0.55f, 6 * u, 0.55f, 0.30f, 0.95f, 1.0f);
    rect(W * 0.55f, 0, W * 0.45f, 6 * u, 0.10f, 0.80f, 0.90f, 1.0f);

    draw_text_fit_centered(W / 2, H * 0.025f, 6 * u, W * 0.88f, "FUSION UI",
                       0.95f, 0.96f, 1.0f);
    draw_text_fit_centered(W / 2, H * 0.025f + 48 * u, 2.8f * u, W * 0.88f,
                       "ANDROID GLES3 - NATIVEACTIVITY", 0.55f, 0.85f, 0.95f);

    /* Counter card. */
    Rect card = card_rect(e);
    panel(card.x, card.y, card.w, card.h, 2.5f * u,
          0.35f, 0.30f, 0.65f, 0.10f, 0.11f, 0.18f);
    draw_text_fit(card.x + 16 * u, card.y + 14 * u, 2.8f * u,
                  card.w * 0.4f, "TAPS", 0.70f, 0.75f, 0.90f);
    char taps_buf[32];
    snprintf(taps_buf, sizeof(taps_buf), "%d", e->taps);
    draw_text_fit_centered(W / 2, card.y + card.h * 0.30f, 10 * u,
                           card.w * 0.8f, taps_buf, 0.20f, 0.95f, 0.85f);
    /* Animated square sweeping the card (pauses with the toggle). */
    float sweep = (float)fmod(t * 0.45, 1.0);
    float sq = 12 * u;
    rect(card.x + 16 * u + sweep * (card.w - 32 * u - sq),
         card.y + card.h - 22 * u, sq, sq, 0.95f, 0.45f, 0.85f, 1.0f);

    /* Button. Flashes briefly after a press. */
    Rect btn = button_rect(e);
    bool flash = (now - e->press_time) < 0.18;
    if (flash)
        panel(btn.x, btn.y, btn.w, btn.h, 3 * u, 0.20f, 0.95f, 0.85f,
              0.10f, 0.75f, 0.65f);
    else
        panel(btn.x, btn.y, btn.w, btn.h, 3 * u, 0.55f, 0.30f, 0.95f,
              0.32f, 0.18f, 0.62f);
    draw_text_fit_centered(W / 2, btn.y + btn.h / 2 - 11 * u, 3.6f * u,
                           btn.w * 0.88f, "TAP BUTTON", 1.0f, 1.0f, 1.0f);

    /* Text field: tap to focus, on-screen keyboard sheet types into it. */
    Rect fld = field_rect(e);
    char field_label[48];
    snprintf(field_label, sizeof(field_label), "TEXT FIELD  %d/24",
             e->text_len);
    draw_text_fit(fld.x, fld.y - 24 * u, 2.6f * u, fld.w, field_label,
                  0.70f, 0.85f, 0.95f);
    if (e->field_focused)
        panel(fld.x, fld.y, fld.w, fld.h, 3 * u, 0.20f, 0.95f, 0.85f,
              0.07f, 0.10f, 0.14f);
    else
        panel(fld.x, fld.y, fld.w, fld.h, 3 * u, 0.35f, 0.30f, 0.65f,
              0.07f, 0.08f, 0.13f);
    if (e->text_len > 0) {
        float px = fit_px(e->text, 3.6f * u, fld.w - 36 * u);
        draw_text(fld.x + 14 * u, fld.y + fld.h / 2 - 3.5f * px, px,
                  e->text, 0.95f, 0.96f, 1.0f);
        if (e->field_focused && fmod(now * 1.6, 1.0) < 0.6)
            rect(fld.x + 16 * u + text_width(e->text, px),
                 fld.y + fld.h / 2 - 3.5f * px, 3 * u, 7 * px,
                 0.20f, 0.95f, 0.85f, 1.0f);
    } else {
        draw_text_fit(fld.x + 14 * u, fld.y + fld.h / 2 - 10 * u, 3 * u,
                      fld.w - 28 * u,
                      e->field_focused ? "TYPE ON KEYBOARD BELOW"
                                       : "TAP TO TYPE",
                      0.45f, 0.50f, 0.62f);
        if (e->field_focused && fmod(now * 1.6, 1.0) < 0.6)
            rect(fld.x + 14 * u, fld.y + fld.h / 2 - 12 * u, 3 * u, 24 * u,
                 0.20f, 0.95f, 0.85f, 1.0f);
    }

    /* Toggle switch: tap to flip. Controls animation + image colour. */
    Rect tog = toggle_rect(e);
    draw_text_fit(W * 0.08f, tog.y + tog.h / 2 - 10 * u, 3 * u,
                  W * 0.56f, "ANIMATION", 0.92f, 0.93f, 1.0f);
    float ta = e->toggle_anim;
    /* Track: rounded ends via circles, colour lerps grey -> teal. */
    float tr = lerpf(0.30f, 0.10f, ta), tg = lerpf(0.32f, 0.75f, ta),
          tb = lerpf(0.40f, 0.65f, ta);
    float tog_r = tog.h / 2;
    rect(tog.x + tog_r, tog.y, tog.w - 2 * tog_r, tog.h, tr, tg, tb, 1.0f);
    circle(tog.x + tog_r, tog.y + tog_r, tog_r, tr, tg, tb, 1.0f);
    circle(tog.x + tog.w - tog_r, tog.y + tog_r, tog_r, tr, tg, tb, 1.0f);
    float knob_x = tog.x + tog_r + ta * (tog.w - 2 * tog_r);
    circle(knob_x, tog.y + tog_r, tog_r - 4 * u, 0.96f, 0.97f, 1.0f, 1.0f);
    draw_text_fit(W * 0.56f, tog.y + tog.h / 2 - 8 * u, 2.4f * u,
                  W * 0.10f, e->toggle_on ? "ON" : "OFF",
                           e->toggle_on ? 0.20f : 0.55f,
                           e->toggle_on ? 0.95f : 0.58f,
                           e->toggle_on ? 0.85f : 0.68f);

    /* Slider: drag (or tap) to set; shifts the image hue below. */
    Rect sld = slider_rect(e);
    char slider_label[48];
    snprintf(slider_label, sizeof(slider_label), "SLIDER - IMAGE HUE  %d%%",
             (int)(e->slider * 100.0f + 0.5f));
    draw_text_fit(sld.x, sld.y - 24 * u, 2.6f * u, sld.w, slider_label,
                  0.70f, 0.85f, 0.95f);
    float track_y = sld.y + sld.h / 2;
    float track_h = 8 * u;
    rect(sld.x, track_y - track_h / 2, sld.w, track_h,
         0.25f, 0.27f, 0.38f, 1.0f);
    rect(sld.x, track_y - track_h / 2, sld.w * e->slider, track_h,
         0.55f, 0.30f, 0.95f, 1.0f);
    float knob_r = sld.h * 0.42f;
    float sknob_x = sld.x + e->slider * sld.w;
    circle(sknob_x, track_y, knob_r, 0.20f, 0.90f, 0.85f, 1.0f);
    circle(sknob_x, track_y, knob_r - 5 * u, 0.95f, 0.96f, 1.0f, 1.0f);

    /* Image panel: procedural gradient (slider = hue, toggle off =
     * greyscale + frozen), animated light bars, sun disc. */
    Rect img = image_rect(e);
    float s = e->slider;
    float c[4][3] = {
        {lerpf(0.55f, 0.95f, s), lerpf(0.30f, 0.45f, s), lerpf(0.95f, 0.20f, s)},
        {lerpf(0.10f, 0.95f, s), lerpf(0.80f, 0.85f, s), lerpf(0.90f, 0.25f, s)},
        {lerpf(0.15f, 0.20f, s), lerpf(0.10f, 0.75f, s), lerpf(0.45f, 0.35f, s)},
        {lerpf(0.90f, 0.15f, s), lerpf(0.35f, 0.30f, s), lerpf(0.75f, 0.95f, s)},
    };
    if (!e->toggle_on)
        for (int i = 0; i < 4; i++) {
            float gray = 0.35f * c[i][0] + 0.5f * c[i][1] + 0.15f * c[i][2];
            c[i][0] = c[i][1] = c[i][2] = gray;
        }
    panel(img.x, img.y, img.w, img.h, 2.5f * u, 0.35f, 0.30f, 0.65f,
          0.08f, 0.09f, 0.15f);
    float ix = img.x + 4 * u, iy = img.y + 4 * u;
    float iw = img.w - 8 * u, ih = img.h - 8 * u;
    rect_grad(ix, iy, iw, ih,
              c[0][0], c[0][1], c[0][2], c[1][0], c[1][1], c[1][2],
              c[2][0], c[2][1], c[2][2], c[3][0], c[3][1], c[3][2]);
    /* Moving light bars, clipped to the panel by construction. */
    int bars = 36;
    for (int i = 0; i < bars; i++) {
        float bx2 = ix + iw * i / bars;
        float wave = 0.5f + 0.5f * sinf((float)i * 0.55f - (float)t * 2.2f);
        rect(bx2, iy, iw / bars + 1.0f, ih, 1.0f, 1.0f, 1.0f,
             0.16f * wave * wave);
    }
    float sun_r = ih * 0.26f;
    float sun_x = ix + iw * (0.15f + 0.7f * s);
    circle(sun_x, iy + ih * 0.38f, sun_r, 1.0f, 0.92f, 0.55f, 0.95f);
    draw_text_fit(img.x + 14 * u, img.y + img.h - 26 * u, 2.6f * u,
                  img.w - 28 * u, "IMAGE - PROCEDURAL GRADIENT",
                  1.0f, 1.0f, 1.0f);

    /* Touch marker (fades after 0.6 s). */
    double touch_age = now - e->touch_time;
    if (e->touch_time > 0 && touch_age < 0.6) {
        float a = 1.0f - (float)(touch_age / 0.6);
        float m = 16 * u;
        rect(e->touch_x - m, e->touch_y - 2 * u, 2 * m, 4 * u,
             1.0f, 0.85f, 0.25f, a);
        rect(e->touch_x - 2 * u, e->touch_y - m, 4 * u, 2 * m,
             1.0f, 0.85f, 0.25f, a);
    }

    /* Scrollable widget list (drag to scroll, scissor-clipped). */
    Rect lst = list_rect(e);
    panel(lst.x, lst.y, lst.w, lst.h, 2.5f * u, 0.35f, 0.30f, 0.65f,
          0.08f, 0.09f, 0.15f);
    draw_text_fit(lst.x + 14 * u, lst.y + 10 * u, 2.6f * u, lst.w - 28 * u,
                  "SCROLL LIST - DRAG", 0.70f, 0.85f, 0.95f);

    glViewport(0, 0, e->width, e->height);
    glClearColor(0.05f, 0.06f, 0.10f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    flush_verts(e, W, H);

    float row_h = 40 * u;
    float list_top = lst.y + 46 * u;
    float view_h = lst.h - 54 * u;
    int rows = 20;
    float content_h = rows * row_h;
    float max_scroll = content_h - view_h;
    if (max_scroll < 0) max_scroll = 0;
    if (e->scroll_y > max_scroll) e->scroll_y = max_scroll;
    if (e->scroll_y < 0) e->scroll_y = 0;
    glEnable(GL_SCISSOR_TEST);
    glScissor((GLint)(lst.x + 3 * u), (GLint)(H - (lst.y + lst.h - 3 * u)),
              (GLsizei)(lst.w - 6 * u), (GLsizei)(lst.h - 52 * u));
    for (int i = 0; i < rows; i++) {
        float ry = list_top + i * row_h - e->scroll_y;
        if (ry + row_h < list_top || ry > lst.y + lst.h) continue;
        if (i % 2 == 0)
            rect(lst.x + 8 * u, ry + 3 * u, lst.w - 16 * u, row_h - 6 * u,
                 0.13f, 0.14f, 0.24f, 1.0f);
        char row[64];
        snprintf(row, sizeof(row), "WIDGET ROW %d", i + 1);
        draw_text_fit(lst.x + 20 * u, ry + row_h / 2 - 9 * u, 2.6f * u,
                      lst.w - 40 * u, row, 0.92f, 0.93f, 1.0f);
    }
    flush_verts(e, W, H);
    glDisable(GL_SCISSOR_TEST);
    /* Scrollbar thumb. */
    if (max_scroll > 0) {
        float thumb_h = view_h * view_h / content_h;
        float thumb_y = list_top + (view_h - thumb_h) * e->scroll_y / max_scroll;
        rect(lst.x + lst.w - 10 * u, thumb_y, 4 * u, thumb_h,
             0.20f, 0.90f, 0.85f, 1.0f);
    }

    /* Footer: live frame timing. */
    char perf[96];
    double fps = e->ema_frame_ms > 0 ? 1000.0 / e->ema_frame_ms : 0.0;
    snprintf(perf, sizeof(perf), "FPS %.0f  %.1f MS  F%ld",
             fps, e->ema_frame_ms, e->frame_count);
    draw_text_fit_centered(W / 2, H * 0.845f, 3 * u, W * 0.92f, perf,
                       0.65f, 0.90f, 0.70f);
    char res[64];
    snprintf(res, sizeof(res), "%d X %d", e->width, e->height);
    draw_text_fit_centered(W / 2, H * 0.845f + 34 * u, 2.4f * u, W * 0.92f, res,
                       0.45f, 0.50f, 0.62f);

    /* Keyboard sheet overlays scroll list + footer while focused. */
    if (e->field_focused) draw_keyboard(e, u, now);

    flush_verts(e, W, H);

    if (!eglSwapBuffers(e->display, e->surface))
        LOGE("eglSwapBuffers failed: 0x%x", eglGetError());
}

/* ------------------------------------------------------------------ */
/* Input + lifecycle                                                   */
/* ------------------------------------------------------------------ */
static void text_append(Engine *e, char c) {
    if (e->text_len >= 24) return;
    e->text[e->text_len++] = c;
    e->text[e->text_len] = '\0';
    LOGI("text field: \"%s\"", e->text);
}
static void text_backspace(Engine *e) {
    if (e->text_len <= 0) return;
    e->text[--e->text_len] = '\0';
    LOGI("text field: \"%s\"", e->text);
}

static int32_t on_input(struct android_app *app, AInputEvent *event) {
    Engine *e = (Engine *)app->userData;

    /* Hardware keyboard (Bluetooth/USB/emulator): A-Z, 0-9, space,
     * delete, enter-to-unfocus. NativeActivity gives no IME, hence the
     * on-screen keyboard sheet for touch typing. */
    if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_KEY) {
        if (AKeyEvent_getAction(event) != AKEY_EVENT_ACTION_DOWN) return 0;
        int32_t code = AKeyEvent_getKeyCode(event);
        if (code >= AKEYCODE_A && code <= AKEYCODE_Z)
            text_append(e, (char)('A' + code - AKEYCODE_A));
        else if (code >= AKEYCODE_0 && code <= AKEYCODE_9)
            text_append(e, (char)('0' + code - AKEYCODE_0));
        else if (code == AKEYCODE_SPACE) text_append(e, ' ');
        else if (code == AKEYCODE_DEL) text_backspace(e);
        else if (code == AKEYCODE_ENTER) e->field_focused = false;
        else return 0;
        return 1;
    }
    if (AInputEvent_getType(event) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int32_t action = AMotionEvent_getAction(event) & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(event, 0);
    float y = AMotionEvent_getY(event, 0);
    if (action == AMOTION_EVENT_ACTION_MOVE) {
        if (e->dragging_slider) {
            Rect sld = slider_rect(e);
            e->slider = clampf((x - sld.x) / sld.w, 0.0f, 1.0f);
            return 1;
        }
        if (e->dragging_scroll) {
            e->scroll_y -= (y - e->last_touch_y);
            if (e->scroll_y < 0) e->scroll_y = 0;
            e->last_touch_y = y;
            return 1;
        }
        return 0;
    }
    if (action == AMOTION_EVENT_ACTION_UP ||
        action == AMOTION_EVENT_ACTION_CANCEL) {
        if (e->dragging_slider)
            LOGI("slider set to %.0f%%", e->slider * 100.0f);
        e->dragging_scroll = false;
        e->dragging_slider = false;
        return 1;
    }
    if (action != AMOTION_EVENT_ACTION_DOWN) return 0;
    e->last_touch_y = y;
    e->touch_x = x;
    e->touch_y = y;
    e->touch_time = now_seconds();

    /* Keyboard sheet first while it is up; a tap outside it (and outside
     * the field) just dismisses it, like a real IME. */
    if (e->field_focused) {
        if (in_rect(keyboard_rect(e), x, y)) {
            for (int row = 0; row < 4; row++)
                for (int col = 0; col < 10; col++) {
                    Rect k; char code;
                    if (!kb_key_rect(e, row, col, &k, &code)) continue;
                    if (!in_rect(k, x, y)) continue;
                    e->key_flash = code;
                    e->key_flash_time = e->touch_time;
                    if (code == '\b') text_backspace(e);
                    else if (code == '\n') {
                        e->field_focused = false;
                        LOGI("text field done: \"%s\"", e->text);
                    } else text_append(e, code);
                    return 1;
                }
            return 1;
        }
        if (!in_rect(field_rect(e), x, y)) {
            e->field_focused = false;
            return 1;
        }
        return 1; /* tap on the focused field: keep keyboard up */
    }

    if (in_rect(field_rect(e), x, y)) {
        e->field_focused = true;
        LOGI("text field focused");
        return 1;
    }
    if (in_rect(toggle_rect(e), x, y)) {
        e->toggle_on = !e->toggle_on;
        LOGI("toggle animation %s", e->toggle_on ? "ON" : "OFF");
        return 1;
    }
    if (in_rect(slider_rect(e), x, y)) {
        Rect sld = slider_rect(e);
        e->dragging_slider = true;
        e->slider = clampf((x - sld.x) / sld.w, 0.0f, 1.0f);
        return 1;
    }
    if (in_rect(list_rect(e), x, y)) {
        e->dragging_scroll = true;
        return 1;
    }
    if (in_rect(button_rect(e), x, y)) {
        e->taps++;
        e->press_time = e->touch_time;
        LOGI("button tap #%d at (%.0f, %.0f)", e->taps, x, y);
    } else {
        LOGI("touch outside widgets at (%.0f, %.0f)", x, y);
    }
    return 1;
}

static void on_cmd(struct android_app *app, int32_t cmd) {
    Engine *e = (Engine *)app->userData;
    switch (cmd) {
    case APP_CMD_INIT_WINDOW:
        if (app->window != NULL) {
            e->has_window = engine_init_gl(e);
            e->last_frame_time = 0;
        }
        break;
    case APP_CMD_TERM_WINDOW:
        engine_term_gl(e);
        break;
    case APP_CMD_GAINED_FOCUS:
        e->focused = true;
        e->last_frame_time = 0;
        break;
    case APP_CMD_LOST_FOCUS:
        e->focused = false;
        break;
    case APP_CMD_DESTROY:
        LOGI("destroy: taps=%d frames=%ld", e->taps, e->frame_count);
        break;
    default:
        break;
    }
}

void android_main(struct android_app *app) {
    Engine engine;
    memset(&engine, 0, sizeof(engine));
    engine.app = app;
    engine.display = EGL_NO_DISPLAY;
    engine.surface = EGL_NO_SURFACE;
    engine.context = EGL_NO_CONTEXT;
    engine.start_time = now_seconds();
    engine.toggle_on = true;
    engine.toggle_anim = 1.0f;
    engine.slider = 0.65f;
    app->userData = &engine;
    app->onAppCmd = on_cmd;
    app->onInputEvent = on_input;
    LOGI("Fusion UI proof starting (NativeActivity, GLES3)");

    while (!app->destroyRequested) {
        int events = 0;
        struct android_poll_source *source = NULL;
        /* Poll without blocking while we can draw; block when paused. */
        int timeout = (engine.has_window && engine.focused) ? 0 : -1;
        if (ALooper_pollOnce(timeout, NULL, &events, (void **)&source) >= 0
            && source != NULL)
            source->process(app, source);

        if (engine.has_window && engine.focused)
            engine_draw(&engine);
    }
    engine_term_gl(&engine);
    LOGI("Fusion UI proof exiting");
}
