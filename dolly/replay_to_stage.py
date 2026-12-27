"""Replay-to-Stage Static "Freeze Match Moment" Snapshot (L2-01).

Captures a frozen beat from a live Deadlock replay (zero new engine hooks, zero
shared-memory ABI changes, zero ``.dem`` mutation) and materializes it as a
valid, editable Stage :class:`dolly.path.Project` saved under ``Shots/Stage``.

Pipeline:
1. :func:`snapshot_from_bridge_status` reads camera pose/FOV, tick, demo name,
   and live hero roster from Dolly's existing bridge status and roster payloads.
2. :func:`resolve_hero_model_path` maps replay hero IDs, internal codenames
   (``hero_atlas``, ``orion``, ``gigawatt``, ...), display names, or raw VPK
   paths onto validated stock ``.vmdl_c`` hero body paths from
   :mod:`dolly.vpk_models`.
3. :func:`build_stage_project_from_moment` creates an editable Stage ``Project``
   normalized to ``dl_midtown`` or ``dl_hideout``, placing each living hero as a
   riggable Stage actor at exact world ``(x, y, z, yaw)`` with optional static
   pose/clip state, locking the initial camera to the frozen replay view, and
   recording read-only ``replay_moment`` provenance (``source_demo``,
   ``source_tick``, hero slot->uid mapping).
4. :func:`attach_bone_strips_to_stage_project` provides the clean extension seam
   for ``L2-02`` (Animated Replay-to-Stage Bone Strip Lift) once the ``L4-08``
   skeletal readback oracle gate is satisfied.
"""
from __future__ import annotations

import copy
from dataclasses import dataclass, field
import math
from pathlib import Path, PurePosixPath
import re
from typing import Any, Iterable, Mapping, Sequence

from . import anim_timeline, file_ops, rig_pose, stage_mode, vpk_models
from .object_library import STOCK_PROP_ID
from .object_model import NAME_MAX, PlacedObject, assign_uids, is_character_model
from .path import Keyframe, MAX_OBJECTS, NEW_SHOT_INTERPOLATION, Project, STANDARD_ASPECT

REPLAY_MOMENT_METADATA_VERSION = 1
DEFAULT_HOLD_DURATION_S = 5.0
DEFAULT_CAMERA_FOV = 90.0
MIN_CAMERA_FOV = 1.0
MAX_CAMERA_FOV = 179.0

# Deadlock numeric hero_id -> internal VPK codename (matching vpk_models).
HERO_ID_TO_CODENAME: dict[int, str] = {
    1: "inferno",
    2: "gigawatt",
    3: "hornet",
    4: "geist",
    6: "abrams",
    7: "wraith",
    8: "mcginnis",
    10: "chrono",
    11: "dynamo",
    12: "kelvin",
    13: "haze",
    14: "astro",
    15: "bebop",
    16: "nano",
    17: "archer",
    18: "digger",
    19: "shiv",
    20: "ivy",
    25: "warden",
    27: "yamato",
    31: "lash",
    35: "viscous",
    50: "pocket",
    52: "mirage",
    58: "viper",
    60: "magician",
    63: "vampirebat",
    64: "doorman",
    66: "punkgoat",
    67: "bookworm",
    68: "drifter",
    69: "frank",
    72: "familiar",
    73: "fencer",
    74: "werewolf",
    75: "necro",
    76: "priest",
    77: "unicorn",
}

_NON_ALNUM_RE = re.compile(r"[^a-z0-9_]+")
_STAGE_MAP_ALIASES: dict[str, str] = {
    "dl_hideout": stage_mode.HIDEOUT_MAP,
    "hideout": stage_mode.HIDEOUT_MAP,
    "dl_midtown": stage_mode.MIDTOWN_MAP,
    "midtown": stage_mode.MIDTOWN_MAP,
    "street_test": stage_mode.MIDTOWN_MAP,
}


def _build_hero_path_tables() -> tuple[dict[str, str], dict[str, str]]:
    codename_to_path: dict[str, str] = {}

    for view in sorted(vpk_models._CURRENT_HERO_PATHS):
        stem = view.rsplit("/", 1)[-1].casefold()
        full_path = f"{view}.vmdl_c"
        codename_to_path.setdefault(stem, full_path)
        if stem == "gigawatt_prisoner":
            codename_to_path.setdefault("gigawatt", full_path)

    for view in sorted(vpk_models._LEGACY_HERO_PATHS):
        stem = view.rsplit("/", 1)[-1].casefold()
        full_path = f"{view}.vmdl_c"
        codename_to_path.setdefault(stem, full_path)

    # Wire legacy/alternate codename aliases (atlas -> abrams, orion -> archer, etc.).
    for canonical, aliases in vpk_models.HERO_SEARCH_ALIASES.items():
        target = codename_to_path.get(canonical)
        if target:
            for alias in aliases:
                codename_to_path.setdefault(alias.casefold(), target)

    display_to_codename: dict[str, str] = {}
    for codename, display in vpk_models.HERO_DISPLAY_NAMES.items():
        if codename in codename_to_path:
            key = _normalize_token(display)
            if key and key not in display_to_codename:
                display_to_codename[key] = codename
            compact = key.replace("_", "")
            if compact and compact not in display_to_codename:
                display_to_codename[compact] = codename

    extra_aliases = {
        "mo_and_krill": "digger",
        "mokrill": "digger",
        "mo_krill": "digger",
        "krill": "digger",
        "grey_talon": "archer",
        "greytalon": "archer",
        "orion": "archer",
        "lady_geist": "geist",
        "ladygeist": "geist",
        "ghost": "geist",
        "atlas": "abrams",
        "forge": "mcginnis",
        "engineer": "mcginnis",
        "synth": "pocket",
        "tengu": "ivy",
        "kali": "nano",
        "seven": "gigawatt",
        "infernus": "inferno",
        "vindicta": "hornet",
        "holliday": "astro",
        "paradox": "chrono",
        "calico": "nano",
        "sinclair": "magician",
        "vyper": "viper",
        "billy": "punkgoat",
        "paige": "bookworm",
        "mina": "vampirebat",
        "victor": "frank",
        "silver": "werewolf",
        "apollo": "fencer",
        "rem": "familiar",
        "graves": "necro",
        "venator": "priest",
        "celeste": "unicorn",
        "the_doorman": "doorman",
    }
    for alias, canonical in extra_aliases.items():
        if canonical in codename_to_path:
            display_to_codename.setdefault(alias, canonical)
            codename_to_path.setdefault(alias, codename_to_path[canonical])

    return codename_to_path, display_to_codename


def _normalize_token(text: object) -> str:
    raw = str(text or "").strip().casefold()
    if not raw:
        return ""
    cleaned = _NON_ALNUM_RE.sub("_", raw).strip("_")
    return cleaned


_CODENAME_TO_VPK_PATH, _DISPLAY_TO_CODENAME = _build_hero_path_tables()


def _finite_float(value: Any, default: float = 0.0) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return float(default)
    result = float(value)
    return result if math.isfinite(result) else float(default)


def _finite_vec3(value: Any, default: tuple[float, float, float] = (0.0, 0.0, 0.0)
                 ) -> tuple[float, float, float]:
    if isinstance(value, (list, tuple)) and len(value) >= 3:
        return (
            _finite_float(value[0], default[0]),
            _finite_float(value[1], default[1]),
            _finite_float(value[2], default[2]),
        )
    return default


def _clamp_fov(value: Any, default: float = DEFAULT_CAMERA_FOV) -> float:
    fov = _finite_float(value, default)
    if not (MIN_CAMERA_FOV <= fov <= MAX_CAMERA_FOV):
        return float(default)
    return fov


