"""Stock clip events for Stage FX: a clip's particle and sound cues, and muzzle flashes.

A compiled AnimGraph clip (``.vnmclip_c``) keeps its events in the DATA
block's ``m_events``. Checked against every hero clip in the stock
``pak01_dir.vpk`` (11,822 clips):

* ``CNmParticleEvent`` (265 events, 177 clips; mostly reloads and casts):
  ``m_hParticleSystem`` the ``.vpcf``, ``m_type`` ``Create`` (with
  ``m_attachmentPoint0``, usually ``muzzle_fx``) or ``Create_CFG`` (no
  attachment), ``m_target`` ``Self``.
* ``CNmTaggedSoundEvent`` (9,199 events): ``m_name`` a tag (``footstep``,
  ``reload_mid``, ``melee_swing``) the hero's ``scripts/tagged_sounds``
  ``.vdata`` maps to a sound event (:mod:`dolly.stage_sfx`).
* ``CNmBodyGroupEvent``: toggles mesh bodygroups (e.g. weapon/cloak swaps)
  at clip-local timestamps via ``m_groupName`` + ``m_nGroupValue``.
* ``CNmClothEvent``: enables/freezes/tunes hero cloth simulation during
  a clip span (``m_bEnabled`` / ``m_flStiffness`` / ``m_flDamping``).
* ``CNmLegacyEvent``, ``CNmFootEvent``, ``CNmIDEvent`` and
  ``CNmTransitionEvent`` carry no stageable effect.

Every event's ``m_flStartTime`` / ``m_flDuration`` is ``{"m_flValue": u}``
with ``u`` a fraction of the clip (0..1, never above 1 in the stock files);
seconds are ``u * m_flDuration`` of the clip. No shooting clip carries a
particle event: the weapon spawns its muzzle flash in code. The weapon's
effect is ``m_szMuzzleFlashEffectName`` of the hero's primary weapon in
``scripts/abilities.vdata``; :data:`MUZZLE_FLASHES` is that table, read from
the stock ``heroes.vdata`` and ``abilities.vdata`` and checked to exist in the
archive. A model it does not list tries ``particles/weapon_fx/<hero>/
<hero>_muzzle_flash.vpcf`` and then :data:`GENERIC_MUZZLE_FLASH`.

``strip_times`` places one clip-local event on the timeline the way the
native sampler plays a strip: clip time ``trim_in + (t - start) * speed``,
wrapped by the clip's length when the strip loops, clamped otherwise.
"""
from __future__ import annotations

from dataclasses import dataclass
import math
from pathlib import PurePosixPath

from . import source2_assets, stage_fx, vpk_particles

INSTANT_FX_SECONDS = 1.5
MAX_EVENTS = 256
CREATE_TYPES = frozenset(("Create", "Create_CFG"))

