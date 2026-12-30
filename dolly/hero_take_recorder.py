"""Live Hero Take Recorder (L2-13): Play-Hero motion capture to Stage Anim timeline.

Captures timestamped Play-Hero samples ``(t, x, y, z, yaw, speed, grounded,
crouch, hero_id, clip_hint)`` while the creator walks a hero through a live
Stage map, then:

1. Unwraps continuous yaw across +/-180 degrees so turns never alias or jump.
2. Simplifies dense motion paths with generalized Ramer-Douglas-Peucker (RDP)
   decimation over world ``(x, y, z)`` and unwrapped ``yaw``, preserving sharp
   turns, stops, and start/end endpoints without jitter.
3. Classifies locomotion intervals (``idle``, ``walk``, ``run``, ``sprint``,
   ``air``, ``crouch``) and debounces short flickers into clean VPK clip strip
   candidates.
4. Bakes Move keyframes and in-place VPK Clip strips directly into
   :mod:`dolly.anim_timeline` structures so Undo, Stage Collab, USD export, and
   native DLYANM01 playback all see standard timeline data.
"""
from __future__ import annotations

from dataclasses import dataclass
import logging
import math
from pathlib import Path
import re
import threading
import time
from typing import Any, Callable, Iterable, Sequence

from . import anim_timeline, rig_pose

LOG = logging.getLogger("dolly.hero_take_recorder")

MAX_RECORDED_SAMPLES = 36000
DEFAULT_SAMPLE_HZ = 30.0
DEFAULT_POS_EPSILON = 6.0
DEFAULT_YAW_EPSILON_DEG = 4.0
DEFAULT_MAX_YAW_STEP_DEG = 120.0
DEFAULT_MIN_DT = 0.05
DEFAULT_MIN_SEGMENT_S = 0.18    # debounce floor for locomotion state changes
DEFAULT_CLIP_CROSSFADE_S = 0.12

LOCOMOTION_STATES: tuple[str, ...] = ("idle", "walk", "run", "sprint", "air", "crouch")
NON_LOOPING_STATES: frozenset[str] = frozenset({"air"})

# Internal Deadlock hero entity codenames -> primary VPK model folder slugs.
HERO_CODENAME_SLUGS: dict[str, str] = {
    "atlas": "abrams",
    "astro": "astro",
    "bebop": "bebop",
    "billy": "punkgoat",
    "bookworm": "bookworm",
    "calico": "nano",
    "chrono": "chrono",
    "digger": "digger",
    "doorman": "doorman_v2",
    "dynamo": "dynamo",
    "familiar": "familiar",
    "forge": "mcginnis",
    "frank": "frank",
    "geist": "ghost",
    "ghost": "ghost",
    "gigawatt": "gigawatt_prisoner",
    "grey_talon": "archer",
    "haze": "haze",
    "holliday": "astro",
    "hornet": "hornet_v3",
    "infernus": "inferno",
    "inferno": "inferno",
    "ivy": "tengu",
    "kali": "nano",
    "kelvin": "kelvin_v2",
    "krill": "digger",
    "lady_geist": "ghost",
    "lash": "lash_v2",
    "magician": "magician_v2",
    "mcginnis": "mcginnis",
    "mina": "vampirebat",
    "mirage": "mirage_v2",
    "mo_krill": "digger",
    "nano": "nano",
    "orion": "archer",
    "paige": "bookworm",
    "paradox": "chrono",
    "pocket": "synth",
    "rem": "familiar",
    "seven": "gigawatt_prisoner",
    "shiv": "shiv",
    "sinclair": "magician_v2",
    "synth": "synth",
    "tengu": "tengu",
    "victor": "frank",
    "vindicta": "hornet_v3",
    "viper": "viper",
    "viscous": "viscous",
    "vyper": "viper",
    "warden": "warden",
    "wraith": "wraith",
    "yamato": "yamato",
}

# Secondary VPK folder aliases checked alongside the primary slug when matching clips.
HERO_FOLDER_ALIASES: dict[str, tuple[str, ...]] = {
    "abrams": ("abrams", "atlas"),
    "archer": ("archer", "grey_talon"),
    "chrono": ("chrono", "paradox"),
    "digger": ("digger", "mo_krill", "krill"),
    "doorman_v2": ("doorman_v2", "doorman"),
    "familiar": ("familiar", "rem"),
    "ghost": ("ghost", "lady_geist"),
    "gigawatt_prisoner": ("gigawatt_prisoner", "gigawatt", "seven"),
    "hornet_v3": ("hornet_v3", "hornet", "vindicta"),
    "inferno": ("inferno", "infernus"),
    "kelvin_v2": ("kelvin_v2", "kelvin"),
    "lash_v2": ("lash_v2", "lash"),
    "magician_v2": ("magician_v2", "magician", "sinclair"),
    "mcginnis": ("mcginnis", "forge"),
    "mirage_v2": ("mirage_v2", "mirage"),
    "nano": ("nano", "calico"),
    "synth": ("synth", "pocket"),
    "tengu": ("tengu", "ivy"),
    "vampirebat": ("vampirebat", "mina"),
}

