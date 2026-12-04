"""Placed-object record and its validated JSON form.

A placed object is one entry in the shot's object list: which library entry it
comes from, where it sits in Source world space, how it is rotated and scaled,
an optional stock VPK model path, and (for lights) the light parameters the
native sandbox renders. This is a leaf module: no I/O, no engine access, no
dependency on the controller or the GUI. ``dolly/object_library.py`` owns the
catalog; this owns one record.

Legacy shots only carried ``library_id``, ``model``, ``position``, ``angles``
and ``scale``. Every later field is optional on load and filled with the value
the old object picker implied, so those shots still open without a migration.

A prop can ride on a character's bone (a hero extra prop): ``attach_uid`` is
the character's uid and ``attach_bone`` the attach point
(``rig_pose.ATTACH_POINTS``) or the key text of any bone of that character's
skeleton (``rig_pose.is_attach_bone``, "9a3c12ef"). Its ``position``,
``angles`` and ``scale`` are then the offset in that bone's frame. Both fields
are omitted while the prop stands on its own.
"""
from __future__ import annotations

import math
from dataclasses import dataclass, field

from . import rig_pose
from .object_library import (OBJECT_IDS, SCALE_MAX, SCALE_MIN, is_light_id,
                             light_type_for)

POSITION_LIMIT = 1_000_000.0
ANGLE_LIMIT = 100_000.0
NAME_MAX = 64
INTENSITY_MIN, INTENSITY_MAX = 0.0, 100.0
RADIUS_MIN, RADIUS_MAX = 16.0, 16384.0
INNER_CONE_MIN, INNER_CONE_MAX = 0.0, 89.0
OUTER_CONE_MIN, OUTER_CONE_MAX = 1.0, 89.5
SOFTNESS_MIN, SOFTNESS_MAX = 0.0, 1.0
DEFAULT_COLOR = (1.0, 0.85, 0.65)
DEFAULT_INTENSITY = 3.0
DEFAULT_RADIUS = 640.0
DEFAULT_INNER_CONE = 22.0
DEFAULT_OUTER_CONE = 42.0
DEFAULT_SOFTNESS = 0.0
KINDS = ("prop", "light")
LIGHT_TYPES = ("omni", "spot", "directional", "ortho", "barn")
# Directional / ortho render split (CLightObjectDesc +0x78 diffuse, +0x79
# specular): "both" is the legacy light, "reflections_only" lights only the
# specular term, "diffuse_only" only the diffuse one. Spot, omni and barn
# lights have no such split in Source 2 and ignore the setting.
LIGHT_MODES = ("both", "reflections_only", "diffuse_only")
SPLIT_LIGHT_TYPES = ("directional", "ortho")
DEFAULT_LIGHT_MODE = "both"
# The barn-backed lights' "Soft reflection" look (scene_sandbox.hpp
# kSoftReflectionSoftness / kSoftReflectionIntensityCap): a broad luminaire
# at a subtler intensity, capped so a repeat click changes nothing.
SOFT_REFLECTION_SOFTNESS = 0.85
SOFT_REFLECTION_INTENSITY_CAP = 1.5

_LEGACY_FIELDS = ("library_id", "model", "position", "angles", "scale")
_SANDBOX_FIELDS = ("kind", "name", "light_type", "color", "intensity", "radius",
                   "inner_cone", "outer_cone", "cast_shadows", "include_in_players",
                   "visible", "uid", "rig_pose", "attach_uid", "attach_bone", "softness",
                   "light_mode")
# Stock model folders whose skinned models are posable characters (heroes, their
# work-in-progress and staging variants, NPCs). A model here that turns out to
# carry no character skeleton is spawned as an ordinary static prop.
CHARACTER_PREFIXES = ("models/heroes/", "models/heroes_wip/", "models/heroes_staging/",
                      "models/npc/", "models/npc_units/")