GENERIC_MUZZLE_FLASH = "particles/weapon_fx/default_muzzle_flash.vpcf"
MUZZLE_FLASHES = {
    "models/heroes_staging/archer/archer.vmdl": "particles/weapon_fx/archer/archer_muzzle_flash.vpcf",
    "models/heroes_staging/astro/astro.vmdl": "particles/weapon_fx/astro/astro_muzzle_flash.vpcf",
    "models/heroes_staging/bebop/bebop.vmdl": "particles/weapon_fx/bebop/bebop_muzzle_flash.vpcf",
    "models/heroes_staging/chrono/chrono.vmdl": "particles/weapon_fx/chrono/chrono_muzzle_flash.vpcf",
    "models/heroes_staging/gigawatt_prisoner/gigawatt_prisoner.vmdl":
        "particles/weapon_fx/gigawatt/gigawatt_muzzle_flash.vpcf",
    "models/heroes_staging/haze/haze.vmdl": "particles/weapon_fx/haze/haze_muzzle_flash.vpcf",
    "models/heroes_staging/hornet_v3/hornet.vmdl": "particles/weapon_fx/hornet/hornet_muzzle_flash.vpcf",
    "models/heroes_staging/kelvin_v2/kelvin.vmdl": "particles/weapon_fx/kelvin/kelvin_muzzle_flash.vpcf",
    "models/heroes_staging/magician_v2/magician.vmdl":
        "particles/weapon_fx/magician/magician_muzzle_flash_wand.vpcf",
    "models/heroes_staging/mirage_v2/mirage.vmdl": "particles/weapon_fx/mirage/mirage_muzzle_flash.vpcf",
    "models/heroes_staging/nano/nano_v2/nano.vmdl": "particles/weapon_fx/nano/nano_muzzle_flash.vpcf",
    "models/heroes_staging/operative/operative.vmdl":
        "particles/weapon_fx/operative/operative_muzzle_flash.vpcf",
    "models/heroes_staging/shiv/shiv.vmdl": "particles/weapon_fx/shiv/shiv_shotgun_muzzle_flash.vpcf",
    "models/heroes_staging/viper/viper.vmdl": "particles/weapon_fx/haze/haze_muzzle_flash.vpcf",
    "models/heroes_staging/viscous/viscous.vmdl": "particles/weapon_fx/viscous/viscous_muzzle_flash.vpcf",
    "models/heroes_staging/warden/warden.vmdl": "particles/weapon_fx/warden/warden_muzzle_flash.vpcf",
    "models/heroes_wip/abrams/abrams.vmdl": "particles/weapon_fx/bull/bull_muzzle_flash.vpcf",
    "models/heroes_wip/artist/artist.vmdl": "particles/weapon_fx/artist/artist_weapon_firing.vpcf",
    "models/heroes_wip/baba/baba.vmdl": "particles/weapon_fx/baba/baba_muzzle_flash.vpcf",
    "models/heroes_wip/bookworm/bookworm.vmdl": "particles/weapon_fx/bookworm/bookworm_muzzle_flash.vpcf",
    "models/heroes_wip/chessmaster/chessmaster.vmdl":
        "particles/weapon_fx/chessmaster/chessmaster_muzzle_flash.vpcf",
    "models/heroes_wip/deadpack/deadpack.vmdl": "particles/weapon_fx/airheart/airheart_muzzle_flash.vpcf",
    "models/heroes_wip/doorman_v2/doorman.vmdl": "particles/weapon_fx/doorman/doorman_muzzle_flash.vpcf",
    "models/heroes_wip/drifter/drifter.vmdl": "particles/weapon_fx/drifter/drifter_muzzle_flash.vpcf",
    "models/heroes_wip/dynamo/dynamo.vmdl": "particles/weapon_fx/dynamo/dynamo_muzzle_flash.vpcf",
    "models/heroes_wip/familiar/familiar_wip.vmdl":
        "particles/weapon_fx/familiar/familiar_muzzle_flash.vpcf",
    "models/heroes_wip/fencer/fencer.vmdl": "particles/weapon_fx/fencer/fencer_firing.vpcf",
    "models/heroes_wip/frank/frank.vmdl": "particles/weapon_fx/frank/frank_muzzle_flash.vpcf",
    "models/heroes_wip/geist/geist.vmdl": "particles/weapon_fx/ghost/ghost_muzzle_flash.vpcf",
    "models/heroes_wip/inferno/inferno.vmdl": "particles/weapon_fx/inferno/inferno_muzzle_flash.vpcf",
    "models/heroes_wip/ivy/ivy.vmdl": "particles/weapon_fx/tengu/tengu_muzzle_flash.vpcf",
    "models/heroes_wip/lash/lash.vmdl": "particles/weapon_fx/lash/lash_muzzle_flash.vpcf",
    "models/heroes_wip/mcginnis/mcginnis.vmdl": "particles/weapon_fx/mcginnis/mcginnis_muzzle_flash.vpcf",
    "models/heroes_wip/nurse/nurse.vmdl": "particles/weapon_fx/nurse/nurse_muzzle_flash.vpcf",
    "models/heroes_wip/pocket/pocket.vmdl": "particles/weapon_fx/pocket/pocket_muzzle_flash.vpcf",
    "models/heroes_wip/priest/priest.vmdl": "particles/weapon_fx/priest/priest_muzzle_flash.vpcf",
    "models/heroes_wip/punkgoat/punkgoat.vmdl": "particles/weapon_fx/punkgoat/punkgoat_muzzle_flash.vpcf",
    "models/heroes_wip/ratking/ratking.vmdl": "particles/weapon_fx/ratking/ratking_muzzle_flash.vpcf",
    "models/heroes_wip/unicorn/unicorn.vmdl": "particles/weapon_fx/unicorn/unicorn_muzzle_flash.vpcf",
    "models/heroes_wip/vampirebat/vampirebat.vmdl":
        "particles/weapon_fx/vampirebat/vampirebat_muzzle_flash.vpcf",
    "models/heroes_wip/werewolf/werewolf.vmdl":
        "particles/weapon_fx/werewolf/werewolf_shotgun_muzzle_flash.vpcf",
    "models/heroes_wip/wraith/wraith.vmdl": "particles/weapon_fx/wraith/wraith_muzzle_flash.vpcf",
}


