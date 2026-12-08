"""Kara-styled desktop Stage Collab window.

Host or join a Stage room over the relay or the local network, copy its code,
and see who is in it: a coloured dot per collaborator, a Host / Editor /
Viewer pill, what they are doing, and Jump / Follow / Copy timeline buttons.
The host also gets per-peer Editor / Viewer and Kick, the How-to (workshop)
switches, Summon to my view and Push my timeline to room. The display name
resets to the Steam name with one click, and "Mirror followed peer's
timeline" picks whether Follow also shows that peer's timeline. A search box
at the top filters the peers and the host actions as you type.

Every button calls into ``app.collab_session`` (:mod:`dolly.collab_session`),
which does its networking on its own thread; this window only reads its state
on Tk's thread and redraws when that state changes.
"""
from __future__ import annotations

import time
import tkinter as tk

from . import collab_protocol as cp
from . import ui_theme
from .ui import fonts

T = ui_theme.TOKENS
REFRESH_S = 0.25
ROLE_TONES = {"host": ("accent", "accent_ink"), "editor": ("selected_blue", "selected_ink"),
              "viewer": ("button", "muted")}
# The host's room actions: (label, search words, method name).
WORKSHOP_ACTIONS = (
    ("How-to mode: All Viewer", "how-to workshop viewer read-only lock everyone", "_all_viewer"),
    ("All Editor", "how-to workshop editor unlock everyone edit", "_all_editor"),
    ("Summon to my view", "summon camera bring everyone view", "_summon"),
    ("Push my timeline to room", "push share timeline anim cameras everyone copy", "_push_timeline"),
)


def _font(widget, key):
    try:
        return fonts.font(widget, key)
    except Exception:  # noqa: BLE001 - fonts not installed in a bare Tk
        return None


def _hex_color(rgba) -> str:
    """A peer colour (``0xRRGGBBAA`` int, or a ``#RRGGBB`` string) -> Tk ``#rrggbb``."""
    if isinstance(rgba, str):
        text = rgba.strip().lstrip("#")
        try:
            value = int(text, 16)
        except ValueError:
            return "#000000"
        return f"#{(value >> 8 if len(text) == 8 else value) & 0xFFFFFF:06x}"
    try:
        value = int(rgba or 0) & 0xFFFFFFFF
    except (TypeError, ValueError):
        return "#000000"
    return f"#{(value >> 8) & 0xFFFFFF:06x}"


def role_toggle_target(role: str | None) -> str:
    """The role the host's toggle gives a peer: an Editor becomes a Viewer and vice versa."""
    return "viewer" if role == "editor" else "editor"


def role_toggle_label(role: str | None) -> str:
    """``Make Viewer`` for an Editor, ``Make Editor`` for a Viewer (as the in-game panel)."""
    return "Make " + role_toggle_target(role).title()


def matches(query: str, *texts: str) -> bool:
    """Whether every word of ``query`` appears in ``texts`` (case-insensitive)."""
    words = query.casefold().split()
    haystack = " ".join(t for t in texts if t).casefold()
    return all(word in haystack for word in words)


