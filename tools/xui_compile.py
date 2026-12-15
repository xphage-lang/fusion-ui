#!/usr/bin/env python3
"""xui_compile.py -- .xui declarative syntax -> builder-API XPhage (.xp).

Prototype compiler for the Fusion UI Stage 4 lowering (SPEC.md D8).
Vocabulary and spellings follow the vision book (Ch. 16-18) and the
main README Fusion section, which are the design contract; this tool
lowers the subset below to the Stage 1 builder API in src/aeoncorex/fusion/widgets/widgets.xp
(engine modules: src/MODULES.md)
(fusion_orbit, fusion_vision, weave_*, ...) plus a generated main()
that renders one frame and writes a PNG screenshot:

    python3 tools/xui_compile.py examples/widgets.xui -o examples/widgets.xp
    $XPHAGE build examples/widgets.xp src/aeoncorex/fusion/fusion.xp src/aeoncorex/fusion/font/font.xp src/aeoncorex/fusion/core/core.xp src/aeoncorex/fusion/widgets/widgets.xp src/aeoncorex/fusion/text/text.xp src/aeoncorex/fusion/layout/layout.xp src/aeoncorex/fusion/input/input.xp src/aeoncorex/fusion/animation/animation.xp src/aeoncorex/fusion/render/render.xp src/aeoncorex/fusion/resource/resource.xp
    ./a.out [output-dir]        # writes <output-dir>/widgets.png

Names from the vision book / README (canonical here):
    fusion Name { ... }   Orbit / OrbitH / Signal / Mesh(cols:, gap:)
    Scaffold { top_bar: content: bottom_bar: fab: }
    Vision("text")  Trigger("label") { emit "name" }
    Input("placeholder") { absorb "name" }      (Ch. 17.3)
    Toggle("label", true) { absorb "name" }
    Slider(0, 100, 65) { absorb "name" }        (min, max, value)
    Image(seed: 7).width(120).height(80)        (see deviation note)
    Spacer(8)  Spacer(weight: 1)  Divider()
    weave() chains, atom card = weave()... reusable styles,
    Signal(card) / Trigger("+", card) style references,
    flux name: type = literal, Vision(f"Hello {name}") -- bound:
    generated update_<Screen>(e) re-evaluates bound Vision text, and
    absorb "name" { count = count + 1 } handlers (top-level, or the
    body of an Input/Toggle/Slider absorb block) mutate flux and
    then re-render via the generated absorb_event(e, action)
    dispatch pulse. Handler bodies are a subset: flux assignments
    (=, +=, -=) over literals/flux/arithmetic, if/else blocks.
    ~link "fusion-ui" (accepted, no-op: the engine files are linked
    by the build command above).
    weave modifiers: .padding(v) / .padding(vertical, horizontal)
    -- vision-book order -- .background("#..") .color("#..")
    .corner_radius(n) .width(n) .height(n) .fill_width()
    .fill_height() .fill() .weight(n)

Prototype additions (not in the vision book; kept beginner-simple):
    action: N on Trigger/Input/Toggle/Slider as an alternative to an
    emit/absorb block; named spellings placeholder:/on:/min:/max:/
    value:/seed:; TextField as an alias of Input (the engine
    constructor name); modifiers .gap(n) .foreground("#..") (alias of
    .color) .font_scale(n) .size(w, h) .align(...) .justify(...).
    emit/absorb event names map to action ids: same name, same id,
    assigned in first-use order skipping explicit action: ids, and
    emitted as ACTION_<NAME> constants in the generated file. An
    absorb body { ... } is accepted but NOT lowered yet (warning);
    only the event-name -> action-id mapping is.

Honest deviations / not yet lowered (clear error with line number,
never silent mis-lowering):
    Image("assets/logo.png", ...) -- the engine has no image file
    loading yet; its Image is procedural, so the prototype spelling
    is Image(seed: N) sized with .width()/.height() as in the book.
    Toggle(dark_mode) / Slider(volume, 0, 100) flux bindings (use
    literal initial values + absorb handlers). Only Vision text is
    flux-bound; other labels take the initial value. input_value /
    slider_value in absorb bodies are not lowered yet (warning).
    Canvas / Layer (no absolute/z-stack layout in the engine yet),
    strand animations, .elevation/.alpha/
    .rotate/.scale/.clip/.scrollable_v/.clickable weave modifiers.
    Scaffold fab: is approximated as a right-aligned row under the
    content (no overlay layer yet); Mesh children get .weight(1) and any .fill_width()/
    .fill_height() on a Mesh cell is dropped (cell sizing wins).

Engine constructors targeted (src/aeoncorex/fusion/widgets/widgets.xp, as landed):
    fusion_text_field(e, placeholder, action)
    fusion_toggle(e, label, on, action)        on = 1 / 0
    fusion_slider(e, min, max, value, action)
    fusion_image(e, seed)  + weave_size(e, id, width, height)

Usage:
    xui_compile.py INPUT.xui [-o OUTPUT.xp] [--width N] [--height N]
                   [--background "#RRGGBB"] [--no-main] [--demo-clicks]

    --demo-clicks: generated main() simulates one click on each
    Trigger whose emit event has an absorb handler, dispatches the
    queued action ids through absorb_event (mutating flux +
    re-rendering bound Vision text), then screenshots. Without it,
    main() renders the initial frame only.

Without -o the generated .xp goes to stdout. --no-main emits only the
build_<Name>(e) pulses and ACTION_* constants. Exit status: 0 ok,
1 parse/validation error, 2 usage/IO error.
"""

import argparse
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

# Canonical engine file list, entry first then these in this order
# (src/MODULES.md). Mirror any change there and in tests/run_tests.sh
# in the same commit; generated headers stamp this into every .xp.
ENGINE_FILES = ("src/aeoncorex/fusion/fusion.xp src/aeoncorex/fusion/font/font.xp src/aeoncorex/fusion/core/core.xp src/aeoncorex/fusion/widgets/widgets.xp "
                "src/aeoncorex/fusion/text/text.xp src/aeoncorex/fusion/layout/layout.xp src/aeoncorex/fusion/input/input.xp "
                "src/aeoncorex/fusion/animation/animation.xp src/aeoncorex/fusion/render/render.xp src/aeoncorex/fusion/resource/resource.xp")

CONTAINERS = {"Orbit": "fusion_orbit", "OrbitH": "fusion_orbit_h",
              "Signal": "fusion_signal"}
SPECIAL_CONTAINERS = {"Mesh", "Scaffold"}
LEAVES = {"Vision", "Trigger", "Spacer", "Input", "TextField",
          "Toggle", "Slider", "Image", "Divider"}
EVENT_BLOCK = {"Trigger": "emit", "Input": "absorb", "TextField": "absorb",
               "Toggle": "absorb", "Slider": "absorb"}
UNSUPPORTED_NODES = {
    "Canvas": "free-form absolute layout is not in the engine yet",
    "Layer": "z-stack/overlay layout is not in the engine yet",
}
ALIGN = {"start": "FUSION_START", "center": "FUSION_CENTER",
         "end": "FUSION_END", "stretch": "FUSION_STRETCH"}
HEX_RE = re.compile(r"^#[0-9A-Fa-f]{6}([0-9A-Fa-f]{2})?$")
SCAFFOLD_SLOTS = ("top_bar", "content", "bottom_bar", "fab")


class XuiError(Exception):
    def __init__(self, msg, line, col=1):
        super().__init__(msg)
        self.msg, self.line, self.col = msg, line, col


