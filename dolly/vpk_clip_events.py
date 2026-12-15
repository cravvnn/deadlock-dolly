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
* ``CNmLegacyEvent``, ``CNmFootEvent``, ``CNmIDEvent``, ``CNmTransitionEvent``
  and ``CNmBodyGroupEvent`` carry no stageable effect.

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

# An instant event (duration 0) stays on the FX track this long, so its burst
# plays out before the reconciler releases it softly.
INSTANT_FX_SECONDS = 1.5
MAX_EVENTS = 256
# The particle event types that create an effect.
CREATE_TYPES = frozenset(("Create", "Create_CFG"))

GENERIC_MUZZLE_FLASH = "particles/weapon_fx/default_muzzle_flash.vpcf"
# model (source path) -> its primary weapon's muzzle flash (heroes.vdata ->
# abilities.vdata m_szMuzzleFlashEffectName). Models several heroes share
# (gen_man) and weapons without a flash are left to the fallbacks.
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
    """One stageable particle event, in clip seconds."""
    time_s: float
    duration_s: float
    path: str
    attachment: str = ""


@dataclass(frozen=True)
class SoundEvent:
    """One tagged sound event (``m_name`` a tag), in clip seconds."""
    time_s: float
    name: str
    attachment: str = ""


@dataclass(frozen=True)
class ClipEvents:
    duration_s: float
    particles: tuple[ParticleEvent, ...] = ()
    sounds: tuple[SoundEvent, ...] = ()


def _fraction(value) -> float | None:
    if isinstance(value, dict):
        value = value.get("m_flValue")
    if isinstance(value, bool) or not isinstance(value, (int, float)) \
            or not math.isfinite(value):
        return None
    return min(1.0, max(0.0, float(value)))


def _resource_path(value) -> str:
    """``resource:"x"`` decodes to its plain string; anything else is empty."""
    return value.strip() if isinstance(value, str) else ""


def stageable_particle(path) -> bool:
    """A stock effect the timeline may stamp: a valid ``particles/...vpcf``
    outside the HUD, UI, preview, debug and indicator effects."""
    if not isinstance(path, str) or not stage_fx.valid_path(path):
        return False
    return vpk_particles.is_stageable(path + "_c")


def parse_clip_events(root) -> ClipEvents | None:
    """The events of one decoded ``.vnmclip_c`` DATA block (``None`` when it
    has no positive ``m_flDuration``). Non-stageable effects are dropped."""
    if not isinstance(root, dict):
        return None
    duration = root.get("m_flDuration")
    if isinstance(duration, bool) or not isinstance(duration, (int, float)) \
            or not math.isfinite(duration) or duration <= 0:
        return None
    duration = float(duration)
    particles, sounds = [], []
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
    particles.sort(key=lambda item: (item.time_s, item.path))
    sounds.sort(key=lambda item: (item.time_s, item.name))
    return ClipEvents(duration, tuple(particles), tuple(sounds))


def read_clip_events(archive, clip_path, decoder=None) -> ClipEvents | None:
    """The events of stock clip ``clip_path`` (``None`` when unreadable)."""
    path = str(clip_path or "")
    if not path.endswith(".vnmclip_c"):
        return None
    try:
        payload = archive.read(path)
    except (OSError, ValueError):
        return None
    return parse_clip_events(source2_assets.kv3_block(payload, "DATA", 0, decoder))


def anchor_for(attachment) -> str:
    """The Stage FX anchor nearest a clip event's attachment point."""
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
    """The timeline seconds clip-local ``event_time`` plays at inside ``strip``
    (``start_s``, ``duration_s``, ``trim_in_s``, ``speed``, ``loop``)."""
    if not (math.isfinite(clip_duration) and clip_duration > 0 and math.isfinite(event_time)):
        return []
    start = float(strip["start_s"])
    length = float(strip["duration_s"])
    trim = float(strip.get("trim_in_s", 0.0))
    speed = float(strip.get("speed", 1.0))
    if not (all(math.isfinite(v) for v in (start, length, trim, speed))
            and speed > 0 and length > 0):
        return []
    begin, end = trim, trim + length * speed  # clip-time span the strip plays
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
    """``Haze Shoot Idle R`` from ``models/heroes_staging/haze/clips/shoot_idle_r.vnmclip_c``."""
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
    """A model path as its source ``.vmdl`` (lowercase, forward slashes)."""
    path = str(model or "").replace("\\", "/").casefold()
    return path[:-2] if path.endswith(".vmdl_c") else path


def hero_names(model) -> list[str]:
    """Folder and file stems of a hero model, without version suffixes."""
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


# Shooting effects that belong on a gun's muzzle (checked against the stock
# VPK's particles/weapon_fx and ability muzzle effects). A word outside
# particles/weapon_fx must say "muzzle" or "shoot"; inside it, a muzzle flash,
# firing / fire / shoot / barrel / flamethrower or a hero's weapon effect.
# Impacts, blood, explosions, tracers (they span two points), trails and
# projectiles never ride the muzzle.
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
    """Decoded root-motion track of one ``.vnmclip_c`` DATA block.

    Each transform in ``transforms`` is ``(x, y, z, scale, qx, qy, qz, qw)``.
    """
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
    """Parse ``m_rootMotion`` from a decoded ``.vnmclip_c`` DATA block."""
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
    """Read ``m_rootMotion`` from stock clip ``clip_path`` (``None`` when unreadable)."""
    path = str(clip_path or "")
    if not path.endswith(".vnmclip_c"):
        return None
    try:
        payload = archive.read(path)
    except (OSError, ValueError):
        return None
    return parse_clip_root_motion(source2_assets.kv3_block(payload, "DATA", 0, decoder))


def sample_clip_root_motion(motion: ClipRootMotion, time_s: float, *, loop: bool = True) -> tuple[float, float, float]:
    """Sample planar ``(x, y, yaw_rad)`` root motion at clip time ``time_s`` (mirrors C++ ``vnmclip::root_motion``)."""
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
    """A shooting / muzzle-flash effect (``.vpcf`` or ``.vpcf_c``) that should
    attach to a character's gun muzzle; never ground impacts, blood or world
    explosions."""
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
    """The stock muzzle flash of the gun ``model`` holds. ``exists(path)``
    (a compiled-path check against the archive) filters every candidate;
    without it the table is trusted."""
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
    "CREATE_TYPES", "ClipEvents", "ClipRootMotion", "GENERIC_MUZZLE_FLASH", "INSTANT_FX_SECONDS",
    "MUZZLE_FLASHES", "ParticleEvent", "SoundEvent", "anchor_for", "clip_fx_cues",
    "clip_label", "hero_names", "is_muzzle_fx", "model_source", "muzzle_flash_for",
    "parse_clip_events", "parse_clip_root_motion",
    "read_clip_events", "read_clip_root_motion", "sample_clip_root_motion",
    "stageable_particle", "strip_times",
]
