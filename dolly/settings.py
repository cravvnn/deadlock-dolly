"""User-wide launcher, editor and capture preferences.

The capture-enabled switch intentionally never persists. Invalid preferences
raise on load so the UI can explain its fallback without changing the file.
An explicit save preserves invalid existing content in a sibling ``.invalid``
backup before replacing it atomically.
"""
from __future__ import annotations

from dataclasses import dataclass, field, replace
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile

from .bindings import CaptureBinding, DEFAULT_BINDING
from .editor_actions import (
    ACTION_LABELS, EditorBinding, bindings_from_dict, bindings_to_dict,
    REPLAY_LOOP_ACTIONS, SCENE_BUILDER_ACTIONS, SCENE_STUDIO_ACTIONS, SCENE_TRANSFORM_ACTIONS,
    default_action_bindings, validate_action_bindings,
)
from .file_ops import publish_new, replace_retrying, retry_locked
from .replays import DEFAULT_REPLAY_SORT_ID, REPLAY_SORT_IDS, parse_launch_options

SETTINGS_VERSION = 11
# 0.7.58 briefly saved the replay sort inside settings.json as version 12,
# which older Dolly copies refuse. It is still read, and rewritten as 11.
LEGACY_REPLAY_SORT_VERSION = 12
DEFAULT_RESHADE_BINDING = EditorBinding("F11")
MAX_SETTINGS_BYTES = 64 * 1024


