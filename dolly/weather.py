"""Weather settings: per-shot presets for the native wind-fluid weather pass.

Preset ids are protocol-stable: append only, never reorder. The native engine
mirrors the order in ``native/include/dolly_weather_state.hpp`` and tests
assert the two stay in step, including the wire block layout.

A preset is a recipe (atmosphere volume, precipitation, wind and surface
coating). Choosing a preset fills every setting from its defaults; the shot
then stores the resolved values, so a later change to a preset's defaults
never alters a saved shot.

Wind direction uses the game's yaw convention: the direction the wind blows
toward, in degrees, with 0 along world +X and 90 along world +Y.
"""
from __future__ import annotations

import hashlib
import math
import os
import re
import struct
from dataclasses import dataclass, replace
from pathlib import Path
from typing import Any

WEATHER_PRESETS = (
    ("off", "Off", "No weather."),
    ("light_snow", "Light snow", "Soft snowfall drifting on a light breeze."),
    ("blizzard", "Blizzard", "Dense snow, drifting ground haze and strong gusts."),
    ("rain_storm", "Rain storm", "Wind-driven rain with wet surfaces."),
    ("sandstorm", "Sandstorm", "Sand lifted and carried through the streets."),
    ("dust_haze", "Dust haze", "Thin, high dust in a steady wind."),
    ("ground_fog", "Ground fog", "A dense, floor-hugging fog blanket."),
    ("ash", "Ash", "Falling ash and embers."),
)
WEATHER_IDS = tuple(item[0] for item in WEATHER_PRESETS)
WEATHER_LABELS = {item[0]: item[1] for item in WEATHER_PRESETS}
WEATHER_LABEL_TO_ID = {item[1]: item[0] for item in WEATHER_PRESETS}
WEATHER_DEFAULT = "off"

WEATHER_QUALITIES = (
    ("standard", "Standard"),
    ("high", "High"),
)
WEATHER_QUALITY_IDS = tuple(item[0] for item in WEATHER_QUALITIES)
WEATHER_QUALITY_LABELS = {item[0]: item[1] for item in WEATHER_QUALITIES}
WEATHER_QUALITY_LABEL_TO_ID = {item[1]: item[0] for item in WEATHER_QUALITIES}
WEATHER_QUALITY_DEFAULT = "standard"

INTENSITY_MIN, INTENSITY_MAX = 0.1, 3.0
WIND_SPEED_MIN, WIND_SPEED_MAX = 0.0, 900.0
GUSTS_MIN, GUSTS_MAX = 0.0, 2.5
COATING_MIN, COATING_MAX = 0.0, 1.0
HEIGHT_CEILING_MIN, HEIGHT_CEILING_MAX = 32.0, 800.0
# Seconds from the shot start for the surface coating to settle; 0 = already settled.
BUILD_UP_MIN, BUILD_UP_MAX = 0.0, 600.0
# Precipitation look: flake size and density multipliers.
FLAKE_SIZE_MIN, FLAKE_SIZE_MAX = 0.25, 3.0
DENSITY_MIN, DENSITY_MAX = 0.1, 4.0

# Preset defaults: wind speed (units/s), gusts, coating, height ceiling (units).
# Keep in step with kPresetDefaults in native/include/dolly_weather_state.hpp.
_PRESET_DEFAULTS = {
    "off": (180.0, 1.0, 0.0, 180.0),
    "light_snow": (90.0, 0.5, 0.35, 260.0),
    "blizzard": (420.0, 1.4, 0.7, 320.0),
    "rain_storm": (260.0, 1.1, 0.6, 140.0),
    "sandstorm": (380.0, 1.25, 0.35, 220.0),
    "dust_haze": (140.0, 0.6, 0.15, 320.0),
    "ground_fog": (45.0, 0.25, 0.1, 120.0),
    "ash": (120.0, 0.7, 0.3, 240.0),
}
WIND_DIRECTION_DEFAULT = 30.0

# Retired game-particle presets and the weather that replaces each. Particle
# ids are protocol-stable, so these entries stay readable forever; the switch
# that applies this mapping on load lands with the live weather pass.
LEGACY_PARTICLE_WEATHER = {
    "snow_flakes": "light_snow",
    "snow_long_fall": "light_snow",
    "snow_heavy": "blizzard",
    "snow_machine": "light_snow",
    "rain": "rain_storm",
}