# ------------------------------------------------------------------ lexer

@dataclass
class Tok:
    kind: str          # ident | string | fstring | int | punct | eof
    value: object
    line: int
    col: int


def lex(src):
    toks, i, line, col, n = [], 0, 1, 1, len(src)
    while i < n:
        c = src[i]
        if c in " \t\r":
            i += 1; col += 1; continue
        if c == "\n":
            i += 1; line += 1; col = 1; continue
        if src.startswith("//", i):
            while i < n and src[i] != "\n":
                i += 1; col += 1
            continue
        is_fstring = c == "f" and i + 1 < n and src[i + 1] == '"'
        if c == '"' or is_fstring:
            start_line, start_col = line, col
            if is_fstring:
                i += 1; col += 1
            i += 1; col += 1
            out = []
            while True:
                if i >= n or src[i] == "\n":
                    raise XuiError("unterminated string literal",
                                   start_line, start_col)
                if src[i] == '"':
                    i += 1; col += 1; break
                if src[i] == "\\":
                    esc = src[i + 1] if i + 1 < n else ""
                    table = {'"': '"', "\\": "\\", "n": "\n", "t": "\t"}
                    if esc not in table:
                        raise XuiError(f"unknown escape \\{esc} in string",
                                       line, col)
                    out.append(table[esc]); i += 2; col += 2; continue
                out.append(src[i]); i += 1; col += 1
            toks.append(Tok("fstring" if is_fstring else "string",
                            "".join(out), start_line, start_col))
            continue
        if c.isdigit() or (c == "-" and i + 1 < n and src[i + 1].isdigit()):
            start, start_col = i, col
            if c == "-":
                i += 1; col += 1
            while i < n and src[i].isdigit():
                i += 1; col += 1
            if i < n and src[i] == "." and i + 1 < n and src[i + 1].isdigit():
                raise XuiError(
                    "only integer numbers are supported in this .xui "
                    "subset (engine geometry is integer)", line, start_col)
            toks.append(Tok("int", int(src[start:i]), line, start_col))
            continue
        if c.isalpha() or c == "_":
            start, start_col = i, col
            while i < n and (src[i].isalnum() or src[i] == "_"):
                i += 1; col += 1
            toks.append(Tok("ident", src[start:i], line, start_col))
            continue
        if c in "{}(),:;.~=<>!+-*/":
            toks.append(Tok("punct", c, line, col))
            i += 1; col += 1; continue
        raise XuiError(f"unexpected character {c!r}", line, col)
    toks.append(Tok("eof", None, line, col))
    return toks


# ------------------------------------------------------------------ AST

@dataclass
class Modifier:
    name: str
    args: list
    line: int


@dataclass
class Node:
    kind: str
    line: int
    args: dict = field(default_factory=dict)
    children: list = field(default_factory=list)   # Scaffold: (slot, Node)
    modifiers: list = field(default_factory=list)
    event: str = None          # emit/absorb event name, if any
    handler: str = None        # lowered absorb body (.xp), if any


@dataclass
class Screen:
    name: str
    line: int
    root: Node


@dataclass
class Program:
    screens: list
    flux: dict                 # name -> (type, literal value)
    handlers: list             # (event, lowered body .xp, line)
    warnings: list             # (line, message)


# ------------------------------------------------------------------ parser