def _validate_stock_character_vmdl(path: str) -> str | None:
    if not isinstance(path, str):
        return None
    text = path.strip().replace("\\", "/")
    if not text:
        return None
    if text.casefold().endswith(".vmdl"):
        text = text + "_c"
    text = vpk_models.canonical_model_path(text)
    if not text or len(text.encode("utf-8")) >= 256:
        return None
    pure = PurePosixPath(text)
    if (pure.is_absolute() or ".." in pure.parts or "\\" in text
            or str(pure) != text
            or text.casefold().startswith(("custom/", "addons/"))
            or not text.casefold().startswith("models/")
            or not text.casefold().endswith(".vmdl_c")
            or text.casefold() in ("models/error.vmdl_c", "error.vmdl_c")):
        return None
    if not is_character_model(text):
        return None
    return text


def normalize_stage_map(map_name: str | None, *, allow_custom: bool = False) -> str:
    token = _normalize_token(map_name)
    if token in _STAGE_MAP_ALIASES:
        return stage_mode.validate_stage_map(_STAGE_MAP_ALIASES[token])
    if allow_custom and token:
        try:
            return stage_mode.validate_stage_map(token, allow_custom=True)
        except ValueError:
            pass
    return stage_mode.validate_stage_map(stage_mode.MIDTOWN_MAP)


def resolve_hero_model_path(
    hero_name: str = "",
    *,
    hero_id: str | int | None = None,
    model_path: str = "",
    catalog_models: Iterable[str] | None = None,
) -> str | None:
    direct = _validate_stock_character_vmdl(model_path)
    if direct is not None:
        return direct

    candidates: list[str] = []
    if isinstance(hero_id, int) and not isinstance(hero_id, bool):
        mapped = HERO_ID_TO_CODENAME.get(hero_id)
        if mapped:
            candidates.append(mapped)
    elif isinstance(hero_id, str) and hero_id.strip():
        stripped = hero_id.strip()
        if stripped.isdigit():
            mapped = HERO_ID_TO_CODENAME.get(int(stripped))
            if mapped:
                candidates.append(mapped)
        candidates.append(stripped)

    if isinstance(hero_name, str) and hero_name.strip():
        candidates.append(hero_name.strip())

    if isinstance(model_path, str) and model_path.strip():
        norm_raw = model_path.strip().replace("\\", "/")
        low_raw = norm_raw.casefold()
        pure_raw = PurePosixPath(norm_raw)
        unsafe = (
            pure_raw.is_absolute()
            or ".." in pure_raw.parts
            or low_raw.startswith(("custom/", "addons/"))
            or low_raw in ("models/error.vmdl_c", "error.vmdl_c")
            or (low_raw.startswith("models/") and not is_character_model(norm_raw))
        )
        if not unsafe:
            stem = pure_raw.name
            for suffix in (".vmdl_c", ".vmdl"):
                if stem.casefold().endswith(suffix):
                    stem = stem[:-len(suffix)]
            if stem:
                candidates.append(stem)

    for raw in candidates:
        tok = _normalize_token(raw)
        if not tok:
            continue
        variants = [tok]
        if tok.startswith("hero_"):
            variants.append(tok[5:])
        if tok.startswith("citadel_hero_"):
            variants.append(tok[13:])
        compact = tok.replace("_", "")
        if compact not in variants:
            variants.append(compact)

        for variant in variants:
            if variant in _CODENAME_TO_VPK_PATH:
                resolved = _validate_stock_character_vmdl(_CODENAME_TO_VPK_PATH[variant])
                if resolved is not None:
                    return resolved
            codename = _DISPLAY_TO_CODENAME.get(variant)
            if codename and codename in _CODENAME_TO_VPK_PATH:
                resolved = _validate_stock_character_vmdl(_CODENAME_TO_VPK_PATH[codename])
                if resolved is not None:
                    return resolved

    if catalog_models is not None:
        tokens = {_normalize_token(c).removeprefix("hero_") for c in candidates if _normalize_token(c)}
        for entry in catalog_models:
            valid = _validate_stock_character_vmdl(entry)
            if valid is None:
                continue
            code = vpk_models.hero_codename(valid)
            if code and code in tokens:
                return valid
    return None


def resolve_hero_display_name(
    hero_name: str = "",
    *,
    hero_id: str | int | None = None,
    model_path: str = "",
) -> str:
    if model_path:
        label = vpk_models.hero_display_name(model_path)
        if label:
            return label
    resolved = resolve_hero_model_path(hero_name, hero_id=hero_id, model_path=model_path)
    if resolved:
        label = vpk_models.hero_display_name(resolved)
        if label:
            return label
    if isinstance(hero_name, str) and hero_name.strip():
        clean = hero_name.strip()
        if clean.casefold().startswith("hero_"):
            clean = clean[5:].replace("_", " ").title()
        return clean[:NAME_MAX]
    if isinstance(hero_id, int) and not isinstance(hero_id, bool):
        code = HERO_ID_TO_CODENAME.get(hero_id)
        if code and code in vpk_models.HERO_DISPLAY_NAMES:
            return vpk_models.HERO_DISPLAY_NAMES[code]
        return f"Hero {hero_id}"
    if isinstance(hero_id, str) and hero_id.strip():
        return hero_id.strip()[:NAME_MAX]
    return "Hero"


# Canonical stock model fallbacks for Deadlock map objectives / NPCs / gameplay props
# when a replay entity supplies only a designer name or uncompiled .vmdl path.
_SCENE_ENTITY_MODEL_FALLBACKS: dict[str, str] = {
    "npc_boss_tier1": "models/npc/boss_tier_01_brazier_guardian/boss_tier_01_brazier_guardian.vmdl_c",
    "npc_barrack_boss": "models/npc/boss_defense/boss_defense.vmdl_c",
    "npc_boss_tier2": "models/npc/boss_tier_02_sun_walker_v2/boss_tier_02_sun_walker.vmdl_c",
    "npc_boss_tier3": "models/npc/patron_amber/patron_amber.vmdl_c",
    "npc_boss_mid": "models/npc/midboss/midboss.vmdl_c",
    "destroyable_building": "models/npc/core_shrine/core_shrine.vmdl_c",
    "npc_trooper": "models/npc_units/troopers/amber_trooper_01/amber_trooper_01.vmdl_c",
    "npc_trooper_neutral": "models/npc/neutral_drain_creature/neutral_drain_creature.vmdl_c",
    "npc_turret": "models/heroes_wip/mcginnis/turret/turret.vmdl_c",
    "citadel_breakable_prop": "models/props_gameplay/gold_crate.vmdl_c",
}

_SCENE_KIND_LABELS: dict[str, str] = {
    "guardian": "Guardian",
    "walker": "Walker",
    "patron": "Patron",
    "shrine": "Shrine",
    "mid_boss": "Mid Boss",
    "trooper": "Trooper",
    "neutral": "Neutral",
    "turret": "Turret",
    "npc": "NPC",
    "ragdoll": "Ragdoll",
    "breakable": "Crate",
    "prop": "Prop",
}