# Wire block shared with the native helper (little-endian, packed), published
# seqlocked in the shared mapping: magic at 0, sequence at 8, ABI at 12.
WIRE_OFFSET = 2 * 1024 * 1024 + 24480
WIRE_MAGIC = b"DLYWTHR1"
WIRE_ABI = 1
WIRE_FORMAT = "<8sIIII7f32si2f"
WIRE_BYTES = struct.calcsize(WIRE_FORMAT)
WIRE_FLAG_HERO_WAKES = 1
WIRE_FLAG_INCLUDE_IN_EFFECTS = 2
WIRE_FLAG_HERO_TRACKS = 4
WIRE_FLAG_HIGH_QUALITY = 8
# Presets whose ground cover takes hero tracks (snow, sand, dust and ash).
TRACK_PRESETS = ("light_snow", "blizzard", "sandstorm", "dust_haze", "ash")

# Lens rain: water on the camera lens while the shot's weather rains. Its controls
# ride with the weather (they only matter with rain) but use their own block, since
# the weather block fills its slot. Mirrors native/include/dolly_lens_rain_runtime.hpp.
LENS_AMOUNT_MIN, LENS_AMOUNT_MAX = 0.0, 1.0
LENS_SIZE_MIN, LENS_SIZE_MAX = 0.3, 3.0
LENS_SLIDE_MIN, LENS_SLIDE_MAX = 0.0, 2.0
LENS_TRAILS_MIN, LENS_TRAILS_MAX = 0.0, 1.0
LENS_REFRACTION_MIN, LENS_REFRACTION_MAX = 0.0, 2.0
LENS_SOFTNESS_MIN, LENS_SOFTNESS_MAX = 0.0, 1.0
# Field: (low, high, default).
LENS_RANGES = {
    "lens_amount": (LENS_AMOUNT_MIN, LENS_AMOUNT_MAX, 0.35),
    "lens_size": (LENS_SIZE_MIN, LENS_SIZE_MAX, 1.0),
    "lens_slide": (LENS_SLIDE_MIN, LENS_SLIDE_MAX, 1.0),
    "lens_trails": (LENS_TRAILS_MIN, LENS_TRAILS_MAX, 0.35),
    "lens_refraction": (LENS_REFRACTION_MIN, LENS_REFRACTION_MAX, 0.75),
    "lens_softness": (LENS_SOFTNESS_MIN, LENS_SOFTNESS_MAX, 0.5),
}
LENS_WIRE_OFFSET = 2 * 1024 * 1024 + 59392
LENS_WIRE_MAGIC = b"DLYLENS1"
LENS_WIRE_ABI = 1
LENS_WIRE_FORMAT = "<8sIIIi6f"
LENS_WIRE_BYTES = struct.calcsize(LENS_WIRE_FORMAT)
LENS_WIRE_FLAG_ENABLED = 1
# Lens rain ABI 2 appends the surface extras (8 bytes, still inside the 64-byte slot
# before the hero trails block): the lens Motion reaction and the env pass's Wet
# ground. A shot that leaves both at 0 keeps publishing the exact ABI 1 block.
LENS_WIRE_ABI_EXTRAS = 2
LENS_WIRE_FORMAT_EXTRAS = "<8sIIIi8f"
LENS_WIRE_BYTES_EXTRAS = struct.calcsize(LENS_WIRE_FORMAT_EXTRAS)
# Lens "Motion reaction": how much camera speed and turns move the drops (0 = the
# legacy lens, which ignores camera motion so re-renders match).
LENS_MOTION_MIN, LENS_MOTION_MAX = 0.0, 1.0
# Wet ground: darkened, glossy ground with puddles and hero footstep ripples
# (0 = off, the legacy env pass).
WET_GROUND_MIN, WET_GROUND_MAX = 0.0, 1.0
# Surface extras and their (low, high) ranges, in wire order. Each is written to the
# saved JSON only while above 0, so older shots keep their bytes.
SURFACE_RANGES = {
    "lens_motion_reaction": (LENS_MOTION_MIN, LENS_MOTION_MAX),
    "wet_ground": (WET_GROUND_MIN, WET_GROUND_MAX),
}

