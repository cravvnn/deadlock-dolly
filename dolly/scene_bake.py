"""Engine-free C++ DollyBake (DLYBAK01) ctypes bridge and binary parser (C7-1).

Packs a Dolly Stage ``Project`` into the standard wire blocks (``DLYSCN01``,
``DLYRIG01``, ``DLYANM01``, ``DLYCON01``), invokes ``dolly_bake_scene`` in
``DollyNative.dll`` (when available alongside ``pak01_dir.vpk``), and parses
the resulting little-endian ``DLYBAK01`` cache into typed dataclasses consumed
by :mod:`dolly.stage_usd_export` and :mod:`dolly.blender_scene_script`.
"""
from __future__ import annotations

import ctypes
from dataclasses import dataclass, field
import logging
import math
import os
from pathlib import Path
import struct
import tempfile
import threading
from typing import Any

try:
    import numpy as _np
except ImportError:  # pragma: no cover
    _np = None

LOG = logging.getLogger(__name__)

BAKE_MAGIC = b"DLYBAK01"
BAKE_VERSION = 1
DEFAULT_CLOTH_PREWARM_S = 1.5

_HEADER_STRUCT = struct.Struct("<8sIIffII")
_ACTOR_HEADER_STRUCT = struct.Struct("<IIII")
_COLLIDER_STRUCT = struct.Struct("<i8f")
_MAT4_STRUCT = struct.Struct("<16f")
_JOINT_SAMPLE_STRUCT = struct.Struct("<7f")
_XFORM_SAMPLE_STRUCT = struct.Struct("<7f")

_NATIVE_GUARD = threading.Lock()
_NATIVE_LOADED = False
_NATIVE_LIBRARY = None
_NATIVE_BAKE_FN = None


class _BakeArray:
    """Zero-copy NumPy-backed sequence view preserving list indexing and truthiness."""

    __slots__ = ("_arr",)

    def __init__(self, arr: Any) -> None:
        self._arr = arr

    @property
    def array(self) -> Any:
        return self._arr

    @property
    def shape(self) -> tuple[int, ...]:
        return self._arr.shape

    @property
    def ndim(self) -> int:
        return self._arr.ndim

    @property
    def dtype(self) -> Any:
        return self._arr.dtype

    def __len__(self) -> int:
        return int(self._arr.shape[0])

    def __bool__(self) -> bool:
        return bool(self._arr.shape[0] > 0)

    def __getitem__(self, idx: Any) -> Any:
        return self._arr[idx]

    def __iter__(self):
        return iter(self._arr)

    def __array__(self, dtype=None, copy=None):
        if dtype is None:
            return self._arr.copy() if copy else self._arr
        if copy is True:
            return _np.array(self._arr, dtype=dtype, copy=True)
        return _np.asarray(self._arr, dtype=dtype)

    def tolist(self):
        return self._arr.tolist()


@dataclass(frozen=True)
class ClothCollider:
    """Tapered capsule collider in ``bone_index`` local space (Source units)."""

    bone_index: int
    p0: tuple[float, float, float]
    p1: tuple[float, float, float]
    r0: float
    r1: float