@dataclass(frozen=True)
class AppSettings:
    capture_binding: CaptureBinding = field(default_factory=lambda: DEFAULT_BINDING)
    game_path: str = ""
    replay_folder: str = ""
    demo_path: str = ""
    launch_options: str = ""
    movement_speed: float = 320.0
    mouse_sensitivity: float = 0.12
    action_bindings: dict[str, EditorBinding | None] = field(default_factory=dict)
    reshade_binding: EditorBinding | None = field(default_factory=lambda: DEFAULT_RESHADE_BINDING)
    reshade_runtime_path: str = ""
    full_editor: bool = False
    ffmpeg_path: str = ""
    export_folder: str = ""
    # Legacy saved-field name: enables automatic release metadata checks only.
    # Downloading and installing still require an explicit Update now action.
    auto_updates: bool = True
    framing_grid_enabled: bool = False
    pause_after_capture: bool = False
    allow_mod_overrides: bool = False
    # Launch with stock assets only. Persisted in library.json, not settings.json,
    # so older Dolly copies can still read the shared settings file.
    skip_game_mods: bool = False
    # Temporary seasonal winter snow bypass + optional pre-winter map mount.
    # Persisted in library.json beside skip_game_mods for easy removal later.
    classic_map_no_snow: bool = False
    # Live replay stream engine: enabled by default with automatic classic fallback.
    # Persisted in library.json beside skip_game_mods for settings.json compatibility.
    fast_replay_engine: bool = True
    # Desktop interface scale preference ("auto" or "0.85".."2.0").
    # Persisted in library.json beside skip_game_mods for settings.json compatibility.
    ui_scale: str = "auto"
    nvidia_dlss: bool = False
    discord_presence: bool = True
    migration_warnings: tuple[str, ...] = field(default=(), compare=False, repr=False)
    # Set only when the file was 0.7.58's version 12: the caller moves this to
    # library.json and saves settings.json back as version 11.
    legacy_replay_sort: str | None = field(default=None, compare=False, repr=False)

    def __post_init__(self) -> None:
        if type(self.auto_updates) is not bool:
            raise ValueError("auto_updates must be a boolean.")
        if type(self.full_editor) is not bool:
            raise ValueError("full_editor must be a boolean.")
        if type(self.framing_grid_enabled) is not bool:
            raise ValueError("framing_grid_enabled must be a boolean.")
        if type(self.pause_after_capture) is not bool:
            raise ValueError("pause_after_capture must be a boolean.")
        if type(self.allow_mod_overrides) is not bool:
            raise ValueError("allow_mod_overrides must be a boolean.")
        if type(self.skip_game_mods) is not bool:
            raise ValueError("skip_game_mods must be a boolean.")
        if type(self.classic_map_no_snow) is not bool:
            raise ValueError("classic_map_no_snow must be a boolean.")
        if type(self.fast_replay_engine) is not bool:
            raise ValueError("fast_replay_engine must be a boolean.")
        from .ui.scale import UI_SCALE_IDS
        if self.ui_scale not in UI_SCALE_IDS:
            raise ValueError("ui_scale must be 'auto' or a supported display scale factor.")
        if type(self.nvidia_dlss) is not bool:
            raise ValueError("nvidia_dlss must be a boolean.")
        if type(self.discord_presence) is not bool:
            raise ValueError("discord_presence must be a boolean.")
        if self.legacy_replay_sort is not None and self.legacy_replay_sort not in REPLAY_SORT_IDS:
            raise ValueError("replay_sort must be a known replay library sort.")
        if not isinstance(self.capture_binding, CaptureBinding):
            raise ValueError("capture_binding must be a CaptureBinding.")
        # Validate here as well as at the JSON boundary before saving anything.
        CaptureBinding.from_dict(self.capture_binding.to_dict())
        for name in ("game_path", "replay_folder", "demo_path", "reshade_runtime_path", "ffmpeg_path", "export_folder"):
            value = getattr(self, name)
            if not isinstance(value, str) or len(value) > 32768 or any(ord(char) < 32 for char in value):
                raise ValueError(f"{name} must be a path without control characters.")
        parse_launch_options(self.launch_options)
        for name, low, high in (("movement_speed", 1.0, 10000.0), ("mouse_sensitivity", 0.001, 10.0)):
            value = getattr(self, name)
            if type(value) not in (int, float) or not low <= value <= high:
                raise ValueError(f"{name} must be a finite number between {low:g} and {high:g}.")
            object.__setattr__(self, name, float(value))
        if not isinstance(self.action_bindings, dict):
            raise ValueError("action_bindings must be a mapping of editor actions.")
        incoming = dict(self.action_bindings)
        if "capture" not in incoming:
            incoming["capture"] = self.capture_binding
        bindings = validate_action_bindings(incoming)
        capture = bindings["capture"]
        if capture is not None:
            legacy = CaptureBinding.from_dict(capture.to_dict())
            if self.capture_binding != DEFAULT_BINDING and self.capture_binding != legacy:
                raise ValueError("capture_binding and the capture editor action disagree. Use with_action_bindings to update bindings together.")
            object.__setattr__(self, "capture_binding", legacy)
        object.__setattr__(self, "action_bindings", bindings)
        object.__setattr__(self, "reshade_binding", validate_reshade_binding(self.reshade_binding, bindings))
        if (not isinstance(self.migration_warnings, tuple)
                or any(not isinstance(item, str) for item in self.migration_warnings)):
            raise ValueError("migration_warnings must be a tuple of messages.")

    def with_capture_binding(self, binding: CaptureBinding) -> AppSettings:
        if not isinstance(binding, CaptureBinding):
            raise ValueError("capture_binding must be a CaptureBinding.")
        bindings = dict(self.action_bindings)
        bindings["capture"] = EditorBinding.from_dict(binding.to_dict())
        return replace(self, capture_binding=binding, action_bindings=bindings, migration_warnings=())

    def with_action_bindings(self, bindings: dict[str, EditorBinding | None]) -> AppSettings:
        """Replace bindings and keep the external capture compatibility alias in sync."""
        normalized = validate_action_bindings(bindings)
        capture = normalized["capture"]
        legacy = CaptureBinding.from_dict(capture.to_dict()) if capture is not None else self.capture_binding
        return replace(self, capture_binding=legacy, action_bindings=normalized, migration_warnings=())

    def with_reshade_binding(self, binding: EditorBinding | None) -> AppSettings:
        return replace(self, reshade_binding=binding, migration_warnings=())


def validate_reshade_binding(binding, bindings):
    """Keep the optional menu shortcut separate from existing action IDs."""
    if binding is None:
        return None
    if not isinstance(binding, EditorBinding):
        raise ValueError("ReShade menu binding must be an EditorBinding or None.")
    binding = EditorBinding.from_dict(binding.to_dict())
    if binding.key in ("Ctrl", "Alt", "Shift"):
        raise ValueError("ReShade menu needs a keyboard key or mouse button, not a modifier alone.")
    for name, other in bindings.items():
        # Viewport-only object transforms (G/R/S/X/Y/Z) are checked among themselves;
        # Replay and Scene Studio shortcuts also check against ReShade.
        if name in SCENE_TRANSFORM_ACTIONS:
            continue
        if other is not None and (binding.vk, binding.modifiers) == (other.vk, other.modifiers):
            raise ValueError(f"{binding.label} is assigned to both ReShade menu and {ACTION_LABELS[name]}. Choose a different binding or clear one.")
    return binding


def _migrate_reshade_binding(bindings, warnings):
    binding = DEFAULT_RESHADE_BINDING
    if binding in bindings.values():
        warnings.append("Your existing F11 binding was kept. ReShade menu is unbound; choose a key in Controls.")
        return None
    return binding


def library_state_path() -> Path:
    return settings_path().parent / "library.json"