# Deadlock VPK clips use compass suffixes (_n = North/forward, _e/_w/_s = strafe/backpedal).
STATE_CLIP_PATTERNS: dict[str, tuple[str, ...]] = {
    "idle": (
        "out_of_combat_stand_idle",
        "weapon_stand_idle",
        "stand_idle",
        "out_of_combat_idle",
        "hideout_stand_idle",
        "primary_stand_idle",
        "combat_idle",
        "idle_stand",
        "idle",
    ),
    "walk": (
        "walk_n",
        "walk_f",
        "walk_fwd",
        "walk_forward",
        "out_of_combat_walk_n",
        "weapon_walk_n",
        "walk",
        "jog",
    ),
    "run": (
        "out_of_combat_run_n",
        "weapon_run_n",
        "outofcombat_run_n",
        "run_n",
        "hideout_run_n",
        "run_f",
        "run_fwd",
        "run_forward",
        "run",
    ),
    "sprint": (
        "sprint_n",
        "sprint_f",
        "sprint_fwd",
        "sprint",
        "run_fast",
        "out_of_combat_run_n",
        "weapon_run_n",
        "outofcombat_run_n",
        "run_n",
        "run_f",
        "run",
    ),
    "air": (
        "in_air_loop_apex",
        "in_air_apex_loop",
        "in_air_loop",
        "in_air_loop_down",
        "in_air_down_loop",
        "in_air_down",
        "in_air_apex",
        "jump_loop",
        "jump_air",
        "jump_ground",
        "in_air",
        "jump",
        "air_loop",
        "air",
        "fall",
    ),
    "crouch": (
        "out_of_combat_crouch_idle",
        "weapon_crouch_idle",
        "crouch_idle",
        "hideout_crouch_idle",
        "out_of_combat_crouch_run_n",
        "weapon_crouch_run_n",
        "crouch_walk_n",
        "crouch_walk",
        "crouch",
    ),
}

_NON_LOCO_MARKERS: tuple[str, ...] = (
    "aim_", "_aim", "ability_", "death_", "shop_", "stun_", "knock", "zipline",
    "rope_", "sleep_", "parry_", "melee_", "cast_", "item_", "invis_", "hyperbeam_",
    "corner_lean", "landing_impact", "land_impact", "reload_", "dash_", "slide_",
    "emote", "transition", "turn_left", "turn_right", "flinch_", "lasso_",
    "bloodbomb_", "barrage_", "jar_of_dead", "crossbow_", "icebeam_", "leech",
    "mantle", "climb", "shoot_", "throw_", "channeling", "holster", "injured_",
    "helper_", "hero_select", "crate_dance", "pillow_", "bouncepad", "catapult",
    "darkness_", "cloak_", "spicy_", "gun_opening", "heal_", "resupply",
)
_NON_FORWARD_SUFFIXES: tuple[str, ...] = (
    "_e.vnmclip_c", "_w.vnmclip_c", "_s.vnmclip_c",
    "_ne.vnmclip_c", "_nw.vnmclip_c", "_se.vnmclip_c", "_sw.vnmclip_c",
    "_center.vnmclip_c", "_back.vnmclip_c", "_left.vnmclip_c", "_right.vnmclip_c",
)
_STATE_FALLBACKS: dict[str, tuple[str, ...]] = {
    "walk": ("run", "sprint"),
    "sprint": ("run", "walk"),
    "run": ("sprint", "walk"),
    "crouch": ("idle",),
    "air": ("idle",),
    "idle": (),
}

_SLUG_CLEAN_RE = re.compile(r"[^a-z0-9_]+")


@dataclass(frozen=True)
class HeroTakeSample:

    t: float
    x: float
    y: float
    z: float
    yaw: float
    speed: float = 0.0
    grounded: bool = True
    crouch: bool = False
    hero_id: str = ""
    clip_hint: str | None = None
    pitch: float = 0.0
    roll: float = 0.0


@dataclass(frozen=True)
class LocomotionThresholds:

    idle_max: float = 25.0
    walk_max: float = 180.0
    run_max: float = 360.0


@dataclass(frozen=True)
class LocomotionSegment:
    """One debounced locomotion interval mapped to a VPK animation clip strip."""

    state: str
    start_s: float
    end_s: float
    clip_path: str
    clip_id: int
    loop: bool = True
    speed: float = 1.0
    avg_speed: float = 0.0

    @property
    def duration_s(self) -> float:
        return max(0.0, self.end_s - self.start_s)


@dataclass(frozen=True)
class HeroTakeBakeSummary:

    actor_uid: int
    sample_count: int
    move_keys_written: int
    clip_strips_written: int
    t_start_s: float
    t_end_s: float
    segments: tuple[LocomotionSegment, ...] = ()
    decimated_samples: tuple[HeroTakeSample, ...] = ()


def _finite_float(value: Any, default: float = 0.0) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return default
    out = float(value)
    return out if math.isfinite(out) else default


