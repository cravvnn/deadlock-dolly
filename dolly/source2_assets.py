"""Read-only stock Source 2 assets for Stage FX and Stage SFX.

Three small pieces the clip-event, muzzle and sound readers share:

* :class:`StockArchive` reads any compiled resource (``.vnmclip_c``,
  ``.vmdl_c``, ``.vsnd_c``, ``.vsndevts_c``, ``.vdata_c``) from the stock
  ``citadel/pak01_dir.vpk`` through the reviewed directory walk in
  :mod:`dolly.panorama_assets`. Only the stock index and its numbered
  archives are opened, read-only; every payload's CRC is checked. Custom mod
  VPKs are never scanned.
* :func:`resource_blocks` / :func:`trailing_payload`: the block table of a
  compiled resource (header version 12) and the bytes after its last block,
  where a ``.vsnd_c`` keeps its audio stream (MP3 in every stock sound
  checked, a few PCM16).
* :func:`kv3_block`: one binary KV3 block as plain Python values. Deadlock
  compresses KV3 with LZ4 or ZSTD, so decoding goes through the shipped
  ``DollyNative.dll`` (``dolly_resource_kv3_json``); a decoder can be injected
  (the tests use dictionaries). ``None`` when nothing can decode it.

:func:`model_attachments` and :func:`muzzle_sockets` read a model's
``m_attachments`` (``m_name``, ``m_influenceNames``,
``m_vInfluenceOffsets``, ``m_vInfluenceRotations``) the way the native rig
does (``dolly_rig_constraints.cpp`` ``pick_muzzles``): single-influence
attachments only, the main muzzle by name priority, then left and right.
"""
from __future__ import annotations

import binascii
import ctypes
import json
import logging
import math
from pathlib import Path, PurePosixPath
import struct
import threading

from . import panorama_assets

LOG = logging.getLogger("dolly")

STOCK_VPK_NAME = "pak01_dir.vpk"
MAX_TREE_BYTES = 64 * 1024 * 1024
MAX_RESOURCE_BYTES = 64 * 1024 * 1024
MAX_JSON_BYTES = 48 * 1024 * 1024
_HEADER = struct.Struct("<IHHII")
_BLOCK = struct.Struct("<4sII")


class StockArchive:
    """Every entry of one stock ``pak01_dir.vpk``, keyed by lowercase path."""

    def __init__(self, vpk_path, entries, header_size, tree_size, fingerprint):
        self.vpk = Path(vpk_path)
        self.entries = entries
        self.header_size = header_size
        self.tree_size = tree_size
        self.fingerprint = fingerprint

    @classmethod
    def open(cls, vpk_path) -> "StockArchive":
        index = Path(vpk_path)
        if index.name.casefold() != STOCK_VPK_NAME:
            raise ValueError("Stage assets are read only from the stock pak01_dir.vpk")
        stat = index.stat()
        fingerprint = (int(stat.st_size), int(stat.st_mtime_ns))
        key = str(index.resolve()).casefold()
        with _GUARD:
            cached = _ARCHIVES.get(key)
            if cached is not None and cached.fingerprint == fingerprint:
                return cached
        header_size, tree_size, tree = panorama_assets._read_vpk_tree(index, MAX_TREE_BYTES)
        entries = {}
        for name, crc, preload, archive, offset, length in panorama_assets._iter_vpk_tree(tree):
            entries[name.replace("\\", "/").casefold()] = (archive, offset, length, preload, crc)
        result = cls(index, entries, header_size, tree_size, fingerprint)
        with _GUARD:
            _ARCHIVES.clear()
            _ARCHIVES[key] = result
        return result

    def exists(self, path) -> bool:
        return isinstance(path, str) and path.replace("\\", "/").casefold() in self.entries

    def names(self, prefix="", suffix="") -> list[str]:
        """Sorted entry paths (lowercase) under ``prefix`` ending in ``suffix``."""
        prefix, suffix = prefix.casefold(), suffix.casefold()
        return sorted(name for name in self.entries
                      if name.startswith(prefix) and name.endswith(suffix))

    def read(self, path, max_bytes=MAX_RESOURCE_BYTES) -> bytes:
        """One entry's payload (CRC checked); ``ValueError`` when it is missing."""
        if not isinstance(path, str) or not path:
            raise ValueError("Choose a stock resource to read")
        normal = path.replace("\\", "/")
        pure = PurePosixPath(normal)
        if pure.is_absolute() or ".." in pure.parts:
            raise ValueError("Invalid VPK resource path")
        entry = self.entries.get(normal.casefold())
        if entry is None:
            raise ValueError("Named VPK resource missing: " + normal)
        archive, offset, length, preload, crc = entry
        total = len(preload) + length
        if total > max_bytes:
            raise ValueError("Named VPK resource is larger than this build supports")
        source = (self.vpk if archive == 0x7FFF
                  else self.vpk.with_name(self.vpk.name[:-8] + "_" + f"{archive:03d}.vpk"))
        start = offset + self.header_size + self.tree_size if archive == 0x7FFF else offset
        payload = preload
        if length:
            with source.open("rb") as stream:
                stream.seek(start)
                payload = preload + stream.read(length)
        if len(payload) != total:
            raise ValueError("Truncated VPK resource payload")
        if binascii.crc32(payload) & 0xFFFFFFFF != crc:
            raise ValueError("VPK payload CRC mismatch")
        return payload


