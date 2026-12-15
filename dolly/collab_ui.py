"""Modern rounded dark Stage Collab window.

Host or join a Stage room over the relay or the local network, copy its code,
and see who is in it: a coloured dot per collaborator, a Host / Editor /
Viewer pill, what they are doing, and Jump / Follow / Copy timeline buttons.
The host also gets per-peer Editor / Viewer and Kick, the How-to (workshop)
switches, Summon to my view and Push my timeline to room. The display name
resets to the Steam name with one click, and "Mirror followed peer's
timeline" picks whether Follow also shows that peer's timeline. A filter box
inside the Room card filters the peers and the host actions as you type.

Every button calls into ``app.collab_session`` (:mod:`dolly.collab_session`),
which does its networking on its own thread; this window only reads its state
on Tk's thread and redraws when that state changes.
"""
from __future__ import annotations

import time
import tkinter as tk
from tkinter import ttk

from . import branding
from . import collab_protocol as cp
from . import ui_theme
from .face_capture_ui import StatusPill
from .sound_browser_ui import KaraSegmentSwitch
from .ui import fonts, kit_fields, kit_styles
from .ui.chrome import style_title_bar, work_area
from .ui.kit_controls import KitButton
from .ui.scale import hairline, px, ui_scale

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
_LABEL_COL_DP = 112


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
        self._placeholders: list[object] = []

        win = self.win = tk.Toplevel(app.root)
        win.withdraw()
        win.title("Stage Collab · Deadlock Dolly")
        win.configure(bg=T["bg"])
        try:
            win.transient(app.root)
            branding.apply_window_icon(win)
            style_title_bar(win)
        except Exception:  # noqa: BLE001 - plain title bar on older Tk
            pass
        try:
            kit_styles.install(win)
        except tk.TclError:
            pass
        win.protocol("WM_DELETE_WINDOW", self.close)
        win.bind("<Escape>", lambda _e: self.close())

        self._s = ui_scale(win)
        dp = self._dp = lambda v: px(self._s, v)  # noqa: E731
        w, h = dp(600), dp(565)
        win.minsize(dp(560), dp(520))
        try:
            wa = work_area(app.root)
            wx = wa[0] + max(0, (wa[2] - wa[0] - w) // 2)
            wy = wa[1] + max(0, (wa[3] - wa[1] - h) // 2)
            win.geometry(f"{w}x{h}+{wx}+{wy}")
        except Exception:  # noqa: BLE001
            win.geometry(f"{w}x{h}")

        outer = ttk.Frame(win, padding=dp((24, 20, 24, 20)))
        outer.pack(fill="both", expand=True)
        outer.columnconfigure(0, weight=1)

        self._build_header(outer)
        self._build_connect(outer)
        self._build_room(outer)

        self.search.trace_add("write", lambda *_: self.refresh(force=True))
        self._mode_changed()
        self.refresh(force=True)
        win.deiconify()
        win.lift()

    # -- widgets ----------------------------------------------------------------
    def _label(self, parent, text="", *, var=None, fg="text", font="body", bg="panel", **kw):
        widget = tk.Label(parent, text=text, textvariable=var, bg=T[bg], fg=T[fg], anchor="w", **kw)
        face = _font(parent, font)
        if face is not None:
            widget.configure(font=face)
        return widget

    def _entry(self, parent, var, *, show=None, width=1, placeholder=None):
        entry = ttk.Entry(parent, textvariable=var, width=width, style="Stage.Card.TEntry", show=show or "")
        if placeholder:
            try:
                self._placeholders.append(kit_fields.placeholder(entry, var, placeholder))
            except tk.TclError:
                pass
        return entry

    def _button(self, parent, text, command, *, primary=False, danger=False, small=False, width=None):
        kind = "primary" if primary else ("quiet" if danger else "secondary")
        btn = KitButton(
            parent, text=text, kind=kind,
            command=lambda: self._run(command),
            surface=T["panel"],
            width=width,
        )
        return btn

    def _hairline(self, parent):
        return tk.Frame(parent, background=T["edge"], height=hairline(self._s), borderwidth=0, highlightthickness=0)

    def _build_header(self, parent):
        dp = self._dp
        hdr = tk.Frame(parent, bg=T["bg"])
        hdr.pack(fill="x", pady=dp((0, 14)))
        title_font = fonts.font(self.win, "page_title")
        title_h = title_font.metrics("linespace") + dp(8)
        title_canvas = tk.Canvas(
            hdr, bg=T["bg"], height=title_h, width=dp(260), highlightthickness=0, bd=0,
        )
        title_canvas.create_text(
            0, dp(2), text="Stage Collab", anchor="nw", fill=T["text"], font=title_font,
        )
        title_canvas.pack(side="left")
        self._pill = StatusPill(hdr, surface=T["bg"])
        self._pill.pack(side="right", pady=dp((4, 0)))
        self._pill.set("idle", "Not in a room")

    def _form_row(self, parent, label_text, *, pady=(0, 10)):
        dp = self._dp
        row = ttk.Frame(parent, style="Card.TFrame")
        row.pack(fill="x", pady=dp(pady))
        row.columnconfigure(0, minsize=dp(_LABEL_COL_DP))
        row.columnconfigure(1, weight=1)
        ttk.Label(row, text=label_text, style="CardMuted.TLabel").grid(row=0, column=0, sticky="w")
        return row

    def _build_connect(self, parent):
        dp = self._dp
        card = self.connect_card = ttk.Frame(parent, style="Rounded.Card.TFrame", padding=dp(20))
        card.pack(fill="x", pady=dp((0, 14)))

        head = ttk.Frame(card, style="Card.TFrame")
        head.pack(fill="x", pady=dp((0, 14)))
        ttk.Label(head, text="Host or join a Stage", style="CardTitle.TLabel").pack(side="left")
        mode_labels = {"relay": "Relay", "lan": "Local LAN"}
        label_to_mode = {v: k for k, v in mode_labels.items()}

        def _on_mode(label: str):
            self._mode.set(label_to_mode.get(label, "relay"))
            self._mode_changed()

        self._mode_switch = KaraSegmentSwitch(
            head, (("Relay", 72), ("Local LAN", 92)), mode_labels[self._mode.get()], on_change=_on_mode,
        )
        self._mode_switch.pack(side="right")
        # Compatibility map for tests / callers inspecting mode controls.
        self.tab_buttons = {"relay": self._mode_switch, "lan": self._mode_switch}

        row = self._name_row = self._form_row(card, "Display name")
        self._entry(row, self.name).grid(row=0, column=1, sticky="ew")
        self.steam_button = self._button(row, "Steam", self._reset_name_to_steam, small=True, width=68)
        self.steam_button.grid(row=0, column=2, padx=dp((8, 0)))

        self.relay_row = self._form_row(card, "Relay URL")
        self.relay_entry = self._entry(self.relay_row, self.relay)
        self.relay_entry.grid(row=0, column=1, sticky="ew")

        self.lan_row = self._form_row(card, "LAN host")
        self._entry(self.lan_row, self.lan_host).grid(row=0, column=1, sticky="ew")
        ttk.Label(self.lan_row, text="Port", style="CardMuted.TLabel").grid(row=0, column=2, padx=dp((10, 6)))
        self._entry(self.lan_row, self.lan_port, width=7).grid(row=0, column=3, sticky="e")

        row = self._form_row(card, "Passcode")
        self._entry(row, self.passcode, show="•").grid(row=0, column=1, sticky="ew")
        ttk.Label(row, text="optional", style="CardMuted.TLabel").grid(row=0, column=2, padx=dp((8, 0)))

        row = self._form_row(card, "Room code", pady=(0, 14))
        self._entry(row, self.code, placeholder="Enter code to join").grid(row=0, column=1, sticky="ew")

        self._hairline(card).pack(fill="x", pady=dp((0, 14)))

        actions = ttk.Frame(card, style="Card.TFrame")
        actions.pack(fill="x")
        ttk.Label(actions, text="Guests join as", style="CardMuted.TLabel").pack(side="left", padx=dp((0, 10)))
        self._role_switch = KaraSegmentSwitch(
            actions,
            (("Editor", 70), ("Viewer", 70)),
            self.host_role.get().title(),
            on_change=lambda lbl: self.host_role.set(lbl.lower()),
        )
        self._role_switch.pack(side="left")

        self.join_button = self._button(actions, "Join room", self._join, width=96)
        self.join_button.pack(side="right")
        self.host_button = self._button(actions, "Host room", self._host, primary=True, width=102)
        self.host_button.pack(side="right", padx=dp((0, 8)))

    def _build_room(self, parent):
        dp = self._dp
        card = self.room_card = ttk.Frame(parent, style="Rounded.Card.TFrame", padding=dp(20))
        card.pack(fill="both", expand=True)

        head = ttk.Frame(card, style="Card.TFrame")
        head.pack(fill="x", pady=dp((0, 10)))
        ttk.Label(head, text="Room", style="CardTitle.TLabel").pack(side="left")
        self.leave_button = self._button(head, "Leave", self._leave, danger=True, small=True, width=68)
        self.leave_button.pack(side="right")
        self.copy_button = self._button(head, "Copy code", self._copy, small=True, width=92)
        self.copy_button.pack(side="right", padx=dp((0, 8)))

        ttk.Label(
            card, textvariable=self.status, style="Card.TLabel", wraplength=dp(500), justify="left",
        ).pack(fill="x")

        self.notice = self._label(card, "", fg="warn", bg="panel", font="small", wraplength=dp(500), justify="left")

        self.mirror_check = ttk.Checkbutton(
            card,
            text="Mirror followed peer's timeline",
            variable=self.mirror,
            style="Card.TCheckbutton",
            command=lambda: self._run(self._mirror_changed),
        )
        self.mirror_check.pack(anchor="w", pady=dp((10, 10)))

        filter_row = ttk.Frame(card, style="Card.TFrame")
        filter_row.pack(fill="x", pady=dp((0, 8)))
        filter_row.columnconfigure(0, weight=1)
        self.search_entry = self._entry(filter_row, self.search, placeholder="Filter collaborators or host actions…")
        self.search_entry.grid(row=0, column=0, sticky="ew")

        self.workshop = ttk.Frame(card, style="Card.TFrame")
        self.peer_list = ttk.Frame(card, style="Card.TFrame")
        self.peer_list.pack(fill="both", expand=True, pady=dp((4, 0)))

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
        shown.pack(fill="x", pady=self._dp((0, 10)), after=self._name_row)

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
        if connected:
            role_txt = (session.role or "connected").title()
            self._pill.set("live", f"Connected · {role_txt}")
        elif session.active:
            self._pill.set("wait", "Connecting…")
        else:
            self._pill.set("idle", "Not in a room")

        notice = session.warning or (session.notice if session.state != 3 else "")
        self.notice.configure(text=notice)
        if notice:
            if not self.notice.winfo_manager():
                self.notice.pack(fill="x", pady=self._dp((6, 0)), before=self.mirror_check)
        elif self.notice.winfo_manager():
            self.notice.pack_forget()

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
            if shown:
                if not self.workshop.winfo_manager():
                    self.workshop.pack(fill="x", pady=self._dp((0, 8)), before=self.peer_list)
                for label, _words, method in shown:
                    self._button(self.workshop, label, getattr(self, method), small=True).pack(
                        side="left", padx=self._dp((0, 6)))
            elif self.workshop.winfo_manager():
                self.workshop.pack_forget()
        elif self.workshop.winfo_manager():
            self.workshop.pack_forget()

        for child in self.peer_list.winfo_children():
            child.destroy()
        if not connected:
            return
        if not rows:
            ttk.Label(self.peer_list, text="No collaborator matches the filter.", style="CardMuted.TLabel").pack(
                anchor="w")
        for row in rows:
            self._peer_row(row)

    def _peer_row(self, row):
        dp = self._dp
        session = self.session
        line = tk.Frame(
            self.peer_list, bg=T["field"], padx=dp(10), pady=dp(6),
            highlightthickness=1, highlightbackground=T["edge"],
        )
        line.pack(fill="x", pady=dp((0, 6)))
        dot = tk.Canvas(line, width=dp(10), height=dp(10), bg=T["field"], highlightthickness=0)
        dot.create_oval(1, 1, dp(9), dp(9), fill=_hex_color(row["color"]), outline="")
        dot.pack(side="left", padx=dp((0, 8)))
        name = row["name"] + (" (you)" if row["self"] else "")
        self._label(line, name, fg="strong", bg="field").pack(side="left")
        role = row["role"] or "viewer"
        bg, fg = ROLE_TONES.get(role, ROLE_TONES["viewer"])
        pill = tk.Label(line, text=role.title(), bg=T[bg], fg=T[fg], padx=dp(6), pady=dp(1))
        face = _font(line, "small")
        if face is not None:
            pill.configure(font=face)
        pill.pack(side="left", padx=dp((8, 0)))
        if row["activity"]:
            self._label(line, row["activity"], fg="muted", bg="field", font="small").pack(
                side="left", padx=dp((8, 0)))
        if row["self"]:
            return
        pid = row["peer_id"]

        def _row_btn(label, cmd, *, kind="secondary"):
            return KitButton(line, text=label, kind=kind, command=lambda: self._run(cmd), surface=T["field"])

        if session.is_host and role != "host":
            _row_btn("Kick", lambda: session.kick_peer(pid), kind="quiet").pack(side="right", padx=dp((4, 0)))
            target = role_toggle_target(role)
            _row_btn(role_toggle_label(role), lambda: session.set_peer_role(pid, target)).pack(
                side="right", padx=dp((4, 0)))
        if session.can_edit():
            copy = _row_btn("Copy timeline", lambda: session.copy_peer_timeline(pid))
            copy.configure(state="normal" if row.get("has_timeline") else "disabled")
            copy.pack(side="right", padx=dp((4, 0)))
        follow_text = "Unfollow" if row["following"] else "Follow"
        _row_btn(follow_text, lambda: session.follow(0 if row["following"] else pid)).pack(
            side="right", padx=dp((4, 0)))
        jump = _row_btn("Jump", lambda: session.jump_to_peer(pid))
        jump.configure(state="normal" if row["has_camera"] else "disabled")
        jump.pack(side="right", padx=dp((4, 0)))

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