def coerce_sample(raw: HeroTakeSample | Sequence[Any] | dict[str, Any]) -> HeroTakeSample | None:
    if isinstance(raw, HeroTakeSample):
        if not all(math.isfinite(v) for v in (raw.t, raw.x, raw.y, raw.z, raw.yaw)):
            return None
        return HeroTakeSample(
            t=float(raw.t),
            x=float(raw.x),
            y=float(raw.y),
            z=float(raw.z),
            yaw=float(raw.yaw),
            speed=max(0.0, _finite_float(raw.speed, 0.0)),
            grounded=bool(raw.grounded),
            crouch=bool(raw.crouch),
            hero_id=str(raw.hero_id or ""),
            clip_hint=str(raw.clip_hint) if raw.clip_hint else None,
            pitch=_finite_float(raw.pitch, 0.0),
            roll=_finite_float(raw.roll, 0.0),
        )
    if isinstance(raw, dict):
        try:
            t = float(raw["t"])
            x = float(raw["x"])
            y = float(raw["y"])
            z = float(raw["z"])
            yaw = float(raw["yaw"])
        except (KeyError, TypeError, ValueError):
            return None
        if not all(math.isfinite(v) for v in (t, x, y, z, yaw)):
            return None
        return HeroTakeSample(
            t=t,
            x=x,
            y=y,
            z=z,
            yaw=yaw,
            speed=max(0.0, _finite_float(raw.get("speed", 0.0), 0.0)),
            grounded=bool(raw.get("grounded", True)),
            crouch=bool(raw.get("crouch", False)),
            hero_id=str(raw.get("hero_id") or ""),
            clip_hint=str(raw["clip_hint"]) if raw.get("clip_hint") else None,
            pitch=_finite_float(raw.get("pitch", 0.0), 0.0),
            roll=_finite_float(raw.get("roll", 0.0), 0.0),
        )
    if isinstance(raw, (tuple, list)) and len(raw) >= 5:
        try:
            t, x, y, z, yaw = (float(raw[i]) for i in range(5))
        except (TypeError, ValueError):
            return None
        if not all(math.isfinite(v) for v in (t, x, y, z, yaw)):
            return None
        speed = max(0.0, _finite_float(raw[5], 0.0)) if len(raw) > 5 else 0.0
        grounded = bool(raw[6]) if len(raw) > 6 else True
        crouch = bool(raw[7]) if len(raw) > 7 else False
        hero_id = str(raw[8] or "") if len(raw) > 8 else ""
        clip_hint = str(raw[9]) if len(raw) > 9 and raw[9] else None
        return HeroTakeSample(
            t=t, x=x, y=y, z=z, yaw=yaw,
            speed=speed, grounded=grounded, crouch=crouch,
            hero_id=hero_id, clip_hint=clip_hint,
        )
    return None


def shortest_angle_delta(a: float, b: float) -> float:
    delta = math.fmod(float(b) - float(a), 360.0)
    if delta > 180.0:
        delta -= 360.0
    elif delta < -180.0:
        delta += 360.0
    return delta


def unwrap_yaw_degrees(yaws: Sequence[float]) -> list[float]:
    if not yaws:
        return []
    out = [float(yaws[0])]
    prev_raw = float(yaws[0])
    for raw in yaws[1:]:
        cur = float(raw)
        out.append(out[-1] + shortest_angle_delta(prev_raw, cur))
        prev_raw = cur
    return out


def normalize_angle_deg(angle: float) -> float:
    """Wrap an angle in degrees into ``(-180, 180]``."""
    wrapped = math.fmod(float(angle), 360.0)
    if wrapped > 180.0:
        wrapped -= 360.0
    elif wrapped <= -180.0:
        wrapped += 360.0
    return 0.0 if abs(wrapped) < 1e-9 else wrapped


def _normalize_ordered_samples(
    samples: Sequence[HeroTakeSample | Sequence[Any] | dict[str, Any]],
) -> list[HeroTakeSample]:
    cleaned: list[HeroTakeSample] = []
    for raw in samples or ():
        item = coerce_sample(raw)
        if item is not None:
            cleaned.append(item)
    if not cleaned:
        return []
    cleaned.sort(key=lambda s: s.t)
    deduped: list[HeroTakeSample] = [cleaned[0]]
    for item in cleaned[1:]:
        if item.t - deduped[-1].t <= 1e-9:
            deduped[-1] = item
        else:
            deduped.append(item)
    return deduped


def _rdp_keep_indices(
    ordered: Sequence[HeroTakeSample],
    unwrapped_yaws: Sequence[float],
    pos_epsilon: float,
    yaw_epsilon_deg: float,
    max_yaw_step_deg: float,
) -> list[int]:
    n = len(ordered)
    if n <= 2:
        return list(range(n))

    pos_eps = max(1e-3, float(pos_epsilon))
    yaw_eps = max(1e-3, float(yaw_epsilon_deg))
    yaw_step_cap = max(15.0, min(175.0, float(max_yaw_step_deg)))

    keep: list[int] = [0]

    def _recurse(start: int, end: int) -> None:
        if end <= start + 1:
            return
        s0, s1 = ordered[start], ordered[end]
        y0, y1 = unwrapped_yaws[start], unwrapped_yaws[end]
        t0, t1 = s0.t, s1.t
        span = max(1e-6, t1 - t0)

        best_idx = -1
        best_score = -1.0
        for idx in range(start + 1, end):
            si = ordered[idx]
            u = (si.t - t0) / span
            px = s0.x + (s1.x - s0.x) * u
            py = s0.y + (s1.y - s0.y) * u
            pz = s0.z + (s1.z - s0.z) * u
            pos_err = math.sqrt((si.x - px) ** 2 + (si.y - py) ** 2 + (si.z - pz) ** 2)
            yaw_interp = y0 + (y1 - y0) * u
            yaw_err = abs(unwrapped_yaws[idx] - yaw_interp)
            score = max(pos_err / pos_eps, yaw_err / yaw_eps)
            if score > best_score:
                best_score = score
                best_idx = idx

        needs_split = best_score > 1.0 or abs(y1 - y0) > yaw_step_cap
        if needs_split:
            split = best_idx if best_idx > start else (start + end) // 2
            if start < split < end:
                _recurse(start, split)
                keep.append(split)
                _recurse(split, end)

    _recurse(0, n - 1)
    keep.append(n - 1)
    keep.sort()
    return keep