# Home page session mode (Replay or Stage) and the Stage map, kept in library.json
# beside the replay sort: settings.json must stay readable by older Dolly copies.
SESSION_MODES = ("replay", "stage")
DEFAULT_SESSION_MODE = "replay"
# The live maps Stage mode opens (dolly.stage_mode.STAGE_MAPS).
STAGE_MAP_IDS = ("dl_hideout", "dl_midtown")
DEFAULT_STAGE_MAP = "dl_hideout"
MAX_LIBRARY_STATE_BYTES = 4096


def normalize_session_mode(value) -> str:
    """``value`` when it is a known session mode, else Replay."""
    return value if isinstance(value, str) and value in SESSION_MODES else DEFAULT_SESSION_MODE


def normalize_stage_map(value) -> str:
    """``value`` when it is a supported Stage map, else the Hideout."""
    return value if isinstance(value, str) and value in STAGE_MAP_IDS else DEFAULT_STAGE_MAP


def _read_library_state(target: Path) -> dict:
    """library.json as a mapping; empty when missing, unreadable or not an object."""
    try:
        with target.open("rb") as handle:
            raw = json.loads(handle.read(MAX_LIBRARY_STATE_BYTES + 1).decode("utf-8"))
    except (OSError, ValueError, RecursionError):
        return {}
    return raw if isinstance(raw, dict) else {}


def _library_values(raw: dict) -> dict:
    """The valid preferences in ``raw``; anything invalid or unknown is dropped."""
    values = {}
    if raw.get("replay_sort") in REPLAY_SORT_IDS:
        values["replay_sort"] = raw["replay_sort"]
    if raw.get("session_mode") in SESSION_MODES:
        values["session_mode"] = raw["session_mode"]
    if raw.get("stage_map") in STAGE_MAP_IDS:
        values["stage_map"] = raw["stage_map"]
    if type(raw.get("skip_game_mods")) is bool:
        values["skip_game_mods"] = raw["skip_game_mods"]
    if type(raw.get("classic_map_no_snow")) is bool:
        values["classic_map_no_snow"] = raw["classic_map_no_snow"]
    if type(raw.get("fast_replay_engine")) is bool:
        values["fast_replay_engine"] = raw["fast_replay_engine"]
    from .ui.scale import UI_SCALE_IDS
    if raw.get("ui_scale") in UI_SCALE_IDS:
        values["ui_scale"] = raw["ui_scale"]
    for name in COLLAB_PREF_FIELDS:
        if name in raw and _valid_collab_pref(name, raw[name]):
            values[name] = raw[name]
    return values


# Stage Collab preferences, kept in library.json beside the session mode for the
# same reason: settings.json must stay readable by older Dolly copies.
COLLAB_PREF_FIELDS = ("collab_display_name", "collab_relay_url", "collab_lan_port")
COLLAB_NAME_MAX = 32
COLLAB_URL_MAX = 512


# Steam's account ids: a SteamID64 is this base plus the SteamID3 account id.
STEAM_ID64_BASE = 76561197960265728
_VDF_USER = re.compile(r'"(\d{17})"\s*\{((?:[^"\\}]|"(?:[^"\\]|\\.)*"|\\.)*)\}')
_VDF_PAIR = re.compile(r'"((?:[^"\\]|\\.)*)"\s*"((?:[^"\\]|\\.)*)"')


def _clean_collab_name(value) -> str:
    return "".join(ch for ch in str(value or "") if ch.isprintable()).strip()[:COLLAB_NAME_MAX].strip()


def _vdf_unescape(text: str) -> str:
    return re.sub(r"\\(.)", lambda m: m.group(1), text)


def parse_steam_login_users(text: str) -> list[dict]:
    """``loginusers.vdf`` -> one dict per account (lower-case keys, plus ``steamid``)."""
    users = []
    for match in _VDF_USER.finditer(str(text or "")):
        fields = {_vdf_unescape(key).lower(): _vdf_unescape(value)
                  for key, value in _VDF_PAIR.findall(match.group(2))}
        fields["steamid"] = match.group(1)
        users.append(fields)
    return users


