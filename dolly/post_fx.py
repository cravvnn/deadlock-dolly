"""Shot Post-FX: the colour LUT, film halation, anamorphic flare with lens
dirt, lens warp, film grain and vignette that the game overlay draws after
lens rain (native/include/dolly_post_fx_wire.hpp, DLYPFX01).

One ``PostFx`` per shot. The saved form is the optional ``"post_fx"`` object of
a project (``to_dict`` / ``from_dict``); a shot without it is all off. The wire
form (``pack_wire`` / ``unpack_wire``) mirrors the native header field for field
and is published into the tail of the Anim waveform page.

Custom LUTs are 3D ``.cube`` files copied into the user LUT folder
(``%LOCALAPPDATA%\\DeadlockDolly\\luts``) by ``import_cube_file``; the shot and
the wire carry only the file's basename, which the native loader resolves
inside that folder and nowhere else.
"""
from __future__ import annotations

from dataclasses import dataclass, fields, replace
import hashlib
import math
import os
from pathlib import Path
import re
import struct
import tempfile
from typing import Any

WIRE_MAGIC = b"DLYPFX01"
WIRE_ABI = 1
WIRE = struct.Struct("<8s5I15f64s")
# kEditorAnimWaveOffset (2,269,184) + 4,352: the unused tail of the 8 KiB Anim
# waveform page, after DLYWAV01 and before the Collab page.
WIRE_OFFSET = 2 * 1024 * 1024 + 172032 + 4352
LUT_FILE_BYTES = 64

# DLYPFX03: Post-FX Optics block (Moustache k1/k2, Glass-Edge CA/softness/rim/
# ring, high-res still warp) placed in DLYCON01 free tail (2,314,240 + 13,088).
OPTICS_WIRE_MAGIC = b"DLYPFX03"
OPTICS_WIRE_ABI = 1
OPTICS_WIRE = struct.Struct("<8s4I26f")
OPTICS_WIRE_OFFSET = 2327328
OPTICS_FLAG_MOUSTACHE = 1 << 0
OPTICS_FLAG_GLASS_EDGE = 1 << 1
OPTICS_FLAG_STILL_WARP = 1 << 2
OPTICS_FLAG_MASK = 0x7
OPTICS_RANGES = {
    "warp_k1": (-0.35, 0.35),
    "warp_k2": (-0.25, 0.25),
    "edge_ca": (0.0, 1.0),
    "edge_softness": (0.0, 1.0),
    "glass_rim": (0.0, 1.0),
    "barrel_ring": (0.0, 1.0),
}

TOGGLES = ("lut_enabled", "halation_enabled", "flare_enabled", "grain_enabled",
           "vignette_enabled", "warp_auto_zoom")
TOGGLE_LABELS = ("Color LUT", "Film halation", "Anamorphic flare", "Film grain", "Vignette",
                 "Warp auto-zoom")
FLAG_WARP_HOLD = 1 << 6
FLAG_MASK = ((1 << len(TOGGLES)) - 1) | FLAG_WARP_HOLD

WARP_MODES = ("off", "fisheye", "panini", "equisolid")
WARP_LABELS = {"off": "Off", "fisheye": "Fisheye", "panini": "Panini", "equisolid": "Equisolid"}

# LUT preset ids in wire order; "custom" reads ``lut_file``.
PRESETS = ("neutral", "print_film_warm", "teal_amber", "bleach_bypass", "cool_nocturne", "custom")
PRESET_LABELS = {"neutral": "Neutral", "print_film_warm": "Print Film Warm",
                 "teal_amber": "Teal & Amber", "bleach_bypass": "Bleach Bypass",
                 "cool_nocturne": "Cool Nocturne", "custom": "Custom .cube"}
PRESET_ALIASES = {"kodak_2383_warm": "print_film_warm"}
CUSTOM_PRESET = PRESETS.index("custom")