# Hero tracks: the editor names the open replay's track store and the shot's time window.
# The game fills the store whenever the replay plays and draws the window's tracks from it.
TRAILS_WIRE_OFFSET = 2 * 1024 * 1024 + 59456
TRAILS_WIRE_MAGIC = b"DLYTRLS2"
TRAILS_WIRE_ABI = 2
TRAILS_PATH_BYTES = 240
TRAILS_REPLAY_BYTES = 128
TRAILS_WIRE_FORMAT = f"<8sIIIIdd{TRAILS_PATH_BYTES}s{TRAILS_REPLAY_BYTES}s"
TRAILS_WIRE_BYTES = struct.calcsize(TRAILS_WIRE_FORMAT)
TRAILS_FLAG_STORE = 1
# The store file (beside the map grids, never in the replay): seen time ranges, hero
# positions on a fixed 1/15 s grid of replay time, then chess-piece positions (v3).
TRACK_STORE_MAGIC_V2 = b"DLYTRK02"
TRACK_STORE_MAGIC = b"DLYTRK03"
TRACK_STEP = 1.0 / 15.0
TRACK_CELL_FORMAT = "<iI3f"

# Atmosphere: an RGBA fog layer and a swapped sky, saved with the weather but independent
# of its preset (both work with the weather Off). Every default is a no-op: a shot that
# never touches them renders, saves and publishes exactly as before. Mirrors
# native/include/dolly_atmosphere.hpp.
FOG_COLOR_DEFAULT = (0.72, 0.78, 0.86)
FOG_ALPHA_MIN, FOG_ALPHA_MAX = 0.0, 1.0
FOG_START_MIN, FOG_START_MAX = 0.0, 20000.0
FOG_END_MIN, FOG_END_MAX = 100.0, 40000.0
FOG_START_DEFAULT, FOG_END_DEFAULT = 200.0, 4000.0
SKY_YAW_MIN, SKY_YAW_MAX = 0.0, 360.0
SKY_EXPOSURE_MIN, SKY_EXPOSURE_MAX = 0.1, 4.0
SKY_TINT_DEFAULT = (1.0, 1.0, 1.0)
SKY_DEFAULT = "off"
SKY_CUSTOM = "custom"
# Atmosphere fields and their defaults, in JSON order. Each is written only when it differs
# from its default, so saved shots keep their bytes.
ATMOSPHERE_DEFAULTS = {
    "fog_color": FOG_COLOR_DEFAULT, "fog_alpha": 0.0,
    "fog_start": FOG_START_DEFAULT, "fog_end": FOG_END_DEFAULT,
    "fog_clear_indoors": False,
    "sky": SKY_DEFAULT, "sky_path": "", "sky_yaw": 0.0, "sky_exposure": 1.0,
    "sky_tint": SKY_TINT_DEFAULT,
}
FOG_FIELDS = ("fog_color", "fog_alpha", "fog_start", "fog_end", "fog_clear_indoors")
SKY_FIELDS = ("sky", "sky_path", "sky_yaw", "sky_exposure", "sky_tint")
# The block sits in the mapping tail after the cinematography block (DLYCINE1 ends at
# 2 MiB + 60204) and before the scene sandbox page at 2 MiB + 61440. The weather block
# (DLYWTHR1) fills its own slot exactly, so the atmosphere rides in this one, the way
# lens rain does; DLYWTHR1 and its ABI are unchanged.
ATMO_WIRE_OFFSET = 2 * 1024 * 1024 + 60416
ATMO_WIRE_MAGIC = b"DLYATMO1"
ATMO_WIRE_ABI = 1
ATMO_PATH_BYTES = 520
ATMO_WIRE_FORMAT = f"<8sIIIII4f2f2f{ATMO_PATH_BYTES}s"
ATMO_WIRE_BYTES = struct.calcsize(ATMO_WIRE_FORMAT)
ATMO_FLAG_FOG = 1
ATMO_FLAG_SKY = 2
ATMO_FLAG_CLEAR_INDOORS = 4
# Optional atmosphere extras (sky_tint RGB) right after DLYATMO1 (ends 60996),
# well before the scene sandbox page at 61440.
ATMO_EXT_WIRE_OFFSET = 2 * 1024 * 1024 + 61008
ATMO_EXT_WIRE_MAGIC = b"DLYATMX1"
ATMO_EXT_WIRE_ABI = 1
ATMO_EXT_WIRE_FORMAT = "<8sII3f"
ATMO_EXT_WIRE_BYTES = struct.calcsize(ATMO_EXT_WIRE_FORMAT)
# Sky kinds on the wire.
ATMO_SKY_OFF, ATMO_SKY_PROCEDURAL, ATMO_SKY_STOCK, ATMO_SKY_CUSTOM = 0, 1, 2, 3


def _number(value: Any, name: str, low: float, high: float) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"Weather {name} must be a number")
    number = float(value)
    if not math.isfinite(number) or not low <= number <= high:
        raise ValueError(f"Weather {name} must be between {low:g} and {high:g}")
    return number