def pick_steam_persona_name(users, active_uid3: int = 0, auto_login: str = "") -> str:
    """The signed-in account's PersonaName, clamped to ``COLLAB_NAME_MAX`` ("" when none).

    The account Steam reports as running (``ActiveUser``, a SteamID3) wins,
    then the auto-login account name, then the ``MostRecent`` account, then
    the newest ``Timestamp``.
    """
    users = [u for u in users if isinstance(u, dict) and _clean_collab_name(u.get("personaname"))]
    if not users:
        return ""
    chosen = None
    if active_uid3 and active_uid3 > 0:
        chosen = next((u for u in users if int(u["steamid"]) - STEAM_ID64_BASE == active_uid3), None)
    if chosen is None and auto_login:
        chosen = next((u for u in users if str(u.get("accountname", "")).lower() == auto_login.lower()), None)
    if chosen is None:
        chosen = next((u for u in users if str(u.get("mostrecent", "")).strip() == "1"), None)
    if chosen is None:
        def stamp(user):
            text = str(user.get("timestamp", "")).strip()
            return int(text) if text.isdigit() else -1
        chosen = max(users, key=stamp)
    return _clean_collab_name(chosen.get("personaname"))


def _steam_registry_user() -> tuple[int, str]:
    """(``ActiveProcess\\ActiveUser`` SteamID3, ``AutoLoginUser``) from HKCU; (0, "") off Windows."""
    if sys.platform != "win32":
        return 0, ""
    import winreg
    active, auto = 0, ""
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam\ActiveProcess") as handle:
            active = int(winreg.QueryValueEx(handle, "ActiveUser")[0] or 0)
    except (OSError, TypeError, ValueError):
        active = 0
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as handle:
            auto = str(winreg.QueryValueEx(handle, "AutoLoginUser")[0] or "")
    except (OSError, TypeError, ValueError):
        auto = ""
    return max(active, 0), auto


def detect_steam_persona_name(roots=None, *, active_uid3: int | None = None,
                              auto_login: str | None = None) -> str:
    """This machine's signed-in Steam PersonaName from ``config/loginusers.vdf``; "" when unknown."""
    try:
        if roots is None:
            from .launcher import _steam_roots
            roots = _steam_roots()
        if active_uid3 is None or auto_login is None:
            registry_uid, registry_auto = _steam_registry_user()
            active_uid3 = registry_uid if active_uid3 is None else active_uid3
            auto_login = registry_auto if auto_login is None else auto_login
        users: list[dict] = []
        for root in roots or ():
            path = Path(root) / "config" / "loginusers.vdf"
            try:
                text = path.read_text(encoding="utf-8", errors="replace")
            except OSError:
                continue
            users.extend(parse_steam_login_users(text))
        return pick_steam_persona_name(users, int(active_uid3 or 0), str(auto_login or ""))
    except Exception:  # noqa: BLE001 - a missing or odd Steam install is not an error
        return ""


def _os_user_name() -> str:
    try:
        import getpass
        return _clean_collab_name(getpass.getuser())
    except Exception:  # noqa: BLE001 - no user name source on this machine
        return ""


def default_collab_display_name() -> str:
    """The Steam PersonaName, else the OS user name (clamped), else "Player"."""
    return detect_steam_persona_name() or _os_user_name() or "Player"


def _valid_collab_pref(name: str, value) -> bool:
    if name == "collab_lan_port":
        return type(value) is int and 1 <= value <= 65535
    if not isinstance(value, str) or any(not ch.isprintable() for ch in value):
        return False
    if name == "collab_display_name":
        return 0 < len(value.strip()) <= COLLAB_NAME_MAX
    return 0 < len(value) <= COLLAB_URL_MAX and value.split("://", 1)[0].lower() in ("ws", "wss")


@dataclass(frozen=True)
class CollabPrefs:
    collab_display_name: str = ""
    collab_relay_url: str = ""
    collab_lan_port: int = 47830

    def __post_init__(self) -> None:
        if not self.collab_display_name:
            object.__setattr__(self, "collab_display_name", default_collab_display_name())
        if not self.collab_relay_url:
            from .collab_protocol import relay_url
            object.__setattr__(self, "collab_relay_url", relay_url())
        for name in COLLAB_PREF_FIELDS:
            if not _valid_collab_pref(name, getattr(self, name)):
                raise ValueError(f"{name} is invalid.")
        object.__setattr__(self, "collab_display_name", self.collab_display_name.strip())


def load_collab_prefs(path: str | os.PathLike[str] | None = None) -> CollabPrefs:
    """Saved Stage Collab display name, relay URL and LAN port; defaults when missing.

    No saved name means the Steam PersonaName. A saved name equal to the OS
    user name (what builds before Steam detection saved) gives way to the
    Steam name too; any other saved name is the user's own and is kept.
    """
    target = Path(path) if path is not None else library_state_path()
    values = {name: value for name, value in _library_values(_read_library_state(target)).items()
              if name in COLLAB_PREF_FIELDS}
    saved = _clean_collab_name(values.get("collab_display_name"))
    if saved and saved == _os_user_name():
        steam = detect_steam_persona_name()
        if steam:
            values["collab_display_name"] = steam
    return CollabPrefs(**values)


