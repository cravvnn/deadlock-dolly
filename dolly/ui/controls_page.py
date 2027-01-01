"""One searchable home for desktop and in-game control preferences (Figma [design reference], PLAN-5 3.4).

A kit page that scrolls as one, in one column like Replay's (USER-ADDITIONS UPDATE 13).
On the backdrop: the toolbar (the search field filling the column up to Reset all
shortcuts at its right end) and the feedback line, whose info bubble holds the F7 note.
Below them a small card holds the ``Replay | Scene Builder`` tabs (the Scene page's
segmented tabs) and a dim hint.

- **Replay**: the shortcut cards (Camera, Replay, Interface), Movement (its Move rows,
  then the Look & Roll rows under them: one list), Camera Feel and Camera Movement.
- **Scene Builder**: Object Transforms (the rebindable G / R / S and X / Y / Z rows)
  and Viewport & Timeline, read-only reference rows for the fixed mouse and key
  gestures of the Scene viewport and the Anim timeline.

Every binding row is its label, the keycap (a real ttk button that opens the
Change-shortcut dialog) and the quiet Clear / Reset canvas buttons. A search looks
through the shortcut cards of both tabs; clearing it returns to the active tab.
"""
from __future__ import annotations

from dataclasses import dataclass
from collections.abc import Callable, Mapping, Sequence
import math
import tkinter as tk
from tkinter import ttk

from .. import ui_theme
from ..editor_actions import SCENE_BUILDER_ACTIONS, SCENE_STUDIO_ACTIONS
from . import boil
from .camera_feel import FEEL_INFO, CameraFeel
from .kit_controls import boil_while
from .kit_page import KitPage
from .scale import px

CLUSTER_GAP = 6

TITLE = "Controls"
SUBTITLE = "Click a shortcut and press its replacement. Changes are saved across launches."
FEEDBACK_INFO = ("F7 is reserved for the game console and releases camera input. "
                 "Mouse 4 and Mouse 5 are the usual side buttons.")
SEARCH_PLACEHOLDER = "Find an action or shortcut"
EMPTY_TEXT = "No matching controls."
UNBOUND = "Unbound"
KEYCAP = "Kit.Keycap.TButton"
KEYCAP_EMPTY = "Kit.KeycapEmpty.TButton"
KEYCAP_WIDTH = 88
KEYCAP_PAD = 24
QUIET_WIDTHS = {"Clear": 30, "Reset": 33}
MOVEMENT = "Movement"
LOOK_ACTIONS = ("look_", "roll_")
TOOLBAR_GAP = 10

TAB_REPLAY = "replay"
TAB_SCENE_BUILDER = "scene_builder"
TAB_LABELS = {TAB_REPLAY: "Replay", TAB_SCENE_BUILDER: "Scene Builder"}
TAB_HINTS = {
    TAB_REPLAY: "Replay shortcuts also carry over into Scene Builder.",
    TAB_SCENE_BUILDER: "Active in the Scene viewport while an object is selected. Replay shortcuts still apply.",
}
TAB_STYLE = "Kit.Tab.TButton"
TAB_SELECTED_STYLE = "Kit.Tab.Selected.TButton"
TAB_HINT_GAP = 14
TAB_PAD = 20
TAB_MIN_WIDTH = 90
SCENE_BUILDER_GROUP = "Object Transforms"
SCENE_STUDIO_GROUP = "Scene Studio"
SCENE_BUILDER_GROUPS = (SCENE_BUILDER_GROUP, SCENE_STUDIO_GROUP)
REFERENCE_GROUP = "Viewport & Timeline"
REFERENCE_ROWS = (
    ("Hold-to-fly free cam", "Hold Right-click + WASD"),
    ("Jump to camera key 1-20", "1-0 / Shift + 1-0"),
    ("Orbit camera", "Middle-drag"),
    ("Pan camera", "Shift + Middle-drag"),
    ("Dolly / zoom camera", "Scroll wheel"),
    ("Fine / Fast / Snap transform", "Ctrl / Shift / Alt"),
    ("Confirm transform", "Left-click / Enter"),
    ("Cancel transform", "Right-click / Esc"),
    ("Play / pause Anim timeline", "Space"),
    ("Delete selected object or key", "Delete / Backspace"),
    ("Save shot / scene", "Ctrl + S"),
)
REFERENCE_TAG = "Reference.Kit.Keycap.TButton"