@dataclass(frozen=True)
class WeatherSettings:
    preset: str = WEATHER_DEFAULT
    intensity: float = 1.0
    wind_direction: float = WIND_DIRECTION_DEFAULT
    wind_speed: float = _PRESET_DEFAULTS[WEATHER_DEFAULT][0]
    gusts: float = _PRESET_DEFAULTS[WEATHER_DEFAULT][1]
    coating: float = _PRESET_DEFAULTS[WEATHER_DEFAULT][2]
    height_ceiling: float = _PRESET_DEFAULTS[WEATHER_DEFAULT][3]
    build_up: float = 0.0
    flake_size: float = 1.0
    density: float = 1.0
    hero_wakes: bool = True
    include_in_effects: bool = True
    lens_rain: bool = False
    hero_tracks: bool = True
    quality: str = WEATHER_QUALITY_DEFAULT
    lens_amount: float = LENS_RANGES["lens_amount"][2]
    lens_size: float = LENS_RANGES["lens_size"][2]
    lens_slide: float = LENS_RANGES["lens_slide"][2]
    lens_trails: float = LENS_RANGES["lens_trails"][2]
    lens_refraction: float = LENS_RANGES["lens_refraction"][2]
    lens_softness: float = LENS_RANGES["lens_softness"][2]
    lens_motion_reaction: float = 0.0
    wet_ground: float = 0.0
    fog_color: tuple = FOG_COLOR_DEFAULT
    fog_alpha: float = 0.0
    fog_start: float = FOG_START_DEFAULT
    fog_end: float = FOG_END_DEFAULT
    fog_clear_indoors: bool = False
    sky: str = SKY_DEFAULT
    sky_path: str = ""
    sky_yaw: float = 0.0
    sky_exposure: float = 1.0
    sky_tint: tuple = SKY_TINT_DEFAULT

    @property
    def fog_on(self) -> bool:
        """Whether the RGBA fog layer draws (any opacity above zero)."""
        return self.fog_alpha > 0.0

    @property
    def sky_on(self) -> bool:
        """Whether the sky is swapped (a custom sky needs its image)."""
        return self.sky != SKY_DEFAULT and (self.sky != SKY_CUSTOM or bool(self.sky_path))

    @property
    def atmosphere_used(self) -> bool:
        """Whether any atmosphere field differs from its default (it is then saved)."""
        return any(getattr(self, name) != default
                   for name, default in ATMOSPHERE_DEFAULTS.items())

    @property
    def lens_used(self) -> bool:
        """Whether Lens Rain is on or any lens control (the Motion reaction
        included) differs from its default; the weather block is then saved
        even with the preset off, so the lens settings survive a save."""
        return (self.lens_rain or self.lens_motion_reaction > 0.0
                or any(getattr(self, name) != default
                       for name, (_low, _high, default) in LENS_RANGES.items()))

    @property
    def tracks_shown(self) -> bool:
        """Whether this weather draws hero tracks (a ground-cover preset with coating, or wet ground)."""
        return self.hero_tracks and ((self.preset in TRACK_PRESETS and self.coating > 0.0)
                                     or self.wet_ground > 0.0)

    @property
    def enabled(self) -> bool:
        return self.preset != "off"

    def validate(self) -> None:
        if self.preset not in WEATHER_IDS:
            raise ValueError("Choose a weather preset from the library")
        _number(self.intensity, "intensity", INTENSITY_MIN, INTENSITY_MAX)
        _number(self.wind_direction, "wind direction", 0.0, 360.0)
        _number(self.wind_speed, "wind speed", WIND_SPEED_MIN, WIND_SPEED_MAX)
        _number(self.gusts, "gusts", GUSTS_MIN, GUSTS_MAX)
        _number(self.coating, "coating", COATING_MIN, COATING_MAX)
        _number(self.height_ceiling, "height ceiling", HEIGHT_CEILING_MIN, HEIGHT_CEILING_MAX)
        _number(self.build_up, "build-up", BUILD_UP_MIN, BUILD_UP_MAX)
        _number(self.flake_size, "flake size", FLAKE_SIZE_MIN, FLAKE_SIZE_MAX)
        _number(self.density, "density", DENSITY_MIN, DENSITY_MAX)
        for name in ("hero_wakes", "include_in_effects", "lens_rain", "hero_tracks"):
            if not isinstance(getattr(self, name), bool):
                raise ValueError(f"Weather {name.replace('_', ' ')} must be true or false")
        if not isinstance(self.quality, str) or self.quality not in WEATHER_QUALITY_IDS:
            raise ValueError("Weather quality must be standard or high")
        for name, (low, high, _default) in LENS_RANGES.items():
            _number(getattr(self, name), name.replace("_", " "), low, high)
        for name, (low, high) in SURFACE_RANGES.items():
            _number(getattr(self, name), name.replace("_", " "), low, high)
        self._validate_atmosphere()

    @property
    def surface_extras(self) -> bool:
        """Whether the lens Motion reaction or Wet ground is on (ABI 2 lens block)."""
        return any(getattr(self, name) > 0.0 for name in SURFACE_RANGES)

    def _validate_atmosphere(self) -> None:
        color = self.fog_color
        if not isinstance(color, tuple) or len(color) != 3:
            raise ValueError("Fog colour must be three numbers")
        for channel in color:
            _number(channel, "fog colour", 0.0, 1.0)
        _number(self.fog_alpha, "fog opacity", FOG_ALPHA_MIN, FOG_ALPHA_MAX)
        start = _number(self.fog_start, "fog start", FOG_START_MIN, FOG_START_MAX)
        end = _number(self.fog_end, "fog end", FOG_END_MIN, FOG_END_MAX)
        if end <= start:
            raise ValueError("Fog end must be farther than fog start")
        from .skybox import SKY_IDS, validate_custom_path
        if not isinstance(self.sky, str) or self.sky not in SKY_IDS:
            raise ValueError("Choose a sky from the list")
        if not isinstance(self.sky_path, str):
            raise ValueError("Sky image path must be text")
        if self.sky_path:
            validate_custom_path(self.sky_path)
        _number(self.sky_yaw, "sky yaw", SKY_YAW_MIN, SKY_YAW_MAX)
        _number(self.sky_exposure, "sky exposure", SKY_EXPOSURE_MIN, SKY_EXPOSURE_MAX)
        if type(self.fog_clear_indoors) is not bool:
            raise ValueError("Clear indoors fog must be true or false")
        tint = self.sky_tint
        if not isinstance(tint, tuple) or len(tint) != 3:
            raise ValueError("Sky tint must be three numbers")
        for channel in tint:
            _number(channel, "sky tint", 0.0, 1.0)

    def with_fog_reset(self) -> "WeatherSettings":
        """The fog layer back to its defaults (off)."""
        return replace(self, **{name: ATMOSPHERE_DEFAULTS[name] for name in FOG_FIELDS})

    def with_sky_reset(self) -> "WeatherSettings":
        """The map's own sky again, with the yaw and exposure at their defaults."""
        return replace(self, **{name: ATMOSPHERE_DEFAULTS[name] for name in SKY_FIELDS})

    def with_preset(self, preset: str) -> "WeatherSettings":
        """The preset's defaults, keeping intensity, direction and the toggles."""
        if preset not in WEATHER_IDS:
            raise ValueError("Choose a weather preset from the library")
        speed, gusts, coating, ceiling = _PRESET_DEFAULTS[preset]
        return replace(self, preset=preset, wind_speed=speed, gusts=gusts, coating=coating,
                       height_ceiling=ceiling)

    def to_dict(self) -> dict[str, Any]:
        self.validate()
        return {"preset": self.preset, "intensity": self.intensity,
                "wind_direction": self.wind_direction, "wind_speed": self.wind_speed,
                "gusts": self.gusts, "coating": self.coating,
                "height_ceiling": self.height_ceiling, "build_up": self.build_up,
                "flake_size": self.flake_size, "density": self.density,
                "hero_wakes": self.hero_wakes,
                "include_in_effects": self.include_in_effects,
                "lens_rain": self.lens_rain,
                "hero_tracks": self.hero_tracks,
                "quality": self.quality,
                **{name: getattr(self, name) for name in LENS_RANGES},
                **{name: getattr(self, name) for name in SURFACE_RANGES
                   if getattr(self, name) > 0.0},
                **self._atmosphere_dict()}

    def _atmosphere_dict(self) -> dict[str, Any]:
        out: dict[str, Any] = {}
        for name, default in ATMOSPHERE_DEFAULTS.items():
            value = getattr(self, name)
            if value != default:
                out[name] = list(value) if name in ("fog_color", "sky_tint") else value
        return out

    @classmethod
    def from_dict(cls, value: Any) -> "WeatherSettings":
        if not isinstance(value, dict):
            raise ValueError("Weather must be an object")
        fields = ("preset", "intensity", "wind_direction", "wind_speed", "gusts", "coating",
                  "height_ceiling", "build_up", "flake_size", "density", "hero_wakes",
                  "include_in_effects")
        # Lens rain, hero tracks and quality came after the first weather shots: optional.
        # The atmosphere (fog layer and sky) came later still, and is written only when used.
        optional = ("lens_rain", "hero_tracks", "quality") + tuple(LENS_RANGES) \
            + tuple(SURFACE_RANGES) + tuple(ATMOSPHERE_DEFAULTS)
        unknown = sorted(set(value) - set(fields) - set(optional))
        if unknown:
            raise ValueError(f"Unknown weather field: {unknown[0]}")
        missing = [name for name in fields if name not in value]
        if missing:
            raise ValueError(f"Weather is missing required field: {missing[0]}")
        numbers = {name: value[name] for name in fields[1:10]}
        numbers.update({name: value[name] for name in LENS_RANGES if name in value})
        numbers.update({name: value[name] for name in SURFACE_RANGES if name in value})
        for name, number in numbers.items():
            if isinstance(number, bool) or not isinstance(number, (int, float)):
                raise ValueError(f"Weather {name.replace('_', ' ')} must be a number")
        switches = {name: value[name] for name in ("lens_rain", "hero_tracks") if name in value}
        quality = value.get("quality", WEATHER_QUALITY_DEFAULT)
        atmosphere = _atmosphere_from_dict(value)
        settings = cls(preset=value["preset"], hero_wakes=value["hero_wakes"],
                       include_in_effects=value["include_in_effects"], quality=quality, **switches,
                       **{name: float(number) for name, number in numbers.items()}, **atmosphere)
        settings.validate()
        return settings

    def pack_wire(self, sequence: int, map_name: str = "", start_tick: int = 0) -> bytes:
        """The native wire block; ``sequence`` lets the helper see a new value.

        ``map_name`` comes from the replay header (the helper bakes that map's
        collision grid) and ``start_tick`` is the shot start, where coating build-up
        begins.
        """
        self.validate()
        flags = ((WIRE_FLAG_HERO_WAKES if self.hero_wakes else 0) |
                 (WIRE_FLAG_INCLUDE_IN_EFFECTS if self.include_in_effects else 0) |
                 (WIRE_FLAG_HERO_TRACKS if self.hero_tracks else 0) |
                 (WIRE_FLAG_HIGH_QUALITY if self.quality == "high" else 0))
        name = map_name.encode("ascii") if map_name else b""
        if len(name) > 31 or not re.fullmatch(rb"[a-z0-9_]*", name):
            name = b""  # the helper ignores a name it cannot use
        if isinstance(start_tick, bool) or not isinstance(start_tick, int) \
                or not 0 <= start_tick <= 0x7fffffff:
            raise ValueError("Weather start tick must be a nonnegative integer")
        return struct.pack(WIRE_FORMAT, WIRE_MAGIC, sequence & 0xffffffff, WIRE_ABI,
                           WEATHER_IDS.index(self.preset), flags, self.intensity,
                           self.wind_direction, self.wind_speed, self.gusts, self.coating,
                           self.height_ceiling, self.build_up, name, start_tick,
                           self.flake_size, self.density)

    def pack_lens_wire(self, sequence: int, start_tick: int = 0) -> bytes:
        """The native lens rain block. ``start_tick`` seeds the shot's drops.

        With the lens Motion reaction or Wet ground above 0 the block is ABI 2
        (``LENS_WIRE_FORMAT_EXTRAS``, both values appended); otherwise it is the
        exact ABI 1 block older builds published.
        """
        self.validate()
        if isinstance(start_tick, bool) or not isinstance(start_tick, int) \
                or not 0 <= start_tick <= 0x7fffffff:
            raise ValueError("Weather start tick must be a nonnegative integer")
        flags = LENS_WIRE_FLAG_ENABLED if self.lens_rain else 0
        looks = tuple(getattr(self, name) for name in LENS_RANGES)
        if self.surface_extras:
            return struct.pack(LENS_WIRE_FORMAT_EXTRAS, LENS_WIRE_MAGIC, sequence & 0xffffffff,
                               LENS_WIRE_ABI_EXTRAS, flags, start_tick, *looks,
                               *(getattr(self, name) for name in SURFACE_RANGES))
        return struct.pack(LENS_WIRE_FORMAT, LENS_WIRE_MAGIC, sequence & 0xffffffff, LENS_WIRE_ABI,
                           flags, start_tick, *looks)


    def pack_atmosphere_wire(self, sequence: int, sky_file: str = "") -> bytes:
        """The native atmosphere block (fog layer and sky).

        ``sky_file`` is the image the game loads: the stock sky's cache file
        (skybox.stock_cache_path) or the custom image; procedural skies need none.
        """
        self.validate()
        from .skybox import sky_wire_choice
        kind, index = sky_wire_choice(self.sky) if self.sky_on else (ATMO_SKY_OFF, 0)
        path = b""
        if kind in (ATMO_SKY_STOCK, ATMO_SKY_CUSTOM):
            path = str(sky_file or "").encode("utf-8")
            if not path or len(path) >= ATMO_PATH_BYTES or 0 in path:
                # No file yet (a stock cache still building) or one the game cannot
                # open: it keeps the map's sky and still draws the fog.
                kind, index, path = ATMO_SKY_OFF, 0, b""
        flags = ((ATMO_FLAG_FOG if self.fog_on else 0) |
                 (ATMO_FLAG_SKY if kind != ATMO_SKY_OFF else 0) |
                 (ATMO_FLAG_CLEAR_INDOORS if self.fog_clear_indoors else 0))
        return struct.pack(ATMO_WIRE_FORMAT, ATMO_WIRE_MAGIC, sequence & 0xffffffff,
                           ATMO_WIRE_ABI, flags, kind, index, *self.fog_color, self.fog_alpha,
                           self.fog_start, self.fog_end, self.sky_yaw, self.sky_exposure, path)

    def pack_atmosphere_ext_wire(self, sequence: int) -> bytes:
        """Optional atmosphere extras block (DLYATMX1: sky_tint RGB)."""
        self.validate()
        return struct.pack(ATMO_EXT_WIRE_FORMAT, ATMO_EXT_WIRE_MAGIC, sequence & 0xffffffff,
                           ATMO_EXT_WIRE_ABI, *self.sky_tint)