class Parser:
    def __init__(self, toks):
        self.toks, self.pos = toks, 0
        self.styles = {}       # atom name -> [Modifier]
        self.flux = {}         # name -> (type, literal)
        self.handlers = []
        self.warnings = []

    def peek(self, ahead=0):
        return self.toks[min(self.pos + ahead, len(self.toks) - 1)]

    def next(self):
        tok = self.toks[self.pos]
        self.pos += 1
        return tok

    def err(self, msg, tok=None):
        tok = tok or self.peek()
        raise XuiError(msg, tok.line, tok.col)

    def describe(self, tok):
        if tok.kind == "eof":
            return "end of file"
        if tok.kind in ("string", "fstring"):
            return f'string "{tok.value}"'
        return repr(tok.value)

    def expect_punct(self, ch, context):
        tok = self.next()
        if tok.kind != "punct" or tok.value != ch:
            self.err(f"expected '{ch}' {context}, found "
                     f"{self.describe(tok)}", tok)
        return tok

    def accept_punct(self, ch):
        tok = self.peek()
        if tok.kind == "punct" and tok.value == ch:
            self.pos += 1
            return True
        return False

    # -- values ------------------------------------------------------
    def resolve_string(self, tok):
        """Plain string as-is; f-string with {flux} initial values."""
        if tok.kind == "string":
            return tok.value
        def sub(m):
            name = m.group(1).strip()
            if name not in self.flux:
                self.err(f"f-string references unknown flux '{name}' "
                         f"(declare it first: flux {name}: ... = ...)",
                         tok)
            val = self.flux[name][1]
            return str(val).lower() if isinstance(val, bool) else str(val)
        return re.sub(r"\{([^{}]+)\}", sub, tok.value)

    def parse_value(self):
        tok = self.next()
        if tok.kind == "fstring":
            # Keep the template: Vision binds it to flux (reactive);
            # other labels substitute the initial value in _as_str.
            self.resolve_string(tok)   # validates flux references
            return ("fstring", tok.value), tok
        if tok.kind == "string":
            return tok.value, tok
        if tok.kind == "int":
            return tok.value, tok
        if tok.kind == "ident":
            if tok.value == "true":
                return True, tok
            if tok.value == "false":
                return False, tok
            return ("ident", tok.value), tok
        self.err(f"expected a value (string, integer, true/false), "
                 f"found {self.describe(tok)}", tok)

    def parse_args(self, owner):
        """'(' already consumed. Returns (positional, named); a weave()
        chain or style reference is a positional ('weave', [Modifier])."""
        positional, named = [], {}
        if self.accept_punct(")"):
            return positional, named
        while True:
            tok = self.peek()
            if tok.kind == "ident" and tok.value == "weave":
                self.next()
                self.expect_punct("(", "after weave")
                self.expect_punct(")", "to close weave()")
                positional.append((("weave", self.parse_modifiers()), tok))
            elif (tok.kind == "ident" and tok.value in self.styles
                  and not (self.peek(1).kind == "punct"
                           and self.peek(1).value == ":")):
                self.next()
                positional.append(
                    (("weave", list(self.styles[tok.value])), tok))
            elif (tok.kind == "ident"
                  and self.peek(1).kind == "punct"
                  and self.peek(1).value == ":"):
                self.next(); self.next()
                if tok.value in named:
                    self.err(f"{owner}: duplicate argument '{tok.value}:'",
                             tok)
                named[tok.value] = self.parse_value()
            else:
                positional.append(self.parse_value())
            if self.accept_punct(","):
                if self.accept_punct(")"):
                    break
                continue
            self.expect_punct(")", f"to close {owner}(...) arguments")
            break
        return positional, named

    def parse_modifiers(self):
        mods = []
        while self.peek().kind == "punct" and self.peek().value == ".":
            self.next()
            name_tok = self.next()
            if name_tok.kind != "ident":
                self.err("expected a modifier name after '.'", name_tok)
            self.expect_punct("(", f"after modifier .{name_tok.value}")
            positional, named = self.parse_args(f".{name_tok.value}")
            if named:
                self.err(f"modifier .{name_tok.value} takes positional "
                         f"arguments only", name_tok)
            mods.append(make_modifier(name_tok.value,
                                      [v for v, _ in positional],
                                      name_tok))
        return mods

    def take_weave(self, node, positional):
        for val, _ in positional:
            if isinstance(val, tuple) and val[0] == "weave":
                node.modifiers.extend(val[1])

    # -- nodes -------------------------------------------------------
    def parse_node(self):
        tok = self.next()
        if tok.kind != "ident":
            self.err(f"expected a component name (Orbit, Vision, ...), "
                     f"found {self.describe(tok)}", tok)
        name = tok.value
        if name in UNSUPPORTED_NODES:
            self.err(f"{name} is vision-book vocabulary but "
                     f"{UNSUPPORTED_NODES[name]}; not lowered by this "
                     f"prototype", tok)
        if name in CONTAINERS or name == "Mesh":
            node = Node(name, tok.line)
            if self.accept_punct("("):
                positional, named = self.parse_args(name)
                self.take_weave(node, positional)
                plain = _plain(positional)
                if name == "Mesh":
                    if plain:
                        self.err("Mesh arguments are named: "
                                 "Mesh(cols: 2, gap: 12)", tok)
                    _no_extra(name, named, {"cols", "gap"}, tok)
                    node.args["cols"] = _as_int(
                        name, "cols", _need(name, named, "cols", tok), 1)
                    node.args["gap"] = (
                        _as_int(name, "gap", named["gap"], 0)
                        if "gap" in named else 0)
                elif named or plain:
                    self.err(f"{name} takes at most one weave() chain "
                             f"or style name; put children in "
                             f"{name} {{ ... }}", tok)
            elif name == "Mesh":
                self.err("Mesh needs its column count: "
                         "Mesh(cols: 2, gap: 12) { ... }", tok)
            self.expect_punct("{", f"to open {name} children")
            node.children = self.parse_children(name, tok)
            node.modifiers.extend(self.parse_modifiers())
            return node
        if name == "Scaffold":
            node = Node(name, tok.line)
            if self.accept_punct("("):
                positional, named = self.parse_args(name)
                self.take_weave(node, positional)
                if named or _plain(positional):
                    self.err("Scaffold takes at most one weave() chain",
                             tok)
            self.expect_punct("{", "to open Scaffold slots")
            seen = set()
            while True:
                while self.accept_punct(";") or self.accept_punct(","):
                    pass
                slot_tok = self.peek()
                if slot_tok.kind == "punct" and slot_tok.value == "}":
                    self.next()
                    break
                if slot_tok.kind == "eof":
                    self.err("unterminated Scaffold { ... } block", slot_tok)
                if slot_tok.kind != "ident":
                    self.err("Scaffold children are slots: top_bar: ... "
                             "content: ... bottom_bar: ... fab: ...",
                             slot_tok)
                self.next()
                if slot_tok.value not in SCAFFOLD_SLOTS:
                    self.err(f"unknown Scaffold slot '{slot_tok.value}' "
                             f"(supported: {', '.join(SCAFFOLD_SLOTS)})",
                             slot_tok)
                if slot_tok.value in seen:
                    self.err(f"duplicate Scaffold slot "
                             f"'{slot_tok.value}'", slot_tok)
                seen.add(slot_tok.value)
                self.expect_punct(":", f"after Scaffold slot "
                                       f"'{slot_tok.value}'")
                node.children.append((slot_tok.value, self.parse_node()))
            if not node.children:
                self.err("Scaffold needs at least one slot", tok)
            node.modifiers.extend(self.parse_modifiers())
            return node
        if name in LEAVES:
            self.expect_punct("(", f"after {name}")
            positional, named = self.parse_args(name)
            node = Node("Input" if name == "TextField" else name,
                        tok.line)
            node.args = bind_leaf_args(name, positional, named, tok,
                                   self.flux)
            self.take_weave(node, positional)
            node.modifiers.extend(self.parse_modifiers())
            if self.peek().kind == "punct" and self.peek().value == "{":
                self.parse_event_block(node, name, tok)
                node.modifiers.extend(self.parse_modifiers())
            return node
        known = ", ".join(sorted(CONTAINERS) + sorted(SPECIAL_CONTAINERS)
                          + sorted(LEAVES))
        self.err(f"unknown component '{name}' (supported: {known})", tok)

    def parse_event_block(self, node, name, tok):
        """Trigger { emit "x" } / Input|Toggle|Slider { absorb "x" {...} }"""
        if name not in EVENT_BLOCK:
            self.err(f"{name} does not take a {{ ... }} block", self.peek())
        want = EVENT_BLOCK[name]
        self.expect_punct("{", f"to open {name} event block")
        kw = self.next()
        if kw.kind != "ident" or kw.value != want:
            self.err(f"{name} block must be {{ {want} \"event_name\" }}, "
                     f"found {self.describe(kw)}", kw)
        ev = self.next()
        if ev.kind != "string":
            self.err(f"{want} needs an event name string, found "
                     f"{self.describe(ev)}", ev)
        if "action" in node.args and node.args["action"] is not None:
            self.err(f"{name} has both action: and a {want} block; "
                     f"use one", tok)
        node.event = ev.value
        if want == "absorb" and self.peek().kind == "punct" \
                and self.peek().value == "{":
            body = self.parse_handler_body(ev)
            try:
                node.handler = lower_handler_body(body, self.flux)
            except XuiError as exc:
                self.warnings.append(
                    (exc.line, f"absorb \"{ev.value}\" body not "
                               f"lowered ({exc.msg}); only the "
                               f"event-name -> action-id mapping is"))
        while self.accept_punct(";"):
            pass
        self.expect_punct("}", f"to close {name} event block")

    def parse_handler_body(self, ev_tok):
        """Consume { ... } and return the inner tokens."""
        self.expect_punct("{", "to open absorb body")
        body, depth = [], 1
        while depth:
            t = self.next()
            if t.kind == "eof":
                self.err("unterminated absorb body", ev_tok)
            if t.kind == "punct" and t.value == "{":
                depth += 1
            elif t.kind == "punct" and t.value == "}":
                depth -= 1
                if depth == 0:
                    break
            body.append(t)
        return body

    def parse_children(self, owner, owner_tok):
        children = []
        while True:
            while self.accept_punct(";") or self.accept_punct(","):
                pass
            tok = self.peek()
            if tok.kind == "punct" and tok.value == "}":
                self.next()
                return children
            if tok.kind == "eof":
                self.err(f"unterminated {owner} {{ ... }} block opened "
                         f"on line {owner_tok.line}", tok)
            children.append(self.parse_node())

    # -- top level ---------------------------------------------------
    def parse_file(self):
        screens, seen = [], set()
        while True:
            while self.accept_punct(";"):
                pass
            tok = self.peek()
            if tok.kind == "eof":
                break
            if tok.kind == "punct" and tok.value == "~":
                self.next()
                kw = self.next()
                if kw.kind != "ident" or kw.value != "link":
                    self.err('expected ~link "fusion-ui"', kw)
                target = self.next()
                if target.kind != "string":
                    self.err('~link needs a string, e.g. ~link '
                             '"fusion-ui"', target)
                continue
            if tok.kind == "ident" and tok.value == "flux":
                self.next()
                name_tok = self.next()
                if name_tok.kind != "ident":
                    self.err("expected a name after 'flux'", name_tok)
                flux_type = None
                if self.accept_punct(":"):
                    type_tok = self.next()
                    if type_tok.kind != "ident":
                        self.err("expected a type after 'flux name:'",
                                 type_tok)
                    flux_type = type_tok.value
                self.expect_punct("=", "in flux declaration "
                                       "(flux name: type = literal)")
                val, vtok = self.parse_value()
                if isinstance(val, tuple):
                    self.err("flux initial value must be a literal in "
                             "this prototype", vtok)
                if flux_type is None:
                    flux_type = ("bool" if isinstance(val, bool) else
                                 "int" if isinstance(val, int) else "str")
                self.flux[name_tok.value] = (flux_type, val)
                continue
            if tok.kind == "ident" and tok.value == "atom":
                self.next()
                name_tok = self.next()
                if name_tok.kind != "ident":
                    self.err("expected a style name after 'atom'", name_tok)
                self.expect_punct("=", "in atom style declaration "
                                       "(atom card = weave()...)")
                w = self.next()
                if w.kind != "ident" or w.value != "weave":
                    self.err("only weave() styles are supported at top "
                             "level: atom card = weave()...", w)
                self.expect_punct("(", "after weave")
                self.expect_punct(")", "to close weave()")
                self.styles[name_tok.value] = self.parse_modifiers()
                continue
            if tok.kind == "ident" and tok.value == "strand":
                self.err("top-level 'strand' is vision-book "
                         "vocabulary but not lowered by this prototype "
                         "yet", tok)
            if tok.kind == "ident" and tok.value == "absorb":
                self.next()
                ev = self.next()
                if ev.kind != "string":
                    self.err('absorb needs an event name: absorb '
                             '"increment" { count = count + 1 }', ev)
                body = self.parse_handler_body(ev)
                lowered = lower_handler_body(body, self.flux)
                self.handlers.append((ev.value, lowered, ev.line))
                continue
            if tok.kind != "ident" or tok.value != "fusion":
                self.err(f"expected 'fusion Name {{ ... }}' at top "
                         f"level, found {self.describe(tok)}", tok)
            self.next()
            name_tok = self.next()
            if name_tok.kind != "ident":
                self.err("expected a screen name after 'fusion'", name_tok)
            if name_tok.value in seen:
                self.err(f"duplicate fusion screen '{name_tok.value}'",
                         name_tok)
            seen.add(name_tok.value)
            self.expect_punct("{", f"to open fusion {name_tok.value}")
            root = self.parse_node()
            while self.accept_punct(";"):
                pass
            self.expect_punct("}", f"to close fusion {name_tok.value} "
                                   f"(exactly one root node per screen)")
            screens.append(Screen(name_tok.value, tok.line, root))
        if not screens:
            self.err("empty file: expected at least one "
                     "'fusion Name { ... }' screen", self.peek())
        return Program(screens, self.flux, self.handlers,
                       self.warnings)


