package org.aeoncorex.fusionui;

import android.app.Activity;
import android.opengl.GLSurfaceView;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.text.Editable;
import android.text.InputType;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.WindowInsets;
import android.view.WindowInsetsAnimation;
import android.view.WindowManager;
import android.view.View;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityNodeProvider;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.Toast;

import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Fusion UI Android bridge activity.
 *
 * The app itself is the XPhage engine in native code drawn by
 * a GLSurfaceView (GLES3 display list). This is a REGULAR
 * Activity, deliberately NOT NativeActivity: NativeActivity
 * windows never reliably raised Gboard for the overlay editor
 * (phone-verified 2026-12-14, v7/.xui builds), and their
 * edge-to-edge surface put the title under the status bar.
 * A normal Activity content view sits below the status bar
 * and its EditText gets native IME focus. This is the ONLY
 * Java in the app; it owns:
 *
 *  - System IME: a transparent EditText overlaying the
 *    engine text field at its real bounds. When the
 *    engine text field gains focus (touch or accessibility), the
 *    bridge seeds the editor with the field text and raises the
 *    real system keyboard (Bangla IME, autocorrect, voice, ...).
 *    Composing text streams to the engine as preedit
 *    (fusion_ime_update, underlined in the field); committed
 *    changes sync whole-text + caret (fusion_ime_set_text).
 *  - Accessibility: an AccessibilityNodeProvider over the decor
 *    view exposing the engine semantic tree
 *    (fusion_a11y_tree snapshot) as virtual nodes with roles,
 *    labels, screen bounds, checked/range state and actions
 *    (click/focus/increment/decrement/scroll) that call back into
 *    the engine (fusion_a11y_action). TalkBack explores and
 *    activates the real widgets.
 *
 * All bridge calls queue into the native frame thread; snapshots
 * are polled. There is NO engine keyboard: Gboard (the real
 * system IME) is the only keyboard.
 */
public class FusionActivity extends Activity {
    static { System.loadLibrary("fusion"); }

    private native void nativeSurfaceCreated();
    private native void nativeSurfaceChanged(int w, int h);
    private native void nativeDrawFrame();
    private native void nativePointer(int kind, float x, float y);
    private native void nativeKey(int code);
    private native void nativeSetImeBridge();
    private native String nativeA11ySnapshot();
    private native void nativeA11yAction(int id, int action);
    private native boolean nativeFieldFocused();
    private native String nativeFieldText();
    private native int nativeThemeBg();
    private native void nativeImeBegin();
    private native void nativeImeUpdate(String text);
    private native void nativeImeCommit(String text);
    private native void nativeImeCancel();
    private native void nativeImeSetText(String text, int caretBytes);
    private native void nativeImeDelete(int before, int after);
    private native void nativeUnfocus();
    private native void nativeImeVisible(boolean visible);
    private native void nativeFocusField();
    private native void nativeInsets(int topPx, int bottomPx);
    private native void nativeImePan(int panPx);
    private native String nativePollHook();
    private native void nativeClipboardSync(String text);
    private native void nativeLongPress(float x, float y);
    private native void nativePointerId(int kind, int pid,
                                        float x, float y);
    private native void nativeStoreProvide(String blob);
    private native void nativeLifecycle(int event);
    // Vulkan backend (backends/vulkan): only present in
    // FUSION_BACKEND=vulkan builds. Calling them in a GLES3
    // build throws UnsatisfiedLinkError, caught as the loud
    // fallback signal. Return false = fall back to GLES3.
    private native boolean nativeVulkanStart(
            android.view.Surface surface, int w, int h);
    private native void nativeVulkanResize(int w, int h);
    private native boolean nativeVulkanDrawFrame();
    private native void nativeVulkanStop();

    // ------------------------------------------------ text-run contract (P0-3/P1-6)
    // The shell is the shaper: Android Paint (HarfBuzz/Minikin +
    // FreeType) measures and rasterises shaped clusters at
    // NATURAL size. The engine caches the measured advance
    // (fusion_text_metrics_provide) and lays out caret/wrap with
    // it; nothing is ever squeezed to fit an invented box (the
    // old setTextScaleX path is gone).
    //
    // Fallback chain (P1-6): registered asset font (fontId > 0,
    // Typeface.createFromAsset) -> system per-script font via
    // Paint's own fallback (Noto Bengali / CJK / Arabic / emoji)
    // -> .notdef. Emoji (P2): the packed atlas is RGBA
    // (premultiplied). Monochrome clusters rasterise white, so
    // the shader tints them with the DL text colour; colour
    // emoji keep their own saturated RGB and paint in colour.
    // Grey/white parts of an emoji still take the text tint --
    // stated limit of the saturation test in the shader.
    private static final Map<Integer, Typeface> registeredFonts =
            new HashMap<>();
    private static FusionActivity instance;

    private static Typeface typefaceFor(int weight, int family,
                                        int fontId) {
        Typeface base = null;
        if (fontId > 0) base = registeredFonts.get(fontId);
        if (base == null) {
            base = family == 1 ? Typeface.MONOSPACE
                    : Typeface.DEFAULT;
        }
        if (android.os.Build.VERSION.SDK_INT >= 28) {
            return Typeface.create(base, weight, false);
        }
        return weight >= 600
                ? Typeface.create(base, Typeface.BOLD) : base;
    }

    private static Paint runPaint(float textSizePx, int weight,
                                  int family, int fontId) {
        Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        paint.setColor(Color.WHITE);
        paint.setTextSize(textSizePx);
        paint.setTypeface(typefaceFor(weight, family, fontId));
        return paint;
    }

    /** Register an XPM/app asset font (engine fontId). */
    public static boolean registerFontAsset(int fontId, String asset) {
        if (instance == null || asset == null) return false;
        try {
            Typeface tf = Typeface.createFromAsset(
                    instance.getAssets(), asset);
            if (tf == null) return false;
            registeredFonts.put(fontId, tf);
            Log.i("FusionUI", "font registered id=" + fontId
                    + " asset=" + asset);
            return true;
        } catch (RuntimeException ex) {
            Log.e("FusionUI", "font load failed " + asset, ex);
            return false;
        }
    }

    /**
     * Measure one shaped cluster: returns
     * {advance, ascent, descent} in milli-physical-px at
     * textSizePx. The shell converts to logical milli-px.
     */
    public static int[] measureRun(String text, float textSizePx,
                                   int weight, int family,
                                   int fontId) {
        Paint paint = runPaint(textSizePx, weight, family, fontId);
        Paint.FontMetrics fm = paint.getFontMetrics();
        return new int[] {
            Math.round(paint.measureText(text) * 1000f),
            Math.round(-fm.ascent * 1000f),
            Math.round(fm.descent * 1000f)
        };
    }

