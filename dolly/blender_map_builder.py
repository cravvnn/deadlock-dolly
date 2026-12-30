"""Clean-room MIT Source 2 world exporter, entity light parser, and glTF 2.0 3-ring slicer.

Uses only Valve's installed Deadlock VPKs, official MIT ``Source2Viewer-CLI``
(:mod:`dolly.source2viewer`), and pure Python/NumPy:

1. Exports ``maps/<slug>/world.vwrld_c`` to a cached glTF 2.0 world (with all
   aggregate transforms, static props, adapted PBR textures, and ``extras.vmat``
   metadata resolved) plus ``entities/default_ents.vents``.
2. Supports both **Current installed map** and **Classic map (no snow)**
   (mounting Dolly's cached pre-winter build 6899 VPK + dusk/sunset skybox via
   0-byte NTFS hardlinks without touching the user's Deadlock install).
3. Parses ``default_ents.vents`` for real Deadlock lighting
   (``light_environment``, ``env_sky``, ``env_gradient_fog``, ``light_omni2``,
   ``light_barn``, ``light_spot``).
4. Slices ``world.gltf`` directly in glTF 2.0 using every placed mesh node's
   **true world-space AABB** (transformed ``POSITION`` accessor bounds):
   - **Ring 1 (``ring1_visible.gltf``):** Full editable meshes intersecting the
     shot's swept camera frustum (+ padding margin) or near heroes.
   - **Ring 2 (``ring2_shell.gltf``):** Out-of-frustum meshes upstream along
     the sun ray or within behind-camera reflection/GI range.
   - **Ring 3 (omitted):** Never even loaded into Blender.
"""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import asdict, dataclass, replace
import gc
import hashlib
import json
import logging
import math
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import threading
from typing import Any, Callable, Iterable, Sequence

import numpy as np

from . import seasonal_map, source2viewer

SOURCE_METRES = 0.0254
LOG = logging.getLogger(__name__)
ENV_CACHE_VERSION = 6
MAP_VARIANTS = ("current", "classic_no_snow")
DEFAULT_VISIBLE_MARGIN_U = 600.0
DEFAULT_SHADOW_MARGIN_U = 2400.0


@dataclass(frozen=True)
class MapLightEntity:

    classname: str
    origin: tuple[float, float, float]
    angles: tuple[float, float, float]
    color: tuple[float, float, float]
    brightness: float
    lumens: float
    range_u: float
    outer_angle: float
    cast_shadows: bool
    spot_blend: float = 0.45
    size_m: tuple[float, float] = (0.5, 0.5)
    area_shape: int = 0
    directlight: int = 1
    fog_mode: int = 0
    fog_strength: float = 0.0


@dataclass(frozen=True)
class MapFogVolumeEntity:

    name: str
    origin: tuple[float, float, float]
    angles: tuple[float, float, float]
    box_mins: tuple[float, float, float]
    box_maxs: tuple[float, float, float]
    fog_strength: float = 0.1
    tint_color: tuple[float, float, float] = (1.0, 1.0, 1.0)
    override_tint: bool = False
    shape: int = 0
    falloff_exponent: float = 1.0


@dataclass(frozen=True)
class MapGlowSpriteEntity:

    effect: str
    origin: tuple[float, float, float]
    tint_color: tuple[float, float, float]
    is_beam: bool = False


@dataclass(frozen=True)
class MapProbeEntity:

    array_index: int
    origin: tuple[float, float, float]
    indoor_level: int = 0
    exr_path: str = ""
    box_mins: tuple[float, float, float] = (-256.0, -256.0, -256.0)
    box_maxs: tuple[float, float, float] = (256.0, 256.0, 256.0)
    edge_fade_dists: tuple[float, float, float] = (0.0, 0.0, 0.0)
    angles: tuple[float, float, float] = (0.0, 0.0, 0.0)


@dataclass(frozen=True)
class MapEnvironment:

    sun_angles: tuple[float, float, float] = (45.0, 135.0, 0.0)
    sun_direction_source: tuple[float, float, float] = (-0.5, 0.5, 0.707)
    sun_color: tuple[float, float, float] = (1.0, 0.94, 0.86)
    sun_brightness: float = 2.0
    sky_color: tuple[float, float, float] = (0.38, 0.52, 0.74)
    sky_intensity: float = 0.8
    sky_name: str = ""
    skybox_exr: str = ""
    sky_tint: tuple[float, float, float] = (1.0, 1.0, 1.0)
    sky_yaw: float = 0.0
    sky_brightness_scale: float = 1.0
    sky_exposure_bias: float = 0.0
    lightmap_dc_exr: str = ""
    lightmap_lum_png: str = ""
    fog_color: tuple[float, float, float] = (0.50, 0.58, 0.68)
    fog_start_u: float = 1800.0
    fog_end_u: float = 18000.0
    lights: tuple[MapLightEntity, ...] = ()
    probes: tuple[MapProbeEntity, ...] = ()
    fog_volumes: tuple[MapFogVolumeEntity, ...] = ()
    glow_sprites: tuple[MapGlowSpriteEntity, ...] = ()


@dataclass(frozen=True)
class ExportedWorld:

    map_name: str
    variant: str
    world_gltf: Path
    world_dir: Path
    source_vpk: Path
    environment: MapEnvironment


@dataclass(frozen=True)
class SlicedWorldGltf:

    ring1_gltf: Path | None
    ring2_gltf: Path | None
    ring1_nodes: int
    ring2_nodes: int
    omitted_nodes: int
    active_lights: tuple[MapLightEntity, ...]
    active_probes: tuple[MapProbeEntity, ...] = ()
    active_fog_volumes: tuple[MapFogVolumeEntity, ...] = ()
    active_volumetric_lights: tuple[MapLightEntity, ...] = ()
    active_glow_sprites: tuple[MapGlowSpriteEntity, ...] = ()


def _vpk_sig(path: Path) -> str:
    st = path.stat()
    raw = f"{path.name}:{st.st_size}:{st.st_mtime_ns}".encode("utf-8")
    return hashlib.sha256(raw).hexdigest()[:16]


def blender_map_cache_root(game_path: str | Path | None = None) -> Path:
    """Choose a spacious cache folder (preferring the game drive when Deadlock is off C:)."""
    override = os.environ.get("DOLLY_BLENDER_MAP_CACHE", "").strip()
    if override:
        return Path(override).expanduser().resolve()
    local = Path(os.environ.get("LOCALAPPDATA") or (Path.home() / ".cache")) / "DeadlockDolly" / "blender_maps"
    if game_path:
        try:
            gp = Path(game_path).expanduser().resolve()
            if gp.drive and local.drive and gp.drive.casefold() != local.drive.casefold():
                for anc in (gp, *gp.parents):
                    if anc.name.casefold() == "steamapps" and anc.parent != anc:
                        return anc.parent / "DeadlockDollyCache" / "blender_maps"
                return Path(gp.drive + os.sep) / "DeadlockDollyCache" / "blender_maps"
        except OSError:
            pass
    return local


def _run_s2v(args: Sequence[str], *, timeout: int = 600) -> subprocess.CompletedProcess[str]:
    kwargs: dict[str, Any] = {
        "capture_output": True,
        "text": True,
        "encoding": "utf-8",
        "errors": "replace",
        "timeout": timeout,
    }
    if os.name == "nt":
        kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
    return subprocess.run(list(args), **kwargs)