@dataclass
class ActorBake:
    """Per-actor baked skeleton hierarchy, FACS morphs, colliders, and samples."""

    uid: int
    joint_names: tuple[str, ...]
    parent_indices: tuple[int, ...]
    bind_matrices: tuple[tuple[float, ...], ...]
    rest_matrices: tuple[tuple[float, ...], ...]
    morph_names: tuple[str, ...] = ()
    colliders: tuple[ClothCollider, ...] = ()
    # joint_samples[frame][joint] = (tx, ty, tz, qx, qy, qz, qw)
    joint_samples: list[list[tuple[float, float, float, float, float, float, float]]] = field(
        default_factory=list
    )
    # morph_weights[frame][morph] = weight
    morph_weights: list[list[float]] = field(default_factory=list)

    def usd_joint_paths(self) -> list[str]:
        """Build valid UsdSkel hierarchical joint paths from names + parents."""
        n = len(self.joint_names)
        cache: dict[int, str] = {}

        def _sanitize(raw: str, idx: int) -> str:
            cleaned = "".join(ch if (ch.isalnum() or ch == "_") else "_" for ch in (raw or "").strip())
            if not cleaned:
                cleaned = f"joint_{idx}"
            if cleaned[0].isdigit():
                cleaned = "_" + cleaned
            return cleaned

        def _path(idx: int, depth: int = 0) -> str:
            if idx in cache:
                return cache[idx]
            seg = _sanitize(self.joint_names[idx], idx)
            parent = self.parent_indices[idx] if idx < len(self.parent_indices) else -1
            if parent < 0 or parent >= n or parent == idx or depth > n:
                p = seg
            else:
                p = f"{_path(parent, depth + 1)}/{seg}"
            cache[idx] = p
            return p

        used: set[str] = set()
        paths: list[str] = []
        for i in range(n):
            p = _path(i)
            if p in used:
                k = 2
                while f"{p}_{k}" in used:
                    k += 1
                p = f"{p}_{k}"
                cache[i] = p
            used.add(p)
            paths.append(p)
        return paths


@dataclass
class XformBake:
    """Per-frame world-space transform & visibility for one placed Stage item."""

    uid: int
    # samples[frame] = (tx, ty, tz, pitch, yaw, roll, scale)
    samples: list[tuple[float, float, float, float, float, float, float]] = field(
        default_factory=list
    )
    visible: list[bool] = field(default_factory=list)


@dataclass
class SceneBake:
    """Decoded DLYBAK01 scene cache."""

    version: int
    frame_count: int
    fps: float
    start_s: float
    actors: dict[int, ActorBake] = field(default_factory=dict)
    xforms: dict[int, XformBake] = field(default_factory=dict)