    /**
     * Rasterise one shaped cluster into a w*h premultiplied
     * RGBA bitmap at natural size: baseline at -ascent + padPx,
     * pen at padPx. w/h come from the measured advance/metrics
     * plus pad, so glyphs are never scaled horizontally.
     * Monochrome text paints white (premultiplied rgb = alpha,
     * shader tints it); colour emoji ignore the paint colour
     * and keep their own RGB. Premultiplied storage keeps
     * linear filtering fringe-free; the shader unpremultiplies.
     *
     * JNI contract: the shell looks this up as
     * (Ljava/lang/String;FIIIIII)[B -- SIX int params. The
     * Stage B signature declared five, GetStaticMethodID
     * failed silently, every shaped cluster got UV (0,0) and
     * Bangla typed into the Capsid search field was invisible
     * while the query still filtered (phone report
     * 2026-12-15). tests/run_tests.sh now derives the JNI
     * signature from this declaration and compares.
     */
    public static byte[] renderRunRgba(String text,
                                       float textSizePx,
                                       int weight, int family,
                                       int fontId, int w, int h,
                                       int padPx) {
        byte[] out = new byte[Math.max(0, w * h * 4)];
        if (w <= 0 || h <= 0 || text == null || text.isEmpty()) {
            return out;
        }
        Bitmap bmp = Bitmap.createBitmap(w, h,
                Bitmap.Config.ARGB_8888);
        Canvas canvas = new Canvas(bmp);
        Paint paint = runPaint(textSizePx, weight, family, fontId);
        Paint.FontMetrics fm = paint.getFontMetrics();
        canvas.drawText(text, padPx, padPx - fm.ascent, paint);
        int[] px = new int[w * h];
        bmp.getPixels(px, 0, w, 0, 0, w, h);
        for (int i = 0; i < px.length; i++) {
            int a = px[i] >>> 24;
            int o = i * 4;
            out[o] = (byte) ((((px[i] >> 16) & 255) * a) / 255);
            out[o + 1] = (byte) ((((px[i] >> 8) & 255) * a) / 255);
            out[o + 2] = (byte) (((px[i] & 255) * a) / 255);
            out[o + 3] = (byte) a;
        }
        bmp.recycle();
        return out;
    }

    // Engine a11y action ids (src/aeoncorex/fusion/core/core.xp FUSION_A11Y_*).
    private static final int A11Y_CLICK = 0;
    private static final int A11Y_FOCUS = 1;
    private static final int A11Y_INCREMENT = 2;
    private static final int A11Y_DECREMENT = 3;
    private static final int A11Y_SCROLL_FORWARD = 4;
    private static final int A11Y_SCROLL_BACKWARD = 5;

    private EditText editor;
    private GLSurfaceView glView;
    private SurfaceView vkView;
    private Thread vkThread;
    private volatile boolean vkRunning;
    private volatile boolean vkPaused;
    private boolean vulkanRequested;
    private FrameLayout root;
    private boolean syncingEditor;
    private boolean imeShown;
    private boolean bridgeReady;
    private boolean imeVisible;
    private int imeBottomPx;
    private int panPx;
    private boolean wasFieldFocused;
    private int statusInsetPx;
    private int navInsetPx;
    private String lastKnownFieldText = "";
    private long editorFocusGraceUntilMs;
    private String editorBoundsKey = "";
    private boolean editorMultiline;
    private int imeShowAttempts;
    private long lastImeShowMs;
    private String lastSnapshot = "";
    private float downX;
    private float downY;
    private boolean longPressFired;
    private final Runnable longPressRunnable = () -> {
        if (!longPressFired) {
            longPressFired = true;
            try {
                nativeLongPress(downX, downY);
            } catch (UnsatisfiedLinkError ignored) {}
        }
    };
    private int a11yFocusedVirtualId = View.NO_ID;
    private final Handler handler = new Handler(Looper.getMainLooper());

    private static final class Node {
        String role;
        String label;
        int x, y, w, h;
        boolean focusable;
        boolean focused;
        int id;
        int value;
        boolean checked;
        int min, max;
        int live;
        boolean adjust;
        int gen;
        String hint = "";
        int virtualId;
    }

    // Stable TalkBack virtual ids keyed on (engine id, node
    // generation): engine ids recycle through the free list,
    // so id+1 alone would let TalkBack focus/actions land on
    // a different widget after a rebuild. A recycled slot is
    // a new virtual node; ids are never reused in-session.
    private final Map<Long, Integer> virtualIds = new HashMap<>();
    private int nextVirtualId = 1;

    private float snapshotScale = 1f;
    private List<Node> snapshotNodes = new ArrayList<>();

    private static final Pattern NODE_LINE = Pattern.compile(
            "^(\\S+) \"(.*)\" (-?\\d+) (-?\\d+) (-?\\d+) (-?\\d+) " +
            "focusable=(\\d) focused=(\\d) id=(\\d+) value=(-?\\d+) " +
            "checked=(\\d) min=(-?\\d+) max=(-?\\d+)" +
            "(?: live=(\\d) adjust=(\\d))?" +
            "(?: gen=(\\d+) hint=\"(.*)\")?$");
    private static final Pattern ANNOUNCE_LINE = Pattern.compile(
            "^announce (\\d+) \"(.*)\"$");
    private int lastAnnounceSeq = 0;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        instance = this;
        // Normal Activity window: NOT edge-to-edge, so content
        // starts below the status bar and the title can never
        // overlap the clock/icons. Bars painted app background.
        getWindow().addFlags(WindowManager.LayoutParams
                .FLAG_DRAWS_SYSTEM_BAR_BACKGROUNDS);
        getWindow().setStatusBarColor(Color.rgb(13, 13, 26));
        getWindow().setNavigationBarColor(Color.rgb(13, 13, 26));

        root = new FrameLayout(this);
        root.setBackgroundColor(Color.rgb(13, 13, 26));
        root.setContentDescription("Fusion UI");

        // Backend selection: GLES3 is the default and the
        // fallback. Vulkan only when the build stamps
        // meta-data org.aeoncorex.fusionui.BACKEND=vulkan
        // (build-apk.sh FUSION_BACKEND=vulkan) or an intent
        // extra fusion_backend=vulkan asks for it (then a
        // GLES3 build falls back loudly, see startVulkan).
        vulkanRequested = "vulkan".equals(backendName());
        if (vulkanRequested) {
            vkView = makeVulkanView();
            root.addView(vkView, new FrameLayout.LayoutParams(
                    FrameLayout.LayoutParams.MATCH_PARENT,
                    FrameLayout.LayoutParams.MATCH_PARENT));
        } else {
            glView = makeGlView();
            root.addView(glView, new FrameLayout.LayoutParams(
                    FrameLayout.LayoutParams.MATCH_PARENT,
                    FrameLayout.LayoutParams.MATCH_PARENT));
        }
        setContentView(root);

