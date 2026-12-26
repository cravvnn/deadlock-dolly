"""Clean-room .glb / .obj mesh validator, inspector, thumbnail renderer, and disk catalog.

Supports Drop 6 Track A (C6-2 / C6-3):
- Validates and inspects glTF 2.0 binary (.glb) and ASCII Wavefront (.obj) files
  without external libraries or network access.
- Renders crisp software preview PNG thumbnails (128x128 RGBA) using pure-Python
  zlib PNG encoding (plus NumPy acceleration when available, zero Pillow required).
- Maintains a persistent user catalog (`custom_meshes/catalog.json` +
  `custom_meshes.idx`) under Dolly's cache directory so both Desktop Scene ->
  Library -> Custom and In-Game Kara Library -> Custom read the exact same items
  and thumbnails.
"""
from __future__ import annotations

from dataclasses import asdict, dataclass
import hashlib
import json
import math
from pathlib import Path
import shutil
import struct
import sys
import zlib

from .file_ops import replace_retrying

try:
    import numpy as _np
except Exception:
    _np = None

MAX_MESH_BYTES = 64 * 1024 * 1024  # 64 MiB safety cap
MAX_VERTICES = 2_000_000
MAX_TRIANGLES = 2_000_000
MAX_PATH_UTF8 = 175

GLB_MAGIC = b"glTF"
GLB_VERSION = 2
GLB_CHUNK_JSON = 0x4E4F534A
GLB_CHUNK_BIN = 0x004E4942

FONT_PRESETS = (
    "Segoe UI",
    "Arial",
    "Impact",
    "Georgia",
    "Consolas",
    "Bahnschrift",
    "Times New Roman",
    "Verdana",
)

SUPPORTED_EXTENSIONS = (".glb", ".obj")


@dataclass(frozen=True)
class MeshInfo:
    path: str
    fmt: str  # "glb" or "obj"
    vertex_count: int
    triangle_count: int
    bounds_min: tuple[float, float, float]
    bounds_max: tuple[float, float, float]
    has_textures: bool
    file_size: int
    preview_points: tuple[tuple[float, float, float], ...] = ()
    preview_tris: tuple[tuple[int, int, int], ...] = ()


@dataclass(frozen=True)
class CustomMeshEntry:
    id: str
    name: str
    path: str
    fmt: str
    thumb_rel: str
    vertex_count: int
    triangle_count: int
    bounds_min: list[float]
    bounds_max: list[float]
    has_textures: bool


def validate_mesh_path(path: str | Path, *, allow_long_path: bool = False) -> Path:
    if isinstance(path, Path):
        raw = str(path)
    elif isinstance(path, str):
        raw = path.strip()
    else:
        raise ValueError("Mesh path must be text or a Path")
    if not raw or "\0" in raw:
        raise ValueError("Mesh path is empty or contains NUL bytes")
    if raw.startswith(("\\\\", "//", "\\/", "/\\", "\\??", "/??")):
        raise ValueError("Mesh path must not be a UNC or Windows device path")
    parts = raw.replace("\\", "/").split("/")
    if ".." in parts:
        raise ValueError("Mesh path must not contain path traversal ('..')")
    p = Path(raw)
    ext = p.suffix.casefold()
    if ext not in SUPPORTED_EXTENSIONS:
        raise ValueError("Only .glb (glTF 2.0 binary) and .obj (Wavefront ASCII) meshes are supported")
    try:
        resolved = p.resolve(strict=True)
    except OSError as exc:
        raise ValueError(f"Mesh file not found: {raw}") from exc
    if not resolved.is_file():
        raise ValueError(f"Mesh path is not a regular file: {raw}")
    norm = str(resolved)
    if norm.startswith(("\\\\", "//", "\\/", "/\\", "\\??", "/??")):
        raise ValueError("Mesh path must not resolve to a UNC or Windows device path")
    if resolved.suffix.casefold() not in SUPPORTED_EXTENSIONS:
        raise ValueError("Only .glb (glTF 2.0 binary) and .obj (Wavefront ASCII) meshes are supported")
    if not allow_long_path and len(norm.encode("utf-8")) > MAX_PATH_UTF8:
        raise ValueError(f"Mesh path exceeds the {MAX_PATH_UTF8}-byte wire limit")
    size = resolved.stat().st_size
    if size <= 0:
        raise ValueError("Mesh file is empty")
    if size > MAX_MESH_BYTES:
        raise ValueError(f"Mesh file exceeds the {MAX_MESH_BYTES // (1024 * 1024)} MiB safety limit")
    return resolved


