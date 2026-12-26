"""Seqlocked DLYMSH01 shared-memory wire block for Custom Meshes & 3D Text (Drop 6 C6-2/C6-3).

Appended at offset 2,342,912 (``SCENE_CUSTOM_MESH_OFFSET``), 32 KiB page
(``SCENE_CUSTOM_MESH_PAGE_BYTES = 32768``), matching ``native/include/dolly_custom_mesh_dx11.hpp``.

Binary layout (little-endian, tightly packed):
    Header  <8s6I>              32 bytes
        magic[8]    = b"DLYMSH01"
        sequence    = uint32 seqlock (odd during write, even published)
        abi         = 1
        count       = uint32 (<= 64)
        reserved[3] = 0, 0, 0
    Row     <4I14f48s176s6I>   320 bytes x 64 slots = 20,480 bytes
        uid, mesh_kind (0=file, 1=text3d), shader_mode (0=lit_npr, 1=lit_pbr, 2=unlit), flags
        tint_rgba[4], emissive_rgb[3], emissive_intensity,
        roughness, metallic, outline_width,
        text_size, text_extrude, text_bevel,
        font_name[48], source_text_or_path[176], reserved[6]
    Total: 32 + 64 * 320 = 20,512 bytes (fits inside 32,768-byte page).
"""
from __future__ import annotations

import math
import struct

from .object_library import MAX_OBJECTS, TEXT3D_ID, is_custom_mesh_id

MAGIC = b"DLYMSH01"
ABI = 1
OFFSET = 2342912
PAGE_BYTES = 32768
MAX_SLOTS = MAX_OBJECTS

MESH_KIND_FILE = 0
MESH_KIND_TEXT3D = 1

SHADER_MODES = ("lit_npr", "lit_pbr", "unlit")
SHADER_MODE_TO_CODE = {name: i for i, name in enumerate(SHADER_MODES)}

FLAG_UNLIT_OVERRIDE = 1 << 0
FLAG_DOUBLE_SIDED = 1 << 1
FLAG_CAST_FOG_OCCLUSION = 1 << 2
FLAG_MASK = FLAG_UNLIT_OVERRIDE | FLAG_DOUBLE_SIDED | FLAG_CAST_FOG_OCCLUSION

FONT_BYTES = 48
SOURCE_BYTES = 176

HEADER = struct.Struct("<8s6I")
ROW = struct.Struct("<4I14f48s176s6I")
BLOCK_BYTES = HEADER.size + MAX_SLOTS * ROW.size

assert HEADER.size == 32
assert ROW.size == 320
assert BLOCK_BYTES == 20512
assert BLOCK_BYTES <= PAGE_BYTES


def _attr(obj, name, default):
    return getattr(obj, name, default) if hasattr(obj, name) else obj.get(name, default)


def _utf8_field(text: str, capacity: int) -> bytes:
    raw = str(text or "").replace("\0", "").encode("utf-8", errors="replace")
    if len(raw) >= capacity:
        raw = raw[:capacity - 1].decode("utf-8", errors="ignore").encode("utf-8")
    return raw


def _clamp_f(val, lo: float, hi: float, default: float) -> float:
    try:
        f = float(val)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(f):
        return default
    return min(hi, max(lo, f))