# ------------------------------------------------------------------ binding

def _need(owner, args, key, tok):
    if key not in args:
        raise XuiError(f"{owner} requires argument '{key}:'", tok.line,
                       tok.col)
    return args[key]


def _as_str(owner, key, pair, flux=None):
    val, tok = pair
    if isinstance(val, tuple) and val[0] == "fstring":
        def sub(m):
            v = (flux or {})[m.group(1).strip()][1]
            return str(v).lower() if isinstance(v, bool) else str(v)
        return re.sub(r"\{([^{}]+)\}", sub, val[1])
    if isinstance(val, tuple):
        raise XuiError(
            f"{owner} argument '{key}': '{val[1]}' looks like a flux "
            f"binding, which is not lowered yet; use a literal here",
            tok.line, tok.col)
    if not isinstance(val, str):
        raise XuiError(f"{owner} argument '{key}' must be a string",
                       tok.line, tok.col)
    return val


def _as_int(owner, key, pair, minimum=None):
    val, tok = pair
    if isinstance(val, tuple):
        raise XuiError(
            f"{owner} argument '{key}': '{val[1]}' looks like a flux "
            f"binding, which is not lowered yet; use a literal here",
            tok.line, tok.col)
    if not isinstance(val, int) or isinstance(val, bool):
        raise XuiError(f"{owner} argument '{key}' must be an integer",
                       tok.line, tok.col)
    if minimum is not None and val < minimum:
        raise XuiError(f"{owner} argument '{key}' must be >= {minimum}, "
                       f"got {val}", tok.line, tok.col)
    return val


def _no_extra(owner, named, allowed, tok):
    for key in named:
        if key not in allowed:
            raise XuiError(f"{owner} has no argument '{key}:' "
                           f"(supported: {', '.join(sorted(allowed))})",
                           tok.line, tok.col)


def _plain(positional):
    return [(v, t) for v, t in positional
            if not (isinstance(v, tuple) and v[0] == "weave")]


def _action(owner, named):
    """Explicit action: id, or None (event block / auto-assign later)."""
    if "action" in named:
        return _as_int(owner, "action", named["action"], 0)
    return None