# Scalar controls in wire and SetPostFxScalar order: (field, low, high, default).
PARAMS = (
    ("lut_intensity", 0.0, 1.0, 0.85),
    ("halation_amount", 0.0, 1.0, 0.5),
    ("halation_spread", 0.5, 2.0, 1.0),
    ("halation_threshold", 0.2, 0.95, 0.5),
    ("halation_tint", 0.0, 1.0, 0.5),
    ("flare_intensity", 0.0, 1.0, 0.5),
    ("flare_length", 0.25, 2.0, 1.0),
    ("flare_threshold", 0.5, 0.98, 0.86),
    ("flare_tint", 0.0, 1.0, 0.0),
    ("dirt_amount", 0.0, 1.0, 0.4),
    ("warp_strength", 0.0, 1.0, 0.7),
    ("grain_amount", 0.0, 1.0, 0.4),
    ("grain_size", 0.5, 3.0, 1.0),
    ("vignette_amount", 0.0, 1.0, 0.4),
    ("vignette_softness", 0.2, 1.0, 0.65),
)
PARAM_NAMES = tuple(name for name, *_ in PARAMS)
RANGES = {name: (low, high) for name, low, high, _ in PARAMS}
DEFAULTS = {name: default for name, _, _, default in PARAMS}

_GROUPS = {
    "lut": (("enabled", "lut_enabled"), ("preset", "lut_preset"), ("file", "lut_file"),
            ("intensity", "lut_intensity")),
    "halation": (("enabled", "halation_enabled"), ("amount", "halation_amount"),
                 ("spread", "halation_spread"), ("threshold", "halation_threshold"),
                 ("tint", "halation_tint")),
    "flare": (("enabled", "flare_enabled"), ("intensity", "flare_intensity"),
              ("length", "flare_length"), ("threshold", "flare_threshold"),
              ("tint", "flare_tint"), ("dirt", "dirt_amount")),
    "warp": (("mode", "warp_mode"), ("strength", "warp_strength"),
             ("auto_zoom", "warp_auto_zoom")),
    "grain": (("enabled", "grain_enabled"), ("amount", "grain_amount"), ("size", "grain_size")),
    "vignette": (("enabled", "vignette_enabled"), ("amount", "vignette_amount"),
                 ("softness", "vignette_softness")),
}

MAX_CUBE_FILE_BYTES = 16 * 1024 * 1024
LUT_MIN_SIZE, LUT_MAX_SIZE = 2, 65
_HALF_MAX = 65504.0
_RESERVED_STEMS = frozenset({"CON", "PRN", "AUX", "NUL", *(f"COM{i}" for i in range(1, 10)),
                             *(f"LPT{i}" for i in range(1, 10))})
_BAD_NAME_CHARS = set('/\\:*?"<>|')
_NUMBER = re.compile(r"\+?-?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?\Z")
_INTEGER = re.compile(r"-?\d+\Z")