def save_collab_prefs(prefs: CollabPrefs, path: str | os.PathLike[str] | None = None) -> None:
    """Atomically save the Stage Collab preferences beside the settings file.

    The display name is saved only when it is a custom one: the Steam name is
    detected afresh on every start, so a Steam rename carries over.
    """
    if not isinstance(prefs, CollabPrefs):
        raise ValueError("prefs must be CollabPrefs.")
    values = {name: getattr(prefs, name) for name in COLLAB_PREF_FIELDS}
    remove = ()
    steam = detect_steam_persona_name()
    if steam and values["collab_display_name"] == steam:
        values.pop("collab_display_name")
        remove = ("collab_display_name",)
    _save_library_state(values, path, remove=remove)


def load_skip_game_mods(path: str | os.PathLike[str] | None = None) -> bool:
    """Saved "Skip game mods (vanilla assets)" choice; off when missing or invalid."""
    target = Path(path) if path is not None else library_state_path()
    value = _read_library_state(target).get("skip_game_mods")
    return value if type(value) is bool else False


def save_skip_game_mods(enabled: bool, path: str | os.PathLike[str] | None = None) -> None:
    """Atomically save the vanilla-assets launch choice beside the settings file."""
    if type(enabled) is not bool:
        raise ValueError("skip_game_mods must be a boolean.")
    _save_library_state({"skip_game_mods": enabled}, path)


def load_classic_map_no_snow(path: str | os.PathLike[str] | None = None) -> bool:
    """Saved "Classic map (no snow)" choice; off when missing or invalid."""
    target = Path(path) if path is not None else library_state_path()
    value = _read_library_state(target).get("classic_map_no_snow")
    return value if type(value) is bool else False


def save_classic_map_no_snow(enabled: bool, path: str | os.PathLike[str] | None = None) -> None:
    """Atomically save the seasonal classic-map choice beside the settings file."""
    if type(enabled) is not bool:
        raise ValueError("classic_map_no_snow must be a boolean.")
    _save_library_state({"classic_map_no_snow": enabled}, path)


def load_fast_replay_engine(path: str | os.PathLike[str] | None = None) -> bool:
    """Saved replay stream engine choice; on by default when missing or invalid."""
    target = Path(path) if path is not None else library_state_path()
    value = _read_library_state(target).get("fast_replay_engine")
    return value if type(value) is bool else True


def save_fast_replay_engine(enabled: bool, path: str | os.PathLike[str] | None = None) -> None:
    """Atomically save the Fast Replay Engine choice beside the settings file."""
    if type(enabled) is not bool:
        raise ValueError("fast_replay_engine must be a boolean.")
    _save_library_state({"fast_replay_engine": enabled}, path)


def load_ui_scale(path: str | os.PathLike[str] | None = None) -> str:
    """Saved desktop interface scale choice; ``"auto"`` when missing or invalid."""
    from .ui.scale import UI_SCALE_IDS
    target = Path(path) if path is not None else library_state_path()
    value = _read_library_state(target).get("ui_scale")
    return value if value in UI_SCALE_IDS else "auto"


def save_ui_scale(scale_id: str, path: str | os.PathLike[str] | None = None) -> None:
    """Atomically save the desktop interface scale choice beside the settings file."""
    from .ui.scale import UI_SCALE_IDS
    if scale_id not in UI_SCALE_IDS:
        raise ValueError("ui_scale must be 'auto' or a supported display scale factor.")
    _save_library_state({"ui_scale": scale_id}, path)


def load_replay_sort(path: str | os.PathLike[str] | None = None) -> str:
    """Saved replay library sort; newest first when missing or unreadable.

    Kept out of settings.json on purpose: older Dolly versions refuse a
    settings file with fields they do not know.
    """
    target = Path(path) if path is not None else library_state_path()
    value = _read_library_state(target).get("replay_sort")
    return value if value in REPLAY_SORT_IDS else DEFAULT_REPLAY_SORT_ID


def load_session_mode(path: str | os.PathLike[str] | None = None) -> tuple[str, str]:
    """Saved (session mode, Stage map); Replay and the Hideout when missing or invalid."""
    target = Path(path) if path is not None else library_state_path()
    raw = _read_library_state(target)
    return normalize_session_mode(raw.get("session_mode")), normalize_stage_map(raw.get("stage_map"))


def save_replay_sort(sort_id: str, path: str | os.PathLike[str] | None = None) -> None:
    """Atomically save the replay library sort beside the settings file."""
    if sort_id not in REPLAY_SORT_IDS:
        raise ValueError("replay_sort must be a known replay library sort.")
    _save_library_state({"replay_sort": sort_id}, path)


