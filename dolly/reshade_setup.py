"""Point the private ReShade config at Dolly's bundled and custom shader libraries.

Dolly ships shaders and a preset but never the ReShade runtime. This module
only edits the per-user config Dolly already hands to the user's own runtime
(``settings.reshade_config_path``), so the bundled library, persistent user
custom effects folder, and any extra external FX libraries are discoverable
(including nested shader packs via ``\\**``) without touching a global ReShade
installation.
"""
from __future__ import annotations

import ctypes
from pathlib import Path
import ntpath
import os
import re
import secrets
import struct
import sys
import tempfile
import time

from .file_ops import publish_new, replace_retrying

PRESET_NAME = "Deadlock-Dolly.ini"
CUSTOM_FOLDER_NAME = "Custom"
_CUSTOM_README_NAME = "README.txt"
_CUSTOM_README_TEXT = (
    "Deadlock Dolly - Custom ReShade Effects\r\n"
    "=======================================\r\n"
    "\r\n"
    "Drop custom .fx / .fxh files or unzipped shader packs (iMMERSE, AstrayFX,\r\n"
    "qUINT, Prod80, OtisFX, SweetFX, etc.) into Shaders\\ and custom LUTs /\r\n"
    "textures into Textures\\. Subfolders are scanned recursively.\r\n"
    "\r\n"
    "After adding or editing shaders, click Reload inside ReShade's in-game\r\n"
    "menu to compile them right away (no restart required).\r\n"
    "\r\n"
    "Dolly never clears or overwrites this folder during updates.\r\n"
)
_SHADER_RELATIVE = Path("third_party") / "reshade_shaders"
_PRESET_RELATIVE = Path("assets") / "reshade" / PRESET_NAME
OVERLAY_KEY_OFF = "0,0,0,0"
DEPTH_PREPROCESSOR_DEFS: tuple[tuple[str, str], ...] = (
    ("RESHADE_DEPTH_INPUT_IS_UPSIDE_DOWN", "0"),
    ("RESHADE_DEPTH_INPUT_IS_REVERSED", "1"),
    ("RESHADE_DEPTH_INPUT_IS_LOGARITHMIC", "0"),
)

_IMAGE_FILE_MACHINE_AMD64 = 0x8664
_IMAGE_FILE_MACHINE_I386 = 0x014C
_REQUIRED_RESHADE_EXPORTS = ("ReShadeCreateEffectRuntime", "ReShadeRegisterAddon")
_DLL_INSPECT_CACHE: dict[tuple[str, int, int], dict[str, object]] = {}
_RUNTIME_ISSUE_CACHE: dict[tuple[str, str], tuple[float, str | None]] = {}
_RUNTIME_LABEL_CACHE: dict[str, tuple[float, str]] = {}
_LOG_ERROR_CACHE: dict[tuple[str, int, int], dict[str, object]] = {}
_RESHADE_SESSION_MARKER = "Initializing crosire's ReShade"
_RESHADE_LOG_TAIL_BYTES = 512 * 1024
_RESHADE_COMPILE_FAIL_RE = re.compile(r"Failed to compile\s+'([^']+)'", re.IGNORECASE)
_RESHADE_FX_ERROR_RE = re.compile(r"([^\s'\"<>|]+?\.fxh?)\(\d+,\s*\d+(?:-\d+)?\):\s*(?:preprocessor\s+)?error\b", re.IGNORECASE)
_RESHADE_INPUT_WARN = "Cannot capture input for window"
_RESHADE_BENIGN_API_PROBE = "Failed to register add-on, because the requested API version"


def _candidate_roots() -> list[Path]:
    from .runtime import resource_root

    try:
        root = resource_root()
    except (ImportError, OSError, ValueError):
        return []
    return [root, root / "_internal"]


def bundled_shader_paths() -> tuple[Path | None, Path | None]:
    for root in _candidate_roots():
        shaders = root / _SHADER_RELATIVE / "Shaders"
        if shaders.is_dir():
            textures = root / _SHADER_RELATIVE / "Textures"
            return shaders, (textures if textures.is_dir() else None)
    return None, None


def bundled_preset() -> Path | None:
    for root in _candidate_roots():
        preset = root / _PRESET_RELATIVE
        if preset.is_file():
            return preset
    return None


def custom_effects_root(config_path) -> Path:
    return Path(str(config_path)).expanduser().parent / CUSTOM_FOLDER_NAME