class StageCollabWindow:
    """Non-modal Stage Collab tool window."""

    def __init__(self, app):
        self.app = app
        self.session = app.collab_session
        self._closed = False
        self._last_refresh = 0.0
        self._signature = None
        self._mode = tk.StringVar(app.root, "relay")
        prefs = getattr(app, "collab_prefs", None)
        self.search = tk.StringVar(app.root, "")
        self.name = tk.StringVar(app.root, getattr(prefs, "collab_display_name", "") or self.session.display_name)
        self.relay = tk.StringVar(app.root, getattr(prefs, "collab_relay_url", "") or self.session.relay_url)
        port = getattr(prefs, "collab_lan_port", self.session.lan_port)
        self.lan_port = tk.StringVar(app.root, str(port))
        self.lan_host = tk.StringVar(app.root, self.session.lan_host)
        self.passcode = tk.StringVar(app.root, "")
        self.code = tk.StringVar(app.root, "")
        self.host_role = tk.StringVar(app.root, "editor")
        self.mirror = tk.BooleanVar(app.root, bool(getattr(self.session, "mirror_timeline", True)))
        self.status = tk.StringVar(app.root, self.session.status_text())

        win = self.win = tk.Toplevel(app.root)
        win.withdraw()
        win.title("Stage Collab · Deadlock Dolly")
        win.configure(bg=T["bg"])
        win.minsize(460, 520)
        try:
            win.transient(app.root)
            from .ui.chrome import style_title_bar
            style_title_bar(win)
        except Exception:  # noqa: BLE001 - plain title bar on older Tk
            pass
        win.protocol("WM_DELETE_WINDOW", self.close)
        win.bind("<Escape>", lambda _e: self.close())

        outer = tk.Frame(win, bg=T["bg"], padx=14, pady=12)
        outer.pack(fill="both", expand=True)
        self._build_search(outer)
        self._build_connect(outer)
        self._build_room(outer)
        self.search.trace_add("write", lambda *_: self.refresh(force=True))
        self._mode_changed()
        self.refresh(force=True)
        win.deiconify()
        win.lift()

    # -- widgets ----------------------------------------------------------------
    def _label(self, parent, text="", *, var=None, fg="text", font="body", bg="bg", **kw):
        widget = tk.Label(parent, text=text, textvariable=var, bg=T[bg], fg=T[fg], anchor="w", **kw)
        face = _font(parent, font)
        if face is not None:
            widget.configure(font=face)
        return widget

    def _entry(self, parent, var, *, show=None, width=28):
        entry = tk.Entry(parent, textvariable=var, bg=T["field"], fg=T["text"], insertbackground=T["text"],
                         relief="flat", highlightthickness=1, highlightbackground=T["edge"],
                         highlightcolor=T["accent"], width=width, show=show or "")
        face = _font(parent, "body")
        if face is not None:
            entry.configure(font=face)
        return entry

    def _button(self, parent, text, command, *, primary=False, danger=False, small=False):
        bg = T["accent"] if primary else T["button"]
        fg = T["accent_ink"] if primary else (T["danger"] if danger else T["text"])
        button = tk.Button(parent, text=text, command=lambda: self._run(command), bg=bg, fg=fg,
                           activebackground=T["accent_hover"] if primary else T["button_hover"],
                           activeforeground=fg, relief="flat", borderwidth=0, cursor="hand2",
                           padx=6 if small else 10, pady=1 if small else 4)
        face = _font(parent, "small" if small else "body")
        if face is not None:
            button.configure(font=face)
        return button

    def _card(self, parent, title):
        card = tk.Frame(parent, bg=T["panel"], highlightthickness=1, highlightbackground=T["edge"],
                        padx=12, pady=10)
        card.pack(fill="x", pady=(0, 10))
        self._label(card, title, fg="strong", font="card_title", bg="panel").pack(fill="x", pady=(0, 6))
        return card

    def _row(self, card, label):
        row = tk.Frame(card, bg=T["panel"])
        row.pack(fill="x", pady=2)
        self._label(row, label, fg="muted", bg="panel", width=14).pack(side="left")
        return row

    def _build_search(self, parent):
        bar = tk.Frame(parent, bg=T["bg"])
        bar.pack(fill="x", pady=(0, 10))
        self._label(bar, "Search", fg="muted").pack(side="left", padx=(0, 8))
        entry = self._entry(bar, self.search, width=40)
        entry.pack(side="left", fill="x", expand=True)
        self.search_entry = entry

    def _build_connect(self, parent):
        card = self.connect_card = self._card(parent, "Host or join a Stage")
        tabs = tk.Frame(card, bg=T["panel"])
        tabs.pack(fill="x", pady=(0, 6))
        self.tab_buttons = {}
        for mode, text in (("relay", "Relay"), ("lan", "Local LAN")):
            button = tk.Radiobutton(tabs, text=text, value=mode, variable=self._mode, indicatoron=False,
                                    command=self._mode_changed, bg=T["button"], fg=T["text"],
                                    selectcolor=T["selected"], activebackground=T["button_hover"],
                                    relief="flat", borderwidth=0, padx=12, pady=3)
            button.pack(side="left", padx=(0, 6))
            self.tab_buttons[mode] = button
        row = self._name_row = self._row(card, "Display name")
        self._entry(row, self.name).pack(side="left", fill="x", expand=True)
        self.steam_button = self._button(row, "Steam", self._reset_name_to_steam, small=True)
        self.steam_button.pack(side="left", padx=(6, 0))
        self.relay_row = self._row(card, "Relay URL")
        self._entry(self.relay_row, self.relay).pack(side="left", fill="x", expand=True)
        self.lan_row = self._row(card, "LAN host")
        self._entry(self.lan_row, self.lan_host, width=20).pack(side="left", fill="x", expand=True)
        self._label(self.lan_row, " Port", fg="muted", bg="panel").pack(side="left")
        self._entry(self.lan_row, self.lan_port, width=6).pack(side="left")
        row = self._row(card, "Passcode")
        self._entry(row, self.passcode, show="•").pack(side="left", fill="x", expand=True)
        self._label(row, " optional", fg="dim", bg="panel", font="small").pack(side="left")
        row = self._row(card, "Room code")
        self._entry(row, self.code, width=18).pack(side="left", fill="x", expand=True)
        actions = tk.Frame(card, bg=T["panel"])
        actions.pack(fill="x", pady=(8, 0))
        self._label(actions, "Guests join as", fg="muted", bg="panel").pack(side="left")
        for role in ("editor", "viewer"):
            tk.Radiobutton(actions, text=role.title(), value=role, variable=self.host_role, bg=T["panel"],
                           fg=T["text"], selectcolor=T["field"], activebackground=T["panel"],
                           activeforeground=T["text"], highlightthickness=0).pack(side="left", padx=(6, 0))
        self.join_button = self._button(actions, "Join room", self._join)
        self.join_button.pack(side="right")
        self.host_button = self._button(actions, "Host room", self._host, primary=True)
        self.host_button.pack(side="right", padx=(0, 8))

    def _build_room(self, parent):
        card = self.room_card = self._card(parent, "Room")
        top = tk.Frame(card, bg=T["panel"])
        top.pack(fill="x")
        self._label(top, var=self.status, fg="text", bg="panel", wraplength=420,
                    justify="left").pack(side="left", fill="x", expand=True)
        self.leave_button = self._button(top, "Leave", self._leave, danger=True, small=True)
        self.leave_button.pack(side="right")
        self.copy_button = self._button(top, "Copy code", self._copy, small=True)
        self.copy_button.pack(side="right", padx=(0, 6))
        self.notice = self._label(card, "", fg="warn", bg="panel", font="small", wraplength=420, justify="left")
        self.notice.pack(fill="x", pady=(4, 0))
        self.mirror_check = tk.Checkbutton(card, text="Mirror followed peer's timeline", variable=self.mirror,
                                           command=lambda: self._run(self._mirror_changed), bg=T["panel"],
                                           fg=T["text"], selectcolor=T["field"], activebackground=T["panel"],
                                           activeforeground=T["text"], highlightthickness=0, anchor="w")
        self.mirror_check.pack(fill="x", pady=(4, 0))
        self.workshop = tk.Frame(card, bg=T["panel"])
        self.workshop.pack(fill="x", pady=(8, 0))
        self.peer_list = tk.Frame(card, bg=T["panel"])
        self.peer_list.pack(fill="both", expand=True, pady=(8, 0))

    # -- actions ----------------------------------------------------------------
    def _run(self, command):
        try:
            command()
        except (ValueError, RuntimeError, PermissionError, ConnectionError, OSError) as exc:
            self.status.set(str(exc))
        self.refresh(force=True)

    def _apply_prefs(self):
        name = self.name.get().strip()[:cp.MAX_NAME_CHARS] or "Player"
        port = int(self.lan_port.get() or cp.DEFAULT_LAN_PORT)
        if not 1 <= port <= 65535:
            raise ValueError("The LAN port must be 1..65535")
        self.session.configure(display_name=name, relay_url=self.relay.get(), lan_port=port,
                               passcode=self.passcode.get())
        if self.session.connected:
            self.session.set_display_name(name)   # a live rename in the room
        try:
            from .settings import CollabPrefs, save_collab_prefs
            prefs = CollabPrefs(collab_display_name=name, collab_relay_url=self.relay.get().strip(),
                                collab_lan_port=port)
            save_collab_prefs(prefs)
            self.app.collab_prefs = prefs
        except (OSError, ValueError) as exc:
            self.status.set(f"Preferences not saved: {exc}")
        return port

    def _stage_map(self):
        return getattr(getattr(self.app, "controller", None), "_stage_map", None) or ""

    def _host(self):
        port = self._apply_prefs()
        if self._mode.get() == "lan":
            self.session.host_lan("0.0.0.0", port, self.app.project, default_role=self.host_role.get(),
                                  map_name=self._stage_map())
        else:
            self.session.host_relay(self.app.project, default_role=self.host_role.get(),
                                    map_name=self._stage_map())

    def _join(self):
        self._apply_prefs()
        code = self.code.get().strip()
        if self._mode.get() == "lan":
            self.session.join_lan(self.lan_host.get(), code or None, self.app.project)
        else:
            if not code:
                raise ValueError("Enter the room code the host shared")
            self.session.join_relay(code, self.app.project)

    def _leave(self):
        self.session.leave(wait=False)

    def _copy(self):
        text = self.session.share_text()
        if not text:
            raise ValueError("Host or join a room first")
        self.win.clipboard_clear()
        self.win.clipboard_append(text)
        self.status.set(f"Copied {text}")

    def _all_viewer(self):
        self.session.set_workshop_mode("viewer", apply_to_existing=True)

    def _all_editor(self):
        self.session.set_workshop_mode("editor", apply_to_existing=True)

    def _summon(self):
        self.session.summon_all()

    def _push_timeline(self):
        self.session.push_timeline_to_room()

    def _mirror_changed(self):
        self.session.set_timeline_mirror(bool(self.mirror.get()))

    def _reset_name_to_steam(self):
        """Back to the Steam PersonaName: saved as "no custom name" and shown live in the room."""
        from .settings import default_collab_display_name
        name = default_collab_display_name()
        self.name.set(name)
        self._apply_prefs()
        self.status.set(f"Display name: {name}")

    def _mode_changed(self):
        lan = self._mode.get() == "lan"
        (self.relay_row.pack_forget if lan else self.lan_row.pack_forget)()
        shown = self.lan_row if lan else self.relay_row
        shown.pack(fill="x", pady=2, after=self._name_row)

    # -- refresh ------------------------------------------------------------------
    def refresh_if_due(self):
        if not self._closed and time.monotonic() - self._last_refresh >= REFRESH_S:
            self.refresh()

    def _peer_rows(self):
        session = self.session
        rows = []
        with session._lock:
            peers = [dict(p) for p in session.peers]
            presence = {pid: dict(info) for pid, info in session.presence.items()}
        from .collab_session import timeline_owners
        timelines = timeline_owners(dict(getattr(session, "_last_flat", {}) or {}))
        for peer in peers:
            pid = peer.get("peer_id")
            info = presence.get(pid, {})
            mine = pid == session.peer_id
            activity = session.activity if mine else (info.get("activity") or peer.get("activity") or "")
            rows.append({"peer_id": pid, "name": peer.get("name") or f"Peer {pid}", "role": peer.get("role"),
                         "color": peer.get("color", 0), "activity": activity, "self": mine,
                         "has_camera": bool(info.get("pose")), "following": session.follow_peer_id == pid,
                         "has_timeline": pid in timelines})
        return rows

    def refresh(self, force=False):
        if self._closed or not self.win.winfo_exists():
            return
        self._last_refresh = time.monotonic()
        session = self.session
        query = self.search.get()
        rows = [row for row in self._peer_rows()
                if matches(query, row["name"], row["role"] or "", row["activity"])]
        connected = session.connected
        signature = (session.state, session.role, session.notice, session.warning, query,
                     tuple(tuple(sorted(r.items())) for r in rows), session.follow_peer_id,
                     getattr(session, "mirror_timeline", True), getattr(session, "mirroring_timeline", False))
        if signature == self._signature and not force:
            return
        self._signature = signature
        self.status.set(session.status_text())
        notice = session.warning or (session.notice if session.state != 3 else "")
        self.notice.configure(text=notice)
        self.mirror.set(bool(getattr(session, "mirror_timeline", True)))
        busy = session.active
        for button in (self.host_button, self.join_button):
            button.configure(state="disabled" if busy else "normal")
        for button in (self.leave_button, self.copy_button):
            button.configure(state="normal" if busy else "disabled")
        for child in self.workshop.winfo_children():
            child.destroy()
        if connected and session.is_host:
            shown = [a for a in WORKSHOP_ACTIONS if matches(query, a[0], a[1])]
            for label, _words, method in shown:
                self._button(self.workshop, label, getattr(self, method), small=True).pack(
                    side="left", padx=(0, 6))
        for child in self.peer_list.winfo_children():
            child.destroy()
        if not connected:
            return
        if not rows:
            self._label(self.peer_list, "No collaborator matches the search.", fg="muted", bg="panel").pack(fill="x")
        for row in rows:
            self._peer_row(row)

    def _peer_row(self, row):
        session = self.session
        line = tk.Frame(self.peer_list, bg=T["panel_alt"], padx=8, pady=5)
        line.pack(fill="x", pady=2)
        dot = tk.Canvas(line, width=12, height=12, bg=T["panel_alt"], highlightthickness=0)
        dot.create_oval(1, 1, 11, 11, fill=_hex_color(row["color"]), outline="")
        dot.pack(side="left", padx=(0, 8))
        name = row["name"] + (" (you)" if row["self"] else "")
        self._label(line, name, fg="strong", bg="panel_alt").pack(side="left")
        role = row["role"] or "viewer"
        bg, fg = ROLE_TONES.get(role, ROLE_TONES["viewer"])
        pill = tk.Label(line, text=role.title(), bg=T[bg], fg=T[fg], padx=6)
        face = _font(line, "small")
        if face is not None:
            pill.configure(font=face)
        pill.pack(side="left", padx=(8, 0))
        if row["activity"]:
            self._label(line, row["activity"], fg="muted", bg="panel_alt", font="small").pack(
                side="left", padx=(8, 0))
        if row["self"]:
            return
        pid = row["peer_id"]
        if session.is_host and role != "host":
            self._button(line, "Kick", lambda: session.kick_peer(pid), danger=True, small=True).pack(
                side="right", padx=(4, 0))
            target = role_toggle_target(role)
            self._button(line, role_toggle_label(role), lambda: session.set_peer_role(pid, target),
                         small=True).pack(
                side="right", padx=(4, 0))
        if session.can_edit():
            copy = self._button(line, "Copy timeline", lambda: session.copy_peer_timeline(pid), small=True)
            copy.configure(state="normal" if row.get("has_timeline") else "disabled")
            copy.pack(side="right", padx=(4, 0))
        follow_text = "Unfollow" if row["following"] else "Follow"
        self._button(line, follow_text, lambda: session.follow(0 if row["following"] else pid),
                     small=True).pack(side="right", padx=(4, 0))
        jump = self._button(line, "Jump", lambda: session.jump_to_peer(pid), small=True)
        jump.configure(state="normal" if row["has_camera"] else "disabled")
        jump.pack(side="right", padx=(4, 0))

    def close(self):
        if self._closed:
            return
        self._closed = True
        if getattr(self.app, "_stage_collab_window", None) is self:
            self.app._stage_collab_window = None
        try:
            self.win.destroy()
        except tk.TclError:
            pass


def open_stage_collab_window(app) -> StageCollabWindow:
    existing = getattr(app, "_stage_collab_window", None)
    if existing is not None and not existing._closed and existing.win.winfo_exists():
        existing.refresh(force=True)
        existing.win.lift()
        existing.win.focus_force()
        return existing
    window = StageCollabWindow(app)
    app._stage_collab_window = window
    return window


__all__ = ["StageCollabWindow", "open_stage_collab_window", "matches", "role_toggle_label", "role_toggle_target",
           "WORKSHOP_ACTIONS"]