def resolve_scene_entity_model_path(
    model_path: str | None = None,
    *,
    designer_name: str | None = None,
    kind: str | None = None,
    catalog_models: Iterable[str] | None = None,
) -> str | None:
    catalog_set: set[str] | None = None
    if catalog_models is not None:
        catalog_set = {str(p).strip().replace("\\", "/").casefold() for p in catalog_models if p}

    candidates: list[str] = []
    if isinstance(model_path, str) and model_path.strip():
        raw = model_path.strip().replace("\\", "/")
        low = raw.casefold()
        if low.startswith("models/"):
            if low.endswith(".vmdl"):
                raw = raw + "_c"
            if raw.casefold().endswith(".vmdl_c"):
                candidates.append(raw)

    dn = str(designer_name or "").strip().casefold()
    if dn in _SCENE_ENTITY_MODEL_FALLBACKS:
        candidates.append(_SCENE_ENTITY_MODEL_FALLBACKS[dn])
    else:
        for key, path in _SCENE_ENTITY_MODEL_FALLBACKS.items():
            if key in dn:
                candidates.append(path)
                break

    k = str(kind or "").strip().casefold()
    kind_fallback = {
        "guardian": _SCENE_ENTITY_MODEL_FALLBACKS["npc_boss_tier1"],
        "walker": _SCENE_ENTITY_MODEL_FALLBACKS["npc_boss_tier2"],
        "patron": _SCENE_ENTITY_MODEL_FALLBACKS["npc_boss_tier3"],
        "shrine": _SCENE_ENTITY_MODEL_FALLBACKS["destroyable_building"],
        "mid_boss": _SCENE_ENTITY_MODEL_FALLBACKS["npc_boss_mid"],
        "trooper": _SCENE_ENTITY_MODEL_FALLBACKS["npc_trooper"],
        "neutral": _SCENE_ENTITY_MODEL_FALLBACKS["npc_trooper_neutral"],
        "turret": _SCENE_ENTITY_MODEL_FALLBACKS["npc_turret"],
        "breakable": _SCENE_ENTITY_MODEL_FALLBACKS["citadel_breakable_prop"],
    }.get(k)
    if kind_fallback:
        candidates.append(kind_fallback)

    for cand in candidates:
        if catalog_set is None or cand.casefold() in catalog_set:
            return cand
    return candidates[0] if candidates else None


def resolve_scene_entity_display_name(
    *,
    kind: str = "",
    designer_name: str = "",
    model_path: str = "",
    display_name: str = "",
) -> str:
    if display_name.strip():
        return display_name.strip()[:NAME_MAX]
    mp = str(model_path or "").replace("\\", "/").casefold()
    if "patron_amber" in mp or "core_amber" in mp:
        return "Amber Patron"
    if "patron_sapphire" in mp or "core_sapphire" in mp:
        return "Sapphire Patron"
    if "brazier_guardian" in mp or "boss_tier_01" in mp:
        return "Guardian"
    if "boss_defense" in mp:
        return "Base Guardian"
    if "sun_walker" in mp or "boss_tier_02" in mp or "boss_tier2" in mp:
        return "Walker"
    if "core_shrine" in mp:
        return "Shrine"
    if "midboss" in mp:
        return "Mid Boss"
    if "amber_medic" in mp:
        return "Amber Medic"
    if "sapphire_medic" in mp:
        return "Sapphire Medic"
    if "amber_trooper" in mp:
        return "Amber Trooper"
    if "sapphire_trooper" in mp:
        return "Sapphire Trooper"
    if "gold_crate" in mp:
        return "Gold Crate"
    if "crystal_crate" in mp:
        return "Crystal Crate"
    if "turret" in mp:
        return "Turret"
    k = str(kind or "").strip().casefold()
    if k == "ragdoll":
        hero_label = vpk_models.hero_display_name(model_path) if model_path else ""
        if hero_label:
            return f"{hero_label} (Ragdoll)"[:NAME_MAX]
        return "Ragdoll"
    if k in _SCENE_KIND_LABELS:
        return _SCENE_KIND_LABELS[k]
    if mp:
        stem = PurePosixPath(mp).stem
        if stem.endswith(".vmdl"):
            stem = stem[:-5]
        clean = stem.replace("_", " ").strip().title()
        if clean:
            return clean[:NAME_MAX]
    if designer_name.strip():
        return designer_name.strip().replace("_", " ").title()[:NAME_MAX]
    return "Scene Prop"


@dataclass(frozen=True)
class FrozenSceneEntitySnapshot:

    entity_slot: int
    kind: str = "prop"
    designer_name: str = ""
    display_name: str = ""
    model_path: str = ""
    position: tuple[float, float, float] = (0.0, 0.0, 0.0)
    angles: tuple[float, float, float] = (0.0, 0.0, 0.0)
    scale: float = 1.0
    priority: int = 3
    pose_patch: dict[str, Any] | None = None

    def to_dict(self) -> dict[str, Any]:
        result: dict[str, Any] = {
            "entity_slot": int(self.entity_slot),
            "kind": str(self.kind),
            "designer_name": str(self.designer_name),
            "display_name": str(self.display_name),
            "model_path": str(self.model_path),
            "position": [float(v) for v in self.position],
            "angles": [float(v) for v in self.angles],
            "scale": float(self.scale),
            "priority": int(self.priority),
        }
        if self.pose_patch:
            result["pose_patch"] = copy.deepcopy(self.pose_patch)
        return result

    @classmethod
    def from_dict(cls, raw: Mapping[str, Any]) -> "FrozenSceneEntitySnapshot":
        if not isinstance(raw, Mapping):
            raise ValueError("FrozenSceneEntitySnapshot must be a mapping")
        pose = raw.get("pose_patch")
        return cls(
            entity_slot=max(0, int(raw.get("entity_slot", 0))),
            kind=str(raw.get("kind", "prop")),
            designer_name=str(raw.get("designer_name", "")),
            display_name=str(raw.get("display_name", "")),
            model_path=str(raw.get("model_path", "")),
            position=_finite_vec3(raw.get("position")),
            angles=_finite_vec3(raw.get("angles")),
            scale=max(0.05, min(20.0, _finite_float(raw.get("scale", 1.0), 1.0))),
            priority=max(1, min(5, int(raw.get("priority", 3)))),
            pose_patch=copy.deepcopy(pose) if isinstance(pose, dict) and pose else None,
        )

@dataclass(frozen=True)
class FrozenHeroSnapshot:

    slot: int
    hero_id: str | int
    hero_name: str
    model_path: str
    team: int = 0
    position: tuple[float, float, float] = (0.0, 0.0, 0.0)
    angles: tuple[float, float, float] = (0.0, 0.0, 0.0)
    alive: bool = True
    pose_patch: dict[str, Any] | None = None
    clip_path: str | None = None
    clip_time: float | None = None
    preserve_pitch_roll: bool = False

    def to_dict(self) -> dict[str, Any]:
        result: dict[str, Any] = {
            "slot": int(self.slot),
            "hero_id": self.hero_id,
            "hero_name": str(self.hero_name),
            "model_path": str(self.model_path),
            "team": int(self.team),
            "position": [float(v) for v in self.position],
            "angles": [float(v) for v in self.angles],
            "alive": bool(self.alive),
        }
        if self.pose_patch:
            result["pose_patch"] = copy.deepcopy(self.pose_patch)
        if self.clip_path:
            result["clip_path"] = str(self.clip_path)
        if self.clip_time is not None:
            result["clip_time"] = float(self.clip_time)
        if self.preserve_pitch_roll:
            result["preserve_pitch_roll"] = True
        return result

    @classmethod
    def from_dict(cls, raw: Mapping[str, Any]) -> "FrozenHeroSnapshot":
        if not isinstance(raw, Mapping):
            raise ValueError("FrozenHeroSnapshot must be a mapping")
        pose = raw.get("pose_patch")
        clip_path = raw.get("clip_path")
        clip_time = raw.get("clip_time")
        return cls(
            slot=max(0, int(raw.get("slot", 0))),
            hero_id=raw.get("hero_id", ""),
            hero_name=str(raw.get("hero_name", "")),
            model_path=str(raw.get("model_path", "")),
            team=int(raw.get("team", 0)),
            position=_finite_vec3(raw.get("position")),
            angles=_finite_vec3(raw.get("angles")),
            alive=bool(raw.get("alive", True)),
            pose_patch=copy.deepcopy(pose) if isinstance(pose, dict) and pose else None,
            clip_path=str(clip_path) if isinstance(clip_path, str) and clip_path.strip() else None,
            clip_time=_finite_float(clip_time, 0.0) if clip_time is not None else None,
            preserve_pitch_roll=bool(raw.get("preserve_pitch_roll", False)),
        )