def pack_custom_meshes(objects, *, sequence: int = 0) -> bytes:
    """Pack all custom_mesh / text3d rows from ``objects`` into a DLYMSH01 block."""
    if isinstance(sequence, bool) or not isinstance(sequence, int) or not 0 <= sequence <= 0xFFFFFFFF:
        raise ValueError("Invalid DLYMSH01 sequence")
    if not isinstance(objects, (list, tuple)) or len(objects) > MAX_SLOTS:
        raise ValueError(f"At most {MAX_SLOTS} objects can be packed")

    rows: list[tuple] = []
    seen_uids: set[int] = set()
    for index, obj in enumerate(objects):
        library_id = _attr(obj, "library_id", "")
        kind = _attr(obj, "kind", "")
        if kind != "custom_mesh" and not is_custom_mesh_id(library_id):
            continue
        uid = int(_attr(obj, "uid", 0) or (index + 1)) & 0xFFFFFFFF
        if not uid or uid in seen_uids:
            raise ValueError("Custom mesh uids must be distinct and non-zero")
        seen_uids.add(uid)

        is_text3d = (library_id == TEXT3D_ID)
        mesh_kind = MESH_KIND_TEXT3D if is_text3d else MESH_KIND_FILE
        shader_name = str(_attr(obj, "mesh_shader", "lit_npr") or "lit_npr")
        shader_mode = SHADER_MODE_TO_CODE.get(shader_name, 0)
        unlit = bool(_attr(obj, "mesh_unlit", False))
        flags = FLAG_CAST_FOG_OCCLUSION | (FLAG_UNLIT_OVERRIDE if unlit else 0)

        color = _attr(obj, "color", (1.0, 1.0, 1.0)) or (1.0, 1.0, 1.0)
        tint_r = _clamp_f(color[0] if len(color) > 0 else 1.0, 0.0, 1.0, 1.0)
        tint_g = _clamp_f(color[1] if len(color) > 1 else 1.0, 0.0, 1.0, 1.0)
        tint_b = _clamp_f(color[2] if len(color) > 2 else 1.0, 0.0, 1.0, 1.0)
        tint_a = 1.0

        ecol = _attr(obj, "mesh_emissive_color", (1.0, 1.0, 1.0)) or (1.0, 1.0, 1.0)
        em_r = _clamp_f(ecol[0] if len(ecol) > 0 else 1.0, 0.0, 1.0, 1.0)
        em_g = _clamp_f(ecol[1] if len(ecol) > 1 else 1.0, 0.0, 1.0, 1.0)
        em_b = _clamp_f(ecol[2] if len(ecol) > 2 else 1.0, 0.0, 1.0, 1.0)
        em_i = _clamp_f(_attr(obj, "mesh_emissive", 0.0), 0.0, 20.0, 0.0)

        rough = _clamp_f(_attr(obj, "mesh_roughness", 0.55), 0.0, 1.0, 0.55)
        metal = _clamp_f(_attr(obj, "mesh_metallic", 0.0), 0.0, 1.0, 0.0)
        outline = _clamp_f(_attr(obj, "mesh_outline", 0.0), 0.0, 4.0, 0.0)

        t_size = _clamp_f(_attr(obj, "text3d_size", 24.0), 1.0, 512.0, 24.0)
        t_extrude = _clamp_f(_attr(obj, "text3d_extrude", 4.0), 0.0, 128.0, 4.0)
        t_bevel = _clamp_f(_attr(obj, "text3d_bevel", 0.5), 0.0, 16.0, 0.5)

        font_bytes = _utf8_field(_attr(obj, "text3d_font", "Segoe UI") or "Segoe UI", FONT_BYTES)
        source_val = (_attr(obj, "text3d_content", "") if is_text3d
                      else _attr(obj, "mesh_path", ""))
        source_bytes = _utf8_field(source_val, SOURCE_BYTES)

        rows.append((
            uid, mesh_kind, shader_mode, flags,
            tint_r, tint_g, tint_b, tint_a,
            em_r, em_g, em_b, em_i,
            rough, metal, outline,
            t_size, t_extrude, t_bevel,
            font_bytes, source_bytes,
            0, 0, 0, 0, 0, 0,
        ))

    buf = bytearray(BLOCK_BYTES)
    HEADER.pack_into(buf, 0, MAGIC, sequence, ABI, len(rows), 0, 0, 0)
    offset = HEADER.size
    for row in rows:
        ROW.pack_into(buf, offset, *row)
        offset += ROW.size
    return bytes(buf)


def unpack_custom_meshes(data: bytes) -> dict | None:
    if len(data) < BLOCK_BYTES:
        raise ValueError("Custom mesh wire block returned the wrong size")
    raw = data[:BLOCK_BYTES]
    if not any(raw):
        return None
    magic, sequence, abi, count, r0, r1, r2 = HEADER.unpack_from(raw, 0)
    if magic != MAGIC or abi != ABI or (sequence & 1) or count > MAX_SLOTS or r0 or r1 or r2:
        raise ValueError("Custom mesh wire block header is invalid")
    out_rows = []
    offset = HEADER.size
    for _ in range(count):
        vals = ROW.unpack_from(raw, offset)
        offset += ROW.size
        uid, mesh_kind, shader_mode, flags = vals[:4]
        floats = vals[4:18]
        font_raw, src_raw = vals[18], vals[19]
        reserved = vals[20:26]
        if (not uid or mesh_kind not in (MESH_KIND_FILE, MESH_KIND_TEXT3D)
                or shader_mode >= len(SHADER_MODES) or (flags & ~FLAG_MASK)
                or any(reserved) or not all(math.isfinite(f) for f in floats)):
            raise ValueError("Custom mesh wire row is invalid")
        out_rows.append({
            "uid": uid,
            "mesh_kind": mesh_kind,
            "shader_mode": SHADER_MODES[shader_mode],
            "flags": flags,
            "unlit_override": bool(flags & FLAG_UNLIT_OVERRIDE),
            "double_sided": bool(flags & FLAG_DOUBLE_SIDED),
            "cast_fog_occlusion": bool(flags & FLAG_CAST_FOG_OCCLUSION),
            "tint_rgba": list(floats[0:4]),
            "emissive_rgb": list(floats[4:7]),
            "emissive_intensity": floats[7],
            "roughness": floats[8],
            "metallic": floats[9],
            "outline_width": floats[10],
            "text_size": floats[11],
            "text_extrude": floats[12],
            "text_bevel": floats[13],
            "font_name": font_raw.split(b"\0", 1)[0].decode("utf-8", errors="replace"),
            "source_text_or_path": src_raw.split(b"\0", 1)[0].decode("utf-8", errors="replace"),
        })
    return {"sequence": sequence, "abi": abi, "count": count, "rows": out_rows}