def _apply_min_dt_spacing(
    ordered: Sequence[HeroTakeSample],
    keep_indices: Sequence[int],
    min_dt: float,
) -> list[int]:
    spacing = max(float(min_dt), anim_timeline.SAME_TIME * 2.0)
    filtered: list[int] = []
    last_idx = keep_indices[-1]
    for idx in keep_indices:
        t_s = ordered[idx].t
        if filtered and (t_s - ordered[filtered[-1]].t) < spacing:
            if idx == last_idx:
                if (t_s - ordered[filtered[-1]].t) < anim_timeline.SAME_TIME:
                    filtered[-1] = idx
                else:
                    filtered.append(idx)
            continue
        filtered.append(idx)
    return filtered


def decimate_hero_path(
    samples: Sequence[HeroTakeSample | Sequence[Any] | dict[str, Any]],
    *,
    pos_epsilon: float = DEFAULT_POS_EPSILON,
    yaw_epsilon_deg: float = DEFAULT_YAW_EPSILON_DEG,
    min_dt: float = DEFAULT_MIN_DT,
    max_keys: int = anim_timeline.MAX_MOVE_KEYS,
    max_yaw_step_deg: float = DEFAULT_MAX_YAW_STEP_DEG,
) -> list[HeroTakeSample]:
    """Decimate dense Play-Hero samples over world ``(x, y, z)`` and unwrapped ``yaw``.

    Always preserves the start and end endpoints, avoids +/-180 yaw wrap
    artifacts, and enforces both ``min_dt`` spacing and ``max_keys`` budget.
    """
    ordered = _normalize_ordered_samples(samples)
    if len(ordered) <= 2:
        return ordered

    unwrapped = unwrap_yaw_degrees([s.yaw for s in ordered])
    budget = max(2, int(max_keys))

    cur_pos_eps = max(1e-3, float(pos_epsilon))
    cur_yaw_eps = max(1e-3, float(yaw_epsilon_deg))
    chosen: list[int] = []
    for _attempt in range(12):
        raw_keep = _rdp_keep_indices(ordered, unwrapped, cur_pos_eps, cur_yaw_eps, max_yaw_step_deg)
        chosen = _apply_min_dt_spacing(ordered, raw_keep, min_dt)
        if len(chosen) <= budget:
            break
        cur_pos_eps *= 1.5
        cur_yaw_eps *= 1.5

    if len(chosen) > budget:
        step = (len(chosen) - 1) / float(budget - 1)
        reduced = [chosen[int(round(i * step))] for i in range(budget - 1)]
        reduced.append(chosen[-1])
        chosen = sorted(set(reduced))

    return [ordered[idx] for idx in chosen]


# -- locomotion classification, debouncing & VPK clip lookup -------------------

def hero_slug(hero_id: str | None) -> str:
    text = str(hero_id or "").strip().casefold()
    if text.startswith("hero_"):
        text = text[5:]
    if text in HERO_CODENAME_SLUGS:
        return HERO_CODENAME_SLUGS[text]
    cleaned = _SLUG_CLEAN_RE.sub("_", text).strip("_")
    return cleaned or "generic"


def classify_sample_locomotion(
    sample: HeroTakeSample,
    thresholds: LocomotionThresholds | None = None,
) -> str:
    limits = thresholds or LocomotionThresholds()
    if not sample.grounded:
        return "air"
    if sample.crouch:
        return "crouch"
    if sample.speed <= limits.idle_max:
        return "idle"
    if sample.speed <= limits.walk_max:
        return "walk"
    if sample.speed <= limits.run_max:
        return "run"
    return "sprint"


def placeholder_clip_path(hero_id: str | None, state: str) -> str:
    slug = hero_slug(hero_id)
    state_slug = state if state in LOCOMOTION_STATES else "idle"
    return rig_pose.clip_path(f"models/heroes_staging/{slug}/clips/loco_{state_slug}.vnmclip_c")


def _model_folder_prefix(model_path: str | None) -> str:
    if not model_path:
        return ""
    norm = str(model_path).strip().replace("\\", "/").casefold()
    if "/" not in norm:
        return ""
    return norm.rsplit("/", 1)[0] + "/"


def _hero_match_tokens(hero_id: str | None, model_path: str | None = None) -> tuple[str, ...]:
    tokens: list[str] = []
    if model_path:
        parts = str(model_path).strip().replace("\\", "/").casefold().split("/")
        for idx, part in enumerate(parts):
            if part in ("heroes_staging", "heroes_wip", "heroes") and idx + 1 < len(parts):
                folder = parts[idx + 1]
                if folder:
                    tokens.append(folder)
                    mapped_folder = HERO_CODENAME_SLUGS.get(folder, folder)
                    tokens.append(mapped_folder)
                    tokens.extend(HERO_FOLDER_ALIASES.get(mapped_folder, ()))
                break
    raw_slug = str(hero_id or "").strip().casefold()
    if raw_slug.startswith("hero_"):
        raw_slug = raw_slug[5:]
    mapped_slug = hero_slug(hero_id)
    for tok in (mapped_slug, raw_slug, *HERO_FOLDER_ALIASES.get(mapped_slug, ())):
        if tok and tok != "generic":
            tokens.append(tok)
    return tuple(dict.fromkeys(tokens))


def _clip_matches_state(filename: str, state_key: str, pattern: str, *, strict: bool) -> bool:
    if pattern not in filename:
        return False
    if state_key in ("walk", "run", "sprint"):
        if "crouch" in filename:
            return False
        if any(filename.endswith(sfx) for sfx in _NON_FORWARD_SUFFIXES):
            return False
    elif state_key == "idle":
        if "crouch" in filename:
            return False
    elif state_key == "crouch":
        if any(filename.endswith(sfx) for sfx in _NON_FORWARD_SUFFIXES):
            return False
    if strict and any(marker in filename for marker in _NON_LOCO_MARKERS):
        return False
    return True