def reshade_log_path(config_path) -> Path:
    """Return the ReShade.log path written beside Dolly's private ReShade.ini."""
    return Path(str(config_path)).expanduser().parent / "ReShade.log"


def summarize_reshade_log_errors(log_path, *, max_effects: int = 5) -> dict[str, object]:
    """Parse the latest ReShade session in ``ReShade.log`` for shader/effect errors.

    Results are cached by ``(path, mtime_ns, size)`` so polling from the desktop
    refresh loop performs zero file reads unless ReShade wrote new output.
    """
    path = Path(str(log_path)).expanduser()
    empty: dict[str, object] = {
        "log_exists": False,
        "log_path": path,
        "count": 0,
        "failed_effects": [],
        "error_lines": [],
        "summary": "",
        "signature": None,
    }
    try:
        st = path.stat()
    except OSError:
        return empty

    cache_key = (str(path), st.st_mtime_ns, st.st_size)
    cached = _LOG_ERROR_CACHE.get(cache_key)
    if cached is not None:
        return {
            **cached,
            "failed_effects": list(cached["failed_effects"]),
            "error_lines": list(cached["error_lines"]),
        }

    try:
        with path.open("rb") as handle:
            if st.st_size > _RESHADE_LOG_TAIL_BYTES:
                handle.seek(st.st_size - _RESHADE_LOG_TAIL_BYTES)
            raw = handle.read()
    except OSError:
        return empty

    text = raw.decode("utf-8", errors="replace")
    marker_idx = text.rfind(_RESHADE_SESSION_MARKER)
    session_text = text[marker_idx:] if marker_idx >= 0 else text

    failed_effects: list[str] = []
    seen_effects: set[str] = set()
    error_lines: list[str] = []
    seen_lines: set[str] = set()
    input_warn_seen = False

    def _add_effect(raw_name: str) -> None:
        base = ntpath.basename(raw_name.replace("/", "\\").strip())
        if not base:
            return
        key = base.lower()
        if key not in seen_effects:
            seen_effects.add(key)
            failed_effects.append(base)

    for raw_line in session_text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        is_error_entry = "| ERROR |" in line
        is_input_warn = _RESHADE_INPUT_WARN in line
        if is_error_entry and _RESHADE_BENIGN_API_PROBE in line:
            continue
        if is_input_warn:
            input_warn_seen = True
        if is_error_entry:
            body = line.split("| ERROR |", 1)[1].strip()
        elif is_input_warn and "| WARN" in line:
            body = line.split("|", 2)[-1].strip()
        else:
            body = line
        matched_compile = _RESHADE_COMPILE_FAIL_RE.search(body)
        if matched_compile:
            _add_effect(matched_compile.group(1))
        matched_fx = _RESHADE_FX_ERROR_RE.search(body)
        if matched_fx:
            _add_effect(matched_fx.group(1))
        if is_error_entry or is_input_warn or matched_compile or matched_fx:
            if body and body not in seen_lines:
                seen_lines.add(body)
                error_lines.append(body)

    count = len(failed_effects) if failed_effects else len(error_lines)
    summary = ""
    if failed_effects:
        shown = ", ".join(failed_effects[:max_effects])
        extra = f" (+{len(failed_effects) - max_effects} more)" if len(failed_effects) > max_effects else ""
        noun = "effect" if len(failed_effects) == 1 else "effects"
        summary = f"{len(failed_effects)} {noun} failed to compile ({shown}{extra}). Click Open ReShade log for details."
    elif input_warn_seen:
        summary = (
            "ReShade could not capture game input (disable external overlays or restart). "
            "Click Open ReShade log for details."
        )
    elif error_lines:
        noun = "error" if len(error_lines) == 1 else "errors"
        summary = f"ReShade logged {len(error_lines)} {noun}. Click Open ReShade log for details."

    result: dict[str, object] = {
        "log_exists": True,
        "log_path": path,
        "count": count,
        "failed_effects": failed_effects,
        "error_lines": error_lines[:20],
        "summary": summary,
        "signature": (st.st_mtime_ns, st.st_size, tuple(failed_effects), len(error_lines)) if count else None,
    }
    if len(_LOG_ERROR_CACHE) > 16:
        _LOG_ERROR_CACHE.clear()
    _LOG_ERROR_CACHE[cache_key] = {
        **result,
        "failed_effects": list(failed_effects),
        "error_lines": list(result["error_lines"]),
    }
    return result