def _update_bounds(bmin: list[float], bmax: list[float], x: float, y: float, z: float) -> None:
    if x < bmin[0]:
        bmin[0] = x
    if y < bmin[1]:
        bmin[1] = y
    if z < bmin[2]:
        bmin[2] = z
    if x > bmax[0]:
        bmax[0] = x
    if y > bmax[1]:
        bmax[1] = y
    if z > bmax[2]:
        bmax[2] = z


def _parse_glb_bytes(data: bytes, path_str: str) -> MeshInfo:
    if len(data) < 20:
        raise ValueError("GLB file is truncated")
    magic, version, total_len = struct.unpack_from("<4sII", data, 0)
    if magic != GLB_MAGIC:
        raise ValueError("Invalid GLB magic header")
    if version != GLB_VERSION:
        raise ValueError(f"Unsupported glTF version {version}; expected glTF 2.0")
    if total_len > len(data) or total_len < 20:
        raise ValueError("GLB length header does not match file size")

    offset = 12
    json_chunk: bytes | None = None
    bin_chunk: bytes = b""
    while offset + 8 <= total_len:
        chunk_len, chunk_type = struct.unpack_from("<II", data, offset)
        offset += 8
        if offset + chunk_len > total_len:
            raise ValueError("GLB chunk extends past end of file")
        payload = data[offset:offset + chunk_len]
        offset += chunk_len
        if chunk_type == GLB_CHUNK_JSON and json_chunk is None:
            json_chunk = payload
        elif chunk_type == GLB_CHUNK_BIN and not bin_chunk:
            bin_chunk = payload

    if json_chunk is None:
        raise ValueError("GLB file is missing its JSON chunk")
    try:
        doc = json.loads(json_chunk.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ValueError(f"GLB JSON chunk is malformed: {exc}") from exc
    if not isinstance(doc, dict):
        raise ValueError("GLB JSON root must be an object")

    req_ext = set(doc.get("extensionsRequired") or ())
    if "KHR_draco_mesh_compression" in req_ext:
        raise ValueError("Draco-compressed GLB meshes are not supported yet; re-export uncompressed .glb")
    if "EXT_meshopt_compression" in req_ext:
        raise ValueError("Meshopt-compressed GLB meshes are not supported yet; re-export uncompressed .glb")

    meshes = doc.get("meshes") or []
    accessors = doc.get("accessors") or []
    buffer_views = doc.get("bufferViews") or []
    if not isinstance(meshes, list) or not meshes:
        raise ValueError("GLB file contains no meshes")

    total_verts = 0
    total_tris = 0
    bmin = [math.inf, math.inf, math.inf]
    bmax = [-math.inf, -math.inf, -math.inf]
    preview_pts: list[tuple[float, float, float]] = []
    preview_tris: list[tuple[int, int, int]] = []
    max_preview_pts = 2048

    def _read_vec3_accessor(acc_idx: int) -> tuple[int, list[tuple[float, float, float]]]:
        if not isinstance(acc_idx, int) or not 0 <= acc_idx < len(accessors):
            raise ValueError("GLB POSITION accessor index is out of range")
        acc = accessors[acc_idx]
        if acc.get("type") != "VEC3" or acc.get("componentType") != 5126:
            raise ValueError("GLB POSITION accessor must be VEC3 float32")
        count = int(acc.get("count", 0))
        if count <= 0 or count > MAX_VERTICES:
            raise ValueError("GLB vertex count is invalid")
        acc_min = acc.get("min")
        acc_max = acc.get("max")
        if (isinstance(acc_min, list) and len(acc_min) == 3
                and isinstance(acc_max, list) and len(acc_max) == 3):
            if all(isinstance(v, (int, float)) and math.isfinite(v) for v in (*acc_min, *acc_max)):
                _update_bounds(bmin, bmax, float(acc_min[0]), float(acc_min[1]), float(acc_min[2]))
                _update_bounds(bmin, bmax, float(acc_max[0]), float(acc_max[1]), float(acc_max[2]))
        pts: list[tuple[float, float, float]] = []
        bv_idx = acc.get("bufferView")
        if isinstance(bv_idx, int) and 0 <= bv_idx < len(buffer_views) and bin_chunk:
            bv = buffer_views[bv_idx]
            bv_off = int(bv.get("byteOffset", 0))
            bv_len = int(bv.get("byteLength", 0))
            acc_off = int(acc.get("byteOffset", 0))
            stride = int(bv.get("byteStride") or 12)
            base = bv_off + acc_off
            if stride < 12 or base < 0 or bv_off + bv_len > len(bin_chunk):
                raise ValueError("GLB POSITION bufferView is out of bounds")
            step = max(1, count // 512)
            for i in range(0, count, step):
                pos = base + i * stride
                if pos + 12 > len(bin_chunk):
                    break
                x, y, z = struct.unpack_from("<3f", bin_chunk, pos)
                if math.isfinite(x) and math.isfinite(y) and math.isfinite(z):
                    _update_bounds(bmin, bmax, x, y, z)
                    if len(preview_pts) + len(pts) < max_preview_pts:
                        pts.append((x, -z, y))  # glTF Y-up -> Source Z-up
        return count, pts

    def _read_indices_sample(acc_idx: int, v_count: int) -> int:
        if not isinstance(acc_idx, int) or not 0 <= acc_idx < len(accessors):
            raise ValueError("GLB indices accessor index is out of range")
        acc = accessors[acc_idx]
        comp = acc.get("componentType")
        if comp not in (5121, 5123, 5125):
            raise ValueError("GLB indices accessor has unsupported componentType")
        count = int(acc.get("count", 0))
        if count < 0 or count > MAX_TRIANGLES * 3:
            raise ValueError("GLB index count is invalid")
        return count // 3

    for mesh in meshes:
        if not isinstance(mesh, dict):
            continue
        for prim in mesh.get("primitives") or ():
            if not isinstance(prim, dict):
                continue
            attrs = prim.get("attributes") or {}
            if "POSITION" not in attrs:
                continue
            mode = int(prim.get("mode", 4))
            if mode != 4:
                continue
            v_count, pts = _read_vec3_accessor(attrs["POSITION"])
            base_pt = len(preview_pts)
            preview_pts.extend(pts)
            total_verts += v_count
            if "indices" in prim:
                tri_count = _read_indices_sample(prim["indices"], v_count)
            else:
                tri_count = v_count // 3
                if len(pts) >= 3 and len(preview_tris) < 512:
                    for k in range(0, len(pts) - 2, 3):
                        preview_tris.append((base_pt + k, base_pt + k + 1, base_pt + k + 2))
            total_tris += tri_count
            if total_verts > MAX_VERTICES or total_tris > MAX_TRIANGLES:
                raise ValueError("GLB mesh exceeds safety vertex/triangle limits")

    if total_verts <= 0:
        raise ValueError("GLB mesh contains no valid triangle geometry")
    if not math.isfinite(bmin[0]):
        bmin = [-1.0, -1.0, -1.0]
        bmax = [1.0, 1.0, 1.0]

    has_textures = bool(doc.get("textures") or doc.get("images"))
    return MeshInfo(
        path=path_str,
        fmt="glb",
        vertex_count=total_verts,
        triangle_count=total_tris,
        bounds_min=(bmin[0], -bmax[2], bmin[1]),
        bounds_max=(bmax[0], -bmin[2], bmax[1]),
        has_textures=has_textures,
        file_size=len(data),
        preview_points=tuple(preview_pts),
        preview_tris=tuple(preview_tris),
    )


def _parse_obj_bytes(data: bytes, path_str: str) -> MeshInfo:
    if b"\0" in data[:65536]:
        raise ValueError("OBJ file appears to be binary (contains NUL bytes)")
    try:
        text = data.decode("utf-8", errors="replace")
    except Exception as exc:
        raise ValueError(f"OBJ file could not be decoded as text: {exc}") from exc

    verts: list[tuple[float, float, float]] = []
    tris: list[tuple[int, int, int]] = []
    bmin = [math.inf, math.inf, math.inf]
    bmax = [-math.inf, -math.inf, -math.inf]
    tri_count = 0
    has_textures = False

    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("v "):
            parts = line.split()
            if len(parts) < 4:
                continue
            try:
                x, y, z = float(parts[1]), float(parts[2]), float(parts[3])
            except ValueError as exc:
                raise ValueError("OBJ contains non-numeric vertex coordinates") from exc
            if not (math.isfinite(x) and math.isfinite(y) and math.isfinite(z)):
                raise ValueError("OBJ contains non-finite vertex coordinates")
            verts.append((x, y, z))
            _update_bounds(bmin, bmax, x, y, z)
            if len(verts) > MAX_VERTICES:
                raise ValueError("OBJ mesh exceeds safety vertex limit")
        elif line.startswith("f "):
            parts = line.split()[1:]
            if len(parts) < 3:
                continue
            face_idx: list[int] = []
            nv = len(verts)
            for tok in parts:
                v_str = tok.split("/", 1)[0]
                try:
                    vi = int(v_str)
                except ValueError as exc:
                    raise ValueError("OBJ contains an invalid face index") from exc
                vi = vi - 1 if vi > 0 else nv + vi
                if not 0 <= vi < nv:
                    raise ValueError("OBJ face vertex index is out of range")
                face_idx.append(vi)
            tri_count += len(face_idx) - 2
            if tri_count > MAX_TRIANGLES:
                raise ValueError("OBJ mesh exceeds safety triangle limit")
            if len(tris) < 1024:
                v0 = face_idx[0]
                for k in range(1, len(face_idx) - 1):
                    tris.append((v0, face_idx[k], face_idx[k + 1]))
        elif line.startswith(("mtllib ", "usemtl ")):
            has_textures = True

    if not verts or tri_count <= 0:
        raise ValueError("OBJ file contains no valid vertices or faces")

    preview_pts = verts[:2048]
    max_pt = len(preview_pts)
    preview_tris = [t for t in tris if t[0] < max_pt and t[1] < max_pt and t[2] < max_pt]
    return MeshInfo(
        path=path_str,
        fmt="obj",
        vertex_count=len(verts),
        triangle_count=tri_count,
        bounds_min=(bmin[0], bmin[1], bmin[2]),
        bounds_max=(bmax[0], bmax[1], bmax[2]),
        has_textures=has_textures,
        file_size=len(data),
        preview_points=tuple(preview_pts),
        preview_tris=tuple(preview_tris),
    )


def inspect_mesh(path: str | Path, *, allow_long_path: bool = False) -> MeshInfo:
    resolved = validate_mesh_path(path, allow_long_path=allow_long_path)
    data = resolved.read_bytes()
    if resolved.suffix.casefold() == ".glb":
        return _parse_glb_bytes(data, str(resolved))
    return _parse_obj_bytes(data, str(resolved))


def _png_chunk(tag: bytes, payload: bytes) -> bytes:
    crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
    return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)


def encode_rgba_png(width: int, height: int, rgba: bytes) -> bytes:
    """Pure-Python RGBA PNG writer (zero Pillow dependency)."""
    if len(rgba) != width * height * 4:
        raise ValueError("RGBA buffer size does not match width * height * 4")
    stride = width * 4
    raw = bytearray()
    for y in range(height):
        raw.append(0)  # filter type None
        row = y * stride
        raw.extend(rgba[row:row + stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(raw), level=6)
    return (
        b"\x89PNG\r\n\x1a\n"
        + _png_chunk(b"IHDR", ihdr)
        + _png_chunk(b"IDAT", idat)
        + _png_chunk(b"IEND", b"")
    )


def render_mesh_thumbnail_png(info: MeshInfo, size: int = 128) -> bytes:
    """Render a fast studio-lit isometric preview PNG without Pillow (<5 ms with NumPy)."""
    w = h = max(32, min(256, int(size)))
    cx = (info.bounds_min[0] + info.bounds_max[0]) * 0.5
    cy = (info.bounds_min[1] + info.bounds_max[1]) * 0.5
    cz = (info.bounds_min[2] + info.bounds_max[2]) * 0.5
    dx = info.bounds_max[0] - info.bounds_min[0]
    dy = info.bounds_max[1] - info.bounds_min[1]
    dz = info.bounds_max[2] - info.bounds_min[2]
    radius = max(1e-4, math.sqrt(dx * dx + dy * dy + dz * dz) * 0.5)

    yaw = math.radians(35.0)
    pitch = math.radians(24.0)
    cyaw, syaw = math.cos(yaw), math.sin(yaw)
    cp, sp = math.cos(pitch), math.sin(pitch)
    scale = (w * 0.42) / radius

    def project(pt: tuple[float, float, float]) -> tuple[float, float, float]:
        px = pt[0] - cx
        py = pt[1] - cy
        pz = pt[2] - cz
        rx = px * cyaw - py * syaw
        ry = px * syaw + py * cyaw
        rz = pz
        sy = rz * cp - ry * sp
        depth = ry * cp + rz * sp
        sx = w * 0.5 + rx * scale
        uy = h * 0.52 - sy * scale
        return sx, uy, depth

    pts = info.preview_points
    tris = info.preview_tris

    if _np is not None:
        np = _np
        t_col = np.linspace(0.0, 1.0, h, dtype=np.float32)[:, None]
        img = np.empty((h, w, 4), dtype=np.uint8)
        img[:, :, 0] = (20.0 + (12.0 - 20.0) * t_col).astype(np.uint8)
        img[:, :, 1] = (22.0 + (13.0 - 22.0) * t_col).astype(np.uint8)
        img[:, :, 2] = (27.0 + (17.0 - 27.0) * t_col).astype(np.uint8)
        img[:, :, 3] = 255
        zbuf = np.full((h, w), -1e9, dtype=np.float32)

        if pts and tris:
            proj = [project(p) for p in pts]
            lx, ly, lz = 0.48, -0.52, 0.71
            for i0, i1, i2 in tris[:256]:
                p0, p1, p2 = pts[i0], pts[i1], pts[i2]
                e1 = (p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2])
                e2 = (p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2])
                nx = e1[1] * e2[2] - e1[2] * e2[1]
                ny = e1[2] * e2[0] - e1[0] * e2[2]
                nz = e1[0] * e2[1] - e1[1] * e2[0]
                nl = math.sqrt(nx * nx + ny * ny + nz * nz)
                ndotl = abs((nx * lx + ny * ly + nz * lz) / nl) if nl > 1e-8 else 0.5
                shade = 0.28 + 0.68 * ndotl
                col = (min(255, int(218 * shade)), min(255, int(206 * shade)),
                       min(255, int(178 * shade)), 255)
                s0, s1, s2 = proj[i0], proj[i1], proj[i2]
                min_x = max(0, int(math.floor(min(s0[0], s1[0], s2[0]))))
                max_x = min(w - 1, int(math.ceil(max(s0[0], s1[0], s2[0]))))
                min_y = max(0, int(math.floor(min(s0[1], s1[1], s2[1]))))
                max_y = min(h - 1, int(math.ceil(max(s0[1], s1[1], s2[1]))))
                if min_x > max_x or min_y > max_y:
                    continue
                denom = (s1[1] - s2[1]) * (s0[0] - s2[0]) + (s2[0] - s1[0]) * (s0[1] - s2[1])
                if abs(denom) < 1e-5:
                    continue
                inv_d = 1.0 / denom
                xs = np.arange(min_x, max_x + 1, dtype=np.float32)[None, :] + 0.5
                ys = np.arange(min_y, max_y + 1, dtype=np.float32)[:, None] + 0.5
                w0 = ((s1[1] - s2[1]) * (xs - s2[0]) + (s2[0] - s1[0]) * (ys - s2[1])) * inv_d
                w1 = ((s2[1] - s0[1]) * (xs - s2[0]) + (s0[0] - s2[0]) * (ys - s2[1])) * inv_d
                w2 = 1.0 - w0 - w1
                inside = (w0 >= -1e-4) & (w1 >= -1e-4) & (w2 >= -1e-4)
                if not inside.any():
                    continue
                z = (w0 * s0[2] + w1 * s1[2] + w2 * s2[2]).astype(np.float32)
                sub_z = zbuf[min_y:max_y + 1, min_x:max_x + 1]
                mask = inside & (z >= sub_z)
                if mask.any():
                    sub_z[mask] = z[mask]
                    img[min_y:max_y + 1, min_x:max_x + 1][mask] = col
            return encode_rgba_png(w, h, img.tobytes())
        if pts:
            arr = np.asarray(pts, dtype=np.float32)
            px = arr[:, 0] - cx
            py = arr[:, 1] - cy
            pz = arr[:, 2] - cz
            rx = px * cyaw - py * syaw
            ry = px * syaw + py * cyaw
            sy_v = pz * cp - ry * sp
            depth = ry * cp + pz * sp
            ix = np.rint(w * 0.5 + rx * scale).astype(np.int32)
            iy = np.rint(h * 0.52 - sy_v * scale).astype(np.int32)
            order = np.argsort(depth)
            for oy in (-1, 0, 1):
                for ox in (-1, 0, 1):
                    qx = ix[order] + ox
                    qy = iy[order] + oy
                    ok = (qx >= 0) & (qx < w) & (qy >= 0) & (qy < h)
                    img[qy[ok], qx[ok]] = (214, 198, 162, 255)
            return encode_rgba_png(w, h, img.tobytes())

    # Pure-Python fallback (or wireframe bounding box when no points)
    buf = bytearray(w * h * 4)
    zbuf_py = [-1e9] * (w * h)
    for y in range(h):
        t = y / max(1, h - 1)
        bg_r = int(20 + (12 - 20) * t)
        bg_g = int(22 + (13 - 22) * t)
        bg_b = int(27 + (17 - 27) * t)
        row_off = y * w * 4
        for x in range(w):
            o = row_off + x * 4
            buf[o] = bg_r
            buf[o + 1] = bg_g
            buf[o + 2] = bg_b
            buf[o + 3] = 255

    def plot(ix: int, iy: int, z: float, r: int, g: int, b: int) -> None:
        if 0 <= ix < w and 0 <= iy < h:
            idx = iy * w + ix
            if z >= zbuf_py[idx]:
                zbuf_py[idx] = z
                o = idx * 4
                buf[o] = r
                buf[o + 1] = g
                buf[o + 2] = b
                buf[o + 3] = 255

    if pts and tris:
        proj = [project(p) for p in pts]
        lx, ly, lz = 0.48, -0.52, 0.71
        for i0, i1, i2 in tris[:256]:
            p0, p1, p2 = pts[i0], pts[i1], pts[i2]
            e1 = (p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2])
            e2 = (p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2])
            nx = e1[1] * e2[2] - e1[2] * e2[1]
            ny = e1[2] * e2[0] - e1[0] * e2[2]
            nz = e1[0] * e2[1] - e1[1] * e2[0]
            nl = math.sqrt(nx * nx + ny * ny + nz * nz)
            ndotl = abs((nx * lx + ny * ly + nz * lz) / nl) if nl > 1e-8 else 0.5
            shade = 0.28 + 0.68 * ndotl
            cr = min(255, int(218 * shade))
            cg = min(255, int(206 * shade))
            cb = min(255, int(178 * shade))

            s0, s1, s2 = proj[i0], proj[i1], proj[i2]
            min_x = max(0, int(math.floor(min(s0[0], s1[0], s2[0]))))
            max_x = min(w - 1, int(math.ceil(max(s0[0], s1[0], s2[0]))))
            min_y = max(0, int(math.floor(min(s0[1], s1[1], s2[1]))))
            max_y = min(h - 1, int(math.ceil(max(s0[1], s1[1], s2[1]))))
            denom = (s1[1] - s2[1]) * (s0[0] - s2[0]) + (s2[0] - s1[0]) * (s0[1] - s2[1])
            if abs(denom) < 1e-5:
                continue
            inv_d = 1.0 / denom
            for py in range(min_y, max_y + 1):
                for px in range(min_x, max_x + 1):
                    w0 = ((s1[1] - s2[1]) * (px + 0.5 - s2[0]) + (s2[0] - s1[0]) * (py + 0.5 - s2[1])) * inv_d
                    w1 = ((s2[1] - s0[1]) * (px + 0.5 - s2[0]) + (s0[0] - s2[0]) * (py + 0.5 - s2[1])) * inv_d
                    w2 = 1.0 - w0 - w1
                    if w0 >= -1e-4 and w1 >= -1e-4 and w2 >= -1e-4:
                        z = w0 * s0[2] + w1 * s1[2] + w2 * s2[2]
                        plot(px, py, z, cr, cg, cb)
    elif pts:
        for p in pts:
            sx, sy, sz = project(p)
            ix, iy = int(round(sx)), int(round(sy))
            for oy in (-1, 0, 1):
                for ox in (-1, 0, 1):
                    plot(ix + ox, iy + oy, sz, 214, 198, 162)
    else:
        x0, y0, z0 = info.bounds_min
        x1, y1, z1 = info.bounds_max
        corners = [project((x, y, z))
                   for x in (x0, x1) for y in (y0, y1) for z in (z0, z1)]
        edges = ((0, 1), (0, 2), (0, 4), (1, 3), (1, 5), (2, 3),
                 (2, 6), (3, 7), (4, 5), (4, 6), (5, 7), (6, 7))
        for a, b in edges:
            ax, ay, az = corners[a]
            bx, by, bz = corners[b]
            steps = max(4, int(max(abs(bx - ax), abs(by - ay))))
            for s_i in range(steps + 1):
                u = s_i / steps
                plot(int(round(ax + (bx - ax) * u)), int(round(ay + (by - ay) * u)),
                     az + (bz - az) * u, 215, 194, 127)

    return encode_rgba_png(w, h, bytes(buf))