        // Real EditText overlay + a11y + IME visibility,
        // installed immediately: libfusion is loaded in the
        // static block, no NativeActivity load race.
        installEditor(root);
        installAccessibility(root);
        installImeVisibility(getWindow().getDecorView());
        nativeSetImeBridge();
        bridgeReady = true;
        String savedSession = storeRead("capsid-state");
        if (savedSession != null && !savedSession.isEmpty()) {
            try { nativeStoreProvide(savedSession); }
            catch (UnsatisfiedLinkError ignored) {}
        }
        handler.postDelayed(this::pollBridge, 150);
    }


    private String backendName() {
        String extra = getIntent() != null
                ? getIntent().getStringExtra("fusion_backend") : null;
        if (extra != null && !extra.isEmpty()) return extra;
        try {
            android.content.pm.ApplicationInfo info =
                    getPackageManager().getApplicationInfo(
                            getPackageName(),
                            android.content.pm.PackageManager
                                    .GET_META_DATA);
            if (info.metaData != null) {
                String meta = info.metaData.getString(
                        "org.aeoncorex.fusionui.BACKEND");
                if (meta != null) return meta;
            }
        } catch (Exception ignored) {}
        return "gles3";
    }

    private GLSurfaceView makeGlView() {
        GLSurfaceView view = new GLSurfaceView(this);
        view.setEGLContextClientVersion(3);
        view.setRenderer(new GLSurfaceView.Renderer() {
            @Override public void onSurfaceCreated(
                    GL10 gl, EGLConfig config) {
                nativeSurfaceCreated();
            }
            @Override public void onSurfaceChanged(
                    GL10 gl, int w, int h) {
                nativeSurfaceChanged(w, h);
            }
            @Override public void onDrawFrame(GL10 gl) {
                nativeDrawFrame();
            }
        });
        view.setRenderMode(GLSurfaceView.RENDERMODE_CONTINUOUSLY);
        view.setOnTouchListener((v, ev) -> {
            dispatchTouch(ev, 0f, 0f);
            return true;
        });
        return view;
    }

    // Vulkan presentation: a plain SurfaceView + render
    // thread driving the native swapchain. Any failure
    // (no Vulkan device, no swapchain queue, GLES3-only
    // build, present error) falls back to GLES3 LOUDLY:
    // log + toast + view swap, never a black screen.
    private SurfaceView makeVulkanView() {
        SurfaceView view = new SurfaceView(this);
        view.setOnTouchListener((v, ev) -> {
            dispatchTouch(ev, 0f, 0f);
            return true;
        });
        view.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder holder) {
                startVulkanThread(holder);
            }
            @Override public void surfaceChanged(
                    SurfaceHolder holder, int format, int w, int h) {
                try { nativeVulkanResize(w, h); }
                catch (UnsatisfiedLinkError ignored) {}
            }
            @Override public void surfaceDestroyed(SurfaceHolder holder) {
                stopVulkanThread();
            }
        });
        return view;
    }

    private void startVulkanThread(SurfaceHolder holder) {
        stopVulkanThread();
        vkRunning = true;
        vkThread = new Thread(() -> {
            boolean ok = false;
            try {
                android.graphics.Rect frame = holder.getSurfaceFrame();
                ok = nativeVulkanStart(holder.getSurface(),
                        frame.width(), frame.height());
                while (ok && vkRunning) {
                    if (vkPaused) {
                        Thread.sleep(50);
                        continue;
                    }
                    ok = nativeVulkanDrawFrame();
                }
            } catch (UnsatisfiedLinkError e) {
                Log.e("FusionUI", "Vulkan backend not in this build", e);
                ok = false;
            } catch (InterruptedException ignored) {
                return;
            }
            if (!ok && vkRunning) {
                Log.e("FusionUI",
                        "Vulkan failed; falling back to GLES3");
                handler.post(this::fallbackToGles);
            }
        }, "fusion-vulkan");
        vkThread.start();
    }

    private void stopVulkanThread() {
        vkRunning = false;
        if (vkThread != null) {
            try { vkThread.join(2000); }
            catch (InterruptedException ignored) {}
            vkThread = null;
        }
        try { nativeVulkanStop(); }
        catch (UnsatisfiedLinkError ignored) {}
    }

    private void fallbackToGles() {
        if (glView != null) return;
        Toast.makeText(this,
                "Vulkan unavailable, using OpenGL ES 3",
                Toast.LENGTH_LONG).show();
        stopVulkanThread();
        glView = makeGlView();
        if (vkView != null) {
            int index = root.indexOfChild(vkView);
            root.removeView(vkView);
            vkView = null;
            root.addView(glView, index,
                    new FrameLayout.LayoutParams(
                            FrameLayout.LayoutParams.MATCH_PARENT,
                            FrameLayout.LayoutParams.MATCH_PARENT));
        } else {
            root.addView(glView, 0, new FrameLayout.LayoutParams(
                    FrameLayout.LayoutParams.MATCH_PARENT,
                    FrameLayout.LayoutParams.MATCH_PARENT));
        }
        glView.onResume();
    }

    // Multi-touch dispatch (P1-3): every pointer is forwarded
    // with its platform id; the engine recogniser promotes a
    // second finger to pinch/two-finger pan and cancels tap /
    // scroll / long-press. Long-press timer only runs for a
    // still single finger within slop.
    private void dispatchTouch(MotionEvent ev, float ox, float oy) {
        int action = ev.getActionMasked();
        int idx = ev.getActionIndex();
        try {
            switch (action) {
                case MotionEvent.ACTION_DOWN:
                    downX = ev.getX() + ox;
                    downY = ev.getY() + oy;
                    longPressFired = false;
                    handler.postDelayed(longPressRunnable, 500);
                    nativePointerId(0, ev.getPointerId(0),
                            ev.getX() + ox, ev.getY() + oy);
                    break;
                case MotionEvent.ACTION_POINTER_DOWN:
                    handler.removeCallbacks(longPressRunnable);
                    nativePointerId(0, ev.getPointerId(idx),
                            ev.getX(idx) + ox, ev.getY(idx) + oy);
                    break;
                case MotionEvent.ACTION_MOVE:
                    if (ev.getPointerCount() == 1
                            && (Math.abs(ev.getX() + ox - downX) > 36
                            || Math.abs(ev.getY() + oy - downY) > 36)) {
                        handler.removeCallbacks(longPressRunnable);
                    }
                    for (int i = 0; i < ev.getPointerCount(); i++) {
                        nativePointerId(1, ev.getPointerId(i),
                                ev.getX(i) + ox, ev.getY(i) + oy);
                    }
                    break;
                case MotionEvent.ACTION_POINTER_UP:
                    handler.removeCallbacks(longPressRunnable);
                    nativePointerId(2, ev.getPointerId(idx),
                            ev.getX(idx) + ox, ev.getY(idx) + oy);
                    break;
                case MotionEvent.ACTION_UP:
                    handler.removeCallbacks(longPressRunnable);
                    nativePointerId(2, ev.getPointerId(0),
                            ev.getX() + ox, ev.getY() + oy);
                    break;
                case MotionEvent.ACTION_CANCEL:
                    handler.removeCallbacks(longPressRunnable);
                    for (int i = 0; i < ev.getPointerCount(); i++) {
                        nativePointerId(3, ev.getPointerId(i),
                                ev.getX(i) + ox, ev.getY(i) + oy);
                    }
                    break;
                default:
                    break;
            }
        } catch (UnsatisfiedLinkError ignored) {}
    }

    // App-private store (P1-7): engine store hooks write
    // filesDir/fusion-store-<key>.txt; launch reads the
    // Capsid session blob back into the engine.
    private File storeFile(String key) {
        String safe = key.replaceAll("[^A-Za-z0-9-]", "-");
        return new File(getFilesDir(), "fusion-store-" + safe + ".txt");
    }

    private void storeWrite(String key, String value) {
        // Atomic replace: write tmp + fsync + rename, so
        // process death mid-write can never leave a truncated
        // session blob for the next launch to restore.
        File target = storeFile(key);
        File tmp = new File(target.getParentFile(),
                target.getName() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write(value.getBytes(StandardCharsets.UTF_8));
            out.flush();
            out.getFD().sync();
        } catch (Exception ex) {
            Log.e("FusionUI", "store write failed " + key, ex);
            tmp.delete();
            return;
        }
        if (!tmp.renameTo(target)) {
            Log.e("FusionUI", "store rename failed " + key);
            tmp.delete();
            return;
        }
        Log.i("FusionUI", "store write " + key + " "
                + value.length() + " chars");
    }

    private String storeRead(String key) {
        try {
            File f = storeFile(key);
            if (!f.exists()) return null;
            // Read to EOF: a single read() may short-read and
            // silently truncate the session blob.
            ByteArrayOutputStream buf = new ByteArrayOutputStream();
            try (FileInputStream in = new FileInputStream(f)) {
                byte[] chunk = new byte[8192];
                int read;
                while ((read = in.read(chunk)) >= 0) {
                    buf.write(chunk, 0, read);
                }
            }
            if (buf.size() == 0) return null;
            return new String(buf.toByteArray(),
                    StandardCharsets.UTF_8);
        } catch (Exception ex) {
            Log.e("FusionUI", "store read failed " + key, ex);
            return null;
        }
    }

    @Override protected void onResume() {
        super.onResume();
        vkPaused = false;
        if (glView != null) glView.onResume();
        try { nativeLifecycle(1); }
        catch (UnsatisfiedLinkError ignored) {}
    }

    @Override protected void onPause() {
        try { nativeLifecycle(0); }
        catch (UnsatisfiedLinkError ignored) {}
        vkPaused = true;
        if (glView != null) glView.onPause();
        super.onPause();
    }

    // Hardware keyboard (P1-4): Ctrl/Cmd chords and navigation
    // keys go to the engine (fusion_key: app shortcuts Ctrl+S /
    // Ctrl+P, editor Ctrl+Z/Y/A/C/X/V, arrows/Home/End/Page,
    // Shift+arrows selection, Ctrl+arrows word jump, Ctrl+Home/
    // End document). Plain typing stays with the focused
    // EditText/IME when it has focus; when it does not, letters
    // go to the engine as before.
    @Override public boolean dispatchKeyEvent(KeyEvent ev) {
        if (ev.getAction() == KeyEvent.ACTION_DOWN) {
            int code = ev.getKeyCode();
            boolean ctrl = ev.isCtrlPressed() || ev.isMetaPressed();
            boolean shift = ev.isShiftPressed();
            int key = -1;
            if (ctrl && code >= KeyEvent.KEYCODE_A
                    && code <= KeyEvent.KEYCODE_Z) {
                // Classic control code: A=1 .. Z=26.
                key = 1 + code - KeyEvent.KEYCODE_A;
                if (key == 22) syncClipboardToEngine(); // paste
            } else if (ctrl && code == KeyEvent.KEYCODE_MOVE_HOME) {
                key = 1020;
            } else if (ctrl && code == KeyEvent.KEYCODE_MOVE_END) {
                key = 1021;
            } else if (ctrl && code == KeyEvent.KEYCODE_DPAD_LEFT) {
                key = 1022;
            } else if (ctrl && code == KeyEvent.KEYCODE_DPAD_RIGHT) {
                key = 1023;
            } else if (ctrl && code == KeyEvent.KEYCODE_DEL) {
                key = 1024; // Ctrl+Backspace: delete word back
            } else if (ctrl
                    && code == KeyEvent.KEYCODE_FORWARD_DEL) {
                key = 1025; // Ctrl+Delete: delete word forward
            } else if (shift && code == KeyEvent.KEYCODE_DPAD_LEFT) {
                key = 1014;
            } else if (shift && code == KeyEvent.KEYCODE_DPAD_RIGHT) {
                key = 1015;
            } else if (shift && code == KeyEvent.KEYCODE_DPAD_UP) {
                key = 1016;
            } else if (shift && code == KeyEvent.KEYCODE_DPAD_DOWN) {
                key = 1017;
            } else if (shift && code == KeyEvent.KEYCODE_MOVE_HOME) {
                key = 1018;
            } else if (shift && code == KeyEvent.KEYCODE_MOVE_END) {
                key = 1019;
            } else if (code == KeyEvent.KEYCODE_DPAD_LEFT) key = 1001;
            else if (code == KeyEvent.KEYCODE_DPAD_RIGHT) key = 1002;
            else if (code == KeyEvent.KEYCODE_DPAD_UP) key = 1003;
            else if (code == KeyEvent.KEYCODE_DPAD_DOWN) key = 1004;
            else if (code == KeyEvent.KEYCODE_MOVE_HOME) key = 1005;
            else if (code == KeyEvent.KEYCODE_MOVE_END) key = 1006;
            else if (code == KeyEvent.KEYCODE_FORWARD_DEL) key = 1007;
            else if (code == KeyEvent.KEYCODE_PAGE_UP) key = 1012;
            else if (code == KeyEvent.KEYCODE_PAGE_DOWN) key = 1013;
            else if (code == KeyEvent.KEYCODE_ESCAPE) key = 1010;
            if (key >= 0) {
                // Navigation/chords belong to the engine editor,
                // not the transparent IME overlay (which would
                // move its own invisible caret and desync).
                nativeKey(key);
                return true;
            }
            if (editor == null || !editor.isFocused()) {
                if (code >= KeyEvent.KEYCODE_A
                        && code <= KeyEvent.KEYCODE_Z) {
                    int letter = (shift ? 'A' : 'a')
                            + code - KeyEvent.KEYCODE_A;
                    nativeKey(letter);
                    return true;
                } else if (code >= KeyEvent.KEYCODE_0
                        && code <= KeyEvent.KEYCODE_9) {
                    nativeKey('0' + code - KeyEvent.KEYCODE_0);
                    return true;
                } else if (code == KeyEvent.KEYCODE_SPACE) {
                    nativeKey(32);
                    return true;
                } else if (code == KeyEvent.KEYCODE_DEL) {
                    nativeKey(8);
                    return true;
                } else if (code == KeyEvent.KEYCODE_ENTER) {
                    nativeKey(13);
                    return true;
                } else if (code == KeyEvent.KEYCODE_TAB) {
                    nativeKey(shift ? 1008 : 9);
                    return true;
                }
            }
        }
        return super.dispatchKeyEvent(ev);
    }

    // ------------------------------------------------ clipboard (P1-4)
    private void syncClipboardToEngine() {
        try {
            ClipboardManager cm = (ClipboardManager)
                    getSystemService(Context.CLIPBOARD_SERVICE);
            if (cm != null && cm.hasPrimaryClip()) {
                ClipData clip = cm.getPrimaryClip();
                if (clip != null && clip.getItemCount() > 0) {
                    CharSequence text =
                            clip.getItemAt(0).coerceToText(this);
                    if (text != null) {
                        nativeClipboardSync(text.toString());
                    }
                }
            }
        } catch (RuntimeException ignored) {
            // Clipboard access can throw on some OEM builds;
            // paste then uses the engine's last known copy.
        }
    }

    private void writeSystemClipboard(String text) {
        try {
            ClipboardManager cm = (ClipboardManager)
                    getSystemService(Context.CLIPBOARD_SERVICE);
            if (cm != null) {
                cm.setPrimaryClip(
                        ClipData.newPlainText("Fusion", text));
            }
        } catch (RuntimeException ignored) {}
    }

    // Engine platform hooks, drained via the bridge poll:
    // clipboard:<text> (copy/cut -> system clipboard),
    // font:<id>|<name>|<asset> (register asset font). Haptics /
    // share / notify are logged until their shells land.
    private void drainHooks() {
        for (int i = 0; i < 16; i++) {
            String hook;
            try {
                hook = nativePollHook();
            } catch (UnsatisfiedLinkError ex) {
                return;
            }
            if (hook == null || hook.isEmpty()) return;
            if (hook.equals("clipboard-paste")) {
                syncClipboardToEngine();
                nativeKey(22);
            } else if (hook.startsWith("clipboard:")) {
                writeSystemClipboard(hook.substring(10));
            } else if (hook.startsWith("store:")) {
                int nl = hook.indexOf('\n');
                if (nl > 6) {
                    storeWrite(hook.substring(6, nl),
                            hook.substring(nl + 1));
                }
            } else if (hook.startsWith("store-get:")) {
                String blob = storeRead(hook.substring(10));
                if (blob != null) {
                    try { nativeStoreProvide(blob); }
                    catch (UnsatisfiedLinkError ignored) {}
                }
            } else if (hook.startsWith("font:")) {
                String[] parts = hook.substring(5).split("\\|", 3);
                if (parts.length == 3) {
                    try {
                        registerFontAsset(
                                Integer.parseInt(parts[0]), parts[2]);
                    } catch (NumberFormatException ignored) {}
                }
            } else {
                Log.i("FusionUI", "hook " + hook);
            }
        }
    }

    private boolean tryInstallBridge() {
        return bridgeReady;
    }

    // Gboard handling: adjustNothing (manifest), so the window
    // and GLSurfaceView NEVER resize for the keyboard -- with
    // adjustResize the surface height collapsed, the shell
    // rebuilt the scene at a short logical height, and the
    // whole layout squished into bands (phone screenshot
    // 2026-12-14). Instead the IME bottom inset drives a
    // scene PAN: the scene shifts up only as far as needed to
    // keep the focused field above the keyboard (the .xui
    // field sits near the top, so usually no shift at all),
    // and the keyboard overlays the lower scene.
    private void installImeVisibility(View decor) {
        decor.setOnApplyWindowInsetsListener((v, insets) -> {
            int bottom = 0;
            boolean visible = false;
            if (android.os.Build.VERSION.SDK_INT >= 30) {
                bottom = insets.getInsets(
                        android.view.WindowInsets.Type.ime()).bottom;
                visible = insets.isVisible(
                        android.view.WindowInsets.Type.ime());
            } else {
                Rect r = new Rect();
                v.getWindowVisibleDisplayFrame(r);
                bottom = Math.max(0,
                        v.getRootView().getHeight() - r.bottom);
                visible = bottom > 200;
            }
            if (!visible) bottom = 0;
            imeBottomPx = bottom;
            if (visible != imeVisible) {
                imeVisible = visible;
                Log.i("FusionUI", "imeVisible=" + visible
                        + " imeBottomPx=" + bottom);
                try { nativeImeVisible(visible); }
                catch (UnsatisfiedLinkError ignored) {}
            }
            updatePan();
            return insets;
        });
        // Follow the IME animation frame by frame (API 30+
        // WindowInsetsAnimation): the pan tracks the keyboard
        // as it slides instead of jumping at the end, so the
        // header/field never clip mid-animation. The insets
        // listener above remains the source of final state.
        if (android.os.Build.VERSION.SDK_INT >= 30) {
            decor.setWindowInsetsAnimationCallback(
                    new WindowInsetsAnimation.Callback(
                            WindowInsetsAnimation.Callback
                                    .DISPATCH_MODE_CONTINUE_ON_SUBTREE) {
                        @Override
                        public WindowInsets onProgress(
                                WindowInsets insets,
                                java.util.List<WindowInsetsAnimation>
                                        running) {
                            int bottom = insets.getInsets(
                                    WindowInsets.Type.ime()).bottom;
                            if (bottom != imeBottomPx) {
                                imeBottomPx = bottom;
                                updatePan();
                            }
                            return insets;
                        }
                    });
        }
        decor.requestApplyInsets();
    }

    // Pan = how far the scene must shift up so the text field
    // bottom (plus a margin) clears the keyboard top. Zero
    // when the field is already visible. Applied natively as
    // a draw offset (no scene rebuild, no relayout) and to
    // the editor overlay / a11y bounds so tap targets and
    // TalkBack rects stay on the drawn field.
    private void updatePan() {
        int pan = 0;
        if (imeBottomPx > 0 && root != null && root.getHeight() > 0) {
            // Pan for the FOCUSED field, not whichever textfield
            // the snapshot lists first (a screen can carry a
            // search field plus the editor field).
            Node field = null;
            for (Node n : snapshotNodes) {
                if (!"textfield".equals(n.role)) continue;
                if (field == null) field = n;
                if (n.focused) { field = n; break; }
            }
            if (field != null) {
                // Reveal cap: a tall multiline editor field does
                // NOT need its whole bottom above the keyboard.
                // Panning for the full field bottom shoved the
                // whole scene up and cut the header into the
                // status bar (phone report 2026-12-15: keyboard
                // on, header pan overlap). Reveal at most the
                // first 160 logical px of a tall field -- the
                // field scrolls internally to the caret, and
                // its top (plus header above it) stays put.
                // Short fields (search/input) reveal fully,
                // exactly as before.
                int revealH = Math.min(field.h, 160);
                int revealBottom = Math.round(
                        (field.y + revealH) * snapshotScale);
                int margin = Math.round(24
                        * getResources().getDisplayMetrics().density);
                int visibleBottom = root.getHeight() - imeBottomPx;
                pan = Math.max(0, revealBottom + margin - visibleBottom);
                pan = Math.min(pan, imeBottomPx);
                // Header guard: never pan so far that a field
                // already in the upper screen drags the header
                // off the top. A genuinely low field may still
                // pan past this (normal adjustPan behaviour),
                // because then the field itself starts below
                // the guard line.
                int headerGuard = Math.round(
                        Math.max(0, field.y - 96) * snapshotScale);
                if (field.y <= 320) pan = Math.min(pan, headerGuard);
            }
        }
        if (pan != panPx) {
            panPx = pan;
            Log.i("FusionUI", "scene panPx=" + panPx
                    + " imeBottomPx=" + imeBottomPx);
            try { nativeImePan(panPx); }
            catch (UnsatisfiedLinkError ignored) {}
            positionEditorFromSnapshot();
        }
    }

    // ------------------------------------------------------------ IME

    private void installEditor(View decor) {
        // A REAL editor view OVERLAYING the engine text field
        // at its real bounds (positionEditorFromSnapshot): the
        // user's tap lands on this EditText itself, so Android
        // focuses it and raises Gboard natively -- no poll /
        // showSoftInput race, and no 1px/2dp ghost view for
        // Gboard to refuse. Paint is transparent so the engine
        // field (text, caret, placeholder) shows through; the
        // editor owns only input. Initial geometry is a
        // full-width 56dp strip until the first snapshot.
        editor = new EditText(this);
        editor.setBackgroundColor(Color.TRANSPARENT);
        editor.setTextColor(Color.TRANSPARENT);
        editor.setHintTextColor(Color.TRANSPARENT);
        // Android selection highlight/handles must not paint
        // a ghost over the engine editor (engine paints its own).
        editor.setHighlightColor(Color.TRANSPARENT);
        editor.setCursorVisible(false);
        editor.setSingleLine(true);
        editor.setFocusable(true);
        editor.setFocusableInTouchMode(true);
        editor.setVisibility(View.VISIBLE);
        editor.setPadding(0, 0, 0, 0);
        editor.setShowSoftInputOnFocus(true);
        editor.setImeOptions(EditorInfo.IME_ACTION_DONE);
        editor.setInputType(InputType.TYPE_CLASS_TEXT
                | InputType.TYPE_TEXT_FLAG_AUTO_CORRECT
                | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES);
        editor.setLongClickable(true);
        editor.setOnLongClickListener(v -> {
            float lx = downX;
            float ly = downY;
            if (lx == 0 && ly == 0) {
                lx = editor.getLeft() + editor.getWidth() / 2f;
                ly = editor.getTop() + editor.getHeight() / 2f;
            }
            try {
                nativeLongPress(lx, ly);
            } catch (UnsatisfiedLinkError ignored) {}
            return true;
        });
        editor.setOnTouchListener((v, ev) -> {
            // Pinch over the editor lands on this overlay:
            // forward multi-touch to the engine recogniser
            // (editor pinch-zoom); single touch stays IME.
            if (ev.getPointerCount() > 1
                    || ev.getActionMasked()
                            == MotionEvent.ACTION_POINTER_DOWN
                    || ev.getActionMasked()
                            == MotionEvent.ACTION_POINTER_UP) {
                dispatchTouch(ev, editor.getLeft(), editor.getTop());
                return true;
            }
            if (ev.getActionMasked() == MotionEvent.ACTION_DOWN) {
                downX = ev.getX() + editor.getLeft();
                downY = ev.getY() + editor.getTop();
                longPressFired = false;
                handler.postDelayed(longPressRunnable, 500);
            } else if (ev.getActionMasked()
                    == MotionEvent.ACTION_MOVE) {
                float mx = ev.getX() + editor.getLeft();
                float my = ev.getY() + editor.getTop();
                if (Math.abs(mx - downX) > 36
                        || Math.abs(my - downY) > 36) {
                    handler.removeCallbacks(longPressRunnable);
                }
            } else {
                handler.removeCallbacks(longPressRunnable);
            }
            return false;
        });
        editor.setImportantForAccessibility(
                View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
        int h = Math.round(56
                * getResources().getDisplayMetrics().density);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, h);
        lp.gravity = Gravity.TOP | Gravity.START;
        lp.topMargin = 0;
        root.addView(editor, lp);
        editor.bringToFront();
        // ADJUST_NOTHING (manifest): the window does not
        // resize for Gboard (adjustResize squished the GL
        // scene); the keyboard overlays the lower scene and
        // updatePan() shifts the scene only if the field
        // would be covered. Editor focus is kept either way.
        editor.setOnFocusChangeListener((v, hasFocus) -> {
            Log.i("FusionUI", "editor focus=" + hasFocus);
            if (hasFocus) {
                // Grace: native focus applies next frame; the
                // poll must not hide the IME before it lands.
                editorFocusGraceUntilMs =
                        System.currentTimeMillis() + 1500;
                try { nativeFocusField(); }
                catch (UnsatisfiedLinkError ignored) {}
                if (!editor.getText().toString()
                        .equals(lastKnownFieldText)) {
                    syncingEditor = true;
                    editor.setText(lastKnownFieldText);
                    editor.setSelection(lastKnownFieldText.length());
                    syncingEditor = false;
                }
                imeShowAttempts = 0;
                showIme(false);
            }
        });
        editor.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(
                    CharSequence s, int start, int count, int after) {}
            @Override public void onTextChanged(
                    CharSequence s, int start, int before, int count) {}
            @Override public void afterTextChanged(Editable s) {
                if (syncingEditor) return;
                int compStart = BaseInputConnection
                        .getComposingSpanStart(s);
                int compEnd = BaseInputConnection
                        .getComposingSpanEnd(s);
                if (compStart >= 0 && compEnd > compStart) {
                    nativeImeBegin();
                    nativeImeUpdate(s.subSequence(compStart, compEnd)
                            .toString());
                } else {
                    String text = s.toString();
                    int sel = Math.max(0, Math.min(
                            editor.getSelectionStart(), text.length()));
                    int caretBytes = text.substring(0, sel)
                            .getBytes(StandardCharsets.UTF_8).length;
                    nativeImeSetText(text, caretBytes);
                }
            }
        });
        editor.setOnEditorActionListener((v, actionId, event) -> {
            nativeUnfocus();
            hideIme();
            return true;
        });
    }

    // Place the transparent editor exactly over the engine
    // text field (snapshot bounds are logical units; the scene
    // is offset by the status inset on screen).
    private void setEditorMode(boolean multiline) {
        if (editor == null || editorMultiline == multiline) return;
        editorMultiline = multiline;
        String text = editor.getText().toString();
        int sel = Math.max(0, Math.min(
                editor.getSelectionStart(), text.length()));
        syncingEditor = true;
        editor.setSingleLine(!multiline);
        if (multiline) {
            // Code editor: Enter inserts a newline, no
            // autocorrect/capitalisation rewriting the source.
            editor.setImeOptions(EditorInfo.IME_ACTION_NONE);
            editor.setInputType(InputType.TYPE_CLASS_TEXT
                    | InputType.TYPE_TEXT_FLAG_MULTI_LINE
                    | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
            editor.setGravity(Gravity.TOP | Gravity.START);
        } else {
            editor.setImeOptions(EditorInfo.IME_ACTION_DONE);
            editor.setInputType(InputType.TYPE_CLASS_TEXT
                    | InputType.TYPE_TEXT_FLAG_AUTO_CORRECT
                    | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES);
            editor.setGravity(Gravity.CENTER_VERTICAL | Gravity.START);
        }
        editor.setText(text);
        editor.setSelection(sel);
        syncingEditor = false;
        Log.i("FusionUI", "editor multiline=" + multiline);
    }

    private void positionEditorFromSnapshot() {
        if (editor == null) return;
        boolean found = false;
        for (Node n : snapshotNodes) {
            if (!"textfield".equals(n.role)) continue;
            found = true;
            editor.setVisibility(View.VISIBLE);
            setEditorMode(n.h > 80);
            int left = Math.round(n.x * snapshotScale);
            int top = Math.round(n.y * snapshotScale) - panPx;
            int w = Math.max(1, Math.round(n.w * snapshotScale));
            int h = Math.max(1, Math.round(n.h * snapshotScale));
            String key = left + "," + top + "," + w + "," + h
                    + ",pan" + panPx;
            if (key.equals(editorBoundsKey)) return;
            editorBoundsKey = key;
            FrameLayout.LayoutParams lp =
                    new FrameLayout.LayoutParams(w, h);
            lp.gravity = Gravity.TOP | Gravity.START;
            lp.leftMargin = left;
            lp.topMargin = top;
            editor.setLayoutParams(lp);
            editor.bringToFront();
            Log.i("FusionUI", "editor bounds " + key);
            return;
        }
        if (!found) {
            // No field on this screen (Run/Settings): the
            // overlay must not block taps where it last sat.
            editor.setVisibility(View.GONE);
            editorBoundsKey = "";
        }
    }

    private void showIme(boolean seed) {
        if (seed && !editor.getText().toString()
                .equals(lastKnownFieldText)) {
            // Seed ONCE per focus gain, from the last text the
            // poll saw in the focused field.
            syncingEditor = true;
            editor.setText(lastKnownFieldText);
            editor.setSelection(lastKnownFieldText.length());
            syncingEditor = false;
        }
        editor.bringToFront();
        if (!editor.isFocused()) {
            boolean ok = editor.requestFocus();
            Log.i("FusionUI", "editor requestFocus=" + ok);
        }
        // Explicit show (flag 0), posted so focus/window
        // attachment settles. SHOW_IMPLICIT is suppressed once
        // the IME has been hidden, so it never raised Gboard
        // here. Retries are few and spaced (pollBridge): the
        // old 12x500ms requestFocus/show spam kept cancelling
        // the keyboard window it had just asked for.
        editor.post(() -> {
            InputMethodManager imm = (InputMethodManager)
                    getSystemService(Context.INPUT_METHOD_SERVICE);
            boolean shown = false;
            if (imm != null) {
                shown = imm.showSoftInput(editor, 0);
            }
            if (android.os.Build.VERSION.SDK_INT >= 30
                    && editor.getWindowInsetsController() != null) {
                editor.getWindowInsetsController()
                        .show(WindowInsets.Type.ime());
            }
            Log.i("FusionUI", "showSoftInput=" + shown
                    + " focused=" + editor.isFocused()
                    + " windowFocus=" + editor.hasWindowFocus());
        });
        imeShown = true;
        imeShowAttempts++;
        lastImeShowMs = System.currentTimeMillis();
    }

    private void hideIme() {
        InputMethodManager imm = (InputMethodManager)
                getSystemService(Context.INPUT_METHOD_SERVICE);
        if (imm != null && editor != null) {
            imm.hideSoftInputFromWindow(editor.getWindowToken(), 0);
        }
        if (editor != null
                && android.os.Build.VERSION.SDK_INT >= 30
                && editor.getWindowInsetsController() != null) {
            editor.getWindowInsetsController()
                    .hide(WindowInsets.Type.ime());
        }
        if (editor != null) editor.clearFocus();
        imeShown = false;
    }

    private int lastThemeBg = 0;
    // System bars + root follow the engine theme background:
    // fixed dark bars flashed around the light theme and made
    // the status bar look like a separate black strip.
    private void updateSystemBarsFromTheme() {
        int packed;
        try {
            packed = nativeThemeBg();
        } catch (UnsatisfiedLinkError ex) {
            return;
        }
        if (packed == 0 || packed == lastThemeBg) return;
        lastThemeBg = packed;
        int r = (packed >> 24) & 255;
        int g = (packed >> 16) & 255;
        int b = (packed >> 8) & 255;
        int color = Color.rgb(r, g, b);
        getWindow().setStatusBarColor(color);
        getWindow().setNavigationBarColor(color);
        if (root != null) root.setBackgroundColor(color);
        // Light background needs dark status icons.
        int luminance = (r * 299 + g * 587 + b * 114) / 1000;
        int flags = getWindow().getDecorView()
                .getSystemUiVisibility();
        if (luminance > 160) {
            flags |= View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR;
            flags |= View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR;
        } else {
            flags &= ~View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR;
            flags &= ~View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR;
        }
        getWindow().getDecorView().setSystemUiVisibility(flags);
    }

    private void pollBridge() {
        if (!tryInstallBridge()) {
            handler.postDelayed(this::pollBridge, 250);
            return;
        }
        try {
            drainHooks();
            updateSystemBarsFromTheme();
            boolean fieldFocused = nativeFieldFocused();
            // app_field_text reports the current screen's field
            // even unfocused, so after a tab switch the overlay
            // seeds with that field's text, not the previous one.
            for (Node n : snapshotNodes) {
                if ("textfield".equals(n.role)) {
                    lastKnownFieldText = nativeFieldText();
                    break;
                }
            }
            if (fieldFocused && !wasFieldFocused
                    && !editor.isFocused()) {
                imeShowAttempts = 0;
                showIme(true);
            } else if (fieldFocused && !imeVisible
                    && imeShowAttempts < 3
                    && System.currentTimeMillis() - lastImeShowMs > 700) {
                showIme(false);
            } else if (!fieldFocused && imeShown
                    && System.currentTimeMillis()
                            > editorFocusGraceUntilMs) {
                hideIme();
                imeShowAttempts = 0;
            }
            wasFieldFocused = fieldFocused;
            String snapshot = nativeA11ySnapshot();
            if (snapshot != null && !snapshot.equals(lastSnapshot)) {
                lastSnapshot = snapshot;
                parseSnapshot(snapshot);
                updatePan();
                positionEditorFromSnapshot();
                root.sendAccessibilityEvent(
                        AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED);
            }
        } catch (UnsatisfiedLinkError ignored) {
            // Bridge not up yet; keep polling.
        }
        handler.postDelayed(this::pollBridge, 150);
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus && bridgeReady && wasFieldFocused && !imeVisible) {
            imeShowAttempts = 0;
            showIme(false);
        }
    }

    // -------------------------------------------------- accessibility

    private void parseSnapshot(String snapshot) {
        List<Node> nodes = new ArrayList<>();
        String[] lines = snapshot.split("\n");
        for (String line : lines) {
            if (line.startsWith("fusion-a11y ")) {
                String[] parts = line.split(" ");
                if (parts.length >= 4) {
                    try {
                        snapshotScale = Integer.parseInt(parts[3]) / 1000f;
                    } catch (NumberFormatException ignored) {}
                }
                continue;
            }
            Matcher am = ANNOUNCE_LINE.matcher(line);
            if (am.matches()) {
                int seq = Integer.parseInt(am.group(1));
                if (seq != lastAnnounceSeq) {
                    lastAnnounceSeq = seq;
                    String text = am.group(2);
                    if (root != null && !text.isEmpty()) {
                        root.announceForAccessibility(text);
                        Log.i("FusionUI", "a11y announce: " + text);
                    }
                }
                continue;
            }
            Matcher m = NODE_LINE.matcher(line);
            if (!m.matches()) continue;
            Node n = new Node();
            n.role = m.group(1);
            n.label = m.group(2);
            n.x = Integer.parseInt(m.group(3));
            n.y = Integer.parseInt(m.group(4));
            n.w = Integer.parseInt(m.group(5));
            n.h = Integer.parseInt(m.group(6));
            n.focusable = "1".equals(m.group(7));
            n.focused = "1".equals(m.group(8));
            n.id = Integer.parseInt(m.group(9));
            n.value = Integer.parseInt(m.group(10));
            n.checked = "1".equals(m.group(11));
            n.min = Integer.parseInt(m.group(12));
            n.max = Integer.parseInt(m.group(13));
            n.live = m.group(14) != null
                    ? Integer.parseInt(m.group(14)) : 0;
            n.adjust = "1".equals(m.group(15));
            n.gen = m.group(16) != null
                    ? Integer.parseInt(m.group(16)) : 0;
            n.hint = m.group(17) != null ? m.group(17) : "";
            long key = ((long) n.gen << 32) | (n.id & 0xffffffffL);
            Integer vid = virtualIds.get(key);
            if (vid == null) {
                vid = nextVirtualId++;
                virtualIds.put(key, vid);
            }
            n.virtualId = vid;
            // Containers are structure, not screen-reader stops.
            // Live regions stay even when container-shaped
            // (toast/status announcements, P1-9).
            if (!"container".equals(n.role) || n.live > 0) {
                nodes.add(n);
            }
            continue;
        }
        snapshotNodes = nodes;
        // TalkBack focus must not survive onto a recycled id.
        boolean focusAlive = false;
        for (Node n : nodes) {
            if (n.virtualId == a11yFocusedVirtualId) {
                focusAlive = true;
                break;
            }
        }
        if (!focusAlive) a11yFocusedVirtualId = View.NO_ID;
    }

    private Node nodeByVirtualId(int virtualId) {
        for (Node n : snapshotNodes) {
            if (n.virtualId == virtualId) return n;
        }
        return null;
    }

    private Rect screenBounds(View decor, Node n) {
        int[] loc = new int[2];
        decor.getLocationOnScreen(loc);
        int left = loc[0] + Math.round(n.x * snapshotScale);
        int top = loc[1] + Math.round(n.y * snapshotScale) - panPx;
        int right = loc[0] + Math.round((n.x + n.w) * snapshotScale);
        int bottom = loc[1]
                + Math.round((n.y + n.h) * snapshotScale) - panPx;
        return new Rect(left, top, Math.max(right, left + 1),
                Math.max(bottom, top + 1));
    }

    private static String classNameFor(String role) {
        switch (role) {
            case "button": return "android.widget.Button";
            case "textfield": return "android.widget.EditText";
            case "switch": return "android.widget.Switch";
            case "slider": return "android.widget.SeekBar";
            case "scroll": return "android.widget.ScrollView";
            case "list": return "android.widget.ListView";
            case "checkbox": return "android.widget.CheckBox";
            case "radio": return "android.widget.RadioButton";
            case "progressbar": return "android.widget.ProgressBar";
            case "separator": return "android.view.View";
            case "dialog": return "android.app.Dialog";
            case "image": return "android.widget.ImageView";
            default: return "android.widget.TextView";
        }
    }

    private void installAccessibility(View decor) {
        decor.setAccessibilityDelegate(new View.AccessibilityDelegate() {
            @Override
            public AccessibilityNodeProvider getAccessibilityNodeProvider(
                    View host) {
                return new AccessibilityNodeProvider() {
                    @Override
                    public AccessibilityNodeInfo
                    createAccessibilityNodeInfo(int virtualViewId) {
                        if (virtualViewId == HOST_VIEW_ID) {
                            AccessibilityNodeInfo info =
                                    AccessibilityNodeInfo.obtain(decor);
                            info.setClassName(
                                    "android.widget.FrameLayout");
                            info.setContentDescription("Fusion UI");
                            Rect bounds = new Rect();
                            decor.getGlobalVisibleRect(bounds);
                            info.setBoundsInScreen(bounds);
                            for (Node n : snapshotNodes) {
                                info.addChild(decor, n.virtualId);
                            }
                            return info;
                        }
                        Node n = nodeByVirtualId(virtualViewId);
                        if (n == null) return null;
                        AccessibilityNodeInfo info =
                                AccessibilityNodeInfo.obtain();
                        info.setClassName(classNameFor(n.role));
                        info.setContentDescription(n.label);
                        info.setText(n.label);
                        if (n.hint != null && !n.hint.isEmpty()) {
                            info.setHintText(n.hint);
                        }
                        Rect bounds = screenBounds(decor, n);
                        Rect visible = new Rect();
                        decor.getGlobalVisibleRect(visible);
                        // Nodes scrolled off / under the IME are
                        // not visible to the user; TalkBack must
                        // not offer them as on-screen stops.
                        boolean onScreen = Rect.intersects(
                                bounds, visible);
                        info.setBoundsInScreen(bounds);
                        info.setParent(decor, HOST_VIEW_ID);
                        info.setVisibleToUser(onScreen);
                        info.setEnabled(true);
                        info.setFocusable(n.focusable);
                        info.setFocused(n.focused);
                        info.setAccessibilityFocused(
                                virtualViewId == a11yFocusedVirtualId);
                        info.addAction(AccessibilityNodeInfo
                                .AccessibilityAction
                                .ACTION_ACCESSIBILITY_FOCUS);
                        info.addAction(AccessibilityNodeInfo
                                .AccessibilityAction
                                .ACTION_CLEAR_ACCESSIBILITY_FOCUS);
                        if (n.focusable) {
                            info.setClickable(true);
                            info.addAction(AccessibilityNodeInfo
                                    .AccessibilityAction.ACTION_CLICK);
                        }
                        if (n.live > 0) {
                            info.setLiveRegion(n.live == 2
                                    ? View.ACCESSIBILITY_LIVE_REGION_ASSERTIVE
                                    : View.ACCESSIBILITY_LIVE_REGION_POLITE);
                        }
                        if ("switch".equals(n.role)
                                || "checkbox".equals(n.role)
                                || "radio".equals(n.role)) {
                            info.setCheckable(true);
                            info.setChecked(n.checked);
                        }
                        if (n.adjust || "slider".equals(n.role)) {
                            // Adjustable (slider / split divider):
                            // RangeInfo + scroll actions step it.
                            int lo = "separator".equals(n.role)
                                    ? 50 : n.min;
                            int hi = "separator".equals(n.role)
                                    ? 950 : n.max;
                            info.setRangeInfo(AccessibilityNodeInfo
                                    .RangeInfo.obtain(
                                            AccessibilityNodeInfo
                                                    .RangeInfo
                                                    .RANGE_TYPE_INT,
                                            lo, hi, n.value));
                            info.addAction(AccessibilityNodeInfo
                                    .AccessibilityAction
                                    .ACTION_SCROLL_FORWARD);
                            info.addAction(AccessibilityNodeInfo
                                    .AccessibilityAction
                                    .ACTION_SCROLL_BACKWARD);
                        }
                        if ("progressbar".equals(n.role)) {
                            info.setRangeInfo(AccessibilityNodeInfo
                                    .RangeInfo.obtain(
                                            AccessibilityNodeInfo
                                                    .RangeInfo
                                                    .RANGE_TYPE_INT,
                                            n.min, n.max, n.value));
                        }
                        if ("scroll".equals(n.role)
                                || "list".equals(n.role)) {
                            info.setScrollable(true);
                            info.addAction(AccessibilityNodeInfo
                                    .AccessibilityAction
                                    .ACTION_SCROLL_FORWARD);
                            info.addAction(AccessibilityNodeInfo
                                    .AccessibilityAction
                                    .ACTION_SCROLL_BACKWARD);
                        }
                        if ("textfield".equals(n.role)) {
                            info.setEditable(true);
                            info.addAction(AccessibilityNodeInfo
                                    .AccessibilityAction
                                    .ACTION_SET_TEXT);
                            info.addAction(AccessibilityNodeInfo
                                    .AccessibilityAction
                                    .ACTION_FOCUS);
                        }
                        return info;
                    }

                    @Override
                    public boolean performAction(int virtualViewId,
                                                 int action,
                                                 Bundle arguments) {
                        Node n = nodeByVirtualId(virtualViewId);
                        if (n == null) return false;
                        if (action == AccessibilityNodeInfo
                                .ACTION_ACCESSIBILITY_FOCUS) {
                            a11yFocusedVirtualId = virtualViewId;
                            AccessibilityEvent event =
                                    AccessibilityEvent.obtain(
                                            AccessibilityEvent
                                            .TYPE_VIEW_ACCESSIBILITY_FOCUSED);
                            event.setClassName(classNameFor(n.role));
                            event.setContentDescription(n.label);
                            event.setSource(decor, virtualViewId);
                            decor.getParent().requestSendAccessibilityEvent(
                                    decor, event);
                            return true;
                        }
                        if (action == AccessibilityNodeInfo
                                .ACTION_CLEAR_ACCESSIBILITY_FOCUS) {
                            if (a11yFocusedVirtualId == virtualViewId) {
                                a11yFocusedVirtualId = View.NO_ID;
                            }
                            return true;
                        }
                        if (action == AccessibilityNodeInfo.ACTION_CLICK) {
                            nativeA11yAction(n.id, A11Y_CLICK);
                            return true;
                        }
                        if (action == AccessibilityNodeInfo
                                .ACTION_SCROLL_FORWARD) {
                            nativeA11yAction(n.id, n.adjust
                                    ? A11Y_INCREMENT
                                    : A11Y_SCROLL_FORWARD);
                            return true;
                        }
                        if (action == AccessibilityNodeInfo
                                .ACTION_SCROLL_BACKWARD) {
                            nativeA11yAction(n.id, n.adjust
                                    ? A11Y_DECREMENT
                                    : A11Y_SCROLL_BACKWARD);
                            return true;
                        }
                        if (action == AccessibilityNodeInfo.ACTION_FOCUS) {
                            nativeA11yAction(n.id, A11Y_FOCUS);
                            return true;
                        }
                        if (action == AccessibilityNodeInfo
                                .ACTION_SET_TEXT) {
                            // TalkBack text entry routes through
                            // the same whole-text IME sync the
                            // keyboard uses (caret at end).
                            CharSequence text = arguments != null
                                    ? arguments.getCharSequence(
                                            AccessibilityNodeInfo
                                            .ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE)
                                    : null;
                            if (text == null) return false;
                            nativeA11yAction(n.id, A11Y_FOCUS);
                            String value = text.toString();
                            try {
                                nativeImeSetText(value,
                                        value.getBytes(
                                                StandardCharsets.UTF_8)
                                                .length);
                            } catch (UnsatisfiedLinkError ignored) {
                                return false;
                            }
                            return true;
                        }
                        return false;
                    }

                    @Override
                    public List<AccessibilityNodeInfo>
                    findAccessibilityNodeInfosByText(String text,
                                                     int virtualViewId) {
                        List<AccessibilityNodeInfo> out =
                                new ArrayList<>();
                        if (text == null) return out;
                        String needle = text.toLowerCase();
                        for (Node n : snapshotNodes) {
                            if (n.label != null && n.label.toLowerCase()
                                    .contains(needle)) {
                                AccessibilityNodeInfo info =
                                        createAccessibilityNodeInfo(
                                                n.virtualId);
                                if (info != null) out.add(info);
                            }
                        }
                        return out;
                    }
                };
            }
        });
    }
}