@dataclass(frozen=True)
class ReplayMomentSnapshot:

    map_name: str
    demo_path: str
    tick: int
    match_time_s: float
    camera_position: tuple[float, float, float]
    camera_angles: tuple[float, float, float]
    camera_fov: float = DEFAULT_CAMERA_FOV
    heroes: tuple[FrozenHeroSnapshot, ...] = ()
    scene_entities: tuple[FrozenSceneEntitySnapshot, ...] = ()
    tick_rate: float = 64.0
    aspect_ratio: float = STANDARD_ASPECT

    def to_dict(self) -> dict[str, Any]:
        return {
            "map_name": str(self.map_name),
            "demo_path": str(self.demo_path),
            "tick": int(self.tick),
            "match_time_s": float(self.match_time_s),
            "camera_position": [float(v) for v in self.camera_position],
            "camera_angles": [float(v) for v in self.camera_angles],
            "camera_fov": float(self.camera_fov),
            "tick_rate": float(self.tick_rate),
            "aspect_ratio": float(self.aspect_ratio),
            "heroes": [hero.to_dict() for hero in self.heroes],
        }

    @classmethod
    def from_dict(cls, raw: Mapping[str, Any]) -> "ReplayMomentSnapshot":
        if not isinstance(raw, Mapping):
            raise ValueError("ReplayMomentSnapshot must be a mapping")
        heroes_raw = raw.get("heroes") or ()
        heroes = tuple(FrozenHeroSnapshot.from_dict(item) for item in heroes_raw)
        tick = max(0, int(raw.get("tick", 0)))
        tick_rate = _finite_float(raw.get("tick_rate", 64.0), 64.0)
        if tick_rate <= 0:
            tick_rate = 64.0
        return cls(
            map_name=str(raw.get("map_name") or stage_mode.MIDTOWN_MAP),
            demo_path=str(raw.get("demo_path") or ""),
            tick=tick,
            match_time_s=max(0.0, _finite_float(raw.get("match_time_s", 0.0), 0.0)),
            camera_position=_finite_vec3(raw.get("camera_position")),
            camera_angles=_finite_vec3(raw.get("camera_angles")),
            camera_fov=_clamp_fov(raw.get("camera_fov", DEFAULT_CAMERA_FOV)),
            heroes=heroes,
            tick_rate=tick_rate,
            aspect_ratio=_finite_float(raw.get("aspect_ratio", STANDARD_ASPECT), STANDARD_ASPECT),
        )


def _extract_camera_from_status(
    status: Mapping[str, Any],
) -> tuple[tuple[float, float, float], tuple[float, float, float], float]:
    if "camera_position" in status or "camera_angles" in status:
        pos = _finite_vec3(status.get("camera_position"))
        ang = _finite_vec3(status.get("camera_angles"))
        fov = _clamp_fov(
            status.get("camera_fov", status.get("applied_fov", status.get("original_fov", DEFAULT_CAMERA_FOV)))
        )
        return pos, ang, fov

    applied = status.get("applied_pose")
    original = status.get("original_pose")
    chosen = None
    fov_candidate = None

    def _usable_pose(pose: Any) -> bool:
        if not isinstance(pose, (list, tuple)) or len(pose) < 6:
            return False
        vals = pose[:6]
        if any(isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v) for v in vals):
            return False
        return any(abs(float(v)) > 1e-6 for v in vals)

    if _usable_pose(applied):
        chosen = applied
        fov_candidate = status.get("applied_fov")
        if fov_candidate is None and len(applied) >= 7:
            fov_candidate = applied[6]
    elif _usable_pose(original):
        chosen = original
        fov_candidate = status.get("original_fov")
        if fov_candidate is None and len(original) >= 7:
            fov_candidate = original[6]
    elif isinstance(original, (list, tuple)) and len(original) >= 6:
        chosen = original
        fov_candidate = status.get("original_fov", original[6] if len(original) >= 7 else DEFAULT_CAMERA_FOV)
    elif isinstance(applied, (list, tuple)) and len(applied) >= 6:
        chosen = applied
        fov_candidate = status.get("applied_fov", applied[6] if len(applied) >= 7 else DEFAULT_CAMERA_FOV)

    if chosen is not None:
        pos = _finite_vec3(chosen[:3])
        ang = _finite_vec3(chosen[3:6])
        fov = _clamp_fov(fov_candidate if fov_candidate is not None else DEFAULT_CAMERA_FOV)
        return pos, ang, fov

    return (0.0, 0.0, 0.0), (0.0, 0.0, 0.0), DEFAULT_CAMERA_FOV


def _parse_alive_flag(entry: Mapping[str, Any]) -> bool:
    if "alive" in entry:
        return bool(entry["alive"])
    if "is_alive" in entry:
        return bool(entry["is_alive"])
    if "life_state" in entry:
        life = entry["life_state"]
        if isinstance(life, int) and not isinstance(life, bool):
            return life == 0
    if "health" in entry:
        hp = entry["health"]
        if isinstance(hp, (int, float)) and not isinstance(hp, bool) and math.isfinite(hp):
            return hp > 0
    return True


def _extract_roster_entries(
    status: Mapping[str, Any],
    roster: Mapping[str, Any] | Sequence[Mapping[str, Any]] | None,
) -> list[Mapping[str, Any]]:
    source: Any = roster
    if source is None:
        if isinstance(status.get("roster"), Mapping):
            source = status["roster"].get("players", [])
        elif isinstance(status.get("players"), (list, tuple)):
            source = status["players"]
        elif isinstance(status.get("heroes"), (list, tuple)):
            source = status["heroes"]
        else:
            source = []
    elif isinstance(source, Mapping):
        source = source.get("players", source.get("heroes", []))

    if not isinstance(source, (list, tuple)):
        return []
    return [item for item in source if isinstance(item, Mapping)]