def default_cache_dir() -> Path:
    from . import vpk_models
    return vpk_models.default_cache_dir()


def catalog_json_path(cache_dir: Path | None = None) -> Path:
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    return root / "custom_meshes" / "catalog.json"


def catalog_idx_path(cache_dir: Path | None = None) -> Path:
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    return root / "custom_meshes.idx"


def _entry_id(norm_path: str) -> str:
    return hashlib.sha256(norm_path.casefold().encode("utf-8")).hexdigest()[:16]


def _write_catalog_files(entries: list[CustomMeshEntry], cache_dir: Path) -> None:
    json_path = catalog_json_path(cache_dir)
    json_path.parent.mkdir(parents=True, exist_ok=True)
    payload = {"version": 1, "entries": [asdict(e) for e in entries]}
    tmp_json = json_path.with_suffix(".json.tmp")
    tmp_json.write_text(json.dumps(payload, indent=2), encoding="utf-8")
    replace_retrying(tmp_json, json_path)

    # Compact tab-separated index for fast zero-alloc C++ Kara Library reads:
    # index \t name \t path \t thumb_rel \t verts \t tris
    idx_path = catalog_idx_path(cache_dir)
    lines = ["# DLYCMIDX1"]
    for i, entry in enumerate(entries):
        safe_name = entry.name.replace("\t", " ").replace("\r", " ").replace("\n", " ")
        safe_path = entry.path.replace("\t", " ").replace("\r", " ").replace("\n", " ")
        safe_thumb = entry.thumb_rel.replace("\t", " ").replace("\r", " ").replace("\n", " ")
        lines.append(
            f"{i}\t{safe_name}\t{safe_path}\t{safe_thumb}\t"
            f"{entry.vertex_count}\t{entry.triangle_count}"
        )
    tmp_idx = idx_path.with_suffix(".idx.tmp")
    tmp_idx.write_text("\n".join(lines) + "\n", encoding="utf-8")
    replace_retrying(tmp_idx, idx_path)