def ensure_custom_effects_dir(config_path) -> Path:
    """Ensure the persistent user custom effects folder structure exists."""
    root = custom_effects_root(config_path)
    (root / "Shaders").mkdir(parents=True, exist_ok=True)
    (root / "Textures").mkdir(parents=True, exist_ok=True)
    readme = root / _CUSTOM_README_NAME
    if not readme.exists() and not readme.is_symlink():
        try:
            readme.write_bytes(_CUSTOM_README_TEXT.encode("utf-8"))
        except OSError:
            pass
    return root


def custom_effect_paths(config_path) -> tuple[Path | None, Path | None]:
    """Return recursive-ready (shaders_root, textures_root) for user custom effects.

    Using ``Custom`` as the base (emitted as ``...\\Custom\\**``) lets ReShade
    recursively scan ``Custom\\Shaders\\...``, ``Custom\\Textures\\...``, and
    any whole shader pack unzipped directly into ``Custom\\`` without scanning
    the same directory twice.
    """
    try:
        root = ensure_custom_effects_dir(config_path)
    except OSError:
        return None, None
    return root, root


def _has_direct_effects(folder: Path) -> bool:
    try:
        return folder.is_dir() and next(folder.glob("*.fx"), None) is not None
    except OSError:
        return False


def _has_effects(folder: Path) -> bool:
    if not folder.is_dir():
        return False
    try:
        for _dirpath, _dirnames, filenames in os.walk(folder):
            for name in filenames:
                if name.lower().endswith(".fx"):
                    return True
    except OSError:
        return False
    return False


def _has_headers_or_textures(folder: Path) -> bool:
    if not folder.is_dir():
        return False
    exts = (".fx", ".fxh", ".png", ".jpg", ".jpeg", ".dds", ".tga", ".bmp")
    try:
        for _dirpath, _dirnames, filenames in os.walk(folder):
            for name in filenames:
                if name.lower().endswith(exts):
                    return True
    except OSError:
        return False
    return False


def library_paths(root) -> tuple[Path | None, Path | None]:
    base = Path(str(root)).expanduser()
    shaders_sub = base / "Shaders"
    textures_sub = base / "Textures"
    if shaders_sub.is_dir() and _has_effects(shaders_sub):
        shaders: Path | None = shaders_sub
    elif _has_effects(base):
        shaders = base
    else:
        shaders = None
    textures: Path | None = None
    for candidate in (textures_sub, base.parent / "Textures"):
        if candidate.is_dir():
            textures = candidate
            break
    if textures is None and shaders is not None and _has_headers_or_textures(base):
        textures = base
    return shaders, textures


def discover_library(runtime_path) -> Path | None:
    try:
        base = Path(str(runtime_path)).expanduser().parent
    except (OSError, ValueError):
        return None
    seen: set[str] = set()
    # Dedicated shader folders beside or above the DLL may contain nested packs.
    for root in (base, base.parent):
        for candidate in (root / "reshade-shaders", root / "reshade_shaders", root / "Shaders"):
            key = _normalize_path(str(candidate))
            if key in seen:
                continue
            seen.add(key)
            shaders, _ = library_paths(candidate)
            if shaders is not None:
                return candidate
    # Only treat the bare DLL folder itself as an FX library if .fx files sit
    # directly next to the DLL (never recurse across Desktop / Downloads).
    if _has_direct_effects(base):
        return base
    return None


def library_issue(selected) -> str | None:
    candidate = Path(str(selected)).expanduser()
    if not candidate.is_dir():
        return (f"ReShade FX library folder missing: {candidate}. Choose the folder that "
                "contains your .fx shaders.")
    if not _has_effects(candidate) and not _has_effects(candidate / "Shaders"):
        return (f"No .fx shader files found inside {candidate} (including subfolders). "
                "Choose a folder containing ReShade .fx shaders, or drop custom effects into "
                "Dolly's Custom FX folder.")
    return None


def _rva_to_offset(rva: int, sections: list[tuple[int, int, int, int]]) -> int | None:
    for vaddr, vsize, raw_ptr, raw_size in sections:
        span = max(vsize, raw_size)
        if vaddr <= rva < vaddr + span:
            offset = raw_ptr + (rva - vaddr)
            return offset if offset < raw_ptr + raw_size else None
    return None