@dataclass(frozen=True)
class ParticleEvent:
    time_s: float
    duration_s: float
    path: str
    attachment: str = ""


@dataclass(frozen=True)
class SoundEvent:
    time_s: float
    name: str
    attachment: str = ""


@dataclass(frozen=True)
class BodyGroupEvent:
    time_s: float
    duration_s: float
    group_name: str
    group_value: int = 0
    choice_name: str = ""


@dataclass(frozen=True)
class ClothEvent:
    time_s: float
    duration_s: float
    enabled: bool = True
    stiffness: float | None = None
    damping: float | None = None
    speed_in: float = 10.0
    speed_out: float = 10.0
    vertex_set_name: str = ""
    effect_name: str = ""
    event_type: int = 0


@dataclass(frozen=True)
class ActiveClipEventState:
    """Evaluated bodygroup overrides and cloth runtime modifiers at a clip timestamp."""

    clip_time_s: float
    body_groups: dict[str, int]
    body_group_choices: dict[str, str]
    cloth_enabled: bool | None = None
    cloth_stiffness_scale: float = 1.0
    cloth_damping_scale: float = 1.0
    cloth_stiffness_blend: float = 0.0
    active_cloth_effects: tuple[str, ...] = ()
    active_cloth_vertex_sets: tuple[str, ...] = ()


@dataclass(frozen=True)
class ClipEvents:
    duration_s: float
    particles: tuple[ParticleEvent, ...] = ()
    sounds: tuple[SoundEvent, ...] = ()
    body_groups: tuple[BodyGroupEvent, ...] = ()
    cloth: tuple[ClothEvent, ...] = ()


def _fraction(value) -> float | None:
    if isinstance(value, dict):
        value = value.get("m_flValue")
    if isinstance(value, bool) or not isinstance(value, (int, float)) \
            or not math.isfinite(value):
        return None
    return min(1.0, max(0.0, float(value)))


def _resource_path(value) -> str:
    return value.strip() if isinstance(value, str) else ""


def stageable_particle(path) -> bool:
    if not isinstance(path, str) or not stage_fx.valid_path(path):
        return False
    return vpk_particles.is_stageable(path + "_c")