def is_character_model(model) -> bool:
    """Whether a stock model path is a (possibly) riggable character."""
    return isinstance(model, str) and model.casefold().startswith(CHARACTER_PREFIXES)


@dataclass
class PlacedObject:
    library_id: str = "marker"
    model: str = ""
    position: list[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    angles: list[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    scale: float = 1.0
    # Scene sandbox fields (Milestone 1). ``kind`` empty means "infer from the
    # library id"; ``to_dict`` always writes the resolved value.
    kind: str = ""
    name: str = ""
    light_type: str = "spot"
    color: list[float] = field(default_factory=lambda: list(DEFAULT_COLOR))
    intensity: float = DEFAULT_INTENSITY
    radius: float = DEFAULT_RADIUS
    inner_cone: float = DEFAULT_INNER_CONE
    outer_cone: float = DEFAULT_OUTER_CONE
    # Light softness 0..1 (Blender's light radius / spot blend): a softer
    # range fade, a larger luminaire, feathered barn doors and spot edges.
    # Omitted from the saved JSON while 0, so older shots stay byte-identical.
    softness: float = DEFAULT_SOFTNESS
    # Directional / ortho render mode (LIGHT_MODES). Omitted from the saved
    # JSON while "both", so older shots stay byte-identical.
    light_mode: str = DEFAULT_LIGHT_MODE
    cast_shadows: bool = True
    include_in_players: bool = False
    visible: bool = True
    uid: int = 0
    # Riggable characters only (see dolly/rig_pose.py); empty for every other
    # object, and omitted from the saved JSON while empty.
    rig_pose: dict = field(default_factory=dict)
    # Hero extra props: the character uid and attach point this prop rides
    # on (0 and "" for a free-standing object).
    attach_uid: int = 0
    attach_bone: str = ""

    @property
    def resolved_kind(self) -> str:
        """``"light"`` for a light library entry (or an explicit light), else ``"prop"``."""
        if self.kind in KINDS:
            return self.kind
        return "light" if is_light_id(self.library_id) else "prop"

    @property
    def is_light(self) -> bool:
        return self.resolved_kind == "light"

    @property
    def splits_light(self) -> bool:
        """Whether this light's type honours ``light_mode`` (directional / ortho)."""
        return self.is_light and self.light_type in SPLIT_LIGHT_TYPES

    @property
    def is_attached(self) -> bool:
        return bool(self.attach_uid)

    @property
    def is_character(self) -> bool:
        # A held prop can live in a hero's model folder; it never poses.
        return not self.is_light and not self.attach_uid and is_character_model(self.model)

    def validate(self, label: str = "Object") -> None:
        if not isinstance(self.library_id, str) or self.library_id not in OBJECT_IDS:
            raise ValueError(f"{label} must name an object from the library")
        # The wire row holds 256 bytes with a terminator: at most 255 UTF-8 bytes.
        if not isinstance(self.model, str) or len(self.model.encode("utf-8")) >= 256:
            raise ValueError(f"{label} model path must be text no longer than 255 bytes")
        _vec(self.position, label + ".position")
        _vec(self.angles, label + ".angles")
        if any(abs(value) > POSITION_LIMIT for value in self.position):
            raise ValueError(f"{label} position is outside the reviewed range")
        if any(abs(value) > ANGLE_LIMIT for value in self.angles):
            raise ValueError(f"{label} angles are outside the reviewed range")
        if isinstance(self.scale, bool) or not isinstance(self.scale, (int, float)) \
                or not math.isfinite(self.scale) or not SCALE_MIN <= self.scale <= SCALE_MAX:
            raise ValueError(f"{label} scale must be between {SCALE_MIN:g} and {SCALE_MAX:g}")
        if self.kind not in ("",) + KINDS:
            raise ValueError(f"{label} kind must be prop or light")
        inferred = "light" if is_light_id(self.library_id) else "prop"
        if self.kind and self.kind != inferred:
            raise ValueError(f"{label} kind does not match its library entry")
        if not isinstance(self.name, str) or len(self.name) > NAME_MAX or "\0" in self.name:
            raise ValueError(f"{label} name must be text no longer than {NAME_MAX} characters")
        if not isinstance(self.light_type, str) or self.light_type not in LIGHT_TYPES:
            raise ValueError(f"{label} light type is unknown")
        _color(self.color, label + ".color")
        _number(self.intensity, INTENSITY_MIN, INTENSITY_MAX, label + " intensity")
        _number(self.radius, RADIUS_MIN, RADIUS_MAX, label + " radius")
        inner = _number(self.inner_cone, INNER_CONE_MIN, INNER_CONE_MAX, label + " inner cone")
        outer = _number(self.outer_cone, OUTER_CONE_MIN, OUTER_CONE_MAX, label + " outer cone")
        if outer < inner:
            raise ValueError(f"{label} outer cone must be at least its inner cone")
        _number(self.softness, SOFTNESS_MIN, SOFTNESS_MAX, label + " softness")
        if not isinstance(self.light_mode, str) or self.light_mode not in LIGHT_MODES:
            raise ValueError(f"{label} light mode must be one of " + ", ".join(LIGHT_MODES))
        if self.light_mode != DEFAULT_LIGHT_MODE and not self.is_light:
            raise ValueError(f"{label} only a light can carry a light mode")
        for name in ("cast_shadows", "include_in_players", "visible"):
            if type(getattr(self, name)) is not bool:
                raise ValueError(f"{label} {name.replace('_', ' ')} must be true or false")
        if isinstance(self.uid, bool) or not isinstance(self.uid, int) \
                or not 0 <= self.uid <= 0xFFFFFFFF:
            raise ValueError(f"{label} uid is invalid")
        if self.model and self.is_light:
            raise ValueError(f"{label} light cannot name a model")
        if self.model:
            _model_path(self.model, label + " model path")
        if not isinstance(self.rig_pose, dict):
            raise ValueError(f"{label} rig pose must be an object")
        pose = rig_pose.validate(self.rig_pose, label + " rig pose")
        if pose and not self.is_character:
            raise ValueError(f"{label} only a character model can hold a rig pose")
        if isinstance(self.attach_uid, bool) or not isinstance(self.attach_uid, int) \
                or not 0 <= self.attach_uid <= 0xFFFFFFFF:
            raise ValueError(f"{label} attach uid is invalid")
        if not isinstance(self.attach_bone, str):
            raise ValueError(f"{label} attach bone must be text")
        if self.attach_uid:
            if not rig_pose.valid_attach_target(self.attach_bone):
                raise ValueError(f"{label} attach bone must be one of "
                                 + ", ".join(rig_pose.ATTACH_POINTS)
                                 + " or a bone key")
            if self.is_light or not self.model:
                raise ValueError(f"{label} only a model prop can ride on a character")
            if self.attach_uid == self.uid:
                raise ValueError(f"{label} cannot ride on itself")
        elif self.attach_bone:
            raise ValueError(f"{label} attach bone needs an attach uid")

    def to_dict(self) -> dict:
        self.validate()
        result = {
            "library_id": self.library_id,
            "model": self.model,
            "position": [float(v) for v in self.position],
            "angles": [float(v) for v in self.angles],
            "scale": float(self.scale),
            "kind": self.resolved_kind,
            "name": self.name,
            "light_type": self.light_type,
            "color": [float(v) for v in self.color],
            "intensity": float(self.intensity),
            "radius": float(self.radius),
            "inner_cone": float(self.inner_cone),
            "outer_cone": float(self.outer_cone),
            "cast_shadows": bool(self.cast_shadows),
            "include_in_players": bool(self.include_in_players),
            "visible": bool(self.visible),
            "uid": int(self.uid),
        }
        pose = rig_pose.validate(self.rig_pose)
        if pose:
            result["rig_pose"] = pose
        if self.attach_uid:
            result["attach_uid"] = int(self.attach_uid)
            result["attach_bone"] = self.attach_bone
        if self.softness:
            result["softness"] = float(self.softness)
        if self.light_mode != DEFAULT_LIGHT_MODE:
            result["light_mode"] = self.light_mode
        return result

    @classmethod
    def from_dict(cls, value) -> "PlacedObject":
        if not isinstance(value, dict):
            raise ValueError("Object entry must be a JSON object")
        allowed = set(_LEGACY_FIELDS) | set(_SANDBOX_FIELDS)
        extra = set(value) - allowed
        if extra:
            raise ValueError("Unknown object field: " + ", ".join(sorted(str(k) for k in extra)))
        missing = set(_LEGACY_FIELDS) - set(value)
        if missing:
            raise ValueError("Object is missing field: " + ", ".join(sorted(missing)))
        try:
            fields = {name: value[name] for name in _LEGACY_FIELDS}
            fields["position"] = list(value["position"])
            fields["angles"] = list(value["angles"])
            for name in _SANDBOX_FIELDS:
                if name in value:
                    fields[name] = list(value[name]) if name == "color" else value[name]
            if "rig_pose" in fields:
                fields["rig_pose"] = rig_pose.validate(fields["rig_pose"])
            if "light_type" not in fields:
                fields["light_type"] = light_type_for(value["library_id"])
            obj = cls(**fields)
        except (TypeError, ValueError) as exc:
            raise ValueError(f"Invalid object entry: {exc}") from exc
        obj.validate()
        return obj


def _vec(value, label: str) -> None:
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        raise ValueError(f"{label} must be three numbers")
    for item in value:
        if isinstance(item, bool) or not isinstance(item, (int, float)) or not math.isfinite(item):
            raise ValueError(f"{label} must be three finite numbers")


def _color(value, label: str) -> None:
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        raise ValueError(f"{label} must be three numbers")
    for item in value:
        if isinstance(item, bool) or not isinstance(item, (int, float)) \
                or not math.isfinite(item) or not 0.0 <= item <= 1.0:
            raise ValueError(f"{label} must be between 0 and 1")


def _number(value, low: float, high: float, label: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)) \
            or not math.isfinite(value) or not low <= value <= high:
        raise ValueError(f"{label} must be between {low:g} and {high:g}")
    return float(value)


def _model_path(value: str, label: str) -> None:
    """A stock compiled model path: relative, forward slashes, ``.vmdl_c``."""
    from pathlib import PurePosixPath
    pure = PurePosixPath(value)
    if (not value.casefold().endswith(".vmdl_c") or pure.is_absolute()
            or not value.casefold().startswith("models/")
            or ".." in pure.parts or "\\" in value or str(pure) != value
            or value.startswith(("custom/", "addons/"))):
        raise ValueError(f"{label} must be a stock .vmdl_c path")


def validate_objects(objects, label: str = "Objects") -> None:
    if not isinstance(objects, list):
        raise ValueError(f"{label} must be a list")
    seen = set()
    rig_rows = 0
    for index, obj in enumerate(objects):
        if not isinstance(obj, PlacedObject):
            raise ValueError(f"{label} entry {index} must be a PlacedObject")
        obj.validate(f"{label} entry {index}")
        rig_rows += rig_pose.row_count(obj.rig_pose) + (1 if obj.attach_uid else 0)
        if obj.uid:
            if obj.uid in seen:
                raise ValueError(f"{label} entry {index} has a duplicate uid")
            seen.add(obj.uid)
    characters = {obj.uid for obj in objects if obj.uid and obj.is_character}
    for index, obj in enumerate(objects):
        if obj.attach_uid and obj.attach_uid not in characters:
            raise ValueError(f"{label} entry {index} rides on a character that is not placed")
    if rig_rows > rig_pose.MAX_WIRE_ROWS:
        raise ValueError(
            f"{label} can store at most {rig_pose.MAX_WIRE_ROWS} pose entries across all characters")


def assign_uids(objects) -> None:
    """Give every object a stable non-zero uid, keeping the ones already set.

    Legacy shots stored no uid at all (all zero). Assigning here, once on load,
    keeps the native reconciler's identity stable across later edits and makes a
    legacy row's uid match the row the wire block publishes.
    """
    seen = set()
    highest = max((getattr(obj, "uid", 0) for obj in objects), default=0)
    next_uid = min(0xFFFFFFFF, max(1, highest + 1))
    for obj in objects:
        uid = getattr(obj, "uid", 0)
        if not uid or uid in seen:
            uid = next_uid
            while uid in seen and uid < 0xFFFFFFFF:
                uid += 1
            obj.uid = uid
            next_uid = min(0xFFFFFFFF, uid + 1)
        seen.add(uid)


# -- Colour temperature --------------------------------------------------------

KELVIN_MIN, KELVIN_MAX = 2000.0, 10000.0
KELVIN_DEFAULT = 5600.0


def _clamp_kelvin(kelvin) -> float:
    if isinstance(kelvin, bool) or not isinstance(kelvin, (int, float)) \
            or not math.isfinite(kelvin):
        raise ValueError("Colour temperature must be a finite number of kelvin")
    return min(KELVIN_MAX, max(KELVIN_MIN, float(kelvin)))


def _kelvin_rgb_exact(kelvin: float) -> tuple[float, float, float]:
    """Unrounded Planckian locus approximation (Tanner Helland's fit), 0..1 sRGB.
    Mirrors ``scene_sandbox::kelvin_to_rgb`` in native/src/dolly_scene_sandbox.cpp."""
    temp = kelvin / 100.0
    if temp <= 66.0:
        red = 255.0
        green = 99.4708025861 * math.log(temp) - 161.1195681661
    else:
        red = 329.698727446 * (temp - 60.0) ** -0.1332047592
        green = 288.1221695283 * (temp - 60.0) ** -0.0755148492
    if temp >= 66.0:
        blue = 255.0
    elif temp <= 19.0:
        blue = 0.0
    else:
        blue = 138.5177312231 * math.log(temp - 10.0) - 305.0447927307
    return tuple(min(255.0, max(0.0, channel)) / 255.0 for channel in (red, green, blue))


def kelvin_to_rgb(kelvin) -> tuple[float, float, float]:
    """A light colour for ``kelvin`` (clamped to 2000..10000 K) as ``(r, g, b)``
    in 0..1, rounded to 4 decimals: warm temperatures are red-heavy, cool
    ones blue-heavy."""
    return tuple(round(channel, 4) + 0.0 for channel in _kelvin_rgb_exact(_clamp_kelvin(kelvin)))


def rgb_to_kelvin(rgb) -> float:
    """The correlated temperature of a light colour (2000..10000 K): the
    kelvin whose blue / red balance matches ``rgb`` on the same locus, so
    ``rgb_to_kelvin(kelvin_to_rgb(k))`` returns ``k`` within a few kelvin."""
    if not isinstance(rgb, (list, tuple)) or len(rgb) != 3:
        raise ValueError("A colour needs red, green and blue")
    channels = []
    for channel in rgb:
        if isinstance(channel, bool) or not isinstance(channel, (int, float)):
            raise ValueError("A colour needs three numeric channels")
        value = float(channel)
        channels.append(min(1.0, max(0.0, value)) if math.isfinite(value) else 0.0)
    red, _green, blue = channels
    ratio = blue / max(red, 1e-6)
    low, high = KELVIN_MIN, KELVIN_MAX
    for _ in range(48):
        middle = (low + high) * 0.5
        r, _g, b = _kelvin_rgb_exact(middle)
        if b / max(r, 1e-6) < ratio:
            low = middle
        else:
            high = middle
    return round((low + high) * 0.5, 1)