@dataclass(frozen=True)
class PostFx:
    lut_enabled: bool = False
    lut_preset: str = "print_film_warm"
    lut_file: str = ""
    lut_intensity: float = 0.85
    halation_enabled: bool = False
    halation_amount: float = 0.5
    halation_spread: float = 1.0
    halation_threshold: float = 0.5
    halation_tint: float = 0.5
    flare_enabled: bool = False
    flare_intensity: float = 0.5
    flare_length: float = 1.0
    flare_threshold: float = 0.86
    flare_tint: float = 0.0
    dirt_amount: float = 0.4
    warp_mode: str = "off"
    warp_strength: float = 0.7
    warp_auto_zoom: bool = True
    grain_enabled: bool = False
    grain_amount: float = 0.4
    grain_size: float = 1.0
    vignette_enabled: bool = False
    vignette_amount: float = 0.4
    vignette_softness: float = 0.65
    # DLYPFX03 optics fields (default-omitted in to_dict() for v24..v29 compat).
    moustache_enabled: bool = False
    warp_k1: float = 0.0
    warp_k2: float = 0.0
    glass_edge_enabled: bool = False
    edge_ca: float = 0.0
    edge_softness: float = 0.0
    glass_rim: float = 0.0
    barrel_ring: float = 0.0
    still_warp: bool = True

    def validate(self) -> "PostFx":
        for name in TOGGLES:
            if type(getattr(self, name)) is not bool:
                raise ValueError(f"Post-FX {name.replace('_', ' ')} must be on or off")
        for name in ("moustache_enabled", "glass_edge_enabled", "still_warp"):
            if type(getattr(self, name)) is not bool:
                raise ValueError(f"Post-FX {name.replace('_', ' ')} must be on or off")
        for name, low, high, _ in PARAMS:
            value = getattr(self, name)
            if isinstance(value, bool) or not isinstance(value, (int, float)) \
                    or not math.isfinite(value) or not low <= value <= high:
                raise ValueError(f"Post-FX {name.replace('_', ' ')} must be between "
                                 f"{low:g} and {high:g}")
        for name, (low, high) in OPTICS_RANGES.items():
            value = getattr(self, name)
            if isinstance(value, bool) or not isinstance(value, (int, float)) \
                    or not math.isfinite(value) or not low <= value <= high:
                raise ValueError(f"Post-FX {name.replace('_', ' ')} must be between "
                                 f"{low:g} and {high:g}")
        if self.lut_preset not in PRESETS:
            raise ValueError("Choose a Post-FX LUT preset from the list")
        if self.warp_mode not in WARP_MODES:
            raise ValueError("Lens warp must be off, fisheye, panini or equisolid")
        if not isinstance(self.lut_file, str) or (self.lut_file and not valid_lut_basename(self.lut_file)):
            raise ValueError("The LUT file name is not allowed")
        return self

    @property
    def optics_is_default(self) -> bool:
        return (not self.moustache_enabled and self.warp_k1 == 0.0 and self.warp_k2 == 0.0
                and not self.glass_edge_enabled and self.edge_ca == 0.0
                and self.edge_softness == 0.0 and self.glass_rim == 0.0
                and self.barrel_ring == 0.0 and self.still_warp is True)

    @property
    def any_active(self) -> bool:
        moustache_on = self.moustache_enabled and (abs(self.warp_k1) > 1e-5 or abs(self.warp_k2) > 1e-5)
        glass_on = self.glass_edge_enabled and (
            self.edge_ca > 1e-5 or self.edge_softness > 1e-5
            or self.glass_rim > 1e-5 or self.barrel_ring > 1e-5)
        return (self.lut_enabled or self.halation_enabled or self.flare_enabled
                or self.grain_enabled or self.vignette_enabled or self.warp_mode != "off"
                or moustache_on or glass_on)

    @property
    def flags(self) -> int:
        return sum(1 << i for i, name in enumerate(TOGGLES) if getattr(self, name))

    def with_toggle(self, index: int, on: bool) -> "PostFx":
        if isinstance(index, bool) or not isinstance(index, int) or not 0 <= index < len(TOGGLES):
            raise ValueError("Unknown Post-FX switch")
        return replace(self, **{TOGGLES[index]: bool(on)}).validate()

    def with_scalar(self, index: int, value: float) -> "PostFx":
        if isinstance(index, bool) or not isinstance(index, int) or not 0 <= index < len(PARAMS):
            raise ValueError("Unknown Post-FX control")
        name, low, high, _ = PARAMS[index]
        value = float(value)
        if not math.isfinite(value) or not low - 1e-6 <= value <= high + 1e-6:
            raise ValueError(f"Post-FX {name.replace('_', ' ')} must be between {low:g} and {high:g}")
        return replace(self, **{name: min(high, max(low, value))}).validate()

    def with_warp_mode(self, index: int) -> "PostFx":
        if isinstance(index, bool) or not isinstance(index, int) or not 0 <= index < len(WARP_MODES):
            raise ValueError("Lens warp must be off, fisheye, panini or equisolid")
        return replace(self, warp_mode=WARP_MODES[index]).validate()

    def with_preset(self, index: int, lut_file: str | None = None) -> "PostFx":
        if isinstance(index, bool) or not isinstance(index, int) or not 0 <= index < len(PRESETS):
            raise ValueError("Choose a Post-FX LUT preset from the list")
        changes: dict[str, Any] = {"lut_preset": PRESETS[index], "lut_enabled": True}
        if lut_file is not None:
            changes["lut_file"] = lut_file
        return replace(self, **changes).validate()

    def to_dict(self) -> dict[str, Any]:
        out: dict[str, Any] = {}
        for group, keys in _GROUPS.items():
            out[group] = {}
            for key, name in keys:
                value = getattr(self, name)
                out[group][key] = float(value) if name in RANGES else value
        if not self.optics_is_default:
            out["optics"] = {
                "moustache": self.moustache_enabled,
                "k1": float(self.warp_k1),
                "k2": float(self.warp_k2),
                "glass_edge": self.glass_edge_enabled,
                "edge_ca": float(self.edge_ca),
                "edge_softness": float(self.edge_softness),
                "glass_rim": float(self.glass_rim),
                "barrel_ring": float(self.barrel_ring),
                "still_warp": self.still_warp,
            }
        return out

    @classmethod
    def from_dict(cls, value) -> "PostFx":
        if not isinstance(value, dict):
            raise ValueError("Post-FX settings must be an object")
        changes: dict[str, Any] = {}
        for group, keys in _GROUPS.items():
            raw = value.get(group)
            if raw is None:
                continue
            if not isinstance(raw, dict):
                raise ValueError(f"Post-FX {group} must be an object")
            for key, name in keys:
                if key not in raw:
                    continue
                item = raw[key]
                if name in RANGES:
                    if isinstance(item, bool) or not isinstance(item, (int, float)) \
                            or not math.isfinite(item):
                        raise ValueError(f"Post-FX {group} {key} must be a number")
                    low, high = RANGES[name]
                    changes[name] = min(high, max(low, float(item)))
                elif name in TOGGLES:
                    if type(item) is not bool:
                        raise ValueError(f"Post-FX {group} {key} must be true or false")
                    changes[name] = item
                elif name == "lut_preset":
                    preset = PRESET_ALIASES.get(item, item) if isinstance(item, str) else item
                    if preset not in PRESETS:
                        raise ValueError(f"Unknown Post-FX LUT preset: {item!r}")
                    changes[name] = preset
                elif name == "warp_mode":
                    if item not in WARP_MODES:
                        raise ValueError(f"Unknown lens warp mode: {item!r}")
                    changes[name] = item
                elif name == "lut_file":
                    if not isinstance(item, str) or (item and not valid_lut_basename(item)):
                        raise ValueError("The LUT file name is not allowed")
                    changes[name] = item
        raw_optics = value.get("optics")
        if raw_optics is not None:
            if not isinstance(raw_optics, dict):
                raise ValueError("Post-FX optics must be an object")
            opt_bools = (("moustache", "moustache_enabled"),
                         ("glass_edge", "glass_edge_enabled"),
                         ("still_warp", "still_warp"))
            for key, attr in opt_bools:
                if key in raw_optics:
                    if type(raw_optics[key]) is not bool:
                        raise ValueError(f"Post-FX optics {key} must be true or false")
                    changes[attr] = raw_optics[key]
            opt_floats = (("k1", "warp_k1"), ("k2", "warp_k2"),
                          ("edge_ca", "edge_ca"), ("edge_softness", "edge_softness"),
                          ("glass_rim", "glass_rim"), ("barrel_ring", "barrel_ring"))
            for key, attr in opt_floats:
                if key in raw_optics:
                    item = raw_optics[key]
                    if isinstance(item, bool) or not isinstance(item, (int, float)) \
                            or not math.isfinite(item):
                        raise ValueError(f"Post-FX optics {key} must be a number")
                    low, high = OPTICS_RANGES[attr]
                    changes[attr] = min(high, max(low, float(item)))
        return cls(**changes).validate()

    def pack_wire(self, sequence: int = 0, *, warp_hold: bool = False) -> bytes:
        self.validate()
        name = self.lut_file.encode("utf-8") if self.lut_preset == "custom" else b""
        return WIRE.pack(WIRE_MAGIC, sequence & 0xFFFFFFFF, WIRE_ABI,
                         self.flags | (FLAG_WARP_HOLD if warp_hold else 0),
                         WARP_MODES.index(self.warp_mode), PRESETS.index(self.lut_preset),
                         *(float(getattr(self, n)) for n in PARAM_NAMES), name)

    def pack_optics_wire(self, sequence: int = 0) -> bytes:
        self.validate()
        flags = (
            (OPTICS_FLAG_MOUSTACHE if self.moustache_enabled else 0)
            | (OPTICS_FLAG_GLASS_EDGE if self.glass_edge_enabled else 0)
            | (OPTICS_FLAG_STILL_WARP if self.still_warp else 0)
        )
        return OPTICS_WIRE.pack(
            OPTICS_WIRE_MAGIC, sequence & 0xFFFFFFFF, OPTICS_WIRE_ABI, flags, 0,
            float(self.warp_k1), float(self.warp_k2),
            float(self.edge_ca), float(self.edge_softness),
            float(self.glass_rim), float(self.barrel_ring),
            *([0.0] * 20),
        )


