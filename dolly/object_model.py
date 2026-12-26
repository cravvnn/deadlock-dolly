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
from .fog_volumes import (FOG_ASPECT_MAX, FOG_ASPECT_MIN, FOG_DEFAULT_HEIGHT_FALLOFF,
                          FOG_DENSITY_MAX, FOG_DENSITY_MIN, FOG_EXTENT_MAX,
                          FOG_EXTENT_MIN, FOG_FALLOFF_MAX, FOG_FALLOFF_MIN)
from .object_library import (CUSTOM_MESH_ID, MAX_FOG_VOLUMES, MAX_PLUMES,
                             OBJECT_IDS, SCALE_MAX, SCALE_MIN, TEXT3D_ID,
                             is_custom_mesh_id, is_fog_volume_id, is_light_id,
                             is_plume_id, light_type_for)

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
KINDS = ("prop", "light", "plume", "fog_volume", "custom_mesh")
MESH_SHADERS = ("lit_npr", "lit_pbr", "unlit")
MESH_EMISSIVE_MIN, MESH_EMISSIVE_MAX = 0.0, 20.0
MESH_ROUGHNESS_MIN, MESH_ROUGHNESS_MAX = 0.0, 1.0
MESH_METALLIC_MIN, MESH_METALLIC_MAX = 0.0, 1.0
MESH_OUTLINE_MIN, MESH_OUTLINE_MAX = 0.0, 4.0
TEXT3D_SIZE_MIN, TEXT3D_SIZE_MAX = 1.0, 512.0
TEXT3D_EXTRUDE_MIN, TEXT3D_EXTRUDE_MAX = 0.0, 128.0
TEXT3D_BEVEL_MIN, TEXT3D_BEVEL_MAX = 0.0, 16.0
DEFAULT_MESH_EMISSIVE_COLOR = (1.0, 1.0, 1.0)
DEFAULT_MESH_ROUGHNESS = 0.55
DEFAULT_TEXT3D_FONT = "Segoe UI"
DEFAULT_TEXT3D_SIZE = 24.0
DEFAULT_TEXT3D_EXTRUDE = 4.0
DEFAULT_TEXT3D_BEVEL = 0.5
LIGHT_TYPES = ("omni", "spot", "directional", "ortho", "barn")
RETIRED_LIGHT_MODES = ("both", "reflections_only", "diffuse_only")
SOFT_REFLECTION_SOFTNESS = 0.85
SOFT_REFLECTION_INTENSITY_CAP = 1.5
# Barn-backed lights (omni, spot, barn): an independent vertical barn-door
# feather (``soft_y``; None keeps it linked to ``softness``) and the luminaire
# scale the DLYLGT01 extension block carries (scene_sandbox.hpp kLightExt*).
SOFT_Y_MIN, SOFT_Y_MAX = 0.0, 1.0
LUMINAIRE_SCALE_MIN, LUMINAIRE_SCALE_MAX = 0.1, 10.0
DEFAULT_LUMINAIRE_SCALE = 1.0
PLUME_DENSITY_MIN, PLUME_DENSITY_MAX = 0.0, 4.0
PLUME_RADIUS_MIN, PLUME_RADIUS_MAX = 32.0, 2048.0
PLUME_CONE_MIN, PLUME_CONE_MAX = 5.0, 89.5
PLUME_JET_MAX = 2000.0
PLUME_DEFAULT_COLOR = (0.76, 0.80, 0.86)
PLUME_DEFAULT_DENSITY = 1.0
PLUME_DEFAULT_RADIUS = 320.0
PLUME_DEFAULT_CONE = 63.3
PLUME_DEFAULT_SOFTNESS = 0.325  # 650 u/s

_LEGACY_FIELDS = ("library_id", "model", "position", "angles", "scale")
_SANDBOX_FIELDS = ("kind", "name", "light_type", "color", "intensity", "radius",
                   "inner_cone", "outer_cone", "cast_shadows", "include_in_players",
                   "visible", "uid", "rig_pose", "attach_uid", "attach_bone", "softness",
                   "volumetric_fog", "soft_y", "luminaire_scale", "attach_camera",
                   "natural_falloff", "fog_height_falloff",
                   "mount_mode", "mount_target_uid", "mount_anchor", "mount_offset",
                   "orbit_speed_deg", "mount_lag", "lock_on_mode", "lock_target_uid",
                   "lock_anchor", "isolation_mode", "isolation_target_uid",
                   "beam_haze", "beam_haze_intensity", "beam_haze_g", "beam_haze_falloff",
                   "mesh_path", "mesh_shader", "mesh_unlit", "mesh_emissive_color",
                   "mesh_emissive", "mesh_roughness", "mesh_metallic", "mesh_outline",
                   "text3d_content", "text3d_font", "text3d_size", "text3d_extrude",
                   "text3d_bevel")
