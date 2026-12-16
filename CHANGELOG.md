# Changelog

All notable changes to Fusion UI. Fusion is in internal
development: there is no Fusion release yet, and none is cut
from this changelog until a stable version builds real Android
and web apps.

## [Unreleased]

### Added (Capsid mobile v33, 2026-12-16)

- 48px minimum touch targets: undersized controls (symbol-row
  triggers painted 43x40, slider 28 high) keep their painted
  size but gain a centred 48x48 hit area + TalkBack bounds;
  exact hits win, expanded overlaps resolve to the nearest
  control, scroll/lazy/overlay ancestors clip. Audit counter
  `fusion_touch_target_undersized`. Golden byte-exact.
- Ctrl+Backspace / Ctrl+Delete word deletion (hardware
  keyboard), Bangla-word-safe via one range rebuild (no
  truncated-UTF-8 intermediate), single undo step.
- Tests 700 -> 714, flux 57/57. See
  docs/audit-2026-12-16-v33.md. No Fusion release (hold).

### Fixed (Capsid mobile v32 audit round, 2026-12-16)

- DL-diff counter resyncs on insert/delete runs and compares
  every command field (radius/gradient/alpha/clip/affine);
  typing budget green at measured 9 (was a false 15).
- Accessibility: snapshot carries node generation + text-field
  hint; shell keys TalkBack virtual ids on (id, generation),
  advertises ACTION_SET_TEXT, reports off-screen nodes as not
  visible; disposed-node actions rejected.
- Session persistence: atomic store write (tmp+fsync+rename),
  read-to-EOF, restored scalars clamped, parse-int saturation.
- IME pan follows the keyboard animation per frame
  (WindowInsetsAnimation, API 30+).
- `.xui` `.key(...)` and `Split(...)` lower natively in the
  compiler (XPhage [Unreleased]); Capsid keys its fields.
  See docs/audit-2026-12-16.md. No Fusion release (hold).

### Added

- Professional widget set: checkbox, radio groups, linear/
  indeterminate/ring progress, chip, avatar, badge, divider,
  search field with clear action, app bar with actions,
  tabs/bottom navigation, vector icon glyphs (search/home/
  star/heart/check/close/menu/back/plus/bell/user/settings).
- Navigation stack: push/replace/pop with retained screens,
  route params, query parsing, deep links, animated push,
  hero transition helper, back handling (overlay, then nav,
  then shell exit).
- Overlay layer: dialog, bottom sheet, menu, toast/snackbar
  with scrim, modal focus/pointer trap, Escape/back dismiss.
- Lazy virtualised list: visible-window rendering, selection,
  keyboard navigation, pull-to-refresh, long-press,
  drag-reorder.
- Theme tokens (surface/background/primary/border/text/muted/
  error/success) with light/dark switching; fractional
  typography scale with weights and letter spacing.
- Gestures: long-press, swipe direction, edge swipe-back,
  pinch (clamped 0.5x-4x).
- Text-field depth: selection with highlight, Ctrl+A/C/X/V
  clipboard, keyboard types with input filtering, password
  masking, validation error state, multiline, validators.
- Multiple decoded image assets with an id cache (low-memory
  eviction), async data states (loading/ready/error/empty),
  date/time/colour picker overlays.
- Shell state: RTL layout mirroring, safe-area insets,
  breakpoints, resize, lifecycle pause/resume/low-memory,
  haptic/share/notify/clipboard hook queue, UI state
  save/restore, typed event payloads.
- `.xui` XPhage-style vocabulary lowered natively by the
  compiler: `forge` components, `probe`/`diverge`, `repeat`,
  `BeamBar`, `NavOrbit`, `Stream`, `Veil`, `Rise`, `Fan`,
  `Tick`, `Choice`, `PulseBar`, `Tag`, `Halo`, `Beacon`,
  `Probe`, `Glyph`, `.type()`/`.theme()`/`.keyboard()` weave
  modifiers (`examples/pro.xui`).
- `xpm.toml` declares the library entry so XPM can build full
  `.xui` apps against the engine as a package.

### Verified

- 384/384 unit + 57/57 flux assertions, professional `.xui`
  compile+render, byte-exact counter golden PPM/PNG
  (`tests/run_tests.sh`).

### Known limits

- No Vulkan/Metal/D3D12/WebGPU backend yet; software oracle
  and GLES3 display-list Android proof are the verified paths.
- Bitmap text atlas (fractional sizes, weight double-strike);
  own SDF/MSDF atlas, emoji and Bangla/Arabic shaping pipeline
  are roadmap. Non-ASCII shaping on Android uses the platform.
- Platform hooks (haptics/share/notifications/clipboard sync)
  are engine-side; shells perform them. TalkBack verification
  on a real phone is pending.