POST_FX_DEFAULT = PostFx()
_FIELDS = fields(PostFx)


def unpack_wire(data) -> tuple[PostFx, bool]:
    """Decode a DLYPFX01 block exactly as native ``post_fx::decode`` does:
    returns the settings and the warp-hold bit. Raises ValueError for the
    blocks native rejects."""
    data = bytes(data)
    if len(data) < WIRE.size:
        raise ValueError("Post-FX block is truncated")
    magic, _seq, abi, flags, warp, preset, *rest = WIRE.unpack_from(data)
    values, raw_name = rest[:len(PARAMS)], rest[len(PARAMS)]
    if magic != WIRE_MAGIC or abi != WIRE_ABI:
        raise ValueError("Not a Post-FX block")
    if flags & ~FLAG_MASK or warp >= len(WARP_MODES) or preset >= len(PRESETS):
        raise ValueError("Post-FX block holds an unknown value")
    nul = raw_name.find(b"\0")
    if nul < 0 or raw_name[nul:].strip(b"\0"):
        raise ValueError("Post-FX LUT file name is not terminated")
    if any(not math.isfinite(v) for v in values):
        raise ValueError("Post-FX block holds a non-finite value")
    changes: dict[str, Any] = {name: bool(flags & (1 << i)) for i, name in enumerate(TOGGLES)}
    for (name, low, high, _), v in zip(PARAMS, values):
        # float32 on the wire; six places restore the value the editor published.
        changes[name] = min(high, max(low, round(float(v), 6)))
    changes["warp_mode"] = WARP_MODES[warp]
    changes["lut_preset"] = PRESETS[preset]
    try:
        name = raw_name[:nul].decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ValueError("Post-FX LUT file name is not UTF-8") from exc
    changes["lut_file"] = name if name and valid_lut_basename(name) else ""
    return PostFx(**changes), bool(flags & FLAG_WARP_HOLD)