def _read_win_file_version(path: Path) -> tuple[str | None, int | None]:
    if sys.platform != "win32":
        return None, None
    try:
        version_dll = ctypes.windll.version
    except OSError:
        return None, None
    handle = ctypes.c_uint32(0)
    text = str(path)
    size = version_dll.GetFileVersionInfoSizeW(ctypes.c_wchar_p(text), ctypes.byref(handle))
    if not size or size > 1024 * 1024:
        return None, None
    buf = ctypes.create_string_buffer(size)
    if not version_dll.GetFileVersionInfoW(ctypes.c_wchar_p(text), 0, size, buf):
        return None, None
    fixed_ptr = ctypes.c_void_p()
    fixed_len = ctypes.c_uint(0)
    if not version_dll.VerQueryValueW(buf, ctypes.c_wchar_p("\\"), ctypes.byref(fixed_ptr),
                                      ctypes.byref(fixed_len)):
        return None, None
    if not fixed_ptr.value or fixed_len.value < 16:
        return None, None
    raw = ctypes.string_at(fixed_ptr.value, 16)
    sig, _struc, file_ms, file_ls = struct.unpack("<4I", raw)
    if sig != 0xFEEF04BD:
        return None, None
    major = (file_ms >> 16) & 0xFFFF
    minor = file_ms & 0xFFFF
    patch = (file_ls >> 16) & 0xFFFF
    return f"{major}.{minor}.{patch}", major


def inspect_runtime_dll(selected) -> dict[str, object]:
    """Safely inspect a candidate ReShade DLL without loading or executing it."""
    candidate = Path(str(selected)).expanduser()
    try:
        st = candidate.stat()
    except OSError:
        return {"exists": False, "is_pe": False, "is_64bit": False,
                "has_addon_api": False, "version": None, "major": None}
    key = (str(candidate), st.st_mtime_ns, st.st_size)
    cached = _DLL_INSPECT_CACHE.get(key)
    if cached is not None:
        return dict(cached)

    info: dict[str, object] = {
        "exists": True,
        "is_pe": False,
        "is_64bit": False,
        "is_32bit": False,
        "has_addon_api": False,
        "version": None,
        "major": None,
    }
    try:
        data = candidate.read_bytes()
    except OSError:
        return info

    if len(data) >= 64 and data[:2] == b"MZ":
        pe_off = struct.unpack_from("<I", data, 0x3C)[0]
        if pe_off + 24 <= len(data) and data[pe_off:pe_off + 4] == b"PE\x00\x00":
            info["is_pe"] = True
            machine, num_sections, _ts, _sym, _nsym, opt_size, _chars = struct.unpack_from(
                "<HHIIIHH", data, pe_off + 4)
            info["is_64bit"] = machine == _IMAGE_FILE_MACHINE_AMD64
            info["is_32bit"] = machine == _IMAGE_FILE_MACHINE_I386
            opt_off = pe_off + 24
            sec_off = opt_off + opt_size
            if opt_off + 2 <= len(data) and sec_off + num_sections * 40 <= len(data):
                opt_magic = struct.unpack_from("<H", data, opt_off)[0]
                dd_off = opt_off + (112 if opt_magic == 0x20B else 96)
                if dd_off + 8 <= sec_off:
                    exp_rva, exp_size = struct.unpack_from("<II", data, dd_off)
                    if exp_rva and exp_size:
                        sections = []
                        for idx in range(num_sections):
                            off = sec_off + idx * 40
                            vsize, vaddr, raw_size, raw_ptr = struct.unpack_from("<IIII", data, off + 8)
                            sections.append((vaddr, vsize, raw_ptr, raw_size))
                        exp_off = _rva_to_offset(exp_rva, sections)
                        if exp_off is not None and exp_off + 40 <= len(data):
                            num_names, _fn_rva, names_rva = struct.unpack_from("<III", data, exp_off + 24)
                            names_off = _rva_to_offset(names_rva, sections)
                            if names_off is not None and num_names <= 65536:
                                needed = set(_REQUIRED_RESHADE_EXPORTS)
                                for idx in range(num_names):
                                    entry_off = names_off + idx * 4
                                    if entry_off + 4 > len(data):
                                        break
                                    name_rva = struct.unpack_from("<I", data, entry_off)[0]
                                    name_off = _rva_to_offset(name_rva, sections)
                                    if name_off is None:
                                        continue
                                    nul = data.find(b"\x00", name_off, min(len(data), name_off + 128))
                                    if nul == -1:
                                        continue
                                    name = data[name_off:nul].decode("ascii", errors="ignore")
                                    if name in needed:
                                        needed.discard(name)
                                        if not needed:
                                            info["has_addon_api"] = True
                                            break
    if info["is_pe"]:
        ver, maj = _read_win_file_version(candidate)
        info["version"] = ver
        info["major"] = maj
    if len(_DLL_INSPECT_CACHE) > 64:
        _DLL_INSPECT_CACHE.clear()
    _DLL_INSPECT_CACHE[key] = dict(info)
    return info


