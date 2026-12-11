"""Kara-styled modal dialog for the optional 1-click pre-winter map download.

Isolated beside :mod:`dolly.seasonal_map` so the entire seasonal-snow feature
can be removed cleanly once Valve retires the winter map.
"""
from __future__ import annotations

import threading
import tkinter as tk
from tkinter import ttk

from .. import seasonal_map, ui_theme
from . import fonts
from .chrome import style_title_bar
from .scale import display_scale, px


def _qr_photo(widget: tk.Misc, matrix: list[list[bool]], *, target_px: int) -> tk.PhotoImage:
    """Render a boolean QR matrix into a crisp black-on-white Tk PhotoImage."""
    size = len(matrix)
    quiet = 3
    total_modules = size + quiet * 2
    cell = max(2, target_px // total_modules)
    img_size = total_modules * cell
    photo = tk.PhotoImage(master=widget, width=img_size, height=img_size)
    photo.put("#ffffff", to=(0, 0, img_size, img_size))
    for r, row in enumerate(matrix):
        y0 = (r + quiet) * cell
        y1 = y0 + cell
        c = 0
        while c < size:
            if row[c]:
                start = c
                while c < size and row[c]:
                    c += 1
                x0 = (start + quiet) * cell
                x1 = (c + quiet) * cell
                photo.put("#000000", to=(x0, y0, x1, y1))
            else:
                c += 1
    return photo


def _format_size(num_bytes: int) -> str:
    if num_bytes <= 0:
        return "0 MB"
    gb = num_bytes / (1024 * 1024 * 1024)
    if gb >= 1.0:
        return f"{gb:.2f} GB"
    return f"{num_bytes / (1024 * 1024):.0f} MB"


def open_seasonal_map_dialog(parent: tk.Misc, *, game_path: str | None = None, on_changed=None) -> bool:
    """Open the Kara-styled modal to download or manage pre-winter maps.

    Returns ``True`` if the full pre-winter map cache is ready when closed.
    """
    tokens = ui_theme.TOKENS
    dialog = tk.Toplevel(parent)
    style_title_bar(dialog)
    dialog.title("Pre-winter Deadlock maps")
    dialog.configure(bg=tokens["bg"])
    dialog.resizable(False, False)
    dialog.transient(parent)

    scale = display_scale(parent.tk)
    dp = lambda value: px(scale, value)  # noqa: E731
    wrap = dp(426)

    cancel_event = threading.Event()
    state = {"busy": False, "qr_photo": None}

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
        body, text="Pre-winter Deadlock maps", bg=tokens["bg"], fg=tokens["text"],
        font=fonts.font(dialog, "page_title"), anchor="w",
    ).pack(fill="x", pady=dp((0, 15)))

    card = ttk.Frame(body, style="Rounded.Card.TFrame", padding=dp(20))
    card.pack(fill="both", expand=True)
    card.columnconfigure(0, weight=1)

    tk.Label(
        card, text="CLASSIC MAP · BUILD 6899", bg=tokens["panel"], fg=tokens["muted"],
        font=fonts.font(dialog, "small"), anchor="w",
    ).grid(row=0, column=0, sticky="w")
    title_var = tk.StringVar(dialog)
    ttk.Label(card, textvariable=title_var, style="CardTitle.TLabel").grid(
        row=1, column=0, sticky="w", pady=dp((6, 10)),
    )
    desc_var = tk.StringVar(dialog)
    ttk.Label(card, textvariable=desc_var, style="Card.TLabel", wraplength=wrap, justify="left").grid(
        row=2, column=0, sticky="w",
    )
    note_var = tk.StringVar(dialog)
    ttk.Label(card, textvariable=note_var, style="CardMuted.TLabel", wraplength=wrap, justify="left").grid(
        row=3, column=0, sticky="w", pady=dp((10, 0)),
    )

    # QR area (shown only while awaiting Steam Mobile App scan).
    qr_frame = ttk.Frame(card, style="Card.TFrame")
    qr_image_label = tk.Label(qr_frame, bg="#ffffff", bd=dp(6), relief="flat")
    qr_image_label.pack()
    qr_hint = ttk.Label(
        qr_frame,
        text="Open Steam Mobile App → Steam Guard → Scan QR code",
        style="CardMuted.TLabel",
    )
    qr_hint.pack(pady=dp((8, 0)))

    # Progress area (shown while fetching helper or downloading maps).
    progress_frame = ttk.Frame(card, style="Card.TFrame")
    progress_frame.columnconfigure(0, weight=1)
    status_var = tk.StringVar(dialog)
    ttk.Label(progress_frame, textvariable=status_var, style="Card.TLabel", wraplength=wrap, justify="left").grid(
        row=0, column=0, sticky="w",
    )
    progress_bar = ttk.Progressbar(progress_frame, mode="indeterminate", maximum=100)
    progress_bar.grid(row=1, column=0, sticky="ew", pady=dp((8, 0)))

    # Error banner (hidden unless a download fails).
    error_var = tk.StringVar(dialog)
    error_label = tk.Label(
        card, textvariable=error_var, bg=tokens["panel"], fg=tokens["warn"],
        font=fonts.font(dialog, "small"), wraplength=wrap, justify="left", anchor="w",
    )

    actions = ttk.Frame(body)
    actions.pack(fill="x", pady=dp((22, 0)))
    left_buttons = ttk.Frame(actions)
    left_buttons.pack(side="left")
    right_buttons = ttk.Frame(actions)
    right_buttons.pack(side="right")

    clear_btn = ttk.Button(left_buttons, text="Clear cache", style="TButton")
    cancel_btn = ttk.Button(right_buttons, text="Close", style="TButton", command=close_dialog)
    cancel_btn.pack(side="left")
    primary_btn = ttk.Button(right_buttons, text="Sign in with Steam QR", style="Primary.TButton")
    primary_btn.pack(side="left", padx=dp((10, 0)))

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

    def _refresh_idle() -> None:
        info = seasonal_map.cache_status(game_path=game_path)
        qr_frame.grid_forget()
        progress_frame.grid_forget()
        try:
            progress_bar.stop()
        except tk.TclError:
            pass
        if info["ready"]:
            title_var.set("Pre-winter maps saved locally")
            desc_var.set(
                f"Midtown and Hideout from build {seasonal_map.PRE_WINTER_BUILD} "
                f"({_format_size(info['total_bytes'])}) are saved permanently in Dolly's "
                "local cache and linked instantly whenever Classic map (no snow) is turned on."
            )
            note_var.set(
                "No re-downloading needed. Your real Deadlock install stays untouched for "
                "normal play, and you can clear this cache once Valve retires the winter map.\n"
                f"Cache folder: {info['dir']}"
            )
            clear_btn.pack(side="left")
            clear_btn.configure(state="normal")
            cancel_btn.configure(text="Close")
            primary_btn.configure(text="Done", state="normal", command=close_dialog)
        else:
            title_var.set("Remove baked holiday props & winter lighting")
            desc_var.set(
                "Snow and the winter skybox are already turned off locally (0 MB). "
                "For the untouched pre-winter Midtown & Hideout maps from build "
                f"{seasonal_map.PRE_WINTER_BUILD}, Dolly can download just those two files "
                "(~1.5 GB) once via Steam's official DepotDownloader using a Steam Mobile QR scan."
            )
            note_var.set(
                "Downloaded once and saved permanently in Dolly's local cache (never re-downloaded). "
                "No password is entered into Dolly, and your real Deadlock install stays untouched "
                "for normal online play."
            )
            clear_btn.pack_forget()
            cancel_btn.configure(text="Not now")
            primary_btn.configure(text="Sign in with Steam QR", state="normal", command=_start_download)
        _recenter()

    def _do_clear() -> None:
        if state["busy"]:
            return
        seasonal_map.clear_cache(game_path=game_path)
        error_label.grid_forget()
        error_var.set("")
        if callable(on_changed):
            on_changed()
        _refresh_idle()

    clear_btn.configure(command=_do_clear)

    def _start_download() -> None:
        if state["busy"]:
            return
        state["busy"] = True
        cancel_event.clear()
        error_label.grid_forget()
        error_var.set("")
        clear_btn.pack_forget()
        primary_btn.configure(state="disabled", text="Working...")
        cancel_btn.configure(text="Cancel")
        status_var.set("Preparing DepotDownloader...")
        progress_bar.configure(mode="indeterminate", value=0)
        progress_bar.start(14)
        progress_frame.grid(row=4, column=0, sticky="ew", pady=dp((16, 0)))
        _recenter()

        def on_status(message: str) -> None:
            def _apply():
                status_var.set(message)
            _safe_after(_apply)

        def on_qr(matrix: list[list[bool]]) -> None:
            def _apply():
                photo = _qr_photo(dialog, matrix, target_px=dp(216))
                state["qr_photo"] = photo
                qr_image_label.configure(image=photo)
                qr_frame.grid(row=5, column=0, pady=dp((16, 0)))
                _recenter()
            _safe_after(_apply)

        def on_progress(fraction: float, detail: str) -> None:
            def _apply():
                qr_frame.grid_forget()
                if str(progress_bar.cget("mode")) != "determinate":
                    progress_bar.stop()
                    progress_bar.configure(mode="determinate")
                progress_bar.configure(value=max(0.0, min(100.0, fraction * 100.0)))
                status_var.set(detail)
            _safe_after(_apply)

        def worker() -> None:
            try:
                seasonal_map.download_pre_winter_maps(
                    game_path=game_path,
                    on_status=on_status,
                    on_qr=on_qr,
                    on_progress=on_progress,
                    cancel_event=cancel_event,
                )
            except InterruptedError:
                def _cancelled():
                    state["busy"] = False
                    _refresh_idle()
                _safe_after(_cancelled)
                return
            except Exception as exc:
                msg = str(exc)
                def _failed():
                    state["busy"] = False
                    _refresh_idle()
                    error_var.set(msg)
                    error_label.grid(row=6, column=0, sticky="ew", pady=dp((12, 0)))
                    _recenter()
                _safe_after(_failed)
                return

            def _done():
                state["busy"] = False
                if callable(on_changed):
                    on_changed()
                _refresh_idle()
            _safe_after(_done)

        threading.Thread(target=worker, daemon=True, name="dolly-seasonal-map-dl").start()

    dialog.bind("<Escape>", lambda _event: close_dialog())
    _refresh_idle()
    try:
        dialog.grab_set()
        primary_btn.focus_set()
    except tk.TclError:
        pass
    dialog.wait_window()
    return seasonal_map.cache_status(game_path=game_path)["ready"]