CHARACTER_PREFIXES = ("models/heroes/", "models/heroes_wip/", "models/heroes_staging/",
                      "models/npc/", "models/npc_units/")


def is_hero_prop_model(model) -> bool:
    if not isinstance(model, str) or not model:
        return False
    from . import hero_props
    low = model.casefold()
    return any(prop.model.casefold() == low for prop in hero_props.HERO_PROPS)


def is_character_model(model) -> bool:
    if not isinstance(model, str):
        return False
    low = model.replace("\\", "/").casefold()
    if low.startswith("models/dolly_stock/"):
        low = "models/" + low[len("models/dolly_stock/"):]
    if not low.startswith(CHARACTER_PREFIXES):
        return False
    if "/helper/" in low or "_hero_select" in low:
        return False
    return not is_hero_prop_model(low)


@dataclass
class PlacedObject:
    library_id: str = "marker"
    model: str = ""
    position: list[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    angles: list[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    scale: float = 1.0
    kind: str = ""
    name: str = ""
    light_type: str = "spot"
    color: list[float] = field(default_factory=lambda: list(DEFAULT_COLOR))
    intensity: float = DEFAULT_INTENSITY
    radius: float = DEFAULT_RADIUS
    inner_cone: float = DEFAULT_INNER_CONE
    outer_cone: float = DEFAULT_OUTER_CONE
    softness: float = DEFAULT_SOFTNESS
    cast_shadows: bool = True
    include_in_players: bool = False
    visible: bool = True
    uid: int = 0
    rig_pose: dict = field(default_factory=dict)
    attach_uid: int = 0
    attach_bone: str = ""
    volumetric_fog: bool = False
    soft_y: float | None = None
    luminaire_scale: float = DEFAULT_LUMINAIRE_SCALE
    attach_camera: bool = False
    natural_falloff: bool = False
    fog_height_falloff: float = FOG_DEFAULT_HEIGHT_FALLOFF
    mount_mode: str = "world"
    mount_target_uid: int = 0
    mount_anchor: str = "chest"
    mount_offset: list[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    orbit_speed_deg: float = 0.0
    mount_lag: float = 0.0
    lock_on_mode: str = "off"
    lock_target_uid: int = 0
    lock_anchor: str = "chest"
    isolation_mode: str = "off"
    isolation_target_uid: int = 0
    beam_haze: bool = False
    beam_haze_intensity: float = 0.65
    beam_haze_g: float = 0.55
    beam_haze_falloff: float = 1.2
    mesh_path: str = ""
    mesh_shader: str = "lit_npr"
    mesh_unlit: bool = False
    mesh_emissive_color: list[float] = field(default_factory=lambda: list(DEFAULT_MESH_EMISSIVE_COLOR))
    mesh_emissive: float = 0.0
    mesh_roughness: float = DEFAULT_MESH_ROUGHNESS
    mesh_metallic: float = 0.0
    mesh_outline: float = 0.0
    text3d_content: str = ""
    text3d_font: str = DEFAULT_TEXT3D_FONT
    text3d_size: float = DEFAULT_TEXT3D_SIZE
    text3d_extrude: float = DEFAULT_TEXT3D_EXTRUDE
    text3d_bevel: float = DEFAULT_TEXT3D_BEVEL

    @property
    def has_light_mount_ext(self) -> bool:
        return (
            self.mount_mode != "world"
            or bool(self.mount_target_uid)
            or self.mount_anchor != "chest"
            or any(abs(v) > 1e-6 for v in self.mount_offset)
            or abs(self.orbit_speed_deg) > 1e-6
            or abs(self.mount_lag) > 1e-6
            or self.lock_on_mode != "off"
            or bool(self.lock_target_uid)
            or self.lock_anchor != "chest"
            or self.isolation_mode != "off"
            or bool(self.isolation_target_uid)
            or bool(self.beam_haze)
            or abs(self.beam_haze_intensity - 0.65) > 1e-4
            or abs(self.beam_haze_g - 0.55) > 1e-4
            or abs(self.beam_haze_falloff - 1.2) > 1e-4
        )

    @property
    def resolved_kind(self) -> str:
        if self.kind in KINDS:
            return self.kind
        return _inferred_kind(self.library_id)

    @property
    def is_light(self) -> bool:
        return self.resolved_kind == "light"

    @property
    def is_plume(self) -> bool:
        return self.resolved_kind == "plume"

    @property
    def is_fog_volume(self) -> bool:
        return self.resolved_kind == "fog_volume"

    @property
    def is_custom_mesh(self) -> bool:
        return self.resolved_kind == "custom_mesh"

    @property
    def is_text3d(self) -> bool:
        return self.is_custom_mesh and self.library_id == TEXT3D_ID

    @property
    def is_attached(self) -> bool:
        return bool(self.attach_uid)

    @property
    def is_character(self) -> bool:
        return (not self.is_light and not self.is_plume and not self.is_fog_volume
                and not self.is_custom_mesh and is_character_model(self.model))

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
            raise ValueError(f"{label} kind must be prop, light, plume, fog_volume or custom_mesh")
        inferred = _inferred_kind(self.library_id)
        if self.kind and self.kind != inferred:
            raise ValueError(f"{label} kind does not match its library entry")
        if not isinstance(self.name, str) or len(self.name) > NAME_MAX or "\0" in self.name:
            raise ValueError(f"{label} name must be text no longer than {NAME_MAX} characters")
        if not isinstance(self.light_type, str) or self.light_type not in LIGHT_TYPES:
            raise ValueError(f"{label} light type is unknown")
        _color(self.color, label + ".color")
        _number(self.intensity, INTENSITY_MIN, INTENSITY_MAX, label + " intensity")
        _number(self.radius, RADIUS_MIN, RADIUS_MAX, label + " radius")
        if self.is_fog_volume:
            _number(self.intensity, FOG_DENSITY_MIN, FOG_DENSITY_MAX, label + " density")
            _number(self.radius, FOG_EXTENT_MIN, FOG_EXTENT_MAX, label + " extent x")
            _number(self.inner_cone, FOG_ASPECT_MIN, FOG_ASPECT_MAX, label + " extent y ratio")
            _number(self.outer_cone, FOG_ASPECT_MIN, FOG_ASPECT_MAX, label + " extent z ratio")
            _number(self.fog_height_falloff, FOG_FALLOFF_MIN, FOG_FALLOFF_MAX,
                    label + " height falloff")
            if self.model:
                raise ValueError(f"{label} fog volume cannot name a model")
        else:
            inner = _number(self.inner_cone, INNER_CONE_MIN, INNER_CONE_MAX, label + " inner cone")
            outer = _number(self.outer_cone, OUTER_CONE_MIN, OUTER_CONE_MAX, label + " outer cone")
            if outer < inner:
                raise ValueError(f"{label} outer cone must be at least its inner cone")
        _number(self.softness, SOFTNESS_MIN, SOFTNESS_MAX, label + " softness")
        if type(self.volumetric_fog) is not bool:
            raise ValueError(f"{label} volumetric fog must be true or false")
        if type(self.attach_camera) is not bool:
            raise ValueError(f"{label} attach camera must be true or false")
        if type(self.natural_falloff) is not bool:
            raise ValueError(f"{label} natural falloff must be true or false")
        if self.soft_y is not None:
            _number(self.soft_y, SOFT_Y_MIN, SOFT_Y_MAX, label + " vertical softness")
        _number(self.luminaire_scale, LUMINAIRE_SCALE_MIN, LUMINAIRE_SCALE_MAX,
                label + " luminaire scale")
        if not self.is_light and (self.volumetric_fog or self.attach_camera or self.natural_falloff
                                  or self.soft_y is not None
                                  or self.luminaire_scale != DEFAULT_LUMINAIRE_SCALE):
            raise ValueError(f"{label} only a light has fog, barn, camera-mount, falloff and luminaire settings")
        if self.is_plume:
            _number(self.intensity, PLUME_DENSITY_MIN, PLUME_DENSITY_MAX, label + " density")
            _number(self.radius, PLUME_RADIUS_MIN, PLUME_RADIUS_MAX, label + " radius")
            _number(self.outer_cone, PLUME_CONE_MIN, PLUME_CONE_MAX, label + " cone")
            if self.model:
                raise ValueError(f"{label} plume cannot name a model")
        for name in ("cast_shadows", "include_in_players", "visible"):
            if type(getattr(self, name)) is not bool:
                raise ValueError(f"{label} {name.replace('_', ' ')} must be true or false")
        if isinstance(self.uid, bool) or not isinstance(self.uid, int) \
                or not 0 <= self.uid <= 0xFFFFFFFF:
            raise ValueError(f"{label} uid is invalid")
        if self.model and (self.is_light or self.is_custom_mesh):
            raise ValueError(f"{label} light or custom mesh cannot name a stock model")
        if self.model:
            _model_path(self.model, label + " model path")
        if not isinstance(self.mesh_path, str) or "\0" in self.mesh_path \
                or len(self.mesh_path.encode("utf-8")) >= 176:
            raise ValueError(f"{label} mesh path must be UTF-8 text shorter than 176 bytes")
        if self.mesh_path:
            stripped_mesh = self.mesh_path.strip()
            low_mesh = stripped_mesh.casefold()
            parts = stripped_mesh.replace("\\", "/").split("/")
            if (not stripped_mesh
                    or self.mesh_path.startswith(("\\\\", "//", "\\/", "/\\", "\\??", "/??"))
                    or stripped_mesh.startswith(("\\\\", "//", "\\/", "/\\", "\\??", "/??"))
                    or ".." in parts
                    or not (low_mesh.endswith(".glb") or low_mesh.endswith(".obj"))):
                raise ValueError(f"{label} mesh path must be a safe local .glb or .obj file path")
        if not isinstance(self.mesh_shader, str) or self.mesh_shader not in MESH_SHADERS:
            raise ValueError(f"{label} mesh shader must be one of: {', '.join(MESH_SHADERS)}")
        if type(self.mesh_unlit) is not bool:
            raise ValueError(f"{label} mesh unlit must be true or false")
        _color(self.mesh_emissive_color, label + ".mesh_emissive_color")
        _number(self.mesh_emissive, MESH_EMISSIVE_MIN, MESH_EMISSIVE_MAX,
                label + " mesh emissive")
        _number(self.mesh_roughness, MESH_ROUGHNESS_MIN, MESH_ROUGHNESS_MAX,
                label + " mesh roughness")
        _number(self.mesh_metallic, MESH_METALLIC_MIN, MESH_METALLIC_MAX,
                label + " mesh metallic")
        _number(self.mesh_outline, MESH_OUTLINE_MIN, MESH_OUTLINE_MAX,
                label + " mesh outline")
        if not isinstance(self.text3d_content, str) or "\0" in self.text3d_content \
                or len(self.text3d_content.encode("utf-8")) >= 176:
            raise ValueError(f"{label} 3D text content must be UTF-8 text shorter than 176 bytes")
        if not isinstance(self.text3d_font, str) or "\0" in self.text3d_font \
                or not self.text3d_font.strip() or len(self.text3d_font.encode("utf-8")) >= 48:
            raise ValueError(f"{label} 3D text font must be non-empty UTF-8 text shorter than 48 bytes")
        _number(self.text3d_size, TEXT3D_SIZE_MIN, TEXT3D_SIZE_MAX, label + " 3D text size")
        _number(self.text3d_extrude, TEXT3D_EXTRUDE_MIN, TEXT3D_EXTRUDE_MAX,
                label + " 3D text extrude")
        _number(self.text3d_bevel, TEXT3D_BEVEL_MIN, TEXT3D_BEVEL_MAX, label + " 3D text bevel")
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
            if self.attach_uid == self.uid:
                raise ValueError(f"{label} cannot ride on itself")
        elif self.attach_bone:
            raise ValueError(f"{label} attach bone needs an attach uid")
        from . import light_mount_wire as lmw
        if self.mount_mode not in lmw.MOUNT_MODE_CODE:
            raise ValueError(f"{label} mount mode is unknown")
        if self.lock_on_mode not in lmw.LOCK_ON_CODE:
            raise ValueError(f"{label} lock-on mode is unknown")
        if self.mount_anchor not in lmw.ANCHOR_CODE or self.lock_anchor not in lmw.ANCHOR_CODE:
            raise ValueError(f"{label} mount/lock anchor is unknown")
        if self.isolation_mode not in lmw.ISOLATION_CODE:
            raise ValueError(f"{label} isolation mode is unknown")
        _vec(self.mount_offset, label + ".mount_offset")
        if any(abs(v) > lmw.MAX_OFFSET for v in self.mount_offset):
            raise ValueError(f"{label} mount offset is outside the reviewed range")
        _number(self.orbit_speed_deg, -lmw.MAX_ORBIT_SPEED, lmw.MAX_ORBIT_SPEED,
                label + " orbit speed")
        _number(self.mount_lag, 0.0, lmw.MAX_LAG_SECONDS, label + " mount lag")
        _number(self.beam_haze_intensity, lmw.MIN_HAZE_INTENSITY, lmw.MAX_HAZE_INTENSITY,
                label + " beam haze intensity")
        _number(self.beam_haze_g, lmw.MIN_HAZE_G, lmw.MAX_HAZE_G, label + " beam haze scatter")
        _number(self.beam_haze_falloff, lmw.MIN_HAZE_FALLOFF, lmw.MAX_HAZE_FALLOFF,
                label + " beam haze falloff")
        for attr in ("mount_target_uid", "lock_target_uid", "isolation_target_uid"):
            val = getattr(self, attr)
            if isinstance(val, bool) or not isinstance(val, int) or not 0 <= val <= 0xFFFFFFFF:
                raise ValueError(f"{label} {attr} is invalid")
        if self.uid and (self.mount_target_uid == self.uid or self.lock_target_uid == self.uid):
            raise ValueError(f"{label} cannot mount or lock onto itself")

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
        if self.volumetric_fog:
            result["volumetric_fog"] = True
        if self.attach_camera:
            result["attach_camera"] = True
        if self.natural_falloff:
            result["natural_falloff"] = True
        if self.soft_y is not None:
            result["soft_y"] = float(self.soft_y)
        if self.luminaire_scale != DEFAULT_LUMINAIRE_SCALE:
            result["luminaire_scale"] = float(self.luminaire_scale)
        if self.is_fog_volume:
            result["fog_height_falloff"] = float(self.fog_height_falloff)
        if self.mount_mode != "world":
            result["mount_mode"] = self.mount_mode
        if self.mount_target_uid:
            result["mount_target_uid"] = int(self.mount_target_uid)
        if self.mount_anchor != "chest":
            result["mount_anchor"] = self.mount_anchor
        if any(abs(v) > 1e-6 for v in self.mount_offset):
            result["mount_offset"] = [float(v) for v in self.mount_offset]
        if abs(self.orbit_speed_deg) > 1e-6:
            result["orbit_speed_deg"] = float(self.orbit_speed_deg)
        if abs(self.mount_lag) > 1e-6:
            result["mount_lag"] = float(self.mount_lag)
        if self.lock_on_mode != "off":
            result["lock_on_mode"] = self.lock_on_mode
        if self.lock_target_uid:
            result["lock_target_uid"] = int(self.lock_target_uid)
        if self.lock_anchor != "chest":
            result["lock_anchor"] = self.lock_anchor
        if self.isolation_mode != "off":
            result["isolation_mode"] = self.isolation_mode
        if self.isolation_target_uid:
            result["isolation_target_uid"] = int(self.isolation_target_uid)
        if self.beam_haze:
            result["beam_haze"] = True
        if abs(self.beam_haze_intensity - 0.65) > 1e-4:
            result["beam_haze_intensity"] = float(self.beam_haze_intensity)
        if abs(self.beam_haze_g - 0.55) > 1e-4:
            result["beam_haze_g"] = float(self.beam_haze_g)
        if abs(self.beam_haze_falloff - 1.2) > 1e-4:
            result["beam_haze_falloff"] = float(self.beam_haze_falloff)
        if self.mesh_path:
            result["mesh_path"] = self.mesh_path
        if self.mesh_shader != "lit_npr":
            result["mesh_shader"] = self.mesh_shader
        if self.mesh_unlit:
            result["mesh_unlit"] = True
        if any(abs(a - b) > 1e-5 for a, b in zip(self.mesh_emissive_color, DEFAULT_MESH_EMISSIVE_COLOR)):
            result["mesh_emissive_color"] = [float(v) for v in self.mesh_emissive_color]
        if abs(self.mesh_emissive) > 1e-5:
            result["mesh_emissive"] = float(self.mesh_emissive)
        if abs(self.mesh_roughness - DEFAULT_MESH_ROUGHNESS) > 1e-5:
            result["mesh_roughness"] = float(self.mesh_roughness)
        if abs(self.mesh_metallic) > 1e-5:
            result["mesh_metallic"] = float(self.mesh_metallic)
        if abs(self.mesh_outline) > 1e-5:
            result["mesh_outline"] = float(self.mesh_outline)
        if self.text3d_content:
            result["text3d_content"] = self.text3d_content
        if self.text3d_font != DEFAULT_TEXT3D_FONT:
            result["text3d_font"] = self.text3d_font
        if abs(self.text3d_size - DEFAULT_TEXT3D_SIZE) > 1e-5:
            result["text3d_size"] = float(self.text3d_size)
        if abs(self.text3d_extrude - DEFAULT_TEXT3D_EXTRUDE) > 1e-5:
            result["text3d_extrude"] = float(self.text3d_extrude)
        if abs(self.text3d_bevel - DEFAULT_TEXT3D_BEVEL) > 1e-5:
            result["text3d_bevel"] = float(self.text3d_bevel)
        return result

    @classmethod
    def from_dict(cls, value) -> "PlacedObject":
        if not isinstance(value, dict):
            raise ValueError("Object entry must be a JSON object")
        allowed = set(_LEGACY_FIELDS) | set(_SANDBOX_FIELDS)
        if "light_mode" in value:
            if value["light_mode"] not in RETIRED_LIGHT_MODES:
                raise ValueError("Invalid object entry: unknown light mode")
            value = {name: item for name, item in value.items() if name != "light_mode"}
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
                    fields[name] = (list(value[name])
                                    if name in ("color", "mount_offset", "mesh_emissive_color")
                                    else value[name])
            if "rig_pose" in fields:
                fields["rig_pose"] = rig_pose.upgrade_legacy(fields["rig_pose"])
            if "light_type" not in fields:
                fields["light_type"] = light_type_for(value["library_id"])
            obj = cls(**fields)
        except (TypeError, ValueError) as exc:
            raise ValueError(f"Invalid object entry: {exc}") from exc
        obj.validate()
        return obj


def _inferred_kind(library_id) -> str:
    if is_light_id(library_id):
        return "light"
    if is_plume_id(library_id):
        return "plume"
    if is_fog_volume_id(library_id):
        return "fog_volume"
    if is_custom_mesh_id(library_id):
        return "custom_mesh"
    return "prop"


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
    if sum(1 for obj in objects if obj.is_plume) > MAX_PLUMES:
        raise ValueError(f"{label} can hold at most {MAX_PLUMES} volumetric plumes")
    if sum(1 for obj in objects if obj.is_fog_volume) > MAX_FOG_VOLUMES:
        raise ValueError(f"{label} can hold at most {MAX_FOG_VOLUMES} localized fog volumes")
    uids = {obj.uid for obj in objects if obj.uid}
    by_uid = {obj.uid: obj for obj in objects if obj.uid}
    for index, obj in enumerate(objects):
        if obj.attach_uid:
            if obj.attach_uid not in uids:
                raise ValueError(f"{label} entry {index} is parented to an object that is not placed")
            walk = obj.attach_uid
            steps = 0
            while walk and steps <= len(objects):
                if walk == obj.uid:
                    raise ValueError(f"{label} entry {index} has a parenting cycle")
                parent = by_uid.get(walk)
                walk = parent.attach_uid if parent is not None else 0
                steps += 1
    for index, obj in enumerate(objects):
        target = rig_pose.look_target_uid(obj.rig_pose)
        if target and (target == obj.uid or target not in uids):
            raise ValueError(f"{label} entry {index} looks at an object that is not placed")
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


KELVIN_MIN, KELVIN_MAX = 2000.0, 10000.0
KELVIN_DEFAULT = 5600.0


def _clamp_kelvin(kelvin) -> float:
    if isinstance(kelvin, bool) or not isinstance(kelvin, (int, float)) \
            or not math.isfinite(kelvin):
        raise ValueError("Colour temperature must be a finite number of kelvin")
    return min(KELVIN_MAX, max(KELVIN_MIN, float(kelvin)))


def _kelvin_rgb_exact(kelvin: float) -> tuple[float, float, float]:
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
    return tuple(round(channel, 4) + 0.0 for channel in _kelvin_rgb_exact(_clamp_kelvin(kelvin)))


def rgb_to_kelvin(rgb) -> float:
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
