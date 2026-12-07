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
from .scene_page import CLUSTER_GAP   # the Scene page's spacing inside a cluster of tabs

TITLE = "Controls"
SUBTITLE = "Click a shortcut and press its replacement. Changes are saved across launches."
FEEDBACK_INFO = ("F7 is reserved for the game console and releases camera input. "
                 "Mouse 4 and Mouse 5 are the usual side buttons.")
SEARCH_PLACEHOLDER = "Find an action or shortcut"
EMPTY_TEXT = "No matching controls."
UNBOUND = "Unbound"
KEYCAP = "Kit.Keycap.TButton"
KEYCAP_EMPTY = "Kit.KeycapEmpty.TButton"
# Keycaps are 88 design px, with Figma's widest default label (Backspace, Inter Medium 63 px, [design reference])
# 12.5 px in from each side; a card whose widest label needs more gives all its keycaps that label + 24.
KEYCAP_WIDTH = 88
KEYCAP_PAD = 24
QUIET_WIDTHS = {"Clear": 30, "Reset": 33}
MOVEMENT = "Movement"
LOOK_ACTIONS = ("look_", "roll_")   # the Movement card's Look & Roll rows, listed under the Move rows
# Between the search field and Reset all shortcuts, design px.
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
TAB_PAD = 20            # design px of room each side of a tab's label
TAB_MIN_WIDTH = 90
SCENE_BUILDER_GROUP = "Object Transforms"
SCENE_STUDIO_GROUP = "Scene Studio"
SCENE_BUILDER_GROUPS = (SCENE_BUILDER_GROUP, SCENE_STUDIO_GROUP)
REFERENCE_GROUP = "Viewport & Timeline"
# Fixed gestures of the Scene viewport and the Anim timeline: shown, never rebound here.
REFERENCE_ROWS = (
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
# A reference tag: the keycap's plate with muted text, never focused and never a command.
REFERENCE_TAG = "Reference.Kit.Keycap.TButton"


def tab_of(action: str) -> str:
    """The Controls tab that lists ``action``'s shortcut."""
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
    """The "No matching controls." line on the backdrop, shown only while no shortcut matches.

    A band of its own, where the first shortcut card would start; the cards still shown
    (Camera Feel, Camera Movement) start 15 px below it.
    """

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
        self._keycaps = {}         # action -> (its card, its row cell): a card's keycaps share one width
        self._sections = []        # (the Move or the Look & Roll rows of Movement, their actions)
        page.bind("<Destroy>", self._destroyed, add="+")
        self.toolbar = toolbar = page.band()
        self.search = tk.StringVar(parent)
        self.search_field = toolbar.search(self.search, placeholder=SEARCH_PLACEHOLDER)
        self.search_entry = self.search_field.entry
        toolbar.push()
        self.reset_all_button = toolbar.button("Reset all shortcuts", commands.reset_all)
        # Comment #3 and UPDATE 13: the field fills the column up to Reset all, which ends on the column's edge.
        self.search_field.winfo_reqwidth = self._search_width
        feedback_line = page.band(height=16, top=10)
        self.feedback_text = feedback_line.text(textvariable=feedback, info=FEEDBACK_INFO)
        self.feedback_info = feedback_line.controls()[-1]
        self.empty_label = _EmptyState(page)
        self._tab = TAB_REPLAY
        self._build_tabs()
        # Scene Builder shortcuts always sit on their own cards, whatever group the caller gave them.
        self.records = tuple(
            (action, label,
             (group if group in SCENE_BUILDER_GROUPS
              else (SCENE_STUDIO_GROUP if action in SCENE_STUDIO_ACTIONS else SCENE_BUILDER_GROUP))
             if tab_of(action) == TAB_SCENE_BUILDER else group)
            for action, label, group in self.records)
        # Cards top to bottom (= Tab order): the Replay shortcut groups in the records' order, Movement
        # (comment #1: Look & Roll below the Move rows, one list), the Scene Builder cards, then
        # Camera Feel and Camera Movement (Replay's).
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
                # A search hides either list on its own; the rows stay 10 apart across both.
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
        self._filter()   # only the active tab's cards from the start

    # -- tabs ------------------------------------------------------------------------------------
    def _build_tabs(self) -> None:
        """``Replay | Scene Builder`` (the Scene page's segmented tabs), then the active tab's dim hint."""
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
        """``"replay"`` or ``"scene_builder"``."""
        return self._tab

    def select_tab(self, name: str) -> None:
        """Show ``name``'s cards (``"replay"`` or ``"scene_builder"``); a search still spans both tabs."""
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
        """Viewport & Timeline: per fixed gesture its label and a muted keycap-like tag (never rebound)."""
        page = self.page
        style = ttk.Style(page)
        muted = ui_theme.TOKENS["muted"]
        style.configure(REFERENCE_TAG, foreground=muted)
        style.map(REFERENCE_TAG, foreground=[("disabled", muted)])
        font = style.lookup(KEYCAP, "font") or (ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["body"])
        # One width for the card's tags, its widest text + the keycap padding, like the keycaps.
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
        # Its row cell: the kit sets a cell's width only when the row is built, and a card's
        # keycaps follow its widest label (_fit_keycaps).
        self._keycaps[action] = (card, next(cell for cell in row.core.cells if cell.obj is keycap))
        row.gap(10)
        row.clear_button = row.button("Clear", lambda name=action: commands.clear_binding(name), kind="quiet")
        row.gap(14)
        row.reset_button = row.button("Reset", lambda name=action: commands.reset_binding(name), kind="quiet")
        for button in (row.clear_button, row.reset_button):
            # At least the frame's (Inter) widths, so the keycaps line up with it under any face.
            width = QUIET_WIDTHS[button.cget("text")]
            if button.winfo_reqwidth() < px(self.page.scale, width):
                button.configure(width=width)
        self.rows[action] = row
        self.binding_buttons[action] = keycap

    def _keycap_style(self, action) -> str:
        return KEYCAP if self._bindings.get(action) is not None or action == self._listening else KEYCAP_EMPTY

    def _fit_keycaps(self) -> None:
        """Give every keycap of a card that card's widest label + 26, at least 88 (controls.md h3)."""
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
            card._changed()   # measure the card again at the next layout

    def refresh(self, bindings: Mapping[str, object]):
        self._bindings = dict(bindings)
        for action, button in self.binding_buttons.items():
            binding = bindings.get(action)
            button.configure(text=binding.label if binding else UNBOUND, style=self._keycap_style(action))
            self.rows[action].clear_button.configure(state="normal" if binding else "disabled")
        self._fit_keycaps()
        self._filter()

    def _filter(self, *_args):
        """No search: the active tab's cards. A search: the matches from the shortcut cards of both tabs."""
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
        # A search's results span both tabs: the tabs come back when it clears.
        self.tab_card.set_visible(not query)
        replay = bool(query) or tab == TAB_REPLAY
        self.feel_card.set_visible(replay)
        self.movement_card.set_visible(replay)
        self.empty_label.set_visible(bool(query) and not shown and not reference)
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
            # A new search starts with its first result in view (the page has laid the
            # filter out by now: its layout was queued first). Updating existing shortcut
            # labels keeps the user's scroll position.
            self._filter_to_top = False
            self.page.scroll_to(0)

    def set_listening(self, action):
        """Show ``action``'s keycap Listening while its Change-shortcut dialog is open (None: none).

        Listening is the kit keycap's 1 px accent edge, on and off with the boil clock
        (the ttk ``alternate`` state), steady with motion off; nothing pulses at rest.
        """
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
        """Clear the search, open ``action``'s tab, scroll its keycap into view and give it the keyboard."""
        self.search.set("")
        self.select_tab(tab_of(action))
        self.page.update_idletasks()
        keycap = self.binding_buttons[action]
        self.page.reveal(keycap)
        keycap.focus_set()