def bind_leaf_args(name, positional, named, tok, flux=None):
    pos = _plain(positional)
    args = {}
    if name == "Vision":
        _no_extra(name, named, {"text"}, tok)
        if len(pos) > 1 or (pos and "text" in named):
            raise XuiError('Vision takes one text: Vision("...")',
                           tok.line, tok.col)
        pair = pos[0] if pos else _need(name, named, "text", tok)
        args["text"] = _as_str(name, "text", pair, flux)
        if isinstance(pair[0], tuple) and pair[0][0] == "fstring":
            args["bind"] = pair[0][1]   # reactive template
    elif name == "Trigger":
        _no_extra(name, named, {"label", "action"}, tok)
        if len(pos) > 1 or (pos and "label" in named):
            raise XuiError('Trigger takes one label: Trigger("Save") '
                           '{ emit "save" }', tok.line, tok.col)
        pair = pos[0] if pos else _need(name, named, "label", tok)
        args["label"] = _as_str(name, "label", pair, flux)
        args["action"] = _action(name, named)
    elif name == "Spacer":
        _no_extra(name, named, {"weight"}, tok)
        if len(pos) > 1 or (pos and "weight" in named):
            raise XuiError("Spacer takes Spacer(n) or Spacer(weight: n)",
                           tok.line, tok.col)
        if "weight" in named:
            args["weight"] = _as_int(name, "weight", named["weight"], 0)
        else:
            args["size"] = _as_int(name, "size", pos[0], 0) if pos else 0
    elif name in ("Input", "TextField"):
        _no_extra(name, named, {"placeholder", "action"}, tok)
        if len(pos) > 1 or (pos and "placeholder" in named):
            raise XuiError('Input takes one placeholder: '
                           'Input("Search...") { absorb "on_change" }',
                           tok.line, tok.col)
        pair = (pos[0] if pos
                else _need(name, named, "placeholder", tok))
        args["placeholder"] = _as_str(name, "placeholder", pair, flux)
        args["action"] = _action(name, named)
    elif name == "Toggle":
        _no_extra(name, named, {"label", "on", "action"}, tok)
        args["label"], args["on"] = "", 0
        rest = list(pos)
        if rest and (isinstance(rest[0][0], str)
                     or (isinstance(rest[0][0], tuple)
                         and rest[0][0][0] == "fstring")):
            args["label"] = _as_str(name, "label", rest.pop(0), flux)
        elif "label" in named:
            args["label"] = _as_str(name, "label", named["label"], flux)
        if rest:
            val, vtok = rest.pop(0)
            if isinstance(val, tuple):
                raise XuiError(
                    f"Toggle({val[1]}) flux binding is vision-book "
                    f"form but not lowered yet; write "
                    f'Toggle("Label", true) {{ absorb "on_toggle" }}',
                    vtok.line, vtok.col)
            if not isinstance(val, bool):
                raise XuiError('Toggle second argument is the initial '
                               'state: Toggle("Wi-Fi", true)',
                               vtok.line, vtok.col)
            args["on"] = 1 if val else 0
        if rest:
            raise XuiError('Toggle takes Toggle("Label", true) plus '
                           'an absorb block', tok.line, tok.col)
        if "on" in named:
            val, vtok = named["on"]
            if not isinstance(val, bool):
                raise XuiError("Toggle argument 'on' must be true or "
                               "false", vtok.line, vtok.col)
            args["on"] = 1 if val else 0
        args["action"] = _action(name, named)
    elif name == "Slider":
        _no_extra(name, named, {"min", "max", "value", "action"}, tok)
        if pos and isinstance(pos[0][0], tuple):
            raise XuiError(
                f"Slider({pos[0][0][1]}, ...) flux binding is "
                f"vision-book form but not lowered yet; write "
                f'Slider(0, 100, 65) {{ absorb "on_slide" }} '
                f"(min, max, value)", pos[0][1].line, pos[0][1].col)
        if pos and named.keys() & {"min", "max", "value"}:
            raise XuiError("Slider: use either Slider(min, max, value) "
                           "or named min:/max:/value:, not both",
                           tok.line, tok.col)
        if pos:
            if len(pos) != 3:
                raise XuiError("Slider positional form is "
                               "Slider(min, max, value), e.g. "
                               "Slider(0, 100, 65)", tok.line, tok.col)
            for key, pair in zip(("min", "max", "value"), pos):
                args[key] = _as_int(name, key, pair)
        else:
            for key in ("min", "max", "value"):
                args[key] = _as_int(name, key,
                                    _need(name, named, key, tok))
        if args["max"] <= args["min"]:
            raise XuiError(f"Slider max ({args['max']}) must be greater "
                           f"than min ({args['min']})",
                           tok.line, tok.col)
        if not args["min"] <= args["value"] <= args["max"]:
            raise XuiError(f"Slider value ({args['value']}) must lie "
                           f"between min and max", tok.line, tok.col)
        args["action"] = _action(name, named)
    elif name == "Image":
        _no_extra(name, named, {"seed", "width", "height"}, tok)
        if pos and isinstance(pos[0][0], str):
            raise XuiError(
                'Image("assets/logo.png", ...) is the vision-book '
                "form, but the engine cannot load image files yet; "
                "its Image is procedural -- write Image(seed: 7)"
                ".width(120).height(80) for now",
                pos[0][1].line, pos[0][1].col)
        if len(pos) > 1 or (pos and "seed" in named):
            raise XuiError("Image takes Image(seed: N) (or Image(N)) "
                           "plus .width()/.height() modifiers",
                           tok.line, tok.col)
        args["seed"] = (_as_int(name, "seed", pos[0]) if pos else
                        _as_int(name, "seed", named["seed"])
                        if "seed" in named else 0)
        if "width" in named:
            args["width"] = _as_int(name, "width", named["width"], 1)
        if "height" in named:
            args["height"] = _as_int(name, "height", named["height"], 1)
    elif name == "Divider":
        _no_extra(name, named, set(), tok)
        if pos:
            raise XuiError("Divider() takes no arguments (style it "
                           "with weave modifiers)", tok.line, tok.col)
    return args


# Modifier table: name -> (arg kinds, weave pulse). Kinds: int>=0,
# int>=1, hex, align. Vision-book names first, prototype additions
# marked; recognised-but-unlowered vision modifiers error clearly.
MODIFIERS = {
    "padding":       (["int0", "int0?"], "weave_padding"),   # (v, h)
    "background":    (["hex"], "weave_background"),
    "color":         (["hex"], "weave_foreground"),
    "corner_radius": (["int0"], "weave_corner_radius"),
    "width":         (["int0"], "weave_width"),
    "height":        (["int0"], "weave_height"),
    "fill_width":    ([], "weave_fill_width"),
    "fill_height":   ([], "weave_fill_height"),
    "fill":          ([], None),               # expands to both fills
    "weight":        (["int0"], "weave_weight"),
    # prototype additions:
    "gap":           (["int0"], "weave_gap"),
    "foreground":    (["hex"], "weave_foreground"),
    "font_scale":    (["int1"], "weave_font_scale"),
    "size":          (["int0", "int0"], "weave_size"),
    "align":         (["align"], "weave_align"),
    "justify":       (["align"], "weave_justify"),
}
UNSUPPORTED_MODIFIERS = {
    "elevation", "alpha", "rotate", "scale", "clip", "scrollable_v",
    "scrollable_h", "clickable", "focusable", "border_width",
    "border_color", "min_width", "max_width", "min_height",
    "max_height", "aspect_ratio", "offset", "padding_h", "padding_v",
}


def make_modifier(name, values, tok):
    if name in UNSUPPORTED_MODIFIERS:
        raise XuiError(f"modifier .{name} is vision-book vocabulary "
                       f"but the engine has no such weave yet; not "
                       f"lowered by this prototype", tok.line, tok.col)
    if name not in MODIFIERS:
        raise XuiError(f"unknown modifier .{name} (supported: "
                       + ", ".join("." + m for m in sorted(MODIFIERS))
                       + ")", tok.line, tok.col)
    kinds, _ = MODIFIERS[name]
    required = sum(1 for k in kinds if not k.endswith("?"))
    if not required <= len(values) <= len(kinds):
        want = (f"{required}" if required == len(kinds)
                else f"{required} or {len(kinds)}")
        raise XuiError(f"modifier .{name} takes {want} argument(s), "
                       f"got {len(values)}", tok.line, tok.col)
    checked = []
    for kind, val in zip(kinds, values):
        kind = kind.rstrip("?")
        if kind in ("int0", "int1"):
            minimum = 1 if kind == "int1" else 0
            if not isinstance(val, int) or isinstance(val, bool):
                raise XuiError(f"modifier .{name} argument must be an "
                               f"integer", tok.line, tok.col)
            if val < minimum:
                raise XuiError(f"modifier .{name} argument must be "
                               f">= {minimum}, got {val}",
                               tok.line, tok.col)
            checked.append(val)
        elif kind == "hex":
            if not isinstance(val, str) or not HEX_RE.match(val):
                raise XuiError(f'modifier .{name} argument must be a '
                               f'colour like "#6C63FF", got {val!r}',
                               tok.line, tok.col)
            checked.append(val.upper())
        elif kind == "align":
            if not (isinstance(val, tuple) and val[0] == "ident"
                    and val[1] in ALIGN):
                raise XuiError(f"modifier .{name} argument must be one "
                               f"of {', '.join(sorted(ALIGN))}",
                               tok.line, tok.col)
            checked.append(ALIGN[val[1]])
    if name == "padding" and len(checked) == 1:
        checked = [checked[0], checked[0]]
    return Modifier(name, checked, tok.line)


# ------------------------------------------------------- absorb handlers

