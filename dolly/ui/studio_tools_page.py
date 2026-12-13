"""Studio & Workflow Tools page built strictly on Kara's Desktop UI kit.

Replaces the overgrown File menu sprawl with one calm, two-column
:class:`.kit_page.KitPage` bento (613 + 297 design px, 20 px gutters) matching
Export, Scene, Look, and Camera pixel-for-pixel:

* **Main column (613 px)**:
  1. *Moment Finder (Replay Catalog)* (L1-01): offline SQLite ``.dem`` search
     by hero, event kind, or match ID, folder indexer, and 1-click jump.
  2. *Stage & Animation Workflows*: Replay-to-Stage capture, Mocap (.bvh / .glb)
     retargeting (L2-08), Face Capture, Audio Studio, Hero Take, Ragdoll
     Settle, and Stage Collab.
* **Side column (297 px)**:
  1. *Render Take History* (L1-06): bounded 20-entry take history with 1-click
     Recall Settings and Reveal Folder.
  2. *Diagnostics & Maintenance*: diagnostics bundle, Native DOF check,
     3D character preview cache refresh, and game config recovery.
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
SUBTITLE = "Replay catalog search, Stage mocap & capture workflows, render history, and diagnostics."
TOOLS_COLUMNS = ColumnSpec(main=613, side=297, gap=20, main_min=520, side_min=297)
BENTO_GAP = 20

MOMENT_INFO = ("Indexes folders of .dem replays into Dolly's local SQLite catalog (replay_catalog.db) "
               "keyed by file SHA-256 for instant cross-demo search.")
STAGE_TOOLS_INFO = ("Stage authoring and Replay-to-Stage workflows moved out of the File menu into "
                    "one calm workspace.")
HISTORY_INFO = ("Last 20 recorded takes saved with the workspace. Recall Settings restores FPS, "
                "codec, bitrate, shutter, and capture layer switches in one click.")
MAINT_INFO = ("Troubleshooting and cache utilities for Deadlock Dolly.")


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
    export_diagnostics: Callable[[], object]
    check_dof: Callable[[], object]
    refresh_previews: Callable[[], object]
    recover_game_config: Callable[[], object]


class StudioToolsPage:
    """Two-column Kara KitPage hosting Dolly's studio, catalog, and history tools."""

    def __init__(self, parent, commands: ToolsActions):
        page = self.tools_page = KitPage(parent, columns=TOOLS_COLUMNS, fade=True)
        page.pack(fill="both", expand=True)
        page.CARD_GAP = BENTO_GAP
        self.page = page
        self._commands = commands
        self._moment_rows: list[dict] = []
        self._history_rows: list[dict] = []

        main, side = page.columns()
        self._build_moment_finder(main)
        self._build_stage_tools(main)
        self._build_render_history(side)
        self._build_maintenance(side)

        page.bento([
            ((self.moment_card,), (self.history_card,)),
            ((self.stage_tools_card,), (self.maintenance_card,)),
        ])
        page.watch_focus()

    # -- Left column (613 px) ------------------------------------------------
    def _build_moment_finder(self, main):
        card = self.moment_card = main.add_card("Moment Finder (Replay Catalog)", info=MOMENT_INFO)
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
        self.moment_list.bind("<Double-Button-1>", lambda _e: self._on_jump_moment())
        card.block(self.moment_list, top=10, height=144)

        row = card.row(top=10)
        row.label(textvariable=self.moment_status)
        row.push()
        row.button("Jump to Moment", self._on_jump_moment, kind="primary")

    def _build_stage_tools(self, main):
        card = self.stage_tools_card = main.add_card("Stage & Animation Workflows", info=STAGE_TOOLS_INFO)

        card.text("Replay to Stage & Motion Capture", top=0)
        flow1 = card.flow(gap=8, row_gap=8, top=6)
        flow1.button("Freeze Replay Moment…", self._commands.freeze_replay_moment)
        flow1.button("Lift Replay Span…", self._commands.lift_replay_span)
        flow1.button("Import Mocap (.bvh / .glb)…", self._commands.import_mocap)

        card.text("Performance, Voice & Audio", top=14)
        flow2 = card.flow(gap=8, row_gap=8, top=6)
        flow2.button("Face Capture…", self._commands.open_face_capture)
        flow2.button("Voiceline & Audio Studio…", self._commands.open_sound_browser)
        flow2.button("Import Anim Audio…", self._commands.browse_anim_audio)

        card.text("Hero Rigging & Multi-User Stage", top=14)
        flow3 = card.flow(gap=8, row_gap=8, top=6)
        flow3.button("Record / Stop Hero Take", self._commands.toggle_hero_take)
        flow3.button("Settle Ragdoll Pose", self._commands.settle_hero_ragdoll)
        flow3.button("Stage Collab…", self._commands.open_stage_collab)

    # -- Right column (297 px) -----------------------------------------------
    def _build_render_history(self, side):
        card = self.history_card = side.add_card("Render Take History", info=HISTORY_INFO)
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
            font=fonts.font(card.host, "small"),
        )
        self.history_list.bind("<Double-Button-1>", lambda _e: self._on_recall_take())
        card.block(self.history_list, top=4, height=144)

        flow = card.flow(gap=6, row_gap=6, top=10)
        flow.button("Recall Settings", self._on_recall_take, kind="primary")
        flow.button("Reveal", self._on_reveal_take)
        flow.button("Refresh", self.refresh_history)
        card.text(textvariable=self.history_status, top=6)

    def _build_maintenance(self, side):
        card = self.maintenance_card = side.add_card("Diagnostics & Maintenance", info=MAINT_INFO)
        flow = card.flow(gap=8, row_gap=8, top=0)
        flow.button("Export Diagnostics…", self._commands.export_diagnostics)
        flow.button("Check Native DOF Support", self._commands.check_dof)
        flow.button("Refresh 3D Character Previews", self._commands.refresh_previews)
        flow.button("Recover Game Configuration…", self._commands.recover_game_config)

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
            self.history_list.insert("end", f" {name} · {fps}fps · {codec} {res}".strip())
        self.history_status.set(f"{len(rows)} recent take(s)." if rows else "No recorded takes yet.")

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