def runtime_version_label(selected, *, mtime_check_ttl: float = 0.0) -> str:
    if not selected:
        return "ReShade"
    key = str(selected)
    if mtime_check_ttl > 0.0:
        if not _DLL_INSPECT_CACHE:
            _RUNTIME_LABEL_CACHE.clear()
        cached = _RUNTIME_LABEL_CACHE.get(key)
        now = time.monotonic()
        if cached is not None and now - cached[0] < mtime_check_ttl:
            return cached[1]
    info = inspect_runtime_dll(selected)
    ver = info.get("version")
    label = f"ReShade {ver}" if ver else "ReShade"
    if mtime_check_ttl > 0.0:
        if len(_RUNTIME_LABEL_CACHE) > 64:
            _RUNTIME_LABEL_CACHE.clear()
        _RUNTIME_LABEL_CACHE[key] = (time.monotonic(), label)
    return label


def _strip_recursive_suffix(text: str) -> tuple[str, bool]:
    cleaned = text.strip().strip('"').strip()
    if cleaned.endswith("\\**") or cleaned.endswith("/**"):
        return cleaned[:-3], True
    if cleaned.endswith("\\*") or cleaned.endswith("/*"):
        return cleaned[:-2], False
    return cleaned, False


def _normalize_path(value: str) -> str:
    base, _ = _strip_recursive_suffix(value)
    if not base:
        return ""
    return ntpath.normcase(ntpath.normpath(base))


def _format_search_entry(path: Path, *, recursive: bool = True) -> str:
    text = str(path).strip().strip('"').strip()
    if not text:
        return ""
    base, already = _strip_recursive_suffix(text)
    if not base:
        return ""
    if recursive or already:
        return base.rstrip("\\/") + "\\**"
    return base


def runtime_issue(selected, *, application_root: Path | None = None,
                  mtime_check_ttl: float = 0.0) -> str | None:
    cache_key = (str(selected), str(application_root) if application_root is not None else "")
    if mtime_check_ttl > 0.0:
        if not _DLL_INSPECT_CACHE:
            _RUNTIME_ISSUE_CACHE.clear()
        cached = _RUNTIME_ISSUE_CACHE.get(cache_key)
        now = time.monotonic()
        if cached is not None and now - cached[0] < mtime_check_ttl:
            return cached[1]

    def _store(result: str | None) -> str | None:
        if mtime_check_ttl > 0.0:
            if len(_RUNTIME_ISSUE_CACHE) > 64:
                _RUNTIME_ISSUE_CACHE.clear()
            _RUNTIME_ISSUE_CACHE[cache_key] = (time.monotonic(), result)
        return result

    candidate = Path(str(selected)).expanduser()
    if not candidate.is_file():
        return _store(
            f"ReShade runtime missing: {candidate}. Choose the DLL again; Dolly never "
            "moves or deletes it."
        )
    if application_root is not None:
        try:
            inside = candidate.resolve().is_relative_to(Path(application_root).resolve())
        except (OSError, ValueError):
            inside = False
        if inside:
            return _store(
                "ReShade runtime is inside the Dolly folder, which an update replaces. "
                "Move the DLL to its own folder (for example Documents\\Dolly-ReShade) "
                "and select it again."
            )
    info = inspect_runtime_dll(candidate)
    if not info.get("is_pe"):
        return _store(
            "Selected file is not a valid Windows DLL. Choose a 64-bit ReShade 6.x "
            "runtime (ReShade64.dll) with full add-on support."
        )
    if info.get("is_32bit") or not info.get("is_64bit"):
        return _store(
            "Selected ReShade DLL is 32-bit. Choose the 64-bit ReShade 6.x runtime "
            "(ReShade64.dll) with full add-on support."
        )
    if not info.get("has_addon_api"):
        return _store(
            "Selected DLL is missing ReShade 6.x add-on exports. Download ReShade 6.x "
            "with full add-on support (v6.0-v6.9.1+) and select ReShade64.dll."
        )
    major = info.get("major")
    if isinstance(major, int) and major > 0 and major < 6:
        ver = info.get("version") or f"{major}.x"
        return _store(
            f"ReShade {ver} is too old. Choose any 64-bit ReShade 6.x runtime "
            "(v6.0-v6.9.1+) with full add-on support."
        )
    return _store(None)


