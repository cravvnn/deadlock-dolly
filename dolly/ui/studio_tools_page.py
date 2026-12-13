"""Studio & Workflow Tools page built strictly on Kara's Desktop UI kit.

Follows Kara's exact segmented mode-switch pattern (matching ``Scene``'s
``Weather | Objects and lights`` switch) so only one calm, two-column
``KitPage`` workspace (613 + 297 design px, 20 px gutters) is shown at a time:

* **Replay Catalog** (L1-01): Moment Finder search + folder indexer (613 px)
  paired with a focused Selected Moment summary & 1-click Jump card (297 px).
* **Stage Workflows** (L2-08 + Stage authoring): structured Replay-to-Stage &
  Mocap rows (613 px) paired with Performance, Audio & Multi-User actions
  (297 px).
* **Render History** (L1-06): bounded 20-entry take list (613 px) paired with
  Take Details, 1-click Recall Settings & Reveal Folder (297 px).

Diagnostics & maintenance live in ``Settings -> Troubleshooting & Recovery``.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path
import tkinter as tk
from tkinter import ttk

from .. import ui_theme
from . import fonts
from .kit_page import ColumnSpec, KitPage

TITLE = "Tools"
SUBTITLE = "Replay catalog search, Stage authoring workflows, and recent render take history."
TOOLS_COLUMNS = ColumnSpec(main=613, side=297, gap=20, main_min=520, side_min=297)
BENTO_GAP = 20
CLUSTER_GAP = 6

MODE_CATALOG = "catalog"
MODE_STAGE = "stage"
MODE_HISTORY = "history"

MOMENT_INFO = ("Indexes folders of .dem replays into Dolly's local SQLite catalog (replay_catalog.db) "
               "keyed by file SHA-256 for instant cross-demo search.")
STAGE_MAIN_INFO = ("Bring Replay moments or external skeletal motion capture (.bvh / .glb) onto "
                   "the active Stage timeline.")
STAGE_SIDE_INFO = ("Performance capture, voiceline studio, hero rigging, and live multi-user Stage.")
HISTORY_INFO = ("Last 20 recorded takes saved with the workspace. Recall Settings restores FPS, "
                "codec, bitrate, shutter, and capture layer switches in one click.")


@dataclass(frozen=True)
class ToolsActions:
    index_replay_folder: Callable[[], object]
    search_moments: Callable[[str, str], list[dict]]
    jump_to_moment: Callable[[dict], object]
    freeze_replay_moment: Callable[[], object]
    lift_replay_span: Callable[[], object]
    import_mocap: Callable[[], object]
    open_face_capture: Callable[[], object]
    open_sound_browser: Callable[[], object]
    browse_anim_audio: Callable[[], object]
    toggle_hero_take: Callable[[], object]
    settle_hero_ragdoll: Callable[[], object]
    open_stage_collab: Callable[[], object]
    load_render_history: Callable[[], list[dict]]
    recall_render_take: Callable[[dict], object]
    reveal_render_take: Callable[[dict], object]
    export_diagnostics: Callable[[], object] = lambda: None
    check_dof: Callable[[], object] = lambda: None
    refresh_previews: Callable[[], object] = lambda: None
    recover_game_config: Callable[[], object] = lambda: None


class StudioToolsPage:
    """Segmented Kara KitPage for Replay Catalog, Stage Workflows, and Render History."""

    def __init__(self, parent, commands: ToolsActions):
        page = self.tools_page = KitPage(parent, columns=TOOLS_COLUMNS, fade=True)
        page.pack(fill="both", expand=True)
        page.CARD_GAP = BENTO_GAP
        self.page = page
        self._commands = commands
        self._mode = MODE_CATALOG
        self._moment_rows: list[dict] = []
        self._history_rows: list[dict] = []

        main, side = page.columns()

        # Top segmented mode switch matching Kara's Scene page.
        mode_card = self.mode_card = main.add_card("Tools", info=SUBTITLE)
        mrow = mode_card.row(height=30)
        self.catalog_tab = mrow.widget(
            ttk.Button(mrow.host, text="Replay Catalog", style="Kit.Tab.Selected.TButton",
                       command=lambda: self.set_mode(MODE_CATALOG)), width=142)
        mrow.gap(CLUSTER_GAP)
        self.stage_tab = mrow.widget(
            ttk.Button(mrow.host, text="Stage Workflows", style="Kit.Tab.TButton",
                       command=lambda: self.set_mode(MODE_STAGE)), width=148)
        mrow.gap(CLUSTER_GAP)
        self.history_tab = mrow.widget(
            ttk.Button(mrow.host, text="Render History", style="Kit.Tab.TButton",
                       command=lambda: self.set_mode(MODE_HISTORY)), width=140)

        # Build the 3 focused pairs (only the active pair is visible).
        self._build_catalog_views(main, side)
        self._build_stage_views(main, side)
        self._build_history_views(main, side)

        self.set_mode(MODE_CATALOG)
        page.watch_focus()

    # -- Mode switching ------------------------------------------------------
    def mode(self) -> str:
        return self._mode

    def set_mode(self, mode: str) -> None:
        if mode not in (MODE_CATALOG, MODE_STAGE, MODE_HISTORY):
            mode = MODE_CATALOG
        self._mode = mode
        is_cat = mode == MODE_CATALOG
        is_stg = mode == MODE_STAGE
        is_his = mode == MODE_HISTORY

        self.moment_card.set_visible(is_cat)
        self.moment_detail_card.set_visible(is_cat)
        self.stage_tools_card.set_visible(is_stg)
        self.stage_capture_card.set_visible(is_stg)
        self.history_card.set_visible(is_his)
        self.history_detail_card.set_visible(is_his)

        try:
            self.catalog_tab.configure(style="Kit.Tab.Selected.TButton" if is_cat else "Kit.Tab.TButton")
            self.stage_tab.configure(style="Kit.Tab.Selected.TButton" if is_stg else "Kit.Tab.TButton")
            self.history_tab.configure(style="Kit.Tab.Selected.TButton" if is_his else "Kit.Tab.TButton")
        except tk.TclError:
            pass

        if is_cat:
            self.page.bento([
                ((self.mode_card, self.moment_card), (self.moment_detail_card,)),
            ])
        elif is_stg:
            self.page.bento([
                ((self.mode_card, self.stage_tools_card), (self.stage_capture_card,)),
            ])
        else:
            self.page.bento([
                ((self.mode_card, self.history_card), (self.history_detail_card,)),
            ])

    # -- View 1: Replay Catalog ----------------------------------------------
    def _build_catalog_views(self, main, side):
        card = self.moment_card = main.add_card("Moment Finder", info=MOMENT_INFO)
        self.moment_query = tk.StringVar(card.host, value="")
        self.moment_status = tk.StringVar(card.host, value="Index a replay folder or search indexed moments.")

        row = card.row()
        row.label("Search", width=56)
        row.gap(8)
        entry = row.widget(ttk.Entry(row.host, textvariable=self.moment_query, style="Kit.TEntry"), width="fill")
        entry.bind("<Return>", lambda _e: self.refresh_moments())
        row.gap(8)
        row.button("Search", self.refresh_moments, kind="primary")
        row.gap(6)
        row.button("Index Folder…", self._on_index_folder)

        tokens = ui_theme.TOKENS
        self.moment_list = tk.Listbox(
            card.host,
            bg=tokens["field"],
            fg=tokens["text"],
            selectbackground=tokens["selected"],
            selectforeground=tokens["text"],
            highlightthickness=1,
            highlightbackground=tokens["edge"],
            highlightcolor=tokens["accent"],
            borderwidth=0,
            activestyle="none",
            font=fonts.font(card.host, "body"),
        )
        self.moment_list.bind("<<ListboxSelect>>", lambda _e: self._sync_moment_detail())
        self.moment_list.bind("<Double-Button-1>", lambda _e: self._on_jump_moment())
        card.block(self.moment_list, top=10, height=204)
        card.text(textvariable=self.moment_status, top=8)

        # Right 297 px card: Selected Moment details + primary Jump action.
        detail = self.moment_detail_card = side.add_card("Selected Moment")
        self.moment_sel_demo = tk.StringVar(detail.host, value="None selected")
        self.moment_sel_meta = tk.StringVar(detail.host, value="Select a moment from the catalog to inspect or jump.")
        detail.text(textvariable=self.moment_sel_demo, top=0)
        detail.text(textvariable=self.moment_sel_meta, top=6)
        act_row = detail.row(top=14)
        act_row.button("Jump to Moment", self._on_jump_moment, kind="primary")

    # -- View 2: Stage Workflows ---------------------------------------------
    def _build_stage_views(self, main, side):
        card = self.stage_tools_card = main.add_card("Replay to Stage & Motion Capture", info=STAGE_MAIN_INFO)
        rows = (
            ("Freeze Replay Moment", "Snapshot live heroes and scene props into Stage.", "Freeze…",
             self._commands.freeze_replay_moment),
            ("Lift Replay Span", "Extract a timed replay segment onto the Stage timeline.", "Lift Span…",
             self._commands.lift_replay_span),
            ("External Mocap (.bvh / .glb)", "Retarget Mixamo, Rokoko, or VRM animation onto a hero.", "Import Mocap…",
             self._commands.import_mocap),
        )
        for idx, (title, desc, btn_lbl, cb) in enumerate(rows):
            r = card.row(top=0 if idx == 0 else 12)
            r.label(title, width=200)
            r.push()
            r.button(btn_lbl, cb, kind="primary" if idx == 2 else "secondary")
            card.text(desc, top=2)

        cap = self.stage_capture_card = side.add_card("Capture, Audio & Collab", info=STAGE_SIDE_INFO)
        cap.text("Performance & Audio", top=0)
        for lbl, cb in (
            ("Face Capture…", self._commands.open_face_capture),
            ("Voiceline & Audio Studio…", self._commands.open_sound_browser),
            ("Import Anim Audio…", self._commands.browse_anim_audio),
        ):
            r = cap.row(top=6)
            r.button(lbl, cb)
        cap.text("Rigging & Multi-User", top=14)
        for lbl, cb in (
            ("Record / Stop Hero Take", self._commands.toggle_hero_take),
            ("Settle Ragdoll Pose", self._commands.settle_hero_ragdoll),
            ("Stage Collab…", self._commands.open_stage_collab),
        ):
            r = cap.row(top=6)
            r.button(lbl, cb)

    # -- View 3: Render History ----------------------------------------------
    def _build_history_views(self, main, side):
        card = self.history_card = main.add_card("Recent Takes (Last 20)", info=HISTORY_INFO)
        self.history_status = tk.StringVar(card.host, value="No recorded takes yet.")
        tokens = ui_theme.TOKENS
        self.history_list = tk.Listbox(
            card.host,
            bg=tokens["field"],
            fg=tokens["text"],
            selectbackground=tokens["selected"],
            selectforeground=tokens["text"],
            highlightthickness=1,
            highlightbackground=tokens["edge"],
            highlightcolor=tokens["accent"],
            borderwidth=0,
            activestyle="none",
            font=fonts.font(card.host, "body"),
        )
        self.history_list.bind("<<ListboxSelect>>", lambda _e: self._sync_history_detail())
        self.history_list.bind("<Double-Button-1>", lambda _e: self._on_recall_take())
        card.block(self.history_list, top=4, height=204)
        hrow = card.row(top=10)
        hrow.label(textvariable=self.history_status)
        hrow.push()
        hrow.button("Refresh", self.refresh_history)

        detail = self.history_detail_card = side.add_card("Take Details")
        self.history_sel_file = tk.StringVar(detail.host, value="None selected")
        self.history_sel_meta = tk.StringVar(detail.host, value="Select a take to recall its Export settings or open its folder.")
        detail.text(textvariable=self.history_sel_file, top=0)
        detail.text(textvariable=self.history_sel_meta, top=6)
        flow = detail.flow(gap=6, row_gap=6, top=14)
        flow.button("Recall Settings", self._on_recall_take, kind="primary")
        flow.button("Reveal Folder", self._on_reveal_take)

    # -- Refresh & callbacks -------------------------------------------------
    def refresh_moments(self):
        query = self.moment_query.get().strip()
        try:
            rows = list(self._commands.search_moments(query, ""))
        except Exception as exc:
            self.moment_status.set(f"Catalog error: {exc}")
            return
        self._moment_rows = rows
        self.moment_list.delete(0, "end")
        for r in rows[:80]:
            demo = Path(str(r.get("demo_path") or "")).name or "demo"
            hero = r.get("hero") or "Hero"
            kind = r.get("kind") or "moment"
            tick = int(r.get("tick") or 0)
            label = r.get("label") or ""
            self.moment_list.insert("end", f" {demo}  ·  {hero}  ·  {kind} @ {tick}  {label}".strip())
        self.moment_status.set(f"{len(rows)} indexed moment(s) shown." if rows else "No matching moments indexed yet.")
        if rows:
            self.moment_list.selection_set(0)
        self._sync_moment_detail()

    def _sync_moment_detail(self):
        sel = self.moment_list.curselection()
        if not sel or not (0 <= int(sel[0]) < len(self._moment_rows)):
            self.moment_sel_demo.set("None selected")
            self.moment_sel_meta.set("Select a moment from the catalog to inspect or jump.")
            return
        r = self._moment_rows[int(sel[0])]
        demo = Path(str(r.get("demo_path") or "")).name or "demo"
        hero = r.get("hero") or "Hero"
        kind = r.get("kind") or "moment"
        tick = int(r.get("tick") or 0)
        match_id = r.get("match_id") or ""
        self.moment_sel_demo.set(f"{demo}")
        meta = f"Hero: {hero} · Event: {kind} · Tick {tick}"
        if match_id:
            meta += f" · Match {match_id}"
        self.moment_sel_meta.set(meta)

    def _on_index_folder(self):
        self._commands.index_replay_folder()
        self.refresh_moments()

    def _on_jump_moment(self):
        sel = self.moment_list.curselection()
        if not sel:
            return
        idx = int(sel[0])
        if 0 <= idx < len(self._moment_rows):
            self._commands.jump_to_moment(self._moment_rows[idx])

    def refresh_history(self):
        try:
            rows = list(self._commands.load_render_history())
        except Exception as exc:
            self.history_status.set(f"History error: {exc}")
            return
        self._history_rows = rows
        self.history_list.delete(0, "end")
        for r in rows[:20]:
            name = Path(str(r.get("output_path") or "take.mp4")).name
            fps = r.get("fps") or 60
            codec = r.get("codec") or "h264"
            res = r.get("resolution") or ""
            self.history_list.insert("end", f" {name}  ·  {fps} fps  ·  {codec} {res}".strip())
        self.history_status.set(f"{len(rows)} recent take(s)." if rows else "No recorded takes yet.")
        if rows:
            self.history_list.selection_set(0)
        self._sync_history_detail()

    def _sync_history_detail(self):
        sel = self.history_list.curselection()
        if not sel or not (0 <= int(sel[0]) < len(self._history_rows)):
            self.history_sel_file.set("None selected")
            self.history_sel_meta.set("Select a take to recall its Export settings or open its folder.")
            return
        r = self._history_rows[int(sel[0])]
        name = Path(str(r.get("output_path") or "take.mp4")).name
        fps = r.get("fps") or 60
        codec = r.get("codec") or "h264"
        res = r.get("resolution") or "1920x1080"
        passes = ", ".join(r.get("passes") or ("color",))
        self.history_sel_file.set(name)
        self.history_sel_meta.set(f"{fps} fps · {codec} · {res}\nPasses: {passes}")

    def _on_recall_take(self):
        sel = self.history_list.curselection()
        if not sel:
            return
        idx = int(sel[0])
        if 0 <= idx < len(self._history_rows):
            self._commands.recall_render_take(self._history_rows[idx])

    def _on_reveal_take(self):
        sel = self.history_list.curselection()
        if not sel:
            return
        idx = int(sel[0])
        if 0 <= idx < len(self._history_rows):
            self._commands.reveal_render_take(self._history_rows[idx])