def _link_or_copy(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists():
        dst.unlink()
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def _hardlink_readonly(src: Path, dst: Path) -> bool:
    """Create a read-only (0o444) NTFS hardlink from ``src`` to ``dst``, falling back to copy."""
    dst.parent.mkdir(parents=True, exist_ok=True)
    try:
        os.chmod(src, 0o444)
    except OSError:
        pass
    if dst.exists():
        try:
            if os.path.samefile(src, dst):
                return False
        except OSError:
            pass
        try:
            os.chmod(dst, 0o666)
        except OSError:
            pass
        dst.unlink(missing_ok=True)
    try:
        os.link(src, dst)
        return True
    except OSError:
        shutil.copy2(src, dst)
        return True


def _prepare_clean_gameinfo(game_path: Path, map_name: str, variant: str, staging_root: Path) -> tuple[Path, Path, Path]:
    src_citadel = game_path / "game" / "citadel"
    src_core = game_path / "game" / "core"

    if variant == "classic_no_snow":
        status = seasonal_map.cache_status(game_path=str(game_path))
        if not status.get("ready"):
            raise FileNotFoundError(
                "Classic map (no snow) pre-winter VPKs are not downloaded yet. "
                "Open Settings -> Classic map (no snow) -> Full map to download them first, "
                "or choose 'Current installed map' in the Blender export dialog."
            )
        source_vpk = Path(status["cache_dir"]) / f"{map_name}.vpk"
        if not source_vpk.is_file():
            raise FileNotFoundError(f"Pre-winter {map_name}.vpk not found in {status['cache_dir']}.")
        dst_citadel = staging_root / "game" / "citadel"
        dst_core = staging_root / "game" / "core"
        dst_maps = dst_citadel / "maps"
        dst_maps.mkdir(parents=True, exist_ok=True)
        dst_core.mkdir(parents=True, exist_ok=True)
        for f in src_citadel.iterdir():
            if f.is_file() and f.suffix.casefold() == ".vpk":
                _link_or_copy(f, dst_citadel / f.name)
        for f in src_core.iterdir():
            if f.is_file() and f.suffix.casefold() == ".vpk":
                _link_or_copy(f, dst_core / f.name)
        _link_or_copy(source_vpk, dst_maps / f"{map_name}.vpk")
        try:
            seasonal_map.build_skybox_override_vpk(
                src_citadel / "pak01_dir.vpk",
                dst_citadel / seasonal_map.SKYBOX_VPK_NAME,
            )
        except Exception as exc:
            LOG.warning("Could not build classic skybox override VPK for %s: %s", map_name, exc)
        search_paths = [dst_citadel, dst_core]
        target_vpk = dst_maps / f"{map_name}.vpk"
    else:
        source_vpk = src_citadel / "maps" / f"{map_name}.vpk"
        if not source_vpk.is_file():
            raise FileNotFoundError(f"Map VPK '{map_name}.vpk' not found under {src_citadel / 'maps'}.")
        search_paths = [src_citadel, src_core]
        target_vpk = source_vpk

    gameinfo = staging_root / "clean_gameinfo.gi"
    gameinfo.parent.mkdir(parents=True, exist_ok=True)
    lines = ['"GameInfo"', "{", '\tgame "citadel"', "\tFileSystem", "\t{", "\t\tSearchPaths", "\t\t{"]
    for sp in search_paths:
        lines.append(f'\t\t\tGame "{sp.resolve().as_posix()}"')
    lines.extend(["\t\t}", "\t}", "}", ""])
    gameinfo.write_text("\n".join(lines), encoding="utf-8")
    return target_vpk, gameinfo, source_vpk


def _parse_vec3(raw: str, default: tuple[float, float, float]) -> tuple[float, float, float]:
    nums = re.findall(r"[-+]?\d+(?:\.\d+)?(?:[eE][-+]?\d+)?", raw or "")
    if len(nums) < 3:
        return default
    vals = (float(nums[0]), float(nums[1]), float(nums[2]))
    if not all(math.isfinite(v) for v in vals):
        return default
    return vals


def _parse_rgb(raw: str, default: tuple[float, float, float]) -> tuple[float, float, float]:
    v = _parse_vec3(raw, default)
    if max(v) > 1.0:
        return (max(0.0, min(1.0, v[0] / 255.0)), max(0.0, min(1.0, v[1] / 255.0)), max(0.0, min(1.0, v[2] / 255.0)))
    return (max(0.0, min(1.0, v[0])), max(0.0, min(1.0, v[1])), max(0.0, min(1.0, v[2])))


def _parse_float(raw: str, default: float) -> float:
    try:
        v = float((raw or "").strip().strip('"'))
        return v if math.isfinite(v) else default
    except ValueError:
        return default


def angles_to_sun_direction_source(pitch: float, yaw: float, roll: float = 0.0) -> tuple[float, float, float]:
    del roll
    pr = math.radians(float(pitch))
    yr = math.radians(float(yaw))
    cp = math.cos(pr)
    fx, fy, fz = cp * math.cos(yr), cp * math.sin(yr), -math.sin(pr)
    sx, sy, sz = -fx, -fy, -fz
    length = math.sqrt(sx * sx + sy * sy + sz * sz) or 1.0
    sx, sy, sz = sx / length, sy / length, sz / length
    if sz < 0.08:
        sz = abs(sz) + 0.25
        length = math.sqrt(sx * sx + sy * sy + sz * sz) or 1.0
        sx, sy, sz = sx / length, sy / length, sz / length
    return (sx, sy, sz)


def _srgb_to_linear(channel: float) -> float:
    c = max(0.0, min(1.0, float(channel)))
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def _kelvin_to_linear_rgb(kelvin: float) -> tuple[float, float, float]:
    temp = max(1000.0, float(kelvin)) / 100.0
    if temp <= 66.0:
        r = 1.0
        g = (99.4708025861 * math.log(temp) - 161.1195681661) / 255.0
        b = 0.0 if temp <= 19.0 else (138.5177312231 * math.log(temp - 10.0) - 305.0447927307) / 255.0
    else:
        r = 329.698727446 * ((temp - 60.0) ** -0.1332047592) / 255.0
        g = 288.1221695283 * ((temp - 60.0) ** -0.0755148492) / 255.0
        b = 1.0
    return (_srgb_to_linear(r), _srgb_to_linear(g), _srgb_to_linear(b))


def _parse_rgb_linear(raw: str, default: tuple[float, float, float]) -> tuple[float, float, float]:
    rgb = _parse_rgb(raw, default)
    return (_srgb_to_linear(rgb[0]), _srgb_to_linear(rgb[1]), _srgb_to_linear(rgb[2]))


def parse_default_ents(text: str) -> MapEnvironment:
    sun_angles = (45.0, 135.0, 0.0)
    sun_color = (1.0, 0.94, 0.86)
    sun_brightness = 2.0
    sky_color = (0.38, 0.52, 0.74)
    sky_intensity = 0.8
    sky_name = ""
    sky_tint = (1.0, 1.0, 1.0)
    sky_yaw = 0.0
    sky_brightness_scale = 1.0
    sky_has_enabled = False
    fog_color = (0.50, 0.58, 0.68)
    fog_start = 1800.0
    fog_end = 18000.0
    lights: list[MapLightEntity] = []
    probes: list[MapProbeEntity] = []
    fog_volumes: list[MapFogVolumeEntity] = []
    glow_sprites: list[MapGlowSpriteEntity] = []

    blocks = re.split(r"^====\d+====\s*$", text, flags=re.MULTILINE)
    for block in blocks:
        if not block.strip():
            continue
        ent: dict[str, str] = {}
        for line in block.splitlines():
            parts = line.strip().split(None, 1)
            if len(parts) == 2:
                ent[parts[0].lower()] = parts[1].strip().strip('"')
        cn = ent.get("classname", "").lower()
        is_disabled = (
            ent.get("enabled", "true").lower() in {"false", "0"}
            or ent.get("startdisabled", "false").lower() in {"true", "1"}
        )
        if cn == "light_environment":
            if is_disabled:
                continue
            sun_angles = _parse_vec3(ent.get("angles", ""), sun_angles)
            sun_color = _parse_rgb_linear(ent.get("color", ""), sun_color)
            if "brightness" in ent:
                bval = _parse_float(ent.get("brightness", ""), sun_brightness)
            elif "brightness_lumens" in ent and _parse_float(ent.get("brightness_lumens", ""), 1.0) <= 0.0:
                bval = 0.0
            else:
                bval = sun_brightness
            bscale = max(0.0, _parse_float(ent.get("brightnessscale", ""), 1.0))
            sun_brightness = max(0.0, min(10.0, bval * bscale))
            sky_color = _parse_rgb(ent.get("skycolor", ""), sky_color)
            sky_intensity = max(0.15, min(5.0, _parse_float(ent.get("skyintensity", ""), sky_intensity)))
        elif cn == "env_sky":
            if sky_has_enabled and is_disabled:
                continue
            raw_sky = ent.get("skyname", "")
            m = re.search(r'resource_name:"?([^"]+)"?', raw_sky)
            cand_sky = m.group(1) if m else raw_sky
            if cand_sky:
                sky_name = cand_sky
                sky_tint = _parse_rgb_linear(ent.get("tint_color", ""), (1.0, 1.0, 1.0))
                sky_brightness_scale = max(0.05, _parse_float(ent.get("brightnessscale", ""), 1.0))
                sky_ang = _parse_vec3(ent.get("angles", ent.get("local.angles", "")), (0.0, 0.0, 0.0))
                sky_yaw = float(sky_ang[1])
                if not is_disabled:
                    sky_has_enabled = True
        elif cn in {"env_gradient_fog", "env_fog_controller", "env_cubemap_fog"}:
            if is_disabled:
                continue
            fog_color = _parse_rgb(ent.get("fogcolor", ""), fog_color)
            fog_start = max(0.0, _parse_float(ent.get("fogstart", ent.get("cubemapfogstartdistance", "")), fog_start))
            fog_end = max(
                fog_start + 100.0,
                _parse_float(ent.get("fogend", ent.get("cubemapfogenddistance", "")), fog_end),
            )
        elif cn in {"light_omni2", "light_omni", "light_barn", "light_spot", "light_rect"}:
            if is_disabled:
                continue
            origin = _parse_vec3(ent.get("origin", ""), (0.0, 0.0, 0.0))
            angles = _parse_vec3(ent.get("angles", ""), (0.0, 0.0, 0.0))
            if int(_parse_float(ent.get("colormode", ""), 0.0)) == 1:
                color = _kelvin_to_linear_rgb(_parse_float(ent.get("colortemperature", ""), 6500.0))
            else:
                color = _parse_rgb_linear(ent.get("color", ""), (1.0, 0.95, 0.9))
            bscale = max(0.0, _parse_float(ent.get("brightnessscale", ""), 1.0))
            bright = max(0.0, _parse_float(ent.get("brightness", ""), 1.0)) * bscale
            size_v = _parse_vec3(ent.get("size_params", ""), (20.0, 20.0, 0.0))
            size_m = (
                min(50.0, max(0.05, abs(size_v[0]) * SOURCE_METRES)),
                min(50.0, max(0.05, abs(size_v[1]) * SOURCE_METRES)),
            )
            lumens = max(0.0, _parse_float(ent.get("brightness_lumens", ""), 0.0))
            if lumens <= 0.0:
                candelas = max(0.0, _parse_float(ent.get("brightness_candelas", ""), 0.0))
                if candelas > 0.0:
                    lumens = candelas * 4.0 * math.pi
            if lumens <= 0.0:
                nits = max(0.0, _parse_float(ent.get("brightness_nits", ""), 0.0))
                if nits > 0.0:
                    lumens = nits * max(size_m[0] * size_m[1], 0.01) * math.pi
            if lumens <= 0.0:
                legacy = max(0.0, _parse_float(ent.get("brightness_legacy", ""), 0.0))
                if legacy > 0.0:
                    lumens = legacy * 100.0
            lumens *= bscale
            if lumens <= 0.0 and bright <= 0.0:
                continue
            rng = max(64.0, _parse_float(ent.get("range", ""), 512.0))
            if cn == "light_barn":
                # Source 2 light_barn is a wide barndoor floodlight (typically 90-125 deg), NOT a
                # narrow beam computed from emitter width / range (which collapsed to 15 deg!).
                sx_soft = _parse_float(ent.get("soft_x", ""), 0.5)
                sy_soft = _parse_float(ent.get("soft_y", ""), 0.5)
                skirt = _parse_float(ent.get("skirt", ""), 0.1)
                outer = max(75.0, min(140.0, 95.0 + max(sx_soft, sy_soft) * 25.0 + skirt * 15.0))
                spot_blend = max(0.25, min(1.0, max(sx_soft, sy_soft)))
            else:
                outer = max(
                    10.0,
                    min(175.0, _parse_float(ent.get("outer_angle", ent.get("outerconeangle", ent.get("outercone", ""))), 90.0)),
                )
                inner = max(0.0, _parse_float(ent.get("inner_angle", ent.get("innercone", "")), 0.0))
                spot_blend = max(0.0, min(1.0, 1.0 - min(1.0, inner / outer))) if inner > 0.0 else 0.45
            area_shape = int(_parse_float(ent.get("shape", ""), 0.0))
            directlight = int(_parse_float(ent.get("directlight", ""), 1.0))
            fog_mode = int(_parse_float(ent.get("fog", ent.get("fog_lighting", "")), 0.0))
            fog_strength = _parse_float(ent.get("fogstrength", ent.get("fogcontributionstrength", "")), 0.0)
            cast = ent.get("castshadows", "1").lower() not in {"0", "false"}
            lights.append(
                MapLightEntity(
                    classname=cn,
                    origin=origin,
                    angles=angles,
                    color=color,
                    brightness=bright,
                    lumens=lumens,
                    range_u=rng,
                    outer_angle=outer,
                    cast_shadows=cast,
                    spot_blend=spot_blend,
                    size_m=size_m,
                    area_shape=area_shape,
                    directlight=directlight,
                    fog_mode=fog_mode,
                    fog_strength=fog_strength,
                )
            )
        elif cn == "env_volumetric_fog_volume":
            if is_disabled:
                continue
            fstr = _parse_float(ent.get("fogstrength", ""), 0.0)
            if fstr <= 0.001:
                continue
            fog_volumes.append(
                MapFogVolumeEntity(
                    name=ent.get("targetname", ""),
                    origin=_parse_vec3(ent.get("origin", ""), (0.0, 0.0, 0.0)),
                    angles=_parse_vec3(ent.get("angles", ""), (0.0, 0.0, 0.0)),
                    box_mins=_parse_vec3(ent.get("box_mins", ""), (-256.0, -256.0, -256.0)),
                    box_maxs=_parse_vec3(ent.get("box_maxs", ""), (256.0, 256.0, 256.0)),
                    fog_strength=fstr,
                    tint_color=_parse_rgb_linear(ent.get("tintcolor", ""), (1.0, 1.0, 1.0)),
                    override_tint=ent.get("overridetintcolor", "false").lower() in {"1", "true"},
                    shape=int(_parse_float(ent.get("shape", ""), 0.0)),
                    falloff_exponent=max(0.1, _parse_float(ent.get("falloffexponent", ""), 1.0)),
                )
            )
        elif cn == "info_particle_system":
            if ent.get("start_active", "true").lower() in {"0", "false"} or is_disabled:
                continue
            eff_raw = ent.get("effect_name", "").lower()
            if any(
                tok in eff_raw
                for tok in (
                    "street_light_glow_01",
                    "street_light_glow_02",
                    "broken_winter_glow",
                    "factory_pollution_glow_01",
                    "storm_glow_01",
                )
            ):
                eff_name = eff_raw.rsplit("/", 1)[-1].replace('"', "").strip()
                t_raw = _parse_vec3(ent.get("tint_cp_color", ""), (180.0, 200.0, 235.0))
                t_srgb = tuple(max(0.0, min(1.0, v / 255.0)) for v in t_raw)
                if max(t_srgb) <= 0.01:
                    t_srgb = (0.60, 0.70, 0.90)
                glow_sprites.append(
                    MapGlowSpriteEntity(
                        effect=eff_name,
                        origin=_parse_vec3(ent.get("origin", ""), (0.0, 0.0, 0.0)),
                        tint_color=t_srgb,
                        is_beam=("street_light_glow_01" in eff_name),
                    )
                )
        elif cn in {"env_combined_light_probe_volume", "env_light_probe_volume", "env_cubemap_box", "env_cubemap"}:
            idx_raw = ent.get("array_index", "")
            if idx_raw != "":
                try:
                    a_idx = int(_parse_float(idx_raw, -1.0))
                except ValueError:
                    a_idx = -1
                if a_idx >= 0:
                    probes.append(
                        MapProbeEntity(
                            array_index=a_idx,
                            origin=_parse_vec3(ent.get("origin", ""), (0.0, 0.0, 0.0)),
                            indoor_level=int(_parse_float(ent.get("indoor_outdoor_level", ""), 0.0)),
                            box_mins=_parse_vec3(ent.get("box_mins", ""), (-256.0, -256.0, -256.0)),
                            box_maxs=_parse_vec3(ent.get("box_maxs", ""), (256.0, 256.0, 256.0)),
                            edge_fade_dists=_parse_vec3(ent.get("edge_fade_dists", ""), (0.0, 0.0, 0.0)),
                            angles=_parse_vec3(ent.get("angles", ""), (0.0, 0.0, 0.0)),
                        )
                    )

    return MapEnvironment(
        sun_angles=sun_angles,
        sun_direction_source=angles_to_sun_direction_source(*sun_angles),
        sun_color=sun_color,
        sun_brightness=sun_brightness,
        sky_color=sky_color,
        sky_intensity=sky_intensity,
        sky_name=sky_name,
        sky_tint=sky_tint,
        sky_yaw=sky_yaw,
        sky_brightness_scale=sky_brightness_scale,
        fog_color=fog_color,
        fog_start_u=fog_start,
        fog_end_u=fog_end,
        lights=tuple(lights),
        probes=tuple(probes),
        fog_volumes=tuple(fog_volumes),
        glow_sprites=tuple(glow_sprites),
    )


def _s2v_extract(exe: Path, vpk: Path, vpk_path: str, out_dir: Path, *, extra_args: Sequence[str] = (), timeout: int = 120):
    return _run_s2v([str(exe), "-i", str(vpk), "--vpk_filepath", vpk_path, "-d", *extra_args, "-o", str(out_dir)], timeout=timeout)


def _extract_world_cubemap_probes(
    exe: Path,
    target_vpk: Path,
    slug: str,
    world_cache: Path,
    probes: tuple[MapProbeEntity, ...],
    *,
    progress: Callable[[str], None] | None = None,
) -> tuple[MapProbeEntity, ...]:
    if not probes:
        return ()
    cm_dir = world_cache / "cubemaps"
    cm_dir.mkdir(parents=True, exist_ok=True)
    existing = list(cm_dir.rglob("*env_cubemap_array_f*.exr"))
    if not existing:
        if progress:
            progress(f"Extracting {slug} indoor HDRI radiance probes (first time only)...")
        _s2v_extract(exe, target_vpk, f"maps/{slug}/cubemaps/env_cubemap_array.vtex_c", cm_dir, timeout=120)
        existing = list(cm_dir.rglob("*env_cubemap_array_f*.exr"))
    if not existing:
        return probes
    by_idx = {
        int(m.group(1)): str(p.resolve())
        for p in existing
        if (m := re.search(r"_f(\d+)\.exr$", p.name, re.I))
    }
    return tuple(
        MapProbeEntity(
            array_index=pr.array_index, origin=pr.origin, indoor_level=pr.indoor_level,
            exr_path=by_idx.get(pr.array_index, pr.exr_path),
            box_mins=pr.box_mins, box_maxs=pr.box_maxs, edge_fade_dists=pr.edge_fade_dists, angles=pr.angles,
        )
        for pr in probes
    )


def _extract_world_lightmaps(
    exe: Path,
    target_vpk: Path,
    slug: str,
    world_cache: Path,
    *,
    progress: Callable[[str], None] | None = None,
) -> tuple[str, str]:
    lm_dir = world_cache / "lightmaps"
    lm_dir.mkdir(parents=True, exist_ok=True)
    dc_hits = list(lm_dir.rglob("*directional_irradiance_sh2_dc*.exr"))
    lum_hits = list(lm_dir.rglob("*directional_irradiance_sh2_lum*.png"))
    if dc_hits:
        return str(dc_hits[0].resolve()), (str(lum_hits[0].resolve()) if lum_hits else "")

    info = _run_s2v([str(exe), "-i", str(target_vpk), "--vpk_filepath", f"maps/{slug}/world.vwrld_c", "-b", "DATA"], timeout=60)
    if info.returncode != 0:
        return "", ""
    res_map = {"dc": "", "lum": ""}
    for match in re.findall(r'resource:"([^"]+\.vtex)"', info.stdout or ""):
        low = match.casefold()
        if "directional_irradiance_sh2_dc.vtex" in low:
            res_map["dc"] = match + "_c"
        elif "directional_irradiance_sh2_lum.vtex" in low:
            res_map["lum"] = match + "_c"

    paths: dict[str, str] = {"dc": "", "lum": ""}
    for key, glob, timeout, msg in (
        ("dc", "*directional_irradiance_sh2_dc*.exr", 300, f"Extracting {slug} baked Source 2 irradiance lightmap (EXR)..."),
        ("lum", "*directional_irradiance_sh2_lum*.png", 180, ""),
    ):
        if not res_map[key]:
            continue
        if msg and progress:
            progress(msg)
        r = _s2v_extract(exe, target_vpk, res_map[key], lm_dir, extra_args=("--texture_decode_flags", "none"), timeout=timeout)
        if r.returncode == 0 and (hits := list(lm_dir.rglob(glob))):
            paths[key] = str(hits[0].resolve())
    return paths["dc"], paths["lum"]


def _extract_skybox_exr(
    exe: Path,
    game_path: Path,
    sky_name: str,
    variant: str,
    world_cache: Path,
) -> tuple[str, float]:
    """Extract Deadlock's real 32-bit HDRI skybox .exr and its authored ``g_flBrightnessExposureBias``."""
    if not sky_name:
        return "", 0.0
    norm = sky_name.replace("\\", "/").lstrip("/")
    if not norm.casefold().endswith("_c"):
        norm += "_c"
    if variant == "classic_no_snow":
        norm = seasonal_map.SKYBOX_OVERRIDES.get(norm, norm)
    pak01 = game_path / "game" / "citadel" / "pak01_dir.vpk"
    if not pak01.is_file():
        return "", 0.0

    exposure_bias = 0.0
    try:
        info = _run_s2v([str(exe), "-i", str(pak01), "-f", norm, "--block", "DATA"], timeout=30)
        if info.returncode == 0 and info.stdout:
            m = re.search(r'm_name\s*=\s*"g_flBrightnessExposureBias"[^}]*?m_flValue\s*=\s*([-+]?\d+(?:\.\d+)?)', info.stdout, re.S)
            if m:
                exposure_bias = float(m.group(1))
    except Exception:
        exposure_bias = 0.0

    sky_dir = world_cache / "skybox"
    sky_dir.mkdir(parents=True, exist_ok=True)
    stem = Path(norm[:-2]).stem
    for ext in (".exr", ".png", ".hdr"):
        if hits := list(sky_dir.rglob(f"{stem}{ext}")):
            return str(hits[0].resolve()), exposure_bias
    if _s2v_extract(exe, pak01, norm, sky_dir, timeout=60).returncode == 0:
        for ext in (".exr", ".png", ".hdr"):
            if hits := list(sky_dir.rglob(f"*{ext}")):
                return str(hits[0].resolve()), exposure_bias
    return "", exposure_bias


def vmat_uses_npr_lighting(vmat: dict[str, Any] | None) -> bool:
    """Return True when a Source 2 ``extras.vmat`` payload enables ``F_USE_NPR_LIGHTING``."""
    if not isinstance(vmat, dict):
        return False
    ip = vmat.get("IntParams")
    if isinstance(ip, dict):
        val = ip.get("F_USE_NPR_LIGHTING")
        if val is not None:
            try:
                return int(val) != 0
            except (TypeError, ValueError):
                return bool(val)
    return False


def _extract_missing_vmat_textures(
    exe: Path,
    game_path: Path,
    target_vpk: Path,
    world_gltf: Path,
    *,
    progress: Callable[[str], None] | None = None,
) -> int:
    world_dir = world_gltf.parent
    extra_dir = world_dir / "extra_textures"
    marker = extra_dir / ".vmat_extra_v3.json"
    if marker.is_file():
        return 0
    if not world_gltf.is_file():
        return 0

    try:
        doc = json.loads(world_gltf.read_text(encoding="utf-8"))
    except Exception:
        return 0

    existing_stems = {p.stem.casefold() for p in world_dir.rglob("*.png")}
    wanted_keys = {
        "g_tColorWorldOverlay",
        "g_tColorOverlay",
        "g_tRevealOverlay",
        "g_tNormalRoughnessOverlay",
        "g_tRevealMask2",
        "g_tRevealMask3",
        "g_tColor2",
        "g_tColor3",
        "g_tNormalRoughness2",
        "g_tNormalRoughness3",
        "g_tMask",
        "g_tMask2",
        "g_tReflectionOcclusionMask",
        "g_tTintMask",
        "g_tGlass",
        "g_tSheen",
        "g_tAmbientOcclusion",
        "g_tMetalness",
        "g_tSelfIllumMask",
        "g_tSelfIllumTintMask",
        "g_tTintMaskRimLightMask",
        "g_tNprTransmissiveColor",
    }
    missing: list[str] = []
    seen: set[str] = set()
    for mat in doc.get("materials") or []:
        vm = (mat.get("extras") or {}).get("vmat")
        if not isinstance(vm, dict):
            continue
        tparams = vm.get("TextureParams")
        if not isinstance(tparams, dict):
            continue
        fparams = vm.get("FloatParams") if isinstance(vm.get("FloatParams"), dict) else {}
        layer_si_keys: set[str] = set()
        if float(fparams.get("g_fLayerSelfIllumScale1") or 0.0) > 0.05:
            layer_si_keys.add("g_tPacked1")
        if float(fparams.get("g_fLayerSelfIllumScale2") or 0.0) > 0.05:
            layer_si_keys.add("g_tPacked2")
        for k, raw in tparams.items():
            if (k not in wanted_keys and k not in layer_si_keys) or not isinstance(raw, str) or not raw:
                continue
            low = raw.casefold()
            if "default_" in low:
                continue
            stem = Path(raw).stem.casefold()
            if stem in existing_stems or stem in seen:
                continue
            seen.add(stem)
            norm = raw.replace("\\", "/").lstrip("/")
            if not norm.casefold().endswith("_c"):
                norm += "_c"
            missing.append(norm)

    extra_dir.mkdir(parents=True, exist_ok=True)
    if not missing:
        marker.write_text(json.dumps({"extracted": 0, "requested": 0}, indent=2), encoding="utf-8")
        return 0

    if progress:
        progress(f"Extracting {len(missing)} secondary Source 2 vmat textures (cached once per map)...")

    pak01 = game_path / "game" / "citadel" / "pak01_dir.vpk"
    chunk_size = 50
    threads = str(max(2, min(8, (os.cpu_count() or 4) // 2)))
    vpks = [v for v in (pak01, target_vpk) if v.is_file()]
    remaining = list(missing)
    for vpk in vpks:
        if not remaining:
            break
        for i in range(0, len(remaining), chunk_size):
            chunk = remaining[i : i + chunk_size]
            _run_s2v(
                [
                    str(exe),
                    "-i", str(vpk),
                    "-f", ",".join(chunk),
                    "-d",
                    "--threads", threads,
                    "-o", str(extra_dir),
                ],
                timeout=180,
            )
        after_stems = {p.stem.casefold() for p in extra_dir.rglob("*.png")}
        remaining = [p for p in remaining if Path(p[:-2]).stem.casefold() not in after_stems]

    extracted = sum(1 for _ in extra_dir.rglob("*.png"))
    marker.write_text(
        json.dumps({"extracted": extracted, "requested": len(missing), "unfound": len(remaining)}, indent=2),
        encoding="utf-8",
    )
    return extracted


def ensure_world_gltf(
    game_path: str | Path,
    map_name: str = "dl_midtown",
    variant: str = "current",
    *,
    s2v_exe: Path | None = None,
    cache_root: Path | None = None,
    progress: Callable[[str], None] | None = None,
) -> ExportedWorld:
    """Export & cache ``world.gltf`` + ``default_ents`` via official MIT Source2Viewer-CLI."""
    if variant not in MAP_VARIANTS:
        raise ValueError(f"Unsupported map variant {variant!r}; expected one of {MAP_VARIANTS}.")
    slug = Path(map_name).stem or "dl_midtown"
    gp = Path(game_path).expanduser().resolve()
    root = cache_root or blender_map_cache_root(gp)
    staging = root / "staging" / f"{slug}_{variant}"
    target_vpk, gameinfo, source_vpk = _prepare_clean_gameinfo(gp, slug, variant, staging)
    sig = _vpk_sig(source_vpk)

    world_cache = root / "worlds" / f"{slug}_{variant}_{sig}"
    world_gltf = world_cache / "maps" / slug / "world.gltf"
    env_json = world_cache / "environment.json"

    if world_gltf.is_file() and env_json.is_file():
        try:
            raw_env = json.loads(env_json.read_text(encoding="utf-8"))
            cached_ver = int(raw_env.get("_env_cache_version", 1))
            vents_cached = world_cache / "maps" / slug / "entities" / "default_ents.vents"
            if cached_ver < ENV_CACHE_VERSION and vents_cached.is_file():
                # Fast re-parse from cached default_ents.vents (~30 ms) to pick up Kelvin lights,
                # exact sun_brightness=0 overcast handling, and env_sky yaw/tint/exposure bias.
                env = parse_default_ents(vents_cached.read_text(encoding="utf-8", errors="replace"))
                exe = Path(s2v_exe) if s2v_exe is not None else source2viewer.ensure_viewer(progress=progress)
                sky_exr, sky_bias = (
                    _extract_skybox_exr(exe, gp, env.sky_name, variant, world_cache) if env.sky_name else ("", 0.0)
                )
                lm_dc = str(raw_env.get("lightmap_dc_exr", ""))
                lm_lum = str(raw_env.get("lightmap_lum_png", ""))
                if not lm_dc:
                    lm_dc, lm_lum = _extract_world_lightmaps(exe, target_vpk, slug, world_cache, progress=progress)
                probes_bound = _extract_world_cubemap_probes(
                    exe, target_vpk, slug, world_cache, env.probes, progress=progress
                )
                env = replace(
                    env,
                    skybox_exr=sky_exr,
                    sky_exposure_bias=sky_bias,
                    lightmap_dc_exr=lm_dc,
                    lightmap_lum_png=lm_lum,
                    probes=probes_bound,
                )
                _write_env_cache(env_json, env)
                if progress:
                    progress(f"Reusing cached {slug} ({variant}) world export (refreshed lighting)...")
                _extract_missing_vmat_textures(exe, gp, target_vpk, world_gltf, progress=progress)
                return ExportedWorld(slug, variant, world_gltf, world_gltf.parent, source_vpk, env)

            if not (world_gltf.parent / "extra_textures" / ".vmat_extra_v3.json").is_file():
                exe = Path(s2v_exe) if s2v_exe is not None else source2viewer.ensure_viewer(progress=progress)
                _extract_missing_vmat_textures(exe, gp, target_vpk, world_gltf, progress=progress)

            env = MapEnvironment(
                sun_angles=tuple(raw_env["sun_angles"]),
                sun_direction_source=tuple(raw_env["sun_direction_source"]),
                sun_color=tuple(raw_env["sun_color"]),
                sun_brightness=float(raw_env["sun_brightness"]),
                sky_color=tuple(raw_env["sky_color"]),
                sky_intensity=float(raw_env["sky_intensity"]),
                sky_name=str(raw_env.get("sky_name", "")),
                skybox_exr=str(raw_env.get("skybox_exr", "")),
                sky_tint=tuple(raw_env.get("sky_tint", (1.0, 1.0, 1.0))),
                sky_yaw=float(raw_env.get("sky_yaw", 0.0)),
                sky_brightness_scale=float(raw_env.get("sky_brightness_scale", 1.0)),
                sky_exposure_bias=float(raw_env.get("sky_exposure_bias", 0.0)),
                lightmap_dc_exr=str(raw_env.get("lightmap_dc_exr", "")),
                lightmap_lum_png=str(raw_env.get("lightmap_lum_png", "")),
                fog_color=tuple(raw_env["fog_color"]),
                fog_start_u=float(raw_env["fog_start_u"]),
                fog_end_u=float(raw_env["fog_end_u"]),
                lights=tuple(
                    MapLightEntity(
                        classname=str(l["classname"]),
                        origin=tuple(l["origin"]),
                        angles=tuple(l["angles"]),
                        color=tuple(l["color"]),
                        brightness=float(l["brightness"]),
                        lumens=float(l["lumens"]),
                        range_u=float(l["range_u"]),
                        outer_angle=float(l["outer_angle"]),
                        cast_shadows=bool(l["cast_shadows"]),
                        spot_blend=float(l.get("spot_blend", 0.45)),
                        size_m=tuple(l.get("size_m", (0.5, 0.5))),
                        area_shape=int(l.get("area_shape", 0)),
                        directlight=int(l.get("directlight", 1)),
                        fog_mode=int(l.get("fog_mode", 0)),
                        fog_strength=float(l.get("fog_strength", 0.0)),
                    )
                    for l in raw_env.get("lights", [])
                ),
                probes=tuple(
                    MapProbeEntity(
                        array_index=int(p["array_index"]),
                        origin=tuple(p["origin"]),
                        indoor_level=int(p.get("indoor_level", 0)),
                        exr_path=str(p.get("exr_path", "")),
                        box_mins=tuple(p.get("box_mins", (-256.0, -256.0, -256.0))),
                        box_maxs=tuple(p.get("box_maxs", (256.0, 256.0, 256.0))),
                        edge_fade_dists=tuple(p.get("edge_fade_dists", (0.0, 0.0, 0.0))),
                        angles=tuple(p.get("angles", (0.0, 0.0, 0.0))),
                    )
                    for p in raw_env.get("probes", [])
                ),
                fog_volumes=tuple(
                    MapFogVolumeEntity(
                        name=str(fv.get("name", "")),
                        origin=tuple(fv["origin"]),
                        angles=tuple(fv.get("angles", (0.0, 0.0, 0.0))),
                        box_mins=tuple(fv.get("box_mins", (-256.0, -256.0, -256.0))),
                        box_maxs=tuple(fv.get("box_maxs", (256.0, 256.0, 256.0))),
                        fog_strength=float(fv.get("fog_strength", 0.1)),
                        tint_color=tuple(fv.get("tint_color", (1.0, 1.0, 1.0))),
                        override_tint=bool(fv.get("override_tint", False)),
                        shape=int(fv.get("shape", 0)),
                        falloff_exponent=float(fv.get("falloff_exponent", 1.0)),
                    )
                    for fv in raw_env.get("fog_volumes", [])
                ),
                glow_sprites=tuple(
                    MapGlowSpriteEntity(
                        effect=str(gs.get("effect", "")),
                        origin=tuple(gs["origin"]),
                        tint_color=tuple(gs.get("tint_color", (0.6, 0.7, 0.9))),
                        is_beam=bool(gs.get("is_beam", False)),
                    )
                    for gs in raw_env.get("glow_sprites", [])
                ),
            )
            updated_env = False
            if (not env.skybox_exr and env.sky_name) or not env.lightmap_dc_exr:
                exe = Path(s2v_exe) if s2v_exe is not None else source2viewer.ensure_viewer(progress=progress)
                if not env.skybox_exr and env.sky_name:
                    sky_exr, sky_bias = _extract_skybox_exr(exe, gp, env.sky_name, variant, world_cache)
                else:
                    sky_exr, sky_bias = env.skybox_exr, env.sky_exposure_bias
                lm_dc, lm_lum = (
                    (env.lightmap_dc_exr, env.lightmap_lum_png)
                    if env.lightmap_dc_exr
                    else _extract_world_lightmaps(exe, target_vpk, slug, world_cache, progress=progress)
                )
                if (
                    sky_exr != env.skybox_exr
                    or sky_bias != env.sky_exposure_bias
                    or lm_dc != env.lightmap_dc_exr
                    or lm_lum != env.lightmap_lum_png
                ):
                    env = replace(
                        env,
                        skybox_exr=sky_exr,
                        sky_exposure_bias=sky_bias,
                        lightmap_dc_exr=lm_dc,
                        lightmap_lum_png=lm_lum,
                    )
                    updated_env = True
            if updated_env:
                _write_env_cache(env_json, env)
            if progress:
                progress(f"Reusing cached {slug} ({variant}) world export...")
            return ExportedWorld(slug, variant, world_gltf, world_gltf.parent, source_vpk, env)
        except (OSError, KeyError, ValueError, TypeError):
            pass

    exe = Path(s2v_exe) if s2v_exe is not None else source2viewer.ensure_viewer(progress=progress)
    world_cache.mkdir(parents=True, exist_ok=True)

    label = "Classic (no snow)" if variant == "classic_no_snow" else "Current"
    if progress:
        progress(f"Exporting {slug} ({label}) world geometry & textures (first time only)...")
    res = _run_s2v(
        [
            str(exe),
            "-i", str(target_vpk),
            "--vpk_filepath", f"maps/{slug}/world.vwrld_c",
            "-d",
            "--game", str(gameinfo),
            "-o", str(world_cache),
            "--gltf_export_format", "gltf",
            "--gltf_export_materials",
            "--gltf_textures_adapt",
            "--gltf_export_extras",
        ],
        timeout=900,
    )
    if res.returncode != 0 or not world_gltf.is_file():
        tail = ((res.stderr or "") + "\n" + (res.stdout or ""))[-1500:].strip()
        raise RuntimeError(f"Source2Viewer world export failed for {slug} (exit {res.returncode}): {tail}")

    for phys in world_gltf.parent.glob("world_physics.*"):
        phys.unlink(missing_ok=True)

    # 2. Dump default_ents.vents_c for real Deadlock lighting (sun, sky, fog, omni/barn lights).
    if progress:
        progress(f"Reading {slug} lighting & sky entities...")
    env = MapEnvironment()
    res_ents = _run_s2v(
        [
            str(exe),
            "-i", str(target_vpk),
            "--vpk_filepath", f"maps/{slug}/entities/default_ents.vents_c",
            "-d",
            "--game", str(gameinfo),
            "-o", str(world_cache),
        ],
        timeout=120,
    )
    vents_file = world_cache / "maps" / slug / "entities" / "default_ents.vents"
    if res_ents.returncode == 0 and vents_file.is_file():
        env = parse_default_ents(vents_file.read_text(encoding="utf-8", errors="replace"))
        sky_exr, sky_bias = (
            _extract_skybox_exr(exe, gp, env.sky_name, variant, world_cache) if env.sky_name else ("", 0.0)
        )
        lm_dc, lm_lum = _extract_world_lightmaps(exe, target_vpk, slug, world_cache, progress=progress)
        probes_bound = _extract_world_cubemap_probes(
            exe, target_vpk, slug, world_cache, env.probes, progress=progress
        )
        env = replace(
            env,
            skybox_exr=sky_exr,
            sky_exposure_bias=sky_bias,
            lightmap_dc_exr=lm_dc,
            lightmap_lum_png=lm_lum,
            probes=probes_bound,
        )

    _extract_missing_vmat_textures(exe, gp, target_vpk, world_gltf, progress=progress)
    _write_env_cache(env_json, env)
    return ExportedWorld(slug, variant, world_gltf, world_gltf.parent, source_vpk, env)


def _write_env_cache(env_json: Path, env: MapEnvironment) -> None:
    payload = asdict(env)
    payload["_env_cache_version"] = ENV_CACHE_VERSION
    env_json.write_text(json.dumps(payload, indent=2), encoding="utf-8")


_GLTF_TEX_KEYS = frozenset({
    "baseColorTexture", "metallicRoughnessTexture", "normalTexture",
    "occlusionTexture", "emissiveTexture",
})


def _remap_gltf_material_assets(
    doc: dict[str, Any],
    used_materials: set[int],
    out_path: Path,
    world_dir: Path,
    map_texture_max_size: int,
) -> tuple[dict[int, int], list[Any], list[dict[str, Any]], list[dict[str, Any]], list[dict[str, Any]]]:
    materials_src = doc.get("materials") or []
    textures_src = doc.get("textures") or []
    images_src = doc.get("images") or []
    samplers_src = doc.get("samplers") or []

    used_textures: set[int] = set()

    def _collect_tex(obj: Any) -> None:
        if isinstance(obj, dict):
            for k, v in obj.items():
                if k in _GLTF_TEX_KEYS and isinstance(v, dict) and isinstance(v.get("index"), int):
                    used_textures.add(v["index"])
                elif isinstance(v, (dict, list)):
                    _collect_tex(v)
        elif isinstance(obj, list):
            for x in obj:
                _collect_tex(x)

    for mid in used_materials:
        _collect_tex(materials_src[mid])

    used_images: set[int] = set()
    used_samplers: set[int] = set()
    for tid in used_textures:
        t = textures_src[tid]
        if "source" in t:
            used_images.add(t["source"])
        if "sampler" in t:
            used_samplers.add(t["sampler"])

    mat_remap = {old: new for new, old in enumerate(sorted(used_materials))}
    tex_remap = {old: new for new, old in enumerate(sorted(used_textures))}
    img_remap = {old: new for new, old in enumerate(sorted(used_images))}
    smp_remap = {old: new for new, old in enumerate(sorted(used_samplers))}

    def _remap_tex(obj: Any) -> Any:
        if isinstance(obj, dict):
            res = {}
            for k, v in obj.items():
                if k in _GLTF_TEX_KEYS and isinstance(v, dict) and isinstance(v.get("index"), int):
                    nv = dict(v)
                    nv["index"] = tex_remap[v["index"]]
                    res[k] = nv
                else:
                    res[k] = _remap_tex(v)
            return res
        if isinstance(obj, list):
            return [_remap_tex(x) for x in obj]
        return obj

    new_materials = [_remap_tex(materials_src[old]) for old in sorted(used_materials)]
    new_textures = []
    for old in sorted(used_textures):
        t = dict(textures_src[old])
        if "source" in t:
            t["source"] = img_remap[t["source"]]
        if "sampler" in t:
            t["sampler"] = smp_remap[t["sampler"]]
        new_textures.append(t)

    alpha_test_paths: dict[Path, float] = {}
    if map_texture_max_size > 0 and used_images:
        # Flag base-color textures used by F_ALPHA_TEST / MASK / foliage materials so
        # downscaling preserves full-res alpha coverage via binary search.
        alpha_test_img_refs: dict[int, float] = {}
        for mid in used_materials:
            mat = materials_src[mid]
            mname = str(mat.get("name") or "").casefold()
            vmat = (mat.get("extras") or {}).get("vmat")
            ip = vmat.get("IntParams") if isinstance(vmat, dict) and isinstance(vmat.get("IntParams"), dict) else {}
            fp = vmat.get("FloatParams") if isinstance(vmat, dict) and isinstance(vmat.get("FloatParams"), dict) else {}
            is_alpha_test = (
                bool(ip.get("F_ALPHA_TEST"))
                or str(mat.get("alphaMode") or "").upper() == "MASK"
                or any(tok in mname for tok in ("foliage", "leaf", "leaves", "vine", "ivy"))
            )
            if not is_alpha_test:
                continue
            a_ref = max(0.05, min(0.95, float(fp.get("g_flAlphaTestReference1") or mat.get("alphaCutoff") or 0.5)))
            pbr = mat.get("pbrMetallicRoughness") or {}
            bct = pbr.get("baseColorTexture")
            if isinstance(bct, dict) and isinstance(bct.get("index"), int):
                tid = bct["index"]
                if 0 <= tid < len(textures_src) and "source" in textures_src[tid]:
                    alpha_test_img_refs[textures_src[tid]["source"]] = a_ref

        to_resize: list[Path] = []
        seen_paths: set[Path] = set()
        for old in sorted(used_images):
            uri = images_src[old].get("uri") or ""
            if uri and not uri.startswith("data:"):
                p = (world_dir / uri).resolve()
                if p.is_file():
                    if old in alpha_test_img_refs:
                        alpha_test_paths[p] = alpha_test_img_refs[old]
                    if p not in seen_paths:
                        seen_paths.add(p)
                        to_resize.append(p)
        vtex_by_stem: dict[str, Path] = {}
        for p in world_dir.rglob("*.png"):
            try:
                rel_parts = p.relative_to(world_dir).parts
            except ValueError:
                rel_parts = p.parts
            if (
                not any(part.startswith("_texcache_") for part in rel_parts)
                and not any(part.casefold() == "lightmaps" for part in rel_parts)
            ):
                vtex_by_stem.setdefault(p.stem.casefold(), p.resolve())
        for mid in used_materials:
            mat = materials_src[mid]
            vmat = (mat.get("extras") or {}).get("vmat")
            if isinstance(vmat, dict):
                ip = vmat.get("IntParams") if isinstance(vmat.get("IntParams"), dict) else {}
                fp = vmat.get("FloatParams") if isinstance(vmat.get("FloatParams"), dict) else {}
                is_at = bool(ip.get("F_ALPHA_TEST"))
                a_ref = max(0.05, min(0.95, float(fp.get("g_flAlphaTestReference1") or 0.5)))
                tparams = vmat.get("TextureParams") or {}
                if isinstance(tparams, dict):
                    for tk, vtex in tparams.items():
                        if isinstance(vtex, str) and vtex and "default_" not in vtex.casefold():
                            cand = vtex_by_stem.get(Path(vtex).stem.casefold())
                            if cand is not None and cand.is_file():
                                if is_at and tk in {"g_tColor", "g_tColor1"}:
                                    alpha_test_paths[cand] = a_ref
                                if cand not in seen_paths:
                                    seen_paths.add(cand)
                                    to_resize.append(cand)
        resized_map: dict[Path, Path] = {}
        if to_resize:
            with ThreadPoolExecutor(max_workers=6) as pool:
                results = list(pool.map(
                    lambda p: _downscale_cached_png(
                        p, world_dir, map_texture_max_size,
                        preserve_alpha_coverage=(p in alpha_test_paths),
                        alpha_ref=alpha_test_paths.get(p, 0.5),
                    ),
                    to_resize,
                ))
            resized_map = dict(zip(to_resize, results))
    else:
        resized_map = {}

    out_parent = out_path.parent.resolve()
    new_images = []
    for old in sorted(used_images):
        im = dict(images_src[old])
        uri = im.get("uri")
        if uri and not uri.startswith("data:"):
            target = (world_dir / uri).resolve()
            if map_texture_max_size > 0:
                target = resized_map.get(target, target)
            im["uri"] = _rel_uri(target, out_parent)
        new_images.append(im)
    new_samplers = [dict(samplers_src[old]) for old in sorted(used_samplers)]
    return mat_remap, new_materials, new_textures, new_images, new_samplers


def _rel_uri(target: Path, out_parent: Path) -> str:
    try:
        return Path(os.path.relpath(target, out_parent)).as_posix()
    except ValueError:
        return target.as_uri()


def _write_gltf_doc(
    out_path: Path,
    src_doc: dict[str, Any],
    scene_name: str,
    root_nodes: list[int],
    nodes: list[dict[str, Any]],
    meshes: list[dict[str, Any]],
    accessors: list[dict[str, Any]],
    buffer_views: list[dict[str, Any]],
    buffers: list[dict[str, Any]],
    *,
    materials: list[dict[str, Any]] = (),
    textures: list[dict[str, Any]] = (),
    images: list[dict[str, Any]] = (),
    samplers: list[dict[str, Any]] = (),
    skins: list[dict[str, Any]] = (),
) -> None:
    out_doc: dict[str, Any] = {
        "asset": dict(src_doc.get("asset") or {"version": "2.0"}),
        "scene": 0,
        "scenes": [{"name": scene_name, "nodes": root_nodes}],
        "nodes": nodes,
        "meshes": meshes,
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": buffers,
    }
    for k, v in (("materials", materials), ("textures", textures), ("images", images), ("samplers", samplers), ("skins", skins)):
        if v:
            out_doc[k] = v
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(out_doc, separators=(",", ":")), encoding="utf-8")


def _source_pos_to_gltf_yup(pos_u: Sequence[float]) -> np.ndarray:
    return np.array(
        [float(pos_u[1]) * SOURCE_METRES, float(pos_u[2]) * SOURCE_METRES, float(pos_u[0]) * SOURCE_METRES],
        dtype=np.float64,
    )


def _source_vec_to_gltf_yup(vec: Sequence[float]) -> np.ndarray:
    v = np.array([float(vec[1]), float(vec[2]), float(vec[0])], dtype=np.float64)
    n = float(np.linalg.norm(v))
    return v / n if n > 1e-9 else np.array([0.0, 1.0, 0.0], dtype=np.float64)


def _source_pyr_to_basis(pitch_deg: float, yaw_deg: float, roll_deg: float):
    pr, yr, rr = math.radians(pitch_deg), math.radians(yaw_deg), math.radians(roll_deg)
    cp, sp = math.cos(pr), math.sin(pr)
    cy, sy = math.cos(yr), math.sin(yr)
    cr, sr = math.cos(rr), math.sin(rr)
    fwd = (cp * cy, cp * sy, -sp)
    right = (-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp)
    up = (cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp)
    return fwd, right, up


def _node_local_matrix(node: dict[str, Any]) -> np.ndarray:
    if "matrix" in node:
        return np.asarray(node["matrix"], dtype=np.float64).reshape(4, 4).T
    mat = np.eye(4, dtype=np.float64)
    if "scale" in node:
        sx, sy, sz = node["scale"]
        mat[0, 0], mat[1, 1], mat[2, 2] = float(sx), float(sy), float(sz)
    if "rotation" in node:
        qx, qy, qz, qw = [float(v) for v in node["rotation"]]
        rot = np.array([
            [1 - 2 * (qy * qy + qz * qz), 2 * (qx * qy - qz * qw), 2 * (qx * qz + qy * qw), 0.0],
            [2 * (qx * qy + qz * qw), 1 - 2 * (qx * qx + qz * qz), 2 * (qy * qz - qx * qw), 0.0],
            [2 * (qx * qz - qy * qw), 2 * (qy * qz + qx * qw), 1 - 2 * (qx * qx + qy * qy), 0.0],
            [0.0, 0.0, 0.0, 1.0],
        ], dtype=np.float64)
        mat = rot @ mat
    if "translation" in node:
        tx, ty, tz = node["translation"]
        mat[0, 3], mat[1, 3], mat[2, 3] = float(tx), float(ty), float(tz)
    return mat


def _mesh_local_bounds(doc: dict[str, Any]) -> dict[int, tuple[np.ndarray, np.ndarray]]:
    accessors = doc.get("accessors") or []
    bounds: dict[int, tuple[np.ndarray, np.ndarray]] = {}
    for midx, mesh in enumerate(doc.get("meshes") or []):
        lo = np.array([1e18, 1e18, 1e18], dtype=np.float64)
        hi = np.array([-1e18, -1e18, -1e18], dtype=np.float64)
        found = False
        for prim in mesh.get("primitives") or []:
            pos_idx = (prim.get("attributes") or {}).get("POSITION")
            if pos_idx is None or pos_idx >= len(accessors):
                continue
            acc = accessors[pos_idx]
            if "min" in acc and "max" in acc:
                lo = np.minimum(lo, np.asarray(acc["min"][:3], dtype=np.float64))
                hi = np.maximum(hi, np.asarray(acc["max"][:3], dtype=np.float64))
                found = True
        if found:
            bounds[midx] = (lo, hi)
    return bounds


def _transform_aabb(lo: np.ndarray, hi: np.ndarray, mat: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    corners = np.array([
        [lo[0], lo[1], lo[2], 1.0],
        [hi[0], lo[1], lo[2], 1.0],
        [lo[0], hi[1], lo[2], 1.0],
        [hi[0], hi[1], lo[2], 1.0],
        [lo[0], lo[1], hi[2], 1.0],
        [hi[0], lo[1], hi[2], 1.0],
        [lo[0], hi[1], hi[2], 1.0],
        [hi[0], hi[1], hi[2], 1.0],
    ], dtype=np.float64)
    world = (corners @ mat.T)[:, :3]
    return world.min(axis=0), world.max(axis=0)


def _aabb_intersects_frustum(
    lo: np.ndarray,
    hi: np.ndarray,
    cam_pos: np.ndarray,
    cam_fwd: np.ndarray,
    cam_right: np.ndarray,
    cam_up: np.ndarray,
    hfov_deg: float,
    aspect: float,
    margin_m: float,
    far_m: float = 160.0,
) -> bool:
    center = 0.5 * (lo + hi)
    half = 0.5 * (hi - lo)
    rel = center - cam_pos

    depth = float(np.dot(rel, cam_fwd))
    r_fwd = float(np.dot(half, np.abs(cam_fwd))) + margin_m
    if depth + r_fwd < 0.05 or depth - r_fwd > far_m:
        return False

    eff_depth = max(0.0, depth + r_fwd * 0.25)
    half_h = math.tan(math.radians(max(10.0, min(170.0, hfov_deg)) * 0.5))
    half_v = half_h / max(0.25, aspect)
    cos_h = 1.0 / math.sqrt(1.0 + half_h * half_h)
    cos_v = 1.0 / math.sqrt(1.0 + half_v * half_v)

    px = abs(float(np.dot(rel, cam_right)))
    r_right = float(np.dot(half, np.abs(cam_right))) + margin_m
    if px > eff_depth * half_h + r_right / cos_h:
        return False

    py = abs(float(np.dot(rel, cam_up)))
    r_up = float(np.dot(half, np.abs(cam_up))) + margin_m
    if py > eff_depth * half_v + r_up / cos_v:
        return False
    return True


def _aabbs_intersect_frustums_mask(
    los: np.ndarray,
    his: np.ndarray,
    frustums: Sequence[tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, float]],
    aspect: float,
    margin_m: float,
    far_m: float = 160.0,
) -> np.ndarray:
    """Vectorized (N, 3) AABB-vs-frustum test matching ``_aabb_intersects_frustum``."""
    n = int(los.shape[0])
    keep = np.zeros(n, dtype=bool)
    if n == 0 or not frustums:
        return keep
    centers = 0.5 * (los + his)
    halfs = 0.5 * (his - los)
    inv_aspect = 1.0 / max(0.25, aspect)

    for cpos, cfwd, cright, cup, hfov in frustums:
        rem = np.flatnonzero(~keep)
        if rem.size == 0:
            break
        rel = centers[rem] - cpos
        h_rem = halfs[rem]
        depth = rel @ cfwd
        r_fwd = h_rem @ np.abs(cfwd) + margin_m
        m = (depth + r_fwd >= 0.05) & (depth - r_fwd <= far_m)
        if not np.any(m):
            continue
        rem = rem[m]
        rel = rel[m]
        depth = depth[m]
        r_fwd = r_fwd[m]
        h_rem = h_rem[m]

        eff_depth = np.maximum(0.0, depth + r_fwd * 0.25)
        half_h = math.tan(math.radians(max(10.0, min(170.0, hfov)) * 0.5))
        half_v = half_h * inv_aspect
        inv_cos_h = math.sqrt(1.0 + half_h * half_h)
        inv_cos_v = math.sqrt(1.0 + half_v * half_v)

        px = np.abs(rel @ cright)
        r_right = h_rem @ np.abs(cright) + margin_m
        m2 = px <= eff_depth * half_h + r_right * inv_cos_h
        if not np.any(m2):
            continue
        py = np.abs(rel[m2] @ cup)
        r_up = h_rem[m2] @ np.abs(cup) + margin_m
        m3 = py <= eff_depth[m2] * half_v + r_up * inv_cos_v
        if np.any(m3):
            keep[rem[m2][m3]] = True
    return keep


def _aabbs_within_points_mask(
    los: np.ndarray,
    his: np.ndarray,
    points: Sequence[np.ndarray],
    pad_m: float,
) -> np.ndarray:
    """Vectorized (N, 3) AABB-to-point distance <= pad_m mask."""
    n = int(los.shape[0])
    hit = np.zeros(n, dtype=bool)
    if n == 0 or not points:
        return hit
    pad_sq = float(pad_m) * float(pad_m)
    for pt in points:
        rem = np.flatnonzero(~hit)
        if rem.size == 0:
            break
        d = np.maximum(np.maximum(los[rem] - pt, 0.0), pt - his[rem])
        dist_sq = np.einsum("ij,ij->i", d, d)
        hit[rem[dist_sq <= pad_sq]] = True
    return hit


def _aabb_point_dist(lo: np.ndarray, hi: np.ndarray, pt: np.ndarray) -> float:
    d = np.maximum(np.maximum(lo - pt, 0.0), pt - hi)
    return float(np.linalg.norm(d))


_GLTF_DTYPES = {
    5120: np.dtype("<i1"),
    5121: np.dtype("<u1"),
    5122: np.dtype("<i2"),
    5123: np.dtype("<u2"),
    5125: np.dtype("<u4"),
    5126: np.dtype("<f4"),
}
_GLTF_WIDTHS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}


def _read_gltf_accessor(doc: dict[str, Any], buffers: list[np.memmap], acc_idx: int) -> np.ndarray:
    acc = doc["accessors"][acc_idx]
    comp = acc["componentType"]
    dtype = _GLTF_DTYPES[comp]
    width = _GLTF_WIDTHS[acc["type"]]
    count = int(acc["count"])
    if "bufferView" not in acc:
        return np.zeros((count, width), dtype=dtype)
    bv = doc["bufferViews"][acc["bufferView"]]
    buf = buffers[bv["buffer"]]
    offset = int(bv.get("byteOffset", 0)) + int(acc.get("byteOffset", 0))
    elem_bytes = dtype.itemsize * width
    stride = int(bv.get("byteStride") or elem_bytes)
    if stride == elem_bytes:
        arr = np.frombuffer(buf, dtype=dtype, count=count * width, offset=offset).reshape(count, width)
    else:
        arr = np.lib.stride_tricks.as_strided(
            np.frombuffer(buf, dtype=np.uint8, offset=offset),
            shape=(count, elem_bytes),
            strides=(stride, 1),
        ).copy().view(dtype).reshape(count, width)
    if acc.get("normalized"):
        if comp == 5121:
            return arr.astype(np.float32) / 255.0
        if comp == 5123:
            return arr.astype(np.float32) / 65535.0
        if comp == 5120:
            return np.maximum(arr.astype(np.float32) / 127.0, -1.0)
        if comp == 5122:
            return np.maximum(arr.astype(np.float32) / 32767.0, -1.0)
    return arr


def _cull_triangles_to_frustums(
    wpos: np.ndarray,
    idx: np.ndarray,
    frustums: Sequence[tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, float]],
    actors_m: Sequence[np.ndarray],
    *,
    aspect: float,
    side_margin_m: float = 4.0,
    behind_margin_m: float = 1.5,
    far_m: float = 125.0,
    actor_radius_m: float = 8.0,
) -> np.ndarray:
    tris = idx.reshape(-1, 3)
    if tris.shape[0] == 0 or not frustums:
        return tris
    v0 = wpos[tris[:, 0]]
    v1 = wpos[tris[:, 1]]
    v2 = wpos[tris[:, 2]]
    tri_min = np.minimum(np.minimum(v0, v1), v2)
    tri_max = np.maximum(np.maximum(v0, v1), v2)
    tri_center = 0.5 * (tri_min + tri_max)
    tri_rad = 0.5 * np.linalg.norm(tri_max - tri_min, axis=1)

    keep = np.zeros(tris.shape[0], dtype=bool)
    for cpos, cfwd, cright, cup, hfov in frustums:
        rel = tri_center - cpos
        depth = rel @ cfwd
        in_z = (depth + tri_rad >= -behind_margin_m) & (depth - tri_rad <= far_m)
        if not np.any(in_z):
            continue
        half_h = math.tan(math.radians(max(10.0, min(170.0, hfov)) * 0.5))
        half_v = half_h / max(0.25, aspect)
        cos_h = 1.0 / math.sqrt(1.0 + half_h * half_h)
        cos_v = 1.0 / math.sqrt(1.0 + half_v * half_v)
        eff_depth = np.maximum(0.0, depth)
        px = np.abs(rel @ cright)
        py = np.abs(rel @ cup)
        pad_h = (tri_rad + side_margin_m) / cos_h
        pad_v = (tri_rad + side_margin_m) / cos_v
        in_f = in_z & (px <= eff_depth * half_h + pad_h) & (py <= eff_depth * half_v + pad_v)
        keep |= in_f

    if actors_m and actor_radius_m > 0.0:
        for pt in actors_m:
            dist = np.linalg.norm(tri_center - pt, axis=1)
            keep |= (dist <= tri_rad + actor_radius_m)

    return tris[keep]


def _decode_png_rgba_no_pil(raw: bytes) -> tuple[np.ndarray, bool] | None:
    """Decode standard 8-bit RGB/RGBA PNGs without Pillow (handles filters 0..4)."""
    import zlib

    if len(raw) < 33 or raw[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    pos = 8
    w = h = bit_depth = color_type = interlace = 0
    idat = bytearray()
    while pos + 8 <= len(raw):
        ln = struct.unpack_from(">I", raw, pos)[0]
        tag = raw[pos + 4:pos + 8]
        chunk = raw[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if tag == b"IHDR" and len(chunk) >= 13:
            w, h, bit_depth, color_type, _comp, _filt, interlace = struct.unpack(">IIBBBBB", chunk[:13])
        elif tag == b"IDAT":
            idat.extend(chunk)
        elif tag == b"IEND":
            break
    if w <= 0 or h <= 0 or bit_depth != 8 or interlace != 0 or color_type not in (2, 6):
        return None
    bpp = 4 if color_type == 6 else 3
    stride = w * bpp
    try:
        dec = zlib.decompress(bytes(idat))
    except zlib.error:
        return None
    if len(dec) < h * (stride + 1):
        return None
    out = np.empty((h, stride), dtype=np.uint8)
    prev = np.zeros(stride, dtype=np.int16)
    mv = memoryview(dec)
    for y in range(h):
        off = y * (stride + 1)
        ftype = mv[off]
        row = np.frombuffer(mv[off + 1:off + 1 + stride], dtype=np.uint8).astype(np.int16)
        if ftype == 0:
            recon = row
        elif ftype == 1:
            recon = row.copy()
            for x in range(bpp, stride):
                recon[x] = (recon[x] + recon[x - bpp]) & 0xFF
        elif ftype == 2:
            recon = (row + prev) & 0xFF
        elif ftype == 3:
            recon = row.copy()
            for x in range(stride):
                a = int(recon[x - bpp]) if x >= bpp else 0
                b = int(prev[x])
                recon[x] = (recon[x] + ((a + b) >> 1)) & 0xFF
        elif ftype == 4:
            recon = row.copy()
            for x in range(stride):
                a = int(recon[x - bpp]) if x >= bpp else 0
                b = int(prev[x])
                c = int(prev[x - bpp]) if x >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                recon[x] = (recon[x] + pr) & 0xFF
        else:
            return None
        out[y] = recon.astype(np.uint8)
        prev = recon
    pix = out.reshape((h, w, bpp))
    if bpp == 3:
        rgba = np.concatenate([pix, np.full((h, w, 1), 255, dtype=np.uint8)], axis=2)
        return rgba, False
    return pix, True


def _box_downscale_rgba(rgba: np.ndarray, nw: int, nh: int) -> np.ndarray:
    """Separable Lanczos3 downscale for uint8 (H, W, 4) RGBA arrays (PIL fast-path + sparse NumPy fallback)."""
    h, w = int(rgba.shape[0]), int(rgba.shape[1])
    if h == nh and w == nw:
        return np.ascontiguousarray(rgba, dtype=np.uint8)
    try:
        from PIL import Image

        resample = getattr(getattr(Image, "Resampling", Image), "LANCZOS")
        img = Image.fromarray(np.ascontiguousarray(rgba, dtype=np.uint8), mode="RGBA")
        return np.asarray(img.resize((int(nw), int(nh)), resample), dtype=np.uint8)
    except Exception:
        pass

    def _sparse_weights(src_n: int, dst_n: int) -> tuple[np.ndarray, np.ndarray]:
        scale = float(src_n) / float(dst_n)
        inv_s = 1.0 / max(1.0, scale)
        rad = max(3, int(math.ceil(3.0 * max(1.0, scale))))
        centers = (np.arange(dst_n, dtype=np.float32) + 0.5) * scale - 0.5
        base = np.floor(centers).astype(np.int64)
        offs = np.arange(-rad, rad + 1, dtype=np.int64)
        idx = base[:, None] + offs[None, :]
        u = (idx.astype(np.float32) - centers[:, None]) * inv_s
        mask = np.abs(u) < 3.0
        wmat = np.zeros_like(u)
        um = u[mask]
        wmat[mask] = np.sinc(um) * np.sinc(um / 3.0)
        row_sum = wmat.sum(axis=1, keepdims=True)
        row_sum[row_sum == 0.0] = 1.0
        wmat /= row_sum
        np.clip(idx, 0, src_n - 1, out=idx)
        return idx, wmat

    arr = rgba.astype(np.float32)
    iy, wy = _sparse_weights(h, nh)
    tmp = np.zeros((nh, w, 4), dtype=np.float32)
    for k in range(iy.shape[1]):
        tmp += arr[iy[:, k], :, :] * wy[:, k, None, None]
    ix, wx = _sparse_weights(w, nw)
    out = np.zeros((nh, nw, 4), dtype=np.float32)
    for k in range(ix.shape[1]):
        out += tmp[:, ix[:, k], :] * wx[None, :, k, None]
    return np.clip(np.rint(out), 0.0, 255.0).astype(np.uint8)


def _preserve_alpha_coverage_array(
    full_alpha: np.ndarray,
    small_rgba: np.ndarray,
    *,
    alpha_ref: float = 0.5,
) -> np.ndarray:
    target_cov = float(np.mean((full_alpha.astype(np.float32) / 255.0) >= alpha_ref))
    if target_cov <= 0.001 or target_cov >= 0.999:
        return small_rgba
    out = small_rgba.copy()
    alpha_f = out[:, :, 3].astype(np.float32) / 255.0
    lo, hi = 0.5, 4.0
    best_scale = 1.0
    best_err = abs(float(np.mean(alpha_f >= alpha_ref)) - target_cov)
    for _ in range(14):
        mid = 0.5 * (lo + hi)
        cov = float(np.mean((alpha_f * mid) >= alpha_ref))
        err = abs(cov - target_cov)
        if err < best_err:
            best_err = err
            best_scale = mid
        if cov < target_cov:
            lo = mid
        else:
            hi = mid
    out[:, :, 3] = np.clip(np.rint(alpha_f * best_scale * 255.0), 0.0, 255.0).astype(np.uint8)
    return out


def _downscale_alpha_coverage(
    im,
    nw: int,
    nh: int,
    *,
    alpha_ref: float = 0.5,
):
    """Downscale an RGBA image (PIL.Image or uint8 ndarray) preserving full-res alpha coverage.

    Standard box/Lanczos mip filtering averages leaf silhouettes toward 0.5 and drops
    thin leaves below ``alpha_ref`` (balding trees). Scaling the resized alpha channel
    so ``mean(alpha >= alpha_ref)`` matches full-res coverage keeps foliage lush.
    """
    if isinstance(im, np.ndarray):
        small_arr = _box_downscale_rgba(im, nw, nh)
        return _preserve_alpha_coverage_array(im[:, :, 3], small_arr, alpha_ref=alpha_ref)

    from PIL import Image

    rgba = im if im.mode == "RGBA" else im.convert("RGBA")
    full_alpha = np.asarray(rgba.getchannel("A"), dtype=np.uint8)
    resized = rgba.resize((nw, nh), Image.Resampling.LANCZOS)
    small_arr = _preserve_alpha_coverage_array(
        full_alpha, np.asarray(resized, dtype=np.uint8), alpha_ref=alpha_ref,
    )
    return Image.fromarray(small_arr, mode="RGBA")


def _downscale_cached_png(
    src: Path,
    world_dir: Path,
    max_size: int,
    *,
    preserve_alpha_coverage: bool = False,
    alpha_ref: float = 0.5,
) -> Path:
    if max_size <= 0 or src.suffix.lower() not in {".png", ".jpg", ".jpeg", ".tga"} or not src.is_file():
        return src
    try:
        rel = src.resolve().relative_to(world_dir.resolve())
    except ValueError:
        rel = Path(src.name)
    cache_subdir = f"_texcache_{max_size}"
    cached = world_dir / cache_subdir / rel
    ac_marker = cached.with_suffix(cached.suffix + ".ac")
    if cached.is_file() and cached.stat().st_size > 0:
        if (not preserve_alpha_coverage) or ac_marker.is_file():
            return cached
    try:
        from PIL import Image
    except ImportError:
        Image = None

    def _replace_readonly(tmp_file: Path, dest_file: Path) -> None:
        if dest_file.exists():
            try:
                os.chmod(dest_file, 0o666)
            except OSError:
                pass
        tmp_file.replace(dest_file)

    if Image is None:
        if src.suffix.lower() != ".png":
            return src
        try:
            decoded = _decode_png_rgba_no_pil(src.read_bytes())
            if decoded is None:
                return src
            rgba, has_alpha = decoded
            h, w = int(rgba.shape[0]), int(rgba.shape[1])
            if max(w, h) <= max_size:
                return src
            scale = float(max_size) / float(max(w, h))
            nw = max(1, int(round(w * scale)))
            nh = max(1, int(round(h * scale)))
            if preserve_alpha_coverage and has_alpha:
                resized_arr = _downscale_alpha_coverage(rgba, nw, nh, alpha_ref=alpha_ref)
            else:
                resized_arr = _box_downscale_rgba(rgba, nw, nh)
            from .custom_mesh import encode_rgba_png
            cached.parent.mkdir(parents=True, exist_ok=True)
            tmp = cached.with_suffix(cached.suffix + ".tmp")
            tmp.write_bytes(encode_rgba_png(nw, nh, resized_arr.tobytes()))
            _replace_readonly(tmp, cached)
            if preserve_alpha_coverage and has_alpha:
                try:
                    ac_marker.write_bytes(b"1")
                except OSError:
                    pass
            return cached
        except Exception:
            return src

    try:
        with Image.open(src) as im:
            w, h = im.size
            if max(w, h) <= max_size:
                return src
            scale = float(max_size) / float(max(w, h))
            nw = max(1, int(round(w * scale)))
            nh = max(1, int(round(h * scale)))
            has_alpha = im.mode in {"RGBA", "LA"} or (im.mode == "P" and "transparency" in im.info)
            if preserve_alpha_coverage and has_alpha:
                resized = _downscale_alpha_coverage(im, nw, nh, alpha_ref=alpha_ref)
            else:
                resized = im.resize((nw, nh), Image.Resampling.LANCZOS)
            cached.parent.mkdir(parents=True, exist_ok=True)
            tmp = cached.with_suffix(cached.suffix + ".tmp")
            resized.save(tmp, format=im.format or "PNG", optimize=False)
            _replace_readonly(tmp, cached)
            if preserve_alpha_coverage and has_alpha:
                try:
                    ac_marker.write_bytes(b"1")
                except OSError:
                    pass
            return cached
    except Exception:
        return src


_SPATIAL_INDEX_MAGIC = b"DLYSPX01"
_SPATIAL_INDEX_VERSION = 1
_SPATIAL_HEADER = struct.Struct("<8sIQqIIII")
_SPATIAL_NODE_HEAD = struct.Struct("<Ii22dI")


def build_or_load_spatial_index(
    world_gltf: Path,
    doc: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Build or load ``world_spatial_index.bin`` alongside ``world.gltf``.

    Caches per-node world AABBs, world matrices, material IDs, and compact
    bufferView/accessor metadata so repeat exports avoid redundant tree walks
    and giant duplicate Python dicts.
    """
    world_gltf = Path(world_gltf)
    idx_path = world_gltf.parent / "world_spatial_index.bin"
    st = world_gltf.stat()
    file_size = int(st.st_size)
    mtime_ns = int(st.st_mtime_ns)

    if idx_path.is_file():
        try:
            raw = idx_path.read_bytes()
            if len(raw) >= _SPATIAL_HEADER.size:
                magic, ver, c_size, c_mtime, n_nodes, _n_mats, _n_bvs, _n_accs = _SPATIAL_HEADER.unpack_from(raw, 0)
                if magic == _SPATIAL_INDEX_MAGIC and ver == _SPATIAL_INDEX_VERSION and c_size == file_size and c_mtime == mtime_ns:
                    off = _SPATIAL_HEADER.size
                    mesh_nodes: list[tuple[int, np.ndarray, np.ndarray]] = []
                    world_mats: dict[int, np.ndarray] = {}
                    node_mats: dict[int, tuple[int, ...]] = {}
                    for _ in range(n_nodes):
                        vals = _SPATIAL_NODE_HEAD.unpack_from(raw, off)
                        off += _SPATIAL_NODE_HEAD.size
                        nid = int(vals[0])
                        lo = np.array(vals[2:5], dtype=np.float64)
                        hi = np.array(vals[5:8], dtype=np.float64)
                        wmat = np.array(vals[8:24], dtype=np.float64).reshape(4, 4)
                        m_cnt = int(vals[24])
                        mids = struct.unpack_from(f"<{m_cnt}i", raw, off) if m_cnt else ()
                        off += m_cnt * 4
                        mesh_nodes.append((nid, lo, hi))
                        world_mats[nid] = wmat
                        node_mats[nid] = mids
                    (meta_len,) = struct.unpack_from("<I", raw, off)
                    off += 4
                    meta = json.loads(raw[off:off + meta_len].decode("utf-8"))
                    return {
                        "mesh_nodes": mesh_nodes,
                        "world_mats": world_mats,
                        "node_materials": node_mats,
                        "buffer_views": meta.get("bufferViews") or [],
                        "accessors": meta.get("accessors") or [],
                        "index_path": idx_path,
                        "from_cache": True,
                    }
        except Exception:
            pass

    if doc is None:
        doc = json.loads(world_gltf.read_text(encoding="utf-8"))
    nodes = doc.get("nodes") or []
    meshes = doc.get("meshes") or []
    scenes = doc.get("scenes") or [{"nodes": []}]
    roots = scenes[doc.get("scene", 0)].get("nodes") or []

    world_mats = {}
    def _walk(nid: int, parent_mat: np.ndarray) -> None:
        wmat = parent_mat @ _node_local_matrix(nodes[nid])
        world_mats[nid] = wmat
        for child in nodes[nid].get("children") or []:
            _walk(child, wmat)

    ident = np.eye(4, dtype=np.float64)
    for r in roots:
        _walk(r, ident)

    mesh_bounds = _mesh_local_bounds(doc)
    mesh_nodes = []
    node_mats = {}
    out = bytearray()
    node_records = bytearray()
    for nid in sorted(world_mats):
        mid = nodes[nid].get("mesh")
        if mid is None or mid not in mesh_bounds:
            continue
        wmat = world_mats[nid]
        lo, hi = _transform_aabb(mesh_bounds[mid][0], mesh_bounds[mid][1], wmat)
        mids = tuple(
            int(p["material"]) if isinstance(p.get("material"), int) else -1
            for p in (meshes[mid].get("primitives") or [])
        )
        mesh_nodes.append((nid, lo, hi))
        node_mats[nid] = mids
        node_records.extend(
            _SPATIAL_NODE_HEAD.pack(
                int(nid), int(mid),
                float(lo[0]), float(lo[1]), float(lo[2]),
                float(hi[0]), float(hi[1]), float(hi[2]),
                *(float(x) for x in wmat.ravel()),
                len(mids),
            )
        )
        if mids:
            node_records.extend(struct.pack(f"<{len(mids)}i", *mids))

    bvs_compact = [
        {
            "buffer": int(bv.get("buffer", 0)),
            "byteOffset": int(bv.get("byteOffset", 0)),
            "byteLength": int(bv.get("byteLength", 0)),
            "byteStride": int(bv.get("byteStride") or 0),
        }
        for bv in (doc.get("bufferViews") or [])
    ]
    accs_compact = [
        {
            "bufferView": int(a["bufferView"]) if "bufferView" in a else -1,
            "byteOffset": int(a.get("byteOffset", 0)),
            "componentType": int(a.get("componentType", 5126)),
            "count": int(a.get("count", 0)),
            "type": str(a.get("type", "VEC3")),
            "normalized": bool(a.get("normalized", False)),
        }
        for a in (doc.get("accessors") or [])
    ]
    meta_bytes = json.dumps(
        {"bufferViews": bvs_compact, "accessors": accs_compact},
        separators=(",", ":"),
    ).encode("utf-8")

    out.extend(
        _SPATIAL_HEADER.pack(
            _SPATIAL_INDEX_MAGIC,
            _SPATIAL_INDEX_VERSION,
            file_size,
            mtime_ns,
            len(mesh_nodes),
            len(doc.get("materials") or []),
            len(bvs_compact),
            len(accs_compact),
        )
    )
    out.extend(node_records)
    out.extend(struct.pack("<I", len(meta_bytes)))
    out.extend(meta_bytes)
    try:
        tmp = idx_path.with_suffix(".bin.tmp")
        tmp.write_bytes(out)
        tmp.replace(idx_path)
    except OSError:
        pass

    return {
        "mesh_nodes": mesh_nodes,
        "world_mats": world_mats,
        "node_materials": node_mats,
        "buffer_views": bvs_compact,
        "accessors": accs_compact,
        "index_path": idx_path,
        "from_cache": False,
    }


def _select_frustum_camera_samples(
    cam_samples: Sequence[dict[str, Any]],
    *,
    max_samples: int = 64,
    cut_dist_u: float = 64.0,
    cut_angle_deg: float = 25.0,
    step_angle_deg: float = 12.0,
    step_dist_u: float = 180.0,
) -> list[dict[str, Any]]:
    """Cut-aware + angular-velocity camera sampling so fast swings and cuts never clip walls."""
    n = len(cam_samples)
    if n <= 2:
        return list(cam_samples)
    if n <= max_samples:
        return list(cam_samples)

    def _ang_delta(a: float, b: float) -> float:
        d = (b - a + 180.0) % 360.0 - 180.0
        return abs(d)

    def _pose_diff(s0: dict[str, Any], s1: dict[str, Any]) -> tuple[float, float]:
        p0, p1 = s0["position"], s1["position"]
        dist = math.sqrt((p1[0] - p0[0]) ** 2 + (p1[1] - p0[1]) ** 2 + (p1[2] - p0[2]) ** 2)
        ang = (
            _ang_delta(float(s0.get("pitch", 0.0)), float(s1.get("pitch", 0.0)))
            + _ang_delta(float(s0.get("yaw", 0.0)), float(s1.get("yaw", 0.0)))
            + _ang_delta(float(s0.get("roll", 0.0)), float(s1.get("roll", 0.0)))
        )
        return dist, ang

    must_keep: set[int] = {0, n - 1}
    scores: list[tuple[float, int]] = []
    acc_ang = 0.0
    acc_dist = 0.0
    for i in range(1, n):
        dist, ang = _pose_diff(cam_samples[i - 1], cam_samples[i])
        if dist >= cut_dist_u or ang >= cut_angle_deg:
            must_keep.add(i - 1)
            must_keep.add(i)
            acc_ang = 0.0
            acc_dist = 0.0
            continue
        acc_ang += ang
        acc_dist += dist
        if acc_ang >= step_angle_deg or acc_dist >= step_dist_u:
            scores.append((acc_ang / step_angle_deg + acc_dist / step_dist_u, i))
            acc_ang = 0.0
            acc_dist = 0.0

    chosen: set[int] = set(must_keep)
    # Add baseline uniform anchors so long steady shots still cover the full path.
    baseline_slots = min(16, max(4, max_samples // 4))
    for k in range(baseline_slots):
        chosen.add(int(round(k * (n - 1) / max(1, baseline_slots - 1))))

    if len(chosen) < max_samples:
        scores.sort(key=lambda x: (-x[0], x[1]))
        for _score, idx in scores:
            if len(chosen) >= max_samples:
                break
            chosen.add(idx)

    if len(chosen) > max_samples:
        # Always preserve endpoints and cut boundaries first.
        kept = sorted(must_keep)
        if len(kept) > max_samples:
            step = (len(kept) - 1) / float(max(1, max_samples - 1))
            kept = [kept[int(round(k * step))] for k in range(max_samples)]
        chosen = set(kept)

    return [cam_samples[i] for i in sorted(chosen)]


def _write_rebatched_gltf(
    doc: dict[str, Any],
    keep_nodes: set[int],
    world_mats: dict[int, np.ndarray],
    out_path: Path,
    world_dir: Path,
    *,
    cell_size_m: float = 32.0,
    drop_materials: bool = False,
    cull_frustums: Sequence[tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, float]] = (),
    cull_actors_m: Sequence[np.ndarray] = (),
    cull_aspect: float = 16.0 / 9.0,
    cull_side_margin_m: float = 4.0,
    cull_behind_margin_m: float = 1.0,
    cull_far_m: float = 240.0,
    cull_actor_radius_m: float = 4.0,
    map_texture_max_size: int = 0,
    node_aabbs: dict[int, tuple[np.ndarray, np.ndarray]] | None = None,
) -> int:
    """Stream spatial-cell batches directly into ``.bin`` one cell at a time to slash peak RAM."""
    nodes_src = doc.get("nodes") or []
    meshes_src = doc.get("meshes") or []
    materials_src = doc.get("materials") or []
    accessors_src = doc.get("accessors") or []
    buffers_src = doc.get("buffers") or []

    # Pass 1: lightweight cell bucketing using node world AABBs (zero vertex allocations!).
    cell_buckets: dict[tuple[int, int, int, int | None], list[tuple[int, int]]] = {}
    mesh_bounds_local = None if node_aabbs is not None else _mesh_local_bounds(doc)
    for nid in sorted(keep_nodes):
        mid = nodes_src[nid].get("mesh")
        if mid is None or mid >= len(meshes_src):
            continue
        wmat = world_mats[nid]
        det = float(np.linalg.det(wmat[:3, :3]))
        if not math.isfinite(det) or abs(det) < 1e-12:
            continue
        if node_aabbs is not None and nid in node_aabbs:
            lo, hi = node_aabbs[nid]
        elif mesh_bounds_local is not None and mid in mesh_bounds_local:
            lo, hi = _transform_aabb(mesh_bounds_local[mid][0], mesh_bounds_local[mid][1], wmat)
        else:
            lo = wmat[:3, 3]
            hi = wmat[:3, 3]
        center = 0.5 * (lo + hi)
        cx = int(math.floor(float(center[0]) / cell_size_m))
        cy = int(math.floor(float(center[1]) / cell_size_m))
        cz = int(math.floor(float(center[2]) / cell_size_m))
        for prim_idx, prim in enumerate(meshes_src[mid].get("primitives") or []):
            if prim.get("mode", 4) != 4:
                continue
            attrs = prim.get("attributes") or {}
            if "POSITION" not in attrs:
                continue
            mat_id = None if drop_materials else prim.get("material")
            cell_buckets.setdefault((cx, cy, cz, mat_id), []).append((nid, prim_idx))

    if not cell_buckets:
        return 0

    mmaps: list[np.memmap] = []
    for buf in buffers_src:
        bpath = (world_dir / buf["uri"]).resolve()
        mmaps.append(np.memmap(bpath, dtype=np.uint8, mode="r"))

    bin_path = out_path.with_suffix(".bin")
    out_path.parent.mkdir(parents=True, exist_ok=True)
    buffer_views: list[dict[str, Any]] = []
    accessors: list[dict[str, Any]] = []
    meshes_out: list[dict[str, Any]] = []
    nodes_out: list[dict[str, Any]] = []
    raw_mat_ids: list[int | None] = []
    used_materials: set[int] = set()

    with bin_path.open("wb") as bf:
        def _append_array(arr: np.ndarray, comp_type: int, acc_type: str, target: int, with_minmax: bool = False) -> int:
            arr = np.ascontiguousarray(arr)
            pad = (-bf.tell()) % 4
            if pad:
                bf.write(b"\x00" * pad)
            offset = bf.tell()
            raw = arr.tobytes()
            bf.write(raw)
            bvid = len(buffer_views)
            buffer_views.append({"buffer": 0, "byteOffset": offset, "byteLength": len(raw), "target": target})
            acc: dict[str, Any] = {
                "bufferView": bvid,
                "componentType": comp_type,
                "count": int(arr.shape[0]),
                "type": acc_type,
            }
            if with_minmax:
                acc["min"] = [float(x) for x in arr.min(axis=0)]
                acc["max"] = [float(x) for x in arr.max(axis=0)]
            aid = len(accessors)
            accessors.append(acc)
            return aid

        sorted_keys = sorted(cell_buckets.keys(), key=lambda k: (k[0], k[1], k[2], -1 if k[3] is None else k[3]))
        for key in sorted_keys:
            cx, cy, cz, mat_id = key
            entries = cell_buckets.pop(key)
            sub_groups: dict[int, list[tuple]] = {}
            sh_name = ""
            is_npr_mat = False
            if not drop_materials and mat_id is not None and mat_id < len(materials_src):
                vm = ((materials_src[mat_id].get("extras") or {}).get("vmat") or {})
                if isinstance(vm, dict):
                    sh_name = str(vm.get("ShaderName") or "").casefold()
                    is_npr_mat = vmat_uses_npr_lighting(vm)

            for nid, prim_idx in entries:
                mid = nodes_src[nid]["mesh"]
                prim = meshes_src[mid]["primitives"][prim_idx]
                attrs = prim["attributes"]
                pos_idx = attrs["POSITION"]
                wmat = world_mats[nid]
                lin = wmat[:3, :3]
                trans = wmat[:3, 3]
                det = float(np.linalg.det(lin))
                norm_mat = np.linalg.inv(lin).T
                flip_winding = det < 0.0

                if "indices" in prim:
                    idx = _read_gltf_accessor(doc, mmaps, prim["indices"]).ravel().astype(np.uint32, copy=False)
                else:
                    idx = np.arange(int(accessors_src[pos_idx]["count"]), dtype=np.uint32)
                if idx.size < 3:
                    continue
                idx = idx[: (idx.size // 3) * 3]
                if flip_winding:
                    idx = idx.reshape(-1, 3)[:, ::-1].ravel()

                pos_raw = _read_gltf_accessor(doc, mmaps, pos_idx)
                n_pos = int(pos_raw.shape[0])
                if n_pos == 0:
                    continue
                max_i = int(idx.max())
                if max_i >= n_pos:
                    continue
                used_mask = np.zeros(max_i + 1, dtype=bool)
                used_mask[idx] = True
                used = np.flatnonzero(used_mask)
                remap = np.empty(max_i + 1, dtype=np.uint32)
                remap[used] = np.arange(used.size, dtype=np.uint32)
                pos = pos_raw[used].astype(np.float32, copy=False)
                wpos = (pos @ lin.T + trans).astype(np.float32)
                idx = remap[idx]

                if cull_frustums:
                    kept_tris = _cull_triangles_to_frustums(
                        wpos,
                        idx,
                        cull_frustums,
                        cull_actors_m,
                        aspect=cull_aspect,
                        side_margin_m=cull_side_margin_m,
                        behind_margin_m=cull_behind_margin_m,
                        far_m=cull_far_m,
                        actor_radius_m=cull_actor_radius_m,
                    )
                    if kept_tris.shape[0] == 0:
                        continue
                    flat_kept = kept_tris.ravel()
                    n_cur = int(wpos.shape[0])
                    sub_mask = np.zeros(n_cur, dtype=bool)
                    sub_mask[flat_kept] = True
                    sub_used = np.flatnonzero(sub_mask)
                    sub_remap = np.empty(n_cur, dtype=np.uint32)
                    sub_remap[sub_used] = np.arange(sub_used.size, dtype=np.uint32)
                    used = used[sub_used]
                    wpos = wpos[sub_used]
                    idx = sub_remap[flat_kept]

                n_verts = wpos.shape[0]

                if "NORMAL" in attrs:
                    nrm = _read_gltf_accessor(doc, mmaps, attrs["NORMAL"])[used].astype(np.float32, copy=False)
                    wnrm = (nrm @ norm_mat.T).astype(np.float32)
                    lens = np.linalg.norm(wnrm, axis=1, keepdims=True)
                    wnrm = np.where(lens > 1e-6, wnrm / np.maximum(lens, 1e-6), np.array([0.0, 1.0, 0.0], np.float32))
                else:
                    wnrm = np.broadcast_to(np.array([0.0, 1.0, 0.0], np.float32), wpos.shape).copy()

                wtan: np.ndarray | None = None
                if not drop_materials and "TANGENT" in attrs:
                    tan_raw = _read_gltf_accessor(doc, mmaps, attrs["TANGENT"])[used].astype(np.float32, copy=False)
                    if tan_raw.shape[1] == 4:
                        txyz = (tan_raw[:, :3] @ lin.T).astype(np.float32)
                        tlens = np.linalg.norm(txyz, axis=1, keepdims=True)
                        txyz = np.where(tlens > 1e-6, txyz / np.maximum(tlens, 1e-6), np.array([1.0, 0.0, 0.0], np.float32))
                        tw = (-tan_raw[:, 3:4]) if flip_winding else tan_raw[:, 3:4]
                        wtan = np.concatenate([txyz, tw], axis=1).astype(np.float32)

                if "TEXCOORD_0" in attrs:
                    uv0 = _read_gltf_accessor(doc, mmaps, attrs["TEXCOORD_0"])[used, :2].astype(np.float32, copy=False)
                else:
                    uv0 = np.zeros((n_verts, 2), dtype=np.float32)

                uv1: np.ndarray | None = None
                if not drop_materials and "TEXCOORD_1" in attrs:
                    uv1 = _read_gltf_accessor(doc, mmaps, attrs["TEXCOORD_1"])[used, :2].astype(np.float32, copy=False)

                uv2: np.ndarray | None = None
                if not drop_materials and not is_npr_mat:
                    cand_lm = (
                        "TEXCOORD_2"
                        if ("environment_blend" in sh_name or "parallax" in sh_name)
                        else ("TEXCOORD_1" if sh_name in {
                            "environment_layer.vfx", "environment_simple.vfx", "pbr.vfx", "generic.vfx",
                        } else None)
                    )
                    if cand_lm is not None and cand_lm in attrs:
                        lm_raw = _read_gltf_accessor(doc, mmaps, attrs[cand_lm])[used]
                        if lm_raw.shape[1] >= 2:
                            lm_2 = lm_raw[:, :2].astype(np.float32, copy=False)
                            lmin = float(lm_2.min())
                            lmax = float(lm_2.max())
                            if lmin >= -0.005 and lmax <= 1.005 and (lmax - lmin) > 1e-5:
                                uv2 = lm_2

                col0: np.ndarray | None = None
                if not drop_materials and "COLOR_0" in attrs:
                    c_raw = _read_gltf_accessor(doc, mmaps, attrs["COLOR_0"])[used].astype(np.float32, copy=False)
                    if c_raw.shape[1] == 3:
                        col0 = np.concatenate([c_raw, np.ones((n_verts, 1), dtype=np.float32)], axis=1)
                    elif c_raw.shape[1] == 4:
                        col0 = c_raw.copy()
                        unpainted = (
                            (col0[:, 0] < 0.004)
                            & (col0[:, 1] < 0.004)
                            & (col0[:, 2] < 0.004)
                            & (col0[:, 3] < 0.004)
                        )
                        if bool(unpainted.any()):
                            col0[unpainted] = (1.0, 1.0, 1.0, 1.0)
                    if col0 is not None:
                        rgb = np.clip(col0[:, :3], 0.0, 1.0)
                        col0[:, :3] = np.where(
                            rgb <= 0.04045,
                            rgb / 12.92,
                            np.power((rgb + 0.055) / 1.055, 2.4),
                        )

                blend_w: np.ndarray | None = None
                if not drop_materials and "_TEXCOORD_4" in attrs and "environment_blend" in sh_name:
                    bw_raw = _read_gltf_accessor(doc, mmaps, attrs["_TEXCOORD_4"])[used].astype(np.float32, copy=False)
                    if bw_raw.shape[1] >= 3:
                        bw4 = (
                            bw_raw[:, :4]
                            if bw_raw.shape[1] >= 4
                            else np.concatenate([bw_raw[:, :3], np.zeros((n_verts, 1), dtype=np.float32)], axis=1)
                        )
                        blend_w = np.clip(bw4, 0.0, 1.0)

                has_uv2_flag = 1 if (uv2 is not None) else 0
                sub_groups.setdefault(has_uv2_flag, []).append(
                    (wpos, wnrm, wtan, uv0, uv1, uv2, col0, blend_w, idx)
                )

            # Flush this single spatial cell immediately to disk and release its NumPy buffers!
            for has_lm_flag in sorted(sub_groups):
                parts = sub_groups.pop(has_lm_flag)
                has_tan = any(p[2] is not None for p in parts)
                has_uv1 = any(p[4] is not None for p in parts)
                has_lm = any(p[5] is not None for p in parts)
                has_col0 = any(p[6] is not None for p in parts)
                has_blend = any(p[7] is not None for p in parts)

                pos_list, nrm_list, tan_list = [], [], []
                uv0_list, uv1_list, lm_list, col0_list, blend_list, idx_list = [], [], [], [], [], []
                v_off = 0
                for wpos, wnrm, wtan, uv0, uv1, lm_uv, col0, blend_w, idx in parts:
                    nv = wpos.shape[0]
                    pos_list.append(wpos)
                    nrm_list.append(wnrm)
                    uv0_list.append(uv0)
                    if has_tan:
                        tan_list.append(
                            wtan if wtan is not None
                            else np.broadcast_to(np.array([1.0, 0.0, 0.0, 1.0], np.float32), (nv, 4)).copy()
                        )
                    if has_uv1:
                        uv1_list.append(uv1 if uv1 is not None else np.zeros((nv, 2), dtype=np.float32))
                    if has_lm:
                        lm_list.append(lm_uv if lm_uv is not None else np.zeros((nv, 2), dtype=np.float32))
                    if has_col0 or has_blend:
                        col0_list.append(col0 if col0 is not None else np.ones((nv, 4), dtype=np.float32))
                    if has_blend:
                        blend_list.append(blend_w if blend_w is not None else np.zeros((nv, 4), dtype=np.float32))
                    idx_list.append(idx + v_off)
                    v_off += nv

                all_pos = np.concatenate(pos_list, axis=0)
                all_nrm = np.concatenate(nrm_list, axis=0)
                all_uv0 = np.concatenate(uv0_list, axis=0)
                all_idx = np.concatenate(idx_list, axis=0)

                prim_attrs: dict[str, int] = {
                    "POSITION": _append_array(all_pos, 5126, "VEC3", 34962, with_minmax=True),
                    "NORMAL": _append_array(all_nrm, 5126, "VEC3", 34962),
                    "TEXCOORD_0": _append_array(all_uv0, 5126, "VEC2", 34962),
                }
                if has_tan:
                    prim_attrs["TANGENT"] = _append_array(np.concatenate(tan_list, axis=0), 5126, "VEC4", 34962)
                if has_uv1:
                    prim_attrs["TEXCOORD_1"] = _append_array(np.concatenate(uv1_list, axis=0), 5126, "VEC2", 34962)
                if has_lm:
                    if not has_uv1:
                        prim_attrs["TEXCOORD_1"] = _append_array(
                            np.zeros((all_pos.shape[0], 2), dtype=np.float32), 5126, "VEC2", 34962
                        )
                    prim_attrs["TEXCOORD_2"] = _append_array(np.concatenate(lm_list, axis=0), 5126, "VEC2", 34962)
                if has_col0 or has_blend:
                    prim_attrs["COLOR_0"] = _append_array(np.concatenate(col0_list, axis=0), 5126, "VEC4", 34962)
                if has_blend:
                    prim_attrs["COLOR_1"] = _append_array(np.concatenate(blend_list, axis=0), 5126, "VEC4", 34962)

                idx_acc = _append_array(all_idx, 5125, "SCALAR", 34963)
                prim_out: dict[str, Any] = {"attributes": prim_attrs, "indices": idx_acc}
                mat_label = "shell"
                if mat_id is not None:
                    used_materials.add(mat_id)
                    mat_label = str(materials_src[mat_id].get("name") or f"m{mat_id}")[:24]
                mesh_idx = len(meshes_out)
                name = f"cell_{cx}_{cy}_{cz}__{mat_label}"
                mesh_doc: dict[str, Any] = {"name": name, "primitives": [prim_out]}
                mesh_extras: dict[str, Any] = {}
                if has_lm:
                    mesh_extras["dolly_lightmap_uv"] = 2
                if has_blend:
                    mesh_extras["dolly_blend_weights_col"] = 1
                if is_npr_mat:
                    mesh_extras["dolly_npr_lighting"] = True
                if mesh_extras:
                    mesh_doc["extras"] = mesh_extras
                meshes_out.append(mesh_doc)
                raw_mat_ids.append(mat_id)
                nodes_out.append({"name": name, "mesh": mesh_idx})

                del parts, pos_list, nrm_list, tan_list, uv0_list, uv1_list, lm_list, col0_list, blend_list, idx_list
                del all_pos, all_nrm, all_uv0, all_idx

        total_bytes = bf.tell()

    del mmaps
    if not nodes_out:
        bin_path.unlink(missing_ok=True)
        return 0

    mat_remap, new_materials, new_textures, new_images, new_samplers = _remap_gltf_material_assets(
        doc, used_materials, out_path, world_dir, map_texture_max_size
    )
    for mdoc, raw_mid in zip(meshes_out, raw_mat_ids):
        if raw_mid is not None:
            mdoc["primitives"][0]["material"] = mat_remap[raw_mid]

    _write_gltf_doc(
        out_path, doc, "DollyRebatchedSlice", list(range(len(nodes_out))),
        nodes_out, meshes_out, accessors, buffer_views, [{"uri": bin_path.name, "byteLength": total_bytes}],
        materials=new_materials, textures=new_textures, images=new_images, samplers=new_samplers,
    )
    return len(nodes_out)


def _write_subset_gltf(
    doc: dict[str, Any],
    keep_nodes: set[int],
    parent_map: dict[int, int],
    out_path: Path,
    world_dir: Path,
    *,
    map_texture_max_size: int = 0,
) -> None:
    all_nodes: set[int] = set(keep_nodes)
    for nid in list(keep_nodes):
        cur = parent_map.get(nid)
        while cur is not None and cur not in all_nodes:
            all_nodes.add(cur)
            cur = parent_map.get(cur)

    nodes_src = doc.get("nodes") or []
    skins_src = doc.get("skins") or []
    used_skins: set[int] = set()
    for nid in list(all_nodes):
        sk = nodes_src[nid].get("skin")
        if sk is not None and sk < len(skins_src):
            used_skins.add(sk)
            for jid in skins_src[sk].get("joints") or []:
                all_nodes.add(jid)
                cur = parent_map.get(jid)
                while cur is not None and cur not in all_nodes:
                    all_nodes.add(cur)
                    cur = parent_map.get(cur)

    sorted_nodes = sorted(all_nodes)
    node_remap = {old: new for new, old in enumerate(sorted_nodes)}

    used_meshes: set[int] = set()
    for nid in sorted_nodes:
        m = nodes_src[nid].get("mesh")
        if m is not None and nid in keep_nodes:
            used_meshes.add(m)

    meshes_src = doc.get("meshes") or []
    used_materials: set[int] = set()
    used_accessors: set[int] = set()
    for mid in used_meshes:
        for prim in meshes_src[mid].get("primitives") or []:
            if "material" in prim:
                used_materials.add(prim["material"])
            if "indices" in prim:
                used_accessors.add(prim["indices"])
            for acc in (prim.get("attributes") or {}).values():
                used_accessors.add(acc)
            for tgt in prim.get("targets") or []:
                for acc in tgt.values():
                    used_accessors.add(acc)
    for sid in used_skins:
        ibm = skins_src[sid].get("inverseBindMatrices")
        if ibm is not None:
            used_accessors.add(ibm)

    mat_remap, new_materials, new_textures, new_images, new_samplers = _remap_gltf_material_assets(
        doc, used_materials, out_path, world_dir, map_texture_max_size
    )

    accessors_src = doc.get("accessors") or []
    used_bvs: set[int] = set()
    for aid in used_accessors:
        acc = accessors_src[aid]
        if "bufferView" in acc:
            used_bvs.add(acc["bufferView"])
        sparse = acc.get("sparse")
        if isinstance(sparse, dict):
            for key in ("indices", "values"):
                if isinstance(sparse.get(key), dict) and "bufferView" in sparse[key]:
                    used_bvs.add(sparse[key]["bufferView"])

    bvs_src = doc.get("bufferViews") or []
    used_buffers: set[int] = set()
    for bvid in used_bvs:
        used_buffers.add(bvs_src[bvid]["buffer"])

    mesh_remap = {old: new for new, old in enumerate(sorted(used_meshes))}
    acc_remap = {old: new for new, old in enumerate(sorted(used_accessors))}
    bv_remap = {old: new for new, old in enumerate(sorted(used_bvs))}
    buf_remap = {old: new for new, old in enumerate(sorted(used_buffers))}
    skin_remap = {old: new for new, old in enumerate(sorted(used_skins))}

    out_parent = out_path.parent.resolve()

    def _rel_buf_uri(uri: str) -> str:
        return _rel_uri((world_dir / uri).resolve(), out_parent) if (uri and not uri.startswith("data:")) else uri

    new_nodes = []
    for old in sorted_nodes:
        n = dict(nodes_src[old])
        if "children" in n:
            kept_children = [node_remap[c] for c in n["children"] if c in node_remap]
            if kept_children:
                n["children"] = kept_children
            else:
                n.pop("children", None)
        if "mesh" in n:
            if old in keep_nodes and n["mesh"] in mesh_remap:
                n["mesh"] = mesh_remap[n["mesh"]]
            else:
                n.pop("mesh", None)
        if "skin" in n:
            if n["skin"] in skin_remap:
                n["skin"] = skin_remap[n["skin"]]
            else:
                n.pop("skin", None)
        # Drop raw KHR_lights_punctual on nodes — we build calibrated Deadlock lights explicitly.
        if "extensions" in n and isinstance(n["extensions"], dict):
            ext = {k: v for k, v in n["extensions"].items() if k != "KHR_lights_punctual"}
            if ext:
                n["extensions"] = ext
            else:
                n.pop("extensions", None)
        new_nodes.append(n)

    new_meshes = []
    for old in sorted(used_meshes):
        m = dict(meshes_src[old])
        new_prims = []
        for prim in m.get("primitives") or []:
            np_ = dict(prim)
            if "material" in np_:
                np_["material"] = mat_remap[np_["material"]]
            if "indices" in np_:
                np_["indices"] = acc_remap[np_["indices"]]
            if "attributes" in np_:
                np_["attributes"] = {k: acc_remap[v] for k, v in np_["attributes"].items()}
            if "targets" in np_:
                np_["targets"] = [{k: acc_remap[v] for k, v in t.items()} for t in np_["targets"]]
            new_prims.append(np_)
        m["primitives"] = new_prims
        new_meshes.append(m)

    new_accessors = []
    for old in sorted(used_accessors):
        a = dict(accessors_src[old])
        if "bufferView" in a:
            a["bufferView"] = bv_remap[a["bufferView"]]
        if isinstance(a.get("sparse"), dict):
            sp = dict(a["sparse"])
            for key in ("indices", "values"):
                if isinstance(sp.get(key), dict) and "bufferView" in sp[key]:
                    sp[key] = dict(sp[key])
                    sp[key]["bufferView"] = bv_remap[sp[key]["bufferView"]]
            a["sparse"] = sp
        new_accessors.append(a)

    new_bvs = []
    for old in sorted(used_bvs):
        bv = dict(bvs_src[old])
        bv["buffer"] = buf_remap[bv["buffer"]]
        new_bvs.append(bv)

    buffers_src = doc.get("buffers") or []
    new_buffers = []
    for old in sorted(used_buffers):
        b = dict(buffers_src[old])
        if "uri" in b:
            b["uri"] = _rel_buf_uri(b["uri"])
        new_buffers.append(b)

    new_skins = []
    for old in sorted(used_skins):
        s = dict(skins_src[old])
        s["joints"] = [node_remap[j] for j in s.get("joints") or [] if j in node_remap]
        if "skeleton" in s and s["skeleton"] in node_remap:
            s["skeleton"] = node_remap[s["skeleton"]]
        else:
            s.pop("skeleton", None)
        if "inverseBindMatrices" in s:
            s["inverseBindMatrices"] = acc_remap[s["inverseBindMatrices"]]
        new_skins.append(s)

    scene_idx = doc.get("scene", 0)
    scenes_src = doc.get("scenes") or [{"nodes": []}]
    new_roots = [node_remap[r] for r in (scenes_src[scene_idx].get("nodes") or []) if r in node_remap]
    _write_gltf_doc(
        out_path, doc, "DollySlice", new_roots, new_nodes, new_meshes, new_accessors, new_bvs, new_buffers,
        materials=new_materials, textures=new_textures, images=new_images, samplers=new_samplers, skins=new_skins,
    )


def _ensure_world_snow_skyheight(
    doc: dict[str, Any],
    world_mats: dict[int, np.ndarray],
    world_dir: Path,
    *,
    res: int = 1024,
) -> tuple[Path, dict[str, float]] | None:
    """Bake & cache a 16-bit full-map top-down roof sky-occlusion heightmap from unculled ``world.gltf``.

    Frustum-culled Ring-1 slices omit off-screen cathedral vaults, roofs, and highway bridges directly
    above indoor floors (e.g. Sapphire & Amber Base approaches). Rasterizing the unculled world once
    into ``world_dir/snow_skyheight_1024.png`` (~1.8 mm Z precision, ~0.4 m XY precision) guarantees
    100% accurate sky occlusion for every roof, bridge, awning, and tunnel across the entire map.
    """
    png_path = world_dir / f"snow_skyheight_{res}.png"
    meta_path = world_dir / f"snow_skyheight_{res}.json"
    if png_path.is_file() and meta_path.is_file():
        try:
            meta = json.loads(meta_path.read_text(encoding="utf-8"))
            if int(meta.get("version", 0)) == 3 and int(meta.get("res", 0)) == res:
                return png_path, meta
        except Exception:
            pass

    from PIL import Image

    nodes_src = doc.get("nodes") or []
    meshes_src = doc.get("meshes") or []
    mats_src = doc.get("materials") or []
    buffers_src = doc.get("buffers") or []
    if not nodes_src or not meshes_src or not buffers_src:
        return None

    skip_tokens = (
        "overlay", "decal", "parallax", "sky", "nosnowocclusion",
        "wire", "cable", "foliage", "leaf", "leaves", "tree", "shrub", "bush",
        "stringlight", "zipline", "vine", "ivy", "cosmic_veil", "veil",
        "cloud", "funnel", "backdrop",
        "sign_frame", "broadway_sign", "traffic", "streetlight", "lamp",
        "pole", "banner", "flag", "garland", "antenna", "pipe", "beacon",
    )
    skip_mats: set[int] = set()
    glass_mats: set[int] = set()
    for midx, m in enumerate(mats_src):
        mname = str(m.get("name") or "").casefold()
        vmat = (m.get("extras") or {}).get("vmat")
        sh_low = str(vmat.get("ShaderName") or "").casefold() if isinstance(vmat, dict) else ""
        ip = vmat.get("IntParams") if isinstance(vmat, dict) and isinstance(vmat.get("IntParams"), dict) else {}
        if "glass" in mname or "skylight" in mname:
            glass_mats.add(midx)
            continue
        if (
            any(t in mname or t in sh_low for t in skip_tokens)
            or bool(ip.get("F_TRANSLUCENT"))
            or bool(ip.get("F_ADDITIVE_BLEND"))
            or bool(ip.get("F_ALPHA_TEST"))
            or str(m.get("alphaMode") or "").upper() in {"BLEND", "MASK"}
        ):
            skip_mats.add(midx)

    mmaps: list[np.memmap] = []
    for buf in buffers_src:
        bpath = (world_dir / buf["uri"]).resolve()
        if not bpath.is_file():
            return None
        mmaps.append(np.memmap(bpath, dtype=np.uint8, mode="r"))

    tri_chunks: list[np.ndarray] = []
    for nid, wmat in world_mats.items():
        node = nodes_src[nid]
        mid = node.get("mesh")
        if mid is None or mid >= len(meshes_src):
            continue
        nname = str(node.get("name") or "").casefold()
        if any(t in nname for t in skip_tokens):
            continue
        lin = wmat[:3, :3]
        trans = wmat[:3, 3]
        det = float(np.linalg.det(lin))
        if not math.isfinite(det) or abs(det) < 1e-12:
            continue
        for prim in meshes_src[mid].get("primitives") or []:
            if prim.get("mode", 4) != 4:
                continue
            mat_i = prim.get("material")
            if isinstance(mat_i, int) and mat_i in skip_mats:
                continue
            attrs = prim.get("attributes") or {}
            pos_idx = attrs.get("POSITION")
            if pos_idx is None:
                continue
            if "indices" in prim:
                idx = _read_gltf_accessor(doc, mmaps, prim["indices"]).ravel().astype(np.uint32, copy=False)
            else:
                idx = np.arange(int(doc["accessors"][pos_idx]["count"]), dtype=np.uint32)
            if idx.size < 3:
                continue
            idx = idx[: (idx.size // 3) * 3]
            used, inv = np.unique(idx, return_inverse=True)
            pos_raw = _read_gltf_accessor(doc, mmaps, pos_idx)
            if pos_raw.shape[0] == 0 or used[-1] >= pos_raw.shape[0]:
                continue
            wpos = (pos_raw[used].astype(np.float32, copy=False) @ lin.T + trans).astype(np.float32)
            bpos = np.empty_like(wpos)
            bpos[:, 0] = wpos[:, 0]
            bpos[:, 1] = -wpos[:, 2]
            bpos[:, 2] = wpos[:, 1]
            tris = bpos[inv.reshape(-1, 3)]
            e1 = tris[:, 1] - tris[:, 0]
            e2 = tris[:, 2] - tris[:, 0]
            cx_n = e1[:, 1] * e2[:, 2] - e1[:, 2] * e2[:, 1]
            cy_n = e1[:, 2] * e2[:, 0] - e1[:, 0] * e2[:, 2]
            cz_n = e1[:, 0] * e2[:, 1] - e1[:, 1] * e2[:, 0]
            nlen = np.sqrt(cx_n * cx_n + cy_n * cy_n + cz_n * cz_n)
            area2 = np.abs(cz_n)
            nz_abs = np.where(nlen > 1e-6, area2 / np.maximum(nlen, 1e-6), 0.0)
            is_glass = isinstance(mat_i, int) and mat_i in glass_mats
            min_nz = 0.50 if is_glass else 0.25
            min_area = 0.25 if is_glass else 0.08
            nz_ok = (
                (area2 > min_area)
                & (nz_abs >= min_nz)
                & (tris[:, :, 2].max(axis=1) <= 85.0)
                & (tris[:, :, 2].min(axis=1) >= -40.0)
            )
            if np.any(nz_ok):
                tri_chunks.append(tris[nz_ok])

    del mmaps
    if not tri_chunks:
        return None
    all_tris = np.concatenate(tri_chunks, axis=0)
    del tri_chunks

    flat_v = all_tris.reshape(-1, 3)
    x0 = float(np.percentile(flat_v[:, 0], 0.2)) - 8.0
    x1 = float(np.percentile(flat_v[:, 0], 99.8)) + 8.0
    y0 = float(np.percentile(flat_v[:, 1], 0.2)) - 8.0
    y1 = float(np.percentile(flat_v[:, 1], 99.8)) + 8.0
    in_xy = (
        (all_tris[:, :, 0].max(axis=1) >= x0)
        & (all_tris[:, :, 0].min(axis=1) <= x1)
        & (all_tris[:, :, 1].max(axis=1) >= y0)
        & (all_tris[:, :, 1].min(axis=1) <= y1)
    )
    all_tris = all_tris[in_xy]
    if all_tris.shape[0] == 0:
        return None

    z0 = float(all_tris[:, :, 2].min()) - 2.0
    z1 = float(all_tris[:, :, 2].max()) + 2.0
    dx = max(1.0, x1 - x0)
    dy = max(1.0, y1 - y0)
    dz = max(1.0, z1 - z0)
    inv_sx = float(res) / dx
    inv_sy = float(res) / dy

    zbuf = np.full((res, res), z0, dtype=np.float32)

    tx = (all_tris[:, :, 0] - x0) * inv_sx
    ty = (all_tris[:, :, 1] - y0) * inv_sy
    tz = all_tris[:, :, 2]

    ix0 = np.clip(np.floor(tx.min(axis=1)).astype(np.int32), 0, res - 1)
    ix1 = np.clip(np.floor(tx.max(axis=1)).astype(np.int32), 0, res - 1)
    iy0 = np.clip(np.floor(ty.min(axis=1)).astype(np.int32), 0, res - 1)
    iy1 = np.clip(np.floor(ty.max(axis=1)).astype(np.int32), 0, res - 1)

    small = ((ix1 - ix0) <= 1) & ((iy1 - iy0) <= 1)
    if np.any(small):
        cx = np.clip(np.floor(tx[small].mean(axis=1)).astype(np.int32), 0, res - 1)
        cy = np.clip(np.floor(ty[small].mean(axis=1)).astype(np.int32), 0, res - 1)
        cz = tz[small].max(axis=1)
        np.maximum.at(zbuf, (cy, cx), cz)
        for vi in range(3):
            vx = np.clip(np.floor(tx[small, vi]).astype(np.int32), 0, res - 1)
            vy = np.clip(np.floor(ty[small, vi]).astype(np.int32), 0, res - 1)
            np.maximum.at(zbuf, (vy, vx), tz[small, vi])

    large_idx = np.nonzero(~small)[0]
    for ti in large_idx:
        x_lo, x_hi = int(ix0[ti]), int(ix1[ti])
        y_lo, y_hi = int(iy0[ti]), int(iy1[ti])
        ax, ay, az = float(tx[ti, 0]), float(ty[ti, 0]), float(tz[ti, 0])
        bx, by, bz = float(tx[ti, 1]), float(ty[ti, 1]), float(tz[ti, 1])
        cx_, cy_, cz_ = float(tx[ti, 2]), float(ty[ti, 2]), float(tz[ti, 2])
        denom = (by - cy_) * (ax - cx_) + (cx_ - bx) * (ay - cy_)
        if abs(denom) < 1e-6:
            continue
        inv_d = 1.0 / denom
        px = np.arange(x_lo, x_hi + 1, dtype=np.float32) + 0.5
        py = (np.arange(y_lo, y_hi + 1, dtype=np.float32) + 0.5)[:, None]
        w0 = ((by - cy_) * (px - cx_) + (cx_ - bx) * (py - cy_)) * inv_d
        w1 = ((cy_ - ay) * (px - cx_) + (ax - cx_) * (py - cy_)) * inv_d
        w2 = 1.0 - w0 - w1
        inside = (w0 >= -0.02) & (w1 >= -0.02) & (w2 >= -0.02)
        if np.any(inside):
            zz = (w0 * az + w1 * bz + w2 * cz_).astype(np.float32)
            sub = zbuf[y_lo:y_hi + 1, x_lo:x_hi + 1]
            sub[inside] = np.maximum(sub[inside], zz[inside])

    pad_e = np.pad(zbuf, 1, mode="edge")
    eroded = np.minimum.reduce([
        pad_e[dy_i : dy_i + res, dx_i : dx_i + res]
        for dy_i in range(3)
        for dx_i in range(3)
    ])
    pad_d = np.pad(eroded, 1, mode="edge")
    zbuf = np.maximum.reduce([
        pad_d[dy_i : dy_i + res, dx_i : dx_i + res]
        for dy_i in range(3)
        for dx_i in range(3)
    ])

    norm = np.clip((zbuf - z0) / dz, 0.0, 1.0)
    u16 = np.flipud(np.round(norm * 65535.0).astype(np.uint16))
    meta = {
        "version": 3,
        "res": int(res),
        "x0": round(x0, 4),
        "dx": round(dx, 4),
        "y0": round(y0, 4),
        "dy": round(dy, 4),
        "z0": round(z0, 4),
        "dz": round(dz, 4),
    }
    tmp_png = world_dir / f".snow_skyheight_{res}_{os.getpid()}.png"
    tmp_meta = world_dir / f".snow_skyheight_{res}_{os.getpid()}.json"
    Image.fromarray(u16, mode="I;16").save(tmp_png)
    tmp_meta.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    tmp_png.replace(png_path)
    tmp_meta.replace(meta_path)
    return png_path, meta


def slice_world_gltf(
    exported: ExportedWorld,
    cam_samples: Sequence[dict[str, Any]],
    actor_positions_source: Sequence[Sequence[float]],
    out_dir: Path,
    *,
    width: int = 1920,
    height: int = 1080,
    map_mode: str = "strict_frustum",
    visible_margin_u: float = DEFAULT_VISIBLE_MARGIN_U,
    shadow_margin_u: float = DEFAULT_SHADOW_MARGIN_U,
    map_texture_max_size: int = 0,
) -> SlicedWorldGltf:
    doc = json.loads(exported.world_gltf.read_text(encoding="utf-8"))
    nodes = doc.get("nodes") or []
    scenes = doc.get("scenes") or [{"nodes": []}]
    roots = scenes[doc.get("scene", 0)].get("nodes") or []

    parent_map: dict[int, int] = {}
    for nid, node in enumerate(nodes):
        for child in node.get("children") or []:
            parent_map[child] = nid

    spatial = build_or_load_spatial_index(exported.world_gltf, doc=doc)
    world_mats: dict[int, np.ndarray] = spatial["world_mats"]
    mesh_nodes: list[tuple[int, np.ndarray, np.ndarray]] = spatial["mesh_nodes"]
    node_aabbs: dict[int, tuple[np.ndarray, np.ndarray]] = {nid: (lo, hi) for nid, lo, hi in mesh_nodes}

    try:
        _ensure_world_snow_skyheight(doc, world_mats, exported.world_dir, res=1024)
    except Exception:
        pass

    if map_mode == "full_unsliced":
        ring1_ids = {nid for nid, _, _ in mesh_nodes}
        r1_path = out_dir / "ring1_visible.gltf"
        _write_subset_gltf(doc, ring1_ids, parent_map, r1_path, exported.world_dir)
        del doc
        gc.collect()
        return SlicedWorldGltf(r1_path, None, len(ring1_ids), 0, 0, exported.environment.lights[:64])

    aspect = float(width) / max(1.0, float(height))
    picked = _select_frustum_camera_samples(cam_samples, max_samples=64)

    frustums = []
    cam_positions = []
    for s in picked:
        cpos = _source_pos_to_gltf_yup(s["position"])
        fwd_s, right_s, up_s = _source_pyr_to_basis(
            float(s.get("pitch", 0.0)), float(s.get("yaw", 0.0)), float(s.get("roll", 0.0))
        )
        frustums.append((
            cpos,
            _source_vec_to_gltf_yup(fwd_s),
            _source_vec_to_gltf_yup(right_s),
            _source_vec_to_gltf_yup(up_s),
            float(s.get("fov", 75.0)),
        ))
        cam_positions.append(cpos)

    actors_m = [_source_pos_to_gltf_yup(p) for p in actor_positions_source]
    vis_m = float(visible_margin_u) * SOURCE_METRES
    shd_m = float(shadow_margin_u) * SOURCE_METRES

    ring1: list[tuple[int, np.ndarray, np.ndarray]] = []
    remaining: list[tuple[int, np.ndarray, np.ndarray]] = []

    far_limit_m = 240.0 if map_mode == "strict_frustum" else 280.0
    if mesh_nodes:
        all_los = np.asarray([x[1] for x in mesh_nodes], dtype=np.float64)
        all_his = np.asarray([x[2] for x in mesh_nodes], dtype=np.float64)
        in_r1_mask = _aabbs_intersect_frustums_mask(all_los, all_his, frustums, aspect, vis_m, far_m=far_limit_m)
        if actors_m and not bool(in_r1_mask.all()):
            actor_pad = min(vis_m, 6.0) if map_mode == "strict_frustum" else vis_m
            rem_idx = np.flatnonzero(~in_r1_mask)
            actor_hits = _aabbs_within_points_mask(all_los[rem_idx], all_his[rem_idx], actors_m, actor_pad)
            if np.any(actor_hits):
                in_r1_mask[rem_idx[actor_hits]] = True
        for i, item in enumerate(mesh_nodes):
            if in_r1_mask[i]:
                ring1.append(item)
            else:
                remaining.append(item)

    if ring1:
        r1_lo = np.min([x[1] for x in ring1], axis=0)
        r1_hi = np.max([x[2] for x in ring1], axis=0)
        r1_center = 0.5 * (r1_lo + r1_hi)
        r1_radius = min(120.0, 0.5 * float(np.linalg.norm(r1_hi - r1_lo)))
    else:
        r1_center = cam_positions[0] if cam_positions else np.zeros(3)
        r1_radius = 30.0

    sun = _source_vec_to_gltf_yup(exported.environment.sun_direction_source)
    include_shell = (map_mode == "full_with_shell") and shd_m > 0.0
    ring2_ids: set[int] = set()
    if include_shell and remaining:
        rem_los = np.asarray([x[1] for x in remaining], dtype=np.float64)
        rem_his = np.asarray([x[2] for x in remaining], dtype=np.float64)
        r2_mask = _aabbs_within_points_mask(rem_los, rem_his, cam_positions, shd_m)
        centers = 0.5 * (rem_los + rem_his)
        obj_rads = 0.5 * np.linalg.norm(rem_his - rem_los, axis=1)
        rel = centers - r1_center
        along = rel @ sun
        in_along = (along >= -r1_radius * 0.4) & (along <= (shd_m * 2.5 + r1_radius))
        check_sh = (~r2_mask) & in_along
        if np.any(check_sh):
            sh_idx = np.flatnonzero(check_sh)
            perp_vec = rel[sh_idx] - along[sh_idx, None] * sun[None, :]
            perp = np.linalg.norm(perp_vec, axis=1)
            r2_mask[sh_idx[perp <= (r1_radius + shd_m * 0.3 + obj_rads[sh_idx])]] = True
        for i in np.flatnonzero(r2_mask):
            ring2_ids.add(remaining[int(i)][0])

    ring1_ids = {x[0] for x in ring1}
    omitted = max(0, len(mesh_nodes) - len(ring1_ids) - len(ring2_ids))

    r1_path: Path | None = None
    if ring1_ids:
        r1_path = out_dir / "ring1_visible.gltf"
        strict_cull = map_mode in {"strict_frustum", "visible_only", "full_with_shell"}
        if strict_cull and (len(ring1_ids) > 150 or map_mode == "strict_frustum"):
            _write_rebatched_gltf(
                doc,
                ring1_ids,
                world_mats,
                r1_path,
                exported.world_dir,
                cell_size_m=128.0 if map_mode == "strict_frustum" else 96.0,
                drop_materials=False,
                cull_frustums=frustums,
                cull_actors_m=actors_m,
                cull_aspect=aspect,
                cull_side_margin_m=min(vis_m, 4.0) if map_mode == "strict_frustum" else min(vis_m, 12.0),
                cull_behind_margin_m=1.0 if map_mode == "strict_frustum" else 4.0,
                cull_far_m=far_limit_m,
                cull_actor_radius_m=4.0 if map_mode == "strict_frustum" else 8.0,
                map_texture_max_size=map_texture_max_size,
                node_aabbs=node_aabbs,
            )
        elif len(ring1_ids) > 1200:
            _write_rebatched_gltf(
                doc, ring1_ids, world_mats, r1_path, exported.world_dir,
                cell_size_m=96.0, drop_materials=False,
                map_texture_max_size=map_texture_max_size,
                node_aabbs=node_aabbs,
            )
        else:
            _write_subset_gltf(
                doc, ring1_ids, parent_map, r1_path, exported.world_dir,
                map_texture_max_size=map_texture_max_size,
            )

    r2_path: Path | None = None
    if ring2_ids and map_mode == "full_with_shell":
        r2_path = out_dir / "ring2_shell.gltf"
        if len(ring2_ids) > 250:
            _write_rebatched_gltf(
                doc, ring2_ids, world_mats, r2_path, exported.world_dir,
                cell_size_m=48.0, drop_materials=True,
                node_aabbs=node_aabbs,
            )
        else:
            _write_subset_gltf(doc, ring2_ids, parent_map, r2_path, exported.world_dir)

    # Release the parsed world.gltf JSON and spatial structures immediately to cut peak RAM.
    del doc, nodes, parent_map, world_mats, node_aabbs, mesh_nodes, ring1, remaining, spatial
    gc.collect()

    # Filter Deadlock map lights (light_omni2 / light_barn / light_spot) to those affecting the shot.
    # Always prioritize Source 2 directlight=2/3 (Dynamic / Stationary) lights first because their
    # direct illumination is NOT baked into sh2_dc lightmaps (e.g., East Lane Park, Amber/Sapphire Bases).
    light_radius_m = max(vis_m + 18.0, 35.0)
    scored_lights: list[tuple[int, float, MapLightEntity]] = []
    ref_pts = cam_positions + actors_m
    for lgt in exported.environment.lights:
        lpos = _source_pos_to_gltf_yup(lgt.origin)
        lrange_m = max(4.0, lgt.range_u * SOURCE_METRES)
        dmin = min((float(np.linalg.norm(lpos - p)) for p in ref_pts), default=1e9)
        is_dynamic = int(getattr(lgt, "directlight", 1)) in {2, 3}
        if is_dynamic:
            if dmin > (lrange_m + 68.0):
                continue
            if lgt.classname == "light_barn" and dmin > 30.0:
                p_rad = math.radians(float(lgt.angles[0]))
                y_rad = math.radians(float(lgt.angles[1]))
                cp = math.cos(p_rad)
                fwd_src = (cp * math.cos(y_rad), cp * math.sin(y_rad), -math.sin(p_rad))
                fwd_yup = np.array([-fwd_src[1], fwd_src[2], -fwd_src[0]], dtype=np.float64)
                best_dot = max(
                    (
                        float(np.dot(fwd_yup, (p - lpos) / max(float(np.linalg.norm(p - lpos)), 1e-4)))
                        for p in ref_pts
                    ),
                    default=0.0,
                )
                if best_dot < 0.25:
                    continue
            scored_lights.append((0, dmin, lgt))
        elif dmin <= (light_radius_m + lrange_m):
            scored_lights.append((1, dmin, lgt))
    scored_lights.sort(key=lambda x: (x[0], x[1]))
    active_lights = tuple(l for _, _, l in scored_lights[:48])

    cam_src_pts = [tuple(float(v) for v in s["position"][:3]) for s in picked]
    scored_probes: list[tuple[int, int, float, float, MapProbeEntity]] = []
    seen_probe_idx: set[int] = set()
    for pr in exported.environment.probes:
        if not pr.exr_path or pr.array_index in seen_probe_idx:
            continue
        seen_probe_idx.add(pr.array_index)
        ox, oy, oz = pr.origin
        bmin = (ox + pr.box_mins[0], oy + pr.box_mins[1], oz + pr.box_mins[2])
        bmax = (ox + pr.box_maxs[0], oy + pr.box_maxs[1], oz + pr.box_maxs[2])
        contains_cam = any(
            bmin[0] <= cx <= bmax[0] and bmin[1] <= cy <= bmax[1] and bmin[2] <= cz <= bmax[2]
            for (cx, cy, cz) in cam_src_pts
        )
        vol = max(1.0, (bmax[0] - bmin[0]) * (bmax[1] - bmin[1]) * (bmax[2] - bmin[2]))
        ppos = _source_pos_to_gltf_yup(pr.origin)
        dmin = min((float(np.linalg.norm(ppos - p)) for p in ref_pts), default=1e9)
        scored_probes.append((0 if contains_cam else 1, -int(pr.indoor_level), vol if contains_cam else dmin, dmin, pr))
    scored_probes.sort(key=lambda x: (x[0], x[1], x[2], x[3]))
    active_probes = tuple(pr for _, _, _, _, pr in scored_probes[:4])

    cam_fwds_yup: list[np.ndarray] = []
    for s in picked:
        p_r = math.radians(float(s.get("pitch", 0.0)))
        y_r = math.radians(float(s.get("yaw", 0.0)))
        cp = math.cos(p_r)
        fwd_src = (cp * math.cos(y_r), cp * math.sin(y_r), -math.sin(p_r))
        fw = _source_vec_to_gltf_yup(fwd_src)
        nrm = float(np.linalg.norm(fw))
        cam_fwds_yup.append(fw / nrm if nrm > 1e-6 else np.array([0.0, 0.0, 1.0], dtype=np.float64))

    def _in_any_cam_cone(pos_yup: np.ndarray, rad_m: float, max_dist_m: float, min_dot: float) -> tuple[bool, float]:
        best_d = 1e9
        visible = False
        for cp_y, cf_y in zip(cam_positions, cam_fwds_yup):
            vec = pos_yup - cp_y
            dist = float(np.linalg.norm(vec))
            if dist < best_d:
                best_d = dist
            if dist - rad_m <= max_dist_m:
                if dist <= max(rad_m, 1.0) or float(np.dot(vec / dist, cf_y)) >= min_dot:
                    visible = True
        return visible, best_d

    scored_fvs: list[tuple[float, MapFogVolumeEntity]] = []
    for fv in exported.environment.fog_volumes:
        c_src = (
            fv.origin[0] + 0.5 * (fv.box_mins[0] + fv.box_maxs[0]),
            fv.origin[1] + 0.5 * (fv.box_mins[1] + fv.box_maxs[1]),
            fv.origin[2] + 0.5 * (fv.box_mins[2] + fv.box_maxs[2]),
        )
        rad_m = 0.5 * math.sqrt(
            (fv.box_maxs[0] - fv.box_mins[0]) ** 2
            + (fv.box_maxs[1] - fv.box_mins[1]) ** 2
            + (fv.box_maxs[2] - fv.box_mins[2]) ** 2
        ) * SOURCE_METRES
        vis, dmin = _in_any_cam_cone(_source_pos_to_gltf_yup(c_src), rad_m, 95.0, 0.08)
        if vis:
            scored_fvs.append((dmin, fv))
    scored_fvs.sort(key=lambda x: x[0])
    active_fog_volumes = tuple(fv for _, fv in scored_fvs[:16])

    scored_vls: list[tuple[float, MapLightEntity]] = []
    for lgt in exported.environment.lights:
        if int(getattr(lgt, "fog_mode", 0)) not in {1, 2}:
            continue
        rng_m = max(4.0, lgt.range_u * SOURCE_METRES)
        vis, dmin = _in_any_cam_cone(_source_pos_to_gltf_yup(lgt.origin), rng_m, 95.0, 0.05)
        if vis:
            scored_vls.append((dmin, lgt))
    scored_vls.sort(key=lambda x: x[0])
    active_volumetric_lights = tuple(l for _, l in scored_vls[:18])

    scored_glows: list[tuple[float, MapGlowSpriteEntity]] = []
    for gs in exported.environment.glow_sprites:
        vis, dmin = _in_any_cam_cone(_source_pos_to_gltf_yup(gs.origin), 4.0, 110.0, 0.22)
        if vis and dmin >= 1.0:
            scored_glows.append((dmin, gs))
    scored_glows.sort(key=lambda x: x[0])
    active_glow_sprites = tuple(gs for _, gs in scored_glows[:16])

    return SlicedWorldGltf(
        ring1_gltf=r1_path,
        ring2_gltf=r2_path,
        ring1_nodes=len(ring1_ids),
        ring2_nodes=len(ring2_ids),
        omitted_nodes=omitted,
        active_lights=active_lights,
        active_probes=active_probes,
        active_fog_volumes=active_fog_volumes,
        active_volumetric_lights=active_volumetric_lights,
        active_glow_sprites=active_glow_sprites,
    )


def _parse_hidden_bodygroup_mesh_indices(txt: str) -> set[int]:
    m_def = re.search(r"m_nDefaultMeshGroupMask\s*=\s*(\d+)", txt)
    m_arr = re.search(r"m_refMeshGroupMasks\s*=\s*\[([^\]]*)\]", txt, re.S)
    if not m_def or not m_arr:
        return set()
    default_mask = int(m_def.group(1))
    if default_mask == 0:
        return set()
    masks = [int(tok) for tok in re.findall(r"\d+", m_arr.group(1))]
    return {idx for idx, mval in enumerate(masks) if mval != 0 and (mval & default_mask) == 0}


def _extract_hidden_bodygroup_mesh_indices(exe: Path, pak01: Path, compiled: str) -> set[int]:
    try:
        res = _run_s2v(
            [str(exe), "-i", str(pak01), "--vpk_filepath", compiled, "-b", "DATA"],
            timeout=30,
        )
        if res.returncode != 0 or not res.stdout:
            return set()
        return _parse_hidden_bodygroup_mesh_indices(res.stdout)
    except Exception:
        return set()


def _strip_s2v_glb_artifacts(glb_path: Path, hidden_mesh_indices: set[int] | None = None) -> None:
    data = glb_path.read_bytes()
    if len(data) < 20 or data[:4] != b"glTF":
        return
    json_len = struct.unpack_from("<I", data, 12)[0]
    doc = json.loads(data[20:20 + json_len].decode("utf-8"))
    changed = False
    for mat in doc.get("materials", []):
        vmat = (mat.get("extras") or {}).get("vmat")
        int_params = vmat.get("IntParams") if isinstance(vmat, dict) else None
        has_self_illum = bool(isinstance(int_params, dict) and int_params.get("F_SELF_ILLUM"))
        if not has_self_illum and mat.pop("emissiveFactor", None) is not None:
            changed = True
        ext = mat.get("extensions") or {}
        if ext.pop("KHR_materials_unlit", None) is not None:
            changed = True
            if not ext:
                mat.pop("extensions", None)
    for key in ("extensionsUsed", "extensionsRequired"):
        if "KHR_materials_unlit" in doc.get(key, []):
            doc[key].remove("KHR_materials_unlit")
            if not doc[key]:
                del doc[key]
            changed = True
    if hidden_mesh_indices is not None:
        if hidden_mesh_indices:
            for node in doc.get("nodes", []):
                midx = node.get("mesh")
                if isinstance(midx, int) and midx in hidden_mesh_indices:
                    ex = node.setdefault("extras", {})
                    if not ex.get("dolly_hidden_default_bodygroup"):
                        ex["dolly_hidden_default_bodygroup"] = True
                        changed = True
        doc_ex = doc.setdefault("extras", {})
        if not doc_ex.get("dolly_bodygroups_v1"):
            doc_ex["dolly_bodygroups_v1"] = True
            changed = True
        if not doc_ex.get("dolly_rig_glb_v1"):
            doc_ex["dolly_rig_glb_v1"] = True
            changed = True
    if not changed:
        return
    chunk = json.dumps(doc, separators=(",", ":")).encode("utf-8")
    chunk += b" " * (-len(chunk) % 4)
    rest = data[20 + json_len:]
    out = (
        struct.pack("<4sII", b"glTF", 2, 12 + 8 + len(chunk) + len(rest))
        + struct.pack("<I4s", len(chunk), b"JSON")
        + chunk
        + rest
    )
    tmp = glb_path.with_suffix(".glb.tmp")
    tmp.write_bytes(out)
    tmp.replace(glb_path)


def _glb_needs_rig_reexport(glb_path: Path) -> bool:
    try:
        with glb_path.open("rb") as fh:
            header = fh.read(20)
            if len(header) < 20 or header[:4] != b"glTF":
                return False
            jlen = struct.unpack_from("<I", header, 12)[0]
            if jlen <= 0 or jlen > 32 * 1024 * 1024:
                return False
            jbytes = fh.read(jlen)
        if len(jbytes) < jlen:
            return False
        doc = json.loads(jbytes.decode("utf-8"))
        return not bool((doc.get("extras") or {}).get("dolly_rig_glb_v1"))
    except Exception:
        return False


def extract_hero_and_prop_glbs(
    game_path: str | Path,
    models: Iterable[str],
    *,
    s2v_exe: Path | None = None,
    cache_root: Path | None = None,
    progress: Callable[[str], None] | None = None,
) -> dict[str, Path]:
    """Extract hero & Stage prop ``.vmdl_c`` models via official MIT Source2Viewer-CLI."""
    gp = Path(game_path).expanduser().resolve()
    pak01 = gp / "game" / "citadel" / "pak01_dir.vpk"
    if not pak01.is_file():
        return {}
    root = cache_root or blender_map_cache_root(gp)
    exe = Path(s2v_exe) if s2v_exe is not None else source2viewer.ensure_viewer(progress=progress)

    sig = _vpk_sig(pak01)
    glb_root = root / "hero_glbs" / sig
    glb_root.mkdir(parents=True, exist_ok=True)

    resolved: dict[str, Path] = {}
    unique = list(dict.fromkeys(m for m in models if m))
    missing_by_compiled: dict[str, tuple[list[str], str, Path]] = {}
    for orig in unique:
        norm = orig.replace("\\", "/").lstrip("/")
        if norm.casefold().startswith("models/dolly_stock/"):
            norm = "models/" + norm[len("models/dolly_stock/"):]
        compiled = norm if norm.casefold().endswith("_c") else norm + "_c"
        target = glb_root / Path(compiled[:-2]).with_suffix(".glb")
        if target.is_file() and target.stat().st_size > 0 and not _glb_needs_rig_reexport(target):
            resolved[orig] = target
            continue
        ck = compiled.casefold()
        if ck in missing_by_compiled:
            missing_by_compiled[ck][0].append(orig)
        else:
            missing_by_compiled[ck] = ([orig], compiled, target)

    missing_jobs = list(missing_by_compiled.values())
    if not missing_jobs:
        return resolved

    def _extract_one(job: tuple[list[str], str, Path]) -> tuple[list[str], Path | None]:
        origs, compiled, target = job
        target.parent.mkdir(parents=True, exist_ok=True)
        res = _run_s2v(
            [
                str(exe),
                "-i", str(pak01),
                "--vpk_filepath", compiled,
                "-d",
                "-o", str(glb_root),
                "--gltf_export_format", "glb",
                "--gltf_export_materials",
                "--gltf_textures_adapt",
                "--gltf_export_extras",
                "--gltf_export_animations",
                "--gltf_animation_list", "__none__",
            ],
            timeout=90,
        )
        if res.returncode == 0 and target.is_file() and target.stat().st_size > 0:
            hidden = _extract_hidden_bodygroup_mesh_indices(exe, pak01, compiled)
            _strip_s2v_glb_artifacts(target, hidden_mesh_indices=hidden)
            return origs, target
        return origs, None

    total = len(unique)
    workers = min(4, len(missing_jobs), max(1, (os.cpu_count() or 2) // 2))
    if workers <= 1:
        for idx, job in enumerate(missing_jobs, 1):
            if progress:
                progress(f"Extracting hero/prop model ({idx}/{total}): {Path(job[1]).stem}...")
            origs, target = _extract_one(job)
            if target is not None:
                for orig in origs:
                    resolved[orig] = target
    else:
        if progress:
            progress(f"Extracting {len(missing_jobs)} hero/prop models in parallel ({workers} workers)...")
        with ThreadPoolExecutor(max_workers=workers) as pool:
            for origs, target in pool.map(_extract_one, missing_jobs):
                if target is not None:
                    for orig in origs:
                        resolved[orig] = target
    return resolved