def unpack_optics_wire(data) -> dict[str, Any]:
    """Decode a DLYPFX03 block exactly as native ``post_fx::decode_optics`` does."""
    data = bytes(data)
    if len(data) < OPTICS_WIRE.size:
        raise ValueError("Post-FX optics block is truncated")
    magic, _seq, abi, flags, reserved, k1, k2, edge_ca, edge_soft, rim, ring, *pad = (
        OPTICS_WIRE.unpack_from(data))
    if magic != OPTICS_WIRE_MAGIC or abi != OPTICS_WIRE_ABI or reserved != 0:
        raise ValueError("Not a Post-FX optics block")
    if flags & ~OPTICS_FLAG_MASK:
        raise ValueError("Post-FX optics block holds an unknown flag")
    vals = (k1, k2, edge_ca, edge_soft, rim, ring)
    if any(not math.isfinite(v) for v in vals) or any(p != 0.0 for p in pad):
        raise ValueError("Post-FX optics block holds an invalid float or non-zero padding")
    return {
        "moustache_enabled": bool(flags & OPTICS_FLAG_MOUSTACHE),
        "glass_edge_enabled": bool(flags & OPTICS_FLAG_GLASS_EDGE),
        "still_warp": bool(flags & OPTICS_FLAG_STILL_WARP),
        "warp_k1": max(-0.35, min(0.35, round(float(k1), 6))),
        "warp_k2": max(-0.25, min(0.25, round(float(k2), 6))),
        "edge_ca": max(0.0, min(1.0, round(float(edge_ca), 6))),
        "edge_softness": max(0.0, min(1.0, round(float(edge_soft), 6))),
        "glass_rim": max(0.0, min(1.0, round(float(rim), 6))),
        "barrel_ring": max(0.0, min(1.0, round(float(ring), 6))),
    }