def _pick_from_pool(pool: Sequence[str], state_key: str) -> str | None:
    if not pool:
        return None
    states_to_try = (state_key, *_STATE_FALLBACKS.get(state_key, ()))
    for strict in (True, False):
        for st in states_to_try:
            for pat in STATE_CLIP_PATTERNS[st]:
                matches = [
                    p for p in pool
                    if _clip_matches_state(p.rsplit("/", 1)[-1], st, pat, strict=strict)
                ]
                if matches:
                    matches.sort(key=lambda p: (len(p.rsplit("/", 1)[-1]), p))
                    return matches[0]
    return None


def resolve_locomotion_clip(
    hero_id: str | None,
    state: str,
    *,
    available_clips: Iterable[str] | None = None,
    clip_hint: str | None = None,
    model_path: str | None = None,
) -> str:
    if clip_hint:
        try:
            return rig_pose.clip_path(clip_hint)
        except ValueError:
            pass

    state_key = state if state in STATE_CLIP_PATTERNS else "idle"

    if available_clips:
        valid_paths: list[str] = []
        for entry in available_clips:
            try:
                valid_paths.append(rig_pose.clip_path(entry))
            except ValueError:
                continue

        exact_prefix = _model_folder_prefix(model_path)
        exact_scoped = [p for p in valid_paths if exact_prefix and p.startswith(exact_prefix)]

        hero_tokens = _hero_match_tokens(hero_id, model_path)
        hero_scoped = [
            p for p in valid_paths
            if any(f"/{tok}/" in p for tok in hero_tokens)
        ] if hero_tokens else []

        # Exact actor folder first, then hero alias folders. Never leak into another
        # hero, NPC, or ability (e.g. rabbit) once this hero has clips of its own.
        if exact_scoped:
            picked = _pick_from_pool(exact_scoped, state_key)
            if picked is not None:
                return picked
        if hero_scoped:
            picked = _pick_from_pool(hero_scoped, state_key)
            if picked is not None:
                return picked
        else:
            # Generic fallback (used by synthetic/mock clip lists without hero folders):
            # prefer hero paths over NPC/ability clips when both are present.
            hero_only = [
                p for p in valid_paths
                if "/abilities/" not in p and "/npc" not in p and "/trooper" not in p
            ]
            picked = _pick_from_pool(hero_only or valid_paths, state_key)
            if picked is not None:
                return picked

    return placeholder_clip_path(hero_id, state_key)


def _load_vpk_clip_paths(vpk_path: str | Path | None) -> tuple[str, ...]:
    if not vpk_path:
        return ()
    try:
        from . import vpk_models
        return tuple(vpk_models.clip_paths(vpk_path).values())
    except Exception:
        LOG.debug("Could not load VPK clips from %s; using placeholder clips", vpk_path, exc_info=True)
        return ()


def _merge_adjacent_runs(runs: list[dict[str, Any]]) -> list[dict[str, Any]]:
    if not runs:
        return []
    merged = [dict(runs[0])]
    for run in runs[1:]:
        prev = merged[-1]
        if prev["state"] == run["state"] and prev["clip_hint"] == run["clip_hint"]:
            prev_dur = max(0.0, prev["end_s"] - prev["start_s"])
            cur_dur = max(0.0, run["end_s"] - run["start_s"])
            total = prev_dur + cur_dur
            if total > 0:
                prev["avg_speed"] = (prev["avg_speed"] * prev_dur + run["avg_speed"] * cur_dur) / total
            prev["end_s"] = run["end_s"]
        else:
            merged.append(dict(run))
    return merged


def _debounce_runs(runs: list[dict[str, Any]], min_segment_s: float) -> list[dict[str, Any]]:
    floor = max(anim_timeline.STRIP_MIN, float(min_segment_s))
    current = _merge_adjacent_runs(runs)
    while len(current) > 1:
        shortest_idx = -1
        shortest_dur = floor
        for idx, run in enumerate(current):
            dur = run["end_s"] - run["start_s"]
            if dur < shortest_dur:
                shortest_dur = dur
                shortest_idx = idx
        if shortest_idx < 0:
            break

        if shortest_idx == 0:
            target = 1
        elif shortest_idx == len(current) - 1:
            target = shortest_idx - 1
        else:
            left = current[shortest_idx - 1]
            right = current[shortest_idx + 1]
            if left["state"] == right["state"] and left["clip_hint"] == right["clip_hint"]:
                target = shortest_idx - 1
            else:
                left_dur = left["end_s"] - left["start_s"]
                right_dur = right["end_s"] - right["start_s"]
                target = (shortest_idx - 1) if left_dur >= right_dur else (shortest_idx + 1)

        victim = current[shortest_idx]
        host = current[target]
        if target < shortest_idx:
            host["end_s"] = victim["end_s"]
        else:
            host["start_s"] = victim["start_s"]
        del current[shortest_idx]
        current = _merge_adjacent_runs(current)
    return current