def save_session_mode(mode: str, stage_map: str, path: str | os.PathLike[str] | None = None) -> None:
    """Atomically save the home page session mode and Stage map beside the settings file."""
    if mode not in SESSION_MODES:
        raise ValueError("session_mode must be replay or stage.")
    if stage_map not in STAGE_MAP_IDS:
        raise ValueError("stage_map must be dl_hideout or dl_midtown.")
    _save_library_state({"session_mode": mode, "stage_map": stage_map}, path)


def _save_library_state(updates: dict, path: str | os.PathLike[str] | None, *, remove=()) -> None:
    """Merge ``updates`` into library.json's valid preferences (dropping ``remove``) and
    replace it atomically."""
    target = Path(path) if path is not None else library_state_path()
    target.parent.mkdir(parents=True, exist_ok=True)
    values = {**_library_values(_read_library_state(target)), **updates}
    for name in remove:
        values.pop(name, None)
    data = (json.dumps({"version": 1, **values}, indent=2) + "\n").encode("utf-8")
    temporary: Path | None = None
    try:
        with tempfile.NamedTemporaryFile(mode="wb", dir=target.parent, prefix=target.name + ".",
                                         suffix=".tmp", delete=False) as handle:
            temporary = Path(handle.name)
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        replace_retrying(temporary, target)
        temporary = None
    finally:
        if temporary is not None:
            try:
                temporary.unlink(missing_ok=True)
            except OSError:
                pass


def reshade_config_path() -> Path:
    return settings_path().parent / "ReShade" / "ReShade.ini"


def settings_path() -> Path:
    """Return the per-user settings path, shared by extracted Dolly versions."""
    appdata = os.environ.get("APPDATA")
    base = Path(appdata) if appdata and appdata.strip() else Path.home() / ".config"
    return base / "DeadlockDolly" / "settings.json"


