"""Placeable object registry: the small starting catalog for the Object Picker.

Ids are protocol-stable: append only, never reorder, because the native bridge
reads the index from the wire block. Each entry names a proxy shape the native
object runtime knows how to draw, plus a default size in Source world units. The
``model`` field is reserved for a real engine model once that path exists; it is
empty for every catalog entry because a placed stock model carries its own
``.vmdl_c`` path in the object row instead.

This module is import-only: no file I/O, no engine access. It mirrors
``dolly/particles.py`` so the two catalogs stay symmetrical.
"""
from __future__ import annotations

# (id, label, category, shape, size_x, size_y, size_z, model)
# shape is one of PROXY_SHAPES. model is "" until a real model path is reviewed.
OBJECTS = (
    ("marker", "Marker", "Guides", "box", 16.0, 16.0, 16.0, ""),
    ("arrow", "Arrow", "Guides", "arrow", 24.0, 8.0, 8.0, ""),
    ("sphere", "Sphere", "Guides", "sphere", 32.0, 32.0, 32.0, ""),
    ("crate", "Crate", "Props", "box", 48.0, 48.0, 48.0, ""),
    ("barrel", "Barrel", "Props", "cylinder", 32.0, 32.0, 56.0, ""),
    ("pillar", "Pillar", "Props", "cylinder", 24.0, 24.0, 160.0, ""),
    ("poster", "Poster", "Props", "box", 8.0, 64.0, 96.0, ""),
    ("flat_light", "Flat light", "Lights", "box", 64.0, 64.0, 4.0, ""),
    ("point_light", "Point light", "Lights", "sphere", 16.0, 16.0, 16.0, ""),
    # Scene sandbox lights: appended after every original id, so the existing
    # catalog order (and the native index that reads it) is unchanged. The five
    # types mirror the native light kinds; the two legacy lights map cleanly.
    ("omni_light", "Omni light", "Lights", "sphere", 16.0, 16.0, 16.0, ""),
    ("spot_light", "Spot light", "Lights", "cylinder", 16.0, 16.0, 24.0, ""),
    ("directional_light", "Directional light", "Lights", "arrow", 16.0, 16.0, 16.0, ""),
    ("ortho_light", "Ortho light", "Lights", "box", 48.0, 48.0, 8.0, ""),
    ("barn_light", "Barn light", "Lights", "box", 48.0, 32.0, 16.0, ""),
    # One generic row for a placed stock VPK model: the wire row carries the
    # real .vmdl_c path; the proxy shape is only the editor's fallback glyph.
    ("stock_prop", "Stock prop", "Props", "box", 48.0, 48.0, 48.0, ""),
    # A volumetric plume: a GPU smoke / steam emitter the weather pass draws.
    # It never becomes an engine entity (scene_sandbox::spawnable is false).
    ("plume", "Volumetric plume", "Atmosphere", "arrow", 32.0, 32.0, 32.0, ""),
    # A localized fog volume (L3-11): box or sphere fog sculpted in world space.
    # Prefers native env_volumetric_fog_volume when verified, else DX11 SDF.
    ("fog_volume", "Fog volume", "Atmosphere", "box", 64.0, 64.0, 48.0, ""),
)
PROXY_SHAPES = ("box", "sphere", "cylinder", "arrow")
MAX_OBJECTS = 64
SIZE_MIN = 1.0
SIZE_MAX = 4096.0
SCALE_MIN = 0.05
SCALE_MAX = 20.0

OBJECT_IDS = tuple(item[0] for item in OBJECTS)
OBJECT_LABELS = {item[0]: item[1] for item in OBJECTS}
OBJECT_CATEGORIES = {item[0]: item[2] for item in OBJECTS}
OBJECT_SHAPES = {item[0]: item[3] for item in OBJECTS}
OBJECT_DEFAULT_MODEL = {item[0]: item[7] for item in OBJECTS}
OBJECT_DEFAULT_SIZE = {item[0]: (item[4], item[5], item[6]) for item in OBJECTS}
OBJECT_DEFAULT = OBJECT_IDS[0]
CATEGORY_ORDER = ("Guides", "Props", "Lights", "Atmosphere")

# Light presets and the native light type each one places. ``LIGHT_IDS`` is
# protocol-stable: the indices of these names in OBJECT_IDS are published as the
# row's library_index, and ``LIGHT_TYPES`` is the row's light_type field.
LIGHT_LIBRARY_TYPES = {
    "flat_light": "spot",
    "point_light": "omni",
    "omni_light": "omni",
    "spot_light": "spot",
    "directional_light": "directional",
    "ortho_light": "ortho",
    "barn_light": "barn",
}
LIGHT_IDS = tuple(LIGHT_LIBRARY_TYPES)
LIGHT_TYPES = ("omni", "spot", "directional", "ortho", "barn")
LIGHT_LABELS = {
    "omni": "Omni",
    "spot": "Spot",
    "directional": "Directional",
    "ortho": "Ortho",
    "barn": "Barn",
}
LIGHT_TYPE_IDS = {name: index for index, name in enumerate(LIGHT_TYPES)}
STOCK_PROP_ID = "stock_prop"
# Volumetric plumes: at most MAX_PLUMES per shot (the GPU solver's 16
# directional emitter slots, env::kMaxFluidEmitters).
PLUME_ID = "plume"
MAX_PLUMES = 16
# Localized fog volumes (L3-11): at most MAX_FOG_VOLUMES per shot.
FOG_VOLUME_ID = "fog_volume"
MAX_FOG_VOLUMES = 16


def object_index(name: str) -> int:
    """Protocol index for a library id; the native runtime validates the range."""
    if name not in OBJECT_IDS:
        raise ValueError("Choose an object from the library")
    return OBJECT_IDS.index(name)


def object_label(name: str) -> str:
    return OBJECT_LABELS.get(name, name)


def object_shape(name: str) -> str:
    return OBJECT_SHAPES.get(name, PROXY_SHAPES[0])


def object_size(name: str) -> tuple[float, float, float]:
    return OBJECT_DEFAULT_SIZE.get(name, (16.0, 16.0, 16.0))


def object_model(name: str) -> str:
    return OBJECT_DEFAULT_MODEL.get(name, "")


def is_light_id(name: str) -> bool:
    """True for a library entry that places a light rather than a prop."""
    return name in LIGHT_LIBRARY_TYPES


def is_plume_id(name: str) -> bool:
    """True for the library entry that places a volumetric plume."""
    return name == PLUME_ID


def is_fog_volume_id(name: str) -> bool:
    """True for the library entry that places a localized fog volume."""
    return name == FOG_VOLUME_ID


def light_type_for(name: str) -> str:
    """The native light type a library id places; props fall back to ``spot``."""
    return LIGHT_LIBRARY_TYPES.get(name, "spot")


def light_library_id(light_type: str) -> str:
    """The library id for one of the five light types."""
    if light_type not in LIGHT_TYPE_IDS:
        raise ValueError("Choose a light type from the library")
    return f"{light_type}_light"


def catalog() -> list[dict]:
    """Portable catalog rows for the desktop UI (no persistent state)."""
    return [{"id": item[0], "label": item[1], "category": item[2], "shape": item[3],
             "size": [item[4], item[5], item[6]], "model": item[7],
             "kind": ("light" if item[0] in LIGHT_LIBRARY_TYPES
                      else "plume" if item[0] == PLUME_ID
                      else "fog_volume" if item[0] == FOG_VOLUME_ID else "prop"),
             "light_type": LIGHT_LIBRARY_TYPES.get(item[0], "")}
            for item in OBJECTS]