def classify_locomotion_segments(
    samples: Sequence[HeroTakeSample | Sequence[Any] | dict[str, Any]],
    *,
    thresholds: LocomotionThresholds | None = None,
    min_segment_s: float = DEFAULT_MIN_SEGMENT_S,
    hero_id: str | None = None,
    model_path: str | None = None,
    available_clips: Iterable[str] | None = None,
    vpk_path: str | Path | None = None,
) -> list[LocomotionSegment]:
    """Classify and debounce Play-Hero samples into VPK clip strip candidates."""
    ordered = _normalize_ordered_samples(samples)
    if len(ordered) < 2:
        return []
    total_span = ordered[-1].t - ordered[0].t
    if total_span < anim_timeline.STRIP_MIN:
        return []

    clips_pool: tuple[str, ...]
    if available_clips is not None:
        clips_pool = tuple(available_clips)
    else:
        clips_pool = _load_vpk_clip_paths(vpk_path)

    effective_hero = hero_id or next((s.hero_id for s in ordered if s.hero_id), "")

    raw_runs: list[dict[str, Any]] = []
    for i in range(len(ordered) - 1):
        s_cur = ordered[i]
        s_nxt = ordered[i + 1]
        dt = s_nxt.t - s_cur.t
        if dt <= 0.0:
            continue
        state = classify_sample_locomotion(s_cur, thresholds)
        raw_runs.append({
            "state": state,
            "start_s": s_cur.t,
            "end_s": s_nxt.t,
            "clip_hint": s_cur.clip_hint,
            "avg_speed": s_cur.speed,
        })

    if not raw_runs:
        return []

    debounced = _debounce_runs(raw_runs, min_segment_s)
    segments: list[LocomotionSegment] = []
    for run in debounced:
        dur = run["end_s"] - run["start_s"]
        if dur < anim_timeline.STRIP_MIN:
            continue
        state = run["state"]
        path = resolve_locomotion_clip(
            effective_hero,
            state,
            available_clips=clips_pool,
            clip_hint=run["clip_hint"],
            model_path=model_path,
        )
        fname = path.rsplit("/", 1)[-1]
        clip_speed = 0.72 if (state == "walk" and "walk" not in fname and "run" in fname) else 1.0
        segments.append(LocomotionSegment(
            state=state,
            start_s=float(run["start_s"]),
            end_s=float(run["end_s"]),
            clip_path=path,
            clip_id=rig_pose.clip_id(path),
            loop=state not in NON_LOOPING_STATES,
            speed=clip_speed,
            avg_speed=float(run["avg_speed"]),
        ))
    return segments


def _trim_overlapping_strips(
    clips: list[dict[str, Any]],
    actor_uid: int,
    t_start: float,
    t_end: float,
) -> list[dict[str, Any]]:
    kept: list[dict[str, Any]] = []
    eps = anim_timeline.SAME_TIME
    for strip in clips:
        if strip["uid"] != actor_uid:
            kept.append(strip)
            continue
        s0 = float(strip["start_s"])
        s1 = s0 + float(strip["duration_s"])
        if s1 <= t_start + eps or s0 >= t_end - eps:
            kept.append(strip)
            continue
        if s0 < t_start - anim_timeline.STRIP_MIN:
            left = dict(strip)
            left["duration_s"] = round(t_start - s0, 4) + 0.0
            kept.append(left)
        if s1 > t_end + anim_timeline.STRIP_MIN:
            right = dict(strip)
            delta = t_end - s0
            right["start_s"] = round(t_end, 4) + 0.0
            right["duration_s"] = round(s1 - t_end, 4) + 0.0
            right["trim_in_s"] = round(
                min(anim_timeline.TRIM_MAX, float(strip.get("trim_in_s", 0.0)) + delta * float(strip.get("speed", 1.0))),
                4,
            ) + 0.0
            kept.append(right)
    return kept


