package org.aeoncorex.fusionui;

import android.app.NativeActivity;
import android.content.Context;
import android.graphics.Color;
import android.graphics.Rect;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.Editable;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.View;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityNodeProvider;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;
import android.widget.FrameLayout;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Fusion UI Android bridge activity.
 *
 * The app itself is the XPhage engine in native code (NativeActivity
 * + GLES3 display list). This is the ONLY Java in the app, and it
 * exists for the two platform services a NativeActivity cannot
 * reach from C++:
 *
 *  - System IME: a 1px transparent EditText editor. When the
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
 * are polled. If this bridge never activates, the engine-scene
 * on-screen keyboard remains the fallback.
 */
public class FusionActivity extends NativeActivity {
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

    // Engine a11y action ids (src/core.xp FUSION_A11Y_*).
    private static final int A11Y_CLICK = 0;
    private static final int A11Y_FOCUS = 1;
    private static final int A11Y_INCREMENT = 2;
    private static final int A11Y_DECREMENT = 3;
    private static final int A11Y_SCROLL_FORWARD = 4;
    private static final int A11Y_SCROLL_BACKWARD = 5;

    private EditText editor;
    private boolean syncingEditor;
    private boolean imeShown;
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
        try {
            nativeSetImeBridge();
        } catch (UnsatisfiedLinkError e) {
            // Native lib not ready: engine keyboard fallback stays.
            return;
        }
        View decor = getWindow().getDecorView();
        decor.setContentDescription("Fusion UI");
        installEditor(decor);
        installAccessibility(decor);
        handler.postDelayed(this::pollBridge, 300);
    }

    // ------------------------------------------------------------ IME

    private void installEditor(View decor) {
        editor = new EditText(this);
        editor.setAlpha(0.01f);
        editor.setBackgroundColor(Color.TRANSPARENT);
        editor.setTextColor(Color.TRANSPARENT);
        editor.setCursorVisible(false);
        editor.setSingleLine(true);
        editor.setImeOptions(EditorInfo.IME_ACTION_DONE);
        editor.setInputType(EditorInfo.TYPE_CLASS_TEXT);
        editor.setImportantForAccessibility(
                View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(1, 1);
        lp.gravity = Gravity.BOTTOM | Gravity.START;
        if (decor instanceof FrameLayout) {
            ((FrameLayout) decor).addView(editor, lp);
        }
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

    private void showIme() {
        String text = nativeFieldText();
        syncingEditor = true;
        editor.setText(text);
        editor.setSelection(text.length());
        syncingEditor = false;
        editor.requestFocus();
        InputMethodManager imm = (InputMethodManager)
                getSystemService(Context.INPUT_METHOD_SERVICE);
        if (imm != null) {
            imm.showSoftInput(editor, InputMethodManager.SHOW_IMPLICIT);
        }
        imeShown = true;
    }

    private void hideIme() {
        InputMethodManager imm = (InputMethodManager)
                getSystemService(Context.INPUT_METHOD_SERVICE);
        if (imm != null && editor != null) {
            imm.hideSoftInputFromWindow(editor.getWindowToken(), 0);
        }
        if (editor != null) editor.clearFocus();
        imeShown = false;
    }

    private void pollBridge() {
        try {
            boolean fieldFocused = nativeFieldFocused();
            if (fieldFocused && !imeShown) {
                showIme();
            } else if (!fieldFocused && imeShown) {
                hideIme();
            }
            String snapshot = nativeA11ySnapshot();
            if (snapshot != null && !snapshot.equals(lastSnapshot)) {
                lastSnapshot = snapshot;
                parseSnapshot(snapshot);
                View decor = getWindow().getDecorView();
                decor.sendAccessibilityEvent(
                        AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED);
            }
        } catch (UnsatisfiedLinkError ignored) {
            // Bridge not up yet; keep polling.
        }
        handler.postDelayed(this::pollBridge, 250);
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
        int top = loc[1] + Math.round(n.y * snapshotScale);
        int right = loc[0] + Math.round((n.x + n.w) * snapshotScale);
        int bottom = loc[1] + Math.round((n.y + n.h) * snapshotScale);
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
