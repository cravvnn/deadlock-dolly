"""Desktop Export page collapsible Render Queue card (Drop 3: C4-3).

Keeps Tkinter layout isolated from ``dolly/render_queue.py`` (pure WAL engine)
and mirrors every action cleanly into the shared ``DLYQUE01`` bridge state.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
import tkinter as tk
from tkinter import ttk

from ..render_queue import RenderQueueEngine


@dataclass(frozen=True)
class RenderQueueUiActions:
    add_current: Callable[[], object]
    load_manifest: Callable[[], object]
    save_manifest: Callable[[], object]
    start_or_resume: Callable[[], object]
    pause: Callable[[], object]
    retry_failed: Callable[[], object]
    cancel_all: Callable[[], object]
    move_up: Callable[[str], object]
    move_down: Callable[[str], object]
    skip_item: Callable[[str], object]
    retry_item: Callable[[str], object]
    remove_item: Callable[[str], object]


class RenderQueueCard:
    def __init__(self, card, actions: RenderQueueUiActions) -> None:
        self.card = card
        self.actions = actions
        self.status_var = tk.StringVar(card.host, value="Queue idle (0 shots).")
        self.crash_var = tk.StringVar(card.host, value="")

        row = card.row()
        self.add_btn = row.button("+ Add current shot", actions.add_current, kind="primary", width="fill")
        row.gap(8)
        self.load_btn = row.button("Load queue…", actions.load_manifest, width="fill")
        row.gap(8)
        self.save_btn = row.button("Save queue…", actions.save_manifest, width="fill")

        self.crash_banner = card.text(textvariable=self.crash_var, top=6)
        self.crash_banner.set_visible(False)

        row2 = card.row(top=8)
        self.start_btn = row2.button("Start / Resume", actions.start_or_resume, width="fill")
        row2.gap(8)
        self.pause_btn = row2.button("Pause", actions.pause, width="fill")
        row2.gap(8)
        self.retry_btn = row2.button("Retry failed", actions.retry_failed, width="fill")
        row2.gap(8)
        self.cancel_btn = row2.button("Cancel all", actions.cancel_all, width="fill")

        card.row(top=10, height=18).label(textvariable=self.status_var, tone="dim")

        self.tree, _ = card.treeview(
            (("state", "Status", 110, 80, False, "w"),
             ("detail", "Shot & passes", 420, 180, True, "w")),
            height=5,
            block_height=168,
            top=8,
            selectmode="browse",
        )

        row3 = card.row(top=10)
        row3.button("Up", lambda: self._on_selected(actions.move_up), width="fill")
        row3.gap(6)
        row3.button("Down", lambda: self._on_selected(actions.move_down), width="fill")
        row3.gap(6)
        row3.button("Skip", lambda: self._on_selected(actions.skip_item), width="fill")
        row3.gap(6)
        row3.button("Retry", lambda: self._on_selected(actions.retry_item), width="fill")
        row3.gap(6)
        row3.button("Remove", lambda: self._on_selected(actions.remove_item), width="fill")

    def _on_selected(self, fn: Callable[[str], object]) -> None:
        sel = self.tree.selection()
        if sel:
            fn(str(sel[0]))

    def refresh(self, engine: RenderQueueEngine | None) -> None:
        if engine is None:
            self.status_var.set("Queue idle (0 shots).")
            self.crash_banner.set_visible(False)
            for item in self.tree.get_children():
                self.tree.delete(item)
            return

        snap = engine.to_wire_snapshot()
        self.status_var.set(f"{snap.queue_state.replace('_', ' ').title()} · {snap.status_line}")
        if engine.status == "paused_after_crash":
            self.crash_var.set(
                "Previous render queue was interrupted. Partial files were cleaned; "
                "click Start / Resume or Retry failed when ready."
            )
            self.crash_banner.set_visible(True)
        else:
            self.crash_banner.set_visible(False)

        selected = set(self.tree.selection())
        for item in self.tree.get_children():
            self.tree.delete(item)
        for iid in engine.order:
            spec = engine.specs[iid]
            st = engine.items[iid]
            pct = f" ({int(round(st.checkpoint.fraction * 100))}%)" if st.status == "running" else ""
            self.tree.insert(
                "",
                "end",
                iid=iid,
                values=(st.status + pct, f"{spec.shot_name} · {spec.short_summary()}"),
            )
            if iid in selected:
                self.tree.selection_add(iid)