def parse_clip_events(root) -> ClipEvents | None:
    if not isinstance(root, dict):
        return None
    duration = root.get("m_flDuration")
    if isinstance(duration, bool) or not isinstance(duration, (int, float)) \
            or not math.isfinite(duration) or duration <= 0:
        return None
    duration = float(duration)
    particles, sounds, body_groups, cloth = [], [], [], []
    events = root.get("m_events")
    for event in (events if isinstance(events, list) else ())[:MAX_EVENTS]:
        if not isinstance(event, dict):
            continue
        start = _fraction(event.get("m_flStartTime"))
        if start is None:
            continue
        length = _fraction(event.get("m_flDuration")) or 0.0
        kind = event.get("_class")
        if kind == "CNmParticleEvent":
            path = _resource_path(event.get("m_hParticleSystem"))
            if path.endswith(".vpcf_c"):
                path = path[:-2]
            if event.get("m_type") not in CREATE_TYPES or not stageable_particle(path):
                continue
            particles.append(ParticleEvent(round(start * duration, 4),
                                           round(length * duration, 4), path,
                                           _resource_path(event.get("m_attachmentPoint0"))))
        elif kind == "CNmTaggedSoundEvent":
            name = event.get("m_name")
            if isinstance(name, str) and name.strip():
                sounds.append(SoundEvent(round(start * duration, 4), name.strip(),
                                         _resource_path(event.get("m_attachmentName"))))
        elif kind == "CNmBodyGroupEvent":
            gname = event.get("m_groupName")
            if isinstance(gname, str) and gname.strip():
                raw_val = event.get("m_nGroupValue", 0)
                gval = int(raw_val) if isinstance(raw_val, int) and not isinstance(raw_val, bool) else 0
                choice = _resource_path(event.get("m_choiceName"))
                body_groups.append(BodyGroupEvent(round(start * duration, 4),
                                                  round(length * duration, 4),
                                                  gname.strip(), gval, choice))
        elif kind == "CNmClothEvent":
            enabled = bool(event.get("m_bEnabled", True))
            stiff = event.get("m_flStiffness")
            damp = event.get("m_flDamping")
            speed_in_raw = event.get("m_flSpeedIn", 10.0)
            speed_out_raw = event.get("m_flSpeedOut", 10.0)
            etype_raw = event.get("m_type", 0)
            stiff_f = float(stiff) if isinstance(stiff, (int, float)) and not isinstance(stiff, bool) and math.isfinite(stiff) else None
            damp_f = float(damp) if isinstance(damp, (int, float)) and not isinstance(damp, bool) and math.isfinite(damp) else None
            speed_in_f = float(speed_in_raw) if isinstance(speed_in_raw, (int, float)) and not isinstance(speed_in_raw, bool) and math.isfinite(speed_in_raw) else 10.0
            speed_out_f = float(speed_out_raw) if isinstance(speed_out_raw, (int, float)) and not isinstance(speed_out_raw, bool) and math.isfinite(speed_out_raw) else 10.0
            if isinstance(etype_raw, str):
                etype_i = 1 if etype_raw.casefold() == "effect" else 0
            elif isinstance(etype_raw, int) and not isinstance(etype_raw, bool):
                etype_i = int(etype_raw)
            else:
                etype_i = 0
            cloth.append(ClothEvent(round(start * duration, 4),
                                    round(length * duration, 4),
                                    enabled, stiff_f, damp_f,
                                    speed_in_f, speed_out_f,
                                    _resource_path(event.get("m_vertexSetName")),
                                    _resource_path(event.get("m_effectName")),
                                    etype_i))
    particles.sort(key=lambda item: (item.time_s, item.path))
    sounds.sort(key=lambda item: (item.time_s, item.name))
    body_groups.sort(key=lambda item: (item.time_s, item.group_name))
    cloth.sort(key=lambda item: item.time_s)
    return ClipEvents(duration, tuple(particles), tuple(sounds),
                      tuple(body_groups), tuple(cloth))


def _event_span_weight(start_s: float, duration_s: float, clip_time_s: float,
                       speed_in: float = 10.0, speed_out: float = 10.0) -> float | None:
    """Return active blend weight [0..1] when inside an event span, or ``None`` outside."""
    if clip_time_s < start_s - 1e-6:
        return None
    if duration_s <= 0.0:
        return 1.0
    end_s = start_s + duration_s
    if clip_time_s > end_s + 1e-6:
        return None
    elapsed = max(0.0, clip_time_s - start_s)
    remaining = max(0.0, end_s - clip_time_s)
    w_in = min(1.0, elapsed * speed_in) if (math.isfinite(speed_in) and speed_in > 0.0) else 1.0
    w_out = min(1.0, remaining * speed_out) if (math.isfinite(speed_out) and speed_out > 0.0) else 1.0
    return max(0.0, min(1.0, min(w_in, w_out)))