def list_catalog(cache_dir: Path | None = None) -> list[CustomMeshEntry]:
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    json_path = catalog_json_path(root)
    if not json_path.is_file():
        return []
    try:
        raw = json.loads(json_path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return []
    out: list[CustomMeshEntry] = []
    for item in (raw.get("entries") or ()) if isinstance(raw, dict) else ():
        if not isinstance(item, dict):
            continue
        try:
            out.append(CustomMeshEntry(
                id=str(item["id"]),
                name=str(item["name"]),
                path=str(item["path"]),
                fmt=str(item.get("fmt", "glb")),
                thumb_rel=str(item.get("thumb_rel", "")),
                vertex_count=int(item.get("vertex_count", 0)),
                triangle_count=int(item.get("triangle_count", 0)),
                bounds_min=[float(v) for v in item.get("bounds_min", [0.0, 0.0, 0.0])][:3],
                bounds_max=[float(v) for v in item.get("bounds_max", [0.0, 0.0, 0.0])][:3],
                has_textures=bool(item.get("has_textures", False)),
            ))
        except (KeyError, TypeError, ValueError):
            continue
    return out


def import_mesh(source_path: str | Path, *, cache_dir: Path | None = None,
                name: str = "") -> CustomMeshEntry:
    """Validate, inspect, thumbnail, and register a .glb/.obj mesh in Dolly's catalog."""
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    info = inspect_mesh(source_path, allow_long_path=True)
    eid = _entry_id(info.path)
    stored_path = info.path
    if len(stored_path.encode("utf-8")) > MAX_PATH_UTF8:
        staged = root / "custom_meshes" / "files" / f"{eid}.{info.fmt}"
        staged.parent.mkdir(parents=True, exist_ok=True)
        tmp_mesh = staged.with_suffix(f".{info.fmt}.tmp")
        shutil.copy2(info.path, tmp_mesh)
        replace_retrying(tmp_mesh, staged)
        stored_path = str(staged.resolve())
        if len(stored_path.encode("utf-8")) > MAX_PATH_UTF8:
            raise ValueError(f"Mesh path exceeds the {MAX_PATH_UTF8}-byte wire limit")

    display_name = (name or Path(info.path).stem).strip()[:64] or "Custom Mesh"
    thumb_rel = f"thumbs/custom/{eid}.png"
    thumb_abs = root / thumb_rel
    thumb_abs.parent.mkdir(parents=True, exist_ok=True)
    png_bytes = render_mesh_thumbnail_png(info, size=128)
    tmp_png = thumb_abs.with_suffix(".png.tmp")
    tmp_png.write_bytes(png_bytes)
    replace_retrying(tmp_png, thumb_abs)

    entry = CustomMeshEntry(
        id=eid,
        name=display_name,
        path=stored_path,
        fmt=info.fmt,
        thumb_rel=thumb_rel,
        vertex_count=info.vertex_count,
        triangle_count=info.triangle_count,
        bounds_min=list(info.bounds_min),
        bounds_max=list(info.bounds_max),
        has_textures=info.has_textures,
    )
    existing = [e for e in list_catalog(root) if e.id != eid]
    existing.append(entry)
    _write_catalog_files(existing, root)
    return entry


def pick_mesh_file_win32(title: str = "Import custom 3D mesh (.glb / .obj)") -> str | None:
    """Open a Win32 file picker off the Tk main thread so the editor pump never freezes."""
    if sys.platform != "win32":
        return None
    import ctypes
    from ctypes import wintypes

    class OPENFILENAMEW(ctypes.Structure):
        _fields_ = [
            ("lStructSize", wintypes.DWORD),
            ("hwndOwner", wintypes.HWND),
            ("hInstance", wintypes.HINSTANCE),
            ("lpstrFilter", wintypes.LPCWSTR),
            ("lpstrCustomFilter", wintypes.LPWSTR),
            ("nMaxCustFilter", wintypes.DWORD),
            ("nFilterIndex", wintypes.DWORD),
            ("lpstrFile", wintypes.LPWSTR),
            ("nMaxFile", wintypes.DWORD),
            ("lpstrFileTitle", wintypes.LPWSTR),
            ("nMaxFileTitle", wintypes.DWORD),
            ("lpstrInitialDir", wintypes.LPCWSTR),
            ("lpstrTitle", wintypes.LPCWSTR),
            ("Flags", wintypes.DWORD),
            ("nFileOffset", wintypes.WORD),
            ("nFileExtension", wintypes.WORD),
            ("lpstrDefExt", wintypes.LPCWSTR),
            ("lCustData", ctypes.c_ssize_t),
            ("lpfnHook", ctypes.c_void_p),
            ("lpTemplateName", wintypes.LPCWSTR),
            ("pvReserved", ctypes.c_void_p),
            ("dwReserved", wintypes.DWORD),
            ("FlagsEx", wintypes.DWORD),
        ]

    ole32 = ctypes.windll.ole32
    comdlg32 = ctypes.windll.comdlg32
    comdlg32.GetOpenFileNameW.argtypes = [ctypes.POINTER(OPENFILENAMEW)]
    comdlg32.GetOpenFileNameW.restype = wintypes.BOOL

    co_hr = ole32.CoInitializeEx(None, 2)  # COINIT_APARTMENTTHREADED
    co_ok = co_hr in (0, 1)
    try:
        buf = ctypes.create_unicode_buffer(32768)
        filt = (
            "3D Meshes (*.glb;*.obj)\0*.glb;*.obj\0"
            "glTF Binary (*.glb)\0*.glb\0"
            "Wavefront OBJ (*.obj)\0*.obj\0\0"
        )
        ofn = OPENFILENAMEW()
        ofn.lStructSize = ctypes.sizeof(OPENFILENAMEW)
        ofn.hwndOwner = 0
        ofn.lpstrFilter = filt
        ofn.nFilterIndex = 1
        ofn.lpstrFile = ctypes.cast(buf, wintypes.LPWSTR)
        ofn.nMaxFile = len(buf)
        ofn.lpstrTitle = title
        # OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER
        ofn.Flags = 0x00000800 | 0x00001000 | 0x00000008 | 0x00080000
        if comdlg32.GetOpenFileNameW(ctypes.byref(ofn)):
            return buf.value or None
        return None
    finally:
        if co_ok:
            ole32.CoUninitialize()


def remove_entry(entry_id: str, *, cache_dir: Path | None = None) -> bool:
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    existing = list_catalog(root)
    kept = [e for e in existing if e.id != entry_id]
    if len(kept) == len(existing):
        return False
    _write_catalog_files(kept, root)
    return True


def thumbnail_abs_path(entry: CustomMeshEntry, cache_dir: Path | None = None) -> Path | None:
    if not entry.thumb_rel:
        return None
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    p = root / entry.thumb_rel
    return p if p.is_file() else None