_KEYBOARD_ROWS: tuple[tuple[tuple[str, str, float], ...], ...] = (
    (("Esc", "Esc", 1.15), ("F1", "F1", 1.0), ("F2", "F2", 1.0), ("F3", "F3", 1.0),
     ("F4", "F4", 1.0), ("F5", "F5", 1.0), ("F6", "F6", 1.0), ("F7", "F7", 1.0),
     ("F8", "F8", 1.0), ("F9", "F9", 1.0), ("F10", "F10", 1.0), ("F11", "F11", 1.0),
     ("F12", "F12", 1.0)),
    (("1", "1", 1.0), ("2", "2", 1.0), ("3", "3", 1.0), ("4", "4", 1.0), ("5", "5", 1.0),
     ("6", "6", 1.0), ("7", "7", 1.0), ("8", "8", 1.0), ("9", "9", 1.0), ("0", "0", 1.0),
     ("-", "-", 1.0), ("=", "=", 1.0), ("Bksp", "Backspace", 1.4)),
    (("Tab", "Tab", 1.3), ("Q", "Q", 1.0), ("W", "W", 1.0), ("E", "E", 1.0), ("R", "R", 1.0),
     ("T", "T", 1.0), ("Y", "Y", 1.0), ("U", "U", 1.0), ("I", "I", 1.0), ("O", "O", 1.0),
     ("P", "P", 1.0), ("[", "[", 1.0), ("]", "]", 1.1)),
    (("A", "A", 1.0), ("S", "S", 1.0), ("D", "D", 1.0), ("F", "F", 1.0), ("G", "G", 1.0),
     ("H", "H", 1.0), ("J", "J", 1.0), ("K", "K", 1.0), ("L", "L", 1.0), (";", ";", 1.0),
     ("'", "'", 1.0), ("Enter", "Enter", 2.4)),
    (("Shift", "Shift", 1.8), ("Z", "Z", 1.0), ("X", "X", 1.0), ("C", "C", 1.0), ("V", "V", 1.0),
     ("B", "B", 1.0), ("N", "N", 1.0), ("M", "M", 1.0), (",", ",", 1.0), (".", ".", 1.0),
     ("/", "/", 1.0), ("Del", "Delete", 1.6)),
    (("Ctrl", "Ctrl", 1.4), ("Alt", "Alt", 1.4), ("Space", "Space", 4.6),
     ("Left", "Left", 1.25), ("Down", "Down", 1.25), ("Up", "Up", 1.25), ("Right", "Right", 1.25)),
)


def _binding_chord_key(binding) -> tuple[object, ...] | None:
    if binding is None:
        return None
    label = str(getattr(binding, "label", "") or "").strip()
    if not label or label == UNBOUND:
        return None
    vk = getattr(binding, "vk", None)
    mods = getattr(binding, "modifiers", None)
    if vk is not None:
        return ("vk", int(vk), int(mods or 0))
    return ("label", label.casefold())


def _base_key_token(label: str) -> str:
    parts = [part.strip() for part in str(label or "").split("+") if part.strip()]
    return parts[-1].casefold() if parts else ""


def find_binding_conflicts(records: Sequence[tuple[str, str, str]],
                           bindings: Mapping[str, object]) -> list[dict[str, object]]:
    """Return same-scope duplicate shortcut bindings sorted deterministically."""
    buckets: dict[tuple[str, tuple[object, ...]], list[tuple[str, str, str]]] = {}
    for action, label, _group in records:
        binding = bindings.get(action)
        chord = _binding_chord_key(binding)
        if chord is None:
            continue
        scope = tab_of(action)
        key_text = str(getattr(binding, "label", "") or "").strip()
        buckets.setdefault((scope, chord), []).append((action, label, key_text))
    conflicts: list[dict[str, object]] = []
    for (scope, _chord), entries in buckets.items():
        if len(entries) < 2:
            continue
        conflicts.append({
            "tab": scope,
            "key": entries[0][2],
            "actions": [item[0] for item in entries],
            "labels": [item[1] for item in entries],
        })
    conflicts.sort(key=lambda item: (str(item["tab"]), str(item["key"]).casefold()))
    return conflicts