def _bundled_family(value: str):
    base, _ = _strip_recursive_suffix(value)
    parts = [part for part in ntpath.normpath(base).split("\\") if part and part != "."]
    if len(parts) >= 2 and parts[-2].lower() == "reshade_shaders":
        name = parts[-1].lower()
        if name in ("shaders", "textures"):
            return name
    return None


def merge_path_list(existing: str, additions: list[Path], *, recursive: bool = True) -> str:
    tokens = existing.split(",") if existing else []
    additions_entries = [
        _format_search_entry(path, recursive=recursive)
        for path in additions
        if str(path).strip()
    ]
    additions_entries = [entry for entry in additions_entries if entry]
    addition_by_key = {_normalize_path(entry): entry for entry in additions_entries}
    families = {_bundled_family(entry) for entry in additions_entries}
    families.discard(None)
    user_entries: list[str] = []
    bundled_entries: list[str] = []
    seen: set[str] = set()

    def _append_entry(entry: str) -> None:
        if _bundled_family(entry) is not None:
            bundled_entries.append(entry)
        else:
            user_entries.append(entry)

    for token in tokens:
        text = token.strip()
        normalized = _normalize_path(text)
        if not normalized or normalized in seen:
            continue
        family = _bundled_family(text)
        if family is not None and family in families and normalized not in addition_by_key:
            continue
        seen.add(normalized)
        # Upgrade an existing non-recursive entry to recursive \** when it is
        # one of the managed/added paths, without duplicating it.
        _append_entry(addition_by_key[normalized] if normalized in addition_by_key else text)
    for entry in additions_entries:
        normalized = _normalize_path(entry)
        if normalized and normalized not in seen:
            seen.add(normalized)
            _append_entry(entry)
    # Keep user, Custom, and added FX library folders ahead of Dolly's bundled
    # shaders so newer user packs (e.g. ReShade 6.9.1 ReShade.fxh/ReShadeUI.fxh)
    # are never shadowed by older bundled headers.
    return ",".join(user_entries + bundled_entries)


def _install_presets(config: Path, preset: Path | None) -> tuple[Path | None, list[Path]]:
    if preset is None:
        return None, []
    folder = config.parent / "presets"
    folder.mkdir(parents=True, exist_ok=True)
    sources = [preset]
    optional = preset.parent / "Deadlock-AO.ini"
    if optional != preset and optional.is_file():
        sources.append(optional)
    created = []
    for source in sources:
        target = folder / source.name
        data = source.read_bytes()
        if target.exists() or target.is_symlink():
            continue
        temporary = folder / (".dolly-preset-" + secrets.token_hex(16) + ".tmp")
        stream = temporary.open("xb")
        try:
            with stream as output:
                output.write(data)
            try:
                publish_new(temporary, target)
            except FileExistsError:
                continue
            created.append(target)
        finally:
            try:
                temporary.unlink(missing_ok=True)
            except OSError:
                pass  # A private leftover must not hide the install result.
    return folder / preset.name, created


