package org.aeoncorex.fusionui;

import android.app.Activity;
import android.opengl.GLSurfaceView;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.text.Editable;
import android.text.InputType;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.WindowInsets;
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

import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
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

    /**
     * Dynamic shaped-glyph atlas rasteriser, called from the GL
     * thread via JNI for FUSION_DL_TEXT clusters. Android Paint
     * shapes with HarfBuzz (Minikin) and rasterises with
     * FreeType using the system font (Noto Sans Bengali), so
     * Bangla conjuncts / vowel signs come out as real shaped
     * glyphs -- the engine atlas is ASCII-only and used to emit
     * '?' for every Bangla cluster. Returns w*h alpha bytes.
     */
    public static byte[] renderClusterAlpha(String text, int w, int h) {
        byte[] out = new byte[w * h];
        if (w <= 0 || h <= 0 || text == null || text.isEmpty()) return out;
        Bitmap bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        Canvas canvas = new Canvas(bmp);
        Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        paint.setColor(Color.WHITE);
        paint.setTextSize(h * 0.80f);
        float tw = paint.measureText(text);
        if (tw > w * 0.96f && tw > 0) {
            paint.setTextScaleX((w * 0.96f) / tw);
        }
        Paint.FontMetrics fm = paint.getFontMetrics();
        float baseline = h / 2f - (fm.ascent + fm.descent) / 2f;
        canvas.drawText(text, w * 0.02f, baseline, paint);
        int[] px = new int[w * h];
        bmp.getPixels(px, 0, w, 0, 0, w, h);
        for (int i = 0; i < px.length; i++) {
            out[i] = (byte) (px[i] >>> 24);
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
    }

    private float snapshotScale = 1f;
    private List<Node> snapshotNodes = new ArrayList<>();

    private static final Pattern NODE_LINE = Pattern.compile(
            "^(\\S+) \"(.*)\" (-?\\d+) (-?\\d+) (-?\\d+) (-?\\d+) " +
            "focusable=(\\d) focused=(\\d) id=(\\d+) value=(-?\\d+) " +
            "checked=(\\d) min=(-?\\d+) max=(-?\\d+)$");

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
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

        glView = new GLSurfaceView(this);
        glView.setEGLContextClientVersion(3);
        glView.setRenderer(new GLSurfaceView.Renderer() {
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
        glView.setRenderMode(GLSurfaceView.RENDERMODE_CONTINUOUSLY);
        glView.setOnTouchListener((v, ev) -> {
            int kind = -1;
            switch (ev.getActionMasked()) {
                case MotionEvent.ACTION_DOWN: kind = 0; break;
                case MotionEvent.ACTION_MOVE: kind = 1; break;
                case MotionEvent.ACTION_UP: kind = 2; break;
                // Cancel is NOT an up: routing it to pointer-up
                // fired whatever option the finger was over when
                // the system took the gesture away.
                case MotionEvent.ACTION_CANCEL: kind = 3; break;
                default: break;
            }
            if (kind >= 0) {
                nativePointer(kind, ev.getX(), ev.getY());
            }
            return true;
        });
        root.addView(glView, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));
        setContentView(root);

        // Real EditText overlay + a11y + IME visibility,
        // installed immediately: libfusion is loaded in the
        // static block, no NativeActivity load race.
        installEditor(root);
        installAccessibility(root);
        installImeVisibility(getWindow().getDecorView());
        nativeSetImeBridge();
        bridgeReady = true;
        handler.postDelayed(this::pollBridge, 150);
    }

    @Override protected void onResume() {
        super.onResume();
        if (glView != null) glView.onResume();
    }

    @Override protected void onPause() {
        if (glView != null) glView.onPause();
        super.onPause();
    }

    // Hardware keys when the editor is not consuming them.
    @Override public boolean dispatchKeyEvent(KeyEvent ev) {
        if (ev.getAction() == KeyEvent.ACTION_DOWN
                && (editor == null || !editor.isFocused())) {
            int code = ev.getKeyCode();
            int key = -1;
            if (code >= KeyEvent.KEYCODE_A
                    && code <= KeyEvent.KEYCODE_Z) {
                key = 'A' + code - KeyEvent.KEYCODE_A;
            } else if (code >= KeyEvent.KEYCODE_0
                    && code <= KeyEvent.KEYCODE_9) {
                key = '0' + code - KeyEvent.KEYCODE_0;
            } else if (code == KeyEvent.KEYCODE_SPACE) key = 32;
            else if (code == KeyEvent.KEYCODE_DEL) key = 8;
            else if (code == KeyEvent.KEYCODE_ENTER) key = 13;
            else if (code == KeyEvent.KEYCODE_TAB) key = 9;
            if (key >= 0) { nativeKey(key); return true; }
        }
        return super.dispatchKeyEvent(ev);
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
            for (Node n : snapshotNodes) {
                if (!"textfield".equals(n.role)) continue;
                int fieldBottom = Math.round(
                        (n.y + n.h) * snapshotScale);
                int margin = Math.round(24
                        * getResources().getDisplayMetrics().density);
                int visibleBottom = root.getHeight() - imeBottomPx;
                pan = Math.max(0, fieldBottom + margin - visibleBottom);
                pan = Math.min(pan, imeBottomPx);
                break;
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

    private void pollBridge() {
        if (!tryInstallBridge()) {
            handler.postDelayed(this::pollBridge, 250);
            return;
        }
        try {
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
            // Containers are structure, not screen-reader stops.
            if (!"container".equals(n.role)) nodes.add(n);
        }
        snapshotNodes = nodes;
    }

    private Node nodeByVirtualId(int virtualId) {
        int id = virtualId - 1;
        for (Node n : snapshotNodes) {
            if (n.id == id) return n;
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
                                info.addChild(decor, n.id + 1);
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
                        info.setBoundsInScreen(screenBounds(decor, n));
                        info.setParent(decor, HOST_VIEW_ID);
                        info.setVisibleToUser(true);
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
                        if ("switch".equals(n.role)) {
                            info.setCheckable(true);
                            info.setChecked(n.checked);
                        }
                        if ("slider".equals(n.role)) {
                            info.setRangeInfo(AccessibilityNodeInfo
                                    .RangeInfo.obtain(
                                            AccessibilityNodeInfo
                                                    .RangeInfo
                                                    .RANGE_TYPE_INT,
                                            n.min, n.max, n.value));
                            info.addAction(AccessibilityNodeInfo
                                    .AccessibilityAction
                                    .ACTION_SCROLL_FORWARD);
                            info.addAction(AccessibilityNodeInfo
                                    .AccessibilityAction
                                    .ACTION_SCROLL_BACKWARD);
                        }
                        if ("scroll".equals(n.role)) {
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
                            nativeA11yAction(n.id, "slider".equals(n.role)
                                    ? A11Y_INCREMENT
                                    : A11Y_SCROLL_FORWARD);
                            return true;
                        }
                        if (action == AccessibilityNodeInfo
                                .ACTION_SCROLL_BACKWARD) {
                            nativeA11yAction(n.id, "slider".equals(n.role)
                                    ? A11Y_DECREMENT
                                    : A11Y_SCROLL_BACKWARD);
                            return true;
                        }
                        if (action == AccessibilityNodeInfo.ACTION_FOCUS) {
                            nativeA11yAction(n.id, A11Y_FOCUS);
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
                                                n.id + 1);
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