def tab_of(action: str) -> str:
    return TAB_SCENE_BUILDER if action in SCENE_BUILDER_ACTIONS else TAB_REPLAY


@dataclass(frozen=True)
class ControlsActions:
    change_binding: Callable[[str], object]
    clear_binding: Callable[[str], object]
    reset_binding: Callable[[str], object]
    reset_all: Callable[[], object]
    save_movement: Callable[[], object]
    save_sensitivity: Callable[[], object]


class _EmptyState:

    def __init__(self, page):
        self.band = page.band(height=16, top=15)
        self.label = self.band.label(EMPTY_TEXT)
        self.band.set_visible(False)

    @property
    def visible(self) -> bool:
        return self.band.visible

    def set_visible(self, visible: bool) -> None:
        self.band.set_visible(visible)

    def winfo_manager(self) -> str:
        return "canvas" if self.band.visible else ""

    def cget(self, option):
        return self.label.cget(option)


class ControlsPage:
    def __init__(self, parent, records: Sequence[tuple[str, str, str]], commands: ControlsActions,
                 *, movement_speed, mouse_sensitivity, feedback):
        self.page = page = KitPage(parent)
        page.pack(fill="both", expand=True)
        self.records = tuple(records)
        self.commands = commands
        self.rows, self.binding_buttons = {}, {}
        self._bindings = {}
        self._filter_after = None
        self._filter_query = None
        self._filter_to_top = False
        self._listening = None
        self._stop_pulse = None
        self._keycaps = {}
        self._sections = []
        self._conflicts = []
        self._keyboard_open = False
        self._keyboard_hits = []
        page.bind("<Destroy>", self._destroyed, add="+")
        self.toolbar = toolbar = page.band()
        self.search = tk.StringVar(parent)
        self.search_field = toolbar.search(self.search, placeholder=SEARCH_PLACEHOLDER)
        self.search_entry = self.search_field.entry
        toolbar.push()
        self.reset_all_button = toolbar.button("Reset all shortcuts", commands.reset_all)
        self.search_field.winfo_reqwidth = self._search_width
        feedback_line = page.band(height=16, top=10)
        self.feedback_text = feedback_line.text(textvariable=feedback, info=FEEDBACK_INFO)
        self.feedback_info = feedback_line.controls()[-1]
        self.empty_label = _EmptyState(page)
        self._tab = TAB_REPLAY
        self._build_conflict_banner()
        self._build_tabs()
        self._build_keyboard_map()
        self.records = tuple(
            (action, label,
             (group if group in SCENE_BUILDER_GROUPS
              else (SCENE_STUDIO_GROUP if action in SCENE_STUDIO_ACTIONS else SCENE_BUILDER_GROUP))
             if tab_of(action) == TAB_SCENE_BUILDER else group)
            for action, label, group in self.records)
        names = list(dict.fromkeys(group for _action, _label, group in self.records))
        grouped = {name: [record for record in self.records if record[2] == name] for name in names}
        self.groups = dict.fromkeys(names)
        self.group_tabs = {name: tab_of(grouped[name][0][0]) for name in names}
        for name in names:
            if name != MOVEMENT and self.group_tabs[name] == TAB_REPLAY:
                card = self.groups[name] = page.add_card(name)
                for record in grouped[name]:
                    self._binding_row(card, card, record)
        if MOVEMENT in self.groups:
            card = self.groups[MOVEMENT] = page.add_card(MOVEMENT)
            look = [record for record in grouped[MOVEMENT] if record[0].startswith(LOOK_ACTIONS)]
            move = [record for record in grouped[MOVEMENT] if record not in look]
            for records in (move, look):
                section = card.section()
                for record in records:
                    self._binding_row(section, card, record)
                self._sections.append((section, tuple(action for action, _label, _group in records)))
                section.set_visible(bool(records))
        for name in names:
            if self.group_tabs[name] == TAB_SCENE_BUILDER:
                card = self.groups[name] = page.add_card(name)
                for record in grouped[name]:
                    self._binding_row(card, card, record)
        self._build_reference()
        feel = self.feel_card = page.add_card("Camera Feel", info=FEEL_INFO)
        self.camera_feel = CameraFeel(page, mouse_sensitivity, commands.save_sensitivity, card=feel)
        motion = self.movement_card = page.add_card("Camera Movement")
        row = motion.row()
        row.label("Move speed", width=105)
        row.gap(10)
        self.movement_speed_entry = row.widget(ttk.Entry(row.host, textvariable=movement_speed, style="Kit.TEntry"),
                                               width="fill")
        self.save_movement_button = motion.row().button("Save movement settings", commands.save_movement)
        self.search.trace_add("write", self._filter)
        page.watch_focus()
        # The search field sits on no card, so the page's focus script cannot find it to
        # scroll it into view (a Tab that wraps around to it): it reveals the toolbar instead.
        self.search_entry.configure(takefocus=page.register(self._search_takes_focus))
        self._filter()

    def _build_conflict_banner(self) -> None:
        page = self.page
        self.conflict_card = page.add_card("Shortcut Conflicts")
        self.conflict_summary = tk.StringVar(page, "")
        self.conflict_text = self.conflict_card.text(textvariable=self.conflict_summary)
        row = self.conflict_card.row()
        self.conflict_filter_button = row.button("Filter first conflict", self._filter_first_conflict)
        self.conflict_card.set_visible(False)

    def _filter_first_conflict(self) -> None:
        if not self._conflicts:
            return
        self.search.set(str(self._conflicts[0]["key"]))

    def _build_keyboard_map(self) -> None:
        page = self.page
        self.keyboard_card = page.add_card(None)
        header = self.keyboard_card.row(height=28)
        self.keyboard_toggle_text = tk.StringVar(page, "Show keyboard map")
        self.keyboard_toggle_button = header.button("Show keyboard map", self.toggle_keyboard_map)
        header.gap(10)
        self.keyboard_hint = tk.StringVar(
            page, "Inspect bound and conflicting keys; click any key to filter.")
        header.label(textvariable=self.keyboard_hint, tone="dim", wrap=True)
        self.keyboard_section = self.keyboard_card.section()
        canvas_row = self.keyboard_section.row(height=196)
        self.keyboard_canvas = canvas_row.widget(
            tk.Canvas(
                canvas_row.host,
                height=px(page.scale, 192),
                highlightthickness=0,
                bd=0,
                bg=ui_theme.TOKENS["panel"],
                cursor="hand2",
            ),
            width="fill",
        )
        self.keyboard_canvas.bind("<Configure>", lambda _e: self._draw_keyboard_map(), add="+")
        self.keyboard_canvas.bind("<Button-1>", self._on_keyboard_click, add="+")
        self.keyboard_canvas.bind("<Motion>", self._on_keyboard_motion, add="+")
        self.keyboard_section.set_visible(False)

    def toggle_keyboard_map(self, visible: bool | None = None) -> None:
        want = (not self._keyboard_open) if visible is None else bool(visible)
        self._keyboard_open = want
        self.keyboard_toggle_text.set("Hide keyboard map" if want else "Show keyboard map")
        try:
            self.keyboard_toggle_button.configure(text="Hide keyboard map" if want else "Show keyboard map")
        except tk.TclError:
            pass
        self.keyboard_section.set_visible(want)
        if want:
            self._draw_keyboard_map()

    def _keyboard_action_map(self) -> tuple[dict[str, list[str]], set[str]]:
        bound: dict[str, list[str]] = {}
        conflicted: set[str] = set()
        for conflict in self._conflicts:
            base = _base_key_token(str(conflict["key"]))
            if base:
                conflicted.add(base)
        for action, label, _group in self.records:
            binding = self._bindings.get(action)
            if binding is None:
                continue
            key_text = str(getattr(binding, "label", "") or "").strip()
            base = _base_key_token(key_text)
            if base:
                bound.setdefault(base, []).append(f"{label} ({key_text})")
        return bound, conflicted

    def _draw_keyboard_map(self) -> None:
        if not self._keyboard_open:
            return
        canvas = self.keyboard_canvas
        try:
            if not canvas.winfo_exists():
                return
        except tk.TclError:
            return
        width = max(int(canvas.winfo_width()), px(self.page.scale, 560))
        height = max(int(canvas.winfo_height()), px(self.page.scale, 186))
        canvas.delete("all")
        self._keyboard_hits = []
        bound, conflicted = self._keyboard_action_map()
        active_query = self.search.get().strip().casefold()
        pad = max(4, px(self.page.scale, 6))
        gap = max(3, px(self.page.scale, 4))
        row_count = len(_KEYBOARD_ROWS)
        row_h = max(18, (height - 2 * pad - gap * (row_count - 1)) // row_count)
        font_sz = max(8, int(round(9 * self.page.scale)))
        font = (ui_theme.FONT_FAMILY, font_sz)
        bg_idle = ui_theme.TOKENS["panel_alt"]
        bg_bound = ui_theme.TOKENS["selected"]
        bg_conflict = ui_theme.TOKENS["danger"]
        border_idle = ui_theme.TOKENS["edge"]
        border_accent = ui_theme.TOKENS["accent"]
        fg_main = ui_theme.TOKENS["text"]
        fg_muted = ui_theme.TOKENS["muted"]

        for r_idx, row_keys in enumerate(_KEYBOARD_ROWS):
            y0 = pad + r_idx * (row_h + gap)
            y1 = y0 + row_h
            total_units = sum(w for _disp, _tok, w in row_keys)
            avail = max(120, width - 2 * pad - gap * (len(row_keys) - 1))
            unit_w = avail / total_units
            x = float(pad)
            for disp, token, weight in row_keys:
                w = unit_w * weight
                x0, x1 = int(round(x)), int(round(x + w))
                tok_low = token.casefold()
                actions = bound.get(tok_low, [])
                is_conflict = tok_low in conflicted
                is_selected = bool(active_query) and active_query == tok_low
                fill = bg_conflict if is_conflict else (bg_bound if actions else bg_idle)
                outline = border_accent if is_selected else (bg_conflict if is_conflict else (border_accent if actions else border_idle))
                outline_w = 2 if (is_selected or is_conflict) else 1
                fg = fg_main if (actions or is_conflict or is_selected) else fg_muted
                canvas.create_rectangle(x0, y0, x1, y1, fill=fill, outline=outline, width=outline_w)
                canvas.create_text((x0 + x1) // 2, (y0 + y1) // 2, text=disp, fill=fg, font=font)
                self._keyboard_hits.append((x0, y0, x1, y1, token, actions))
                x += w + gap

    def _on_keyboard_click(self, event) -> None:
        for x0, y0, x1, y1, token, _actions in self._keyboard_hits:
            if x0 <= event.x <= x1 and y0 <= event.y <= y1:
                current = self.search.get().strip()
                self.search.set("" if current.casefold() == token.casefold() else token)
                self._draw_keyboard_map()
                return

    def _on_keyboard_motion(self, event) -> None:
        for x0, y0, x1, y1, token, actions in self._keyboard_hits:
            if x0 <= event.x <= x1 and y0 <= event.y <= y1:
                if actions:
                    self.keyboard_hint.set(f"{token}: {', '.join(actions[:3])}")
                else:
                    self.keyboard_hint.set(f"{token}: unbound (click to search).")
                return

    def _build_tabs(self) -> None:
        page = self.page
        self.tab_card = page.add_card(None)
        row = self.tab_row = self.tab_card.row(height=30)
        font = ttk.Style(page).lookup(TAB_STYLE, "font") or (ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["body"])
        self.tab_buttons = {}
        for index, (name, text) in enumerate(TAB_LABELS.items()):
            if index:
                row.gap(CLUSTER_GAP)
            width = math.ceil(int(page.tk.call("font", "measure", font, text)) / page.scale) + 2 * TAB_PAD
            self.tab_buttons[name] = row.widget(
                ttk.Button(row.host, text=text, style=TAB_SELECTED_STYLE if name == self._tab else TAB_STYLE,
                           command=lambda tab=name: self.select_tab(tab)), width=max(TAB_MIN_WIDTH, width))
        row.gap(TAB_HINT_GAP)
        self.tab_hint = tk.StringVar(page, TAB_HINTS[self._tab])
        self.tab_hint_label = row.label(textvariable=self.tab_hint, tone="dim", wrap=True)

    @property
    def active_tab(self) -> str:
        return self._tab

    def select_tab(self, name: str) -> None:
        if name not in TAB_LABELS:
            raise ValueError(f"Unknown Controls tab: {name!r}")
        if name != self._tab:
            self._tab = name
            self._filter_to_top = True
        for tab, button in self.tab_buttons.items():
            try:
                button.configure(style=TAB_SELECTED_STYLE if tab == name else TAB_STYLE)
            except tk.TclError:
                pass
        self.tab_hint.set(TAB_HINTS[name])
        self._filter()

    def _build_reference(self) -> None:
        page = self.page
        style = ttk.Style(page)
        muted = ui_theme.TOKENS["muted"]
        style.configure(REFERENCE_TAG, foreground=muted)
        style.map(REFERENCE_TAG, foreground=[("disabled", muted)])
        font = style.lookup(KEYCAP, "font") or (ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["body"])
        widest = max(int(page.tk.call("font", "measure", font, keys)) for _label, keys in REFERENCE_ROWS)
        width = max(KEYCAP_WIDTH, math.ceil(widest / page.scale) + KEYCAP_PAD)
        card = self.reference_card = page.add_card(REFERENCE_GROUP)
        self.reference_rows, self.reference_tags = {}, {}
        for label, keys in REFERENCE_ROWS:
            row = card.row()
            row.label(label, wrap=True)
            row.gap(10)
            self.reference_tags[label] = row.widget(
                ttk.Button(row.host, text=keys, style=REFERENCE_TAG, takefocus=0, cursor="arrow"), width=width)
            self.reference_rows[label] = row

    def _search_width(self) -> int:
        page = self.page
        column = page.main_width or px(page.scale, 613)
        return max(px(page.scale, 160), column - px(page.scale, TOOLBAR_GAP) - self.reset_all_button.winfo_reqwidth())

    def _search_takes_focus(self, _path):
        try:
            if not self.page.winfo_viewable() or self.search_entry.instate(["disabled"]):
                return 0
        except tk.TclError:
            return 0
        self.page.reveal(self.toolbar)
        return 1

    def _binding_row(self, owner, card, record):
        """Label (wraps) · 10 · keycap · 10 · Clear · 14 · Reset (quiet canvas buttons, one focus group)."""
        action, label, _group = record
        commands = self.commands
        row = owner.row()
        row.label(label, wrap=True)
        row.gap(10)
        keycap = row.widget(ttk.Button(row.host, text=UNBOUND, style=KEYCAP_EMPTY,
                                       command=lambda name=action: commands.change_binding(name)),
                            width=KEYCAP_WIDTH)
        self._keycaps[action] = (card, next(cell for cell in row.core.cells if cell.obj is keycap))
        row.gap(10)
        row.clear_button = row.button("Clear", lambda name=action: commands.clear_binding(name), kind="quiet")
        row.gap(14)
        row.reset_button = row.button("Reset", lambda name=action: commands.reset_binding(name), kind="quiet")
        for button in (row.clear_button, row.reset_button):
            width = QUIET_WIDTHS[button.cget("text")]
            if button.winfo_reqwidth() < px(self.page.scale, width):
                button.configure(width=width)
        self.rows[action] = row
        self.binding_buttons[action] = keycap

    def _keycap_style(self, action) -> str:
        return KEYCAP if self._bindings.get(action) is not None or action == self._listening else KEYCAP_EMPTY

    def _fit_keycaps(self) -> None:
        page = self.page
        font = ttk.Style(page).lookup(KEYCAP, "font") or (ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["body"])
        widest = {}
        for action, (card, _cell) in self._keycaps.items():
            text = str(self.binding_buttons[action].cget("text"))
            widest[card] = max(widest.get(card, 0), int(page.tk.call("font", "measure", font, text)))
        changed = set()
        for action, (card, cell) in self._keycaps.items():
            width = max(KEYCAP_WIDTH, math.ceil(widest[card] / page.scale) + KEYCAP_PAD)
            if cell.width != width:
                cell.width = width
                changed.add(card)
        for card in changed:
            card._changed()

    def refresh(self, bindings: Mapping[str, object]):
        self._bindings = dict(bindings)
        for action, button in self.binding_buttons.items():
            binding = bindings.get(action)
            button.configure(text=binding.label if binding else UNBOUND, style=self._keycap_style(action))
            self.rows[action].clear_button.configure(state="normal" if binding else "disabled")
        self._conflicts = find_binding_conflicts(self.records, self._bindings)
        if self._conflicts:
            parts = [f"{item['key']} ({', '.join(item['labels'])})" for item in self._conflicts[:3]]
            extra = f" +{len(self._conflicts) - 3} more" if len(self._conflicts) > 3 else ""
            noun = "conflict" if len(self._conflicts) == 1 else "conflicts"
            self.conflict_summary.set(f"{len(self._conflicts)} shortcut {noun}: {'; '.join(parts)}{extra}.")
            self.conflict_card.set_visible(True)
        else:
            self.conflict_summary.set("")
            self.conflict_card.set_visible(False)
        self._fit_keycaps()
        self._filter()
        self._draw_keyboard_map()

    def _filter(self, *_args):
        query = self.search.get().strip().casefold()
        if query != self._filter_query:
            self._filter_query = query
            self._filter_to_top = True
        tab = self._tab
        shown = set()
        for action, label, group in self.records:
            binding = self._bindings.get(action)
            text = " ".join((label, group, binding.label if binding else UNBOUND)).casefold()
            matches = query in text if query else self.group_tabs[group] == tab
            self.rows[action].set_visible(matches)
            if matches:
                shown.add(group)
        reference = False
        for label, keys in REFERENCE_ROWS:
            matches = query in f"{label} {REFERENCE_GROUP} {keys}".casefold() if query else tab == TAB_SCENE_BUILDER
            self.reference_rows[label].set_visible(matches)
            reference = reference or matches
        for group, card in self.groups.items():
            card.set_visible(group in shown)
        self.reference_card.set_visible(reference)
        for section, actions in self._sections:
            section.set_visible(any(self.rows[action].visible for action in actions))
        self.tab_card.set_visible(not query)
        replay = bool(query) or tab == TAB_REPLAY
        self.feel_card.set_visible(replay)
        self.movement_card.set_visible(replay)
        self.empty_label.set_visible(bool(query) and not shown and not reference)
        self._draw_keyboard_map()
        if self._filter_after is None:
            self._filter_after = self.page.after_idle(self._refresh_filter_geometry)

    def _refresh_filter_geometry(self):
        self._filter_after = None
        try:
            if not self.page.winfo_exists():
                return
        except tk.TclError:
            return
        if self._filter_to_top:
            self._filter_to_top = False
            self.page.scroll_to(0)

    def set_listening(self, action):
        if action == self._listening:
            return
        previous, self._listening = self._listening, None
        if self._stop_pulse is not None:
            self._stop_pulse()
            self._stop_pulse = None
        if previous in self.binding_buttons:
            keycap = self.binding_buttons[previous]
            keycap.state(["!alternate"])
            keycap.configure(style=self._keycap_style(previous))
        keycap = self.binding_buttons.get(action)
        if keycap is None:
            return
        self._listening = action
        keycap.configure(style=KEYCAP)
        keycap.state(["alternate"])
        if boil.motion_enabled():
            self._stop_pulse = boil_while(keycap, lambda: keycap.state(
                ["!alternate"] if keycap.instate(["alternate"]) else ["alternate"]))

    def _destroyed(self, event):
        if event.widget is not self.page:
            return
        if self._filter_after is not None:
            self.page.after_cancel(self._filter_after)
            self._filter_after = None
        if self._stop_pulse is not None:
            self._stop_pulse()
            self._stop_pulse = None

    def reveal_action(self, action):
        self.search.set("")
        self.select_tab(tab_of(action))
        self.page.update_idletasks()
        keycap = self.binding_buttons[action]
        self.page.reveal(keycap)
        keycap.focus_set()