def lower_handler_body(toks, flux):
    """Lower an absorb body to .xp statements. Subset: assignments to
    flux variables (=, +=, -=) over literals / flux / arithmetic, and
    if/else blocks. Anything else is a clear error (top-level) or a
    warning (inline absorb block)."""
    pos = [0]

    def peek():
        return toks[pos[0]] if pos[0] < len(toks) else None

    def take():
        t = toks[pos[0]]; pos[0] += 1; return t

    def fail(msg, tok):
        raise XuiError(msg, tok.line, tok.col)

    def expr():
        # One line per statement/condition in this subset.
        start_line = peek().line if peek() else 0
        parts = []
        while True:
            t = peek()
            if t is None or (parts and t.line != start_line):
                break
            if t.kind == "punct" and t.value in (";", "{", "}"):
                break
            if t.kind == "ident" and t.value in ("if", "else") and parts:
                break
            take()
            if t.kind == "int":
                parts.append(str(t.value))
            elif t.kind == "string":
                parts.append(xp_str(t.value))
            elif t.kind == "fstring":
                parts.append('f"' + t.value + '"')
            elif t.kind == "ident":
                if t.value in ("true", "false"):
                    parts.append(t.value)
                elif t.value in flux:
                    parts.append(t.value)
                else:
                    fail(f"'{t.value}' in absorb body is not a flux "
                         f"variable (only flux assignments are "
                         f"lowered; input_value/slider_value are "
                         f"roadmap)", t)
            elif t.kind == "punct" and t.value in "+-*/%()<>!":
                # fold ==, !=, >=, <= split by the lexer
                nxt = peek()
                if (t.value in "=<>!" and nxt is not None
                        and nxt.kind == "punct" and nxt.value == "="):
                    take(); parts.append(t.value + "=")
                else:
                    parts.append(t.value)
            else:
                fail(f"unsupported token {t.value!r} in absorb body", t)
        if not parts:
            t = peek() or (toks[-1] if toks else Tok("eof", None, 1, 1))
            fail("expected an expression in absorb body", t)
        return " ".join(parts)

    def block(depth):
        lines = []
        pad = "    " * depth
        while True:
            t = peek()
            if t is None:
                return lines
            if t.kind == "punct" and t.value == ";":
                take(); continue
            if t.kind == "punct" and t.value == "}":
                return lines
            if t.kind == "ident" and t.value == "if":
                take()
                cond = expr()
                brace = take() if peek() else None
                if brace is None or brace.value != "{":
                    fail("expected { after if condition in absorb body",
                         brace or t)
                lines.append(f"{pad}if {cond} {{")
                lines.extend(block(depth + 1))
                end = take() if peek() else None
                if end is None or end.value != "}":
                    fail("unterminated if block in absorb body", t)
                nxt = peek()
                if nxt is not None and nxt.kind == "ident" \
                        and nxt.value == "else":
                    take()
                    brace = take() if peek() else None
                    if brace is None or brace.value != "{":
                        fail("expected { after else in absorb body",
                             brace or t)
                    lines.append(f"{pad}}} else {{")
                    lines.extend(block(depth + 1))
                    end = take() if peek() else None
                    if end is None or end.value != "}":
                        fail("unterminated else block in absorb body", t)
                lines.append(f"{pad}}}")
                continue
            if t.kind == "ident":
                name_tok = take()
                if name_tok.value not in flux:
                    fail(f"absorb body assigns '{name_tok.value}', "
                         f"which is not a declared flux variable",
                         name_tok)
                op = take() if peek() else None
                if op is None or op.kind != "punct" \
                        or op.value not in ("=", "+", "-"):
                    fail(f"expected =, += or -= after "
                         f"'{name_tok.value}' in absorb body",
                         op or name_tok)
                if op.value in ("+", "-"):
                    eq = take() if peek() else None
                    if eq is None or eq.value != "=":
                        fail(f"expected {op.value}= in absorb body",
                             eq or op)
                    op_text = op.value + "="
                else:
                    op_text = "="
                rhs = expr()
                lines.append(f"{pad}{name_tok.value} {op_text} {rhs}")
                continue
            fail(f"unsupported statement in absorb body: {t.value!r} "
                 f"(only flux assignments and if/else are lowered)", t)

    return "\n".join(block(2))


# ------------------------------------------------------- event id mapping

def assign_actions(screens, handler_events=()):
    """Resolve node.args['action']: explicit ids kept; emit/absorb
    event names get stable ids in first-use order (skipping explicit
    ids); interactive leaves with neither get a fresh id too.
    Returns [(event_name, action_id)] in assignment order."""
    nodes = []
    def walk(node):
        nodes.append(node)
        for child in node.children:
            walk(child[1] if isinstance(child, tuple) else child)
    for screen in screens:
        walk(screen.root)
    used = {n.args["action"] for n in nodes
            if n.args.get("action") is not None}
    events, next_id = {}, 1
    def fresh():
        nonlocal next_id
        while next_id in used:
            next_id += 1
        used.add(next_id)
        return next_id
    for node in nodes:
        if node.event is not None:
            if node.event not in events:
                events[node.event] = fresh()
            node.args["action"] = events[node.event]
        elif "action" in node.args and node.args["action"] is None:
            node.args["action"] = fresh()
    for event in handler_events:
        if event not in events:
            events[event] = fresh()
    return list(events.items())


# ------------------------------------------------------------------ codegen

def xp_str(s):
    out = []
    for ch in s:
        if ch == '"':
            out.append('\\"')
        elif ch == "\\":
            out.append("\\\\")
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\t":
            out.append("\\t")
        else:
            out.append(ch)
    return '"' + "".join(out) + '"'