def snapshot_from_bridge_status(
    status: Mapping[str, Any],
    *,
    roster: Mapping[str, Any] | Sequence[Mapping[str, Any]] | None = None,
    demo_path: str | Path = "",
    map_name: str = "",
    tick: int | None = None,
    match_time_s: float | None = None,
    tick_rate: float = 64.0,
    include_dead: bool = False,
    catalog_models: Iterable[str] | None = None,
) -> ReplayMomentSnapshot:
    """Capture a :class:`ReplayMomentSnapshot` from existing bridge status/roster.

    Uses only Dolly's existing read-only status and roster dictionaries (zero
    new engine hooks, zero shared-memory ABI changes, never opens or mutates
    the ``.dem`` file).
    """
    if not isinstance(status, Mapping):
        raise ValueError("Bridge status must be a mapping")

    resolved_tick_rate = _finite_float(tick_rate, 64.0)
    if resolved_tick_rate <= 0:
        resolved_tick_rate = 64.0

    raw_tick = tick if tick is not None else status.get("tick", 0)
    if isinstance(raw_tick, bool) or not isinstance(raw_tick, (int, float)) or not math.isfinite(raw_tick):
        resolved_tick = 0
    else:
        resolved_tick = max(0, int(raw_tick))

    if match_time_s is not None:
        resolved_time = max(0.0, _finite_float(match_time_s, 0.0))
    elif "match_time_s" in status:
        resolved_time = max(0.0, _finite_float(status.get("match_time_s"), 0.0))
    elif "engine_time" in status:
        resolved_time = max(0.0, _finite_float(status.get("engine_time"), 0.0))
    else:
        resolved_time = resolved_tick / resolved_tick_rate

    resolved_demo = str(demo_path or status.get("demo_path") or status.get("demo_name") or "").strip()
    resolved_map = str(map_name or status.get("map_name") or status.get("stage_map") or stage_mode.MIDTOWN_MAP).strip()

    cam_pos, cam_ang, cam_fov = _extract_camera_from_status(status)
    aspect = _finite_float(status.get("aspect_ratio", STANDARD_ASPECT), STANDARD_ASPECT)
    if not (0.5 <= aspect <= 4.0):
        aspect = STANDARD_ASPECT

    entries = _extract_roster_entries(status, roster)
    heroes: list[FrozenHeroSnapshot] = []
    for index, entry in enumerate(entries):
        alive = _parse_alive_flag(entry)
        if not alive and not include_dead:
            continue

        raw_slot = entry.get("slot", entry.get("player_slot", entry.get("entity_index", index)))
        slot = int(raw_slot) if isinstance(raw_slot, int) and not isinstance(raw_slot, bool) and raw_slot >= 0 else index

        hero_id = entry.get("hero_id", entry.get("hero_codename", entry.get("codename", "")))
        if isinstance(hero_id, bool):
            hero_id = ""
        raw_name = str(entry.get("hero_name") or entry.get("hero") or entry.get("name") or "").strip()
        raw_model = str(entry.get("model_path") or (entry.get("model") if isinstance(entry.get("model"), str) else "") or "").strip()

        resolved_model = resolve_hero_model_path(
            raw_name,
            hero_id=hero_id if hero_id != "" else None,
            model_path=raw_model,
            catalog_models=catalog_models,
        )
        if resolved_model is None:
            continue

        display_name = resolve_hero_display_name(
            raw_name,
            hero_id=hero_id if hero_id != "" else None,
            model_path=resolved_model,
        )

        if "position" in entry:
            pos = _finite_vec3(entry.get("position"))
        elif "origin" in entry:
            pos = _finite_vec3(entry.get("origin"))
        elif any(k in entry for k in ("x", "y", "z")):
            pos = (
                _finite_float(entry.get("x"), 0.0),
                _finite_float(entry.get("y"), 0.0),
                _finite_float(entry.get("z"), 0.0),
            )
        else:
            pos = (0.0, 0.0, 0.0)

        if "angles" in entry:
            ang = _finite_vec3(entry.get("angles"))
        elif "eye_angles" in entry:
            ang = _finite_vec3(entry.get("eye_angles"))
        elif any(k in entry for k in ("pitch", "yaw", "roll")):
            ang = (
                _finite_float(entry.get("pitch"), 0.0),
                _finite_float(entry.get("yaw"), 0.0),
                _finite_float(entry.get("roll"), 0.0),
            )
        else:
            ang = (0.0, 0.0, 0.0)

        raw_team = entry.get("team", entry.get("team_num", 0))
        team = int(raw_team) if isinstance(raw_team, int) and not isinstance(raw_team, bool) else 0

        raw_pose = entry.get("pose_patch") or entry.get("rig_pose")
        pose_patch = rig_pose.validate(raw_pose) if isinstance(raw_pose, dict) and raw_pose else None

        raw_clip = entry.get("clip_path")
        clip_path: str | None = None
        if isinstance(raw_clip, str) and raw_clip.strip():
            try:
                clip_path = rig_pose.clip_path(raw_clip)
            except ValueError:
                clip_path = None
        raw_clip_time = entry.get("clip_time")
        clip_time = max(0.0, _finite_float(raw_clip_time, 0.0)) if raw_clip_time is not None else None

        heroes.append(
            FrozenHeroSnapshot(
                slot=slot,
                hero_id=hero_id if hero_id != "" else vpk_models.hero_codename(resolved_model),
                hero_name=display_name,
                model_path=resolved_model,
                team=team,
                position=pos,
                angles=ang,
                alive=alive,
                pose_patch=pose_patch or None,
                clip_path=clip_path,
                clip_time=clip_time,
            )
        )

    return ReplayMomentSnapshot(
        map_name=resolved_map,
        demo_path=resolved_demo,
        tick=resolved_tick,
        match_time_s=resolved_time,
        camera_position=cam_pos,
        camera_angles=cam_ang,
        camera_fov=cam_fov,
        heroes=tuple(heroes),
        tick_rate=resolved_tick_rate,
        aspect_ratio=aspect,
    )


