"""Library page view: explicit variables/actions, with locally owned widgets.

The Replay screen (Figma [design reference]; its starting state [design reference] is drawn by the
shell). Three cards sit on a :class:`StagePage` over the window's backdrop.
Shot files (New, Open, Save, Save as, Rename) stay in the File menu until the
design gives them a place; Stop / restore and Cancel startup are footer
stickers. The START and CANCEL stickers and the startup progress line are
drawn by the shell from the proxies this page exports. Browse and Refresh are
canvas-drawn kit buttons, like the card buttons of the other five pages.

The page never scrolls (USER-ADDITIONS UPDATE 17.5): in a window shorter than the
design the Replay Library table shows fewer of its rows (at least one) and scrolls
inside itself, so the three cards always end Replay's gap above the footer links.

A ``Replay | Stage`` switch sits at the right of the Launch Setup title. Replay shows
the cards above; Stage keeps Launch Setup and swaps Selected Replay and Replay Library
for one Stage Map card (a live map, no replay). The switch is placed over the card's
title line, so it adds no height and neither mode moves Launch Setup.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
import math
from pathlib import Path
import tkinter as tk
from tkinter import ttk

from .. import ui_theme
from ..replays import DEFAULT_REPLAY_SORT, REPLAY_SORTS
from . import art
from .action_proxy import ActionProxy, ProgressProxy
from .kit_controls import KitButton
from .scale import hairline, px
from .stage_page import TREE_CELL_INSET, InfoIcon, StagePage, bleed_left, form_row

TITLE = "Replay & Shots"
STAGE_TITLE = "Stage & Shots"
SUBTITLE = "Choose a replay, open it in Dolly, then frame your cameras inside Deadlock."
LAUNCH_INFO = "Choose your Deadlock executable and the camera driver Dolly uses in game."
SELECTED_INFO = ("Open in the paused in-game camera editor. "
                 "F8 panel - Frame cameras, edit the lens, and record inside Deadlock.")
LIBRARY_INFO = "Replays found in your replay folder. Double-click one to use it."
CAPTURE_INFO = "In-game camera capture follows this switch; set the shortcut in Controls."
STAGE_SUBTITLE = "Choose a live map, open it in Dolly, then stage and frame your shots inside Deadlock."
STAGE_INFO = ("Open a live map with no replay. Place characters and props, "
              "author a camera path and record inside Deadlock.")
STAGE_DRIVER_NOTE = "Stage mode needs the Native camera driver."
SKIP_MODS_LABEL = "Skip game mods (vanilla assets)"
REPLAY_CONTROLS_INFO = ("Live replay controls: loop region, tick stepping, and hiding "
                        "troopers, neutrals or soul orbs. Uses Dolly's replay stream in "
                        "Native mode and falls back automatically on unsupported builds.")
SKIP_MODS_INFO = ("Launch Deadlock with stock assets only, ignoring installed mods and addons. "
                  "Helpful when a map or skin mod crashes replay loading.")
CLASSIC_MAP_LABEL = "Classic map (no snow)"
CLASSIC_MAP_INFO = ("Removes Deadlock's seasonal snow and restores the dusk skybox (0 MB). "
                    "Full map also downloads the pre-winter Midtown and Hideout maps (~1.5 GB), "
                    "cached in Dolly and leaving your Deadlock install untouched.")
# (id, switch label, START sticker title)
MODES = (("replay", "Replay", "Open replay in Dolly"), ("stage", "Stage", "Open stage in Dolly"))
# The live maps verified on the current game build: (id, label, description).
STAGE_MAPS = (("dl_hideout", "Hideout", "Live Hideout - opens right after startup"),
              ("dl_midtown", "Midtown", "Live Midtown street map - ~4 s load, NPCs off"))
NATIVE_DRIVER = "Native (experimental)"
MODE_BUTTON_WIDTH = 64   # design px per switch segment
DRIVERS = ("Native (experimental)", "Console (legacy)")
# The Replay Library table's rows: the design's three, never fewer than one when the
# window is short (the page gives it whatever room is left; UPDATE 17.5).
TABLE_ROWS = 3
TABLE_MIN_ROWS = 1


@dataclass(frozen=True)
class LibraryState:
    camera_driver: tk.Variable
    demo_path: tk.Variable
    game_path: tk.Variable
    hotkey_enabled: tk.Variable
    hotkey_label: tk.Variable
    path_summary: tk.Variable
    project_text: tk.Variable
    replay_search: tk.Variable
    replay_sort: tk.Variable
    startup_progress: tk.Variable
    # "replay" or "stage", and the Stage map id; the page makes its own when absent.
    session_mode: tk.Variable | None = None
    stage_map: tk.Variable | None = None
    # "Skip game mods (vanilla assets)"; the page makes its own when absent.
    skip_game_mods: tk.Variable | None = None
    # Temporary seasonal winter snow bypass + optional pre-winter map mount.
    classic_map_no_snow: tk.Variable | None = None


@dataclass(frozen=True)
class LibraryActions:
    browse_demo: Callable[..., object]
    browse_game: Callable[..., object]
    cancel_startup: Callable[..., object]
    filter_replays: Callable[..., object]
    refresh_replays: Callable[..., object]
    repair_replay: Callable[..., object]
    select_replay: Callable[..., object]
    start_editing_session: Callable[..., object]
    toggle_capture_hotkey: Callable[..., object]
    tree: Callable[..., object]
    use_selected_replay: Callable[..., object]
    new: Callable[..., object]
    open: Callable[..., object]
    rename: Callable[..., object]
    save: Callable[..., object]
    stop_session: Callable[..., object]
    save_as: Callable[..., object]
    save_skip_game_mods: Callable[..., object] | None = None
    save_classic_map_no_snow: Callable[..., object] | None = None
    open_seasonal_map_dialog: Callable[..., object] | None = None
    open_fast_replay_panel: Callable[..., object] | None = None
    # B-12: open one of the selected replay's recent shots (path) from its strip.
    open_recent_shot: Callable[..., object] | None = None
    fetch_match_replay: Callable[..., object] | None = None


class LibraryPage:
    def __init__(self, parent, state: LibraryState, commands: LibraryActions):
        page = StagePage(parent)
        page.pack(fill="both", expand=True)
        self.library_page = page
        self.state = state
        s = page.scale
        gap = px(s, 10)
        button_width = _button_width(page, s)
        # The shell draws these: START and CANCEL stickers, the footer progress line.
        self.play_replay_button = ActionProxy("Open replay in Dolly", commands.start_editing_session,
                                              label="START")
        self.cancel_startup_button = ActionProxy("Cancel startup", commands.cancel_startup,
                                                 label="CANCEL", state="disabled")
        self.startup_bar = ProgressProxy()

        launch = self.launch_card = page.add_card("Launch Setup", info=LAUNCH_INFO)
        row, _ = form_row(launch.body, "Deadlock Executable")
        self.game_entry = ttk.Entry(row, textvariable=state.game_path, style="Stage.Card.TEntry")
        self.game_entry.grid(row=0, column=1, sticky="ew", padx=(gap, 0))
        self.game_path_cover = _elide_at_rest(self.game_entry, state.game_path)
        KitButton(row, text="Browse", command=commands.browse_game, width=button_width).grid(
            row=0, column=2, padx=(gap, 0))
        row, _ = form_row(launch.body, "Camera driver", pady=(gap, 0))
        self._driver_row = row
        self.home_camera_driver_combo = ttk.Combobox(row, textvariable=state.camera_driver, values=DRIVERS,
                                                     state="readonly", style="Stage.Card.TCombobox")
        self.home_camera_driver_combo.grid(row=0, column=1, sticky="ew", padx=(gap, 0))
        # Vanilla assets: on Launch Setup (beside the driver, so the card keeps
        # its height), where Replay and Stage both reach it.
        self.skip_game_mods = (state.skip_game_mods if state.skip_game_mods is not None
                               else tk.BooleanVar(page, value=False))
        skip = ttk.Frame(row, style="Card.TFrame")
        skip.grid(row=0, column=2, sticky="e", padx=(px(s, 16), 0))
        self.skip_game_mods_toggle = ttk.Checkbutton(
            skip, text=SKIP_MODS_LABEL, variable=self.skip_game_mods,
            command=commands.save_skip_game_mods or (lambda: None))
        self.skip_game_mods_toggle.grid(row=0, column=0)
        InfoIcon(skip, SKIP_MODS_INFO, page=page).grid(row=0, column=1, padx=(px(s, 5), 0))
        # Stage mode with the Console driver: a quiet line under the driver row.
        self.stage_driver_note = ttk.Label(launch.body, text=STAGE_DRIVER_NOTE, style="Stage.CardMuted.TLabel")
        self._note_pady = (px(s, 10), 0)
        self.session_mode = state.session_mode if state.session_mode is not None else tk.StringVar(page)
        self.stage_map = state.stage_map if state.stage_map is not None else tk.StringVar(page)
        self.mode_switch = ModeSwitch(launch, self.session_mode)
        # Temporary seasonal snow / pre-winter map toggle: placed on the Launch Setup
        # title bar left of Replay | Stage so it adds zero vertical height and keeps
        # Camera driver full width at both 1200x810 and 1200x700.
        self.classic_map_no_snow = (state.classic_map_no_snow if state.classic_map_no_snow is not None
                                    else tk.BooleanVar(page, value=False))
        self.seasonal_map_status = tk.StringVar(page)
        self._season_header = tk.Frame(
            launch.holder, background=ui_theme.TOKENS["panel"],
            borderwidth=0, highlightthickness=0, takefocus=0)
        self._season_header.place(
            in_=launch.frame, relx=1, x=-px(s, 2 * MODE_BUTTON_WIDTH + 4 + 14),
            y=px(s, 18) // 2, anchor="e")
        self._season_header.lift()
        self.seasonal_map_button = _CompactCardAction(
            self._season_header, text="Full map",
            command=commands.open_seasonal_map_dialog or (lambda: None), scale=s)
        self.seasonal_map_button.grid(row=0, column=0, sticky="e", padx=(0, px(s, 8)))
        self.classic_map_no_snow_toggle = ttk.Checkbutton(
            self._season_header, text=CLASSIC_MAP_LABEL, variable=self.classic_map_no_snow,
            style="Card.TCheckbutton",
            command=commands.save_classic_map_no_snow or (lambda: None))
        self.classic_map_no_snow_toggle.grid(row=0, column=1)
        InfoIcon(self._season_header, CLASSIC_MAP_INFO, page=page).grid(row=0, column=2, padx=(px(s, 5), 0))
        self._seasonal_cache_ready = False
        self._seasonal_controls_enabled = True

        selected = self.selected_card = page.add_card("Selected Replay", info=SELECTED_INFO)
        row, _ = form_row(selected.body, "Replay File")
        self.selected_replay_text = tk.StringVar(page)
        ttk.Label(row, textvariable=self.selected_replay_text, style="Chip.Card.TLabel").grid(
            row=0, column=1, sticky="w", padx=(gap, 0))
        self.repair_replay_button = KitButton(row, text="Repair...", command=commands.repair_replay, width=75)
        self.repair_replay_button.grid(row=0, column=2, sticky="e", padx=(gap, 0))
        self.fast_replay_controls = KitButton(
            row, text="Replay Controls", command=commands.open_fast_replay_panel or (lambda: None), width=112)
        self.fast_replay_controls.grid(row=0, column=3, sticky="e", padx=(gap, 0))
        InfoIcon(row, REPLAY_CONTROLS_INFO, page=page).grid(row=0, column=4, sticky="e", padx=(px(s, 5), 0))
        def update_name(*_):
            self.selected_replay_text.set(Path(state.demo_path.get()).name if state.demo_path.get() else "Choose a replay")
        state.demo_path.trace_add("write", update_name)
        update_name()
        self.library_capture_toggle = _capture_row(page, selected.body, state, commands)

        # The table's last row keeps 10 px under its text, so the card closes 10 px
        # below the table (20 px below the text, as in the design).
        library = self.library_card = page.add_card("Replay Library", info=LIBRARY_INFO, bottom=10)
        # Inline Match-ID replay fetcher (Option B): placed on the Replay Library
        # title bar (same zero-vertical-height pattern as Launch Setup's header)
        # so users can paste a Match ID and fetch directly on Replay Home without
        # triggering page scroll at compact 1200x758 heights.
        self._match_fetch_header = tk.Frame(
            library.holder, background=ui_theme.TOKENS["panel"],
            borderwidth=0, highlightthickness=0, takefocus=0)
        self._match_fetch_header.place(
            in_=library.frame, relx=1, x=-px(s, 20), y=px(s, 28), anchor="e")
        self._match_fetch_header.lift()
        self.match_id_var = tk.StringVar(page)
        self.match_id_entry = ttk.Entry(
            self._match_fetch_header, textvariable=self.match_id_var,
            width=18, style="Stage.Card.TEntry")
        self.match_id_entry.grid(row=0, column=0, padx=(0, px(s, 6)))
        self.fetch_match_button = ttk.Button(
            self._match_fetch_header, text="Fetch", style="Primary.TButton",
            command=lambda: (commands.fetch_match_replay or (lambda *_: None))(self.match_id_var.get()))
        self.fetch_match_button.grid(row=0, column=1)
        self.match_id_entry.bind(
            "<Return>",
            lambda _e: (commands.fetch_match_replay or (lambda *_: None))(self.match_id_var.get()),
        )
        self.match_fetch_status_var = tk.StringVar(page)
        self.match_fetch_status_label = ttk.Label(
            library.body, textvariable=self.match_fetch_status_var,
            style="CardMuted.TLabel", anchor="w", justify="left",
        )
        toolbar = ttk.Frame(library.body, style="Card.TFrame")
        toolbar.pack(fill="x")
        toolbar.columnconfigure(1, weight=1)
        self.search_entry, self.search_placeholder = self._search(toolbar, state.replay_search, s)
        state.replay_search.trace_add("write", lambda *_: commands.filter_replays())
        if not state.replay_sort.get():
            state.replay_sort.set(DEFAULT_REPLAY_SORT)
        sort_group = ttk.Frame(toolbar, style="Card.TFrame")
        sort_group.grid(row=0, column=1, sticky="e", padx=(gap, gap))
        # Three restrained, descending horizontal strokes match the app's line icons.
        icon_size = px(s, 12)
        strokes = tuple(((1.5*s, y*s), (end*s, y*s)) for y, end in ((3, 10.5), (6, 8), (9, 5.5)))
        self.sort_icon = art.stroke_rgba(page, icon_size, icon_size, strokes, max(1, 1.2*s),
                                         ui_theme.TOKENS["muted"], surface=ui_theme.TOKENS["panel"])
        ttk.Label(sort_group, image=self.sort_icon, style="Card.TLabel").pack(side="left", padx=(0, px(s, 4)))
        ttk.Label(sort_group, text="Sort", style="CardMuted.TLabel").pack(side="left", padx=(0, px(s, 5)))
        self.sort_combo = ttk.Combobox(sort_group, textvariable=state.replay_sort, values=tuple(REPLAY_SORTS),
                                       state="readonly", width=10, style="Stage.Card.TCombobox")
        self.sort_combo.pack(side="left")
        state.replay_sort.trace_add("write", lambda *_: commands.filter_replays())
        KitButton(toolbar, text="Browse", command=commands.browse_demo, width=button_width).grid(
            row=0, column=2)
        KitButton(toolbar, text="Refresh", command=commands.refresh_replays, width=button_width).grid(
            row=0, column=3, padx=(gap, 0))
        # Headings and rows start on the content edge (the table bleeds left by
        # Tk's cell indent); the last column takes that extra width.
        holder = ttk.Frame(library.body, style="Card.TFrame", height=1)
        holder.pack(fill="x", pady=(px(s, 20), 0))
        # The fourth column badges replays that have a workspace (B-12):
        # "Loop · 3 markers · 2 shots", read from the workspace index.
        table, self.replay_tree = commands.tree(holder, ("name", "size", "modified", "workspace"),
                                                ("Replay", "Size", "Modified", "Workspace"),
                                                (px(s, 199), px(s, 85), px(s, 137),
                                                 px(s, 150) + TREE_CELL_INSET),
                                                height=TABLE_ROWS)
        bleed_left(holder, table, TREE_CELL_INSET)
        self.replay_tree.configure(style="Library.Treeview")
        for column, minwidth in (("name", 100), ("size", 50), ("modified", 70), ("workspace", 150)):
            self.replay_tree.column(column, anchor="w", minwidth=px(s, minwidth), stretch=column == "name")
            self.replay_tree.heading(column, anchor="w")
        self.replay_tree.bind("<<TreeviewSelect>>", commands.select_replay)
        self.replay_tree.bind("<Double-1>", lambda _e: commands.use_selected_replay())
        _hide_idle_scrollbar(table, self.replay_tree)
        # The selected replay's workspace: its summary, then up to three recent
        # shots (missing files skipped) and a "+N" menu of the rest. Hidden when
        # the selection has no workspace.
        self._open_recent_shot = commands.open_recent_shot
        self.workspace_strip = ttk.Frame(library.body, style="Card.TFrame", height=px(s, 28))
        self.workspace_summary = tk.StringVar(page)
        self._workspace_summary_label = ttk.Label(self.workspace_strip, textvariable=self.workspace_summary,
                                                  style="Chip.Card.TLabel")
        self._workspace_chips = []
        self._workspace_strip_shown = False

        stage = self.stage_card = page.add_card("Stage Map", info=STAGE_INFO)
        row, _ = form_row(stage.body, "Map")
        self.stage_map_label = tk.StringVar(page)
        self.stage_map_combo = ttk.Combobox(row, textvariable=self.stage_map_label,
                                            values=tuple(label for _id, label, _text in STAGE_MAPS),
                                            state="readonly", style="Stage.Card.TCombobox")
        self.stage_map_combo.grid(row=0, column=1, sticky="ew", padx=(gap, 0))
        self.stage_map_text = tk.StringVar(page)
        ttk.Label(row, textvariable=self.stage_map_text, style="Stage.CardMuted.TLabel").grid(
            row=1, column=1, sticky="w", padx=(gap, 0), pady=(px(s, 8), 0))
        self.stage_capture_toggle = _capture_row(page, stage.body, state, commands)
        self._syncing = False
        self._traces = [(self.stage_map_label, self.stage_map_label.trace_add("write", self._map_chosen)),
                        (self.stage_map, self.stage_map.trace_add("write", lambda *_: self._show_map())),
                        (self.session_mode, self.session_mode.trace_add("write", lambda *_: self._show_mode())),
                        (state.camera_driver, state.camera_driver.trace_add("write", lambda *_: self._show_note())),
                        (self.classic_map_no_snow, self.classic_map_no_snow.trace_add(
                            "write", lambda *_: self.refresh_seasonal_map()))]
        page.bind("<Destroy>", self._untrace, add="+")
        self._show_map()
        self._show_mode()
        self.refresh_seasonal_map()
        page.watch_focus()
        # The page never scrolls: the table gives up rows when the window is short.
        self._table_resized = False
        page.fit(self._fit_table)

    # -- Selected replay workspace (B-12) ---------------------------------------------------

    def show_workspace(self, summary: str, shots=()):
        """Show the selected replay's workspace strip (hidden when ``summary`` is
        empty and there are no shots)."""
        for chip in self._workspace_chips:
            chip.destroy()
        self._workspace_chips = []
        shots = [str(p) for p in shots if Path(p).is_file()]
        if not summary and not shots:
            if self._workspace_strip_shown:
                self.workspace_strip.pack_forget()
                self._workspace_strip_shown = False
            return
        s = self.library_page.scale
        self.workspace_summary.set(summary)
        self._workspace_summary_label.grid(row=0, column=0, sticky="w")
        column = 1
        for path in shots[:3]:
            chip = KitButton(self.workspace_strip, text=Path(path).name,
                             command=lambda p=path: self._open_shot(p))
            chip.grid(row=0, column=column, sticky="w", padx=(px(s, 8), 0))
            _path_tooltip(chip, path)
            self._workspace_chips.append(chip)
            column += 1
        rest = shots[3:]
        if rest:
            more = ttk.Menubutton(self.workspace_strip, text=f"+{len(rest)}")
            menu = tk.Menu(more, tearoff=False)
            for path in rest:
                menu.add_command(label=Path(path).name, command=lambda p=path: self._open_shot(p))
            more["menu"] = menu
            more.grid(row=0, column=column, sticky="w", padx=(px(s, 8), 0))
            self._workspace_chips.append(more)
        if not self._workspace_strip_shown:
            self.workspace_strip.pack(fill="x", pady=(px(s, 8), 0))
            self._workspace_strip_shown = True

    def _open_shot(self, path):
        if callable(self._open_recent_shot):
            self._open_recent_shot(path)

    # -- Replay | Stage -------------------------------------------------------------------

    @property
    def mode(self) -> str:
        """The mode shown: ``"replay"`` or ``"stage"``."""
        return "stage" if self.session_mode.get() == "stage" else "replay"

    def set_mode(self, mode: str) -> None:
        self.session_mode.set("stage" if mode == "stage" else "replay")

    def start_title(self) -> str:
        """The START sticker's accessible title for the mode shown."""
        return next(title for key, _label, title in MODES if key == self.mode)

    def set_mode_enabled(self, enabled: bool) -> None:
        """Lock the switch and the map while a session runs or starts."""
        self.mode_switch.set_enabled(enabled)
        state = "readonly" if enabled else "disabled"
        if str(self.stage_map_combo.cget("state")) != state:
            self.stage_map_combo.configure(state=state)
        self.skip_game_mods_toggle.state(["!disabled"] if enabled else ["disabled"])
        self._seasonal_controls_enabled = bool(enabled)
        self.classic_map_no_snow_toggle.state(["!disabled"] if enabled else ["disabled"])
        self.seasonal_map_button.configure(state="normal" if enabled else "disabled")

    def refresh_seasonal_map(self, *, cache_ready: bool | None = None) -> None:
        """Update the quiet status state & 1-click button beside Classic map (no snow)."""
        if cache_ready is not None:
            self._seasonal_cache_ready = bool(cache_ready)
        active = bool(self.classic_map_no_snow.get())
        if not active:
            self.seasonal_map_status.set("")
            self.seasonal_map_button.grid_remove()
            return
        self.seasonal_map_button.grid()
        if self._seasonal_cache_ready:
            self.seasonal_map_status.set("Pre-winter maps ready")
            self.seasonal_map_button.configure(text="Maps ready")
        else:
            self.seasonal_map_status.set("Snow off · Dusk sky")
            self.seasonal_map_button.configure(text="Full map")
        self.seasonal_map_button.configure(state="normal" if self._seasonal_controls_enabled else "disabled")

    def _show_mode(self):
        stage = self.mode == "stage"
        self.mode_switch.show(self.mode)
        # Hide before showing, so the page is never laid out taller than either mode.
        for card in ((self.selected_card, self.library_card) if stage else (self.stage_card,)):
            if card.visible:
                card.set_visible(False)
        for card in ((self.stage_card,) if stage else (self.selected_card, self.library_card)):
            if not card.visible:
                card.set_visible(True)
        self.play_replay_button.configure(text=self.start_title())
        self._show_note()

    def _show_note(self):
        wanted = self.mode == "stage" and self.state.camera_driver.get() != NATIVE_DRIVER
        if wanted != bool(self.stage_driver_note.winfo_manager()):
            if wanted:
                self.stage_driver_note.pack(anchor="w", pady=self._note_pady, after=self._driver_row)
            else:
                self.stage_driver_note.pack_forget()
            self.library_page.layout()

    def _show_map(self):
        known = {key: (label, text) for key, label, text in STAGE_MAPS}
        key = self.stage_map.get()
        if key not in known:
            key = STAGE_MAPS[0][0]
        label, text = known[key]
        self._syncing = True
        try:
            if self.stage_map_label.get() != label:
                self.stage_map_label.set(label)
        finally:
            self._syncing = False
        self.stage_map_text.set(text)

    def _map_chosen(self, *_):
        if self._syncing:
            return
        chosen = next((key for key, label, _text in STAGE_MAPS if label == self.stage_map_label.get()), None)
        if chosen is not None and chosen != self.stage_map.get():
            self.stage_map.set(chosen)

    def _untrace(self, event):
        if event.widget is not self.library_page:
            return
        traces, self._traces = self._traces, []
        for variable, token in traces:
            try:
                variable.trace_remove("write", token)
            except tk.TclError:
                pass  # the interpreter is going away with the window

    def _fit_table(self, spare) -> bool:
        """The page's fit: as many of the design's rows as the cards have room for, at least one.

        ``spare`` is what the cards have left above Replay's gap to the footer links
        (negative: how far they run past it). Returns True when the row count changed.
        """
        tree = self.replay_tree
        rows = int(tree.cget("height"))
        wanted = max(TABLE_MIN_ROWS, min(TABLE_ROWS, rows + math.floor(spare / _row_pitch(tree))))
        if wanted != rows:
            tree.configure(height=wanted)
            self._table_resized = True
            return True
        if self._table_resized:
            # The page asks again once the table has its new height: keep the chosen
            # replay among the rows still shown.
            self._table_resized = False
            selected = tree.selection()
            if selected:
                tree.see(selected[0])
        return False

    @staticmethod
    def _search(toolbar, variable, s):
        """The search field: a magnifier and a "Search" placeholder drawn over a plain entry.

        Neither writes the variable, so filtering only ever sees what was typed.
        Returns the entry and the placeholder label.
        """
        frame = ttk.Frame(toolbar, style="Card.TFrame", width=px(s, 262))
        frame.grid(row=0, column=0, sticky="w")
        entry = ttk.Entry(frame, textvariable=variable, style="Search.Card.TEntry")
        frame.configure(height=max(px(s, 30), entry.winfo_reqheight()))
        entry.place(x=0, y=0, relwidth=1, relheight=1)
        t = ui_theme.TOKENS
        size, line = px(s, 8), hairline(s)
        icon = tk.Canvas(frame, width=size + 1, height=size + 1, background=t["field"], highlightthickness=0,
                         borderwidth=0, takefocus=0, cursor="xterm")
        ring = 2 * 3.33 * s
        icon.create_oval(.5, .5, ring + .5, ring + .5, outline=t["dim"], width=line)
        icon.create_line(ring * .85, ring * .85, size, size, fill=t["dim"], width=line, capstyle="round")
        icon.place(in_=entry, x=px(s, 13), rely=.5, anchor="w")
        placeholder = ttk.Label(frame, text="Search", style="Placeholder.TLabel", cursor="xterm")
        focused = [False]
        def sync(*_):
            try:
                if variable.get() or focused[0]:
                    placeholder.place_forget()
                else:
                    placeholder.place(in_=entry, x=px(s, 26), rely=.5, anchor="w")
            except tk.TclError:
                pass  # being destroyed
        def focus(value):
            focused[0] = value
            sync()
        entry.bind("<FocusIn>", lambda _e: focus(True), add="+")
        entry.bind("<FocusOut>", lambda _e: focus(False), add="+")
        for widget in (icon, placeholder):
            widget.bind("<Button-1>", lambda _e: (entry.focus_set(), "break")[1])
        token = variable.trace_add("write", sync)
        def untrace(_event):
            try:
                variable.trace_remove("write", token)
            except tk.TclError:
                pass  # the interpreter is going away with the window
        entry.bind("<Destroy>", untrace, add="+")
        sync()
        return entry, placeholder