def _write_config(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, name = tempfile.mkstemp(prefix=path.name + ".", suffix=".tmp", dir=path.parent)
    try:
        with os.fdopen(descriptor, "wb") as output:
            output.write(data)
            output.flush()
            os.fsync(output.fileno())
        replace_retrying(name, path)
    finally:
        try:
            Path(name).unlink(missing_ok=True)
        except OSError:
            pass


def _merge_preprocessor_defs(existing: str, updates: tuple[tuple[str, str], ...] = DEPTH_PREPROCESSOR_DEFS) -> str:
    """Merge ``KEY=VAL`` preprocessor entries while preserving user definitions."""
    wanted = {k.strip(): (k.strip(), str(v).strip()) for k, v in updates if k.strip()}
    wanted_lower = {k.lower(): k for k in wanted}
    entries: list[str] = []
    seen: set[str] = set()
    for raw in (existing or "").split(","):
        token = raw.strip()
        if not token:
            continue
        if "=" in token:
            key, val = token.split("=", 1)
            key_s = key.strip()
            low = key_s.lower()
            if low in seen:
                continue
            seen.add(low)
            if low in wanted_lower:
                canon_k, canon_v = wanted[wanted_lower[low]]
                entries.append(f"{canon_k}={canon_v}")
            else:
                entries.append(f"{key_s}={val.strip()}")
        else:
            low = token.lower()
            if low in seen:
                continue
            seen.add(low)
            if low in wanted_lower:
                canon_k, canon_v = wanted[wanted_lower[low]]
                entries.append(f"{canon_k}={canon_v}")
            else:
                entries.append(token)
    for canon_k, canon_v in wanted.values():
        if canon_k.lower() not in seen:
            seen.add(canon_k.lower())
            entries.append(f"{canon_k}={canon_v}")
    return ",".join(entries)


def configure_depth_preprocessor(config_path) -> dict[str, object]:
    """Write Deadlock DX11 Reversed-Z depth preprocessor flags into ``ReShade.ini``."""
    path = Path(str(config_path)).expanduser()
    try:
        original_bytes = path.read_bytes()
    except FileNotFoundError:
        original_bytes = b""
    original = original_bytes.decode("utf-8-sig")
    newline = "\r\n" if "\r\n" in original else ("\n" if original else "\r\n")
    lines = original.splitlines()

    header, end = _section(lines, "GENERAL")
    index, existing = _find_field(lines, header, end, "PreprocessorDefinitions")
    merged = _merge_preprocessor_defs(existing, DEPTH_PREPROCESSOR_DEFS)
    if index is None:
        lines.insert(end, f"PreprocessorDefinitions={merged}")
    else:
        lines[index] = f"PreprocessorDefinitions={merged}"

    result = newline.join(lines) + newline
    changed = result != original
    if changed:
        bom = b"\xef\xbb\xbf" if original_bytes.startswith(b"\xef\xbb\xbf") else b""
        _write_config(path, bom + result.encode("utf-8"))
    return {"path": path, "changed": changed, "definitions": merged}


def list_installed_shaders(config_path, library_root=None) -> dict[str, object]:
    """Count installed ``.fx`` shaders grouped by pack across Custom, external, and bundled folders."""
    roots: list[tuple[str, Path]] = []
    custom_root = custom_effects_root(config_path)
    if custom_root.is_dir():
        roots.append(("Custom", custom_root))
    if library_root is not None:
        lib_shaders, _ = library_paths(library_root)
        if lib_shaders is not None and lib_shaders.is_dir():
            roots.append((lib_shaders.name or "Library", lib_shaders))
    bundled_shaders, _ = bundled_shader_paths()
    if bundled_shaders is not None and bundled_shaders.is_dir():
        roots.append(("Bundled", bundled_shaders))

    packs: dict[str, int] = {}
    seen_files: set[str] = set()
    for base_label, root in roots:
        try:
            for dirpath, _dirnames, filenames in os.walk(root):
                for fname in filenames:
                    if not fname.lower().endswith(".fx"):
                        continue
                    full = Path(dirpath) / fname
                    norm = _normalize_path(str(full))
                    if norm in seen_files:
                        continue
                    seen_files.add(norm)
                    try:
                        rel_parts = full.relative_to(root).parts
                    except ValueError:
                        rel_parts = ()
                    if base_label == "Custom":
                        if len(rel_parts) >= 3 and rel_parts[0].lower() == "shaders":
                            pack = rel_parts[1]
                        elif len(rel_parts) >= 2 and rel_parts[0].lower() != "shaders":
                            pack = rel_parts[0]
                        else:
                            pack = "Custom"
                    else:
                        pack = base_label
                    packs[pack] = packs.get(pack, 0) + 1
        except OSError:
            continue

    ordered = sorted(packs.items(), key=lambda item: (-item[1], item[0].casefold()))
    total = sum(count for _name, count in ordered)
    if not ordered:
        summary = "No .fx shaders found yet."
    else:
        shown = ", ".join(f"{name} ({count})" for name, count in ordered[:4])
        extra = f" +{len(ordered) - 4} more" if len(ordered) > 4 else ""
        noun = "shader" if total == 1 else "shaders"
        summary = f"{total} {noun} ready: {shown}{extra}."
    return {"total_fx": total, "packs": ordered, "summary": summary}


def prepare_config(config_path, library_root=None) -> dict:
    """Merge bundled, custom, and chosen shader paths and preset into a ReShade config.

    The existing file is preserved; only the ``[GENERAL]`` search paths are
    extended (with recursive ``\\**`` so nested shader packs compile cleanly)
    and ``PresetPath`` is filled in when it is still empty. Dolly also ensures
    a persistent ``Custom\\Shaders`` + ``Custom\\Textures`` folder beside
    ``ReShade.ini`` so users can drop in their own effects without Dolly
    updates wiping them. ``[INPUT] KeyOverlay`` is always set to
    :data:`OVERLAY_KEY_OFF`: Dolly opens the ReShade menu with its own key, so
    ReShade's default Home key must not open it as well. Other ``[INPUT]``
    keys are left alone.
    """
    shaders, textures = bundled_shader_paths()
    preset = bundled_preset()
    custom_shaders, custom_textures = custom_effect_paths(config_path)
    library_shaders = library_textures = None
    if library_root is not None:
        library_shaders, library_textures = library_paths(library_root)
    shader_paths = [path for path in (custom_shaders, library_shaders, shaders) if path is not None]
    texture_paths = [path for path in (custom_textures, library_textures, textures) if path is not None]
    summary = {"shaders": shaders, "textures": textures, "preset": preset,
               "custom_root": custom_shaders,
               "library": Path(str(library_root)).expanduser() if library_root is not None else None,
               "library_shaders": library_shaders, "library_textures": library_textures,
               "changed": False}
    has_library = bool(shader_paths or texture_paths or preset is not None)

    path = Path(config_path)
    try:
        original_bytes = path.read_bytes()
    except FileNotFoundError:
        original_bytes = b""
    original = original_bytes.decode("utf-8-sig")
    if has_library:
        preset, installed = _install_presets(path, preset)
        summary["preset"] = preset
        summary["installed_presets"] = installed
    newline = "\r\n" if "\r\n" in original else ("\n" if original else "\r\n")
    lines = original.splitlines()

    if has_library:
        _merge_library(lines, shader_paths, texture_paths, preset)
        # Seed Deadlock DX11 Reversed-Z depth preprocessor defaults when absent so
        # depth shaders (MXAO, DOF, DisplayDepth) work out of the box without
        # overwriting a user's existing custom PreprocessorDefinitions.
        gen_header, gen_end = _section(lines, "GENERAL")
        prep_index, prep_existing = _find_field(lines, gen_header, gen_end, "PreprocessorDefinitions")
        if prep_index is None:
            lines.insert(gen_end, f"PreprocessorDefinitions={_merge_preprocessor_defs('')}")
        elif not prep_existing.strip():
            lines[prep_index] = f"PreprocessorDefinitions={_merge_preprocessor_defs('')}"

    header, end = _section(lines, "INPUT")
    index, existing = _find_field(lines, header, end, "KeyOverlay")
    if index is None:
        lines.insert(end, f"KeyOverlay={OVERLAY_KEY_OFF}")
    elif existing.replace(" ", "") != OVERLAY_KEY_OFF:
        lines[index] = f"KeyOverlay={OVERLAY_KEY_OFF}"

    result = newline.join(lines) + newline
    if result != original:
        bom = b"\xef\xbb\xbf" if original_bytes.startswith(b"\xef\xbb\xbf") else b""
        _write_config(path, bom + result.encode("utf-8"))
        summary["changed"] = True
    return summary


def _section(lines: list[str], name: str) -> tuple[int, int]:
    wanted = f"[{name}]".lower()
    header = next((i for i, line in enumerate(lines) if line.strip().lower() == wanted), None)
    if header is None:
        if lines and lines[-1].strip():
            lines.append("")
        lines.append(f"[{name}]")
        header = len(lines) - 1
    end = len(lines)
    for index in range(header + 1, len(lines)):
        if lines[index].lstrip().startswith("["):
            end = index
            break
    while end > header + 1 and not lines[end - 1].strip():
        end -= 1
    return header, end


def _find_field(lines: list[str], header: int, end: int, name: str) -> tuple[int | None, str]:
    for index in range(header + 1, end):
        text = lines[index].strip()
        if "=" in text and text.split("=", 1)[0].strip().lower() == name.lower():
            return index, text.split("=", 1)[1]
    return None, ""


def _merge_library(lines: list[str], shader_paths, texture_paths, preset) -> None:
    header, end = _section(lines, "GENERAL")

    def find_field(name: str) -> tuple[int | None, str]:
        return _find_field(lines, header, end, name)

    desired: list[tuple[str, list[Path]]] = []
    if shader_paths:
        desired.append(("EffectSearchPaths", shader_paths))
    if texture_paths:
        desired.append(("TextureSearchPaths", texture_paths))
    for name, additions in desired:
        index, existing = find_field(name)
        value = merge_path_list(existing, additions, recursive=True)
        if index is None:
            lines.insert(end, f"{name}={value}")
            end += 1
        else:
            lines[index] = f"{name}={value}"

    if preset is not None:
        index, existing = find_field("PresetPath")
        if index is None:
            lines.insert(end, f"PresetPath={preset}")
        elif not existing.strip():
            lines[index] = f"PresetPath={preset}"