def _atmosphere_from_dict(value: dict) -> dict[str, Any]:
    out: dict[str, Any] = {}
    if "fog_color" in value:
        color = value["fog_color"]
        if not isinstance(color, list) or len(color) != 3 or any(
                isinstance(c, bool) or not isinstance(c, (int, float)) for c in color):
            raise ValueError("Fog colour must be three numbers")
        out["fog_color"] = tuple(float(c) for c in color)
    for name in ("fog_alpha", "fog_start", "fog_end", "sky_yaw", "sky_exposure"):
        if name in value:
            number = value[name]
            if isinstance(number, bool) or not isinstance(number, (int, float)):
                raise ValueError(f"Weather {name.replace('_', ' ')} must be a number")
            out[name] = float(number)
    for name in ("sky", "sky_path"):
        if name in value:
            if not isinstance(value[name], str):
                raise ValueError(f"Weather {name.replace('_', ' ')} must be text")
            out[name] = value[name]
    if "fog_clear_indoors" in value:
        if type(value["fog_clear_indoors"]) is not bool:
            raise ValueError("Clear indoors fog must be true or false")
        out["fog_clear_indoors"] = value["fog_clear_indoors"]
    if "sky_tint" in value:
        tint = value["sky_tint"]
        if not isinstance(tint, list) or len(tint) != 3 or any(
                isinstance(c, bool) or not isinstance(c, (int, float)) for c in tint):
            raise ValueError("Sky tint must be three numbers")
        out["sky_tint"] = tuple(float(c) for c in tint)
    return out