def bake_hero_take_to_timeline(
    timeline: dict | None,
    actor_uid: int,
    samples: Sequence[HeroTakeSample | Sequence[Any] | dict[str, Any]],
    *,
    start_time_s: float = 0.0,
    pos_epsilon: float = DEFAULT_POS_EPSILON,
    yaw_epsilon_deg: float = DEFAULT_YAW_EPSILON_DEG,
    min_dt: float = DEFAULT_MIN_DT,
    min_segment_s: float = DEFAULT_MIN_SEGMENT_S,
    thresholds: LocomotionThresholds | None = None,
    hero_id: str | None = None,
    model_path: str | None = None,
    available_clips: Iterable[str] | None = None,
    vpk_path: str | Path | None = None,
    easing: str = "linear",
    scale: float = 1.0,
    visible: bool = True,
    replace_range: bool = True,
    include_clips: bool = True,
    clip_crossfade_s: float = DEFAULT_CLIP_CROSSFADE_S,
    grow_duration: bool = True,
) -> tuple[dict, HeroTakeBakeSummary]:
    uid = int(actor_uid)
    if uid <= 0 or uid > 0xFFFFFFFF:
        raise ValueError("actor_uid must name a placed Stage actor")

    base_timeline = anim_timeline.validate(timeline or {})
    ordered = _normalize_ordered_samples(samples)
    if not ordered:
        return base_timeline, HeroTakeBakeSummary(
            actor_uid=uid,
            sample_count=0,
            move_keys_written=0,
            clip_strips_written=0,
            t_start_s=float(start_time_s),
            t_end_s=float(start_time_s),
        )

    origin_t = ordered[0].t
    anchor_t = max(0.0, min(anim_timeline.DURATION_MAX, float(start_time_s)))

    shifted: list[HeroTakeSample] = []
    for s in ordered:
        tl_t = round(anchor_t + (s.t - origin_t), 4) + 0.0
        if tl_t > anim_timeline.DURATION_MAX:
            break
        shifted.append(HeroTakeSample(
            t=tl_t,
            x=s.x,
            y=s.y,
            z=s.z,
            yaw=s.yaw,
            speed=s.speed,
            grounded=s.grounded,
            crouch=s.crouch,
            hero_id=s.hero_id,
            clip_hint=s.clip_hint,
            pitch=s.pitch,
            roll=s.roll,
        ))

    if not shifted:
        return base_timeline, HeroTakeBakeSummary(
            actor_uid=uid,
            sample_count=len(ordered),
            move_keys_written=0,
            clip_strips_written=0,
            t_start_s=anchor_t,
            t_end_s=anchor_t,
        )

    t_start = shifted[0].t
    t_end = shifted[-1].t

    working = dict(base_timeline)
    if replace_range:
        lo = t_start - anim_timeline.SAME_TIME
        hi = t_end + anim_timeline.SAME_TIME
        if "moves" in working:
            working["moves"] = [
                key for key in working["moves"]
                if not (key["uid"] == uid and lo <= float(key["time_s"]) <= hi)
            ]
        if include_clips and "clips" in working and t_end - t_start >= anim_timeline.STRIP_MIN:
            working["clips"] = _trim_overlapping_strips(working["clips"], uid, t_start, t_end)
        working = anim_timeline.validate(working)

    existing_move_count = len(working.get("moves", []))
    move_budget = max(0, anim_timeline.MAX_MOVE_KEYS - existing_move_count)
    decimated: list[HeroTakeSample] = []
    if move_budget >= 2:
        decimated = decimate_hero_path(
            shifted,
            pos_epsilon=pos_epsilon,
            yaw_epsilon_deg=yaw_epsilon_deg,
            min_dt=min_dt,
            max_keys=move_budget,
        )
    elif move_budget == 1:
        decimated = [shifted[0]]

    updated = working
    moves_written = 0
    for sample in decimated:
        obj_state = {
            "position": [sample.x, sample.y, sample.z],
            "angles": [
                normalize_angle_deg(sample.pitch),
                normalize_angle_deg(sample.yaw),
                normalize_angle_deg(sample.roll),
            ],
            "scale": float(scale),
            "visible": bool(visible),
        }
        updated, _idx = anim_timeline.capture_move(
            updated,
            uid,
            sample.t,
            obj_state,
            easing=easing,
        )
        moves_written += 1

    segments: list[LocomotionSegment] = []
    strips_written = 0
    if include_clips:
        segments = classify_locomotion_segments(
            shifted,
            thresholds=thresholds,
            min_segment_s=min_segment_s,
            hero_id=hero_id,
            model_path=model_path,
            available_clips=available_clips,
            vpk_path=vpk_path,
        )
        existing_strip_count = len(updated.get("clips", []))
        strip_budget = max(0, anim_timeline.MAX_STRIPS - existing_strip_count)
        written_segments: list[LocomotionSegment] = []
        prev_len: float | None = None
        for seg in segments[:strip_budget]:
            seg_start = seg.start_s
            seg_len = seg.duration_s
            if prev_len is not None and clip_crossfade_s > 0.0:
                blend = anim_timeline.chain_blend(clip_crossfade_s, prev_len, seg_len)
                if blend > 1e-4 and seg_start >= blend:
                    seg_start = round(seg_start - blend, 4) + 0.0
                    seg_len = round(seg.end_s - seg_start, 4) + 0.0
            if seg_len < anim_timeline.STRIP_MIN:
                continue
            updated, _idx = anim_timeline.add_strip(
                updated,
                uid,
                seg.clip_id,
                seg_start,
                seg_len,
                path=seg.clip_path,
                trim_in=0.0,
                speed=seg.speed,
                loop=seg.loop,
                in_place=True,
            )
            prev_len = seg_len
            strips_written += 1
            written_segments.append(seg)
        segments = written_segments

    if grow_duration and updated:
        cur_duration, _loop = anim_timeline.settings(updated)
        if t_end > cur_duration:
            new_duration = max(
                anim_timeline.DURATION_MIN,
                min(anim_timeline.DURATION_MAX, float(math.ceil(t_end - 1e-4))),
            )
            updated = anim_timeline.set_duration(updated, new_duration)

    summary = HeroTakeBakeSummary(
        actor_uid=uid,
        sample_count=len(shifted),
        move_keys_written=moves_written,
        clip_strips_written=strips_written,
        t_start_s=t_start,
        t_end_s=t_end,
        segments=tuple(segments),
        decimated_samples=tuple(decimated),
    )
    return updated, summary