def summary(settings: PostFx) -> str:
    parts = []
    if settings.lut_enabled:
        label = PRESET_LABELS[settings.lut_preset]
        if settings.lut_preset == "custom" and settings.lut_file:
            label = settings.lut_file
        parts.append(label)
    for name, label in (("halation_enabled", "Halation"), ("flare_enabled", "Flare"),
                        ("grain_enabled", "Grain"), ("vignette_enabled", "Vignette")):
        if getattr(settings, name):
            parts.append(label)
    if settings.warp_mode != "off":
        parts.append(WARP_LABELS[settings.warp_mode])
    elif settings.moustache_enabled and (abs(settings.warp_k1) > 1e-5 or abs(settings.warp_k2) > 1e-5):
        parts.append("Moustache")
    if settings.glass_edge_enabled and (
        settings.edge_ca > 1e-5 or settings.edge_softness > 1e-5
        or settings.glass_rim > 1e-5 or settings.barrel_ring > 1e-5
    ):
        parts.append("Glass edge")
    return " · ".join(parts) if parts else "Off"


def valid_lut_basename(name) -> bool:
    """The rules of native ``post_fx::valid_lut_basename``: a plain ``.cube``
    file name under 64 UTF-8 bytes, with no path parts or reserved names."""
    if not isinstance(name, str) or not name:
        return False
    try:
        encoded = name.encode("utf-8")
    except UnicodeEncodeError:
        return False
    if len(encoded) >= LUT_FILE_BYTES:
        return False
    if any(ord(c) < 0x20 or ord(c) == 0x7F or c in _BAD_NAME_CHARS for c in name):
        return False
    if ".." in name or name[0] in ". " or name[-1] in ". ":
        return False
    if len(encoded) <= 5 or not name[-5:].lower() == ".cube":
        return False
    return name.split(".", 1)[0].upper() not in _RESERVED_STEMS


def lut_directory() -> Path:
    override = os.environ.get("DOLLY_LUT_DIR")
    if override:
        return Path(override)
    local = os.environ.get("LOCALAPPDATA")
    if not local:
        raise ValueError("The LUT folder is unavailable (LOCALAPPDATA is not set)")
    return Path(local) / "DeadlockDolly" / "luts"


