"""DLYKFD01 wire contract for Clean Kill-Feed Overlay, Follow-Only Projectile Follow,
and True POV HUD perspective flags (Drop 2: C3-4).

Seqlocked 128-byte block placed at offset 2,327,552 inside the DLYCON01 16 KiB
tail immediately after DLYODOF1 (zero mapping growth).
"""
from __future__ import annotations

from dataclasses import dataclass, replace
import math
import struct
from typing import Any, Sequence

MAGIC = b"DLYKFD01"
ABI = 1
OFFSET = 2327552
WIRE_STRUCT = struct.Struct("<8s4I4B6fI32BI4B8I")
assert WIRE_STRUCT.size == 128

FLAG_ENABLED = 1 << 0
FLAG_SHOW_PORTRAITS = 1 << 1
FLAG_TEAM_COLORS = 1 << 2
FLAG_INCLUDE_OBJECTIVES = 1 << 3
FLAG_PROJECTILE_FOLLOW = 1 << 4
FLAG_PROJECTILE_RETURN_HERO = 1 << 5
FLAG_TRUE_POV_ACTIVE = 1 << 6
FLAG_ALLY_ENEMY_MINIMAP = 1 << 7
FLAG_MASK = 0xFF

FILTER_MODES = (
    "all",
    "followed_hero",
    "followed_team",
    "specific_player",
    "kills_only",
    "deaths_only",
)
FILTER_LABELS = (
    "All kills",
    "Followed hero",
    "Followed team",
    "Specific player",
    "Kills only",
    "Deaths only",
)
FILTER_CODE = {name: idx for idx, name in enumerate(FILTER_MODES)}

CORNERS = ("top_right", "top_left", "bottom_right", "bottom_left")
CORNER_LABELS = ("Top right", "Top left", "Bottom right", "Bottom left")
CORNER_CODE = {name: idx for idx, name in enumerate(CORNERS)}

TEAM_ANY = 0
TEAM_AMBER = 2
TEAM_SAPPHIRE = 3


def _clamp_f(value: Any, lo: float, hi: float, default: float) -> float:
    try:
        f = float(value)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(f):
        return default
    return max(lo, min(hi, f))


def _norm_filter(value: Any) -> str:
    if isinstance(value, int) and 0 <= value < len(FILTER_MODES):
        return FILTER_MODES[value]
    key = str(value or "all").strip().lower()
    return key if key in FILTER_CODE else "all"


def _norm_corner(value: Any) -> str:
    if isinstance(value, int) and 0 <= value < len(CORNERS):
        return CORNERS[value]
    key = str(value or "top_right").strip().lower()
    return key if key in CORNER_CODE else "top_right"


def _norm_team(value: Any) -> int:
    try:
        t = int(value)
    except (TypeError, ValueError):
        return TEAM_ANY
    return t if t in (TEAM_AMBER, TEAM_SAPPHIRE) else TEAM_ANY