class Codegen:
    def __init__(self, bound_globals=None, click_globals=None):
        self.counter = 0
        self.lines = []
        self.bound_globals = bound_globals or {}   # id(node) -> global
        self.click_globals = click_globals or {}

    def fresh(self, depth, ctor, node, note=""):
        var = f"n{self.counter}"
        self.counter += 1
        self.lines.append(f"{'    ' * depth}atom {var} = {ctor}"
                          f"  // .xui line {node.line}: {node.kind}{note}")
        return var

    def apply_modifiers(self, var, node, depth):
        pad = "    " * depth
        for mod in node.modifiers:
            if mod.name == "fill":
                self.lines.append(f"{pad}weave_fill_width(e, {var})")
                self.lines.append(f"{pad}weave_fill_height(e, {var})")
                continue
            pulse = MODIFIERS[mod.name][1]
            args = list(mod.args)
            if mod.name == "padding":
                # .xui padding(vertical, horizontal) (vision book);
                # engine weave_padding(e, id, px, py).
                args = [args[1], args[0]]
            rendered = ", ".join(xp_str(v) if isinstance(v, str)
                                 and v.startswith("#") else str(v)
                                 for v in args)
            suffix = f", {rendered}" if rendered else ""
            self.lines.append(f"{pad}{pulse}(e, {var}{suffix})")

    def emit_children(self, var, children, depth, weight_each=False):
        pad = "    " * depth
        for child in children:
            saved = None
            if weight_each:
                # A Mesh cell is sized by weight; fill would measure
                # as the whole row and push siblings off-screen.
                saved = child.modifiers
                child.modifiers = [m for m in saved
                                   if m.name not in ("fill_width",
                                                     "fill_height",
                                                     "fill")]
            child_var = self.emit_node(child, depth)
            if saved is not None:
                child.modifiers = saved
            if weight_each:
                self.lines.append(f"{pad}weave_weight(e, {child_var}, 1)"
                                  f"  // Mesh cell")
            self.lines.append(f"{pad}fusion_add(e, {var}, {child_var})")

    def emit_node(self, node, depth):
        pad = "    " * depth
        a = node.args
        event_note = (f' {EVENT_BLOCK.get(node.kind, "emit")} '
                      f'"{node.event}" -> action {a.get("action")}'
                      if node.event else "")
        if node.kind in CONTAINERS:
            var = self.fresh(depth, f"{CONTAINERS[node.kind]}(e)", node)
            # Declarative default: children stretch on the cross axis
            # (a card's content fills the card); .align(...) overrides.
            self.lines.append(
                f"{pad}weave_align(e, {var}, FUSION_STRETCH)")
            self.apply_modifiers(var, node, depth)
            self.emit_children(var, node.children, depth)
            return var
        if node.kind == "Mesh":
            var = self.fresh(depth, "fusion_orbit(e)", node,
                             f" cols={a['cols']} gap={a['gap']}")
            self.lines.append(
                f"{pad}weave_align(e, {var}, FUSION_STRETCH)")
            if a["gap"]:
                self.lines.append(f"{pad}weave_gap(e, {var}, {a['gap']})")
            self.apply_modifiers(var, node, depth)
            cols = a["cols"]
            for start in range(0, len(node.children), cols):
                row = self.fresh(depth, "fusion_orbit_h(e)", node,
                                 " row")
                self.lines.append(
                    f"{pad}weave_align(e, {row}, FUSION_STRETCH)")
                if a["gap"]:
                    self.lines.append(
                        f"{pad}weave_gap(e, {row}, {a['gap']})")
                self.emit_children(
                    row, node.children[start:start + cols], depth,
                    weight_each=True)
                self.lines.append(f"{pad}fusion_add(e, {var}, {row})")
            return var
        if node.kind == "Scaffold":
            var = self.fresh(depth, "fusion_orbit(e)", node)
            self.lines.append(
                f"{pad}weave_align(e, {var}, FUSION_STRETCH)")
            self.apply_modifiers(var, node, depth)
            slots = dict(node.children)
            for slot in SCAFFOLD_SLOTS:
                if slot not in slots:
                    continue
                child = slots[slot]
                if slot == "fab":
                    # No overlay layer yet: right-aligned row.
                    row = self.fresh(depth, "fusion_orbit_h(e)", node,
                                     " fab row (approximation)")
                    self.lines.append(
                        f"{pad}weave_justify(e, {row}, FUSION_END)")
                    self.emit_children(row, [child], depth)
                    self.lines.append(f"{pad}fusion_add(e, {var}, {row})")
                    continue
                child_var = self.emit_node(child, depth)
                if slot == "content":
                    self.lines.append(
                        f"{pad}weave_weight(e, {child_var}, 1)"
                        f"  // Scaffold content fills leftover height")
                self.lines.append(
                    f"{pad}fusion_add(e, {var}, {child_var})"
                    f"  // Scaffold {slot}")
            return var
        if node.kind == "Divider":
            var = self.fresh(depth, "fusion_signal(e)", node)
            self.lines.append(f"{pad}weave_height(e, {var}, 1)")
            self.lines.append(f"{pad}weave_corner_radius(e, {var}, 0)")
            self.lines.append(
                f'{pad}weave_background(e, {var}, "#2A2A3E")')
            self.lines.append(f"{pad}weave_fill_width(e, {var})")
            self.apply_modifiers(var, node, depth)
            return var
        if node.kind == "Vision":
            ctor = f"fusion_vision(e, {xp_str(a['text'])})"
        elif node.kind == "Trigger":
            ctor = (f"fusion_trigger(e, {xp_str(a['label'])}, "
                    f"{a['action']})")
        elif node.kind == "Spacer":
            ctor = (f"fusion_spacer_weight(e, {a['weight']})"
                    if "weight" in a
                    else f"fusion_spacer(e, {a['size']})")
        elif node.kind == "Input":
            ctor = (f"fusion_text_field(e, {xp_str(a['placeholder'])}, "
                    f"{a['action']})")
        elif node.kind == "Toggle":
            ctor = (f"fusion_toggle(e, {xp_str(a['label'])}, {a['on']}, "
                    f"{a['action']})")
        elif node.kind == "Slider":
            ctor = (f"fusion_slider(e, {a['min']}, {a['max']}, "
                    f"{a['value']}, {a['action']})")
        elif node.kind == "Image":
            ctor = f"fusion_image(e, {a['seed']})"
        else:  # pragma: no cover - parser only builds known kinds
            raise AssertionError(node.kind)
        var = self.fresh(depth, ctor, node, event_note)
        if id(node) in self.bound_globals:
            self.lines.append(
                f"{pad}{self.bound_globals[id(node)]} = {var}"
                f"  // flux-bound Vision, see update pulse")
        if id(node) in self.click_globals:
            self.lines.append(
                f"{pad}{self.click_globals[id(node)]} = {var}"
                f"  // demo-click target")
        if node.kind == "Image" and ("width" in a or "height" in a):
            self.lines.append(
                f"{pad}weave_size(e, {var}, {a.get('width', 96)}, "
                f"{a.get('height', 64)})")
        self.apply_modifiers(var, node, depth)
        return var


def action_const_name(event, taken):
    base = "ACTION_" + re.sub(r"[^A-Za-z0-9]+", "_", event).upper()
    base = base.strip("_") or "ACTION_EVENT"
    name, suffix = base, 2
    while name in taken:
        name = f"{base}_{suffix}"
        suffix += 1
    taken.add(name)
    return name


def _walk(node):
    yield node
    for child in node.children:
        yield from _walk(child[1] if isinstance(child, tuple) else child)