_ARCHIVES: dict[str, StockArchive] = {}
_GUARD = threading.Lock()


def open_archive(vpk_path) -> StockArchive | None:
    """The stock archive at ``vpk_path``, or ``None`` when it cannot be read."""
    if not vpk_path:
        return None
    try:
        return StockArchive.open(vpk_path)
    except (OSError, ValueError):
        LOG.debug("The stock VPK could not be read", exc_info=True)
        return None


# -- compiled resources ---------------------------------------------------------

def resource_blocks(payload) -> list[tuple[str, int, int]]:
    """``[(fourcc, offset, size), ...]`` of a compiled resource (header 12)."""
    data = bytes(payload)
    if len(data) < _HEADER.size:
        raise ValueError("Not a compiled Source 2 resource")
    _size, header_version, _version, block_offset, count = _HEADER.unpack_from(data)
    if header_version != 12 or count > 4096:
        raise ValueError("Not a compiled Source 2 resource")
    table = 8 + block_offset
    blocks = []
    for index in range(count):
        at = table + index * _BLOCK.size
        if at + _BLOCK.size > len(data):
            raise ValueError("Resource block table out of range")
        tag, relative, size = _BLOCK.unpack_from(data, at)
        offset = at + 4 + relative
        if offset > len(data) or (size and size > len(data) - offset):
            raise ValueError("Resource block out of range")
        blocks.append((tag.decode("latin-1"), offset, size))
    return blocks


def trailing_payload(payload) -> bytes:
    """The bytes after a resource's last block (a ``.vsnd_c`` audio stream)."""
    data = bytes(payload)
    blocks = resource_blocks(data)
    end = max((offset + size for _tag, offset, size in blocks), default=len(data))
    return data[end:]


# -- KV3 via the native helper --------------------------------------------------

_NATIVE = None
_NATIVE_LOADED = False
_NATIVE_GUARD = threading.Lock()


def _native_decoder():
    """``dolly_resource_kv3_json`` from the shipped DollyNative.dll, or None."""
    global _NATIVE, _NATIVE_LOADED
    with _NATIVE_GUARD:
        if _NATIVE_LOADED:
            return _NATIVE
        _NATIVE_LOADED = True
        loader = getattr(ctypes, "WinDLL", None)
        if loader is None:
            return None
        try:
            from .vpk_thumbnails import _native_dll_candidates
            dll = next((candidate for candidate in _native_dll_candidates()
                        if candidate.is_file() and not candidate.is_symlink()), None)
            if dll is None:
                return None
            library = loader(str(dll.resolve()), use_last_error=True, winmode=0x1100)
            function = library.dolly_resource_kv3_json
            function.argtypes = [ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t,
                                 ctypes.c_char_p, ctypes.c_uint32, ctypes.c_char_p,
                                 ctypes.c_size_t]
            function.restype = ctypes.c_longlong
            _NATIVE = (library, function)
        except (OSError, AttributeError, ImportError, ValueError):
            LOG.debug("The native KV3 reader is unavailable", exc_info=True)
        return _NATIVE


def native_kv3(payload, block="DATA", index=0):
    """One KV3 block decoded by DollyNative.dll (``None`` when unavailable or
    undecodable)."""
    native = _native_decoder()
    if native is None:
        return None
    _library, function = native
    data = bytes(payload)
    if not data or len(data) > MAX_RESOURCE_BYTES:
        return None
    buffer = (ctypes.c_uint8 * len(data)).from_buffer_copy(data)
    tag = block.encode("ascii")
    needed = function(buffer, len(data), tag, int(index), None, 0)
    if needed < 0 or needed > MAX_JSON_BYTES:
        return None
    out = ctypes.create_string_buffer(int(needed) + 1)
    written = function(buffer, len(data), tag, int(index), out, len(out))
    if written != needed:
        return None
    try:
        return json.loads(out.raw[:needed].decode("utf-8", "replace"))
    except (ValueError, RecursionError):
        return None


def kv3_block(payload, block="DATA", index=0, decoder=None):
    """One KV3 block as Python values: ``decoder(payload, block, index)`` (the
    native helper by default). ``None`` when it cannot be decoded."""
    if not isinstance(block, str) or len(block) != 4 or not block.isascii():
        raise ValueError("A resource block is four ASCII letters")
    try:
        return (decoder or native_kv3)(payload, block, index)
    except (OSError, ValueError, TypeError):
        LOG.debug("A KV3 block could not be decoded", exc_info=True)
        return None