@dataclass(frozen=True)
class KillFeedConfig:
    """Clean Kill-Feed overlay filters and Follow-only Projectile Follow settings."""

    enabled: bool = False
    show_portraits: bool = True
    team_colors: bool = True
    include_objectives: bool = False
    filter_mode: str = "all"
    target_player: int = 0
    target_team: int = TEAM_ANY
    corner: str = "top_right"
    max_rows: int = 5
    duration_s: float = 5.5
    fade_s: float = 0.5
    scale: float = 1.0
    # Strictly inside Follow (never Bone):
    projectile_follow: bool = False
    projectile_return_hero: bool = True
    projectile_target: int = 0
    projectile_behind: float = 120.0
    projectile_height: float = 32.0
    projectile_return_s: float = 0.6
    # Replay True POV state & perspective flags:
    true_pov_active: bool = False
    ally_enemy_minimap: bool = False

    def normalized(self) -> "KillFeedConfig":
        rows = max(1, min(8, int(self.max_rows)))
        return KillFeedConfig(
            enabled=bool(self.enabled),
            show_portraits=bool(self.show_portraits),
            team_colors=bool(self.team_colors),
            include_objectives=bool(self.include_objectives),
            filter_mode=_norm_filter(self.filter_mode),
            target_player=max(0, int(self.target_player) & 0xFFFFFFFF),
            target_team=_norm_team(self.target_team),
            corner=_norm_corner(self.corner),
            max_rows=rows,
            duration_s=_clamp_f(self.duration_s, 1.0, 15.0, 5.5),
            fade_s=_clamp_f(self.fade_s, 0.0, 3.0, 0.5),
            scale=_clamp_f(self.scale, 0.65, 1.60, 1.0),
            projectile_follow=bool(self.projectile_follow),
            projectile_return_hero=bool(self.projectile_return_hero),
            projectile_target=max(0, int(self.projectile_target) & 0xFFFFFFFF),
            projectile_behind=_clamp_f(self.projectile_behind, 24.0, 900.0, 120.0),
            projectile_height=_clamp_f(self.projectile_height, -200.0, 300.0, 32.0),
            projectile_return_s=_clamp_f(self.projectile_return_s, 0.0, 3.0, 0.6),
            true_pov_active=bool(self.true_pov_active),
            ally_enemy_minimap=bool(self.ally_enemy_minimap),
        )

    def is_default(self) -> bool:
        return self.normalized() == KillFeedConfig()

    def updated(self, **changes: Any) -> "KillFeedConfig":
        return replace(self, **changes).normalized()

    def to_dict(self) -> dict[str, Any]:
        c = self.normalized()
        return {
            "enabled": c.enabled,
            "show_portraits": c.show_portraits,
            "team_colors": c.team_colors,
            "include_objectives": c.include_objectives,
            "filter_mode": c.filter_mode,
            "target_player": c.target_player,
            "target_team": c.target_team,
            "corner": c.corner,
            "max_rows": c.max_rows,
            "duration_s": round(c.duration_s, 3),
            "fade_s": round(c.fade_s, 3),
            "scale": round(c.scale, 3),
            "projectile_follow": c.projectile_follow,
            "projectile_return_hero": c.projectile_return_hero,
            "projectile_target": c.projectile_target,
            "projectile_behind": round(c.projectile_behind, 2),
            "projectile_height": round(c.projectile_height, 2),
            "projectile_return_s": round(c.projectile_return_s, 3),
            "ally_enemy_minimap": c.ally_enemy_minimap,
        }

    @classmethod
    def from_dict(cls, raw: Any) -> "KillFeedConfig":
        if isinstance(raw, cls):
            return raw.normalized()
        if not isinstance(raw, dict):
            return cls()
        return cls(
            enabled=bool(raw.get("enabled", False)),
            show_portraits=bool(raw.get("show_portraits", True)),
            team_colors=bool(raw.get("team_colors", True)),
            include_objectives=bool(raw.get("include_objectives", False)),
            filter_mode=raw.get("filter_mode", "all"),
            target_player=int(raw.get("target_player", 0) or 0),
            target_team=int(raw.get("target_team", TEAM_ANY) or 0),
            corner=raw.get("corner", "top_right"),
            max_rows=int(raw.get("max_rows", 5) or 5),
            duration_s=raw.get("duration_s", 5.5),
            fade_s=raw.get("fade_s", 0.5),
            scale=raw.get("scale", 1.0),
            projectile_follow=bool(raw.get("projectile_follow", False)),
            projectile_return_hero=bool(raw.get("projectile_return_hero", True)),
            projectile_target=int(raw.get("projectile_target", 0) or 0),
            projectile_behind=raw.get("projectile_behind", 120.0),
            projectile_height=raw.get("projectile_height", 32.0),
            projectile_return_s=raw.get("projectile_return_s", 0.6),
            true_pov_active=bool(raw.get("true_pov_active", False)),
            ally_enemy_minimap=bool(raw.get("ally_enemy_minimap", False)),
        ).normalized()