WEATHER_OFF = WeatherSettings()


def preset_settings(preset: str) -> WeatherSettings:
    """A fresh preset at its defaults."""
    return WEATHER_OFF.with_preset(preset)


def legacy_particle_weather(particle_preset: str, intensity: float) -> WeatherSettings | None:
    """The weather that replaces a retired particle preset, or None to keep it."""
    preset = LEGACY_PARTICLE_WEATHER.get(particle_preset)
    if preset is None:
        return None
    level = min(max(float(intensity), INTENSITY_MIN), INTENSITY_MAX)
    return replace(preset_settings(preset), intensity=level)


def preset_label(preset: str) -> str:
    return WEATHER_LABELS.get(preset, preset)


def pack_trails_wire(sequence: int, *, store_path: str = "", window_start: float = 0.0,
                     window_end: float = 0.0, replay: str = "") -> bytes:
    """The native hero tracks block: the open replay's track store (empty: none), the replay
    it belongs to (the game keeps and draws tracks only while it plays that replay) and the
    shot's replay time window [window_start, window_end] in seconds."""
    data = str(store_path).encode("utf-8") if store_path else b""
    if len(data) >= TRAILS_PATH_BYTES or 0 in data:
        raise ValueError("The hero track store path is too long for the game to open")
    name = Path(str(replay)).name.encode("utf-8") if replay else b""
    if len(name) >= TRAILS_REPLAY_BYTES or 0 in name or (data and not name):
        raise ValueError("The hero track store needs its replay's file name")
    start, end = float(window_start), float(window_end)
    if not (math.isfinite(start) and math.isfinite(end)) or end < start:
        raise ValueError("The hero track window must run forwards")
    flags = TRAILS_FLAG_STORE if data else 0
    return struct.pack(TRAILS_WIRE_FORMAT, TRAILS_WIRE_MAGIC, sequence & 0xffffffff,
                       TRAILS_WIRE_ABI, flags, 0, start, end, data, name)