def parse_cube(data: bytes) -> int:
    if len(data) > MAX_CUBE_FILE_BYTES:
        raise ValueError("The .cube file is too large.")
    if b"\0" in data:
        raise ValueError("The .cube file holds a NUL byte.")
    if data.startswith(b"\xef\xbb\xbf"):
        data = data[3:]
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        text = data.decode("latin-1")
    size = expected = rows = 0
    domain_min, domain_max = [0.0] * 3, [1.0] * 3

    def number(token):
        if not _NUMBER.match(token):
            return None
        value = float(token[1:] if token.startswith("+") else token)
        return value if math.isfinite(value) else None

    for line in text.split("\n"):
        line = line.split("#", 1)[0]
        tokens = line.replace("\r", " ").replace("\v", " ").replace("\f", " ").split()
        if not tokens:
            continue
        lead = tokens[0][0]
        if lead.isascii() and lead.isalpha():
            if rows:
                raise ValueError("A .cube keyword follows the table data.")
            key = tokens[0]
            if key == "TITLE":
                continue
            if key in ("LUT_1D_SIZE", "LUT_1D_INPUT_RANGE"):
                raise ValueError("1D LUTs are not supported; use a 3D .cube.")
            if key == "LUT_3D_SIZE":
                if len(tokens) != 2 or not _INTEGER.match(tokens[1]):
                    raise ValueError("LUT_3D_SIZE is malformed.")
                if size:
                    raise ValueError("LUT_3D_SIZE appears twice.")
                value = int(tokens[1])
                if not LUT_MIN_SIZE <= value <= LUT_MAX_SIZE:
                    raise ValueError("LUT_3D_SIZE must be between 2 and 65.")
                size, expected = value, value ** 3
                continue
            if key in ("DOMAIN_MIN", "DOMAIN_MAX"):
                values = [number(t) for t in tokens[1:]] if len(tokens) == 4 else [None]
                if any(v is None for v in values):
                    raise ValueError("DOMAIN_MIN / DOMAIN_MAX is malformed.")
                (domain_min if key == "DOMAIN_MIN" else domain_max)[:] = values
                continue
            if key == "LUT_3D_INPUT_RANGE":
                values = [number(t) for t in tokens[1:]] if len(tokens) == 3 else [None]
                if any(v is None for v in values):
                    raise ValueError("LUT_3D_INPUT_RANGE is malformed.")
                domain_min[:], domain_max[:] = [values[0]] * 3, [values[1]] * 3
                continue
            raise ValueError("The .cube file holds an unknown keyword.")
        if not size:
            raise ValueError("Table data comes before LUT_3D_SIZE.")
        values = [number(t) for t in tokens] if len(tokens) == 3 else [None]
        if any(v is None for v in values):
            raise ValueError("A .cube row is malformed or not finite.")
        if rows == expected:
            raise ValueError("The .cube file holds more rows than LUT_3D_SIZE cubed.")
        if any(abs(v) > _HALF_MAX for v in values):
            raise ValueError("A .cube value is out of range.")
        rows += 1
    if not size:
        raise ValueError("The .cube file has no LUT_3D_SIZE.")
    if rows != expected:
        raise ValueError("The .cube row count does not match LUT_3D_SIZE cubed.")
    if any(not hi > lo for lo, hi in zip(domain_min, domain_max)):
        raise ValueError("DOMAIN_MAX must be above DOMAIN_MIN.")
    return size


def _safe_basename(source_name: str) -> str:
    stem = source_name[:-5] if source_name.lower().endswith(".cube") else source_name
    stem = "".join("_" if (ord(c) < 0x20 or ord(c) == 0x7F or c in _BAD_NAME_CHARS) else c
                   for c in stem)
    stem = stem.replace("..", "_").strip(" .") or "lut"
    if stem.split(".", 1)[0].upper() in _RESERVED_STEMS:
        stem = "lut_" + stem
    while len((stem + ".cube").encode("utf-8")) >= LUT_FILE_BYTES - 4:
        stem = stem[:-1].rstrip(" .") or "lut"
    return stem + ".cube"


def import_cube_file(source, directory=None) -> str:
    source = Path(source)
    try:
        if not source.is_file() or source.name.split(".", 1)[0].upper() in _RESERVED_STEMS:
            raise ValueError("Choose a .cube file.")
        if source.stat().st_size > MAX_CUBE_FILE_BYTES:
            raise ValueError("The .cube file is too large.")
        data = source.read_bytes()
    except OSError as exc:
        raise ValueError(f"The .cube file could not be read: {exc.strerror or exc}") from exc
    parse_cube(data)
    folder = Path(directory) if directory is not None else lut_directory()
    folder.mkdir(parents=True, exist_ok=True)
    base = _safe_basename(source.name)
    digest = hashlib.sha256(data).digest()
    stem = base[:-5]
    for attempt in range(1, 1000):
        name = base if attempt == 1 else f"{stem}-{attempt}.cube"
        if not valid_lut_basename(name):
            continue
        target = folder / name
        if target.is_symlink():
            continue
        if target.exists():
            try:
                if target.is_file() and hashlib.sha256(target.read_bytes()).digest() == digest:
                    return name
            except OSError:
                pass
            continue
        fd, temp = tempfile.mkstemp(prefix=".import-", suffix=".tmp", dir=folder)
        try:
            with os.fdopen(fd, "wb") as handle:
                handle.write(data)
            os.replace(temp, target)
        except BaseException:
            try:
                os.unlink(temp)
            except OSError:
                pass
            raise
        return name
    raise ValueError("The LUT folder already holds too many files with that name.")
