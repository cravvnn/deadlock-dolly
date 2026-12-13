"""Studio & Workflow Tools page built strictly on Kara's Desktop UI kit.

Follows Kara's exact segmented mode-switch pattern (matching ``Scene`` and
``Controls``) with natural two-column card hugging (``bento(None)``, 613 + 297
design px, 20 px gutters) and authentic ``Kit.Treeview`` tables:

* **Replay Catalog** (L1-01): Moment Finder search + non-blocking background
  folder indexer (613 px) paired with a structured Selected Moment card
  (297 px) and full-width 1-click Jump action.
* **Stage Workflows** (L2-08 + Stage authoring): aligned Replay-to-Stage &
  Mocap action rows (613 px) paired with uniform full-width Performance,
  Audio & Multi-User buttons (297 px).
* **Render History** (L1-06): bounded 20-entry ``Kit.Treeview`` take list
  (613 px) paired with structured Take Details, Recall Settings & Reveal
  Folder (297 px).

Diagnostics & maintenance live in ``Settings -> Troubleshooting & Recovery``.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path
import tkinter as tk
from tkinter import ttk

from .kit_page import ColumnSpec, KitPage
from .scale import px

TITLE = "Tools"
SUBTITLE = "Replay catalog search, Stage authoring workflows, and recent render take history."
TOOLS_COLUMNS = ColumnSpec(main=613, side=297, gap=20, main_min=520, side_min=297)
BENTO_GAP = 20
CLUSTER_GAP = 6
ROW_GAP = 6
SECTION_GAP = 12

# Inner content widths inside KitCard (plate width - 2 * (CARD_PAD=20 + 1 px hairline)).
MAIN_CONTENT_W = 571
SIDE_CONTENT_W = 255
SIDE_LABEL_W = 56
SIDE_VALUE_W = SIDE_CONTENT_W - SIDE_LABEL_W - 8

MODE_CATALOG = "catalog"
MODE_STAGE = "stage"
MODE_HISTORY = "history"

MOMENT_INFO = ("Indexes folders of .dem replays in the background into Dolly's local SQLite catalog "
               "(replay_catalog.db) keyed by file SHA-256 for instant cross-demo search.")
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
        self._indexing = False

        main, side = page.columns()

        # Titleless segmented mode bar (matches ControlsPage's tab card; exact 571 px fill).
        mode_card = self.mode_card = main.add_card(None)
        mrow = mode_card.row(height=30)
        self.catalog_tab = mrow.widget(
            ttk.Button(mrow.host, text="Replay Catalog", style="Kit.Tab.Selected.TButton",
                       command=lambda: self.set_mode(MODE_CATALOG)), width=186)
        mrow.gap(CLUSTER_GAP)
        self.stage_tab = mrow.widget(
            ttk.Button(mrow.host, text="Stage Workflows", style="Kit.Tab.TButton",
                       command=lambda: self.set_mode(MODE_STAGE)), width=187)
        mrow.gap(CLUSTER_GAP)
        self.history_tab = mrow.widget(
            ttk.Button(mrow.host, text="Render History", style="Kit.Tab.TButton",
                       command=lambda: self.set_mode(MODE_HISTORY)), width=186)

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

        # Natural two-column hugging prevents stretching short side cards with dead space.
        self.page.bento(None)

    def set_indexing(self, active: bool, status_text: str | None = None) -> None:
        """Update Index Folder button and status line while background indexing runs."""
        self._indexing = bool(active)
        try:
            self.index_folder_button.configure(text="Cancel Index" if self._indexing else "Index Folder…")
        except tk.TclError:
            pass
        if status_text is not None:
            self.moment_status.set(status_text)

    # -- View 1: Replay Catalog ----------------------------------------------
    def _build_catalog_views(self, main, side):
        s = self.page.scale
        card = self.moment_card = main.add_card("Moment Finder", info=MOMENT_INFO)
        self.moment_query = tk.StringVar(card.host, value="")
        self.moment_status = tk.StringVar(card.host, value="Index a replay folder or search indexed moments.")

        row = card.row()
        row.label("Search", width=52)
        row.gap(8)
        entry = row.widget(ttk.Entry(row.host, textvariable=self.moment_query, style="Kit.TEntry"), width="fill")
        entry.bind("<Return>", lambda _e: self.refresh_moments())
        row.gap(8)
        self.search_moments_button = row.button("Search", self.refresh_moments, kind="primary", width=76)
        row.gap(CLUSTER_GAP)
        self.index_folder_button = row.button("Index Folder…", self._on_index_folder, width=116)

        self.moment_tree = ttk.Treeview(
            card.host,
            columns=("demo", "hero", "event", "tick"),
            show="headings",
            height=6,
            selectmode="browse",
            style="Kit.Treeview",
        )
        self.moment_tree.heading("demo", text="Demo", anchor="w")
        self.moment_tree.heading("hero", text="Hero", anchor="w")
        self.moment_tree.heading("event", text="Event", anchor="w")
        self.moment_tree.heading("tick", text="Tick", anchor="e")
        self.moment_tree.column("demo", width=px(s, 195), minwidth=px(s, 110), stretch=True, anchor="w")
        self.moment_tree.column("hero", width=px(s, 114), minwidth=px(s, 80), stretch=False, anchor="w")
        self.moment_tree.column("event", width=px(s, 186), minwidth=px(s, 110), stretch=True, anchor="w")
        self.moment_tree.column("tick", width=px(s, 72), minwidth=px(s, 54), stretch=False, anchor="e")
        self.moment_tree.bind("<<TreeviewSelect>>", lambda _e: self._sync_moment_detail())
        self.moment_tree.bind("<Double-Button-1>", lambda _e: self._on_jump_moment())
        card.block(self.moment_tree, top=SECTION_GAP, height=224)
        card.row(top=10, height=18).label(textvariable=self.moment_status, tone="dim")

        # Right 297 px card: structured Selected Moment details + full-width Jump action.
        detail = self.moment_detail_card = side.add_card("Selected Moment", edge="card_edge_pinned")
        self.moment_sel_demo = tk.StringVar(detail.host, value="None selected")
        self.moment_sel_hero = tk.StringVar(detail.host, value="—")
        self.moment_sel_event = tk.StringVar(detail.host, value="—")
        self.moment_sel_tick = tk.StringVar(detail.host, value="—")
        self.moment_sel_meta = tk.StringVar(detail.host, value="Select a moment from the catalog to inspect or jump.")
        for idx, (lbl, var) in enumerate((
            ("Demo", self.moment_sel_demo),
            ("Hero", self.moment_sel_hero),
            ("Event", self.moment_sel_event),
            ("Tick", self.moment_sel_tick),
        )):
            drow = detail.row(top=0 if idx == 0 else ROW_GAP, height=18)
            drow.label(lbl, width=SIDE_LABEL_W, tone="muted")
            drow.gap(8)
            drow.label(textvariable=var, width=SIDE_VALUE_W, tone="text")
        detail.text(textvariable=self.moment_sel_meta, top=10, tone="dim", wrap=True)
        act_row = detail.row(top=14)
        self.jump_moment_button = act_row.button(
            "Jump to Moment", self._on_jump_moment, kind="primary", width=SIDE_CONTENT_W
        )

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
        self.stage_action_buttons = []
        for idx, (title, desc, btn_lbl, cb) in enumerate(rows):
            r = card.row(top=0 if idx == 0 else 14)
            r.label(title, width=380, tone="text")
            r.push()
            btn = r.button(btn_lbl, cb, kind="primary" if idx == 2 else "secondary", width=144)
            self.stage_action_buttons.append(btn)
            card.text(desc, top=2, tone="dim", wrap=True)

        cap = self.stage_capture_card = side.add_card(
            "Capture, Audio & Collab", info=STAGE_SIDE_INFO, edge="card_edge_pinned"
        )
        self.side_action_buttons = []
        cap.row(top=0, height=16).label("Performance & Audio", tone="dim")
        for lbl, cb in (
            ("Face Capture…", self._commands.open_face_capture),
            ("Voiceline & Audio Studio…", self._commands.open_sound_browser),
            ("Import Anim Audio…", self._commands.browse_anim_audio),
        ):
            r = cap.row(top=ROW_GAP)
            self.side_action_buttons.append(r.button(lbl, cb, width=SIDE_CONTENT_W))
        cap.row(top=14, height=16).label("Rigging & Multi-User", tone="dim")
        for lbl, cb in (
            ("Record / Stop Hero Take", self._commands.toggle_hero_take),
            ("Settle Ragdoll Pose", self._commands.settle_hero_ragdoll),
            ("Stage Collab…", self._commands.open_stage_collab),
        ):
            r = cap.row(top=ROW_GAP)
            self.side_action_buttons.append(r.button(lbl, cb, width=SIDE_CONTENT_W))

    # -- View 3: Render History ----------------------------------------------
    def _build_history_views(self, main, side):
        s = self.page.scale
        card = self.history_card = main.add_card("Recent Takes (Last 20)", info=HISTORY_INFO)
        self.history_status = tk.StringVar(card.host, value="No recorded takes yet.")
        self.history_tree = ttk.Treeview(
            card.host,
            columns=("file", "fps", "codec", "size"),
            show="headings",
            height=6,
            selectmode="browse",
            style="Kit.Treeview",
        )
        self.history_tree.heading("file", text="Output file", anchor="w")
        self.history_tree.heading("fps", text="FPS", anchor="e")
        self.history_tree.heading("codec", text="Codec", anchor="w")
        self.history_tree.heading("size", text="Resolution", anchor="e")
        self.history_tree.column("file", width=px(s, 250), minwidth=px(s, 140), stretch=True, anchor="w")
        self.history_tree.column("fps", width=px(s, 68), minwidth=px(s, 52), stretch=False, anchor="e")
        self.history_tree.column("codec", width=px(s, 130), minwidth=px(s, 84), stretch=False, anchor="w")
        self.history_tree.column("size", width=px(s, 118), minwidth=px(s, 84), stretch=False, anchor="e")
        self.history_tree.bind("<<TreeviewSelect>>", lambda _e: self._sync_history_detail())
        self.history_tree.bind("<Double-Button-1>", lambda _e: self._on_recall_take())
        card.block(self.history_tree, top=4, height=224)
        hrow = card.row(top=10)
        hrow.label(textvariable=self.history_status, tone="dim")
        hrow.push()
        self.refresh_history_button = hrow.button("Refresh", self.refresh_history, width=88)

        detail = self.history_detail_card = side.add_card("Take Details", edge="card_edge_pinned")
        self.history_sel_file = tk.StringVar(detail.host, value="None selected")
        self.history_sel_format = tk.StringVar(detail.host, value="—")
        self.history_sel_passes = tk.StringVar(detail.host, value="—")
        self.history_sel_meta = tk.StringVar(
            detail.host, value="Select a take to recall its Export settings or open its folder."
        )
        for idx, (lbl, var) in enumerate((
            ("File", self.history_sel_file),
            ("Format", self.history_sel_format),
            ("Passes", self.history_sel_passes),
        )):
            drow = detail.row(top=0 if idx == 0 else ROW_GAP, height=18)
            drow.label(lbl, width=SIDE_LABEL_W, tone="muted")
            drow.gap(8)
            drow.label(textvariable=var, width=SIDE_VALUE_W, tone="text")
        detail.text(textvariable=self.history_sel_meta, top=10, tone="dim", wrap=True)
        act_row = detail.row(top=14)
        self.recall_take_button = act_row.button("Recall Settings", self._on_recall_take, kind="primary", width=124)
        act_row.gap(7)
        self.reveal_take_button = act_row.button("Reveal Folder", self._on_reveal_take, width=124)

    # -- Refresh & callbacks -------------------------------------------------
    def refresh_moments(self, *, status_override: str | None = None):
        query = self.moment_query.get().strip()
        try:
            rows = list(self._commands.search_moments(query, ""))
        except Exception as exc:
            self.moment_status.set(f"Catalog error: {exc}")
            return
        self._moment_rows = rows[:80]
        for iid in self.moment_tree.get_children():
            self.moment_tree.delete(iid)
        for idx, r in enumerate(self._moment_rows):
            demo = Path(str(r.get("demo_path") or "")).name or "demo"
            hero = str(r.get("hero") or "Hero")
            kind = str(r.get("kind") or "moment")
            label = str(r.get("label") or "").strip()
            event_text = f"{kind} · {label}" if label and label.lower() != kind.lower() else kind
            tick = int(r.get("tick") or 0)
            self.moment_tree.insert("", "end", iid=str(idx), values=(demo, hero, event_text, str(tick)))
        if status_override is not None:
            self.moment_status.set(status_override)
        else:
            self.moment_status.set(
                f"{len(self._moment_rows)} indexed moment(s) shown."
                if self._moment_rows else "No matching moments indexed yet."
            )
        if self._moment_rows:
            self.moment_tree.selection_set("0")
            self.moment_tree.focus("0")
        self._sync_moment_detail()

    def _selected_moment_index(self) -> int | None:
        sel = self.moment_tree.selection()
        if not sel:
            return None
        try:
            idx = int(sel[0])
        except ValueError:
            return None
        return idx if 0 <= idx < len(self._moment_rows) else None

    def _sync_moment_detail(self):
        idx = self._selected_moment_index()
        if idx is None:
            self.moment_sel_demo.set("None selected")
            self.moment_sel_hero.set("—")
            self.moment_sel_event.set("—")
            self.moment_sel_tick.set("—")
            self.moment_sel_meta.set("Select a moment from the catalog to inspect or jump.")
            return
        r = self._moment_rows[idx]
        demo = Path(str(r.get("demo_path") or "")).name or "demo"
        hero = str(r.get("hero") or "Hero")
        kind = str(r.get("kind") or "moment")
        tick = int(r.get("tick") or 0)
        match_id = str(r.get("match_id") or "").strip()
        label = str(r.get("label") or "").strip()
        self.moment_sel_demo.set(demo)
        self.moment_sel_hero.set(hero)
        self.moment_sel_event.set(kind)
        self.moment_sel_tick.set(str(tick))
        details = [part for part in (label, f"Match {match_id}" if match_id else "") if part]
        self.moment_sel_meta.set(" · ".join(details) if details else "Double-click or press Jump to open this replay.")

    def _on_index_folder(self):
        self._commands.index_replay_folder()

    def _on_jump_moment(self):
        idx = self._selected_moment_index()
        if idx is not None:
            self._commands.jump_to_moment(self._moment_rows[idx])

    def refresh_history(self):
        try:
            rows = list(self._commands.load_render_history())
        except Exception as exc:
            self.history_status.set(f"History error: {exc}")
            return
        self._history_rows = rows[:20]
        for iid in self.history_tree.get_children():
            self.history_tree.delete(iid)
        for idx, r in enumerate(self._history_rows):
            out = Path(str(r.get("output_path") or "")).name or "render"
            fps = int(round(float(r.get("fps") or 60)))
            codec = str(r.get("codec") or "h264")
            w = int(r.get("width") or 1920)
            h = int(r.get("height") or 1080)
            self.history_tree.insert("", "end", iid=str(idx), values=(out, f"{fps} fps", codec, f"{w}×{h}"))
        self.history_status.set(
            f"{len(self._history_rows)} recent take(s)."
            if self._history_rows else "No recorded takes yet."
        )
        if self._history_rows:
            self.history_tree.selection_set("0")
            self.history_tree.focus("0")
        self._sync_history_detail()

    def _selected_history_index(self) -> int | None:
        sel = self.history_tree.selection()
        if not sel:
            return None
        try:
            idx = int(sel[0])
        except ValueError:
            return None
        return idx if 0 <= idx < len(self._history_rows) else None

    def _sync_history_detail(self):
        idx = self._selected_history_index()
        if idx is None:
            self.history_sel_file.set("None selected")
            self.history_sel_format.set("—")
            self.history_sel_passes.set("—")
            self.history_sel_meta.set("Select a take to recall its Export settings or open its folder.")
            return
        r = self._history_rows[idx]
        out_path = str(r.get("output_path") or "")
        out = Path(out_path).name or "render"
        fps = int(round(float(r.get("fps") or 60)))
        codec = str(r.get("codec") or "h264")
        w = int(r.get("width") or 1920)
        h = int(r.get("height") or 1080)
        passes = r.get("passes") or ()
        pass_text = ", ".join(str(p) for p in passes) if passes else "Color"
        self.history_sel_file.set(out)
        self.history_sel_format.set(f"{fps} fps · {codec} · {w}×{h}")
        self.history_sel_passes.set(pass_text)
        self.history_sel_meta.set(out_path or "Recall Settings restores FPS, codec, and passes onto Export.")

    def _on_recall_take(self):
        idx = self._selected_history_index()
        if idx is not None:
            self._commands.recall_render_take(self._history_rows[idx])

    def _on_reveal_take(self):
        idx = self._selected_history_index()
        if idx is not None:
            self._commands.reveal_render_take(self._history_rows[idx])