def serialize_bake(bake: SceneBake) -> bytes:
    """Serialize a :class:`SceneBake` to the little-endian ``DLYBAK01`` format."""
    if bake.version != BAKE_VERSION:
        raise ValueError(f"Unsupported DLYBAK01 version {bake.version}")
    if not math.isfinite(bake.fps) or bake.fps <= 0.0:
        raise ValueError(f"Invalid fps {bake.fps}")
    if not math.isfinite(bake.start_s):
        raise ValueError(f"Invalid start_s {bake.start_s}")

    actors = [bake.actors[uid] for uid in sorted(bake.actors)]
    xforms = [bake.xforms[uid] for uid in sorted(bake.xforms)]
    buf = bytearray()
    buf.extend(
        _HEADER_STRUCT.pack(
            BAKE_MAGIC,
            int(bake.version),
            int(bake.frame_count),
            float(bake.fps),
            float(bake.start_s),
            len(actors),
            len(xforms),
        )
    )
    fc = int(bake.frame_count)
    for actor in actors:
        jc = len(actor.joint_names)
        mc = len(actor.morph_names)
        cc = len(actor.colliders)
        if len(actor.parent_indices) != jc or len(actor.bind_matrices) != jc or len(actor.rest_matrices) != jc:
            raise ValueError(f"Actor {actor.uid} hierarchy arrays have mismatched lengths")
        if len(actor.joint_samples) != fc:
            raise ValueError(f"Actor {actor.uid} joint_samples frame count mismatch")
        if mc > 0 and len(actor.morph_weights) != fc:
            raise ValueError(f"Actor {actor.uid} morph_weights frame count mismatch")
        buf.extend(_ACTOR_HEADER_STRUCT.pack(int(actor.uid), jc, mc, cc))
        for name in actor.joint_names:
            raw = name.encode("utf-8")
            buf.extend(struct.pack("<H", len(raw)))
            buf.extend(raw)
        if jc:
            buf.extend(struct.pack(f"<{jc}h", *(int(p) for p in actor.parent_indices)))
        for mat in actor.bind_matrices:
            buf.extend(_MAT4_STRUCT.pack(*(float(v) for v in mat)))
        for mat in actor.rest_matrices:
            buf.extend(_MAT4_STRUCT.pack(*(float(v) for v in mat)))
        for mname in actor.morph_names:
            raw = mname.encode("utf-8")
            buf.extend(struct.pack("<H", len(raw)))
            buf.extend(raw)
        for col in actor.colliders:
            buf.extend(
                _COLLIDER_STRUCT.pack(
                    int(col.bone_index),
                    float(col.p0[0]), float(col.p0[1]), float(col.p0[2]),
                    float(col.p1[0]), float(col.p1[1]), float(col.p1[2]),
                    float(col.r0), float(col.r1),
                )
            )
        if _np is not None and isinstance(actor.joint_samples, (_BakeArray, _np.ndarray)):
            js_arr = _np.asarray(actor.joint_samples, dtype="<f4")
            if js_arr.shape != (fc, jc, 7):
                raise ValueError(f"Actor {actor.uid} frame joint count mismatch")
            buf.extend(_np.ascontiguousarray(js_arr, dtype="<f4").tobytes())
        else:
            for frame_samples in actor.joint_samples:
                if len(frame_samples) != jc:
                    raise ValueError(f"Actor {actor.uid} frame joint count mismatch")
                for js in frame_samples:
                    buf.extend(_JOINT_SAMPLE_STRUCT.pack(*(float(v) for v in js)))
        if mc > 0:
            if _np is not None and isinstance(actor.morph_weights, (_BakeArray, _np.ndarray)):
                mw_arr = _np.asarray(actor.morph_weights, dtype="<f4")
                if mw_arr.shape != (fc, mc):
                    raise ValueError(f"Actor {actor.uid} frame morph count mismatch")
                buf.extend(_np.ascontiguousarray(mw_arr, dtype="<f4").tobytes())
            else:
                mstruct = struct.Struct(f"<{mc}f")
                for frame_weights in actor.morph_weights:
                    if len(frame_weights) != mc:
                        raise ValueError(f"Actor {actor.uid} frame morph count mismatch")
                    buf.extend(mstruct.pack(*(float(v) for v in frame_weights)))

    for xf in xforms:
        if len(xf.samples) != fc or len(xf.visible) != fc:
            raise ValueError(f"Xform {xf.uid} frame count mismatch")
        buf.extend(struct.pack("<I", int(xf.uid)))
        if _np is not None and isinstance(xf.samples, (_BakeArray, _np.ndarray)):
            xs_arr = _np.asarray(xf.samples, dtype="<f4")
            if xs_arr.shape != (fc, 7):
                raise ValueError(f"Xform {xf.uid} sample width mismatch")
            buf.extend(_np.ascontiguousarray(xs_arr, dtype="<f4").tobytes())
        else:
            for s in xf.samples:
                buf.extend(_XFORM_SAMPLE_STRUCT.pack(*(float(v) for v in s)))
        buf.extend(bytes(1 if v else 0 for v in xf.visible))
    return bytes(buf)


