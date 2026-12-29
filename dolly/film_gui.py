"""Kara-styled Desktop Film Strip panel for Multi-Shot `.dlyfilm` workflows (Drop 5: C4-6).

Uses Dolly's ``ui_theme.TOKENS`` (Dolly Blue palette) and pure Tkinter/ttk
widgets with zero PIL/Pillow dependencies. Connects cleanly to ``dolly.film``,
``dolly.film_export``, and coordinator 4-way hot-switching callbacks.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path
import tkinter as tk
from tkinter import filedialog, messagebox, ttk
from typing import Any

from . import film as film_mod
from . import film_export, ui_theme
from .film import (
    FILM_EXTENSION,
    FILM_PACK_EXTENSION,
    Film,
    FilmPreflightReport,
    FilmShot,
    VALID_TRANSITIONS,
    effective_duration_s,
    export_film_pack,
    import_film_pack,
    load_film,
    preflight_film,
    save_film,
)

T = ui_theme.TOKENS


@dataclass(frozen=True)
class FilmStripCallbacks:
    on_new_film: Callable[[], Film | None] | None = None
    on_load_film: Callable[[Path], Film | None] | None = None
    on_save_film: Callable[[Film, Path], object] | None = None
    on_add_current_shot: Callable[[Film], FilmShot | None] | None = None
    on_jump_to_shot: Callable[[FilmShot], object] | None = None
    on_queue_and_stitch: Callable[[Film, Path | None], object] | None = None
    on_export_edl_otio: Callable[[Film, Path | None], object] | None = None
    on_export_film_pack: Callable[[Film, Path], object] | None = None
    on_import_film_pack: Callable[[Path, Path], tuple[Film, Path] | None] | None = None
    on_film_changed: Callable[[Film, Path | None, FilmPreflightReport | None], object] | None = None


def _install_panel_styles(widget: tk.Misc) -> None:
    style = ttk.Style(widget)
    try:
        style.configure(
            "FilmStrip.Treeview",
            background=T["field"],
            foreground=T["text"],
            fieldbackground=T["field"],
            bordercolor=T["edge"],
            rowheight=26,
            font=(ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["body"]),
        )
        style.map(
            "FilmStrip.Treeview",
            background=[("selected", T["selected"])],
            foreground=[("selected", T["selected_ink"])],
        )
        style.configure(
            "FilmStrip.Treeview.Heading",
            background=T["panel_alt"],
            foreground=T["muted"],
            relief="flat",
            font=(ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["small"], "bold"),
        )
    except tk.TclError:
        pass


def _make_button(
    parent: tk.Misc,
    text: str,
    command: Callable[[], object],
    *,
    primary: bool = False,
    danger: bool = False,
) -> tk.Button:
    if primary:
        bg, active_bg, fg = T["accent"], T["accent_hover"], T["accent_ink"]
    elif danger:
        bg, active_bg, fg = T["button"], T["danger"], T["text"]
    else:
        bg, active_bg, fg = T["button"], T["button_hover"], T["text"]
    return tk.Button(
        parent,
        text=text,
        command=command,
        bg=bg,
        fg=fg,
        activebackground=active_bg,
        activeforeground=fg,
        disabledforeground=T["disabled_fg"],
        relief="flat",
        bd=0,
        highlightthickness=1,
        highlightbackground=T["edge"],
        highlightcolor=T["selected_edge"],
        padx=10,
        pady=5,
        cursor="hand2",
        font=(ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["body"]),
    )


class FilmStripPanel(tk.Frame):
    """Kara-styled desktop Film Strip panel for managing multi-shot `.dlyfilm` timelines."""

    def __init__(
        self,
        master: tk.Misc,
        *,
        film: Film | None = None,
        film_path: Path | None = None,
        callbacks: FilmStripCallbacks | None = None,
        staged_custom_map_fn: Callable[[], Any] | None = None,
    ) -> None:
        super().__init__(
            master,
            bg=T["panel"],
            highlightthickness=1,
            highlightbackground=T["edge"],
            padx=12,
            pady=10,
        )
        _install_panel_styles(self)
        self.callbacks = callbacks or FilmStripCallbacks()
        self._staged_custom_map_fn = staged_custom_map_fn
        self.film: Film = film if film is not None else Film(name="Untitled Film")
        self.film_path: Path | None = Path(film_path) if film_path is not None else None
        self.active_shot_id: str | None = None
        self.dirty: bool = False
        self.last_preflight: FilmPreflightReport | None = None

        self.title_var = tk.StringVar(self, value=self.film.name)
        self.summary_var = tk.StringVar(self, value="0 shots · 0.0s")
        self.badge_var = tk.StringVar(self, value="Empty")
        self.transition_var = tk.StringVar(self, value="cut")
        self.transition_dur_var = tk.StringVar(self, value="0.50")

        self._build_ui()
        self.refresh()

    def _build_ui(self) -> None:
        # Header: Film title + summary + preflight status badge
        header = tk.Frame(self, bg=T["panel"])
        header.pack(fill="x", pady=(0, 8))

        title_lbl = tk.Label(
            header,
            textvariable=self.title_var,
            bg=T["panel"],
            fg=T["strong"],
            font=(ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["card_title"], "bold"),
            anchor="w",
        )
        title_lbl.pack(side="left")

        summary_lbl = tk.Label(
            header,
            textvariable=self.summary_var,
            bg=T["panel"],
            fg=T["muted"],
            font=(ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["small"]),
            padx=10,
        )
        summary_lbl.pack(side="left")

        self.preflight_badge = tk.Label(
            header,
            textvariable=self.badge_var,
            bg=T["panel_alt"],
            fg=T["muted"],
            font=(ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["small"], "bold"),
            padx=8,
            pady=2,
        )
        self.preflight_badge.pack(side="right")

        # File & Add toolbar
        file_bar = tk.Frame(self, bg=T["panel"])
        file_bar.pack(fill="x", pady=(0, 8))

        self.new_btn = _make_button(file_bar, "New", self._on_new)
        self.new_btn.pack(side="left", padx=(0, 6))
        self.load_btn = _make_button(file_bar, "Load .dlyfilm…", self._on_load)
        self.load_btn.pack(side="left", padx=(0, 6))
        self.save_btn = _make_button(file_bar, "Save .dlyfilm…", self._on_save)
        self.save_btn.pack(side="left", padx=(0, 6))
        self.export_pack_btn = _make_button(file_bar, "Export Pack…", self._on_export_pack)
        self.export_pack_btn.pack(side="left", padx=(0, 6))
        self.import_pack_btn = _make_button(file_bar, "Import Pack…", self._on_import_pack)
        self.import_pack_btn.pack(side="left", padx=(0, 10))
        self.add_shot_btn = _make_button(
            file_bar, "+ Add Current Shot", self._on_add_current, primary=True
        )
        self.add_shot_btn.pack(side="right")

        # Ordered shot list
        list_wrap = tk.Frame(self, bg=T["field"], highlightthickness=1, highlightbackground=T["edge"])
        list_wrap.pack(fill="both", expand=True, pady=(0, 8))

        columns = ("mode", "label", "duration", "transition", "status")
        self.tree = ttk.Treeview(
            list_wrap,
            columns=columns,
            show="headings",
            height=4,
            selectmode="browse",
            style="FilmStrip.Treeview",
        )
        self.tree.heading("mode", text="Mode")
        self.tree.heading("label", text="Shot")
        self.tree.heading("duration", text="Dur")
        self.tree.heading("transition", text="Transition")
        self.tree.heading("status", text="Check")

        self.tree.column("mode", width=52, minwidth=46, stretch=False, anchor="center")
        self.tree.column("label", width=210, minwidth=120, stretch=True, anchor="w")
        self.tree.column("duration", width=64, minwidth=54, stretch=False, anchor="e")
        self.tree.column("transition", width=118, minwidth=90, stretch=False, anchor="w")
        self.tree.column("status", width=84, minwidth=68, stretch=False, anchor="center")

        yscroll = ttk.Scrollbar(list_wrap, orient="vertical", command=self.tree.yview)
        self.tree.configure(yscrollcommand=yscroll.set)
        self.tree.pack(side="left", fill="both", expand=True)
        yscroll.pack(side="right", fill="y")
        self.tree.bind("<<TreeviewSelect>>", self._on_tree_select)
        self.tree.bind("<Double-1>", lambda _e: self._on_jump())

        # Shot reorder / jump / transition controls
        edit_bar = tk.Frame(self, bg=T["panel"])
        edit_bar.pack(fill="x", pady=(0, 8))

        self.jump_btn = _make_button(edit_bar, "Jump to Shot", self._on_jump, primary=True)
        self.jump_btn.pack(side="left", padx=(0, 6))
        self.up_btn = _make_button(edit_bar, "Up", lambda: self._on_move(-1))
        self.up_btn.pack(side="left", padx=(0, 4))
        self.down_btn = _make_button(edit_bar, "Down", lambda: self._on_move(1))
        self.down_btn.pack(side="left", padx=(0, 8))

        tk.Label(
            edit_bar,
            text="Transition:",
            bg=T["panel"],
            fg=T["muted"],
            font=(ui_theme.FONT_FAMILY, ui_theme.FONT_SIZES["small"]),
        ).pack(side="left", padx=(0, 4))

        self.transition_combo = ttk.Combobox(
            edit_bar,
            textvariable=self.transition_var,
            values=VALID_TRANSITIONS,
            state="readonly",
            width=10,
        )
        self.transition_combo.pack(side="left", padx=(0, 4))

        self.transition_dur_entry = tk.Entry(
            edit_bar,
            textvariable=self.transition_dur_var,
            width=5,
            bg=T["field"],
            fg=T["text"],
            insertbackground=T["text"],
            relief="flat",
            highlightthickness=1,
            highlightbackground=T["edge"],
            font=(ui_theme.FONT_MONO, ui_theme.FONT_SIZES["body"]),
        )
        self.transition_dur_entry.pack(side="left", padx=(0, 4))

        self.transition_btn = _make_button(edit_bar, "Transition", self._on_apply_transition)
        self.transition_btn.pack(side="left", padx=(0, 6))

        self.remove_btn = _make_button(edit_bar, "Remove", self._on_remove, danger=True)
        self.remove_btn.pack(side="right")

        # Export actions bar
        export_bar = tk.Frame(self, bg=T["panel"])
        export_bar.pack(fill="x")

        self.queue_stitch_btn = _make_button(
            export_bar, "Queue & Stitch Film", self._on_queue_stitch, primary=True
        )
        self.queue_stitch_btn.pack(side="left", padx=(0, 8))
        self.export_edl_otio_btn = _make_button(
            export_bar, "Export .otio / .edl", self._on_export_edl_otio
        )
        self.export_edl_otio_btn.pack(side="left")

    def selected_shot_id(self) -> str | None:
        sel = self.tree.selection()
        return str(sel[0]) if sel else None

    def selected_shot(self) -> FilmShot | None:
        sid = self.selected_shot_id()
        return self.film.get_shot(sid) if sid else None

    def set_film(
        self,
        film: Film,
        *,
        film_path: Path | None = None,
        active_shot_id: str | None = None,
        dirty: bool = False,
        emit: bool = True,
    ) -> None:
        self.film = film
        self.film_path = Path(film_path) if film_path is not None else None
        self.active_shot_id = active_shot_id
        self.dirty = dirty
        self.refresh(emit=emit)

    def run_preflight(self) -> FilmPreflightReport:
        base_dir = self.film_path.parent if self.film_path is not None else None
        staged = self._staged_custom_map_fn() if callable(self._staged_custom_map_fn) else None
        self.last_preflight = preflight_film(self.film, base_dir=base_dir, staged_custom_map=staged)
        return self.last_preflight

    def refresh(self, *, emit: bool = True) -> None:
        report = self.run_preflight()
        missing_set = set(report.missing_shot_ids)
        dirty_mark = " *" if self.dirty else ""
        self.title_var.set(f"{self.film.name}{dirty_mark}")
        enabled_count = len(self.film.enabled_shots())
        self.summary_var.set(f"{enabled_count} shots · {self.film.total_duration_s():.2f}s · {self.film.fps}fps")

        if not self.film.shots:
            self.badge_var.set("No shots")
            self.preflight_badge.configure(bg=T["panel_alt"], fg=T["muted"])
        elif report.ok:
            self.badge_var.set("Preflight OK")
            self.preflight_badge.configure(bg=T["selected"], fg=T["selected_ink"])
        else:
            err_count = len(report.error_messages())
            self.badge_var.set(f"{err_count} issue{'s' if err_count != 1 else ''}")
            self.preflight_badge.configure(bg=T["warn_bg"], fg=T["danger"])

        prev_sel = self.selected_shot_id()
        for item in self.tree.get_children():
            self.tree.delete(item)

        for idx, shot in enumerate(self.film.shots):
            badge = "[S]" if shot.mode == "stage" else "[R]"
            active_prefix = "▶ " if shot.shot_id == self.active_shot_id else ""
            try:
                dur = f"{effective_duration_s(shot):.2f}s"
            except ValueError:
                dur = "err"
            if idx == 0 or shot.transition_in == "cut":
                trans_txt = "cut"
            else:
                trans_txt = f"{shot.transition_in} {shot.transition_duration_s:.2f}s"
            status_txt = "Missing" if shot.shot_id in missing_set else ("Disabled" if not shot.enabled else "OK")
            self.tree.insert(
                "",
                "end",
                iid=shot.shot_id,
                values=(badge, f"{active_prefix}{shot.label}", dur, trans_txt, status_txt),
            )
            if shot.shot_id == prev_sel:
                self.tree.selection_set(shot.shot_id)

        if emit and callable(self.callbacks.on_film_changed):
            try:
                self.callbacks.on_film_changed(self.film, self.film_path, report)
            except Exception:
                pass

    def _on_tree_select(self, _event=None) -> None:
        shot = self.selected_shot()
        if shot is None:
            return
        self.transition_var.set(shot.transition_in)
        self.transition_dur_var.set(
            f"{shot.transition_duration_s:.2f}" if shot.transition_in != "cut" else "0.50"
        )

    def _on_new(self) -> None:
        if callable(self.callbacks.on_new_film):
            new_film = self.callbacks.on_new_film()
            if new_film is not None:
                self.set_film(new_film, film_path=None, active_shot_id=None, dirty=False)
                return
        self.set_film(Film(name="Untitled Film"), film_path=None, active_shot_id=None, dirty=False)

    def _on_load(self) -> None:
        raw = filedialog.askopenfilename(
            title="Load Multi-Shot Film",
            filetypes=[("Dolly Film", f"*{FILM_EXTENSION}"), ("JSON files", "*.json"), ("All files", "*.*")],
            parent=self.winfo_toplevel(),
        )
        if not raw:
            return
        path = Path(raw)
        try:
            loaded = (
                self.callbacks.on_load_film(path)
                if callable(self.callbacks.on_load_film)
                else load_film(path)
            )
            if loaded is not None:
                self.set_film(loaded, film_path=path, active_shot_id=None, dirty=False)
        except Exception as exc:
            messagebox.showerror("Load Film", str(exc), parent=self.winfo_toplevel())

    def _on_save(self) -> None:
        initial = str(self.film_path) if self.film_path is not None else f"{self.film.name}{FILM_EXTENSION}"
        raw = filedialog.asksaveasfilename(
            title="Save Multi-Shot Film",
            initialfile=Path(initial).name,
            defaultextension=FILM_EXTENSION,
            filetypes=[("Dolly Film", f"*{FILM_EXTENSION}")],
            parent=self.winfo_toplevel(),
        )
        if not raw:
            return
        target = Path(raw)
        try:
            if callable(self.callbacks.on_save_film):
                self.callbacks.on_save_film(self.film, target)
            else:
                save_film(self.film, target)
            self.film_path = target
            self.dirty = False
            self.refresh()
        except Exception as exc:
            messagebox.showerror("Save Film", str(exc), parent=self.winfo_toplevel())

    def _on_export_pack(self) -> None:
        raw = filedialog.asksaveasfilename(
            title="Export Portable Film Pack",
            initialfile=f"{self.film.name}{FILM_PACK_EXTENSION}",
            defaultextension=FILM_PACK_EXTENSION,
            filetypes=[("Dolly Film Pack", f"*{FILM_PACK_EXTENSION}")],
            parent=self.winfo_toplevel(),
        )
        if not raw:
            return
        target = Path(raw)
        base_dir = self.film_path.parent if self.film_path is not None else None
        try:
            if callable(self.callbacks.on_export_film_pack):
                self.callbacks.on_export_film_pack(self.film, target)
            else:
                export_film_pack(self.film, target, base_dir=base_dir)
        except Exception as exc:
            messagebox.showerror("Export Film Pack", str(exc), parent=self.winfo_toplevel())

    def _on_import_pack(self) -> None:
        raw = filedialog.askopenfilename(
            title="Import Portable Film Pack",
            filetypes=[
                ("Dolly Film Pack", f"*{FILM_PACK_EXTENSION}"),
                ("ZIP archives", "*.zip"),
                ("All files", "*.*"),
            ],
            parent=self.winfo_toplevel(),
        )
        if not raw:
            return
        pack = Path(raw)
        dest_raw = filedialog.askdirectory(
            title="Choose Folder to Unpack Film Pack",
            initialdir=str(pack.parent),
            parent=self.winfo_toplevel(),
        )
        if not dest_raw:
            return
        extract_dir = Path(dest_raw)
        try:
            if callable(self.callbacks.on_import_film_pack):
                result = self.callbacks.on_import_film_pack(pack, extract_dir)
                if result is None:
                    return
                loaded, film_path = result
            else:
                loaded, film_path = import_film_pack(pack, extract_dir)
            self.set_film(loaded, film_path=film_path, active_shot_id=None, dirty=False)
        except Exception as exc:
            messagebox.showerror("Import Film Pack", str(exc), parent=self.winfo_toplevel())

    def _on_add_current(self) -> None:
        if not callable(self.callbacks.on_add_current_shot):
            return
        try:
            shot = self.callbacks.on_add_current_shot(self.film)
            if shot is not None:
                if self.film.get_shot(shot.shot_id) is None:
                    film_mod.add_shot(self.film, shot)
                self.active_shot_id = shot.shot_id
                self.dirty = True
                self.refresh()
                self.tree.selection_set(shot.shot_id)
        except Exception as exc:
            messagebox.showerror("Add Current Shot", str(exc), parent=self.winfo_toplevel())

    def _on_jump(self) -> None:
        shot = self.selected_shot()
        if shot is None:
            return
        self.active_shot_id = shot.shot_id
        if callable(self.callbacks.on_jump_to_shot):
            try:
                self.callbacks.on_jump_to_shot(shot)
            except Exception as exc:
                messagebox.showerror("Jump to Shot", str(exc), parent=self.winfo_toplevel())
        self.refresh()

    def _on_move(self, delta: int) -> None:
        sid = self.selected_shot_id()
        if not sid:
            return
        if film_mod.move_shot(self.film, sid, delta):
            self.dirty = True
            self.refresh()
            self.tree.selection_set(sid)

    def _on_apply_transition(self) -> None:
        sid = self.selected_shot_id()
        if not sid:
            return
        trans = self.transition_var.get().strip().lower() or "cut"
        if trans == "cut":
            dur = 0.0
        else:
            try:
                dur = float(self.transition_dur_var.get().strip())
            except ValueError:
                messagebox.showerror(
                    "Transition", "Enter a valid transition duration in seconds (0.05 to 5.0).",
                    parent=self.winfo_toplevel(),
                )
                return
        try:
            film_mod.update_shot(self.film, sid, transition_in=trans, transition_duration_s=dur)
            self.dirty = True
            self.refresh()
            self.tree.selection_set(sid)
        except Exception as exc:
            messagebox.showerror("Transition", str(exc), parent=self.winfo_toplevel())

    def _on_remove(self) -> None:
        sid = self.selected_shot_id()
        if not sid:
            return
        if film_mod.remove_shot(self.film, sid):
            if self.active_shot_id == sid:
                self.active_shot_id = None
            self.dirty = True
            self.refresh()

    def _on_queue_stitch(self) -> None:
        report = self.run_preflight()
        if not report.ok:
            messagebox.showerror(
                "Film Preflight Failed",
                "\n".join(report.error_messages()),
                parent=self.winfo_toplevel(),
            )
            self.refresh()
            return
        if callable(self.callbacks.on_queue_and_stitch):
            try:
                self.callbacks.on_queue_and_stitch(self.film, self.film_path)
            except Exception as exc:
                messagebox.showerror("Queue & Stitch Film", str(exc), parent=self.winfo_toplevel())

    def _on_export_edl_otio(self) -> None:
        if callable(self.callbacks.on_export_edl_otio):
            try:
                self.callbacks.on_export_edl_otio(self.film, self.film_path)
            except Exception as exc:
                messagebox.showerror("Export .otio / .edl", str(exc), parent=self.winfo_toplevel())
            return
        enabled = self.film.enabled_shots()
        if not enabled:
            messagebox.showwarning("Export .otio / .edl", "Add at least one enabled shot first.", parent=self.winfo_toplevel())
            return
        raw = filedialog.asksaveasfilename(
            title="Export .otio and .edl",
            initialfile=f"{self.film.name}.otio",
            defaultextension=".otio",
            filetypes=[("OpenTimelineIO", "*.otio")],
            parent=self.winfo_toplevel(),
        )
        if not raw:
            return
        dest = Path(raw)
        clip_paths = [Path(s.shot_path).with_suffix(".mp4") for s in enabled]
        try:
            film_export.export_otio(self.film, clip_paths, dest)
            film_export.export_edl(self.film, clip_paths, dest.with_suffix(".edl"))
        except Exception as exc:
            messagebox.showerror("Export .otio / .edl", str(exc), parent=self.winfo_toplevel())


class FilmStripCard:
    """Kara-native Film Sequence card embedded directly on ExportPage's KitCard."""

    def __init__(
        self,
        card,
        *,
        film: Film | None = None,
        film_path: Path | None = None,
        callbacks: FilmStripCallbacks | None = None,
        staged_custom_map_fn: Callable[[], str | None] | None = None,
    ) -> None:
        self.card = card
        self._host = card.host
        self.film: Film = film if film is not None else Film(name="Untitled Film")
        self.film_path: Path | None = Path(film_path) if film_path is not None else None
        self.callbacks: FilmStripCallbacks = callbacks or FilmStripCallbacks()
        self._staged_custom_map_fn = staged_custom_map_fn
        self.active_shot_id: str | None = None
        self.dirty: bool = False
        self.last_preflight: FilmPreflightReport | None = None

        self.title_var = tk.StringVar(self._host, value=self.film.name)
        self.summary_var = tk.StringVar(self._host, value="0 shots · 0.00s")
        self.badge_var = tk.StringVar(self._host, value="No shots")
        self.transition_var = tk.StringVar(self._host, value="cut")
        self.transition_dur_var = tk.StringVar(self._host, value="0.50")

        # Row 1: Film name + summary on left, preflight status right-aligned
        hdr = card.row(height=20)
        hdr.label(textvariable=self.title_var, tone="text")
        hdr.gap(10)
        hdr.label(textvariable=self.summary_var, tone="dim")
        hdr.push()
        self.preflight_badge = hdr.label(textvariable=self.badge_var, tone="dim")

        # Row 2: Full-width equal-balance file & add actions
        file_row = card.row(top=8)
        self.add_shot_btn = file_row.button(
            "+ Add current shot", self._on_add_current, kind="primary", width="fill"
        )
        file_row.gap(8)
        self.new_btn = file_row.button("New", self._on_new, width="fill")
        file_row.gap(8)
        self.load_btn = file_row.button("Load .dlyfilm…", self._on_load, width="fill")
        file_row.gap(8)
        self.save_btn = file_row.button("Save .dlyfilm…", self._on_save, width="fill")

        pack_row = card.row(top=6)
        self.export_pack_btn = pack_row.button("Export Pack…", self._on_export_pack, width="fill")
        pack_row.gap(8)
        self.import_pack_btn = pack_row.button("Import Pack…", self._on_import_pack, width="fill")

        # Ordered shot list using Kara's native card.treeview
        self.tree, _ = card.treeview(
            (
                ("mode", "Mode", 52, 46, False, "center"),
                ("label", "Shot", 200, 110, True, "w"),
                ("duration", "Dur", 60, 52, False, "e"),
                ("transition", "Transition", 104, 82, False, "w"),
                ("status", "Check", 72, 60, False, "center"),
            ),
            height=4,
            block_height=148,
            top=8,
            selectmode="browse",
        )
        self.tree.bind("<<TreeviewSelect>>", self._on_tree_select)
        self.tree.bind("<Double-1>", lambda _e: self._on_jump())

        # Row 3: Shot transport & reorder controls balanced edge-to-edge
        shot_row = card.row(top=8)
        self.jump_btn = shot_row.button("Jump to shot", self._on_jump, kind="primary", width="fill")
        shot_row.gap(8)
        self.up_btn = shot_row.button("Up", lambda: self._on_move(-1), width="fill")
        shot_row.gap(6)
        self.down_btn = shot_row.button("Down", lambda: self._on_move(1), width="fill")
        shot_row.gap(6)
        self.remove_btn = shot_row.button("Remove", self._on_remove, width="fill")

        # Row 4: Clean transition editor aligned across full card width
        tr_row = card.row(top=8)
        tr_row.label("Transition", width=68)
        tr_row.gap(8)
        self.transition_combo = tr_row.combo(
            self.transition_var, VALID_TRANSITIONS, width="fill", state="readonly"
        )
        tr_row.gap(8)
        self.transition_dur_entry = tr_row.entry(self.transition_dur_var, width=58)
        tr_row.gap(8)
        self.transition_btn = tr_row.button("Apply", self._on_apply_transition)

        # Row 5: Full-width 50/50 export bar
        exp_row = card.row(top=10)
        self.queue_stitch_btn = exp_row.button(
            "Queue & stitch film", self._on_queue_stitch, kind="primary", width="fill"
        )
        exp_row.gap(8)
        self.export_edl_otio_btn = exp_row.button(
            "Export .otio / .edl", self._on_export_edl_otio, width="fill"
        )

        self.refresh(emit=False)

    def _parent_window(self):
        return self._host.winfo_toplevel()

    def selected_shot_id(self) -> str | None:
        sel = self.tree.selection()
        return str(sel[0]) if sel else None

    def selected_shot(self) -> FilmShot | None:
        sid = self.selected_shot_id()
        return self.film.get_shot(sid) if sid else None

    def set_film(
        self,
        film: Film,
        *,
        film_path: Path | None = None,
        active_shot_id: str | None = None,
        dirty: bool = False,
        emit: bool = True,
    ) -> None:
        self.film = film
        self.film_path = Path(film_path) if film_path is not None else None
        self.active_shot_id = active_shot_id
        self.dirty = dirty
        self.refresh(emit=emit)

    def run_preflight(self) -> FilmPreflightReport:
        base_dir = self.film_path.parent if self.film_path is not None else None
        staged = self._staged_custom_map_fn() if callable(self._staged_custom_map_fn) else None
        self.last_preflight = preflight_film(self.film, base_dir=base_dir, staged_custom_map=staged)
        return self.last_preflight

    def refresh(self, *, emit: bool = True) -> None:
        report = self.run_preflight()
        missing_set = set(report.missing_shot_ids)
        dirty_mark = " *" if self.dirty else ""
        self.title_var.set(f"{self.film.name}{dirty_mark}")
        enabled_count = len(self.film.enabled_shots())
        self.summary_var.set(f"{enabled_count} shots · {self.film.total_duration_s():.2f}s · {self.film.fps}fps")

        if not self.film.shots:
            self.badge_var.set("No shots")
        elif report.ok:
            self.badge_var.set("Preflight OK")
        else:
            err_count = len(report.error_messages())
            self.badge_var.set(f"{err_count} issue{'s' if err_count != 1 else ''}")

        prev_sel = self.selected_shot_id()
        for item in self.tree.get_children():
            self.tree.delete(item)

        for idx, shot in enumerate(self.film.shots):
            badge = "[S]" if shot.mode == "stage" else "[R]"
            active_prefix = "▶ " if shot.shot_id == self.active_shot_id else ""
            try:
                dur = f"{effective_duration_s(shot):.2f}s"
            except ValueError:
                dur = "err"
            if idx == 0 or shot.transition_in == "cut":
                trans_txt = "cut"
            else:
                trans_txt = f"{shot.transition_in} {shot.transition_duration_s:.2f}s"
            status_txt = "Missing" if shot.shot_id in missing_set else ("Disabled" if not shot.enabled else "OK")
            self.tree.insert(
                "",
                "end",
                iid=shot.shot_id,
                values=(badge, f"{active_prefix}{shot.label}", dur, trans_txt, status_txt),
            )
            if shot.shot_id == prev_sel:
                self.tree.selection_set(shot.shot_id)

        if emit and callable(self.callbacks.on_film_changed):
            try:
                self.callbacks.on_film_changed(self.film, self.film_path, report)
            except Exception:
                pass

    def _on_tree_select(self, _event=None) -> None:
        shot = self.selected_shot()
        if shot is None:
            return
        self.transition_var.set(shot.transition_in)
        self.transition_dur_var.set(
            f"{shot.transition_duration_s:.2f}" if shot.transition_in != "cut" else "0.50"
        )

    def _on_new(self) -> None:
        if callable(self.callbacks.on_new_film):
            new_film = self.callbacks.on_new_film()
            if new_film is not None:
                self.set_film(new_film, film_path=None, active_shot_id=None, dirty=False)
                return
        self.set_film(Film(name="Untitled Film"), film_path=None, active_shot_id=None, dirty=False)

    def _on_load(self) -> None:
        raw = filedialog.askopenfilename(
            title="Load Multi-Shot Film",
            filetypes=[("Dolly Film", f"*{FILM_EXTENSION}"), ("JSON files", "*.json"), ("All files", "*.*")],
            parent=self._parent_window(),
        )
        if not raw:
            return
        path = Path(raw)
        try:
            loaded = (
                self.callbacks.on_load_film(path)
                if callable(self.callbacks.on_load_film)
                else load_film(path)
            )
            if loaded is not None:
                self.set_film(loaded, film_path=path, active_shot_id=None, dirty=False)
        except Exception as exc:
            messagebox.showerror("Load Film", str(exc), parent=self._parent_window())

    def _on_save(self) -> None:
        initial = str(self.film_path) if self.film_path is not None else f"{self.film.name}{FILM_EXTENSION}"
        raw = filedialog.asksaveasfilename(
            title="Save Multi-Shot Film",
            initialfile=Path(initial).name,
            defaultextension=FILM_EXTENSION,
            filetypes=[("Dolly Film", f"*{FILM_EXTENSION}")],
            parent=self._parent_window(),
        )
        if not raw:
            return
        target = Path(raw)
        try:
            if callable(self.callbacks.on_save_film):
                self.callbacks.on_save_film(self.film, target)
            else:
                save_film(self.film, target)
            self.film_path = target
            self.dirty = False
            self.refresh()
        except Exception as exc:
            messagebox.showerror("Save Film", str(exc), parent=self._parent_window())

    def _on_export_pack(self) -> None:
        raw = filedialog.asksaveasfilename(
            title="Export Portable Film Pack",
            initialfile=f"{self.film.name}{FILM_PACK_EXTENSION}",
            defaultextension=FILM_PACK_EXTENSION,
            filetypes=[("Dolly Film Pack", f"*{FILM_PACK_EXTENSION}")],
            parent=self._parent_window(),
        )
        if not raw:
            return
        target = Path(raw)
        base_dir = self.film_path.parent if self.film_path is not None else None
        try:
            if callable(self.callbacks.on_export_film_pack):
                self.callbacks.on_export_film_pack(self.film, target)
            else:
                export_film_pack(self.film, target, base_dir=base_dir)
        except Exception as exc:
            messagebox.showerror("Export Film Pack", str(exc), parent=self._parent_window())

    def _on_import_pack(self) -> None:
        raw = filedialog.askopenfilename(
            title="Import Portable Film Pack",
            filetypes=[
                ("Dolly Film Pack", f"*{FILM_PACK_EXTENSION}"),
                ("ZIP archives", "*.zip"),
                ("All files", "*.*"),
            ],
            parent=self._parent_window(),
        )
        if not raw:
            return
        pack = Path(raw)
        dest_raw = filedialog.askdirectory(
            title="Choose Folder to Unpack Film Pack",
            initialdir=str(pack.parent),
            parent=self._parent_window(),
        )
        if not dest_raw:
            return
        extract_dir = Path(dest_raw)
        try:
            if callable(self.callbacks.on_import_film_pack):
                result = self.callbacks.on_import_film_pack(pack, extract_dir)
                if result is None:
                    return
                loaded, film_path = result
            else:
                loaded, film_path = import_film_pack(pack, extract_dir)
            self.set_film(loaded, film_path=film_path, active_shot_id=None, dirty=False)
        except Exception as exc:
            messagebox.showerror("Import Film Pack", str(exc), parent=self._parent_window())

    def _on_add_current(self) -> None:
        if not callable(self.callbacks.on_add_current_shot):
            return
        try:
            shot = self.callbacks.on_add_current_shot(self.film)
            if shot is not None:
                if self.film.get_shot(shot.shot_id) is None:
                    film_mod.add_shot(self.film, shot)
                self.active_shot_id = shot.shot_id
                self.dirty = True
                self.refresh()
                self.tree.selection_set(shot.shot_id)
        except Exception as exc:
            messagebox.showerror("Add Current Shot", str(exc), parent=self._parent_window())

    def _on_jump(self) -> None:
        shot = self.selected_shot()
        if shot is None:
            return
        self.active_shot_id = shot.shot_id
        if callable(self.callbacks.on_jump_to_shot):
            try:
                self.callbacks.on_jump_to_shot(shot)
            except Exception as exc:
                messagebox.showerror("Jump to Shot", str(exc), parent=self._parent_window())
        self.refresh()

    def _on_move(self, delta: int) -> None:
        sid = self.selected_shot_id()
        if not sid:
            return
        if film_mod.move_shot(self.film, sid, delta):
            self.dirty = True
            self.refresh()
            self.tree.selection_set(sid)

    def _on_apply_transition(self) -> None:
        sid = self.selected_shot_id()
        if not sid:
            return
        trans = self.transition_var.get().strip().lower() or "cut"
        if trans == "cut":
            dur = 0.0
        else:
            try:
                dur = float(self.transition_dur_var.get().strip())
            except ValueError:
                messagebox.showerror(
                    "Transition", "Enter a valid transition duration in seconds (0.05 to 5.0).",
                    parent=self._parent_window(),
                )
                return
        try:
            idx = next(i for i, sh in enumerate(self.film.shots) if sh.shot_id == sid)
            prev_sh = self.film.shots[idx - 1] if idx > 0 else None
            cur_sh = self.film.shots[idx]
            if trans != "cut" and prev_sh is not None:
                dur = film_mod.clamp_transition_duration_s(prev_sh, cur_sh, dur)
                if dur <= 0.0:
                    trans = "cut"
            film_mod.update_shot(self.film, sid, transition_in=trans, transition_duration_s=dur)
            self.dirty = True
            self.refresh()
            self.tree.selection_set(sid)
        except Exception as exc:
            messagebox.showerror("Transition", str(exc), parent=self._parent_window())

    def _on_remove(self) -> None:
        sid = self.selected_shot_id()
        if not sid:
            return
        if film_mod.remove_shot(self.film, sid):
            if self.active_shot_id == sid:
                self.active_shot_id = None
            self.dirty = True
            self.refresh()

    def _on_queue_stitch(self) -> None:
        report = self.run_preflight()
        if not report.ok:
            messagebox.showerror(
                "Film Preflight Failed",
                "\n".join(report.error_messages()),
                parent=self._parent_window(),
            )
            self.refresh()
            return
        if callable(self.callbacks.on_queue_and_stitch):
            try:
                self.callbacks.on_queue_and_stitch(self.film, self.film_path)
            except Exception as exc:
                messagebox.showerror("Queue & Stitch Film", str(exc), parent=self._parent_window())

    def _on_export_edl_otio(self) -> None:
        if callable(self.callbacks.on_export_edl_otio):
            try:
                self.callbacks.on_export_edl_otio(self.film, self.film_path)
            except Exception as exc:
                messagebox.showerror("Export .otio / .edl", str(exc), parent=self._parent_window())
            return
        enabled = self.film.enabled_shots()
        if not enabled:
            messagebox.showwarning("Export .otio / .edl", "Add at least one enabled shot first.", parent=self._parent_window())
            return
        raw = filedialog.asksaveasfilename(
            title="Export .otio and .edl",
            initialfile=f"{self.film.name}.otio",
            defaultextension=".otio",
            filetypes=[("OpenTimelineIO", "*.otio")],
            parent=self._parent_window(),
        )
        if not raw:
            return
        dest = Path(raw)
        clip_paths = [Path(s.shot_path).with_suffix(".mp4") for s in enabled]
        try:
            film_export.export_otio(self.film, clip_paths, dest)
            film_export.export_edl(self.film, clip_paths, dest.with_suffix(".edl"))
        except Exception as exc:
            messagebox.showerror("Export .otio / .edl", str(exc), parent=self._parent_window())


__all__ = (
    "FilmStripCallbacks",
    "FilmStripCard",
    "FilmStripPanel",
)