def hero_paths_directory() -> Path:
    """Where hero track stores are kept, beside the game's map grids."""
    base = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
    return Path(base) / "DeadlockDolly" / "hero-paths"


def hero_track_store(replay: str) -> Path:
    """The track store of one replay (a separate file; the replay is never changed)."""
    digest = hashlib.sha256(str(replay).encode("utf-8")).hexdigest()[:16]
    return hero_paths_directory() / f"{digest}.tracks"


def read_track_store(path: Path) -> tuple[list[tuple[float, float]],
                                          list[tuple[int, int, float, float, float]]]:
    """A track store's seen time ranges and its hero cells (grid, hero slot, x, y, z).

    Accepts both DLYTRK02 (heroes only) and DLYTRK03 (heroes + chess pieces)."""
    seen, heroes, _pieces = read_track_store_all(path)
    return seen, heroes


def read_track_store_all(path: Path) -> tuple[list[tuple[float, float]],
                                              list[tuple[int, int, float, float, float]],
                                              list[tuple[int, int, float, float, float]]]:
    """A track store's seen time ranges, hero cells, and chess-piece cells."""
    data = Path(path).read_bytes()
    if len(data) < 16 or data[:8] not in (TRACK_STORE_MAGIC_V2, TRACK_STORE_MAGIC):
        raise ValueError("Not a hero track store")
    magic = data[:8]
    cells, ranges = struct.unpack_from("<II", data, 8)
    size = struct.calcsize(TRACK_CELL_FORMAT)
    hero_end = 16 + ranges * 16 + cells * size
    if magic == TRACK_STORE_MAGIC_V2:
        if len(data) != hero_end:
            raise ValueError("The hero track store is truncated")
        piece_cells = []
    else:
        if len(data) < hero_end + 4:
            raise ValueError("The hero track store is truncated")
        piece_count = struct.unpack_from("<I", data, hero_end)[0]
        if len(data) != hero_end + 4 + piece_count * size:
            raise ValueError("The hero track store is truncated")
        piece_base = hero_end + 4
        piece_cells = [struct.unpack_from(TRACK_CELL_FORMAT, data, piece_base + i * size)
                       for i in range(piece_count)]
    seen = [struct.unpack_from("<dd", data, 16 + i * 16) for i in range(ranges)]
    base = 16 + ranges * 16
    hero_cells = [struct.unpack_from(TRACK_CELL_FORMAT, data, base + i * size)
                  for i in range(cells)]
    return seen, hero_cells, piece_cells


def track_ranges(path: Path) -> list[tuple[float, float]]:
    """Only the seen time ranges of a track store (none for a missing or bad file)."""
    try:
        with open(path, "rb") as stream:
            head = stream.read(16)
            if len(head) < 16 or head[:8] not in (TRACK_STORE_MAGIC_V2, TRACK_STORE_MAGIC):
                return []
            ranges = struct.unpack_from("<I", head, 12)[0]
            body = stream.read(ranges * 16)
        if len(body) != ranges * 16:
            return []
        return [struct.unpack_from("<dd", body, i * 16) for i in range(ranges)]
    except OSError:
        return []


def track_coverage(ranges, start: float, end: float) -> float:
    """How much of [start, end] the seen ranges cover (0..1); within half a second counts as
    all (playback stops just short of a shot's end)."""
    if end <= start:
        return 1.0
    covered = sum(max(0.0, min(b, end) - max(a, start)) for a, b in ranges)
    return 1.0 if covered >= (end - start) - 0.5 else covered / (end - start)


def track_covered_until(ranges, start: float) -> float:
    """The end of the seen range running on from ``start`` (``start`` when none does)."""
    until = start
    for a, b in sorted(ranges):
        if a <= until + TRACK_STEP and b > until:
            until = b
    return until