def parse_bake(data: bytes | bytearray | memoryview) -> SceneBake:
    """Parse a little-endian ``DLYBAK01`` byte buffer into a :class:`SceneBake`."""
    mv = memoryview(data)
    n = len(mv)
    if n < _HEADER_STRUCT.size:
        raise ValueError("DLYBAK01 buffer is truncated")
    magic, version, frame_count, fps, start_s, actor_count, xform_count = _HEADER_STRUCT.unpack_from(mv, 0)
    if magic != BAKE_MAGIC:
        raise ValueError(f"Invalid DLYBAK01 magic {bytes(magic)!r}")
    if version != BAKE_VERSION:
        raise ValueError(f"Unsupported DLYBAK01 version {version}")
    if not math.isfinite(fps) or fps <= 0.0 or not math.isfinite(start_s):
        raise ValueError("DLYBAK01 header contains non-finite timing")

    off = _HEADER_STRUCT.size

    def _read_u16_str() -> str:
        nonlocal off
        if off + 2 > n:
            raise ValueError("DLYBAK01 truncated string length")
        (slen,) = struct.unpack_from("<H", mv, off)
        off += 2
        if off + slen > n:
            raise ValueError("DLYBAK01 truncated string bytes")
        s = bytes(mv[off:off + slen]).decode("utf-8", errors="replace")
        off += slen
        return s

    actors: dict[int, ActorBake] = {}
    for _ in range(actor_count):
        if off + _ACTOR_HEADER_STRUCT.size > n:
            raise ValueError("DLYBAK01 truncated actor header")
        uid, jcount, mcount, ccount = _ACTOR_HEADER_STRUCT.unpack_from(mv, off)
        off += _ACTOR_HEADER_STRUCT.size

        joint_names = tuple(_read_u16_str() for _ in range(jcount))
        pbytes = jcount * 2
        if off + pbytes > n:
            raise ValueError("DLYBAK01 truncated parent indices")
        parent_indices = struct.unpack_from(f"<{jcount}h", mv, off) if jcount else ()
        off += pbytes

        mbytes = jcount * _MAT4_STRUCT.size
        if off + mbytes * 2 > n:
            raise ValueError("DLYBAK01 truncated bind/rest matrices")
        bind_mats = []
        for _ in range(jcount):
            bind_mats.append(_MAT4_STRUCT.unpack_from(mv, off))
            off += _MAT4_STRUCT.size
        rest_mats = []
        for _ in range(jcount):
            rest_mats.append(_MAT4_STRUCT.unpack_from(mv, off))
            off += _MAT4_STRUCT.size

        morph_names = tuple(_read_u16_str() for _ in range(mcount))

        cbytes = ccount * _COLLIDER_STRUCT.size
        if off + cbytes > n:
            raise ValueError("DLYBAK01 truncated colliders")
        colliders: list[ClothCollider] = []
        for _ in range(ccount):
            bi, p0x, p0y, p0z, p1x, p1y, p1z, r0, r1 = _COLLIDER_STRUCT.unpack_from(mv, off)
            off += _COLLIDER_STRUCT.size
            colliders.append(ClothCollider(int(bi), (p0x, p0y, p0z), (p1x, p1y, p1z), r0, r1))

        js_bytes = frame_count * jcount * _JOINT_SAMPLE_STRUCT.size
        if off + js_bytes > n:
            raise ValueError("DLYBAK01 truncated joint samples")
        if _np is not None:
            joint_samples: Any = _BakeArray(
                _np.frombuffer(mv, dtype="<f4", count=frame_count * jcount * 7, offset=off).reshape(
                    frame_count, jcount, 7
                )
            )
            off += js_bytes
        else:
            joint_samples = []
            for _ in range(frame_count):
                row = []
                for _ in range(jcount):
                    row.append(_JOINT_SAMPLE_STRUCT.unpack_from(mv, off))
                    off += _JOINT_SAMPLE_STRUCT.size
                joint_samples.append(row)

        mw_bytes = frame_count * mcount * 4
        if off + mw_bytes > n:
            raise ValueError("DLYBAK01 truncated morph weights")
        if mcount > 0:
            if _np is not None:
                morph_weights: Any = _BakeArray(
                    _np.frombuffer(mv, dtype="<f4", count=frame_count * mcount, offset=off).reshape(
                        frame_count, mcount
                    )
                )
                off += mw_bytes
            else:
                morph_weights = []
                mstruct = struct.Struct(f"<{mcount}f")
                for _ in range(frame_count):
                    morph_weights.append(list(mstruct.unpack_from(mv, off)))
                    off += mstruct.size
        else:
            morph_weights = [[] for _ in range(frame_count)]

        actors[int(uid)] = ActorBake(
            uid=int(uid),
            joint_names=joint_names,
            parent_indices=tuple(int(p) for p in parent_indices),
            bind_matrices=tuple(bind_mats),
            rest_matrices=tuple(rest_mats),
            morph_names=morph_names,
            colliders=tuple(colliders),
            joint_samples=joint_samples,
            morph_weights=morph_weights,
        )

    xforms: dict[int, XformBake] = {}
    for _ in range(xform_count):
        if off + 4 > n:
            raise ValueError("DLYBAK01 truncated xform uid")
        (uid,) = struct.unpack_from("<I", mv, off)
        off += 4
        sbytes = frame_count * _XFORM_SAMPLE_STRUCT.size
        if off + sbytes + frame_count > n:
            raise ValueError("DLYBAK01 truncated xform samples")
        if _np is not None:
            samples: Any = _BakeArray(
                _np.frombuffer(mv, dtype="<f4", count=frame_count * 7, offset=off).reshape(frame_count, 7)
            )
            off += sbytes
        else:
            samples = []
            for _ in range(frame_count):
                samples.append(_XFORM_SAMPLE_STRUCT.unpack_from(mv, off))
                off += _XFORM_SAMPLE_STRUCT.size
        vis = [bool(mv[off + i]) for i in range(frame_count)]
        off += frame_count
        xforms[int(uid)] = XformBake(uid=int(uid), samples=samples, visible=vis)

    return SceneBake(
        version=int(version),
        frame_count=int(frame_count),
        fps=float(fps),
        start_s=float(start_s),
        actors=actors,
        xforms=xforms,
    )