def generate(program, events, source_name, stem, width, height,
             background, with_main, output_name=None, demo_clicks=False):
    out = []
    out.append(f"// {stem}.xp -- GENERATED by tools/xui_compile.py "
               f"from {source_name}. Do not edit by hand;")
    out.append(f"// edit {source_name} and re-run:")
    out.append(f"//   python3 tools/xui_compile.py {source_name} "
               f"-o {output_name or stem + '.xp'}"
               + (" --demo-clicks" if demo_clicks else ""))
    out.append("// Declarative .xui (vision-book vocabulary) lowered "
               "to the Fusion builder API (src/aeoncorex/fusion/widgets/widgets.xp;")
    out.append("// engine modules and canonical build list: src/MODULES.md).")
    out.append("// Compile entry-first with the engine:")
    out.append(f"//   $XPHAGE build {stem}.xp " + ENGINE_FILES)
    out.append("")
    if with_main:
        out.append('extern "C" {')
        out.append("    pulse xprt_arg_count() -> int")
        out.append("    pulse xprt_arg_get(i: int) -> str")
        out.append("}")
        out.append("")
    event_action = dict(events)
    # Handlers: top-level absorb + inline absorb bodies, source order
    # per event (inline handlers ride on their node).
    handlers = {}
    for event, body, _line in program.handlers:
        handlers.setdefault(event, []).append(body)
    for screen in program.screens:
        for node in _walk(screen.root):
            if node.handler:
                handlers.setdefault(node.event, []).append(node.handler)
    # Flux-bound Vision nodes + demo-click Trigger nodes get globals
    # so update/dispatch/main pulses can reach them after build.
    bound = {}      # screen name -> [(global, template)]
    bound_globals, click_globals, click_order = {}, {}, []
    for screen in program.screens:
        bound[screen.name] = []
        for node in _walk(screen.root):
            if node.kind == "Vision" and "bind" in node.args:
                g = f"bound_{screen.name}_{len(bound[screen.name])}"
                bound_globals[id(node)] = g
                bound[screen.name].append((g, node.args["bind"]))
            if (demo_clicks and node.kind == "Trigger" and node.event
                    and node.event in handlers):
                g = f"click_{screen.name}_{len(click_order)}"
                click_globals[id(node)] = g
                click_order.append((g, node.event))
    if program.flux:
        out.append("// flux state (reactive: bound Vision text is "
                   "re-evaluated by update_<Screen>).")
        for name, (ftype, value) in program.flux.items():
            lit = (xp_str(value) if isinstance(value, str)
                   else str(value).lower() if isinstance(value, bool)
                   else str(value))
            out.append(f"flux {name}: {ftype} = {lit}")
        out.append("")
    globals_ = [g for lst in bound.values() for g, _ in lst]
    globals_ += [g for g, _ in click_order]
    if globals_:
        for g in globals_:
            out.append(f"shadow {g}: int = -1")
        out.append("")
    if events:
        out.append("// emit/absorb event name -> action id "
                   "(fusion_poll_event returns these).")
        taken = set()
        for event, action in events:
            out.append(f"atom {action_const_name(event, taken)}: int = "
                       f"{action}  // \"{event}\"")
        out.append("")
    for screen in program.screens:
        out.append(f"// fusion {screen.name} (.xui line {screen.line})")
        out.append(f"pulse build_{screen.name}(e: mut_ref Fusion) "
                   f"-> int {{")
        gen = Codegen(bound_globals, click_globals)
        root_var = gen.emit_node(screen.root, 1)
        out.extend(gen.lines)
        out.append(f"    return {root_var}")
        out.append("}")
        out.append("")
        out.append(f"// Re-evaluate flux-bound Vision text of "
                   f"{screen.name}; call after flux changes "
                   f"(absorb_event does).")
        out.append(f"pulse update_{screen.name}(e: mut_ref Fusion) {{")
        if bound[screen.name]:
            for g, template in bound[screen.name]:
                out.append(f"    if {g} >= 0 {{ fusion_set_text(e, "
                           f"{g}, f\"{template}\") }}")
        else:
            out.append("    // no flux-bound Vision in this screen")
        out.append("}")
        out.append("")
    if handlers:
        out.append("// absorb dispatch: run the handler(s) for an "
                   "action id from fusion_poll_event, then re-render "
                   "bound Vision text.")
        out.append("pulse absorb_event(e: mut_ref Fusion, "
                   "action: int) {")
        for event, bodies in handlers.items():
            out.append(f"    if action == {event_action[event]} {{"
                       f"  // absorb \"{event}\"")
            for body in bodies:
                out.append(body)
            out.append("    }")
        for screen in program.screens:
            out.append(f"    update_{screen.name}(e)")
        out.append("}")
        out.append("")
    if with_main:
        first = program.screens[0].name
        out.append("pulse main() -> int {")
        out.append('    shadow out_dir = "."')
        out.append("    if xprt_arg_count() > 1 { "
                   "out_dir = xprt_arg_get(1) }")
        out.append(f"    shadow e = fusion_new({width}, {height})")
        out.append(f"    atom root = build_{first}(e)")
        out.append("    fusion_set_root(e, root)")
        out.append(f"    fusion_render(e, fusion_color("
                   f"{xp_str(background)}))")
        if demo_clicks and click_order:
            out.append("    // --demo-clicks: one simulated click per "
                       "handled emit Trigger;")
            out.append("    // absorb handlers mutate flux and bound "
                       "Vision re-renders.")
            for g, event in click_order:
                out.append(f"    if {g} >= 0 {{")
                out.append(f"        atom cx_{g} = e.x[{g}] + "
                           f"e.w[{g}] / 2")
                out.append(f"        atom cy_{g} = e.y[{g}] + "
                           f"e.h[{g}] / 2")
                out.append(f"        fusion_pointer_move(e, cx_{g}, "
                           f"cy_{g})")
                out.append(f"        fusion_pointer_down(e, cx_{g}, "
                           f"cy_{g})")
                out.append(f"        fusion_pointer_up(e, cx_{g}, "
                           f"cy_{g})")
                out.append('        beam ' + xp_str(
                    f'demo click: emit "{event}"'))
                out.append("        shadow ev = fusion_poll_event(e)")
                out.append("        while ev != -1 {")
                out.append("            absorb_event(e, ev)")
                out.append("            ev = fusion_poll_event(e)")
                out.append("        }")
                out.append(f"        fusion_render(e, fusion_color("
                           f"{xp_str(background)}))")
                out.append("    }")
        out.append(f"    atom png = fusion_save_png(e, out_dir + "
                   f"{xp_str('/' + stem + '.png')})")
        out.append(f'    beam f"{first}: root={{root}} '
                   f'png={{png}} -> {{out_dir}}/{stem}.png"')
        out.append("    if png == 0 { return 1 }")
        out.append("    return 0")
        out.append("}")
    return "\n".join(out) + "\n"


# ------------------------------------------------------------------ main

def main(argv=None):
    ap = argparse.ArgumentParser(
        description="Compile the documented .xui subset (vision-book "
                    "vocabulary) to builder-API XPhage (.xp). See the "
                    "module docstring for the syntax subset.")
    ap.add_argument("input", help="input .xui file")
    ap.add_argument("-o", "--output",
                    help="output .xp file (default: stdout)")
    ap.add_argument("--width", type=int, default=420,
                    help="screenshot canvas width (default 420)")
    ap.add_argument("--height", type=int, default=760,
                    help="screenshot canvas height (default 760)")
    ap.add_argument("--background", default="#12121E",
                    help='canvas background "#RRGGBB" (default #12121E)')
    ap.add_argument("--no-main", action="store_true",
                    help="emit only build_<Name>(e) pulses, no main()")
    ap.add_argument("--demo-clicks", action="store_true",
                    help="generated main() clicks each handled emit "
                         "Trigger once before the screenshot")
    args = ap.parse_args(argv)

    if args.width < 1 or args.height < 1:
        ap.error("--width/--height must be >= 1")
    if not HEX_RE.match(args.background):
        ap.error('--background must look like "#12121E"')

    src_path = Path(args.input)
    try:
        src = src_path.read_text(encoding="utf-8")
    except OSError as exc:
        print(f"xui_compile: cannot read {args.input}: {exc}",
              file=sys.stderr)
        return 2
    try:
        program = Parser(lex(src)).parse_file()
    except XuiError as exc:
        print(f"{args.input}:{exc.line}:{exc.col}: error: {exc.msg}",
              file=sys.stderr)
        return 1
    for line, message in program.warnings:
        print(f"{args.input}:{line}: warning: {message}",
              file=sys.stderr)

    events = assign_actions(
        program.screens,
        [event for event, _b, _l in program.handlers])
    stem = Path(args.output).stem if args.output else src_path.stem
    text = generate(program, events, args.input, stem, args.width,
                    args.height, args.background.upper(),
                    not args.no_main, args.output,
                    demo_clicks=args.demo_clicks)
    if args.output:
        try:
            Path(args.output).write_text(text, encoding="utf-8")
        except OSError as exc:
            print(f"xui_compile: cannot write {args.output}: {exc}",
                  file=sys.stderr)
            return 2
        print(f"xui_compile: {args.input} -> {args.output} "
              f"({len(program.screens)} screen(s): "
              f"{', '.join(s.name for s in program.screens)}; "
              f"events: {', '.join(f'{e}={a}' for e, a in events) or 'none'})",
              file=sys.stderr)
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