def _unique_object(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate settings field: {key}.")
        result[key] = value
    return result


def _decode_settings(data: bytes) -> AppSettings:
    if len(data) > MAX_SETTINGS_BYTES:
        raise ValueError("Dolly settings exceed the 64 KiB size limit.")
    try:
        raw = json.loads(data.decode("utf-8"), object_pairs_hook=_unique_object)
    except (UnicodeDecodeError, json.JSONDecodeError, RecursionError) as exc:
        raise ValueError("Dolly settings are not valid UTF-8 JSON.") from exc
    if not isinstance(raw, dict) or "version" not in raw:
        raise ValueError("Dolly settings must contain a version and preferences.")
    if type(raw["version"]) is not int or raw["version"] not in (1, 2, 3, 4, 5, 6, 7, 8, 9, 10, SETTINGS_VERSION, LEGACY_REPLAY_SORT_VERSION):
        raise ValueError(f"Unsupported Dolly settings version: {raw['version']!r}.")
    if raw["version"] == 1:
        if set(raw) != {"version", "capture_binding"}:
            raise ValueError("Version 1 Dolly settings must contain version and capture_binding only.")
        capture = CaptureBinding.from_dict(raw["capture_binding"])
        bindings = default_action_bindings(capture)
        warnings = []
        # Preserve a user's old binding, explicitly clearing a newly introduced
        # conflicting default instead of silently assigning the key two actions.
        for name, binding in bindings.items():
            if (name != "capture" and name not in SCENE_TRANSFORM_ACTIONS
                    and binding == bindings["capture"]):
                bindings[name] = None
                warnings.append(f"Your existing capture key {capture.label} was kept. {ACTION_LABELS[name]} is unbound because its new default conflicts; choose a replacement in Controls.")
        reshade_binding = _migrate_reshade_binding(bindings, warnings)
        return AppSettings(capture_binding=capture, action_bindings=bindings,
                           reshade_binding=reshade_binding, migration_warnings=tuple(warnings))
    fields = {"capture_binding", "game_path", "replay_folder", "demo_path", "launch_options",
              "movement_speed", "mouse_sensitivity", "action_bindings"}
    if raw["version"] >= 3:
        fields |= {"reshade_binding", "reshade_runtime_path"}
    if raw["version"] >= 4:
        fields.add("full_editor")
    if raw["version"] >= 5:
        # Keep either saved value; False remains an automatic-check opt-out.
        fields |= {"ffmpeg_path", "auto_updates"}
    if raw["version"] >= 6:
        fields.add("framing_grid_enabled")
    if raw["version"] >= 7:
        fields.add("export_folder")
    if raw["version"] >= 8:
        fields.add("pause_after_capture")
    if raw["version"] >= 9:
        fields.add("allow_mod_overrides")
    if raw["version"] >= 10:
        fields.add("discord_presence")
    if raw["version"] >= 11:
        fields.add("nvidia_dlss")
    if raw["version"] == LEGACY_REPLAY_SORT_VERSION:
        fields.add("replay_sort")
    if set(raw) != fields | {"version"}:
        raise ValueError(f"Version {raw['version']} Dolly settings have missing or unknown preference fields.")
    values = {name: raw[name] for name in fields}
    if "replay_sort" in values:
        values["legacy_replay_sort"] = values.pop("replay_sort")
    values["capture_binding"] = CaptureBinding.from_dict(raw["capture_binding"])
    raw_bindings = raw["action_bindings"]
    loop_warnings = []
    if isinstance(raw_bindings, dict):
        # Older settings files omit newly added Scene Studio shortcuts: if the
        # user previously bound any Replay or Scene key to one of their new
        # defaults, keep the user's binding and leave the new shortcut unbound.
        saved_chords = set()
        owners = {}
        for owner, entry in raw_bindings.items():
            if isinstance(entry, dict) and set(entry) == {"key", "ctrl", "alt", "shift"}:
                try:
                    b = EditorBinding.from_dict(entry)
                except ValueError:
                    continue
                chord = (b.vk, b.modifiers)
                saved_chords.add(chord)
                owners.setdefault(chord, owner)
        raw_reshade = raw.get("reshade_binding")
        if isinstance(raw_reshade, dict) and set(raw_reshade) == {"key", "ctrl", "alt", "shift"}:
            try:
                b = EditorBinding.from_dict(raw_reshade)
            except ValueError:
                pass
            else:
                chord = (b.vk, b.modifiers)
                saved_chords.add(chord)
                owners.setdefault(chord, "reshade_binding")
        if saved_chords:
            defaults = default_action_bindings()
            patched = dict(raw_bindings)
            for name in SCENE_STUDIO_ACTIONS:
                if name not in patched:
                    default_b = defaults[name]
                    if default_b is not None and (default_b.vk, default_b.modifiers) in saved_chords:
                        patched[name] = None
            # The B-12 replay loop shortcuts: a saved chord that already uses one
            # of their defaults keeps its action; the new shortcut loads unbound.
            for name in REPLAY_LOOP_ACTIONS:
                if name not in patched:
                    default_b = defaults[name]
                    chord = (default_b.vk, default_b.modifiers)
                    if chord in saved_chords:
                        patched[name] = None
                        owner_key = owners.get(chord)
                        if owner_key == "reshade_binding":
                            owner = "ReShade overlay"
                        else:
                            owner = ACTION_LABELS.get(owner_key, "another shortcut")
                        loop_warnings.append(f"{ACTION_LABELS[name]} has no shortcut: {default_b.label} "
                                             f"is already used by {owner}.")
            raw_bindings = patched
    values["action_bindings"] = bindings_from_dict(raw_bindings)
    if raw["version"] == 2:
        warnings = []
        values["reshade_binding"] = _migrate_reshade_binding(values["action_bindings"], warnings)
        values["migration_warnings"] = tuple(warnings)
    else:
        value = raw["reshade_binding"]
        values["reshade_binding"] = EditorBinding.from_dict(value) if value is not None else None
    if loop_warnings:
        values["migration_warnings"] = tuple(values.get("migration_warnings", ())) + tuple(loop_warnings)
    return AppSettings(**values)


def load_settings(path: str | os.PathLike[str] | None = None) -> AppSettings:
    """Load preferences; missing files use defaults, invalid files raise.

    This function never writes or renames anything. The UI should catch
    ``ValueError`` and ``OSError``, explain the problem, and use ``AppSettings()``.
    """
    target = Path(path) if path is not None else settings_path()

    def read() -> bytes:
        with target.open("rb") as handle:
            return handle.read(MAX_SETTINGS_BYTES + 1)

    try:
        data = retry_locked(read)  # A scanner may hold the file just after a save.
    except FileNotFoundError:
        return _with_library_prefs(AppSettings(), target)
    except OSError:
        # The file exists but could not be read (locked, permissions). Whoever
        # falls back to defaults must not silently replace it on the next save.
        _UNREAD.add(os.path.normcase(os.path.abspath(target)))
        raise
    return _with_library_prefs(_decode_settings(data), target)


def _with_library_prefs(settings: AppSettings, target: Path) -> AppSettings:
    """Overlay the preferences kept in library.json beside ``target``."""
    library = target.parent / "library.json"
    skip = load_skip_game_mods(library)
    fast = load_fast_replay_engine(library)
    classic = load_classic_map_no_snow(library)
    scale_pref = load_ui_scale(library)
    if (skip == settings.skip_game_mods and fast == settings.fast_replay_engine
            and classic == settings.classic_map_no_snow and scale_pref == settings.ui_scale):
        return settings
    return replace(settings, skip_game_mods=skip, fast_replay_engine=fast,
                   classic_map_no_snow=classic, ui_scale=scale_pref)


# Settings files whose last load failed with an I/O error in this process.
_UNREAD: set[str] = set()


def _backup_invalid_settings(target: Path) -> None:
    """Preserve content an explicit save would otherwise lose.

    That is malformed content, and any content of a file this process failed
    to read earlier (the save would be built from defaults, not from it). If
    it still cannot be read, the save fails rather than replacing it unseen.
    """
    unread = os.path.normcase(os.path.abspath(target)) in _UNREAD
    try:
        with target.open("rb") as handle:
            data = handle.read(MAX_SETTINGS_BYTES + 1)
    except FileNotFoundError:
        return
    try:
        _decode_settings(data)
        if unread:
            raise ValueError("kept because an earlier load failed")
    except ValueError:
        staging: Path | None = None
        try:
            with tempfile.NamedTemporaryFile(
                mode="wb", dir=target.parent, prefix=target.name + ".",
                suffix=".invalid.tmp", delete=False,
            ) as destination:
                staging = Path(destination.name)
                with target.open("rb") as source:
                    shutil.copyfileobj(source, destination)
                destination.flush()
                os.fsync(destination.fileno())
            published = staging.with_suffix("")
            publish_new(staging, published)
        finally:
            if staging is not None:
                try:
                    staging.unlink(missing_ok=True)
                except OSError:
                    pass  # A leftover stage must not mask the backup result.


def save_settings(
    settings: AppSettings, path: str | os.PathLike[str] | None = None,
) -> None:
    """Atomically save preferences, retaining a backup of invalid old content.

    Saving failures raise and leave the original file in place. Backups are
    named ``settings.json.<unique>.invalid`` in the same folder.
    """
    if not isinstance(settings, AppSettings):
        raise ValueError("settings must be an AppSettings instance.")
    payload = {
        "version": SETTINGS_VERSION,
        "full_editor": settings.full_editor,
        "ffmpeg_path": settings.ffmpeg_path,
        "export_folder": settings.export_folder,
        "auto_updates": settings.auto_updates,
        "framing_grid_enabled": settings.framing_grid_enabled,
        "pause_after_capture": settings.pause_after_capture,
        "allow_mod_overrides": settings.allow_mod_overrides,
        "discord_presence": settings.discord_presence,
        "nvidia_dlss": settings.nvidia_dlss,
        "capture_binding": settings.capture_binding.to_dict(),
        "game_path": settings.game_path,
        "replay_folder": settings.replay_folder,
        "demo_path": settings.demo_path,
        "launch_options": settings.launch_options,
        "movement_speed": settings.movement_speed,
        "mouse_sensitivity": settings.mouse_sensitivity,
        "action_bindings": bindings_to_dict(settings.action_bindings),
        "reshade_binding": settings.reshade_binding.to_dict() if settings.reshade_binding is not None else None,
        "reshade_runtime_path": settings.reshade_runtime_path,
    }
    data = (json.dumps(payload, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
    _decode_settings(data)
    target = Path(path) if path is not None else settings_path()
    target.parent.mkdir(parents=True, exist_ok=True)
    temporary: Path | None = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="wb", dir=target.parent, prefix=target.name + ".",
            suffix=".tmp", delete=False,
        ) as handle:
            temporary = Path(handle.name)
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        _backup_invalid_settings(target)
        replace_retrying(temporary, target)
        _UNREAD.discard(os.path.normcase(os.path.abspath(target)))
        library = target.parent / "library.json"
        if load_skip_game_mods(library) != settings.skip_game_mods:
            save_skip_game_mods(settings.skip_game_mods, library)
        if load_fast_replay_engine(library) != settings.fast_replay_engine:
            save_fast_replay_engine(settings.fast_replay_engine, library)
        if load_classic_map_no_snow(library) != settings.classic_map_no_snow:
            save_classic_map_no_snow(settings.classic_map_no_snow, library)
        if load_ui_scale(library) != settings.ui_scale:
            save_ui_scale(settings.ui_scale, library)
    finally:
        if temporary is not None:
            try:
                temporary.unlink(missing_ok=True)
            except OSError:
                pass  # Best-effort cleanup must preserve the save result.