def save_bake(bake: SceneBake, path: str | Path) -> None:
    p = Path(path)
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(serialize_bake(bake))


def load_bake(path: str | Path) -> SceneBake:
    return parse_bake(Path(path).read_bytes())


def _native_dll_candidates() -> tuple[Path, ...]:
    candidates: list[Path] = []
    env_dll = os.environ.get("DOLLY_NATIVE_DLL", "").strip()
    if env_dll:
        candidates.append(Path(env_dll))
    try:
        from .runtime import application_root, resource_root
        rel = Path("native") / "bin" / "win64" / "DollyNative.dll"
        for root in (resource_root(), application_root()):
            p = (Path(root).resolve() / rel)
            if p not in candidates:
                candidates.append(p)
    except Exception:
        pass
    repo_rel = Path(__file__).resolve().parents[1] / "native" / "bin" / "win64" / "DollyNative.dll"
    if repo_rel not in candidates:
        candidates.append(repo_rel)
    return tuple(candidates)


def _native_bake_fn():
    global _NATIVE_LOADED, _NATIVE_LIBRARY, _NATIVE_BAKE_FN
    with _NATIVE_GUARD:
        if _NATIVE_LOADED:
            return _NATIVE_BAKE_FN
        _NATIVE_LOADED = True
        loader = getattr(ctypes, "WinDLL", None) or getattr(ctypes, "CDLL", None)
        if loader is None:
            return None
        for cand in _native_dll_candidates():
            if not cand.is_file() or cand.is_symlink():
                continue
            try:
                kw: dict[str, Any] = {}
                if os.name == "nt":
                    kw = {"use_last_error": True, "winmode": 0x1100}
                lib = loader(str(cand.resolve()), **kw)
                fn = lib.dolly_bake_scene
                fn.argtypes = [
                    ctypes.c_char_p, ctypes.c_uint32,
                    ctypes.c_char_p, ctypes.c_uint32,
                    ctypes.c_char_p, ctypes.c_uint32,
                    ctypes.c_char_p, ctypes.c_uint32,
                    ctypes.c_char_p,
                    ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float,
                    ctypes.c_char_p,
                    ctypes.c_char_p, ctypes.c_uint32,
                ]
                fn.restype = ctypes.c_int
                _NATIVE_LIBRARY = lib
                _NATIVE_BAKE_FN = fn
                return _NATIVE_BAKE_FN
            except (OSError, AttributeError, ValueError):
                continue
        return None


