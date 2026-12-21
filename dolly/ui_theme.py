"""Single source of truth for Dolly's UI palette.

Two palettes live here, one per surface:

- :data:`NATIVE_TOKENS` feeds the in-game ImGui panel
  (``native/src/dolly_overlay_win.cpp``) through
  ``native/src/dolly_ui_tokens_generated.hpp``, written by
  ``tools/generate_ui_tokens.py``. It is Dolly's cool teal/graphite identity,
  tuned to neutral, low-chroma tones, and it is frozen: a change here changes
  the in-game editor at the next native build.
- :data:`TOKENS` is the desktop Tk palette (:mod:`dolly.gui`,
  :mod:`dolly.gui_theme` and the canvas-drawn shell). It carries every native
  key, overridden with Kara's "Dolly Blue" redesign, plus desktop-only keys.

Write Dolly UI colours here and regenerate the native headers with
``tools/generate_ui_tokens.py`` after changing native tokens.
"""
from __future__ import annotations

NATIVE_TOKENS: dict[str, str] = {
    "bg": "#11171b",
    "panel": "#1b252b",
    "panel_alt": "#263139",
    "field": "#0e1418",
    "edge": "#2c373e",
    "text": "#c8ced1",
    "muted": "#9ba7ad",
    "strong": "#e6ecee",
    "accent": "#8bc1b8",
    "accent_hover": "#a6d6cd",
    "accent_active": "#74a89e",
    "accent_ink": "#122a28",
    "button": "#253039",
    "button_hover": "#34434b",
    "button_active": "#2c3a3e",
    "selected": "#304a48",
    "selected_ink": "#e0f0ec",
    "selected_edge": "#607f7b",
    "selected_blue": "#357cbb",
    "disabled_bg": "#1b232a",
    "disabled_fg": "#66747e",
    "track": "#27313a",
    "scroll_hover": "#43525c",
    "tab_dim": "#181d21",
    "tab_dim_selected": "#243033",
    "tab_dim_overline": "#3d5f5a",
    "curve_x": "#d8aaa0",
    "curve_y": "#a9c3a4",
    "curve_z": "#96b9d6",
    "curve_rotation": "#d7c27f",
    "curve_before": "#b8c5cb",
    "warn": "#d9bd76",
    "warn_bg": "#332f22",
    "danger": "#cf8c80",
    "keycap": "#a2adb4",
    "keycap_ink": "#12161a",
}

_DOLLY_BLUE: dict[str, str] = {
    "bg": "#070809",
    "panel": "#0f1012",
    "panel_alt": "#17171a",
    "field": "#17171a",
    "edge": "#29292d",
    "text": "#ffffff",
    "muted": "#a6a6a6",
    "strong": "#ffffff",
    "accent": "#2f5cb7",
    "accent_hover": "#3d6cc9",
    "accent_active": "#284f9d",
    "accent_ink": "#ffffff",
    "button": "#29292d",
    "button_hover": "#34343a",
    "button_active": "#222226",
    "selected": "#29293f",
    "selected_ink": "#ffffff",
    "selected_edge": "#2f5cb7",
    "selected_blue": "#2f5cb7",
    "disabled_bg": "#17171a",
    "disabled_fg": "#5d5d5d",
    "track": "#29292d",
    "scroll_hover": "#34343a",
    "danger": "#e0705f",
    "dim": "#5d5d5d",
    "card_edge": "#161616",
    "rail": "#0b0c0e",
    "rail_hover": "#1e1e1e",
    "status_ready": "#a6a6a6",
    "status_busy": "#2f5cb7",
    "status_error": "#e0705f",
    "sidebar_top": "#121a2a",
    "sidebar_edge_top": "#2e2e2e",
    "sidebar_edge_bottom": "#060709",
    "stage_top": "#111827",
    "nav_selected_to": "#101626",
    "nav_idle_to": "#000000",
    "backdrop_shard": "#0a0c10",
    "backdrop_rim": "#111316",
    "backdrop": "#08090b",
    "card_edge_pinned": "#373737",
    "camera_marker_selected": "#e8c879",
    "field_disabled": "#131416",
    "muted_disabled": "#5b5b5c",
    "text_disabled": "#878889",
    "edge_disabled": "#1c1d20",
    "accent_disabled": "#1f3665",
    "curve_x": "#50aaff",
    "curve_key": "#6496fb",
    "notes_pane": "#151718",
    "titlebar_left": "#101827",
    "titlebar_right": "#0a0e14",
    "titlebar_line": "#252525",
    "bar_line_clear": "#2c2d30",
    "linkbar_left": "#090a0b",
    "linkbar_right": "#050709",
    "linkbar_line": "#191919",
    "linkbar_ink": "#222222",
    "caption_tint": "#ffffff",
    "caption_close": "#c42b1c",
}

TOKENS: dict[str, str] = {**NATIVE_TOKENS, **_DOLLY_BLUE}


UI_FACE = "Inter"
UI_FACE_VALUE = "Inter Medium"
FONT_FALLBACK = "Segoe UI"
FONT_FAMILY = FONT_FALLBACK
FONT_VALUE = FONT_FALLBACK
FONT_MONO = "Consolas"
FONT_SIZES = {"title": 18, "callout": 12, "card_title": 11, "section": 10, "body": 9,
              "small": 9, "tiny": 8}

# Named display faces for the redesigned shell, read by :mod:`dolly.ui.fonts`.
# Each key lists (family, design px, style) candidates in order of preference;
# the first family Tk lists wins. The VALVE faces are never shipped: they are
# used when installed or registered privately from the user's Deadlock install.
# Inter (shipped) stands in for them before the Segoe UI fallback.
DISPLAY_FONTS = {
    "wordmark": (("VALVE Oracle Medium", 21, ""), ("Inter SemiBold", 21, ""), ("Segoe UI Semibold", 21, ""),
                 ("Segoe UI", 21, "bold")),
    "page_title": (("VALVE Oracle Medium", 21, ""), ("Inter SemiBold", 21, ""), ("Segoe UI Semibold", 21, ""),
                   ("Segoe UI", 21, "bold")),
    "card_title": (("VALVE Oracle SemiBold", 15, ""), ("Inter SemiBold", 15, ""), ("Segoe UI Semibold", 15, ""),
                   ("Segoe UI", 15, "bold")),
    "sticker": (("VALVE Pulp Bold", 16, ""), ("Inter", 16, "bold"), ("Segoe UI Black", 16, ""),
                ("Segoe UI", 16, "bold")),
    "body": (("Inter", 12, ""), ("Segoe UI", 12, "")),
    "small": (("Inter", 11, ""), ("Segoe UI", 11, "")),
    "icon": (("Segoe Fluent Icons", 13, ""), ("Segoe MDL2 Assets", 13, "")),
}
TRUE_DESCENT_EM = {"VALVE Oracle Medium": .30, "VALVE Oracle SemiBold": .30, "VALVE Pulp Bold": .40}


def rgb(hex_color: str) -> tuple[int, int, int]:
    value = hex_color.strip()
    if len(value) != 7 or value[0] != "#":
        raise ValueError(f"not a #rrggbb colour: {hex_color!r}")
    try:
        return tuple(int(value[i:i + 2], 16) for i in (1, 3, 5))  # type: ignore[return-value]
    except ValueError as exc:
        raise ValueError(f"not a #rrggbb colour: {hex_color!r}") from exc


def required_tokens() -> tuple[str, ...]:
    return tuple(sorted(NATIVE_TOKENS))