def evaluate_clip_events_at_time(
    events: ClipEvents | None,
    clip_time_s: float,
) -> ActiveClipEventState:
    """Evaluate active bodygroup overrides and cloth runtime modifiers at ``clip_time_s``."""
    if events is None or not isinstance(clip_time_s, (int, float)) or not math.isfinite(clip_time_s):
        return ActiveClipEventState(0.0, {}, {})

    t = max(0.0, float(clip_time_s))
    body_groups: dict[str, int] = {}
    body_group_choices: dict[str, str] = {}
    for ev in events.body_groups:
        if t < ev.time_s - 1e-6:
            continue
        if ev.duration_s > 0.0 and t > ev.time_s + ev.duration_s + 1e-6:
            continue
        body_groups[ev.group_name] = int(ev.group_value)
        if ev.choice_name:
            body_group_choices[ev.group_name] = ev.choice_name

    cloth_enabled: bool | None = None
    stiffness_scale = 1.0
    damping_scale = 1.0
    max_blend = 0.0
    effects: list[str] = []
    vertex_sets: list[str] = []

    for ev in events.cloth:
        weight = _event_span_weight(ev.time_s, ev.duration_s, t, ev.speed_in, ev.speed_out)
        if weight is None:
            continue
        if not ev.enabled:
            cloth_enabled = False
        elif cloth_enabled is None:
            cloth_enabled = True
        if ev.stiffness is not None and math.isfinite(ev.stiffness):
            target_s = max(0.0, min(4.0, float(ev.stiffness)))
            stiffness_scale = 1.0 + (target_s - 1.0) * weight
            max_blend = max(max_blend, weight)
        if ev.damping is not None and math.isfinite(ev.damping):
            target_d = max(0.0, min(4.0, float(ev.damping)))
            damping_scale = 1.0 + (target_d - 1.0) * weight
            max_blend = max(max_blend, weight)
        if ev.effect_name and ev.effect_name not in effects:
            effects.append(ev.effect_name)
        if ev.vertex_set_name and ev.vertex_set_name not in vertex_sets:
            vertex_sets.append(ev.vertex_set_name)

    return ActiveClipEventState(
        clip_time_s=t,
        body_groups=body_groups,
        body_group_choices=body_group_choices,
        cloth_enabled=cloth_enabled,
        cloth_stiffness_scale=stiffness_scale,
        cloth_damping_scale=damping_scale,
        cloth_stiffness_blend=max_blend,
        active_cloth_effects=tuple(effects),
        active_cloth_vertex_sets=tuple(vertex_sets),
    )


def read_clip_events(archive, clip_path, decoder=None) -> ClipEvents | None:
    path = str(clip_path or "")
    if not path.endswith(".vnmclip_c"):
        return None
    try:
        payload = archive.read(path)
    except (OSError, ValueError):
        return None
    return parse_clip_events(source2_assets.kv3_block(payload, "DATA", 0, decoder))


def anchor_for(attachment) -> str:
    name = str(attachment or "").casefold()
    if not name:
        return "origin"
    if "muzzle" in name:
        return "muzzle_l" if name.endswith(("_l", "_left", "_l_fx")) else "muzzle"
    if "hand_l" in name or name.endswith("_l_fx"):
        return "hand_l"
    if any(token in name for token in ("weapon", "gun", "sword", "pommel", "book", "hand")):
        return "hand_r"
    if any(token in name for token in ("head", "eye", "mouth")):
        return "head"
    if any(token in name for token in ("chest", "spine", "jetpack", "back", "port")):
        return "chest"
    if any(token in name for token in ("foot", "pelvis", "hip")):
        return "pelvis"
    return "origin"


def strip_times(strip, clip_duration, event_time) -> list[float]:
    if not (math.isfinite(clip_duration) and clip_duration > 0 and math.isfinite(event_time)):
        return []
    start = float(strip["start_s"])
    length = float(strip["duration_s"])
    trim = float(strip.get("trim_in_s", 0.0))
    speed = float(strip.get("speed", 1.0))
    if not (all(math.isfinite(v) for v in (start, length, trim, speed))
            and speed > 0 and length > 0):
        return []
    begin, end = trim, trim + length * speed
    times = []
    if strip.get("loop", True):
        first = math.floor((begin - event_time) / clip_duration)
        k = max(first, 0)
        while len(times) < MAX_EVENTS:
            clip_time = event_time + k * clip_duration
            if clip_time >= end - 1e-9:
                break
            if clip_time >= begin - 1e-9:
                times.append(start + (clip_time - trim) / speed)
            k += 1
    elif begin - 1e-9 <= event_time < min(end, clip_duration + 1e-9):
        times.append(start + (event_time - trim) / speed)
    rounded = [round(t, 4) for t in times if math.isfinite(t)]
    return [r for r in rounded if stage_fx.START_RANGE[0] <= r <= stage_fx.START_RANGE[1]]