def validate_replay_moment_metadata(value: Any, label: str = "Replay moment") -> dict[str, Any] | None:
    if value is None or value == {}:
        return None
    if not isinstance(value, dict):
        raise ValueError(f"{label} metadata must be a JSON object")

    allowed = {
        "version",
        "source_demo",
        "source_tick",
        "source_map",
        "stage_map",
        "match_time_s",
        "heroes",
        "bone_strips_attached",
        "source_start_tick",
        "source_end_tick",
        "camera_source",
        "scene_entities",
        "lift_summary",
    }
    extra = set(value) - allowed
    if extra:
        raise ValueError(f"{label} has unknown fields: {', '.join(sorted(str(k) for k in extra))}")

    version = value.get("version", REPLAY_MOMENT_METADATA_VERSION)
    if isinstance(version, bool) or not isinstance(version, int) or version != REPLAY_MOMENT_METADATA_VERSION:
        raise ValueError(f"{label} version must be {REPLAY_MOMENT_METADATA_VERSION}")

    source_demo = value.get("source_demo", "")
    if not isinstance(source_demo, str) or "\0" in source_demo or len(source_demo) > 512:
        raise ValueError(f"{label} source_demo must be text")

    source_tick = value.get("source_tick", 0)
    if isinstance(source_tick, bool) or not isinstance(source_tick, int) or source_tick < 0:
        raise ValueError(f"{label} source_tick must be a nonnegative integer")

    source_map = value.get("source_map", "")
    if not isinstance(source_map, str) or "\0" in source_map or len(source_map) > 128:
        raise ValueError(f"{label} source_map must be text")

    stage_map_raw = value.get("stage_map", stage_mode.MIDTOWN_MAP)
    allow_custom_stage = bool(source_map and stage_map_raw == source_map and stage_map_raw not in stage_mode.STAGE_MAPS)
    validated_stage_map = stage_mode.validate_stage_map(stage_map_raw, allow_custom=allow_custom_stage)

    match_time_s = _finite_float(value.get("match_time_s", 0.0), -1.0)
    if match_time_s < 0.0:
        raise ValueError(f"{label} match_time_s must be nonnegative")

    bone_strips_attached = value.get("bone_strips_attached", False)
    if type(bone_strips_attached) is not bool:
        raise ValueError(f"{label} bone_strips_attached must be true or false")

    heroes_raw = value.get("heroes", [])
    if not isinstance(heroes_raw, list) or len(heroes_raw) > MAX_OBJECTS:
        raise ValueError(f"{label} heroes must be a list of at most {MAX_OBJECTS} records")

    heroes_clean: list[dict[str, Any]] = []
    for idx, entry in enumerate(heroes_raw):
        if not isinstance(entry, dict):
            raise ValueError(f"{label} hero {idx} must be an object")
        uid = entry.get("uid", 0)
        slot = entry.get("slot", 0)
        team = entry.get("team", 0)
        if isinstance(uid, bool) or not isinstance(uid, int) or not 0 <= uid <= 0xFFFFFFFF:
            raise ValueError(f"{label} hero {idx} uid is invalid")
        if isinstance(slot, bool) or not isinstance(slot, int) or slot < 0:
            raise ValueError(f"{label} hero {idx} slot is invalid")
        if isinstance(team, bool) or not isinstance(team, int):
            raise ValueError(f"{label} hero {idx} team is invalid")
        hero_id = entry.get("hero_id", "")
        if isinstance(hero_id, bool) or not isinstance(hero_id, (str, int)):
            raise ValueError(f"{label} hero {idx} hero_id is invalid")
        hero_name = entry.get("hero_name", "")
        model_path = entry.get("model_path", "")
        if not isinstance(hero_name, str) or not isinstance(model_path, str):
            raise ValueError(f"{label} hero {idx} name and model_path must be text")
        heroes_clean.append({
            "uid": uid,
            "slot": slot,
            "hero_id": hero_id,
            "hero_name": hero_name[:NAME_MAX],
            "model_path": model_path,
            "team": team,
        })

    result: dict[str, Any] = {
        "version": REPLAY_MOMENT_METADATA_VERSION,
        "source_demo": source_demo,
        "source_tick": source_tick,
        "source_map": source_map,
        "stage_map": validated_stage_map,
        "match_time_s": match_time_s,
        "heroes": heroes_clean,
        "bone_strips_attached": bone_strips_attached,
    }
    if "source_start_tick" in value and value["source_start_tick"] is not None:
        st = value["source_start_tick"]
        if isinstance(st, bool) or not isinstance(st, int) or st < 0:
            raise ValueError(f"{label} source_start_tick must be a nonnegative integer")
        result["source_start_tick"] = st
    if "source_end_tick" in value and value["source_end_tick"] is not None:
        et = value["source_end_tick"]
        if isinstance(et, bool) or not isinstance(et, int) or et < 0:
            raise ValueError(f"{label} source_end_tick must be a nonnegative integer")
        result["source_end_tick"] = et
    if "camera_source" in value and value["camera_source"] is not None:
        cs = value["camera_source"]
        if cs not in ("live_f9", "campath", "static"):
            raise ValueError(f"{label} camera_source must be live_f9, campath, or static")
        result["camera_source"] = cs
    if "scene_entities" in value and value["scene_entities"] is not None:
        se_raw = value["scene_entities"]
        if not isinstance(se_raw, list) or len(se_raw) > MAX_OBJECTS:
            raise ValueError(f"{label} scene_entities must be a list of at most {MAX_OBJECTS} records")
        se_clean: list[dict[str, Any]] = []
        for idx, entry in enumerate(se_raw):
            if not isinstance(entry, dict):
                raise ValueError(f"{label} scene_entity {idx} must be an object")
            uid = entry.get("uid", 0)
            eslot = entry.get("entity_slot", 0)
            if isinstance(uid, bool) or not isinstance(uid, int) or not 0 <= uid <= 0xFFFFFFFF:
                raise ValueError(f"{label} scene_entity {idx} uid is invalid")
            if isinstance(eslot, bool) or not isinstance(eslot, int) or eslot < 0:
                raise ValueError(f"{label} scene_entity {idx} entity_slot is invalid")
            kind = str(entry.get("kind", "prop"))[:32]
            ename = str(entry.get("name", ""))[:NAME_MAX]
            mpath = str(entry.get("model_path", ""))
            se_clean.append({
                "uid": uid,
                "entity_slot": eslot,
                "kind": kind,
                "name": ename,
                "model_path": mpath,
            })
        result["scene_entities"] = se_clean
    if "lift_summary" in value and value["lift_summary"] is not None:
        ls = value["lift_summary"]
        if not isinstance(ls, dict):
            raise ValueError(f"{label} lift_summary must be a JSON object")
        summary_keys = ("heroes", "ragdolls", "scene_entities", "fx_cues", "tracer_cues")
        extra_ls = set(ls) - set(summary_keys)
        if extra_ls:
            raise ValueError(
                f"{label} lift_summary has unknown fields: {', '.join(sorted(str(k) for k in extra_ls))}"
            )
        ls_clean: dict[str, int] = {}
        for k in summary_keys:
            raw_v = ls.get(k, 0)
            if isinstance(raw_v, bool) or not isinstance(raw_v, int) or raw_v < 0:
                raise ValueError(f"{label} lift_summary.{k} must be a nonnegative integer")
            ls_clean[k] = raw_v
        result["lift_summary"] = ls_clean
    return result


def _default_stage_project_name(snapshot: ReplayMomentSnapshot) -> str:
    stem = Path(snapshot.demo_path).stem if snapshot.demo_path else "Replay"
    clean_stem = file_ops.sanitize_path_segment(stem, fallback="Replay", max_len=48)
    return f"{clean_stem}_tick_{snapshot.tick}_stage"


def _unique_actor_name(base_name: str, used: set[str]) -> str:
    clean = (base_name or "Hero").replace("\0", "").strip()[:NAME_MAX] or "Hero"
    if clean not in used:
        used.add(clean)
        return clean
    suffix = 2
    while True:
        tag = f" ({suffix})"
        candidate = clean[: NAME_MAX - len(tag)] + tag
        if candidate not in used:
            used.add(candidate)
            return candidate
        suffix += 1