# -- model attachments (muzzle sockets) -----------------------------------------

MUZZLE_MAIN = ("muzzle_flash", "muzzle_fx", "muzzle_flash_r", "muzzle_flash_right",
               "muzzle_flash_top", "muzzle_flash_1", "muzzle_fx1", "muzzle_flash_large")
MUZZLE_LEFT = ("muzzle_flash_l", "muzzle_flash_left", "muzzle_fx_l")
MUZZLE_RIGHT = ("muzzle_flash_r", "muzzle_flash_right", "muzzle_fx_r")


def _numbers(value, count):
    if not isinstance(value, list) or len(value) < count:
        return None
    result = []
    for item in value[:count]:
        if isinstance(item, bool) or not isinstance(item, (int, float)) \
                or not math.isfinite(item):
            return None
        result.append(float(item))
    return result


def _attachment_list(value) -> list[dict]:
    """``m_attachments`` entries: ``{key, value}`` pairs or the objects."""
    if not isinstance(value, list):
        return []
    return [entry.get("value", entry) if isinstance(entry, dict) else None for entry in value]


def model_attachments(root) -> list[dict]:
    """The single-influence attachments of one decoded ``m_attachments`` owner
    (a model's DATA or MDAT block): ``{"name", "bone", "offset", "rotation"}``
    with the rotation as a unit quaternion ``[x, y, z, w]``. Mirrors the
    native ``read_attachments``."""
    result = []
    if not isinstance(root, dict):
        return result
    for item in _attachment_list(root.get("m_attachments")):
        if not isinstance(item, dict):
            continue
        name = item.get("m_name")
        influences = item.get("m_influenceNames")
        weights = item.get("m_influenceWeights")
        if not isinstance(name, str) or not name or item.get("m_nInfluences") != 1 \
                or item.get("m_bIgnoreRotation") not in (None, False, 0) \
                or not isinstance(influences, list) or not influences \
                or not isinstance(influences[0], str) or not influences[0]:
            continue
        weight = _numbers(weights, 1)
        if weight is None or abs(weight[0] - 1.0) > 1e-4:
            continue
        roots = item.get("m_bInfluenceRootTransform")
        if isinstance(roots, list) and any(roots):
            continue
        offsets = item.get("m_vInfluenceOffsets")
        rotations = item.get("m_vInfluenceRotations")
        offset = _numbers(offsets[0], 3) if isinstance(offsets, list) and offsets else None
        rotation = _numbers(rotations[0], 4) if isinstance(rotations, list) and rotations \
            else None
        if offset is None or rotation is None:
            continue
        length = math.sqrt(sum(v * v for v in rotation))
        if abs(length - 1.0) > 1e-2:
            continue
        result.append({"name": name, "bone": influences[0], "offset": offset,
                       "rotation": [v / length for v in rotation]})
    return result


def muzzle_sockets(attachments) -> dict:
    """``{"muzzle": a, "muzzle_l": a, "muzzle_r": a}`` for the sockets a model
    authors (by name, case-insensitive); mirrors ``rig::pick_muzzles``."""
    by_name = {}
    for item in attachments or ():
        by_name.setdefault(str(item.get("name", "")).casefold(), item)
    result = {}
    for slot, names in (("muzzle", MUZZLE_MAIN), ("muzzle_l", MUZZLE_LEFT),
                        ("muzzle_r", MUZZLE_RIGHT)):
        found = next((by_name[name] for name in names if name in by_name), None)
        if found is None and slot == "muzzle":
            found = next((item for item in attachments or ()
                          if str(item.get("name", "")).casefold().startswith("muzzle")), None)
        if found is not None:
            result[slot] = found
    return result


def read_model_attachments(archive: StockArchive, model, decoder=None) -> list[dict]:
    """The attachments of stock model ``model`` (``.vmdl`` or ``.vmdl_c``):
    its DATA block's, else the first MDAT block that has any. ``[]`` when the
    model or a decoder is missing."""
    path = str(model or "")
    if path.endswith(".vmdl"):
        path += "_c"
    try:
        payload = archive.read(path)
        blocks = resource_blocks(payload)
    except (OSError, ValueError):
        return []
    found = model_attachments(kv3_block(payload, "DATA", 0, decoder))
    mdat = sum(1 for tag, _offset, size in blocks if tag == "MDAT" and size)
    for index in range(mdat):
        if found:
            break
        found = model_attachments(kv3_block(payload, "MDAT", index, decoder))
    return found


__all__ = [
    "MUZZLE_LEFT", "MUZZLE_MAIN", "MUZZLE_RIGHT", "StockArchive", "kv3_block",
    "model_attachments", "muzzle_sockets", "native_kv3", "open_archive",
    "read_model_attachments", "resource_blocks", "trailing_payload",
]