def pack(config: KillFeedConfig, *, sequence: int = 2,
         player_teams: Sequence[int] = (),
         followed_userid: int = 0,
         followed_team: int = TEAM_ANY) -> bytes:
    """Pack a 128-byte DLYKFD01 seqlocked wire block."""
    c = config.normalized()
    flags = 0
    if c.enabled:
        flags |= FLAG_ENABLED
    if c.show_portraits:
        flags |= FLAG_SHOW_PORTRAITS
    if c.team_colors:
        flags |= FLAG_TEAM_COLORS
    if c.include_objectives:
        flags |= FLAG_INCLUDE_OBJECTIVES
    if c.projectile_follow:
        flags |= FLAG_PROJECTILE_FOLLOW
    if c.projectile_return_hero:
        flags |= FLAG_PROJECTILE_RETURN_HERO
    if c.true_pov_active:
        flags |= FLAG_TRUE_POV_ACTIVE
    if c.ally_enemy_minimap:
        flags |= FLAG_ALLY_ENEMY_MINIMAP
    teams = [0] * 32
    for idx, team in enumerate(player_teams[:32]):
        teams[idx] = _norm_team(team)
    seq = int(sequence) & 0xFFFFFFFE
    return WIRE_STRUCT.pack(
        MAGIC,
        seq,
        ABI,
        flags,
        c.target_player & 0xFFFFFFFF,
        FILTER_CODE[c.filter_mode],
        c.target_team,
        CORNER_CODE[c.corner],
        c.max_rows,
        c.duration_s,
        c.fade_s,
        c.scale,
        c.projectile_behind,
        c.projectile_height,
        c.projectile_return_s,
        c.projectile_target & 0xFFFFFFFF,
        *teams,
        max(0, int(followed_userid)) & 0xFFFFFFFF,
        _norm_team(followed_team),
        0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
    )


def unpack(data: bytes) -> dict[str, Any]:
    if len(data) < WIRE_STRUCT.size:
        raise ValueError("DLYKFD01 buffer too short")
    vals = WIRE_STRUCT.unpack_from(data, 0)
    magic, seq, abi, flags, target_player = vals[0:5]
    if magic != MAGIC or abi != ABI or (flags & ~FLAG_MASK) != 0:
        raise ValueError("Invalid DLYKFD01 header")
    filter_code, target_team, corner_code, max_rows = vals[5:9]
    duration_s, fade_s, scale, proj_behind, proj_height, proj_return_s, proj_target = vals[9:16]
    teams = list(vals[16:48])
    followed_userid, followed_team = vals[48], vals[49]
    cfg = KillFeedConfig(
        enabled=bool(flags & FLAG_ENABLED),
        show_portraits=bool(flags & FLAG_SHOW_PORTRAITS),
        team_colors=bool(flags & FLAG_TEAM_COLORS),
        include_objectives=bool(flags & FLAG_INCLUDE_OBJECTIVES),
        filter_mode=FILTER_MODES[filter_code] if filter_code < len(FILTER_MODES) else "all",
        target_player=target_player,
        target_team=target_team,
        corner=CORNERS[corner_code] if corner_code < len(CORNERS) else "top_right",
        max_rows=max_rows,
        duration_s=duration_s,
        fade_s=fade_s,
        scale=scale,
        projectile_follow=bool(flags & FLAG_PROJECTILE_FOLLOW),
        projectile_return_hero=bool(flags & FLAG_PROJECTILE_RETURN_HERO),
        projectile_target=proj_target,
        projectile_behind=proj_behind,
        projectile_height=proj_height,
        projectile_return_s=proj_return_s,
        true_pov_active=bool(flags & FLAG_TRUE_POV_ACTIVE),
        ally_enemy_minimap=bool(flags & FLAG_ALLY_ENEMY_MINIMAP),
    ).normalized()
    return {
        "sequence": seq,
        "config": cfg,
        "player_teams": teams,
        "followed_userid": followed_userid,
        "followed_team": followed_team,
    }


KILLFEED_DEFAULT = KillFeedConfig()
