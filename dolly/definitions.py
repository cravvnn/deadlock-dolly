"""Remote game-build definitions: fetched pins, offsets and AOB signatures.

Dolly's reviewed build data normally ships inside a release: the compatibility
manifest, ``dolly_compat_generated.hpp`` and the hardcoded engine/tier0 pins.
That means a Deadlock update always needs a new Dolly build. This module lets
the maintainer publish one small JSON document instead, on the repository's
default branch, and have installed copies pick it up over the GitHub raw
endpoint.

The document is strictly additive. A remote entry can only *add* an accepted
build; it can never remove, replace or reinterpret a pin that shipped with the
release. A malformed, oversized or unrecognised document is ignored whole, so
a bad edit on the branch can never take a working build away.

Nothing here talks to the game. It fetches, validates, caches to the portable
application folder, and hands the native bridge a compact line document it can
parse without a JSON dependency.
"""
from __future__ import annotations

from dataclasses import dataclass
from datetime import datetime, timezone
import json
import logging
from pathlib import Path
import re
import threading
import urllib.error
import urllib.parse
import urllib.request

from .tls import build_https_opener

from . import file_ops
from .runtime import application_root, resource_root

LOG = logging.getLogger("dolly")

REPOSITORY = "cravvnn/deadlock-dolly"
BRANCH = "main"
DEFINITIONS_PATH = "definitions.json"
URL = f"https://raw.githubusercontent.com/{REPOSITORY}/{BRANCH}/{DEFINITIONS_PATH}"
CACHE_NAME = "DOLLY_DEFINITIONS.json"
NATIVE_NAME = "dolly_definitions.txt"
FORMAT = 1
DEFAULT_NATIVE_ABI = 5
MAX_BYTES = 512 * 1024
MAX_CLIENT_PROFILES = 32
MAX_ENGINE_PROFILES = 64
MAX_TIER0_PROFILES = 64
MAX_LAYOUTS = 16
MAX_MODULE_PINS = 64
MAX_STOCK_FILES = 256
MAX_REVIEWED_DEPOTS = 256
MAX_FOG_VOLUME_PROFILES = 32
MAX_RUNTIME_PROFILES = 32

FOG_VOLUME_SCHEMA_FIELDS = (
    "m_bActive",
    "m_vBoxMins",
    "m_vBoxMaxs",
    "m_flFogStrength",
    "m_flFalloffExponent",
    "m_flHeightFogDepth",
    "m_fHeightFogEdgeWidth",
    "m_nFalloffShape",
    "m_bOverrideTintColor",
    "m_fIndirectLightStrength",
    "m_fSunLightStrength",
)

_SHA256 = re.compile(r"[0-9a-f]{64}\Z")
_SHA1 = re.compile(r"[0-9a-f]{40}\Z")
_NAME = re.compile(r"[a-z0-9_]{1,24}\Z")

CAMERA_MODULE_RELATIVES = (
    "citadel/bin/win64/client.dll",
    "bin/win64/engine2.dll",
    "bin/win64/tier0.dll",
)
OTHER_MODULE_RELATIVES = (
    "bin/win64/scenesystem.dll",
    "bin/win64/soundsystem.dll",
    "bin/win64/resourcesystem.dll",
    "bin/win64/rendersystemdx11.dll",
)
MODULE_RELATIVES = CAMERA_MODULE_RELATIVES + OTHER_MODULE_RELATIVES
EDITING_MODULE_RELATIVES = (
    "bin/win64/engine2.dll",
    "bin/win64/tier0.dll",
    "bin/win64/filesystem_stdio.dll",
    "bin/win64/rendersystemdx11.dll",
)
ENGINE_LAYOUT_FIELDS = (
    "demo_global", "demo_table", "engine_table", "playing", "active",
    "paused", "seeking", "tick", "filename",
)
TIER0_LAYOUT_FIELDS = ("table", "setter", "find", "data")
# Optional per-layout cvar value typing. The compact bridge document only emits
# this as a trailing token when a layout explicitly carries it, so every
# existing eight-token `abi 4` document and shipped parser stays valid.
TIER0_LAYOUT_OPTIONAL_FIELDS = ("season2_types",)


class DefinitionsError(RuntimeError):
    """A definitions document is unreadable, malformed or out of bounds."""


@dataclass(frozen=True)
class ClientProfile:

    sha256: str
    image_size: int
    main_view_setup: int
    main_view_caller: int
    primary_vtable: int
    globals: int
    engine_client: int
    render_fraction: int
    camera_layout_revision: int
    view_setup_delegate: int
    setup_prologue: bytes
    signature: bytes | None
    signature_mask: bytes | None


@dataclass(frozen=True)
class EngineProfile:
    sha256: str
    image_size: int
    layout: str


@dataclass(frozen=True)
class Tier0Profile:
    sha256: str
    image_size: int
    layout: str


@dataclass(frozen=True)
class FogVolumeProfile:

    build: int
    client_sha256: str
    scenesystem_sha256: str
    entity_class: str = "env_volumetric_fog_volume"
    client_class: str = "C_EnvVolumetricFogVolume"
    live_verified: bool = False
    schema_fields: tuple[str, ...] = FOG_VOLUME_SCHEMA_FIELDS


@dataclass(frozen=True)
class RuntimeProfile:
    """Additive per-client runtime contract offsets for ABI 5+."""

    client_sha256: str
    client_image_size: int
    preload: dict | None = None
    replay_camera: dict | None = None
    follow_target: dict | None = None
    follow_anchor: dict | None = None
    attach_runtime: dict | None = None
    follow_capabilities: dict | None = None