def resolve_vpk_path(game_path: str | Path | None) -> Path | None:
    if not game_path:
        return None
    p = Path(game_path).expanduser().resolve()
    if p.is_file() and p.suffix.casefold() == ".vpk":
        return p
    from . import vpk_models
    resolved = vpk_models.resolve_vpk(p)
    if resolved is not None and resolved.is_file():
        return resolved
    for base in (p, p.parent, p.parent.parent, p.parent.parent.parent):
        for rel in (("game", "citadel", "pak01_dir.vpk"), ("citadel", "pak01_dir.vpk"), ("pak01_dir.vpk",)):
            cand = base.joinpath(*rel)
            if cand.is_file():
                return cand
    return None


def bake_project(
    project: Any,
    *,
    game_path: str | Path | None = None,
    fps: float = 60.0,
    start_s: float = 0.0,
    end_s: float | None = None,
    cloth_prewarm_s: float = DEFAULT_CLOTH_PREWARM_S,
    out_path: str | Path | None = None,
    load_result: bool = True,
) -> SceneBake | Path | None:
    """Run engine-free C++ ``dolly_bake_scene`` on ``project`` and return :class:`SceneBake`.

    When ``load_result=False`` (and ``out_path`` is provided), skips parsing the
    written ``DLYBAK01`` binary into Python and returns ``Path(out_path)`` once
    verified on disk. Returns ``None`` gracefully if ``DollyNative.dll`` lacks
    ``dolly_bake_scene``, ``pak01_dir.vpk`` is unavailable, or the project has
    no placed Stage objects.
    """
    objects = list(getattr(project, "objects", None) or ())
    if not objects:
        return None
    vpk = resolve_vpk_path(game_path)
    if vpk is None:
        return None
    fn = _native_bake_fn()
    if fn is None:
        return None

    from . import anim_timeline, object_wire, stage_constraints

    timeline = getattr(project, "anim_timeline", None) or {}
    constraints = getattr(project, "stage_constraints", None) or ()
    if end_s is None:
        cam_end = float(project.keyframes[-1].time) if getattr(project, "keyframes", None) else 0.0
        anim_end = float(anim_timeline.content_end(timeline)) if timeline else 0.0
        end_s = max(cam_end, anim_end, start_s)

    try:
        scn_bytes = object_wire.pack_sandbox(2, objects, active=True)
        rig_bytes = object_wire.pack_rig(2, objects)
        anm_bytes = anim_timeline.pack(2, timeline, objects) if timeline else b""
        con_bytes = stage_constraints.pack(2, constraints) if constraints else b""
    except Exception as exc:
        LOG.debug("scene_bake wire packing skipped: %s", exc)
        return None

    err_buf = ctypes.create_string_buffer(512)
    tmp_cm = None
    try:
        if out_path is not None:
            target = Path(out_path)
            target.parent.mkdir(parents=True, exist_ok=True)
        else:
            tmp_cm = tempfile.TemporaryDirectory(prefix="dolly-bake-")
            target = Path(tmp_cm.name) / "scene_bake.bin"

        rc = int(
            fn(
                scn_bytes, len(scn_bytes),
                rig_bytes if rig_bytes else None, len(rig_bytes),
                anm_bytes if anm_bytes else None, len(anm_bytes),
                con_bytes if con_bytes else None, len(con_bytes),
                str(vpk).encode("utf-8"),
                float(fps), float(start_s), float(end_s), float(cloth_prewarm_s),
                str(target).encode("utf-8"),
                err_buf, len(err_buf),
            )
        )
        if rc != 0 or not target.is_file():
            LOG.debug("dolly_bake_scene returned %d: %s", rc, err_buf.value.decode("utf-8", errors="replace"))
            return None
        if not load_result:
            return target
        return load_bake(target)
    except Exception as exc:
        LOG.debug("scene_bake execution failed: %s", exc)
        return None
    finally:
        if tmp_cm is not None:
            tmp_cm.cleanup()
