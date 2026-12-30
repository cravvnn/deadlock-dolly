"""Per-camera-kind HUD presets (W1-8, project format version 30).

Maps each camera kind (``free``, ``path``, ``follow``, ``pov``) to one of four
HUD presets (``clean``, ``clean_killfeed``, ``broadcast``, ``pov_full``).
Non-Color export plates (``world``, ``players``, ``effects``, ``sky``,
``depth``) always resolve to ``clean`` so auxiliary plates never bake HUD
elements.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
from typing import Any

CAMERA_KINDS = ("free", "path", "follow", "pov")
HUD_PRESETS = ("clean", "clean_killfeed", "broadcast", "pov_full")
HUD_PRESET_LABELS = {
    "clean": "No HUD",
    "clean_killfeed": "Killfeed only",
    "broadcast": "Spectator HUD",
    "pov_full": "Full HUD",
}

# Precedence when a shot mixes sources: POV > Follow > Path > Free.
CAMERA_KIND_PRECEDENCE = {kind: idx for idx, kind in enumerate(CAMERA_KINDS)}

NON_COLOR_PLATES = frozenset({"world", "players", "effects", "sky", "depth"})

# Concrete Source 2 console variables per preset. `citadel_hud_hide_own_health`
# is only set to 0 when the caller confirms a verified hero context (matching
# HudOwnership.tla `PovOwnHealthGuarded`).
HUD_PRESET_CVARS: dict[str, dict[str, float]] = {
    "clean": {
        "citadel_hud_visible": 0.0,
        "citadel_hide_replay_hud": 1.0,
        "hud_free_cursor": 0.0,
        "citadel_hud_hide_own_health": 1.0,
        "r_drawviewmodel": 0.0,
    },
    "clean_killfeed": {
        "citadel_hud_visible": 0.0,
        "citadel_hide_replay_hud": 1.0,
        "hud_free_cursor": 0.0,
        "citadel_hud_hide_own_health": 1.0,
        "r_drawviewmodel": 0.0,
    },
    "broadcast": {
        "citadel_hud_visible": 1.0,
        "citadel_hide_replay_hud": 1.0,
        "hud_free_cursor": 0.0,
        "citadel_hud_hide_own_health": 1.0,
        "r_drawviewmodel": 0.0,
    },
    "pov_full": {
        "citadel_hud_visible": 1.0,
        "citadel_hide_replay_hud": 1.0,
        "hud_free_cursor": 0.0,
        "citadel_hud_hide_own_health": 0.0,
        "r_drawviewmodel": 1.0,
    },
}


@dataclass(frozen=True)
class HudPresets:
    follows_camera_kind: bool = True
    free: str = "clean"
    path: str = "clean"
    follow: str = "clean"
    pov: str = "pov_full"

    def validate(self) -> "HudPresets":
        if type(self.follows_camera_kind) is not bool:
            raise ValueError("HUD follows camera kind must be true or false")
        for kind in CAMERA_KINDS:
            val = getattr(self, kind)
            if val not in HUD_PRESETS:
                raise ValueError(f"Unknown HUD preset for {kind}: {val!r}")
        return self

    def is_default(self) -> bool:
        return self == HUD_PRESETS_DEFAULT

    def preset_for(self, kind: str) -> str:
        if kind not in CAMERA_KINDS:
            raise ValueError(f"Unknown camera kind: {kind!r}")
        return getattr(self, kind)

    def resolve(self, kind: str, *, plate: str = "color") -> str:
        """Resolve effective HUD preset for `kind` and export `plate`.

        Auxiliary non-Color plates always force ``clean`` regardless of preset.
        """
        if kind not in CAMERA_KINDS:
            raise ValueError(f"Unknown camera kind: {kind!r}")
        if str(plate or "color").lower() in NON_COLOR_PLATES:
            return "clean"
        return getattr(self, kind)

    def with_enabled(self, enabled: bool) -> "HudPresets":
        return replace(self, follows_camera_kind=bool(enabled)).validate()

    def with_kind_preset(self, kind: str, preset: str) -> "HudPresets":
        if kind not in CAMERA_KINDS:
            raise ValueError(f"Unknown camera kind: {kind!r}")
        if preset not in HUD_PRESETS:
            raise ValueError(f"Unknown HUD preset: {preset!r}")
        return replace(self, **{kind: preset}).validate()

    def pack_follow_reserved(self, base_options: int = 0) -> int:
        """Pack HUD preset state into `EditorFollowConfig.reserved` bits 2 and 4..11.

        Preserves Follow rig option bits 0 (custom_offsets), 1 (hero_chase), and
        3 (steady_crouch).
        """
        self.validate()
        bits = int(base_options) & 0xB
        if self.follows_camera_kind:
            bits |= 1 << 2
        for idx, kind in enumerate(CAMERA_KINDS):
            code = HUD_PRESETS.index(getattr(self, kind)) & 0x3
            bits |= code << (4 + idx * 2)
        return bits

    @classmethod
    def unpack_follow_reserved(cls, reserved: int) -> "HudPresets":
        follows = bool(int(reserved) & (1 << 2))
        if not follows and not (int(reserved) & 0xFF0):
            return cls(follows_camera_kind=False)
        vals = {}
        for idx, kind in enumerate(CAMERA_KINDS):
            code = (int(reserved) >> (4 + idx * 2)) & 0x3
            vals[kind] = HUD_PRESETS[code]
        return cls(follows_camera_kind=follows, **vals).validate()

    def to_dict(self) -> dict[str, Any]:
        self.validate()
        return {
            "follows_camera_kind": self.follows_camera_kind,
            "free": self.free,
            "path": self.path,
            "follow": self.follow,
            "pov": self.pov,
        }

    @classmethod
    def from_dict(cls, value: Any) -> "HudPresets":
        if not isinstance(value, dict):
            raise ValueError("HUD presets must be an object")
        allowed = {"follows_camera_kind", *CAMERA_KINDS}
        extra = set(value) - allowed
        if extra:
            raise ValueError(f"Unknown HUD presets field: {sorted(extra)[0]}")
        kwargs: dict[str, Any] = {}
        if "follows_camera_kind" in value:
            if type(value["follows_camera_kind"]) is not bool:
                raise ValueError("HUD follows_camera_kind must be true or false")
            kwargs["follows_camera_kind"] = value["follows_camera_kind"]
        for kind in CAMERA_KINDS:
            if kind in value:
                kwargs[kind] = value[kind]
        return cls(**kwargs).validate()


HUD_PRESETS_DEFAULT = HudPresets()


def preset_uses_native_killfeed(preset: str) -> bool:
    return preset == "clean_killfeed"


def preset_cvar_targets(preset: str, *, allow_own_health: bool = False) -> dict[str, float]:
    """Return concrete Source 2 cvar targets for `preset`.

    When `allow_own_health` is False, `citadel_hud_hide_own_health` is forced to
    `1.0` even for `pov_full` so own-health HUD is never exposed without a
    verified hero context.
    """
    if preset not in HUD_PRESET_CVARS:
        raise ValueError(f"Unknown HUD preset: {preset!r}")
    targets = dict(HUD_PRESET_CVARS[preset])
    if not allow_own_health:
        targets["citadel_hud_hide_own_health"] = 1.0
    return targets


def cvar_diff(current: dict[str, float], target_preset: str, *,
              allow_own_health: bool = False) -> dict[str, float]:
    """Return only the cvars whose value differs from `current`."""
    targets = preset_cvar_targets(target_preset, allow_own_health=allow_own_health)
    return {name: val for name, val in targets.items() if current.get(name) != val}


def highest_precedence_kind(*kinds: str) -> str:
    best = "free"
    for kind in kinds:
        if kind in CAMERA_KIND_PRECEDENCE and CAMERA_KIND_PRECEDENCE[kind] > CAMERA_KIND_PRECEDENCE[best]:
            best = kind
    return best