def clip_fx_cues(strip, events: ClipEvents, *, limit=stage_fx.MAX_FX_CUES) -> list[dict]:
    """``add_cue`` arguments for every particle event ``strip`` plays, in
    timeline order (at most ``limit``)."""
    speed = float(strip.get("speed", 1.0)) or 1.0
    cues = []
    for event in events.particles:
        length = event.duration_s / speed if event.duration_s > 0 else INSTANT_FX_SECONDS
        length = min(stage_fx.DURATION_RANGE[1], max(stage_fx.DURATION_RANGE[0], length))
        for time_s in strip_times(strip, events.duration_s, event.time_s):
            cues.append({"path": event.path, "start_s": time_s,
                         "duration_s": round(length, 4), "anchor": anchor_for(event.attachment)})
    cues.sort(key=lambda cue: (cue["start_s"], cue["path"]))
    return cues[:max(0, int(limit))]


def clip_label(clip_path) -> str:
    path = PurePosixPath(str(clip_path or ""))
    parts = path.parts
    hero = ""
    if len(parts) >= 3 and parts[0] == "models":
        hero = parts[2]
        for suffix in ("_v2", "_v3", "_v4", "_wip"):
            hero = hero[:-len(suffix)] if hero.endswith(suffix) else hero
    stem = path.name.split(".", 1)[0]
    if not stem:
        return "Clip"
    return stage_fx.display_name(f"{hero}_{stem}" if hero else stem)


def model_source(model) -> str:
    path = str(model or "").replace("\\", "/").casefold()
    return path[:-2] if path.endswith(".vmdl_c") else path


def hero_names(model) -> list[str]:
    path = PurePosixPath(model_source(model))
    names = []
    for raw in (path.parent.name, path.stem):
        name = raw
        for suffix in ("_v2", "_v3", "_v4", "_wip"):
            if name.endswith(suffix):
                name = name[:-len(suffix)]
        if name and name not in names:
            names.append(name)
    return names


_MUZZLE_WORDS = frozenset({"muzzle"})
_SHOOT_WORDS = frozenset({"shoot", "shooting", "gunfire"})
_WEAPON_FX_WORDS = frozenset({"flash", "firing", "fire", "barrel", "flamethrower", "weapon",
                              "shotgun"})
_NOT_MUZZLE_WORDS = frozenset({
    "impact", "impacts", "impact2", "hit", "blood", "splat", "splatter", "gore", "ground",
    "explode", "explosion", "explosions", "detonation", "tracer", "tracers", "trail", "trails",
    "projectile", "proj", "bullet", "bullets", "grenade", "debuff", "buff", "aoe", "warning",
    "shockwave", "reload", "dmg", "tgt", "target", "death", "decal", "world", "shell", "casing"})


@dataclass(frozen=True)
class ClipRootMotion:
    duration_s: float
    transforms: tuple[tuple[float, ...], ...]
    total_delta: tuple[float, ...]
    has_root_motion: bool


def _read_transform8(value) -> tuple[float, ...] | None:
    if not isinstance(value, (list, tuple)) or len(value) != 8:
        return None
    out: list[float] = []
    for item in value:
        if isinstance(item, bool) or not isinstance(item, (int, float)) or not math.isfinite(item):
            return None
        out.append(float(item))
    qx, qy, qz, qw = out[4], out[5], out[6], out[7]
    qlen = math.sqrt(qx * qx + qy * qy + qz * qz + qw * qw)
    if not (0.5 < qlen < 1.5):
        return None
    inv = 1.0 / qlen
    return (out[0], out[1], out[2], out[3], qx * inv, qy * inv, qz * inv, qw * inv)


def _quat_mul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    )