def build_stage_project_from_moment(
    snapshot: ReplayMomentSnapshot,
    *,
    project_name: str | None = None,
    stage_map: str | None = None,
    include_dead: bool = False,
    hold_duration_s: float = DEFAULT_HOLD_DURATION_S,
    preserve_pitch_roll: bool = False,
    pose_overrides: Mapping[int, dict[str, Any]] | None = None,
    catalog_models: Iterable[str] | None = None,
    allow_custom: bool = False,
) -> Project:
    """Convert a :class:`ReplayMomentSnapshot` into a valid, editable Stage :class:`Project`.

    - Normalizes the target map to ``dl_midtown`` or ``dl_hideout`` (or keeps a
      validated custom map slug when ``allow_custom=True``).
    - Spawns each included hero as a riggable ``PlacedObject`` at exact world
      ``(x, y, z, yaw)`` with optional static pose / paused clip state.
    - Locks the initial camera to the replay camera at the frozen moment.
    - Records clean read-only ``replay_moment`` provenance (``source_demo``,
      ``source_tick``, hero ``slot -> uid`` table) without touching the ``.dem``.
    """
    if not isinstance(snapshot, ReplayMomentSnapshot):
        raise ValueError("snapshot must be a ReplayMomentSnapshot")

    resolved_stage_map = normalize_stage_map(
        stage_map if stage_map is not None else snapshot.map_name,
        allow_custom=allow_custom,
    )
    name = (project_name or _default_stage_project_name(snapshot)).strip() or "Frozen Moment"

    objects: list[PlacedObject] = []
    hero_records: list[dict[str, Any]] = []
    used_names: set[str] = set()

    for hero in snapshot.heroes:
        if not hero.alive and not include_dead:
            continue
        if len(objects) >= MAX_OBJECTS:
            break

        resolved_model = resolve_hero_model_path(
            hero.hero_name,
            hero_id=hero.hero_id,
            model_path=hero.model_path,
            catalog_models=catalog_models,
        )
        if resolved_model is None:
            continue

        display = resolve_hero_display_name(
            hero.hero_name,
            hero_id=hero.hero_id,
            model_path=resolved_model,
        )
        actor_name = _unique_actor_name(display, used_names)

        keep_hero_pr = preserve_pitch_roll or hero.preserve_pitch_roll
        pitch = float(hero.angles[0]) if keep_hero_pr else 0.0
        yaw = float(hero.angles[1])
        roll = float(hero.angles[2]) if keep_hero_pr else 0.0

        pose_dict: dict[str, Any] = {}
        override = pose_overrides.get(hero.slot) if pose_overrides else None
        raw_pose = override if override is not None else hero.pose_patch
        if isinstance(raw_pose, dict) and raw_pose:
            pose_dict = rig_pose.validate(rig_pose.upgrade_legacy(copy.deepcopy(raw_pose)))

        if hero.clip_path:
            try:
                norm_clip = rig_pose.clip_path(hero.clip_path)
            except ValueError:
                norm_clip = ""
            if norm_clip:
                clip_entry = rig_pose.validate_clip({
                    "path": norm_clip,
                    "time": max(0.0, float(hero.clip_time or 0.0)),
                    "speed": 1.0,
                    "loop": False,
                    "in_place": True,
                    "paused": True,
                })
                merged = dict(pose_dict)
                merged["clip"] = clip_entry
                pose_dict = rig_pose.validate(rig_pose.upgrade_legacy(merged))

        uid = len(objects) + 1
        obj = PlacedObject(
            library_id=STOCK_PROP_ID,
            model=resolved_model,
            position=[float(hero.position[0]), float(hero.position[1]), float(hero.position[2])],
            angles=[pitch, yaw, roll],
            scale=1.0,
            kind="prop",
            name=actor_name,
            include_in_players=True,
            visible=True,
            uid=uid,
            rig_pose=pose_dict,
        )
        objects.append(obj)
        hero_records.append({
            "uid": uid,
            "slot": int(hero.slot),
            "hero_id": hero.hero_id,
            "hero_name": actor_name,
            "model_path": resolved_model,
            "team": int(hero.team),
        })

    scene_entity_records: list[dict[str, Any]] = []
    for ent in snapshot.scene_entities:
        if len(objects) >= MAX_OBJECTS:
            break
        resolved_model = resolve_scene_entity_model_path(
            ent.model_path,
            designer_name=ent.designer_name,
            kind=ent.kind,
            catalog_models=catalog_models,
        )
        if resolved_model is None:
            continue
        display = resolve_scene_entity_display_name(
            kind=ent.kind,
            designer_name=ent.designer_name,
            model_path=resolved_model,
            display_name=ent.display_name,
        )
        ent_name = _unique_actor_name(display, used_names)
        ent_is_char = is_character_model(resolved_model)
        keep_pr = preserve_pitch_roll or (not ent_is_char) or (str(ent.kind).casefold() == "ragdoll")
        epitch = float(ent.angles[0]) if keep_pr else 0.0
        eyaw = float(ent.angles[1])
        eroll = float(ent.angles[2]) if keep_pr else 0.0

        ent_pose: dict[str, Any] = {}
        if ent_is_char and isinstance(ent.pose_patch, dict) and ent.pose_patch:
            ent_pose = rig_pose.validate(rig_pose.upgrade_legacy(copy.deepcopy(ent.pose_patch)))

        uid = len(objects) + 1
        obj = PlacedObject(
            library_id=STOCK_PROP_ID,
            model=resolved_model,
            position=[float(ent.position[0]), float(ent.position[1]), float(ent.position[2])],
            angles=[epitch, eyaw, eroll],
            scale=max(0.05, min(20.0, float(ent.scale or 1.0))),
            kind="prop",
            name=ent_name,
            include_in_players=False,
            visible=True,
            uid=uid,
            rig_pose=ent_pose,
        )
        objects.append(obj)
        scene_entity_records.append({
            "uid": uid,
            "entity_slot": int(ent.entity_slot),
            "kind": str(ent.kind or "prop"),
            "name": ent_name,
            "model_path": resolved_model,
        })

    assign_uids(objects)

    # Lock initial camera to the exact replay camera at the frozen moment.
    cx, cy, cz = snapshot.camera_position
    cpitch, cyaw, croll = snapshot.camera_angles
    cfov = _clamp_fov(snapshot.camera_fov)
    caspect = snapshot.aspect_ratio if 0.5 <= snapshot.aspect_ratio <= 4.0 else STANDARD_ASPECT

    hold_s = _finite_float(hold_duration_s, DEFAULT_HOLD_DURATION_S)
    start_key = Keyframe(
        time=0.0,
        x=cx,
        y=cy,
        z=cz,
        pitch=cpitch,
        yaw=cyaw,
        roll=croll,
        fov=cfov,
        aspect_ratio=caspect,
        source="free",
        ease="step" if hold_s > 0.0 else None,
    )
    keyframes = [start_key]
    if hold_s > 0.0:
        keyframes.append(
            Keyframe(
                time=hold_s,
                x=cx,
                y=cy,
                z=cz,
                pitch=cpitch,
                yaw=cyaw,
                roll=croll,
                fov=cfov,
                aspect_ratio=caspect,
                source="free",
            )
        )

    meta_payload: dict[str, Any] = {
        "version": REPLAY_MOMENT_METADATA_VERSION,
        "source_demo": snapshot.demo_path,
        "source_tick": int(snapshot.tick),
        "source_map": snapshot.map_name,
        "stage_map": resolved_stage_map,
        "match_time_s": float(snapshot.match_time_s),
        "heroes": hero_records,
        "bone_strips_attached": False,
    }
    if scene_entity_records:
        meta_payload["scene_entities"] = scene_entity_records
    metadata = validate_replay_moment_metadata(meta_payload)

    project = Project(
        name=name,
        keyframes=keyframes,
        objects=objects,
        interpolation=NEW_SHOT_INTERPOLATION,
        start_tick=0,
        tick_rate=snapshot.tick_rate,
        standard_aspect=caspect,
        replay_moment=metadata,
    )
    project.validate()
    return project


def save_stage_moment_project(
    project: Project,
    *,
    base_root: str | Path | None = None,
    filename: str | None = None,
) -> Path:
    stage_dir = file_ops.categorized_save_dir("stage", base_root=base_root, create=True)
    name = file_ops.suggest_shot_filename(filename or project.name, pack=False)
    destination = stage_dir / name
    project.save(destination)
    return destination


@dataclass(frozen=True)
class BoneStripSample:

    time_s: float
    pose_patch: dict[str, Any] = field(default_factory=dict)
    root_position: tuple[float, float, float] | None = None
    root_angles: tuple[float, float, float] | None = None
    easing: str = "linear"


@dataclass(frozen=True)
class HeroBoneStrip:

    uid: int = 0
    slot: int | None = None
    entity_slot: int | None = None
    hero_name: str = ""
    source_start_tick: int = 0
    source_end_tick: int = 0
    sample_rate_hz: float = 30.0
    samples: tuple[BoneStripSample, ...] = ()


def _resolve_strip_uid(project: Project, strip: HeroBoneStrip) -> int | None:
    obj_by_uid = {obj.uid: obj for obj in project.objects if obj.uid}
    char_by_uid = {uid: obj for uid, obj in obj_by_uid.items() if obj.is_character}
    if strip.uid and strip.uid in obj_by_uid:
        return strip.uid

    meta = project.replay_moment or {}
    if strip.entity_slot is not None:
        meta_entities = meta.get("scene_entities") if isinstance(meta, dict) else None
        if isinstance(meta_entities, list):
            for row in meta_entities:
                if row.get("entity_slot") == strip.entity_slot and row.get("uid") in obj_by_uid:
                    return int(row["uid"])

    meta_heroes = meta.get("heroes") if isinstance(meta, dict) else None
    if isinstance(meta_heroes, list):
        if strip.slot is not None:
            for row in meta_heroes:
                if row.get("slot") == strip.slot and row.get("uid") in char_by_uid:
                    return int(row["uid"])
        if strip.hero_name:
            target = strip.hero_name.strip().casefold()
            for row in meta_heroes:
                if str(row.get("hero_name", "")).strip().casefold() == target and row.get("uid") in char_by_uid:
                    return int(row["uid"])

    if strip.hero_name:
        target = strip.hero_name.strip().casefold()
        for uid, obj in obj_by_uid.items():
            if obj.name.strip().casefold() == target:
                return uid
    return None