# Offline read-only probe against retail Deadlock build 6913 (SourceRevision 11337474):
# client.dll contains env_volumetric_fog_volume / C_EnvVolumetricFogVolume and all
# schema fields above; scenesystem.dll hosts CVolumetricFog / IVolumetricFog.
# live_verified stays False until an in-game spawn/update probe passes on build 6913.
BUNDLED_FOG_VOLUME_PROFILES: tuple[FogVolumeProfile, ...] = (
    FogVolumeProfile(
        build=6968,
        client_sha256="a4342879daa2d3665379003f5a557e1fa60032588699b3ec77a223392ef7a5b9",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6965,
        client_sha256="e1afea21fd2ad66380e0eef49b1e83e2539b3f2c4776e8f39e11f5b2db089f14",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6962,
        client_sha256="1091679e970517188ee35bb3e0f8efc1dfffe7df0a4ca948b3df8802171f3993",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6961,
        client_sha256="e65c0eff8c5073b398b28fa44546c80e49bc3df38b9a3b67ac5af250cc3fe571",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6960,
        client_sha256="1774b659d9eca955395770ab286a9af784d01a45c6264a2844721d414504f137",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6959,
        client_sha256="8e218d0fcb78c2d56eb684cec53d4cc6938417797e8960dd80f8a8c443660583",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6956,
        client_sha256="a90c0374b9f4851a66d96377bd9cc6c19d7b68c0a955af77c8fd4f08475356a5",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6954,
        client_sha256="48a9f41aa34bd93423419d3bb9c45aeaed81846672fb878a2574e2605bd04f50",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6953,
        client_sha256="92bef55f10ac56ed4ec8fedc30467fe60ac171a447f36210d3dade3280aa8417",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6950,
        client_sha256="d6d5642fc4feb4ee04722ff5489769ebc2d0a726066a4c2c52620ec9f9e07be2",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6947,
        client_sha256="1a023557740453fe734dab1779e4058b6333615966ed059d0ddb2eb050459322",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6942,
        client_sha256="6e6ebc465ca36057ff7e45504c7c263bcd7447b9cf26903c5df4b2f4900d09ec",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6940,
        client_sha256="ef72c5bc46958671e8c7d60aab4e62131f676071167db64aa2cbca6ed71ca7cc",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6938,
        client_sha256="d51d3ae1b8959c2fd33b28d0b86743b98ea71265b2b4c75f352fc2bdb5604443",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6915,
        client_sha256="aec678c43835313cc048d4079173c580f358b3ec5449745ec44c7a4a8d71c4a3",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
    FogVolumeProfile(
        build=6913,
        client_sha256="64f021e1dbead528f175ee20504493d6788c31566e536c9e2df93ef4942a940d",
        scenesystem_sha256="b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769",
        entity_class="env_volumetric_fog_volume",
        client_class="C_EnvVolumetricFogVolume",
        live_verified=False,
        schema_fields=FOG_VOLUME_SCHEMA_FIELDS,
    ),
)


@dataclass(frozen=True)
class Definitions:

    updated: str
    notes: str
    modules: dict[str, tuple[str, ...]]
    engine_layouts: dict[str, dict[str, int]]
    engine_profiles: tuple[EngineProfile, ...]
    tier0_layouts: dict[str, dict[str, int]]
    tier0_profiles: tuple[Tier0Profile, ...]
    client_profiles: tuple[ClientProfile, ...]
    editing_modules: dict[str, tuple[str, ...]]
    stock_provenance_files: dict[str, tuple[tuple[int, str], ...]]
    fog_volume_profiles: tuple[FogVolumeProfile, ...] = ()
    reviewed_depots: tuple[dict[str, str], ...] = ()
    runtime_profiles: tuple[RuntimeProfile, ...] = ()

    @property
    def empty(self) -> bool:
        return not (self.modules or self.client_profiles or self.engine_profiles
                    or self.tier0_profiles or self.editing_modules
                    or self.stock_provenance_files or self.fog_volume_profiles
                    or self.reviewed_depots or self.runtime_profiles)

    def describe(self) -> str:
        pieces = []
        if self.client_profiles:
            pieces.append(f"{len(self.client_profiles)} client")
        if self.engine_profiles:
            pieces.append(f"{len(self.engine_profiles)} engine")
        if self.tier0_profiles:
            pieces.append(f"{len(self.tier0_profiles)} tier0")
        if self.modules:
            pieces.append(f"{len(self.modules)} module")
        if self.editing_modules or self.reviewed_depots:
            pieces.append("editing")
        if self.fog_volume_profiles:
            pieces.append(f"{len(self.fog_volume_profiles)} fog_volume")
        if self.runtime_profiles:
            pieces.append(f"{len(self.runtime_profiles)} runtime")
        return ", ".join(pieces) or "empty"


EMPTY = Definitions(
    updated="", notes="", modules={}, engine_layouts={}, engine_profiles=(),
    tier0_layouts={}, tier0_profiles=(), client_profiles=(), editing_modules={},
    stock_provenance_files={},
)


def cache_path(root: Path | None = None) -> Path:
    base = application_root() if root is None else Path(root)
    return base / CACHE_NAME


def bundled_path(root: Path | None = None) -> Path:
    base = resource_root() if root is None else Path(root)
    return base / DEFINITIONS_PATH


def _object(value, field: str) -> dict:
    if not isinstance(value, dict):
        raise DefinitionsError(f"definitions: {field} must be an object")
    return value


def _list(value, field: str, limit: int) -> list:
    if not isinstance(value, list):
        raise DefinitionsError(f"definitions: {field} must be a list")
    if len(value) > limit:
        raise DefinitionsError(f"definitions: {field} is over its limit")
    return value


def _text(value, field: str, limit: int = 512) -> str:
    if not isinstance(value, str) or not value or len(value) > limit:
        raise DefinitionsError(f"definitions: {field} must be a bounded string")
    return value


def _sha256(value, field: str) -> str:
    if not isinstance(value, str) or _SHA256.fullmatch(value) is None:
        raise DefinitionsError(f"definitions: {field} is not a SHA-256 digest")
    return value


def _number(value, field: str, limit: int = 0x7FFFFFFF) -> int:
    if type(value) is int:
        result = value
    elif isinstance(value, str) and re.fullmatch(r"0x[0-9a-f]{1,16}", value):
        result = int(value, 16)
    else:
        raise DefinitionsError(f"definitions: {field} is not an integer")
    if not 0 <= result <= limit:
        raise DefinitionsError(f"definitions: {field} is out of range")
    return result


def _hex_bytes(value, field: str, limit: int = 512) -> bytes:
    if not isinstance(value, str) or len(value) % 2 or len(value) > limit * 2:
        raise DefinitionsError(f"definitions: {field} is not bounded hex")
    if re.fullmatch(r"[0-9a-f]*", value) is None:
        raise DefinitionsError(f"definitions: {field} is not lowercase hex")
    return bytes.fromhex(value)


def _layout(value, field: str, fields: tuple[str, ...]) -> dict[str, int]:
    data = _object(value, field)
    if set(data) != set(fields):
        raise DefinitionsError(f"definitions: {field} has unexpected fields")
    return {name: _number(data[name], f"{field}.{name}") for name in fields}


def _tier0_layout(value, field: str) -> dict[str, int]:
    data = _object(value, field)
    fields = TIER0_LAYOUT_FIELDS + ("data_slot", "extended")
    optional = TIER0_LAYOUT_OPTIONAL_FIELDS
    if not set(fields) <= set(data) or set(data) - set(fields) - set(optional):
        raise DefinitionsError(f"definitions: {field} has unexpected fields")
    layout = {name: _number(data[name], f"{field}.{name}") for name in TIER0_LAYOUT_FIELDS}
    if data["data_slot"] not in (41, 43) or type(data["data_slot"]) is not int:
        raise DefinitionsError(f"definitions: {field}.data_slot is invalid")
    if type(data["extended"]) is not bool:
        raise DefinitionsError(f"definitions: {field}.extended must be boolean")
    layout["data_slot"] = data["data_slot"]
    layout["extended"] = int(data["extended"])
    for name in optional:
        if name not in data:
            continue
        if type(data[name]) is not bool:
            raise DefinitionsError(f"definitions: {field}.{name} must be boolean")
        layout[name] = int(data[name])
    return layout


def _layout_name(value, field: str) -> str:
    if not isinstance(value, str) or _NAME.fullmatch(value) is None:
        raise DefinitionsError(f"definitions: {field} is not a layout name")
    return value


def _profile(value, field: str, has_signature: bool) -> ClientProfile:
    data = _object(value, field)
    required = {
        "sha256", "image_size", "main_view_setup", "main_view_caller",
        "primary_vtable", "globals", "engine_client", "setup_prologue",
    }
    optional = {"render_fraction", "camera_layout_revision",
                "view_setup_delegate", "signature", "signature_mask"}
    if not required <= set(data) or set(data) - required - optional:
        raise DefinitionsError(f"definitions: {field} has unexpected fields")
    prologue = _hex_bytes(data["setup_prologue"], f"{field}.setup_prologue", 512)
    if len(prologue) != 32:
        raise DefinitionsError(f"definitions: {field}.setup_prologue must be 32 bytes")
    signature = mask = None
    if has_signature and ("signature" in data or "signature_mask" in data):
        if "signature" not in data or "signature_mask" not in data:
            raise DefinitionsError(f"definitions: {field} needs both signature and signature_mask")
        signature = _hex_bytes(data["signature"], f"{field}.signature", 512)
        mask = _hex_bytes(data["signature_mask"], f"{field}.signature_mask", 512)
        if not signature or len(signature) != len(mask) or set(mask) - {0, 1}:
            raise DefinitionsError(f"definitions: {field} has an invalid signature mask")
        overlap = min(len(prologue), len(signature))
        if any(mask[index] and signature[index] != prologue[index] for index in range(overlap)):
            raise DefinitionsError(f"definitions: {field} signature disagrees with its prologue")
    return ClientProfile(
        sha256=_sha256(data["sha256"], f"{field}.sha256"),
        image_size=_number(data["image_size"], f"{field}.image_size", 0x40000000),
        main_view_setup=_number(data["main_view_setup"], f"{field}.main_view_setup"),
        main_view_caller=_number(data["main_view_caller"], f"{field}.main_view_caller"),
        primary_vtable=_number(data["primary_vtable"], f"{field}.primary_vtable"),
        globals=_number(data["globals"], f"{field}.globals"),
        engine_client=_number(data["engine_client"], f"{field}.engine_client"),
        render_fraction=_number(data.get("render_fraction", 0), f"{field}.render_fraction"),
        camera_layout_revision=_number(
            data.get("camera_layout_revision", 0), f"{field}.camera_layout_revision", 255),
        view_setup_delegate=_number(
            data.get("view_setup_delegate", 0), f"{field}.view_setup_delegate"),
        setup_prologue=prologue,
        signature=signature,
        signature_mask=mask,
    )


def _module_hash_list(value, field: str) -> tuple[str, ...]:
    hashes = tuple(_sha256(item, field) for item in _list(value, field, MAX_MODULE_PINS))
    if not hashes:
        raise DefinitionsError(f"definitions: {field} is empty")
    return hashes


def _fog_volume_profile(value, field: str) -> FogVolumeProfile:
    data = _object(value, field)
    required = {"build", "client_sha256", "scenesystem_sha256"}
    optional = {"entity_class", "client_class", "live_verified"}
    if not required <= set(data) or set(data) - required - optional:
        raise DefinitionsError(f"definitions: {field} has unexpected fields")
    live_verified = data.get("live_verified", False)
    if type(live_verified) is not bool:
        raise DefinitionsError(f"definitions: {field}.live_verified must be boolean")
    return FogVolumeProfile(
        build=_number(data["build"], f"{field}.build", 999999),
        client_sha256=_sha256(data["client_sha256"], f"{field}.client_sha256"),
        scenesystem_sha256=_sha256(data["scenesystem_sha256"], f"{field}.scenesystem_sha256"),
        entity_class=_text(data.get("entity_class", "env_volumetric_fog_volume"),
                           f"{field}.entity_class", 64),
        client_class=_text(data.get("client_class", "C_EnvVolumetricFogVolume"),
                           f"{field}.client_class", 64),
        live_verified=live_verified,
    )


def _spans(value, field: str, limit: int = 32) -> tuple[tuple[int, int], ...]:
    items = _list(value, field, limit)
    out: list[tuple[int, int]] = []
    for idx, pair in enumerate(items):
        if not isinstance(pair, (list, tuple)) or len(pair) != 2:
            raise DefinitionsError(f"definitions: {field}[{idx}] must be [rva, size]")
        out.append((_number(pair[0], f"{field}[{idx}][0]"),
                    _number(pair[1], f"{field}[{idx}][1]", 1024 * 1024)))
    return tuple(out)


def _runtime_profile(value, field: str) -> RuntimeProfile:
    data = _object(value, field)
    required = {"client_sha256", "client_image_size"}
    optional = {"preload", "replay_camera", "follow_target", "follow_anchor",
                "attach_runtime", "follow_capabilities"}
    if not required <= set(data) or set(data) - required - optional:
        raise DefinitionsError(f"definitions: {field} has unexpected fields")
    client_sha256 = _sha256(data["client_sha256"], f"{field}.client_sha256")
    client_image_size = _number(data["client_image_size"], f"{field}.client_image_size", 0x40000000)

    preload = None
    if "preload" in data and data["preload"] is not None:
        raw = _object(data["preload"], f"{field}.preload")
        preload = {
            "resource_sha256": _sha256(raw["resource_sha256"], f"{field}.preload.resource_sha256"),
            "resource_renderer_sha256": _sha256(
                raw["resource_renderer_sha256"], f"{field}.preload.resource_renderer_sha256"),
            "manager": _number(raw["manager"], f"{field}.preload.manager"),
            "manager_vtable": _number(raw["manager_vtable"], f"{field}.preload.manager_vtable"),
            "resource_global": _number(raw["resource_global"], f"{field}.preload.resource_global"),
            "resource_vtable": _number(raw["resource_vtable"], f"{field}.preload.resource_vtable"),
            "resource_query": _number(raw["resource_query"], f"{field}.preload.resource_query"),
            "intro_global": _number(raw["intro_global"], f"{field}.preload.intro_global"),
            "intro_vtable": _number(raw["intro_vtable"], f"{field}.preload.intro_vtable"),
            "client_code_spans": _spans(raw.get("client_code_spans", []),
                                        f"{field}.preload.client_code_spans"),
        }

    replay_camera = None
    if "replay_camera" in data and data["replay_camera"] is not None:
        raw = _object(data["replay_camera"], f"{field}.replay_camera")
        replay_camera = {
            "manager": _number(raw["manager"], f"{field}.replay_camera.manager"),
            "manager_vtable": _number(raw["manager_vtable"], f"{field}.replay_camera.manager_vtable"),
            "gameplay_camera_vtable": _number(
                raw["gameplay_camera_vtable"], f"{field}.replay_camera.gameplay_camera_vtable"),
            "rules_global": _number(raw["rules_global"], f"{field}.replay_camera.rules_global"),
            "rules_vtable": _number(raw["rules_vtable"], f"{field}.replay_camera.rules_vtable"),
            "hud_root": _number(raw["hud_root"], f"{field}.replay_camera.hud_root"),
            "hud_root_vtable": _number(raw["hud_root_vtable"], f"{field}.replay_camera.hud_root_vtable"),
            "code_spans": _spans(raw.get("code_spans", []), f"{field}.replay_camera.code_spans"),
        }
        if "minimap_update" in raw:
            callers = _list(raw["minimap_callers"], f"{field}.replay_camera.minimap_callers", 3)
            if len(callers) != 3:
                raise DefinitionsError(f"definitions: {field}.replay_camera.minimap_callers must have 3 entries")
            prefix = _hex_bytes(raw["minimap_update_prefix"],
                                f"{field}.replay_camera.minimap_update_prefix", 32)
            rbytes = _hex_bytes(raw["minimap_range_read_bytes"],
                                f"{field}.replay_camera.minimap_range_read_bytes", 15)
            if len(prefix) != 32 or len(rbytes) != 15:
                raise DefinitionsError(f"definitions: {field}.replay_camera minimap bytes invalid length")
            replay_camera.update({
                "minimap_update": _number(raw["minimap_update"], f"{field}.replay_camera.minimap_update"),
                "minimap_callers": tuple(_number(c, f"{field}.replay_camera.minimap_callers") for c in callers),
                "minimap_vtable": _number(raw["minimap_vtable"], f"{field}.replay_camera.minimap_vtable"),
                "minimap_range_read": _number(raw["minimap_range_read"], f"{field}.replay_camera.minimap_range_read"),
                "minimap_update_prefix": prefix,
                "minimap_range_read_bytes": rbytes,
            })

    follow_target = None
    if "follow_target" in data and data["follow_target"] is not None:
        raw = _object(data["follow_target"], f"{field}.follow_target")
        sv = _list(raw["services_vtables"], f"{field}.follow_target.services_vtables", 4)
        if not sv:
            raise DefinitionsError(f"definitions: {field}.follow_target.services_vtables is empty")
        follow_target = {
            "controller_vtable": _number(raw["controller_vtable"], f"{field}.follow_target.controller_vtable"),
            "observer_pawn_vtable": _number(raw["observer_pawn_vtable"], f"{field}.follow_target.observer_pawn_vtable"),
            "player_pawn_vtable": _number(raw["player_pawn_vtable"], f"{field}.follow_target.player_pawn_vtable"),
            "familiar_clone_pawn_vtable": _number(
                raw["familiar_clone_pawn_vtable"], f"{field}.follow_target.familiar_clone_pawn_vtable"),
            "services_vtables": tuple(_number(v, f"{field}.follow_target.services_vtables") for v in sv),
            "controller_final_vtable": _number(
                raw["controller_final_vtable"], f"{field}.follow_target.controller_final_vtable"),
            "observer_services_offset": _number(
                raw["observer_services_offset"], f"{field}.follow_target.observer_services_offset", 0x10000),
            "entity_list": _number(raw["entity_list"], f"{field}.follow_target.entity_list"),
            "controller": _number(raw["controller"], f"{field}.follow_target.controller"),
            "observer_predicate": _number(raw["observer_predicate"], f"{field}.follow_target.observer_predicate") if "observer_predicate" in raw else None,
            "get_observer_mode": _number(raw["get_observer_mode"], f"{field}.follow_target.get_observer_mode") if "get_observer_mode" in raw else None,
            "get_observer_target": _number(raw["get_observer_target"], f"{field}.follow_target.get_observer_target") if "get_observer_target" in raw else None,
            "player_predicate": _number(raw["player_predicate"], f"{field}.follow_target.player_predicate") if "player_predicate" in raw else None,
            "player_data_predicate": _number(raw["player_data_predicate"], f"{field}.follow_target.player_data_predicate") if "player_data_predicate" in raw else None,
            "controller_predicate": _number(raw["controller_predicate"], f"{field}.follow_target.controller_predicate") if "controller_predicate" in raw else None,
            "target_spans": _spans(raw.get("target_spans", []), f"{field}.follow_target.target_spans"),
            "health_context_spans": _spans(raw.get("health_context_spans", []),
                                           f"{field}.follow_target.health_context_spans"),
        }

    follow_anchor = None
    if "follow_anchor" in data and data["follow_anchor"] is not None:
        raw = _object(data["follow_anchor"], f"{field}.follow_anchor")
        keys = ("controller", "observer_base", "composition", "blend", "blend_caller",
                "rig", "manager", "manager_table", "camera_table", "controller_table",
                "entity_list", "observer_table", "services_table", "pawn_table",
                "observer_services_offset", "local_player_table")
        follow_anchor = {k: _number(raw[k], f"{field}.follow_anchor.{k}") for k in keys}

    attach_runtime = None
    if "attach_runtime" in data and data["attach_runtime"] is not None:
        raw = _object(data["attach_runtime"], f"{field}.attach_runtime")
        init_bytes = _hex_bytes(raw["initializer_bytes"], f"{field}.attach_runtime.initializer_bytes", 21)
        if len(init_bytes) != 21:
            raise DefinitionsError(f"definitions: {field}.attach_runtime.initializer_bytes must be 21 bytes")
        attach_runtime = {
            "entity_list": _number(raw["entity_list"], f"{field}.attach_runtime.entity_list"),
            "player_pawn_vtable": _number(raw["player_pawn_vtable"], f"{field}.attach_runtime.player_pawn_vtable"),
            "familiar_clone_pawn_vtable": _number(
                raw["familiar_clone_pawn_vtable"], f"{field}.attach_runtime.familiar_clone_pawn_vtable"),
            "initializer": _number(raw["initializer"], f"{field}.attach_runtime.initializer"),
            "entity_vtable": _number(raw["entity_vtable"], f"{field}.attach_runtime.entity_vtable"),
            "entity_global": _number(raw["entity_global"], f"{field}.attach_runtime.entity_global"),
            "initializer_bytes": init_bytes,
        }

    follow_capabilities = None
    if "follow_capabilities" in data and data["follow_capabilities"] is not None:
        raw = _object(data["follow_capabilities"], f"{field}.follow_capabilities")
        raw_refs = _object(raw.get("refs", {}), f"{field}.follow_capabilities.refs")
        refs = {_text(k, f"{field}.follow_capabilities.refs.key", 64): _number(v, f"{field}.follow_capabilities.refs.{k}")
                for k, v in raw_refs.items()}
        follow_capabilities = {
            "tier0_sha256": _sha256(raw["tier0_sha256"], f"{field}.follow_capabilities.tier0_sha256"),
            "tier0_image_size": _number(raw["tier0_image_size"], f"{field}.follow_capabilities.tier0_image_size", 0x40000000),
            "enabled_ref": _number(raw["enabled_ref"], f"{field}.follow_capabilities.enabled_ref"),
            "follow_aim_ref": _number(raw["follow_aim_ref"], f"{field}.follow_capabilities.follow_aim_ref"),
            "own_health_ref": _number(raw["own_health_ref"], f"{field}.follow_capabilities.own_health_ref"),
            "refs": refs,
            "client_spans": _spans(raw.get("client_spans", []), f"{field}.follow_capabilities.client_spans"),
            "tier0_spans": _spans(raw.get("tier0_spans", []), f"{field}.follow_capabilities.tier0_spans"),
            "own_health_spans": _spans(raw.get("own_health_spans", []), f"{field}.follow_capabilities.own_health_spans"),
        }

    return RuntimeProfile(
        client_sha256=client_sha256,
        client_image_size=client_image_size,
        preload=preload,
        replay_camera=replay_camera,
        follow_target=follow_target,
        follow_anchor=follow_anchor,
        attach_runtime=attach_runtime,
        follow_capabilities=follow_capabilities,
    )


def parse(document, *, native_abi: int = DEFAULT_NATIVE_ABI) -> Definitions:
    data = _object(document, "document")
    if set(data) - {"format", "native_abi", "updated", "notes", "modules", "engine",
                    "tier0", "client", "editing", "fog_volume", "runtime"}:
        raise DefinitionsError("definitions: document has unexpected fields")
    if data.get("format") != FORMAT or type(data.get("format")) is not int:
        raise DefinitionsError("definitions: unsupported format")
    if data.get("native_abi") != native_abi or type(data.get("native_abi")) is not int:
        raise DefinitionsError("definitions: document targets another native ABI")
    updated = _text(data.get("updated", ""), "updated", 40) if data.get("updated") else ""
    notes = data.get("notes", "")
    if not isinstance(notes, str) or len(notes) > 2000:
        raise DefinitionsError("definitions: notes must be a bounded string")

    modules: dict[str, tuple[str, ...]] = {}
    for relative, entry in _object(data.get("modules", {}), "modules").items():
        if relative not in MODULE_RELATIVES:
            raise DefinitionsError(f"definitions: unknown module {relative}")
        entry = _object(entry, f"modules.{relative}")
        if set(entry) - {"accepted"}:
            raise DefinitionsError(f"definitions: modules.{relative} has unexpected fields")
        modules[relative] = _module_hash_list(entry.get("accepted"), f"modules.{relative}.accepted")

    engine = _object(data.get("engine", {}), "engine")
    if set(engine) - {"layouts", "profiles"}:
        raise DefinitionsError("definitions: engine has unexpected fields")
    engine_layouts = {
        _layout_name(name, "engine.layouts"): _layout(value, f"engine.layouts.{name}", ENGINE_LAYOUT_FIELDS)
        for name, value in _object(engine.get("layouts", {}), "engine.layouts").items()
    }
    if len(engine_layouts) > MAX_LAYOUTS:
        raise DefinitionsError("definitions: too many engine layouts")
    engine_profiles = tuple(
        EngineProfile(
            sha256=_sha256(_object(item, "engine.profiles[]").get("sha256"),
                           "engine.profiles[].sha256"),
            image_size=_number(_object(item, "engine.profiles[]").get("image_size"),
                               "engine.profiles[].image_size", 0x40000000),
            layout=_layout_name(_object(item, "engine.profiles[]").get("layout"),
                                "engine.profiles[].layout"),
        )
        for item in _list(engine.get("profiles", []), "engine.profiles", MAX_ENGINE_PROFILES)
    )

    tier0 = _object(data.get("tier0", {}), "tier0")
    if set(tier0) - {"layouts", "profiles"}:
        raise DefinitionsError("definitions: tier0 has unexpected fields")
    tier0_layouts = {}
    for name, value in _object(tier0.get("layouts", {}), "tier0.layouts").items():
        tier0_layouts[_layout_name(name, "tier0.layouts")] = _tier0_layout(
            value, f"tier0.layouts.{name}")
    if len(tier0_layouts) > MAX_LAYOUTS:
        raise DefinitionsError("definitions: too many tier0 layouts")
    tier0_profiles = tuple(
        Tier0Profile(
            sha256=_sha256(_object(item, "tier0.profiles[]").get("sha256"),
                           "tier0.profiles[].sha256"),
            image_size=_number(_object(item, "tier0.profiles[]").get("image_size"),
                               "tier0.profiles[].image_size", 0x40000000),
            layout=_layout_name(_object(item, "tier0.profiles[]").get("layout"),
                                "tier0.profiles[].layout"),
        )
        for item in _list(tier0.get("profiles", []), "tier0.profiles", MAX_TIER0_PROFILES)
    )

    client_profiles = tuple(
        _profile(item, f"client.profiles[{index}]", True)
        for index, item in enumerate(
            _list(_object(data.get("client", {}), "client").get("profiles", []),
                  "client.profiles", MAX_CLIENT_PROFILES))
    )

    editing = _object(data.get("editing", {}), "editing")
    if set(editing) - {"configuration_modules", "stock_provenance_files", "reviewed_depots"}:
        raise DefinitionsError("definitions: editing has unexpected fields")
    editing_modules = {}
    for relative, value in _object(editing.get("configuration_modules", {}),
                                   "editing.configuration_modules").items():
        if relative not in EDITING_MODULE_RELATIVES:
            raise DefinitionsError(f"definitions: unknown editing module {relative}")
        editing_modules[relative] = _module_hash_list(
            value if isinstance(value, list) else [value], f"editing.{relative}")

    reviewed_depots: list[dict[str, str]] = []
    for idx, mapping in enumerate(_list(editing.get("reviewed_depots", []),
                                        "editing.reviewed_depots", MAX_REVIEWED_DEPOTS)):
        row = _object(mapping, f"editing.reviewed_depots[{idx}]")
        if not 1 <= len(row) <= 16:
            raise DefinitionsError(f"definitions: invalid reviewed depot count at {idx}")
        clean: dict[str, str] = {}
        for depot_id, gid in row.items():
            if (not isinstance(depot_id, str) or re.fullmatch(r"[1-9][0-9]{0,9}", depot_id) is None
                    or not isinstance(gid, str) or re.fullmatch(r"[1-9][0-9]{0,19}", gid) is None
                    or int(gid) >= 2**64):
                raise DefinitionsError(f"definitions: invalid reviewed depot entry at {idx}")
            clean[depot_id] = gid
        reviewed_depots.append(clean)

    stock = {}
    for path, entry in _object(editing.get("stock_provenance_files", {}),
                               "editing.stock_provenance_files").items():
        if (not isinstance(path, str) or len(path) > 512 or "\\" in path
                or path.startswith("/") or ".." in path.split("/")):
            raise DefinitionsError("definitions: unsafe stock provenance path")
        rows = entry if isinstance(entry, list) else [entry]
        if not rows or len(rows) > 4:
            raise DefinitionsError("definitions: invalid stock provenance rows")
        variants = ()
        for row in rows:
            row = _object(row, f"editing.stock_provenance_files.{path}")
            if set(row) != {"bytes", "sha1"}:
                raise DefinitionsError("definitions: invalid stock provenance row")
            digest = row["sha1"]
            if not isinstance(digest, str) or _SHA1.fullmatch(digest) is None:
                raise DefinitionsError("definitions: invalid stock provenance digest")
            size = _number(row["bytes"], f"editing.{path}.bytes", 128 * 1024)
            variants += ((size, digest),)
        stock[path] = variants
    if len(stock) > MAX_STOCK_FILES:
        raise DefinitionsError("definitions: too many stock provenance entries")

    fog_volume = _object(data.get("fog_volume", {}), "fog_volume")
    if set(fog_volume) - {"profiles"}:
        raise DefinitionsError("definitions: fog_volume has unexpected fields")
    fog_volume_profiles = tuple(
        _fog_volume_profile(item, f"fog_volume.profiles[{index}]")
        for index, item in enumerate(
            _list(fog_volume.get("profiles", []), "fog_volume.profiles", MAX_FOG_VOLUME_PROFILES))
    )

    runtime_sec = _object(data.get("runtime", {}), "runtime")
    if set(runtime_sec) - {"profiles"}:
        raise DefinitionsError("definitions: runtime has unexpected fields")
    runtime_profiles = tuple(
        _runtime_profile(item, f"runtime.profiles[{index}]")
        for index, item in enumerate(
            _list(runtime_sec.get("profiles", []), "runtime.profiles", MAX_RUNTIME_PROFILES))
    )

    _check_references(engine_layouts, engine_profiles, "engine")
    _check_references(tier0_layouts, tier0_profiles, "tier0")
    return Definitions(
        updated=updated, notes=notes, modules=modules,
        engine_layouts=engine_layouts, engine_profiles=engine_profiles,
        tier0_layouts=tier0_layouts, tier0_profiles=tier0_profiles,
        client_profiles=client_profiles, editing_modules=editing_modules,
        stock_provenance_files=stock,
        fog_volume_profiles=fog_volume_profiles,
        reviewed_depots=tuple(reviewed_depots),
        runtime_profiles=runtime_profiles,
    )


def runtime_profile_for(
    client_sha256: str | None,
    document: Definitions | None = None,
) -> RuntimeProfile | None:
    if not isinstance(client_sha256, str) or not client_sha256:
        return None
    key = client_sha256.casefold()
    data = current() if document is None else document
    for profile in data.runtime_profiles:
        if profile.client_sha256 == key:
            return profile
    return None


def fog_volume_profile_for(
    client_sha256: str | None,
    scenesystem_sha256: str | None = None,
    document: Definitions | None = None,
) -> FogVolumeProfile | None:
    if not isinstance(client_sha256, str) or not client_sha256:
        return None
    client_key = client_sha256.casefold()
    scene_key = scenesystem_sha256.casefold() if isinstance(scenesystem_sha256, str) and scenesystem_sha256 else None
    data = current() if document is None else document
    candidates = data.fog_volume_profiles + BUNDLED_FOG_VOLUME_PROFILES
    for profile in candidates:
        if profile.client_sha256 != client_key:
            continue
        if scene_key is not None and profile.scenesystem_sha256 != scene_key:
            continue
        return profile
    return None


def _check_references(layouts: dict, profiles: tuple, field: str) -> None:
    for profile in profiles:
        if profile.layout not in layouts:
            raise DefinitionsError(f"definitions: {field} profile names an unknown layout")


def decode(raw: bytes, *, native_abi: int = DEFAULT_NATIVE_ABI) -> Definitions:
    if not isinstance(raw, (bytes, bytearray)):
        raise DefinitionsError("definitions: document is not bytes")
    if len(raw) > MAX_BYTES:
        raise DefinitionsError("definitions: document is too large")
    try:
        document = json.loads(bytes(raw).decode("utf-8"))
    except (UnicodeError, ValueError, RecursionError) as exc:
        raise DefinitionsError("definitions: document is not valid UTF-8 JSON") from exc
    return parse(document, native_abi=native_abi)


def load(path: Path, *, native_abi: int = DEFAULT_NATIVE_ABI) -> Definitions:
    try:
        with Path(path).open("rb") as stream:
            raw = stream.read(MAX_BYTES + 1)
    except OSError as exc:
        raise DefinitionsError("definitions: cache is unreadable") from exc
    return decode(raw, native_abi=native_abi)


_ACTIVE: Definitions | None = None
_ACTIVE_LOCK = threading.Lock()


def _updated_epoch(document: Definitions | None) -> float | None:
    if document is None or not document.updated:
        return None
    text = document.updated.strip()
    if not text:
        return None
    try:
        parsed = datetime.fromisoformat(text.replace("Z", "+00:00"))
    except ValueError:
        return None
    if parsed.tzinfo is None:
        parsed = parsed.replace(tzinfo=timezone.utc)
    return parsed.timestamp()


def _is_strictly_newer(candidate: Definitions | None, baseline: Definitions | None) -> bool:
    cand_ts = _updated_epoch(candidate)
    base_ts = _updated_epoch(baseline)
    if cand_ts is None or base_ts is None:
        return False
    return cand_ts > base_ts


def _same_installation(cache_file: Path, bundled_file: Path) -> bool:
    try:
        cache_dir = cache_file.resolve().parent
        bundled_dir = bundled_file.resolve().parent
    except OSError:
        return False
    return bundled_dir == cache_dir or bundled_dir.parent == cache_dir


def _load_bundled_optional(*, native_abi: int = DEFAULT_NATIVE_ABI) -> Definitions | None:
    bundled = bundled_path()
    if not bundled.is_file():
        return None
    try:
        with bundled.open("rb") as stream:
            raw = stream.read(MAX_BYTES + 1)
    except OSError:
        return None
    try:
        return decode(raw, native_abi=native_abi)
    except DefinitionsError:
        return None


def _is_obsolete_abi_cache(path: Path, *, native_abi: int = DEFAULT_NATIVE_ABI) -> bool:
    try:
        with Path(path).open("rb") as stream:
            raw = stream.read(MAX_BYTES + 1)
        if len(raw) > MAX_BYTES:
            return False
        doc = json.loads(raw.decode("utf-8"))
    except (OSError, UnicodeError, ValueError, RecursionError):
        return False
    return (isinstance(doc, dict)
            and doc.get("format") == FORMAT
            and isinstance(doc.get("native_abi"), int)
            and not isinstance(doc.get("native_abi"), bool)
            and doc["native_abi"] < native_abi)


def current() -> Definitions:
    global _ACTIVE
    with _ACTIVE_LOCK:
        if _ACTIVE is None:
            target = cache_path()
            bundled_file = bundled_path()
            if target.exists():
                try:
                    cached = load(target)
                except DefinitionsError:
                    if (_same_installation(target, bundled_file)
                            and _is_obsolete_abi_cache(target)):
                        bundled = _load_bundled_optional()
                        if bundled is not None:
                            LOG.info("Definitions: ignoring obsolete-ABI cached document; using bundled.")
                            _ACTIVE = bundled
                        else:
                            _ACTIVE = EMPTY
                    else:
                        _ACTIVE = EMPTY
                else:
                    bundled = (_load_bundled_optional()
                               if _same_installation(target, bundled_file) else None)
                    if bundled is not None and _is_strictly_newer(bundled, cached):
                        LOG.info(
                            "Definitions: bundled document (%s) is newer than cached (%s); using bundled.",
                            bundled.updated, cached.updated,
                        )
                        _ACTIVE = bundled
                    else:
                        _ACTIVE = cached
            elif bundled_file.is_file():
                try:
                    _ACTIVE = load(bundled_file)
                except DefinitionsError:
                    _ACTIVE = EMPTY
            else:
                _ACTIVE = EMPTY
        return _ACTIVE


def adopt(document: Definitions | None) -> None:
    global _ACTIVE
    with _ACTIVE_LOCK:
        _ACTIVE = document or EMPTY


def reset() -> None:
    global _ACTIVE
    with _ACTIVE_LOCK:
        _ACTIVE = None


def _redirect_allowed(url: str) -> bool:
    parts = urllib.parse.urlsplit(url)
    return parts.scheme == "https" and parts.hostname == "raw.githubusercontent.com"


class _RawRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if not _redirect_allowed(newurl):
            raise DefinitionsError("Unexpected definitions redirect")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def fetch(url: str = URL, *, timeout: float = 8.0) -> bytes:
    if not _redirect_allowed(url):
        raise DefinitionsError("The definitions URL is not the pinned raw endpoint")
    request = urllib.request.Request(url, headers={
        "User-Agent": "Deadlock-Dolly-Definitions",
        "Accept": "application/json",
        "Cache-Control": "no-cache",
    })
    try:
        with build_https_opener(_RawRedirect).open(request, timeout=timeout) as response:
            raw = response.read(MAX_BYTES + 1)
            declared = response.headers.get("Content-Length")
    except (urllib.error.URLError, OSError, ValueError) as exc:
        raise DefinitionsError(f"definitions: fetch failed ({exc})") from exc
    if len(raw) > MAX_BYTES:
        raise DefinitionsError("definitions: document is too large")
    if declared is not None:
        try:
            if int(declared) != len(raw):
                raise DefinitionsError("definitions: download length mismatch")
        except ValueError as exc:
            raise DefinitionsError("definitions: invalid download length") from exc
    return raw


def _atomic_write(path: Path, raw: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    file_ops._atomic_write(path, raw)


def refresh(url: str = URL, *, cache: Path | None = None, timeout: float = 8.0,
            native_abi: int = DEFAULT_NATIVE_ABI, allow_older: bool = True) -> Definitions:
    raw = fetch(url, timeout=timeout)
    document = decode(raw, native_abi=native_abi)
    if not allow_older:
        active = current()
        bundled = _load_bundled_optional()
        floor = bundled if (bundled is not None and _is_strictly_newer(bundled, active)) else active
        if floor is not None and _is_strictly_newer(floor, document):
            LOG.info(
                "Definitions: ignored older remote document (%s < %s); keeping active definitions.",
                document.updated, floor.updated,
            )
            return floor
    adopt(document)
    target = cache_path() if cache is None else Path(cache)
    try:
        _atomic_write(target, raw)
    except OSError as exc:
        LOG.warning("Definitions: could not cache the published document (%s)", exc)
    LOG.info("Definitions: adopted %s", document.describe())
    return document


def module_pins() -> dict[str, tuple[str, ...]]:
    return dict(current().modules)


def native_document(document: Definitions | None = None) -> str:
    data = current() if document is None else document
    lines = ["DOLLY_DEFINITIONS 1", f"abi {DEFAULT_NATIVE_ABI}"]
    for name in sorted(data.engine_layouts):
        layout = data.engine_layouts[name]
        lines.append("+layout %s %s" % (
            name, " ".join(hex(layout[field]) for field in ENGINE_LAYOUT_FIELDS)))
    for profile in data.engine_profiles:
        lines.append("+engine %s %#x %s" % (
            profile.sha256, profile.image_size, profile.layout))
    for name in sorted(data.tier0_layouts):
        layout = data.tier0_layouts[name]
        line = "+cvar %s %s %d %d" % (
            name, " ".join(hex(layout[field]) for field in TIER0_LAYOUT_FIELDS),
            layout["data_slot"], int(layout["extended"]))
        if "season2_types" in layout:
            line += " %d" % layout["season2_types"]
        lines.append(line)
    for profile in data.tier0_profiles:
        lines.append("+tier0 %s %#x %s" % (
            profile.sha256, profile.image_size, profile.layout))
    for profile in data.client_profiles:
        signature = profile.signature.hex() if profile.signature else "-"
        mask = profile.signature_mask.hex() if profile.signature_mask else "-"
        lines.append(
            "+client %s %#x %#x %#x %#x %#x %#x %#x %#x %#x %s %s %s" % (
                profile.sha256, profile.image_size, profile.main_view_setup,
                profile.main_view_caller, profile.primary_vtable, profile.globals,
                profile.engine_client, profile.render_fraction,
                profile.camera_layout_revision, profile.view_setup_delegate,
                profile.setup_prologue.hex(), signature, mask))
    for rp in data.runtime_profiles:
        rc = rp.replay_camera
        if rc and "minimap_update" in rc:
            c0, c1, c2 = rc["minimap_callers"]
            lines.append(
                "+minimap %s %#x %#x %#x %#x %#x %#x %#x %s %s" % (
                    rp.client_sha256, rp.client_image_size, rc["minimap_update"],
                    c0, c1, c2, rc["minimap_vtable"], rc["minimap_range_read"],
                    rc["minimap_update_prefix"].hex(), rc["minimap_range_read_bytes"].hex()))
        fa = rp.follow_anchor
        if fa:
            lines.append(
                "+follow_anchor %s %#x %#x %#x %#x %#x %#x %#x %#x %#x %#x %#x %#x %#x %#x %#x %#x %#x" % (
                    rp.client_sha256, rp.client_image_size,
                    fa["controller"], fa["observer_base"], fa["composition"], fa["blend"],
                    fa["blend_caller"], fa["rig"], fa["manager"], fa["manager_table"],
                    fa["camera_table"], fa["controller_table"], fa["entity_list"],
                    fa["observer_table"], fa["services_table"], fa["pawn_table"],
                    fa["observer_services_offset"], fa["local_player_table"]))
        ar = rp.attach_runtime
        if ar:
            lines.append(
                "+attach_rt %s %#x %#x %#x %#x %#x %#x %#x %s" % (
                    rp.client_sha256, rp.client_image_size,
                    ar["entity_list"], ar["player_pawn_vtable"],
                    ar["familiar_clone_pawn_vtable"], ar["initializer"],
                    ar["entity_vtable"], ar["entity_global"], ar["initializer_bytes"].hex()))
    lines.append("end")
    return "\n".join(lines) + "\n"


def write_native(path: Path, document: Definitions | None = None) -> Path:
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    _atomic_write(target, native_document(document).encode("ascii"))
    return target