def _quat_rotate(q, v):
    qx, qy, qz, qw = q
    vx, vy, vz = v
    tx = 2.0 * (qy * vz - qz * vy)
    ty = 2.0 * (qz * vx - qx * vz)
    tz = 2.0 * (qx * vy - qy * vx)
    return (
        vx + qw * tx + (qy * tz - qz * ty),
        vy + qw * ty + (qz * tx - qx * tz),
        vz + qw * tz + (qx * ty - qy * tx),
    )


def _transform_concat(a, b):
    qa, qb = a[4:8], b[4:8]
    q = _quat_mul(qa, qb)
    qlen = math.sqrt(sum(c * c for c in q)) or 1.0
    q = tuple(c / qlen for c in q)
    rx, ry, rz = _quat_rotate(qa, (b[0] * a[3], b[1] * a[3], b[2] * a[3]))
    return (a[0] + rx, a[1] + ry, a[2] + rz, a[3] * b[3], q[0], q[1], q[2], q[3])


def _transform_inverse(t):
    inv_s = 1.0 / t[3] if abs(t[3]) > 1e-6 else 1.0
    iq = (-t[4], -t[5], -t[6], t[7])
    rx, ry, rz = _quat_rotate(iq, (-t[0] * inv_s, -t[1] * inv_s, -t[2] * inv_s))
    return (rx, ry, rz, inv_s, iq[0], iq[1], iq[2], iq[3])


def _transform_power(delta, count: int):
    ident = (0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0)
    if count == 0:
        return ident
    base = delta if count > 0 else _transform_inverse(delta)
    n = abs(int(count))
    acc = ident
    cur = base
    while n > 0:
        if n & 1:
            acc = _transform_concat(acc, cur)
        n >>= 1
        if n:
            cur = _transform_concat(cur, cur)
    return acc


def _transform_yaw(t) -> float:
    qx, qy, qz, qw = t[4], t[5], t[6], t[7]
    return math.atan2(2.0 * (qw * qz + qx * qy), 1.0 - 2.0 * (qy * qy + qz * qz))


def parse_clip_root_motion(root) -> ClipRootMotion | None:
    if not isinstance(root, dict):
        return None
    duration = root.get("m_flDuration")
    if isinstance(duration, bool) or not isinstance(duration, (int, float)) \
            or not math.isfinite(duration) or duration <= 0.0:
        return None
    duration = float(duration)
    motion = root.get("m_rootMotion")
    if not isinstance(motion, dict):
        return None
    raw_list = motion.get("m_transforms")
    transforms: list[tuple[float, ...]] = []
    if isinstance(raw_list, list):
        for item in raw_list:
            parsed = _read_transform8(item)
            if parsed is None:
                return None
            transforms.append(parsed)
    ident = (0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0)
    if not transforms:
        transforms.append(ident)
    total_delta = _read_transform8(motion.get("m_totalDelta"))
    if total_delta is None:
        total_delta = _transform_concat(transforms[-1], _transform_inverse(transforms[0]))
    first = transforms[0]
    reach_sq = 0.0
    max_dyaw = 0.0
    yaw0 = _transform_yaw(first)
    for t in transforms:
        dx = t[0] - first[0]
        dy = t[1] - first[1]
        reach_sq = max(reach_sq, dx * dx + dy * dy)
        dyaw = abs((_transform_yaw(t) - yaw0 + math.pi) % (2.0 * math.pi) - math.pi)
        max_dyaw = max(max_dyaw, dyaw)
    avg_spd = motion.get("m_flAverageLinearVelocity", 0.0)
    has_motion = reach_sq > 1.0 or max_dyaw > 0.02 or (
        isinstance(avg_spd, (int, float)) and not isinstance(avg_spd, bool)
        and math.isfinite(avg_spd) and abs(float(avg_spd)) > 1.0
    )
    return ClipRootMotion(duration, tuple(transforms), total_delta, has_motion)


def read_clip_root_motion(archive, clip_path, decoder=None) -> ClipRootMotion | None:
    path = str(clip_path or "")
    if not path.endswith(".vnmclip_c"):
        return None
    try:
        payload = archive.read(path)
    except (OSError, ValueError):
        return None
    return parse_clip_root_motion(source2_assets.kv3_block(payload, "DATA", 0, decoder))