def _coerce_bone_strip(raw: HeroBoneStrip | Mapping[str, Any]) -> HeroBoneStrip:
    if isinstance(raw, HeroBoneStrip):
        return raw
    if not isinstance(raw, Mapping):
        raise ValueError("Bone strip entry must be a HeroBoneStrip or mapping")
    samples: list[BoneStripSample] = []
    for item in raw.get("samples", ()):
        if isinstance(item, BoneStripSample):
            samples.append(item)
        elif isinstance(item, Mapping):
            samples.append(
                BoneStripSample(
                    time_s=max(0.0, _finite_float(item.get("time_s", 0.0), 0.0)),
                    pose_patch=dict(item.get("pose_patch") or {}),
                    root_position=_finite_vec3(item["root_position"]) if item.get("root_position") is not None else None,
                    root_angles=_finite_vec3(item["root_angles"]) if item.get("root_angles") is not None else None,
                    easing=str(item.get("easing") or "linear"),
                )
            )
    return HeroBoneStrip(
        uid=int(raw.get("uid", 0) or 0),
        slot=int(raw["slot"]) if raw.get("slot") is not None else None,
        entity_slot=int(raw["entity_slot"]) if raw.get("entity_slot") is not None else None,
        hero_name=str(raw.get("hero_name") or ""),
        source_start_tick=max(0, int(raw.get("source_start_tick", 0) or 0)),
        source_end_tick=max(0, int(raw.get("source_end_tick", 0) or 0)),
        sample_rate_hz=_finite_float(raw.get("sample_rate_hz", 30.0), 30.0),
        samples=tuple(samples),
    )


def attach_bone_strips_to_stage_project(
    project: Project,
    strips: Sequence[HeroBoneStrip | Mapping[str, Any]],
    *,
    source_start_tick: int | None = None,
    source_end_tick: int | None = None,
    use_dense_stream: bool | None = None,
) -> Project:
    """Attach lifted replay bone strips onto the Stage project's clean Base track
    (0 extra animation layers). When ``use_dense_stream=True`` (or ``None`` and
    total lifted pose rows exceed 1,500), hero pose tracks are stored losslessly
    in ``anim_timeline["dense_streams"]`` via :mod:`dolly.dense_anim`."""
    from . import dense_anim
    result = copy.deepcopy(project)
    timeline = copy.deepcopy(result.anim_timeline) if result.anim_timeline else {}
    obj_by_uid = {obj.uid: obj for obj in result.objects if obj.uid}

    coerced = [_coerce_bone_strip(raw_strip) for raw_strip in strips]
    total_pose_rows = 0
    for strip in coerced:
        uid = _resolve_strip_uid(result, strip)
        actor = obj_by_uid.get(uid) if uid is not None else None
        if actor is None or not actor.is_character:
            continue
        for sample in strip.samples:
            if sample.pose_patch:
                total_pose_rows += rig_pose.row_count(rig_pose.validate(rig_pose.upgrade_legacy(sample.pose_patch)))
    store_dense = bool(use_dense_stream) if use_dense_stream is not None else (total_pose_rows > 1500)

    max_time_s = anim_timeline.settings(timeline)[0] if timeline else anim_timeline.DURATION_MIN
    attached_any = False
    min_tick = source_start_tick
    max_tick = source_end_tick

    pose_batch = []
    move_batch = []
    for strip in coerced:
        uid = _resolve_strip_uid(result, strip)
        if uid is None or uid not in obj_by_uid:
            continue
        actor = obj_by_uid[uid]
        if strip.source_start_tick and (min_tick is None or strip.source_start_tick < min_tick):
            min_tick = strip.source_start_tick
        if strip.source_end_tick and (max_tick is None or strip.source_end_tick > max_tick):
            max_tick = strip.source_end_tick

        dense_pose_samples: list[tuple[float, dict]] = []
        for sample in sorted(strip.samples, key=lambda s: s.time_s):
            t = max(0.0, min(anim_timeline.DURATION_MAX, _finite_float(sample.time_s, 0.0)))
            easing = sample.easing if sample.easing in anim_timeline.EASINGS else "linear"
            if sample.pose_patch and actor.is_character:
                validated_pose = rig_pose.validate(rig_pose.upgrade_legacy(sample.pose_patch))
                if store_dense:
                    dense_pose_samples.append((t, validated_pose))
                else:
                    pose_batch.append((uid, t, validated_pose, easing))
                attached_any = True
                max_time_s = max(max_time_s, t)
            if sample.root_position is not None or sample.root_angles is not None:
                move_obj = {
                    "kind": "prop",
                    "position": list(sample.root_position or actor.position),
                    "angles": list(sample.root_angles or actor.angles),
                    "scale": actor.scale,
                    "visible": actor.visible,
                }
                move_batch.append((uid, t, move_obj, easing))
                attached_any = True
                max_time_s = max(max_time_s, t)
        if store_dense and dense_pose_samples:
            stream = dense_anim.build_stream_from_poses(
                uid, dense_pose_samples, fps=max(1.0, min(240.0, float(strip.sample_rate_hz or 60.0)))
            )
            existing = [s for s in (timeline.get("dense_streams") or []) if s.get("uid") != uid]
            existing.append(stream)
            timeline["dense_streams"] = existing

    if pose_batch or move_batch:
        timeline = anim_timeline.batch_capture(timeline, poses=pose_batch, moves=move_batch)

    if attached_any:
        target_dur = min(anim_timeline.DURATION_MAX, max(anim_timeline.DURATION_MIN, float(math.ceil(max_time_s))))
        timeline = anim_timeline.set_duration(timeline, target_dur)
        result.anim_timeline = anim_timeline.validate(timeline)

        meta = copy.deepcopy(result.replay_moment) if result.replay_moment else {
            "version": REPLAY_MOMENT_METADATA_VERSION,
            "source_demo": "",
            "source_tick": int(min_tick or 0),
            "source_map": stage_mode.MIDTOWN_MAP,
            "stage_map": stage_mode.MIDTOWN_MAP,
            "match_time_s": 0.0,
            "heroes": [],
            "bone_strips_attached": True,
        }
        meta["bone_strips_attached"] = True
        if min_tick is not None:
            meta["source_start_tick"] = int(min_tick)
        elif "source_tick" in meta:
            meta["source_start_tick"] = int(meta["source_tick"])
        if max_tick is not None:
            meta["source_end_tick"] = int(max_tick)
        result.replay_moment = validate_replay_moment_metadata(meta)

    result.validate()
    return result


__all__ = [
    "BoneStripSample",
    "DEFAULT_CAMERA_FOV",
    "DEFAULT_HOLD_DURATION_S",
    "FrozenHeroSnapshot",
    "FrozenSceneEntitySnapshot",
    "HERO_ID_TO_CODENAME",
    "HeroBoneStrip",
    "REPLAY_MOMENT_METADATA_VERSION",
    "ReplayMomentSnapshot",
    "attach_bone_strips_to_stage_project",
    "build_stage_project_from_moment",
    "normalize_stage_map",
    "resolve_hero_display_name",
    "resolve_hero_model_path",
    "resolve_scene_entity_display_name",
    "resolve_scene_entity_model_path",
    "save_stage_moment_project",
    "snapshot_from_bridge_status",
    "validate_replay_moment_metadata",
]