class ModeSwitch:
    """``Replay | Stage``: two kit buttons over the right end of a card's title line.

    The chosen segment is a secondary (plate) button, the other a quiet label; each
    segment keeps both faces and shows one, so nothing moves when the mode changes.
    It is placed in the card's plate, centred on the 18 px title line, so it takes
    no height from the card. ``buttons[mode]`` is the visible face (tests, QA).
    """

    def __init__(self, card, variable):
        page = card.page
        s = page.scale
        self.variable = variable
        surface = ui_theme.TOKENS["panel"]
        self.frame = tk.Frame(card.holder, background=surface, borderwidth=0, highlightthickness=0, takefocus=0)
        self._faces = {}
        for column, (key, label, _title) in enumerate(MODES):
            def choose(value=key):
                self.variable.set(value)
            faces = (KitButton(self.frame, text=label, command=choose, width=MODE_BUTTON_WIDTH, surface=surface),
                     KitButton(self.frame, text=label, command=choose, kind="quiet", width=MODE_BUTTON_WIDTH,
                               surface=surface))
            for face in faces:
                face.grid(row=0, column=column, padx=(px(s, 4) if column else 0, 0))
            faces[1].grid_remove()
            self._faces[key] = faces
        self.buttons = {key: faces[0] for key, faces in self._faces.items()}
        self.enabled = True
        # Centred on the title line, flush with the content's right edge.
        self.frame.place(in_=card.frame, relx=1, x=0, y=px(s, 18) // 2, anchor="e")
        self.frame.lift()

    def show(self, mode):
        for key, (chosen, other) in self._faces.items():
            visible, hidden = (chosen, other) if key == mode else (other, chosen)
            if not visible.winfo_manager():
                visible.grid()
            if hidden.winfo_manager():
                hidden.grid_remove()
            self.buttons[key] = visible

    def set_enabled(self, enabled):
        enabled = bool(enabled)
        if enabled == self.enabled:
            return
        self.enabled = enabled
        for faces in self._faces.values():
            for face in faces:
                face.configure(state="normal" if enabled else "disabled")


def _path_tooltip(widget, text):
    """A plain hover tip naming a recent shot's full path."""
    tip = {"window": None}

    def show(_event):
        if tip["window"] is not None:
            return
        window = tk.Toplevel(widget)
        window.wm_overrideredirect(True)
        window.wm_geometry(f"+{widget.winfo_rootx()}+{widget.winfo_rooty() + widget.winfo_height() + 4}")
        ttk.Label(window, text=text, style="CardMuted.TLabel").pack(padx=6, pady=3)
        tip["window"] = window

    def hide(_event):
        window, tip["window"] = tip["window"], None
        if window is not None:
            window.destroy()

    widget.bind("<Enter>", show, add="+")
    widget.bind("<Leave>", hide, add="+")
    widget.bind("<Destroy>", hide, add="+")


def _capture_row(page, parent, state, commands):
    """The in-game capture switch on the kit's 18 px line, 15 px under the row above."""
    s = page.scale
    capture = ttk.Frame(parent, style="Card.TFrame")
    capture.pack(fill="x", pady=(px(s, 15), 0))
    capture.rowconfigure(0, minsize=px(s, 18))
    toggle = ttk.Checkbutton(capture, textvariable=state.hotkey_label, variable=state.hotkey_enabled,
                             command=commands.toggle_capture_hotkey)
    toggle.grid(row=0, column=0)
    InfoIcon(capture, CAPTURE_INFO, page=page).grid(row=0, column=1, padx=(px(s, 5), 0))
    return toggle


def _button_width(widget, s) -> int:
    """Design px for Browse and Refresh: the width of the 8-character card buttons they replaced.

    Those were 8 widths of "0" plus 11 px a side (70 px at 100 %, Figma's 69.5 on [design reference]).
    Tk counts the "0"s in whole pixels, so at 150 % they came to 104 px rather than 105;
    keeping that width keeps the fields beside them where they were. Counted in Segoe UI,
    the face they had (as :func:`.scale.chars` does for it): Inter's wider "0" would make
    them 86 px.
    """
    family, points = ui_theme.FONT_FALLBACK, ui_theme.FONT_SIZES["body"]
    zero = int(widget.tk.call("font", "measure", (family, points), "0"))
    count = 8
    if s != 1.0:
        design = float(widget.tk.call("font", "measure", (family, -round(points * 96 / 72)), "0"))
        if design > 0 and zero > 0:
            count = max(1, int(count * design * s / zero + .5))
    return round((count * zero + 2 * px(s, 11)) / s)


def _row_pitch(tree) -> int:
    """The px one more row adds to ``tree``: its style's row height, measured when the style has none."""
    try:
        pitch = int(float(ttk.Style(tree).lookup(str(tree.cget("style")) or "Treeview", "rowheight") or 0))
    except (ValueError, tk.TclError):
        pitch = 0
    if pitch <= 0:
        # Tk's own default row height (no Dolly theme): the requested height is
        # updated as soon as the row count is set.
        rows = int(tree.cget("height"))
        before = tree.winfo_reqheight()
        tree.configure(height=rows + 1)
        pitch = tree.winfo_reqheight() - before
        tree.configure(height=rows)
    return max(1, pitch)


def _elide_at_rest(entry, variable):
    """Show ``entry``'s value cut with "…" where it overflows, while nobody edits it.

    The design draws a long path elided; a Tk entry only clips it mid-letter. A
    label in the entry's font covers its text line while the entry lacks focus;
    focusing it (Tab, or a click, which lands on the clicked character) hands the
    full value back to the entry. Returns the cover label.
    """
    style = ttk.Style(entry)
    name = str(entry.cget("style")) or "TEntry"
    pad = [entry.tk.getint(value) for value in entry.tk.splitlist(style.lookup(name, "padding"))] or [0]
    left, top, right = pad[0], pad[1 % len(pad)], pad[2] if len(pad) > 2 else pad[0]
    # Measured in the face the cover draws (the value face, like the entry's own TkTextFont).
    font = style.lookup("FieldValue.TLabel", "font") or style.lookup(name, "font") or "TkDefaultFont"
    line = int(entry.tk.call("font", "metrics", font, "-linespace"))
    def measure(text):
        return int(entry.tk.call("font", "measure", font, text))
    cover = ttk.Label(entry, style="FieldValue.TLabel", cursor="xterm")
    focused = [False]

    def elide(text, width):
        low, high = 0, len(text)
        while low < high:
            middle = (low + high + 1) // 2
            if measure(text[:middle] + "…") <= width:
                low = middle
            else:
                high = middle - 1
        return text[:low].rstrip() + "…"

    def refresh(*_):
        try:
            width = entry.winfo_width() - left - right
            text = variable.get()
            if focused[0] or width <= 1 or measure(text) <= width:
                cover.place_forget()
                return
            entry.xview_moveto(0)   # the entry shows the same start when it takes over
            cover.configure(text=elide(text, width))
            cover.place(x=left, y=top, width=width, height=line)
        except tk.TclError:
            pass  # being destroyed

    def focus(value):
        focused[0] = value
        refresh()

    def click(event):
        entry.focus_set()
        entry.icursor(entry.index(f"@{event.x + left}"))
        return "break"
    entry.bind("<FocusIn>", lambda _e: focus(True), add="+")
    entry.bind("<FocusOut>", lambda _e: focus(False), add="+")
    entry.bind("<Configure>", refresh, add="+")
    cover.bind("<Button-1>", click)
    token = variable.trace_add("write", refresh)
    def untrace(event):
        if event.widget is entry:
            try:
                variable.trace_remove("write", token)
            except tk.TclError:
                pass  # the interpreter is going away with the window
    entry.bind("<Destroy>", untrace, add="+")
    return cover


def _hide_idle_scrollbar(table, tree):
    """Show the table's own scrollbar only while its rows overflow (if it has one)."""
    bar = next((child for child in table.winfo_children() if isinstance(child, ttk.Scrollbar)), None)
    if bar is None:
        return
    shown = [True]
    def scrolled(first, last):
        bar.set(first, last)
        needed = float(first) > 0 or float(last) < 1
        if needed != shown[0]:
            shown[0] = needed
            if needed:
                bar.grid()
            else:
                bar.grid_remove()
    tree.configure(yscrollcommand=scrolled)


class _CompactCardAction(tk.Label):
    """Slim 20 px Kara-styled card pill button for tight non-scrolling rows."""

    def __init__(self, parent, *, text: str, command: Callable[..., object], scale: float):
        from . import fonts
        t = ui_theme.TOKENS
        self._command = command
        self._enabled = True
        self._hovered = False
        self._t = t
        super().__init__(
            parent,
            text=text,
            font=fonts.font(parent, "small"),
            bg=t["button"],
            fg=t["text"],
            padx=px(scale, 9),
            pady=px(scale, 2),
            bd=0,
            highlightthickness=0,
            cursor="hand2",
        )
        self.bind("<Enter>", self._enter)
        self.bind("<Leave>", self._leave)
        self.bind("<Button-1>", self._press)
        self.bind("<ButtonRelease-1>", self._release)

    def _paint(self, *, pressed: bool = False) -> None:
        t = self._t
        if not self._enabled:
            super().configure(bg=t["field"], fg=t["muted"], cursor="")
        elif pressed:
            super().configure(bg=t["button_active"], fg=t["text"], cursor="hand2")
        elif self._hovered:
            super().configure(bg=t["button_hover"], fg=t["text"], cursor="hand2")
        else:
            super().configure(bg=t["button"], fg=t["text"], cursor="hand2")

    def _enter(self, _event=None) -> None:
        self._hovered = True
        self._paint()

    def _leave(self, _event=None) -> None:
        self._hovered = False
        self._paint()

    def _press(self, _event=None) -> None:
        if self._enabled:
            self._paint(pressed=True)

    def _release(self, event=None) -> None:
        if not self._enabled:
            return
        self._paint()
        if event is not None and 0 <= event.x < self.winfo_width() and 0 <= event.y < self.winfo_height():
            self._command()

    def invoke(self) -> None:
        if self._enabled:
            self._command()

    def configure(self, cnf=None, **kw):
        if "state" in kw:
            self._enabled = str(kw.pop("state")) != "disabled"
            self._paint()
        if cnf or kw:
            return super().configure(cnf, **kw)
        return None

    config = configure