def sample_clip_root_motion(motion: ClipRootMotion, time_s: float, *, loop: bool = True) -> tuple[float, float, float]:
    n = len(motion.transforms)
    if n <= 1 or motion.duration_s <= 0.0 or not math.isfinite(time_s):
        t0 = motion.transforms[0] if motion.transforms else (0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0)
        return (t0[0], t0[1], _transform_yaw(t0))
    if loop:
        local_t = time_s % motion.duration_s
        if local_t < 0.0:
            local_t += motion.duration_s
    else:
        local_t = max(0.0, min(motion.duration_s, time_s))
    pos_f = (local_t / motion.duration_s) * float(n - 1)
    f0 = max(0, min(n - 1, int(math.floor(pos_f))))
    f1 = min(n - 1, f0 + 1)
    alpha = max(0.0, min(1.0, pos_f - f0))
    a = motion.transforms[f0]
    b = motion.transforms[f1]
    dot_q = a[4] * b[4] + a[5] * b[5] + a[6] * b[6] + a[7] * b[7]
    sign = -1.0 if dot_q < 0.0 else 1.0
    q = (
        a[4] + (b[4] * sign - a[4]) * alpha,
        a[5] + (b[5] * sign - a[5]) * alpha,
        a[6] + (b[6] * sign - a[6]) * alpha,
        a[7] + (b[7] * sign - a[7]) * alpha,
    )
    qlen = math.sqrt(sum(c * c for c in q)) or 1.0
    q = tuple(c / qlen for c in q)
    cur = (
        a[0] + (b[0] - a[0]) * alpha,
        a[1] + (b[1] - a[1]) * alpha,
        a[2] + (b[2] - a[2]) * alpha,
        a[3] + (b[3] - a[3]) * alpha,
        q[0], q[1], q[2], q[3],
    )
    if loop:
        laps = int(math.floor(time_s / motion.duration_s))
        if laps != 0:
            laps = max(-1000, min(1000, laps))
            cur = _transform_concat(_transform_power(motion.total_delta, laps), cur)
    return (cur[0], cur[1], _transform_yaw(cur))


def is_muzzle_fx(path) -> bool:
    if not isinstance(path, str) or not path:
        return False
    text = path.replace("\\", "/").strip().lower()
    for suffix in ("_c", ".vpcf"):
        if text.endswith(suffix):
            text = text[:-len(suffix)]
    folder, _, name = text.rpartition("/")
    words = set(filter(None, name.replace("-", "_").split("_")))
    if not words or words & _NOT_MUZZLE_WORDS:
        return False
    if words & (_MUZZLE_WORDS | _SHOOT_WORDS):
        return True
    in_weapon_fx = ("/" + folder + "/").find("/weapon_fx/") >= 0
    return in_weapon_fx and bool(words & _WEAPON_FX_WORDS)


def muzzle_flash_for(model, exists=None) -> str:
    def present(path):
        return exists is None or exists(path + "_c")

    source = model_source(model)
    listed = MUZZLE_FLASHES.get(source)
    if listed and present(listed):
        return listed
    if exists is not None:
        for name in hero_names(source):
            candidate = f"particles/weapon_fx/{name}/{name}_muzzle_flash.vpcf"
            if stage_fx.valid_path(candidate) and present(candidate):
                return candidate
    return GENERIC_MUZZLE_FLASH


__all__ = [
    "ActiveClipEventState", "BodyGroupEvent", "CREATE_TYPES", "ClipEvents", "ClipRootMotion",
    "ClothEvent", "GENERIC_MUZZLE_FLASH", "INSTANT_FX_SECONDS",
    "MUZZLE_FLASHES", "ParticleEvent", "SoundEvent", "anchor_for", "clip_fx_cues",
    "clip_label", "evaluate_clip_events_at_time", "hero_names", "is_muzzle_fx",
    "model_source", "muzzle_flash_for", "parse_clip_events", "parse_clip_root_motion",
    "read_clip_events", "read_clip_root_motion", "sample_clip_root_motion",
    "stageable_particle", "strip_times",
]