class HeroTakeRecorder:

    def __init__(self, *, clock: Callable[[], float] | None = None):
        self._clock = clock or time.monotonic
        self._lock = threading.Lock()
        self._stop_event = threading.Event()
        self._thread: threading.Thread | None = None
        self._recording = False
        self._actor_uid: int = 0
        self._hero_id: str = ""
        self._start_time_s: float = 0.0
        self._t0: float = 0.0
        self._samples: list[HeroTakeSample] = []

    @property
    def is_recording(self) -> bool:
        with self._lock:
            return self._recording

    @property
    def actor_uid(self) -> int:
        with self._lock:
            return self._actor_uid

    @property
    def hero_id(self) -> str:
        with self._lock:
            return self._hero_id

    @property
    def start_time_s(self) -> float:
        with self._lock:
            return self._start_time_s

    @property
    def sample_count(self) -> int:
        with self._lock:
            return len(self._samples)

    def start(
        self,
        actor_uid: int,
        *,
        hero_id: str = "",
        start_time_s: float = 0.0,
        sample_hz: float = DEFAULT_SAMPLE_HZ,
        sampler: Callable[[], HeroTakeSample | dict[str, Any] | None] | None = None,
    ) -> None:
        uid = int(actor_uid)
        if uid <= 0 or uid > 0xFFFFFFFF:
            raise ValueError("actor_uid must name a placed Stage actor")
        self.cancel()
        with self._lock:
            self._actor_uid = uid
            self._hero_id = str(hero_id or "")
            self._start_time_s = max(0.0, float(start_time_s))
            self._t0 = float(self._clock())
            self._samples = []
            self._recording = True
            self._stop_event.clear()
        if sampler is not None:
            hz = max(5.0, min(120.0, float(sample_hz)))
            period = 1.0 / hz
            self._thread = threading.Thread(
                target=self._sample_loop,
                args=(sampler, period),
                name="dolly-hero-take-recorder",
                daemon=True,
            )
            self._thread.start()

    def _sample_loop(
        self,
        sampler: Callable[[], HeroTakeSample | dict[str, Any] | None],
        period: float,
    ) -> None:
        while not self._stop_event.is_set():
            try:
                raw = sampler()
                if raw is not None:
                    self.record_sample(raw)
            except Exception:
                LOG.debug("Hero take sampler failed on tick", exc_info=True)
            if self._stop_event.wait(period):
                break

    def record_sample(self, sample: HeroTakeSample | Sequence[Any] | dict[str, Any]) -> bool:
        with self._lock:
            if not self._recording or len(self._samples) >= MAX_RECORDED_SAMPLES:
                return False
            coerced = coerce_sample(sample)
            if coerced is None:
                return False
            hero_id = coerced.hero_id or self._hero_id
            speed = coerced.speed
            if speed <= 0.0 and self._samples:
                prev = self._samples[-1]
                dt = coerced.t - prev.t
                if dt > 1e-4:
                    speed = math.hypot(coerced.x - prev.x, coerced.y - prev.y) / dt
            entry = HeroTakeSample(
                t=coerced.t,
                x=coerced.x,
                y=coerced.y,
                z=coerced.z,
                yaw=coerced.yaw,
                speed=speed,
                grounded=coerced.grounded,
                crouch=coerced.crouch,
                hero_id=hero_id,
                clip_hint=coerced.clip_hint,
                pitch=coerced.pitch,
                roll=coerced.roll,
            )
            self._samples.append(entry)
            return True

    def record_pose(
        self,
        x: float,
        y: float,
        z: float,
        yaw: float,
        *,
        t: float | None = None,
        speed: float | None = None,
        grounded: bool = True,
        crouch: bool = False,
        hero_id: str | None = None,
        clip_hint: str | None = None,
        pitch: float = 0.0,
        roll: float = 0.0,
    ) -> bool:
        """Convenience push hook for callers with raw world pose values."""
        with self._lock:
            if not self._recording or len(self._samples) >= MAX_RECORDED_SAMPLES:
                return False
            now = float(self._clock()) - self._t0 if t is None else float(t)
            derived_speed = 0.0
            if speed is not None and math.isfinite(float(speed)):
                derived_speed = max(0.0, float(speed))
            elif self._samples:
                prev = self._samples[-1]
                dt = now - prev.t
                if dt > 1e-4:
                    derived_speed = math.hypot(float(x) - prev.x, float(y) - prev.y) / dt
            sample = HeroTakeSample(
                t=now,
                x=float(x),
                y=float(y),
                z=float(z),
                yaw=float(yaw),
                speed=derived_speed,
                grounded=bool(grounded),
                crouch=bool(crouch),
                hero_id=str(hero_id if hero_id is not None else self._hero_id),
                clip_hint=clip_hint,
                pitch=float(pitch),
                roll=float(roll),
            )
            coerced = coerce_sample(sample)
            if coerced is None:
                return False
            self._samples.append(coerced)
            return True

    def stop(self) -> list[HeroTakeSample]:
        self._stop_event.set()
        thread = self._thread
        self._thread = None
        if thread is not None and thread.is_alive():
            thread.join(timeout=1.0)
        with self._lock:
            self._recording = False
            samples = list(self._samples)
            self._samples = []
            return samples

    def cancel(self) -> None:
        self._stop_event.set()
        thread = self._thread
        self._thread = None
        if thread is not None and thread.is_alive():
            thread.join(timeout=1.0)
        with self._lock:
            self._recording = False
            self._samples = []

    def snapshot_samples(self) -> list[HeroTakeSample]:
        with self._lock:
            return list(self._samples)


__all__ = [
    "DEFAULT_CLIP_CROSSFADE_S",
    "DEFAULT_MAX_YAW_STEP_DEG",
    "DEFAULT_MIN_DT",
    "DEFAULT_MIN_SEGMENT_S",
    "DEFAULT_POS_EPSILON",
    "DEFAULT_SAMPLE_HZ",
    "DEFAULT_YAW_EPSILON_DEG",
    "HERO_CODENAME_SLUGS",
    "HeroTakeBakeSummary",
    "HeroTakeRecorder",
    "HeroTakeSample",
    "LOCOMOTION_STATES",
    "LocomotionSegment",
    "LocomotionThresholds",
    "MAX_RECORDED_SAMPLES",
    "NON_LOOPING_STATES",
    "STATE_CLIP_PATTERNS",
    "bake_hero_take_to_timeline",
    "classify_locomotion_segments",
    "classify_sample_locomotion",
    "coerce_sample",
    "decimate_hero_path",
    "hero_slug",
    "normalize_angle_deg",
    "placeholder_clip_path",
    "resolve_locomotion_clip",
    "shortest_angle_delta",
    "unwrap_yaw_degrees",
]
