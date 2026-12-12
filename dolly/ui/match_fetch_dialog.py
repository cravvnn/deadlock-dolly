"""Kara-styled modal dialog for fetching a Deadlock replay by Match ID."""
from __future__ import annotations

import threading
import tkinter as tk
from tkinter import ttk

from .. import replay_fetch, ui_theme
from . import fonts
from .chrome import style_title_bar
from .scale import display_scale, px


def _format_mb(num_bytes: int) -> str:
    return f"{num_bytes / (1024 * 1024):.1f} MB"


def open_match_fetch_dialog(
    parent: tk.Misc,
    *,
    game_path: str | None = None,
    replay_folder: str | None = None,
    on_fetched=None,
) -> replay_fetch.ReplayFetchResult | None:
    """Open the Kara-styled Match-ID replay fetcher modal.

    Returns the :class:`dolly.replay_fetch.ReplayFetchResult` on success, or
    ``None`` when cancelled or closed.
    """
    tokens = ui_theme.TOKENS
    dialog = tk.Toplevel(parent)
    style_title_bar(dialog)
    dialog.title("Fetch Replay by Match ID")
    dialog.configure(bg=tokens["bg"])
    dialog.resizable(False, False)
    dialog.transient(parent)

    scale = display_scale(parent.tk)
    dp = lambda value: px(scale, value)  # noqa: E731
    wrap = dp(426)

    cancel_event = threading.Event()
    state: dict[str, object] = {"busy": False, "result": None}

    def close_dialog() -> None:
        cancel_event.set()
        if not dialog.winfo_exists():
            return
        try:
            dialog.grab_release()
        except tk.TclError:
            pass
        dialog.destroy()

    dialog.protocol("WM_DELETE_WINDOW", close_dialog)

    body = ttk.Frame(dialog, padding=dp((24, 22, 24, 20)))
    body.pack(fill="both", expand=True)

    tk.Label(
        body, text="Fetch Replay by Match ID", bg=tokens["bg"], fg=tokens["text"],
        font=fonts.font(dialog, "page_title"), anchor="w",
    ).pack(fill="x", pady=dp((0, 15)))

    card = ttk.Frame(body, style="Rounded.Card.TFrame", padding=dp(20))
    card.pack(fill="both", expand=True)
    card.columnconfigure(0, weight=1)

    tk.Label(
        card, text="REPLAY FETCHER · LOCAL FIRST", bg=tokens["panel"], fg=tokens["muted"],
        font=fonts.font(dialog, "small"), anchor="w",
    ).grid(row=0, column=0, sticky="w")

    ttk.Label(
        card, text="Paste a Deadlock Match ID", style="CardTitle.TLabel",
    ).grid(row=1, column=0, sticky="w", pady=dp((6, 8)))

    ttk.Label(
        card,
        text=(
            "Dolly checks your local replay folders first, then resolves the match "
            "salt and extracts a read-only .dem ready for Replay Mode."
        ),
        style="Card.TLabel",
        wraplength=wrap,
        justify="left",
    ).grid(row=2, column=0, sticky="w")

    match_id_var = tk.StringVar(dialog)
    entry_row = ttk.Frame(card, style="Card.TFrame")
    entry_row.grid(row=3, column=0, sticky="ew", pady=dp((14, 0)))
    entry_row.columnconfigure(0, weight=1)
    match_entry = ttk.Entry(entry_row, textvariable=match_id_var, style="Stage.Card.TEntry")
    match_entry.grid(row=0, column=0, sticky="ew")

    progress_frame = ttk.Frame(card, style="Card.TFrame")
    progress_frame.columnconfigure(0, weight=1)
    status_var = tk.StringVar(dialog)
    ttk.Label(
        progress_frame, textvariable=status_var, style="CardMuted.TLabel",
        wraplength=wrap, justify="left",
    ).grid(row=0, column=0, sticky="w")
    progress_bar = ttk.Progressbar(progress_frame, mode="indeterminate", maximum=100)
    progress_bar.grid(row=1, column=0, sticky="ew", pady=dp((8, 0)))

    error_var = tk.StringVar(dialog)
    error_label = tk.Label(
        card, textvariable=error_var, bg=tokens["panel"], fg=tokens["warn"],
        font=fonts.font(dialog, "small"), wraplength=wrap, justify="left", anchor="w",
    )

    actions = ttk.Frame(body)
    actions.pack(fill="x", pady=dp((22, 0)))
    right_buttons = ttk.Frame(actions)
    right_buttons.pack(side="right")

    cancel_btn = ttk.Button(right_buttons, text="Cancel", style="TButton", command=close_dialog)
    cancel_btn.pack(side="left")
    fetch_btn = ttk.Button(right_buttons, text="Fetch Replay", style="Primary.TButton")
    fetch_btn.pack(side="left", padx=dp((10, 0)))

    def _safe_after(callback) -> None:
        try:
            if dialog.winfo_exists():
                dialog.after(0, callback)
        except tk.TclError:
            pass

    def _recenter() -> None:
        try:
            if not dialog.winfo_exists():
                return
            dialog.update_idletasks()
            w, h = dialog.winfo_reqwidth(), dialog.winfo_reqheight()
            x = parent.winfo_rootx() + max(0, (parent.winfo_width() - w) // 2)
            y = parent.winfo_rooty() + max(0, (parent.winfo_height() - h) // 2)
            dialog.geometry(f"+{x}+{y}")
        except tk.TclError:
            pass

    def _set_busy(busy: bool, message: str = "") -> None:
        state["busy"] = busy
        match_entry.configure(state="disabled" if busy else "normal")
        fetch_btn.configure(state="disabled" if busy else "normal")
        if busy:
            error_label.grid_forget()
            error_var.set("")
            status_var.set(message)
            progress_frame.grid(row=4, column=0, sticky="ew", pady=dp((14, 0)))
            progress_bar.configure(mode="indeterminate")
            progress_bar.start(12)
        else:
            try:
                progress_bar.stop()
            except tk.TclError:
                pass
            progress_frame.grid_forget()
        _recenter()

    def _show_error(message: str) -> None:
        _set_busy(False)
        error_var.set(message)
        error_label.grid(row=5, column=0, sticky="ew", pady=dp((12, 0)))
        _recenter()

    def _start_fetch(*_args) -> None:
        if state["busy"]:
            return
        raw = match_id_var.get().strip()
        try:
            match_id = replay_fetch.parse_match_id(raw)
        except replay_fetch.InvalidMatchIdError as exc:
            _show_error(str(exc))
            return

        cancel_event.clear()
        _set_busy(True, f"Checking local replays and resolving match {match_id}...")
        search_dirs = [replay_folder] if replay_folder and replay_folder.strip() else []
        dest_dir = replay_folder.strip() if replay_folder and replay_folder.strip() else None

        def on_progress(downloaded: int, total: int | None) -> None:
            def update() -> None:
                if not dialog.winfo_exists() or not state["busy"]:
                    return
                if total and total > 0:
                    pct = min(100.0, (downloaded / total) * 100.0)
                    progress_bar.stop()
                    progress_bar.configure(mode="determinate", value=pct)
                    status_var.set(
                        f"Downloading match {match_id}... {_format_mb(downloaded)} / {_format_mb(total)}"
                    )
                else:
                    status_var.set(f"Downloading match {match_id}... {_format_mb(downloaded)}")
            _safe_after(update)

        def worker() -> None:
            try:
                result = replay_fetch.fetch_match_replay(
                    match_id,
                    search_dirs=search_dirs,
                    game_path=game_path,
                    destination_dir=dest_dir,
                    cancel_check=cancel_event.is_set,
                    progress_callback=on_progress,
                )
            except replay_fetch.ReplayFetchCancelledError:
                _safe_after(lambda: _set_busy(False))
                return
            except Exception as exc:  # noqa: BLE001
                _safe_after(lambda msg=str(exc): _show_error(msg))
                return

            def finish() -> None:
                state["result"] = result
                if callable(on_fetched):
                    on_fetched(result)
                close_dialog()
            _safe_after(finish)

        threading.Thread(target=worker, daemon=True, name="dolly-match-fetch").start()

    fetch_btn.configure(command=_start_fetch)
    match_entry.bind("<Return>", _start_fetch)
    dialog.bind("<Escape>", lambda _e: close_dialog())

    _recenter()
    match_entry.focus_set()
    try:
        dialog.grab_set()
        dialog.wait_window()
    except tk.TclError:
        pass
    return state["result"]  # type: ignore[return-value]
