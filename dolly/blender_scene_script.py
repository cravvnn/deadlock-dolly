"""Clean-room MIT background Blender (4.2 LTS - 5.x) scene composer for Deadlock Dolly.

Executed via::

    blender --background --factory-startup --python blender_scene_script.py -- <manifest.json>

Imports the pre-sliced clean-room glTF 2.0 map rings (``ring1_visible.gltf``
and ``ring2_shell.gltf``), upgrades Source 2 materials for **Cycles** and
**EEVEE**, builds Deadlock's extracted ``light_environment`` sun/sky and local
map lights (``light_omni2`` / ``light_barn`` / ``light_spot``), and composes
Dolly's camera, rigged animated heroes, Stage props, and Stage lights in exact
1:1 native glTF metre parity (``(bx, by, bz) = (sy, -sx, sz) * 0.0254``).
"""
from __future__ import annotations

import ctypes
import json
import math
import os
from pathlib import Path
import shutil
import sys
import time

SOURCE_METRES = 0.0254

# ---------------------------------------------------------------------------
# ValveResourceFormat (Source 2 Viewer, MIT License) NPR & Citadel PBR math
# Reference: common/lighting_npr.slang, common/citadel.slang,
#            citadel/pbr.frag.slang.
# ---------------------------------------------------------------------------
VRF_NPR_DIFFUSE_STEP_SHARPNESS = 0.9
VRF_NPR_DIFFUSE_PBR_BLEND = 0.25
VRF_NPR_DIRECT_LIGHT_WRAP = 0.8
VRF_NPR_PRIMARY_LIGHT_CAMERA_WEIGHT = 0.35
VRF_NPR_EXPOSURE_TARGETS = (1.0, 0.5, 0.1)
VRF_NPR_RIM_FALLOFF = 0.7
VRF_NPR_RIM_WRAP = 0.7
VRF_NPR_RIM_STRENGTH = 2.0
VRF_NPR_RIM_UP_RAMP = (0.2, 0.2)
VRF_SELF_ILLUM_FRESNEL_EXPONENT = 5.0

# Clean-room Intel oneTBB scalable_allocation_mode / command constants (public C API).
TBBMALLOC_SET_SOFT_HEAP_LIMIT = 1
TBBMALLOC_CLEAN_ALL_BUFFERS = 0
TBBMALLOC_OK = 0
DEFAULT_TBBMALLOC_SOFT_LIMIT_BYTES = 1024 * 1024 * 1024


def vrf_npr_step(x: float, sharpness: float = VRF_NPR_DIFFUSE_STEP_SHARPNESS) -> float:
    """MIT ValveResourceFormat ``NprStep(x, sharpness)`` from ``lighting_npr.slang``."""
    xv = float(x)
    s = max(0.0, min(0.9999, float(sharpness)))
    whole = math.floor(xv)
    fraction = xv - whole
    exponent = 1.0 / (1.0 - s)
    upper_half = fraction > 0.5
    dist = (1.0 - fraction) if upper_half else fraction
    bent = (0.5 ** (1.0 - exponent)) * (max(0.0, dist) ** exponent)
    return whole + ((1.0 - bent) if upper_half else bent)


def vrf_npr_direct_diffuse(
    nol: float,
    *,
    wrap: float = VRF_NPR_DIRECT_LIGHT_WRAP,
    sharpness: float = VRF_NPR_DIFFUSE_STEP_SHARPNESS,
    pbr_blend: float = VRF_NPR_DIFFUSE_PBR_BLEND,
) -> float:
    """MIT ValveResourceFormat ``NprDirectDiffuse(NoL)`` from ``lighting_npr.slang``."""
    n = float(nol)
    w = max(1e-4, float(wrap))
    normalization = 1.0 / (2.0 * w)
    wrapped = max(0.0, min(1.0, 0.5 + ((w - 0.5 + n) - 0.5) * 2.0))
    stepped = normalization * vrf_npr_step(wrapped, sharpness)
    b = max(0.0, min(1.0, float(pbr_blend)))
    return stepped * (1.0 - b) + max(0.0, n) * b


def vrf_specular_color_citadel(
    albedo: tuple[float, float, float],
    metalness: float,
) -> tuple[float, float, float]:
    """MIT ValveResourceFormat ``GetSpecularColorCitadel`` from ``citadel.slang``."""
    r, g, b = float(albedo[0]), float(albedo[1]), float(albedo[2])
    m = max(0.0, min(1.0, float(metalness)))
    albedo_max = max(r, g, b)
    dark_gate = max(0.0, min(1.0, albedo_max * 25.0))
    f0 = 0.04
    return (
        (f0 * (1.0 - m) + r * m) * dark_gate,
        (f0 * (1.0 - m) + g * m) * dark_gate,
        (f0 * (1.0 - m) + b * m) * dark_gate,
    )


def vrf_self_illum_fresnel_mask(
    ndotv: float,
    tint: tuple[float, float, float],
    *,
    exponent: float = VRF_SELF_ILLUM_FRESNEL_EXPONENT,
    mask_range: tuple[float, float] = (0.0, 1.0),
) -> tuple[float, float, float]:
    """MIT ValveResourceFormat ``ApplySelfIllumFresnel`` mask from ``citadel/pbr.frag.slang``."""
    fresnel = max(0.0, float(ndotv)) ** max(1e-4, float(exponent))
    r0, r1 = float(mask_range[0]), float(mask_range[1])
    span = r1 - r0
    if abs(span) > 1e-8:
        blend = max(0.0, min(1.0, (fresnel - r0) / span))
    else:
        blend = 1.0 if fresnel > r0 else 0.0
    return (
        float(tint[0]) * (1.0 - blend) + blend,
        float(tint[1]) * (1.0 - blend) + blend,
        float(tint[2]) * (1.0 - blend) + blend,
    )


def vrf_glass_beer_lambert(
    albedo: tuple[float, float, float],
    nov: float,
) -> tuple[float, float, float]:
    """MIT ValveResourceFormat ``AddGlassTransmission`` Beer-Lambert curve from ``citadel/pbr.frag.slang``."""
    inv_nov = 1.0 / max(0.01, float(nov))
    return (
        min(1.0, max(0.01, float(albedo[0])) ** inv_nov),
        min(1.0, max(0.01, float(albedo[1])) ** inv_nov),
        min(1.0, max(0.01, float(albedo[2])) ** inv_nov),
    )


def vrf_is_npr_vmat(vmat: dict | None) -> bool:
    """Return True when a Source 2 ``vmat`` dictionary enables ``F_USE_NPR_LIGHTING``."""
    if not isinstance(vmat, dict):
        return False
    ip = vmat.get("IntParams")
    if isinstance(ip, dict):
        val = ip.get("F_USE_NPR_LIGHTING")
        if val is not None:
            try:
                return int(val) != 0
            except (TypeError, ValueError):
                return bool(val)
    return False


def _load_tbbmalloc_library(dll_paths=None):
    """Locate Blender's bundled ``tbbmalloc`` shared library cleanly without side effects."""
    candidates: list[str] = []
    if dll_paths is not None:
        for p in dll_paths:
            if p:
                candidates.append(str(p))
    elif os.name == "nt":
        # Prefer the exact tbbmalloc.dll already loaded in the host process (Blender 4.2-5.x).
        try:
            k32 = ctypes.windll.kernel32
            k32.GetModuleHandleW.argtypes = [ctypes.c_wchar_p]
            k32.GetModuleHandleW.restype = ctypes.c_void_p
            if k32.GetModuleHandleW("tbbmalloc.dll"):
                return ctypes.CDLL("tbbmalloc.dll"), "tbbmalloc.dll"
        except Exception:
            pass
        exe_dir = Path(sys.executable).resolve().parent
        for rel in (
            exe_dir / "blender.shared" / "tbbmalloc.dll",
            exe_dir / "tbbmalloc.dll",
            exe_dir.parent / "blender.shared" / "tbbmalloc.dll",
        ):
            if rel.is_file():
                candidates.append(str(rel))
    else:
        for name in ("libtbbmalloc.so.2", "libtbbmalloc.dylib"):
            candidates.append(name)

    for cand in candidates:
        p = Path(cand)
        if os.name == "nt" and not p.is_file():
            continue
        try:
            return ctypes.CDLL(str(cand)), str(cand)
        except OSError:
            continue
    return None, ""


def configure_tbbmalloc_soft_heap_limit(
    limit_bytes: int | None = None,
    *,
    dll_paths=None,
) -> dict:
    """Clean-room soft heap limit via oneTBB ``scalable_allocation_mode(TBBMALLOC_SET_SOFT_HEAP_LIMIT)``.

    Reduces Blender Midtown map assembly peak RSS by ~2 GB when ``tbbmalloc`` is present,
    and safely no-ops when the allocator library is unavailable.
    """
    if limit_bytes is None:
        env_mb = os.environ.get("DOLLY_TBBMALLOC_SOFT_LIMIT_MB", "").strip()
        if env_mb:
            try:
                limit_bytes = max(256, int(float(env_mb))) * 1024 * 1024
            except ValueError:
                limit_bytes = DEFAULT_TBBMALLOC_SOFT_LIMIT_BYTES
        else:
            limit_bytes = DEFAULT_TBBMALLOC_SOFT_LIMIT_BYTES
    eff_limit = max(64 * 1024 * 1024, int(limit_bytes))
    lib, resolved = _load_tbbmalloc_library(dll_paths=dll_paths)
    if lib is None:
        return {"applied": False, "reason": "not_found", "limit_bytes": eff_limit, "library": ""}
    try:
        fn = getattr(lib, "scalable_allocation_mode", None)
        if fn is None:
            return {"applied": False, "reason": "missing_symbol", "limit_bytes": eff_limit, "library": resolved}
        fn.argtypes = [ctypes.c_int, ctypes.c_ssize_t]
        fn.restype = ctypes.c_int
        rc = int(fn(TBBMALLOC_SET_SOFT_HEAP_LIMIT, eff_limit))
        return {
            "applied": (rc == TBBMALLOC_OK),
            "rc": rc,
            "limit_bytes": eff_limit,
            "library": resolved,
        }
    except Exception as exc:
        return {"applied": False, "reason": str(exc), "limit_bytes": eff_limit, "library": resolved}


def release_tbbmalloc_buffers(*, dll_paths=None) -> bool:
    """Flush free oneTBB allocator slabs back to the OS after heavy map import/culling."""
    lib, _ = _load_tbbmalloc_library(dll_paths=dll_paths)
    if lib is None:
        return False
    try:
        fn = getattr(lib, "scalable_allocation_command", None)
        if fn is None:
            return False
        fn.argtypes = [ctypes.c_int, ctypes.c_void_p]
        fn.restype = ctypes.c_int
        return int(fn(TBBMALLOC_CLEAN_ALL_BUFFERS, None)) == TBBMALLOC_OK
    except Exception:
        return False


def detect_hard_edge_creases(
    positions,
    normals,
    faces,
    *,
    pos_eps: float = 1e-4,
    normal_angle_deg: float = 22.0,
    face_angle_deg: float = 35.0,
) -> dict:
    """Clean-room detector for split-vertex creases, crease-angle seams, and zero-area stitch seams.

    Works on raw vertex arrays without welding vertices so UVs, vertex groups, shape keys,
    and tangents remain completely intact.
    """
    import numpy as np

    pos = np.asarray(positions, dtype=np.float64)
    nrm = np.asarray(normals, dtype=np.float64) if normals is not None else None
    if pos.ndim != 2 or pos.shape[0] == 0 or not faces:
        return {
            "sharp_edges": set(),
            "split_crease_edges": 0,
            "shared_crease_edges": 0,
            "zero_area_stitch_edges": 0,
        }

    inv_eps = 1.0 / max(1e-8, float(pos_eps))
    qpos = np.rint(pos * inv_eps).astype(np.int64)
    pos_id_map: dict[tuple[int, int, int], int] = {}
    pos_ids = np.empty(pos.shape[0], dtype=np.int64)
    for vi in range(pos.shape[0]):
        key = (int(qpos[vi, 0]), int(qpos[vi, 1]), int(qpos[vi, 2]))
        pid = pos_id_map.get(key)
        if pid is None:
            pid = len(pos_id_map)
            pos_id_map[key] = pid
        pos_ids[vi] = pid

    per_loop_normals = nrm is not None and nrm.ndim == 2 and nrm.shape[0] != pos.shape[0]
    cos_norm = math.cos(math.radians(max(0.5, min(179.0, float(normal_angle_deg)))))
    cos_face = math.cos(math.radians(max(0.5, min(179.0, float(face_angle_deg)))))

    def _unit(v: np.ndarray) -> np.ndarray | None:
        ln = float(np.linalg.norm(v))
        return (v / ln) if ln > 1e-8 else None

    # Spatial undirected edge -> list of (edge_uv, n_u, n_v, face_normal, is_degenerate)
    spatial_edges: dict[tuple[int, int], list[tuple[tuple[int, int], np.ndarray | None, np.ndarray | None, np.ndarray | None, bool]]] = {}
    loop_cursor = 0
    for face in faces:
        flen = len(face)
        if flen < 3:
            loop_cursor += flen
            continue
        p0 = pos[int(face[0])]
        # Newell / cross-product face normal & area check
        fn_acc = np.zeros(3, dtype=np.float64)
        for k in range(1, flen - 1):
            e1 = pos[int(face[k])] - p0
            e2 = pos[int(face[k + 1])] - p0
            fn_acc += np.cross(e1, e2)
        area2 = float(np.linalg.norm(fn_acc))
        is_degen = area2 <= 1e-10
        f_normal = (fn_acc / area2) if not is_degen else None

        for k in range(flen):
            u = int(face[k])
            v = int(face[(k + 1) % flen])
            pu, pv = int(pos_ids[u]), int(pos_ids[v])
            if pu == pv:
                continue
            if nrm is not None:
                if per_loop_normals:
                    nu_raw = nrm[loop_cursor + k] if (loop_cursor + k) < nrm.shape[0] else None
                    nv_raw = nrm[loop_cursor + ((k + 1) % flen)] if (loop_cursor + ((k + 1) % flen)) < nrm.shape[0] else None
                else:
                    nu_raw = nrm[u] if u < nrm.shape[0] else None
                    nv_raw = nrm[v] if v < nrm.shape[0] else None
                nu = _unit(nu_raw) if nu_raw is not None else None
                nv = _unit(nv_raw) if nv_raw is not None else None
            else:
                nu = nv = None

            if pu < pv:
                skey = (pu, pv)
                n_lo, n_hi = nu, nv
            else:
                skey = (pv, pu)
                n_lo, n_hi = nv, nu
            ekey = (u, v) if u < v else (v, u)
            spatial_edges.setdefault(skey, []).append((ekey, n_lo, n_hi, f_normal, is_degen))
        loop_cursor += flen

    sharp_edges: set[tuple[int, int]] = set()
    split_count = 0
    shared_count = 0
    stitch_count = 0

    for entries in spatial_edges.values():
        if len(entries) < 2:
            continue
        has_degen = any(e[4] for e in entries)
        real_entries = [e for e in entries if not e[4]]

        # Zero-area stitch seam: a degenerate triangle bridges two divergent real faces
        # or carries a split normal discontinuity along a real edge.
        if has_degen and real_entries:
            stitch_sharp = False
            for i in range(len(real_entries)):
                fi = real_entries[i][3]
                for j in range(i + 1, len(real_entries)):
                    fj = real_entries[j][3]
                    if fi is not None and fj is not None and float(np.dot(fi, fj)) < cos_face:
                        stitch_sharp = True
                        break
                if stitch_sharp:
                    break
            if not stitch_sharp:
                for i in range(len(entries)):
                    for j in range(i + 1, len(entries)):
                        for side in (1, 2):
                            ni, nj = entries[i][side], entries[j][side]
                            if ni is not None and nj is not None and float(np.dot(ni, nj)) < cos_norm:
                                stitch_sharp = True
                                break
                        if stitch_sharp:
                            break
                    if stitch_sharp:
                        break
            if stitch_sharp:
                for e in real_entries:
                    if e[0] not in sharp_edges:
                        sharp_edges.add(e[0])
                        stitch_count += 1
                continue

        if len(real_entries) < 2:
            continue

        # Compare pairs of real faces meeting on this spatial edge.
        for i in range(len(real_entries)):
            ek_i, nlo_i, nhi_i, fn_i, _ = real_entries[i]
            for j in range(i + 1, len(real_entries)):
                ek_j, nlo_j, nhi_j, fn_j, _ = real_entries[j]
                is_split = (ek_i != ek_j)
                divergent = False
                if nlo_i is not None and nlo_j is not None and float(np.dot(nlo_i, nlo_j)) < cos_norm:
                    divergent = True
                elif nhi_i is not None and nhi_j is not None and float(np.dot(nhi_i, nhi_j)) < cos_norm:
                    divergent = True
                elif fn_i is not None and fn_j is not None and float(np.dot(fn_i, fn_j)) < cos_face:
                    divergent = True
                if divergent:
                    for ek in (ek_i, ek_j):
                        if ek not in sharp_edges:
                            sharp_edges.add(ek)
                            if is_split:
                                split_count += 1
                            else:
                                shared_count += 1

    return {
        "sharp_edges": sharp_edges,
        "split_crease_edges": split_count,
        "shared_crease_edges": shared_count,
        "zero_area_stitch_edges": stitch_count,
    }


def _preserve_hard_edge_normals(
    objects,
    *,
    pos_eps: float = 1e-4,
    normal_angle_deg: float = 22.0,
    face_angle_deg: float = 35.0,
) -> dict:
    """Mark split-vertex creases, crease seams, and zero-area stitch seams as sharp edges in Blender.

    Never welds or deletes vertices, leaving UV layers, color attributes, shape keys,
    and bone skinning weights 100% untouched.
    """
    import numpy as np

    totals = {
        "sharp_meshes": 0,
        "sharp_edges_marked": 0,
        "split_crease_edges": 0,
        "shared_crease_edges": 0,
        "zero_area_stitch_edges": 0,
    }
    seen_meshes: set[int] = set()
    for obj in objects:
        if getattr(obj, "type", None) != "MESH" or not getattr(obj, "data", None):
            continue
        mesh = obj.data
        ptr = mesh.as_pointer()
        if ptr in seen_meshes or mesh.get("_dolly_sharp_edges_done"):
            continue
        seen_meshes.add(ptr)
        nv = len(mesh.vertices)
        ne = len(mesh.edges)
        np_cnt = len(mesh.polygons)
        nl = len(mesh.loops)
        if nv < 3 or ne == 0 or np_cnt == 0:
            mesh["_dolly_sharp_edges_done"] = 1
            continue

        vco = np.empty(nv * 3, dtype=np.float32)
        mesh.vertices.foreach_get("co", vco)
        positions = vco.reshape(nv, 3)

        normals = None
        if hasattr(mesh, "corner_normals") and len(mesh.corner_normals) == nl and nl > 0:
            cn = np.empty(nl * 3, dtype=np.float32)
            mesh.corner_normals.foreach_get("vector", cn)
            normals = cn.reshape(nl, 3)
        else:
            vn = np.empty(nv * 3, dtype=np.float32)
            mesh.vertices.foreach_get("normal", vn)
            normals = vn.reshape(nv, 3)

        lstart = np.empty(np_cnt, dtype=np.int32)
        ltotal = np.empty(np_cnt, dtype=np.int32)
        mesh.polygons.foreach_get("loop_start", lstart)
        mesh.polygons.foreach_get("loop_total", ltotal)
        lverts = np.empty(nl, dtype=np.int32)
        mesh.loops.foreach_get("vertex_index", lverts)
        faces = [lverts[int(s):int(s + t)].tolist() for s, t in zip(lstart, ltotal)]

        res = detect_hard_edge_creases(
            positions,
            normals,
            faces,
            pos_eps=pos_eps,
            normal_angle_deg=normal_angle_deg,
            face_angle_deg=face_angle_deg,
        )
        sharp_set = res["sharp_edges"]
        if sharp_set:
            everts = np.empty(ne * 2, dtype=np.int32)
            mesh.edges.foreach_get("vertices", everts)
            everts = everts.reshape(ne, 2)
            attr = mesh.attributes.get("sharp_edge")
            if attr is None:
                attr = mesh.attributes.new(name="sharp_edge", type="BOOLEAN", domain="EDGE")
                existing = np.zeros(ne, dtype=bool)
            else:
                existing = np.empty(ne, dtype=bool)
                attr.data.foreach_get("value", existing)
            marked = 0
            for ei in range(ne):
                u = int(everts[ei, 0])
                v = int(everts[ei, 1])
                key = (u, v) if u < v else (v, u)
                if key in sharp_set:
                    if not existing[ei]:
                        existing[ei] = True
                        marked += 1
            if marked > 0:
                attr.data.foreach_set("value", existing)
                totals["sharp_meshes"] += 1
                totals["sharp_edges_marked"] += marked
                totals["split_crease_edges"] += res["split_crease_edges"]
                totals["shared_crease_edges"] += res["shared_crease_edges"]
                totals["zero_area_stitch_edges"] += res["zero_area_stitch_edges"]
        mesh["_dolly_sharp_edges_done"] = 1
    return totals


def _parse_manifest_path(argv: list[str]) -> Path:
    if "--" not in argv:
        raise ValueError("Expected '-- <manifest.json>' arguments.")
    idx = argv.index("--")
    if idx + 1 >= len(argv):
        raise ValueError("Missing manifest JSON path after '--'.")
    return Path(argv[idx + 1]).resolve()


def _source_vec_to_native(v):
    return (float(v[1]), -float(v[0]), float(v[2]))


def _source_pos_to_native_m(pos_u):
    return (
        float(pos_u[1]) * SOURCE_METRES,
        -float(pos_u[0]) * SOURCE_METRES,
        float(pos_u[2]) * SOURCE_METRES,
    )


def _source_pyr_to_basis(pitch_deg: float, yaw_deg: float, roll_deg: float):
    pr = math.radians(pitch_deg)
    yr = math.radians(yaw_deg)
    rr = math.radians(roll_deg)
    cp, sp = math.cos(pr), math.sin(pr)
    cy, sy = math.cos(yr), math.sin(yr)
    cr, sr = math.cos(rr), math.sin(rr)
    fwd = (cp * cy, cp * sy, -sp)
    right = (-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp)
    up = (cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp)
    return fwd, right, up


def _fnv1a_bone_key_hex(name: str) -> str:
    value = 2166136261
    for byte in name.encode("ascii", errors="ignore").lower():
        value ^= byte
        value = (value * 16777619) & 0xFFFFFFFF
    return f"{(value | 0x80000000):08x}"


def _ensure_fcurves(id_block, id_type: str, action_name: str):
    import bpy

    ad = id_block.animation_data or id_block.animation_data_create()
    action = ad.action
    if action is None:
        action = bpy.data.actions.new(action_name)
        ad.action = action
    if hasattr(action, "slots"):
        from bpy_extras import anim_utils

        slot = getattr(ad, "action_slot", None)
        if slot is None:
            slot = action.slots.new(id_type=id_type, name=id_block.name)
            ad.action_slot = slot
        return anim_utils.action_ensure_channelbag_for_slot(action, slot).fcurves
    return action.fcurves


_FCURVE_INTERP_ENUM: dict[str, int] | None = None


def _get_fcurve_interp_enum(fc) -> dict[str, int] | None:
    global _FCURVE_INTERP_ENUM
    if _FCURVE_INTERP_ENUM is not None:
        return _FCURVE_INTERP_ENUM
    try:
        prop = fc.keyframe_points[0].bl_rna.properties["interpolation"]
        mapping = {item.identifier: int(item.value) for item in prop.enum_items}
        if "CONSTANT" in mapping and "LINEAR" in mapping:
            _FCURVE_INTERP_ENUM = mapping
            return mapping
    except Exception:
        pass
    return None


def _write_fcurve(fcurves, data_path: str, index: int, frames, values,
                  *, hold_frames: set[int] | frozenset[int] = ()) -> None:
    count = len(frames)
    if not count:
        return
    import numpy as np

    fc = fcurves.new(data_path=data_path, index=index)
    fc.keyframe_points.add(count)
    flat = np.empty(count * 2, dtype=np.float64)
    flat[0::2] = frames
    flat[1::2] = values
    fc.keyframe_points.foreach_set("co", flat)
    enum_map = _get_fcurve_interp_enum(fc)
    if enum_map is not None:
        lin_v = enum_map["LINEAR"]
        con_v = enum_map["CONSTANT"]
        if hold_frames:
            interp_arr = np.fromiter(
                (con_v if int(f) in hold_frames else lin_v for f in frames),
                dtype=np.int32,
                count=count,
            )
        else:
            interp_arr = np.full(count, lin_v, dtype=np.int32)
        try:
            fc.keyframe_points.foreach_set("interpolation", interp_arr)
        except Exception:
            for i, kp in enumerate(fc.keyframe_points):
                kp.interpolation = "CONSTANT" if frames[i] in hold_frames else "LINEAR"
    else:
        for i, kp in enumerate(fc.keyframe_points):
            kp.interpolation = "CONSTANT" if frames[i] in hold_frames else "LINEAR"
    fc.update()


def _camera_matrix_native(pos_u, pitch_deg: float, yaw_deg: float, roll_deg: float):
    from mathutils import Matrix, Vector

    fwd_s, right_s, up_s = _source_pyr_to_basis(pitch_deg, yaw_deg, roll_deg)
    fwd = _source_vec_to_native(fwd_s)
    right = _source_vec_to_native(right_s)
    up = _source_vec_to_native(up_s)
    rot = Matrix((
        (right[0], up[0], -fwd[0], 0.0),
        (right[1], up[1], -fwd[1], 0.0),
        (right[2], up[2], -fwd[2], 0.0),
        (0.0, 0.0, 0.0, 1.0),
    ))
    loc = Vector(_source_pos_to_native_m(pos_u))
    return Matrix.Translation(loc) @ rot


def _source_object_matrix_native(pos_u, pyr_deg, scale=(1.0, 1.0, 1.0)):
    from mathutils import Matrix, Vector

    loc = Vector(_source_pos_to_native_m(pos_u))
    r_s2n = Matrix.Rotation(-math.pi * 0.5, 4, "Z")
    r_n2s = Matrix.Rotation(math.pi * 0.5, 4, "Z")
    rx = Matrix.Rotation(math.radians(float(pyr_deg[2])), 4, "X")
    ry = Matrix.Rotation(math.radians(float(pyr_deg[0])), 4, "Y")
    rz = Matrix.Rotation(math.radians(float(pyr_deg[1])), 4, "Z")
    rot_native = r_s2n @ (rz @ ry @ rx) @ r_n2s
    smat = Matrix.Diagonal((float(scale[0]), float(scale[1]), float(scale[2]), 1.0))
    return Matrix.Translation(loc) @ rot_native @ smat


def _ensure_collection(scene, name: str):
    import bpy

    col = bpy.data.collections.get(name)
    if col is None:
        col = bpy.data.collections.new(name)
        scene.collection.children.link(col)
    return col


def _move_to_collection(obj, target_col) -> None:
    for col in list(obj.users_collection):
        col.objects.unlink(obj)
    target_col.objects.link(obj)


def _register_scene_prop(
    scene,
    prop_name: str,
    default_val: float,
    min_val: float,
    max_val: float,
    description: str,
) -> None:
    if prop_name not in scene:
        scene[prop_name] = float(default_val)
    try:
        ui = scene.id_properties_ui(prop_name)
        ui.update(
            min=float(min_val),
            max=float(max_val),
            soft_min=float(min_val),
            soft_max=float(max_val),
            description=description,
        )
    except Exception:
        pass


def _attach_driver(target_struct, prop_path: str, var_type: str, **tgt_props) -> None:
    try:
        drv = target_struct.driver_add(prop_path).driver
        drv.type = "AVERAGE"
        var = drv.variables.new()
        var.name = "v"
        var.type = var_type
        tgt = var.targets[0]
        for k, v in tgt_props.items():
            setattr(tgt, k, v)
    except Exception:
        pass


def _drive_from_scene_prop(
    target_struct,
    prop_path: str,
    scene,
    scene_prop: str,
    default_val: float,
    min_val: float,
    max_val: float,
    description: str,
) -> None:
    _register_scene_prop(scene, scene_prop, default_val, min_val, max_val, description)
    _attach_driver(target_struct, prop_path, "SINGLE_PROP", id_type="SCENE", id=scene, data_path=f'["{scene_prop}"]')


def _configure_render_engine(scene, engine_choice: str, width: int, height: int, fps: float) -> str:
    import bpy

    version = bpy.app.version[:2]
    desired = (engine_choice or "eevee").strip().lower()
    if desired == "eevee":
        eevee_id = "BLENDER_EEVEE_NEXT" if (4, 2) <= version < (5, 0) else "BLENDER_EEVEE"
        try:
            scene.render.engine = eevee_id
        except TypeError:
            scene.render.engine = "BLENDER_EEVEE"
    else:
        scene.render.engine = "CYCLES"

    if hasattr(scene, "cycles"):
        scene.cycles.samples = 128
        scene.cycles.preview_samples = 64
        scene.cycles.use_adaptive_sampling = True
        scene.cycles.use_preview_adaptive_sampling = True
        scene.cycles.use_denoising = True
        scene.cycles.use_preview_denoising = True
        scene.cycles.max_bounces = 8
        scene.cycles.diffuse_bounces = 4
        scene.cycles.glossy_bounces = 4
        scene.cycles.transmission_bounces = 6
        scene.cycles.transparent_max_bounces = 16
        if hasattr(scene.cycles, "volume_bounces"):
            scene.cycles.volume_bounces = 0
        if hasattr(scene.cycles, "volume_step_rate"):
            scene.cycles.volume_step_rate = 1.5
        if hasattr(scene.cycles, "volume_max_steps"):
            scene.cycles.volume_max_steps = 64
        try:
            prefs = bpy.context.preferences.addons["cycles"].preferences
            for backend in ("OPTIX", "CUDA", "HIP", "ONEAPI", "METAL"):
                try:
                    prefs.compute_device_type = backend
                    prefs.get_devices()
                    if any(d.type == backend for d in prefs.devices):
                        for d in prefs.devices:
                            d.use = True
                        scene.cycles.device = "GPU"
                        break
                except Exception:
                    continue
        except Exception:
            pass

    eevee = getattr(scene, "eevee", None)
    if eevee is not None:
        for attr, val in (
            ("use_raytracing", True),
            ("use_shadows", True),
            ("use_shadow_jitter_viewport", True),
            ("shadow_pool_size", "1024"),
            ("shadow_resolution_scale", 1.0),
            ("taa_render_samples", 64),
            ("taa_samples", 16),
            # Deadlock maps already carry 1:1 baked Source 2 SH2 diffuse GI; use screen-space
            # Fast GI in AMBIENT_OCCLUSION mode so vehicles, curbs, and heroes get crisp contact
            # grounding without bright skybox color bleeding underneath dark chassis overhangs.
            ("use_fast_gi", True),
            ("fast_gi_method", "AMBIENT_OCCLUSION"),
            ("fast_gi_thickness_near", 0.85),
            ("fast_gi_distance", 12.0),
            ("use_overscan", True),
            ("overscan_size", 5.0),
            ("volumetric_start", 0.5),
            ("volumetric_end", 150.0),
            ("volumetric_samples", 64),
            ("volumetric_tile_size", "8"),
            ("use_volumetric_shadows", False),
        ):
            if hasattr(eevee, attr):
                try:
                    setattr(eevee, attr, val)
                except Exception:
                    pass
        rto = getattr(eevee, "ray_tracing_options", None)
        if rto is not None:
            for attr, val in (
                ("screen_trace_thickness", 0.85),
                ("screen_trace_quality", 0.50),
                ("trace_max_roughness", 0.78),
            ):
                if hasattr(rto, attr):
                    try:
                        setattr(rto, attr, val)
                    except Exception:
                        pass

    scene.render.resolution_x = max(64, int(width))
    scene.render.resolution_y = max(64, int(height))
    scene.render.resolution_percentage = 100
    fps_int = max(1, int(round(fps)))
    scene.render.fps = fps_int
    scene.render.fps_base = float(fps_int) / max(1.0, float(fps))

    # Use Standard (identity linear->sRGB OETF) because Dolly's compositor applies Deadlock's
    # exact 7-parameter Hable Filmic curve (from basepostprocess_deadlock.vpost_c) before output.
    # Artists can toggle dolly_use_deadlock_tonemap=0 and switch View Transform back to AgX anytime.
    for vt in ("Standard", "AgX", "Filmic"):
        try:
            scene.view_settings.view_transform = vt
            break
        except TypeError:
            continue
    try:
        scene.view_settings.look = "None"
        scene.view_settings.exposure = 0.0
        scene.view_settings.gamma = 1.0
    except Exception:
        pass
    return scene.render.engine


class _NB:
    """Compact Blender node graph builder preserving exact node types and coordinates."""

    def __init__(self, nt):
        self.nt, self.nodes, self.links = nt, nt.nodes, nt.links

    def _wire(self, sock, val):
        if hasattr(val, "node"):
            self.links.new(val, sock)
        else:
            sock.default_value = val

    def node(self, bl_idname, loc, *, label=None, name=None, parent=None, width=None, color=None, props=None, inputs=None):
        n = self.nodes.new(bl_idname)
        n.location = loc
        if label is not None:
            n.label = label
        if name is not None:
            n.name = name
        if parent is not None:
            n.parent = parent
        if width is not None:
            n.width = width
        if color is not None:
            n.use_custom_color = True
            n.color = color
        if props:
            for k, v in props.items():
                setattr(n, k, v)
        if inputs:
            for k, v in inputs.items():
                self._wire(n.inputs[k], v)
        return n

    def m(self, op, a, b=None, c=None, *, loc=(0, 0), clamp=False, parent=None):
        n = self.node("ShaderNodeMath", loc, parent=parent, props={"operation": op, "use_clamp": bool(clamp)})
        for i, v in enumerate((a, b, c)):
            if v is not None:
                self._wire(n.inputs[i], v if hasattr(v, "node") else float(v))
        return n.outputs[0]

    def v(self, op, a, b=None, loc=(0, 0), *, label=None, scalar=None, parent=None):
        n = self.node("ShaderNodeVectorMath", loc, label=label, parent=parent, props={"operation": op})
        self._wire(n.inputs[0], a)
        if b is not None:
            idx = 3 if op == "SCALE" else 1
            self._wire(n.inputs[idx], b if hasattr(b, "node") else (float(b) if idx == 3 else b))
        is_scalar = (op in {"DOT_PRODUCT", "LENGTH"}) if scalar is None else scalar
        return n.outputs["Value" if is_scalar else "Vector"]

    def mix(self, dtype, fac, a, b, loc=(0, 0), *, blend=None, parent=None):
        props = {"data_type": dtype}
        if blend is not None:
            props["blend_type"] = blend
        n = self.node("ShaderNodeMix", loc, parent=parent, props=props)
        if dtype == "RGBA":
            self._wire(n.inputs[0], fac)
            self._wire(n.inputs[6], a)
            self._wire(n.inputs[7], b)
            return n.outputs[2]
        self._wire(n.inputs["Factor"], fac)
        self._wire(n.inputs["A"], a)
        self._wire(n.inputs["B"], b)
        return n.outputs["Result"]

    def map_range(self, val, fmin, fmax, tmin=0.0, tmax=1.0, loc=(0, 0), *, interp="LINEAR", clamp=True, parent=None):
        return self.node(
            "ShaderNodeMapRange", loc, parent=parent, props={"interpolation_type": interp, "clamp": clamp},
            inputs={"Value": val, "From Min": fmin, "From Max": fmax, "To Min": tmin, "To Max": tmax},
        ).outputs["Result"]

    def val(self, default, loc, *, label=None, scene_prop=None, parent=None, width=None):
        n = self.node("ShaderNodeValue", loc, label=label, parent=parent, width=width)
        n.outputs[0].default_value = float(default)
        if scene_prop is not None:
            scene, key, lo, hi, desc = scene_prop
            _drive_from_scene_prop(n.outputs[0], "default_value", scene, key, default, lo, hi, desc)
        return n

    def group(self, tree, loc, *, name=None, label=None, width=None, parent=None, color=None, inputs=None):
        return self.node("ShaderNodeGroup", loc, name=name, label=label, width=width, parent=parent, color=color,
                         props={"node_tree": tree}, inputs=inputs)

    def link(self, src, dst):
        self.links.new(src, dst)


def _new_node_group(name: str, tree_type: str = "ShaderNodeTree", inputs=(), outputs=(), *, replace: bool = False):
    import bpy

    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        if not replace:
            return existing, True
        bpy.data.node_groups.remove(existing)
    group = bpy.data.node_groups.new(name, tree_type)
    for spec in inputs:
        sname, stype, *rest = spec
        sk = group.interface.new_socket(name=sname, in_out="INPUT", socket_type=stype)
        if rest:
            sk.default_value = rest[0]
        if len(rest) >= 3:
            sk.min_value, sk.max_value = rest[1], rest[2]
    for sname, stype in outputs:
        group.interface.new_socket(name=sname, in_out="OUTPUT", socket_type=stype)
    return group, False


def _select_normal_or_geom(b: _NB, normal_in, geom, *, x: int = -820, y: int = 140, normalize: bool = True):
    has_n = b.m("GREATER_THAN", b.v("LENGTH", normal_in, loc=(x, y - 100)), 0.001, loc=(x + 180, y - 100))
    n_sel = b.mix("VECTOR", has_n, geom.outputs["Normal"], normal_in, loc=(x + 360, y))
    return b.v("NORMALIZE", n_sel, loc=(x + 540, y)) if normalize else n_sel


def _wire_energy_split_weights(b: _NB, inp, *, rm_scale: float, x0: int, y0: int):
    one_m = b.m("SUBTRACT", 1.0, inp.outputs["Metallic"], loc=(x0, y0), clamp=True)
    r_sq = b.m("MULTIPLY", inp.outputs["Roughness"], inp.outputs["Roughness"], loc=(x0, y0 - 160))
    rm_s = b.m("MULTIPLY", b.m("MULTIPLY", inp.outputs["Metallic"], r_sq, loc=(x0 + 160, y0 - 160)),
               rm_scale, loc=(x0 + 320, y0 - 160))
    sh2_w = b.m("MAXIMUM", one_m, rm_s, loc=(x0 + 480, y0), clamp=True)
    return one_m, sh2_w


def _read_vmat_dict(mat) -> dict:
    vmat = mat.get("vmat") if hasattr(mat, "get") else None
    if isinstance(vmat, dict) or hasattr(vmat, "to_dict"):
        return vmat.to_dict() if hasattr(vmat, "to_dict") else dict(vmat)
    return {}


def _forward_socket(nt, src, dst, *, is_color: bool = False) -> None:
    if src is None:
        return
    if src.is_linked:
        nt.links.new(src.links[0].from_socket, dst)
    else:
        dst.default_value = tuple(src.default_value) if is_color else float(src.default_value)


def _load_tex_node(nt, path, loc, *, non_color: bool = False, check_existing: bool = True, props=None):
    import bpy

    img = bpy.data.images.load(str(path), check_existing=check_existing)
    if non_color:
        try:
            img.colorspace_settings.name = "Non-Color"
        except TypeError:
            pass
    tex = nt.nodes.new("ShaderNodeTexImage")
    tex.image = img
    tex.location = loc
    if props:
        for k, v in props.items():
            setattr(tex, k, v)
    return tex


def _non_trivial_tint(vec, *, check_max_one: bool = False):
    if not isinstance(vec, (list, tuple)) or len(vec) < 3:
        return None
    r, g, b = float(vec[0]), float(vec[1]), float(vec[2])
    if max(r, g, b) <= 0.02 or min(r, g, b) >= 0.98 or (check_max_one and max(r, g, b) > 1.01):
        return None
    return (_srgb_to_linear(r), _srgb_to_linear(g), _srgb_to_linear(b), 1.0)


def _wire_orig_emission(nt, em_col_in, em_str_in, node) -> None:
    em_str_val = float(em_str_in.default_value)
    if em_str_val > 0.01 and (em_col_in.is_linked or max(float(c) for c in em_col_in.default_value[:3]) > 0.01):
        _forward_socket(nt, em_col_in, node.inputs["Orig Emission"], is_color=True)
        node.inputs["Orig Emission Strength"].default_value = em_str_val


def _wire_env_tex_chain(b: _NB, exr_path: str, rot_z_deg: float, x0: int, y0: int, *, linear_if_exr: bool = True):
    import bpy

    img = bpy.data.images.load(exr_path, check_existing=True)
    try:
        img.colorspace_settings.name = (
            "Linear Rec.709" if (not linear_if_exr or exr_path.lower().endswith(".exr")) else "sRGB"
        )
    except TypeError:
        pass
    tc = b.node("ShaderNodeTexCoord", (x0, y0))
    mp = b.node(
        "ShaderNodeMapping", (x0 + 200, y0),
        inputs={"Vector": tc.outputs["Generated"], "Rotation": (0.0, 0.0, math.radians(rot_z_deg))},
    )
    return b.node("ShaderNodeTexEnvironment", (x0 + 440, y0), props={"image": img}, inputs={"Vector": mp.outputs["Vector"]})


def _create_hable_filmic_compositor_group():
    """Deadlock's 7-parameter Hable Filmic tonemap (basepostprocess_deadlock.vpost_c)."""
    ng, exists = _new_node_group(
        "Dolly | Hable Filmic Tonemap", "CompositorNodeTree",
        inputs=(("Image", "NodeSocketColor"), ("Exposure", "NodeSocketFloat", 2.90), ("Enable", "NodeSocketFloat", 1.0)),
        outputs=(("Image", "NodeSocketColor"),),
    )
    if exists:
        return ng
    b = _NB(ng)
    inp, out = b.node("NodeGroupInput", (-780, 0)), b.node("NodeGroupOutput", (760, 0))
    x_pos = b.v("MAXIMUM", inp.outputs["Image"], (0.0, 0.0, 0.0), loc=(-580, 40))
    xe = b.v("SCALE", x_pos, b.m("MULTIPLY", inp.outputs["Exposure"], 0.8992, loc=(-580, -140)), loc=(-400, 40))
    ax = b.v("SCALE", xe, 0.3538, loc=(-220, 120))
    num = b.v("MULTIPLY", xe, b.v("ADD", ax, (0.08236224,) * 3, loc=(-40, 200)), loc=(140, 200))
    den = b.v("ADD", b.v("MULTIPLY", xe, b.v("ADD", ax, (0.3258,) * 3, loc=(-40, -20)), loc=(140, -20)),
              (0.54467154,) * 3, loc=(300, -20))
    scaled = b.v("SCALE", b.v("DIVIDE", num, den, loc=(440, 100)), 1.253515, loc=(560, 100))
    clamped = b.v("MAXIMUM", b.v("MINIMUM", scaled, (1.0, 1.0, 1.0), loc=(560, -80)), (0.0, 0.0, 0.0), loc=(560, -220))
    b.link(b.mix("RGBA", inp.outputs["Enable"], inp.outputs["Image"], clamped, loc=(640, 0)), out.inputs["Image"])
    return ng


def _setup_deadlock_compositor(scene, env: dict) -> bool:
    """Wire Blender 5.3 Compositor: sky-safe Mist + Bloom + Vignette + Deadlock Hable Filmic."""
    import bpy

    try:
        if not hasattr(scene, "compositing_node_group"):
            return False
        if scene.view_layers:
            scene.view_layers[0].use_pass_mist = True
        if scene.world is not None and hasattr(scene.world, "mist_settings"):
            ms = scene.world.mist_settings
            fog_start_u = float(env.get("fog_start_u", 1000.0) or 1000.0)
            fog_end_u = float(env.get("fog_end_u", 27000.0) or 27000.0)
            ms.start = max(12.0, fog_start_u * SOURCE_METRES)
            ms.depth = max(160.0, min(700.0, max(0.0, fog_end_u - fog_start_u) * SOURCE_METRES))
            ms.falloff = "LINEAR"

        ng = bpy.data.node_groups.new("Dolly | Deadlock PostProcess", "CompositorNodeTree")
        ng.interface.new_socket(name="Image", in_out="OUTPUT", socket_type="NodeSocketColor")
        scene.compositing_node_group = ng
        scene.render.use_compositing = True
        b = _NB(ng)
        rl, out = b.node("CompositorNodeRLayers", (-680, 0)), b.node("NodeGroupOutput", (860, 0))

        # 1. Sky-safe Deadlock env_cubemap_fog atmospheric distance haze (never washes out skybox).
        fog_src = rl.outputs["Image"]
        if "Mist" in rl.outputs:
            sky_col = env.get("sky_color", [0.06, 0.14, 0.28])
            if "winter" in str(env.get("sky_name") or "").casefold():
                fog_rgb = (0.045, 0.085, 0.195, 1.0)
            else:
                fog_rgb = (
                    max(0.02, min(0.55, float(sky_col[0]) * 0.42 + 0.03)),
                    max(0.02, min(0.55, float(sky_col[1]) * 0.42 + 0.04)),
                    max(0.02, min(0.65, float(sky_col[2]) * 0.48 + 0.06)),
                    1.0,
                )
            mist_geom = b.m("MULTIPLY", rl.outputs["Mist"],
                            b.m("LESS_THAN", rl.outputs["Mist"], 0.995, loc=(-460, -160)), loc=(-300, -160))
            fog_str = b.val(0.24, (-460, -320), scene_prop=(
                scene, "dolly_fog_strength", 0.0, 1.0,
                "Deadlock atmospheric distance fog strength (sky-safe env_cubemap_fog mist)"))
            fog_mul = b.m("MULTIPLY", mist_geom, fog_str.outputs[0], loc=(-140, -180), clamp=True)
            fog_src = b.mix("RGBA", fog_mul, rl.outputs["Image"], fog_rgb, loc=(40, 0))

        exp_src, tm_en_n = fog_src, None
        try:
            exp_val = b.val(2.92, (120, -200), scene_prop=(
                scene, "dolly_tonemap_exposure", 0.1, 8.0,
                "Deadlock Hable Filmic linear exposure multiplier (2.92 calibrated to Midtown)"))
            tm_en_n = b.val(1.0, (120, -340), scene_prop=(
                scene, "dolly_use_deadlock_tonemap", 0.0, 1.0,
                "1.0 = exact Deadlock Hable Filmic curve (Standard view transform); 0.0 = raw linear for AgX"))
            eff_exp = b.mix("FLOAT", tm_en_n.outputs[0], 1.0, exp_val.outputs[0], loc=(240, -240))
            exp_sc = b.v("SCALE", fog_src, eff_exp, loc=(240, 0), label="Pre-Bloom Exposure")
            wb_temp = b.val(0.05, (240, -480), label="White Balance Temp", scene_prop=(
                scene, "dolly_white_balance_temp", -1.0, 1.0,
                "Deadlock linear white balance temperature (-1 cool blue, 0 neutral, +1 warm amber)"))
            wb_tint = b.val(0.0, (240, -600), label="White Balance Tint", scene_prop=(
                scene, "dolly_white_balance_tint", -1.0, 1.0,
                "Deadlock linear white balance tint (-1 green, 0 neutral, +1 magenta)"))
            wb_r = b.m("MULTIPLY_ADD", wb_tint.outputs[0], 0.09,
                       b.m("MULTIPLY_ADD", wb_temp.outputs[0], 0.18, 1.0, loc=(380, -440)), loc=(520, -440))
            wb_g = b.m("MULTIPLY_ADD", wb_tint.outputs[0], -0.14, 1.0, loc=(520, -560))
            wb_b = b.m("MULTIPLY_ADD", wb_tint.outputs[0], 0.09,
                       b.m("MULTIPLY_ADD", wb_temp.outputs[0], -0.18, 1.0, loc=(380, -680)), loc=(520, -680))
            wb_vec = b.node("ShaderNodeCombineXYZ", (660, -560), inputs={"X": wb_r, "Y": wb_g, "Z": wb_b})
            exp_src = b.v("MULTIPLY", exp_sc, wb_vec.outputs["Vector"], loc=(310, 0), label="Deadlock White Balance")
        except Exception:
            tm_en_n, exp_src = None, fog_src

        bloom_src = exp_src
        try:
            bloom_val = b.val(0.15, (340, -200), scene_prop=(
                scene, "dolly_bloom_strength", 0.0, 1.5,
                "Deadlock Bloom glow intensity on emissive signs, windows, and abilities"))
            def _glare(lbl, loc, img, thresh, size, strength_sock):
                g = b.node("CompositorNodeGlare", loc, label=lbl)
                for gtype in ("Bloom", "Fog Glow"):
                    try:
                        g.inputs["Type"].default_value = gtype
                        break
                    except Exception:
                        continue
                for k, v in (("Threshold", thresh), ("Smoothness", 0.18), ("Size", size)):
                    if k in g.inputs:
                        g.inputs[k].default_value = v
                if "Strength" in g.inputs:
                    b.link(strength_sock, g.inputs["Strength"])
                b.link(img, g.inputs["Image"])
                return g.outputs["Image"]
            g1 = _glare("Deadlock Bloom Core", (380, 0), exp_src, 1.55, 0.54, bloom_val.outputs[0])
            veil_str = b.m("MULTIPLY", bloom_val.outputs[0], 0.80, loc=(460, -200))
            bloom_src = _glare("Deadlock Atmospheric Veil", (540, 0), g1, 2.05, 0.84, veil_str)
        except Exception:
            bloom_src = exp_src

        tm_src = bloom_src
        try:
            hable = b.node("CompositorNodeGroup", (700, 0), name="Dolly | Hable Filmic",
                           props={"node_tree": _create_hable_filmic_compositor_group()},
                           inputs={"Image": bloom_src, "Exposure": 1.0,
                                   "Enable": tm_en_n.outputs[0] if tm_en_n is not None else 1.0})
            tm_src = hable.outputs["Image"]
        except Exception:
            tm_src = bloom_src

        final_src = tm_src
        try:
            em = b.node("CompositorNodeEllipseMask", (220, -280), inputs={"Position": (0.5, 0.5), "Size": (0.86, 0.86)})
            vb = b.node("CompositorNodeBlur", (400, -280), inputs={"Size": (260.0, 260.0), "Image": em.outputs["Mask"]})
            v_inv = b.m("SUBTRACT", 1.0, vb.outputs["Image"], loc=(540, -280), clamp=True)
            v_str = b.val(0.18, (400, -440), scene_prop=(
                scene, "dolly_vignette_strength", 0.0, 1.0,
                "Deadlock radial edge vignette darkening strength (basepostprocess_deadlock.vpost_c)"))
            v_fac = b.m("MULTIPLY", v_inv, v_str.outputs[0], loc=(660, -280), clamp=True)
            final_src = b.mix("RGBA", v_fac, tm_src, (0.0, 0.0, 0.0, 1.0), loc=(680, 0))
        except Exception:
            final_src = tm_src

        b.link(final_src, out.inputs["Image"])
        return True
    except Exception:
        return False


def _setup_world_and_map_lights(scene, env: dict, map_lights_col, cam_spec: dict | None = None) -> tuple[int, bool]:
    """Build Deadlock's calibrated sky HDRI world shader, indoor probe IBL, Sun, and physical map lights."""
    import bpy
    from mathutils import Vector

    world = scene.world
    if world is None:
        world = bpy.data.worlds.new("DollyWorld")
        scene.world = world
    world.use_nodes = True
    nt = world.node_tree
    nt.nodes.clear()
    b = _NB(nt)

    out = b.node("ShaderNodeOutputWorld", (820, 0))
    bg_ibl = b.node("ShaderNodeBackground", (180, 160), label="Sky Diffuse IBL")
    bg_glossy = b.node("ShaderNodeBackground", (180, 0), label="Sky Glossy Reflection")
    bg_cam = b.node("ShaderNodeBackground", (180, -160), label="Visible Skybox")

    sky_col = env.get("sky_color", [0.38, 0.52, 0.74])
    sky_int = float(env.get("sky_intensity", 0.8) or 0.8)
    skybox_exr = str(env.get("skybox_exr") or "")
    sky_tint = env.get("sky_tint", [1.0, 1.0, 1.0])
    sky_yaw = float(env.get("sky_yaw", 0.0) or 0.0)
    sky_bright_scale = float(env.get("sky_brightness_scale", 1.0) or 1.0)
    sky_exp_bias = float(env.get("sky_exposure_bias", 0.0) or 0.0)
    sun_dir_src = env.get("sun_direction_source", [-0.5, 0.5, 0.707])
    sun_dir_native = Vector(_source_vec_to_native(sun_dir_src)).normalized()

    sky_phys_scale = max(0.15, min(6.0, sky_bright_scale * (2.0 ** max(-6.0, min(6.0, sky_exp_bias)))))
    sky_tint_lin = tuple(max(0.0, min(2.0, float(sky_tint[i]))) for i in range(3)) + (1.0,)

    skybox_loaded = False
    if skybox_exr and Path(skybox_exr).is_file():
        try:
            # Align Source 2 cubemap (+X at u=0, -Y front at u=0.25) to Blender world + env_sky yaw.
            sky_col_sock = _wire_env_tex_chain(b, skybox_exr, -90.0 - sky_yaw, -840, 120).outputs["Color"]
            if any(abs(c - 1.0) > 0.01 for c in sky_tint_lin[:3]):
                sky_col_sock = b.mix("RGBA", 1.0, sky_col_sock, sky_tint_lin, (-120, 120), blend="MULTIPLY")
            for bg, strength in (
                (bg_ibl, max(0.45, min(2.2, sky_phys_scale * 0.72))),
                (bg_glossy, max(1.15, min(4.2, sky_phys_scale * 1.95))),
                (bg_cam, max(1.15, min(4.0, sky_phys_scale * 2.05))),
            ):
                b.link(sky_col_sock, bg.inputs["Color"])
                bg.inputs["Strength"].default_value = strength
            skybox_loaded = True
        except Exception:
            skybox_loaded = False

    active_indoor_probe = None
    cam_samples = (cam_spec or {}).get("samples") or []
    if cam_samples and len(cam_samples) <= 2:
        cx0, cy0, cz0 = [float(v) for v in (cam_samples[0].get("position") or [0.0, 0.0, 0.0])[:3]]
        for pr in (env.get("active_probes") or []):
            exr_p = str(pr.get("exr_path") or "")
            if not exr_p or not Path(exr_p).is_file():
                continue
            ox, oy, oz = [float(v) for v in (pr.get("origin") or [0.0, 0.0, 0.0])[:3]]
            bmin = [float(v) for v in (pr.get("box_mins") or [-256.0, -256.0, -256.0])[:3]]
            bmax = [float(v) for v in (pr.get("box_maxs") or [256.0, 256.0, 256.0])[:3]]
            in_box = (
                (ox + bmin[0]) <= cx0 <= (ox + bmax[0])
                and (oy + bmin[1]) <= cy0 <= (oy + bmax[1])
                and (oz + bmin[2]) <= cz0 <= (oz + bmax[2])
            )
            ilevel = int(pr.get("indoor_level", 0))
            max_span = max(bmax[0] - bmin[0], bmax[1] - bmin[1])
            if in_box and (ilevel >= 1 or (max_span <= 3600.0 and (oz + bmax[2]) <= 900.0)):
                active_indoor_probe = pr
                break

    if active_indoor_probe is not None:
        try:
            in_env = _wire_env_tex_chain(b, str(active_indoor_probe["exr_path"]), -90.0, -840, -220, linear_if_exr=False)
            for bg, strength in ((bg_ibl, 0.42), (bg_glossy, 1.35)):
                b.link(in_env.outputs["Color"], bg.inputs["Color"])
                bg.inputs["Strength"].default_value = strength
        except Exception:
            active_indoor_probe = None

    if not skybox_loaded:
        col4 = (float(sky_col[0]), float(sky_col[1]), float(sky_col[2]), 1.0)
        fallback_strengths = (
            (bg_ibl, max(0.75, min(2.2, sky_int * 1.25))),
            (bg_glossy, max(1.25, min(3.4, sky_int * 1.90))),
            (bg_cam, max(1.40, min(3.8, sky_int * 2.20))),
        )
        try:
            sky = b.node("ShaderNodeTexSky", (-440, 120))
            for attr, val in (
                ("sky_type", "NISHITA"),
                ("sun_elevation", math.asin(max(-0.99, min(0.99, sun_dir_native.z)))),
                ("sun_rotation", math.atan2(sun_dir_native.x, sun_dir_native.y)),
                ("sun_disc", False),
            ):
                if hasattr(sky, attr):
                    setattr(sky, attr, val)
            sky_out = b.mix("RGBA", 0.6, col4, sky.outputs[0], (-120, 40))
            for bg, strength in fallback_strengths:
                b.link(sky_out, bg.inputs["Color"])
                bg.inputs["Strength"].default_value = strength
        except Exception:
            for bg, strength in fallback_strengths:
                bg.inputs["Color"].default_value = col4
                bg.inputs["Strength"].default_value = strength

    lpath = b.node("ShaderNodeLightPath", (180, 360))
    sky_bg_zero = b.node("ShaderNodeBackground", (180, -40), inputs={"Color": (0.0, 0.0, 0.0, 1.0), "Strength": 0.0})
    sky_bounced = b.m("GREATER_THAN", lpath.outputs["Diffuse Depth"], 0.5, loc=(300, 260))
    mix_ibl_direct = b.node("ShaderNodeMixShader", (320, 40), inputs={"Fac": sky_bounced, 1: bg_ibl.outputs["Background"], 2: sky_bg_zero.outputs["Background"]})
    mix_gloss = b.node("ShaderNodeMixShader", (480, 100), inputs={"Fac": lpath.outputs["Is Glossy Ray"], 1: mix_ibl_direct.outputs["Shader"], 2: bg_glossy.outputs["Background"]})
    mix_world = b.node("ShaderNodeMixShader", (620, 40), inputs={"Fac": lpath.outputs["Is Camera Ray"], 1: mix_gloss.outputs["Shader"], 2: bg_cam.outputs["Background"]})
    b.link(mix_world.outputs["Shader"], out.inputs["Surface"])
    if hasattr(world, "cycles_visibility") and hasattr(world.cycles_visibility, "volume_scatter"):
        world.cycles_visibility.volume_scatter = False

    for bg, pname, hi, desc in (
        (bg_ibl, "dolly_sky_strength", 10.0, "Deadlock skybox HDRI ambient IBL lighting strength"),
        (bg_glossy, "dolly_sky_glossy_strength", 12.0, "Deadlock skybox glossy/metallic reflection IBL strength"),
        (bg_cam, "dolly_sky_visible_strength", 10.0, "Deadlock visible skybox backdrop brightness"),
    ):
        _drive_from_scene_prop(bg.inputs["Strength"], "default_value", scene, pname, float(bg.inputs["Strength"].default_value), 0.0, hi, desc)

    sun_data = bpy.data.lights.new("DollyMap | Sun", type="SUN")
    sun_col = env.get("sun_color", [1.0, 0.94, 0.86])
    sun_data.color = (float(sun_col[0]), float(sun_col[1]), float(sun_col[2]))
    raw_sun_bright = float(env.get("sun_brightness", 0.0) or 0.0)
    is_overcast = raw_sun_bright <= 0.05
    if is_overcast:
        sun_default = 0.06 if active_indoor_probe is not None else 0.45
        sun_data.angle = math.radians(45.0)
        if hasattr(sun_data, "use_shadow"):
            sun_data.use_shadow = True
    else:
        sun_default = max(1.8, min(8.0, raw_sun_bright * 2.4))
        sun_data.angle = math.radians(3.0)
        if hasattr(sun_data, "use_shadow"):
            sun_data.use_shadow = True
    sun_data.energy = sun_default
    if hasattr(sun_data, "volume_factor"):
        sun_data.volume_factor = 0.0
    if hasattr(sun_data, "shadow_maximum_resolution"):
        sun_data.shadow_maximum_resolution = 0.04
    _drive_from_scene_prop(
        sun_data,
        "energy",
        scene,
        "dolly_map_sun_energy",
        sun_default,
        0.0,
        20.0,
        "Deadlock light_environment Sun intensity",
    )
    sun_obj = bpy.data.objects.new("DollyMap | Sun", sun_data)
    sun_obj.rotation_mode = "QUATERNION"
    if is_overcast:
        overcast_dir = Vector((0.12, -0.15, 0.98)).normalized()
        sun_obj.rotation_quaternion = (-overcast_dir).to_track_quat("-Z", "Y")
    else:
        sun_obj.rotation_quaternion = (-sun_dir_native).to_track_quat("-Z", "Y")
    sun_obj.location = (0.0, 0.0, 80.0)
    if hasattr(sun_obj, "visible_volume_scatter"):
        sun_obj.visible_volume_scatter = False
    map_lights_col.objects.link(sun_obj)

    built = 1
    dyn_shadow_count = 0
    baked_shadow_count = 0
    for idx, lspec in enumerate(env.get("active_lights") or []):
        cn = str(lspec.get("classname", "light_omni2")).lower()
        raw_dl = lspec.get("directlight")
        if raw_dl is not None and int(raw_dl) == 0:
            continue
        directlight = int(raw_dl) if raw_dl is not None else 1
        is_dynamic = directlight in {2, 3}
        size_m = lspec.get("size_m") or [0.25, 0.25]
        sx = max(0.05, float(size_m[0]) if len(size_m) >= 1 else 0.25)
        sy = max(0.05, float(size_m[1]) if len(size_m) >= 2 else sx)
        is_large_barn = (cn == "light_barn") and (max(sx, sy) >= 4.0)
        is_spot = (cn in {"light_spot", "light_barn"}) and not is_large_barn
        is_rect = (cn in {"light_rect", "light_ortho"}) or is_large_barn
        kind = "AREA" if is_rect else ("SPOT" if is_spot else "POINT")
        lname = f"MapLight | {cn}_{idx}"
        ldata = bpy.data.lights.new(lname, type=kind)
        col = lspec.get("color", [1.0, 0.95, 0.9])
        ldata.color = (float(col[0]), float(col[1]), float(col[2]))

        lumens = float(lspec.get("lumens", 0.0) or 0.0)
        bright = float(lspec.get("brightness", 1.0) or 1.0)
        if is_dynamic:
            watts = (lumens * 0.85) if lumens > 10.0 else (bright * 480.0)
            ldata.energy = max(48.0, min(68000.0, watts))
        else:
            watts = (lumens * 42.0 / 683.0) if lumens > 10.0 else (bright * 85.0)
            ldata.energy = max(32.0, min(850.0, watts))
            if hasattr(ldata, "specular_factor"):
                ldata.specular_factor = 1.40
        if kind == "SPOT":
            ldata.spot_size = math.radians(max(12.0, min(168.0, float(lspec.get("outer_angle", 90.0)))))
            ldata.spot_blend = max(0.05, min(1.0, float(lspec.get("spot_blend", 0.45))))
            if hasattr(ldata, "shadow_soft_size"):
                ldata.shadow_soft_size = max(0.10, min(1.5, sx))
        elif kind == "AREA":
            raw_shape = lspec.get("area_shape", 0)
            if isinstance(raw_shape, int):
                shape = "ELLIPSE" if raw_shape == 1 else "RECTANGLE"
            else:
                shape = str(raw_shape).upper()
            if hasattr(ldata, "shape") and shape in {"SQUARE", "RECTANGLE", "DISK", "ELLIPSE"}:
                ldata.shape = shape
            max_sz = 48.0 if is_large_barn else 12.0
            ldata.size = max(0.15, min(max_sz, sx))
            if hasattr(ldata, "size_y") and shape in {"RECTANGLE", "ELLIPSE"}:
                ldata.size_y = max(0.15, min(max_sz, sy))
            if is_large_barn and hasattr(ldata, "spread"):
                # Keep default 180 deg hemisphere spread so Cycles 5.3 and EEVEE 5.3 integrate
                # identical radiant flux (narrow AREA.spread renormalizes 6x brighter in Cycles only).
                ldata.spread = math.radians(180.0)
        else:
            if hasattr(ldata, "shadow_soft_size"):
                ldata.shadow_soft_size = max(0.12, min(1.5, sx))
        range_u = float(lspec.get("range_u", 0.0) or 0.0)
        if range_u > 32.0 and hasattr(ldata, "use_custom_distance"):
            ldata.use_custom_distance = True
            if is_dynamic:
                ldata.cutoff_distance = max(12.0, min(320.0, range_u * SOURCE_METRES * 1.35))
            else:
                ldata.cutoff_distance = max(4.0, min(80.0, range_u * SOURCE_METRES))
        # Enforce smooth range attenuation and direct-only diffuse (Diffuse Depth < 1) for Cycles/EEVEE parity.
        try:
            ldata.use_nodes = True
            lnt = ldata.node_tree
            lnt.nodes.clear()
            lb = _NB(lnt)
            l_out = lb.node("ShaderNodeOutputLight", (360, 0))
            l_lp = lb.node("ShaderNodeLightPath", (-360, 120))
            l_str = lb.m("LESS_THAN", l_lp.outputs["Diffuse Depth"], 0.5, loc=(-120, 140))
            if getattr(ldata, "use_custom_distance", False) and float(getattr(ldata, "cutoff_distance", 0.0)) > 0.5:
                cd_val = float(ldata.cutoff_distance)
                l_mr = lb.map_range(l_lp.outputs["Ray Length"], cd_val * 0.65, cd_val, 1.0, 0.0, (-120, -60), interp="SMOOTHSTEP")
                l_str = lb.m("MULTIPLY", l_str, l_mr, loc=(20, 40))
            l_em = lb.node("ShaderNodeEmission", (160, 0), inputs={"Color": (1.0, 1.0, 1.0, 1.0), "Strength": l_str})
            lb.link(l_em.outputs["Emission"], l_out.inputs["Surface"])
        except Exception:
            pass
        if hasattr(ldata, "volume_factor"):
            ldata.volume_factor = 0.0
        if hasattr(ldata, "shadow_maximum_resolution"):
            ldata.shadow_maximum_resolution = 0.16 if is_large_barn else 0.08
        if hasattr(ldata, "use_shadow"):
            wants_sh = bool(lspec.get("cast_shadows", True))
            if wants_sh and is_dynamic and dyn_shadow_count < 4:
                ldata.use_shadow = True
                dyn_shadow_count += 1
            elif wants_sh and (not is_dynamic) and baked_shadow_count < 2:
                ldata.use_shadow = True
                baked_shadow_count += 1
            else:
                ldata.use_shadow = False

        lobj = bpy.data.objects.new(lname, ldata)
        if hasattr(lobj, "visible_volume_scatter"):
            lobj.visible_volume_scatter = False
        ang = lspec.get("angles", [0.0, 0.0, 0.0])
        lobj.matrix_world = _camera_matrix_native(
            lspec.get("origin", [0.0, 0.0, 0.0]),
            float(ang[0]),
            float(ang[1]),
            float(ang[2]),
        )
        map_lights_col.objects.link(lobj)
        built += 1

    for pidx, pr in enumerate(env.get("active_probes") or []):
        exr_p = str(pr.get("exr_path") or "")
        if not exr_p or not Path(exr_p).is_file():
            continue
        try:
            aidx = int(pr.get("array_index", pidx))
            ilevel = int(pr.get("indoor_level", 0))
            pw = bpy.data.worlds.new(f"DollyProbe | Cubemap_{aidx}_L{ilevel}")
            pw.use_fake_user = True
            pw.use_nodes = True
            pnt = pw.node_tree
            pnt.nodes.clear()
            pb = _NB(pnt)
            p_out = pb.node("ShaderNodeOutputWorld", (420, 0))
            p_env = _wire_env_tex_chain(pb, exr_p, -90.0, -520, 0, linear_if_exr=False)
            p_bg = pb.node("ShaderNodeBackground", (180, 0), inputs={"Color": p_env.outputs["Color"], "Strength": 1.15})
            pb.link(p_bg.outputs["Background"], p_out.inputs["Surface"])

            if pidx < 3 and hasattr(bpy.data, "lightprobes"):
                origin = pr.get("origin") or [0.0, 0.0, 0.0]
                bmin = pr.get("box_mins") or [-256.0, -256.0, -256.0]
                bmax = pr.get("box_maxs") or [256.0, 256.0, 256.0]
                span_m = max(
                    float(bmax[0]) - float(bmin[0]),
                    float(bmax[1]) - float(bmin[1]),
                    float(bmax[2]) - float(bmin[2]),
                ) * SOURCE_METRES
                if 2.0 <= span_m <= 90.0:
                    try:
                        lp_data = bpy.data.lightprobes.new(f"DollyProbe | Sphere_{aidx}", "SPHERE")
                        if hasattr(lp_data, "influence_distance"):
                            lp_data.influence_distance = max(3.0, min(45.0, span_m * 0.55))
                        if hasattr(lp_data, "falloff"):
                            lp_data.falloff = 0.25
                        lp_obj = bpy.data.objects.new(f"DollyProbe | Sphere_{aidx}", lp_data)
                        lp_obj.location = Vector(_source_pos_to_native_m(origin))
                        map_lights_col.objects.link(lp_obj)
                    except Exception:
                        pass
        except Exception:
            continue

    return built, (active_indoor_probe is not None)


def _create_atmosphere_controls_group(scene):
    group, exists = _new_node_group(
        "Dolly | Atmosphere Controls",
        outputs=(("Volumetric Fog Density", "NodeSocketFloat"), ("Light Glow Strength", "NodeSocketFloat")),
    )
    if exists:
        return group
    b = _NB(group)
    out = b.node("NodeGroupOutput", (280, 0))
    for sname, prop, y, desc in (
        ("Volumetric Fog Density", "dolly_volumetric_fog_density", 80,
         "Global multiplier for Source 2 env_volumetric_fog_volume density (0 = off)"),
        ("Light Glow Strength", "dolly_light_glow_strength", -80,
         "Global multiplier for Source 2 street_light_glow_01/02 atmospheric sprites (0 = off)"),
    ):
        v = b.val(1.0, (-80, y), label=sname, scene_prop=(scene, prop, 0.0, 4.0, desc))
        b.link(v.outputs[0], out.inputs[sname])
    return group


def _create_volumetric_fog_volume_group(atmo_ctrl):
    group, exists = _new_node_group(
        "Dolly | Volumetric Fog Volume",
        inputs=(("Base Density", "NodeSocketFloat", 0.012), ("Tint Color", "NodeSocketColor", (1.0, 1.0, 1.0, 1.0)),
                ("Is Ellipsoid", "NodeSocketFloat", 0.0), ("Anisotropy", "NodeSocketFloat", 0.25)),
        outputs=(("Volume", "NodeSocketShader"),),
    )
    if exists:
        return group
    b = _NB(group)
    inp, out = b.node("NodeGroupInput", (-920, 0)), b.node("NodeGroupOutput", (640, 0))
    ctrl = b.group(atmo_ctrl, (-680, -280))
    tc = b.node("ShaderNodeTexCoord", (-920, 260))
    sep = b.node("ShaderNodeSeparateXYZ", (-520, 320), inputs={0: b.v("ABSOLUTE", tc.outputs["Object"], loc=(-700, 320))})
    box_d = b.m("MAXIMUM", b.m("MAXIMUM", sep.outputs["X"], sep.outputs["Y"], loc=(-340, 360)),
                sep.outputs["Z"], loc=(-180, 320))
    ell_d = b.v("LENGTH", tc.outputs["Object"], loc=(-520, 140))
    fade = b.map_range(b.mix("FLOAT", inp.outputs["Is Ellipsoid"], box_d, ell_d, loc=(0, 240)),
                       0.15, 1.0, 1.0, 0.0, loc=(160, 240), interp="SMOOTHSTEP")
    d_final = b.m("MULTIPLY", b.m("MULTIPLY", inp.outputs["Base Density"],
                                  ctrl.outputs["Volumetric Fog Density"], loc=(0, -80)), fade, loc=(200, 40))
    pv = b.node("ShaderNodeVolumePrincipled", (380, 0), inputs={
        "Color": inp.outputs["Tint Color"], "Density": d_final,
        "Anisotropy": inp.outputs["Anisotropy"], "Emission Strength": 0.0,
    })
    b.link(pv.outputs["Volume"], out.inputs["Volume"])
    return group


def _create_light_glow_sprite_group(atmo_ctrl):
    group, exists = _new_node_group(
        "Dolly | Light Glow Sprite",
        inputs=(("Glow Color", "NodeSocketColor", (0.4, 0.7, 1.0, 1.0)),
                ("Strength", "NodeSocketFloat", 0.75), ("Is Beam", "NodeSocketFloat", 0.0)),
        outputs=(("Shader", "NodeSocketShader"),),
    )
    if exists:
        return group
    b = _NB(group)
    inp, out = b.node("NodeGroupInput", (-1080, 0)), b.node("NodeGroupOutput", (820, 0))
    ctrl = b.group(atmo_ctrl, (-860, -340))
    sep = b.node("ShaderNodeSeparateXYZ", (-880, 260), inputs={0: b.node("ShaderNodeTexCoord", (-1080, 260)).outputs["UV"]})
    ux = b.m("MULTIPLY_ADD", sep.outputs["X"], 2.0, -1.0, loc=(-680, 360))
    uy = b.m("MULTIPLY_ADD", sep.outputs["Y"], 2.0, -1.0, loc=(-680, 200))
    ux2, uy2 = b.m("MULTIPLY", ux, ux, loc=(-500, 360)), b.m("MULTIPLY", uy, uy, loc=(-500, 200))
    q2 = b.m("ADD", ux2, uy2, loc=(-320, 260))
    rad_exp = b.m("EXPONENT", b.m("MULTIPLY", q2, -5.2, loc=(-140, 320)), loc=(20, 320))
    dy_s = b.m("MULTIPLY", b.m("SUBTRACT", sep.outputs["Y"], 0.80, loc=(-680, -20)), 1.65, loc=(-500, -20))
    b_r2 = b.m("ADD", ux2, b.m("MULTIPLY", dy_s, dy_s, loc=(-340, -20)), loc=(-180, -20))
    b_core = b.m("EXPONENT", b.m("MULTIPLY", b_r2, -3.8, loc=(-20, -20)), loc=(120, -20))
    v_fade = b.map_range(sep.outputs["Y"], 0.0, 0.82, 0.0, 1.0, loc=(-340, -220), interp="SMOOTHSTEP")
    x_exp = b.m("EXPONENT", b.m("MULTIPLY", ux2, -5.0, loc=(-340, -400)), loc=(-180, -400))
    cone_s = b.m("MULTIPLY", b.m("MULTIPLY", v_fade, x_exp, loc=(-20, -260)), 0.36, loc=(120, -260))
    shape_mix = b.mix("FLOAT", inp.outputs["Is Beam"], rad_exp, b.m("ADD", b_core, cone_s, loc=(260, -120)), loc=(340, 120))
    qmask = b.map_range(q2, 0.45, 1.0, 1.0, 0.0, loc=(160, 240), interp="SMOOTHSTEP")
    em_str = b.m("MULTIPLY", b.m("MULTIPLY", shape_mix, qmask, loc=(480, 160)),
                 b.m("MULTIPLY", inp.outputs["Strength"], ctrl.outputs["Light Glow Strength"], loc=(340, -280)), loc=(560, 0))
    tr = b.node("ShaderNodeBsdfTransparent", (480, 320))
    em = b.node("ShaderNodeEmission", (560, -180), inputs={"Color": inp.outputs["Glow Color"], "Strength": em_str})
    add = b.node("ShaderNodeAddShader", (680, 40), inputs={0: tr.outputs["BSDF"], 1: em.outputs["Emission"]})
    b.link(add.outputs["Shader"], out.inputs["Shader"])
    return group


def _setup_volumetric_atmosphere(scene, env: dict, cam_obj, map_col) -> dict:
    import bmesh
    import bpy
    from mathutils import Euler, Vector

    fvs = env.get("active_fog_volumes") or []
    vls = env.get("active_volumetric_lights") or []
    glows = env.get("active_glow_sprites") or []
    if not fvs and not vls and not glows:
        return {"vol_fog_volumes": 0, "vol_lights": 0, "light_glow_sprites": 0}

    atmo_ctrl = _create_atmosphere_controls_group(scene)
    fog_grp = _create_volumetric_fog_volume_group(atmo_ctrl)
    glow_grp = _create_light_glow_sprite_group(atmo_ctrl)

    cam_pts: list[Vector] = []
    if cam_obj is not None:
        f_start, f_end = int(scene.frame_start), int(scene.frame_end)
        frames = [f_start] if f_end <= f_start else sorted({f_start, (f_start + f_end) // 2, f_end})
        for fr in frames:
            scene.frame_set(fr)
            cam_pts.append(cam_obj.matrix_world.translation.copy())
        scene.frame_set(f_start)
    bpy.context.view_layer.update()
    dg = bpy.context.evaluated_depsgraph_get() if cam_pts else None

    def _point_visible(target: Vector, margin_m: float = 1.5) -> bool:
        if not cam_pts or dg is None:
            return True
        for cp in cam_pts:
            vec = target - cp
            dist = vec.length
            if dist <= max(margin_m, 2.0):
                return True
            ok, loc, _nrm, _fi, _ho, _mat = scene.ray_cast(dg, cp, vec / dist, distance=max(0.1, dist - margin_m))
            if not ok:
                return True
        return False

    fog_col = _ensure_collection(scene, "DollyVolumetricFog") if (fvs or vls) else None
    glow_col = _ensure_collection(scene, "DollyLightGlows") if glows else None

    fv_built = 0
    for idx, fv in enumerate(fvs):
        org = fv.get("origin") or [0.0, 0.0, 0.0]
        ang = fv.get("angles") or [0.0, 0.0, 0.0]
        bmin = fv.get("box_mins") or [-256.0, -256.0, -256.0]
        bmax = fv.get("box_maxs") or [256.0, 256.0, 256.0]
        yaw_r = math.radians(float(ang[1]))
        off_x = 0.5 * (float(bmin[0]) + float(bmax[0]))
        off_y = 0.5 * (float(bmin[1]) + float(bmax[1]))
        off_z = 0.5 * (float(bmin[2]) + float(bmax[2]))
        cy, sy = math.cos(yaw_r), math.sin(yaw_r)
        c_src = (
            float(org[0]) + off_x * cy - off_y * sy,
            float(org[1]) + off_x * sy + off_y * cy,
            float(org[2]) + off_z,
        )
        c_nat = Vector(_source_pos_to_native_m(c_src))
        half_nat = Vector((
            max(0.5, 0.5 * abs(float(bmax[1]) - float(bmin[1])) * SOURCE_METRES),
            max(0.5, 0.5 * abs(float(bmax[0]) - float(bmin[0])) * SOURCE_METRES),
            max(0.5, 0.5 * abs(float(bmax[2]) - float(bmin[2])) * SOURCE_METRES),
        ))
        probes_v = (
            c_nat,
            c_nat + Vector((half_nat.x * 0.65, 0.0, 0.0)),
            c_nat - Vector((half_nat.x * 0.65, 0.0, 0.0)),
            c_nat + Vector((0.0, half_nat.y * 0.65, 0.0)),
            c_nat - Vector((0.0, half_nat.y * 0.65, 0.0)),
            c_nat + Vector((0.0, 0.0, half_nat.z * 0.65)),
        )
        cam_inside = any(
            abs(cp.x - c_nat.x) <= half_nat.x + 1.0
            and abs(cp.y - c_nat.y) <= half_nat.y + 1.0
            and abs(cp.z - c_nat.z) <= half_nat.z + 1.0
            for cp in cam_pts
        )
        if not cam_inside and not any(_point_visible(pt, margin_m=2.0) for pt in probes_v):
            continue

        bm = bmesh.new()
        bmesh.ops.create_cube(bm, size=2.0)
        me = bpy.data.meshes.new(f"DollyFogVol | {idx}")
        bm.to_mesh(me)
        bm.free()
        obj = bpy.data.objects.new(f"DollyFogVol | {fv.get('name') or idx}", me)
        obj.location = c_nat
        obj.rotation_euler = Euler((0.0, 0.0, yaw_r), "XYZ")
        obj.scale = (half_nat.x, half_nat.y, half_nat.z)
        obj.display_type = "WIRE"
        obj.visible_shadow = False
        obj.visible_diffuse = False
        obj.visible_glossy = False
        obj.visible_transmission = False
        obj.visible_camera = True
        if hasattr(obj, "visible_volume_scatter"):
            obj.visible_volume_scatter = True

        fstr = max(0.001, float(fv.get("fog_strength", 0.1) or 0.1))
        max_half_m = max(half_nat.x, half_nat.y, half_nat.z)
        span_scale = min(1.0, 16.0 / max(16.0, max_half_m))
        dens = max(0.0055, min(0.028, 0.022 * (fstr ** 0.50))) * (span_scale ** 0.80)
        tint = fv.get("tint_color") or [1.0, 1.0, 1.0]
        tint4 = (float(tint[0]), float(tint[1]), float(tint[2]), 1.0) if fv.get("override_tint") else (1.0, 1.0, 1.0, 1.0)
        mat = bpy.data.materials.new(f"DollyFogVol | Mat_{idx}")
        mat.use_nodes = True
        nt = mat.node_tree
        nt.nodes.clear()
        m_out = nt.nodes.new("ShaderNodeOutputMaterial")
        m_out.location = (280, 0)
        grp_n = nt.nodes.new("ShaderNodeGroup")
        grp_n.node_tree = fog_grp
        grp_n.location = (0, 0)
        grp_n.inputs["Base Density"].default_value = dens
        grp_n.inputs["Tint Color"].default_value = tint4
        grp_n.inputs["Is Ellipsoid"].default_value = 1.0 if int(fv.get("shape", 0) or 0) == 1 else 0.0
        grp_n.inputs["Anisotropy"].default_value = 0.25
        nt.links.new(grp_n.outputs["Volume"], m_out.inputs["Volume"])
        obj.data.materials.append(mat)
        fog_col.objects.link(obj)
        fv_built += 1

    vl_built = 0
    if fv_built > 0 and fog_col is not None:
        for idx, vl in enumerate(vls):
            cn = str(vl.get("classname", "light_omni2")).lower()
            kind = "SPOT" if cn in {"light_barn", "light_spot"} else "POINT"
            ld = bpy.data.lights.new(f"VolLight | {cn}_{idx}", type=kind)
            col = vl.get("color") or [1.0, 0.95, 0.9]
            ld.color = (float(col[0]), float(col[1]), float(col[2]))
            lum = max(10.0, float(vl.get("lumens", 0.0) or 0.0))
            fstr = float(vl.get("fog_strength", 0.0) or 0.0)
            f_mult = max(0.12, min(14.0, 2.0 ** max(-3.1, min(3.8, fstr))))
            ld.energy = max(12.0, min(28000.0, lum * 0.68 * f_mult))
            if hasattr(ld, "diffuse_factor"):
                ld.diffuse_factor = 0.0
            if hasattr(ld, "specular_factor"):
                ld.specular_factor = 0.0
            if hasattr(ld, "transmission_factor"):
                ld.transmission_factor = 0.0
            if hasattr(ld, "volume_factor"):
                ld.volume_factor = 1.0
            if hasattr(ld, "shadow_soft_size"):
                ld.shadow_soft_size = 0.65
            if hasattr(ld, "use_shadow"):
                ld.use_shadow = False
            if kind == "SPOT":
                ld.spot_size = math.radians(max(45.0, min(150.0, float(vl.get("outer_angle", 105.0) or 105.0))))
                ld.spot_blend = 0.70
            rng_m = max(4.0, float(vl.get("range_u", 512.0) or 512.0) * SOURCE_METRES)
            if hasattr(ld, "use_custom_distance"):
                ld.use_custom_distance = True
                ld.cutoff_distance = min(55.0, rng_m * 1.25)
            lo = bpy.data.objects.new(f"VolLight | {cn}_{idx}", ld)
            lo.visible_camera = False
            lo.visible_diffuse = False
            lo.visible_glossy = False
            lo.visible_transmission = False
            if hasattr(lo, "visible_volume_scatter"):
                lo.visible_volume_scatter = True
            ang = vl.get("angles") or [0.0, 0.0, 0.0]
            lo.matrix_world = _camera_matrix_native(
                vl.get("origin") or [0.0, 0.0, 0.0],
                float(ang[0]),
                float(ang[1]),
                float(ang[2]),
            )
            fog_col.objects.link(lo)
            vl_built += 1

    glow_built = 0
    if glow_col is not None and cam_obj is not None:
        for idx, gs in enumerate(glows):
            org = gs.get("origin") or [0.0, 0.0, 0.0]
            p_nat = Vector(_source_pos_to_native_m(org))
            is_beam = bool(gs.get("is_beam", False))
            if not _point_visible(p_nat, margin_m=1.5) and not (
                is_beam and _point_visible(p_nat + Vector((0.0, 0.0, -2.0)), margin_m=1.5)
            ):
                continue

            bm = bmesh.new()
            bmesh.ops.create_grid(bm, x_segments=1, y_segments=1, size=1.0)
            uv_l = bm.loops.layers.uv.new("UVMap")
            for face in bm.faces:
                for loop in face.loops:
                    loop[uv_l].uv = ((loop.vert.co.x + 1.0) * 0.5, (loop.vert.co.y + 1.0) * 0.5)
            me = bpy.data.meshes.new(f"DollyGlow | {idx}")
            bm.to_mesh(me)
            bm.free()
            go = bpy.data.objects.new(f"DollyGlow | {gs.get('effect') or idx}", me)
            go.location = p_nat + (Vector((0.0, 0.0, -4.2)) if is_beam else Vector((0.0, 0.0, 0.0)))
            go.scale = (2.3, 4.8, 1.0) if is_beam else (2.8, 2.8, 1.0)
            go.visible_camera = True
            go.visible_shadow = False
            go.visible_diffuse = False
            go.visible_glossy = False
            go.visible_transmission = False
            if hasattr(go, "visible_volume_scatter"):
                go.visible_volume_scatter = False
            tr = go.constraints.new("TRACK_TO")
            tr.target = cam_obj
            tr.track_axis = "TRACK_Z"
            tr.up_axis = "UP_Y"

            raw_t = gs.get("tint_color") or [0.6, 0.7, 0.9]
            mx = max(max(float(c) for c in raw_t[:3]), 0.05)
            col_lin = tuple(_srgb_to_linear(min(1.0, float(c) / mx * 0.96 + 0.02)) for c in raw_t[:3])
            mat = bpy.data.materials.new(f"DollyGlow | Mat_{idx}")
            mat.use_nodes = True
            if hasattr(mat, "surface_render_method"):
                try:
                    mat.surface_render_method = "BLENDED"
                except Exception:
                    pass
            if hasattr(mat, "use_transparency_overlap"):
                try:
                    mat.use_transparency_overlap = False
                except Exception:
                    pass
            nt = mat.node_tree
            nt.nodes.clear()
            m_out = nt.nodes.new("ShaderNodeOutputMaterial")
            m_out.location = (280, 0)
            grp_n = nt.nodes.new("ShaderNodeGroup")
            grp_n.node_tree = glow_grp
            grp_n.location = (0, 0)
            grp_n.inputs["Glow Color"].default_value = (col_lin[0], col_lin[1], col_lin[2], 1.0)
            grp_n.inputs["Strength"].default_value = 0.30 if is_beam else 0.36
            grp_n.inputs["Is Beam"].default_value = 1.0 if is_beam else 0.0
            nt.links.new(grp_n.outputs["Shader"], m_out.inputs["Surface"])
            go.data.materials.append(mat)
            glow_col.objects.link(go)
            glow_built += 1

    return {
        "vol_fog_volumes": fv_built,
        "vol_lights": vl_built,
        "light_glow_sprites": glow_built,
    }


def _srgb_to_linear(c: float) -> float:
    c = max(0.0, min(1.0, float(c)))
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def _build_vtex_png_index(world_dir: Path | None, map_texture_max_size: int = 0) -> dict[str, Path]:
    if world_dir is None or not world_dir.is_dir():
        return {}
    index: dict[str, Path] = {}
    for p in world_dir.rglob("*.png"):
        try:
            rel_parts = p.relative_to(world_dir).parts
        except ValueError:
            rel_parts = p.parts
        if (
            not any(part.startswith("_texcache_") for part in rel_parts)
            and not any(part.casefold() == "lightmaps" for part in rel_parts)
        ):
            index.setdefault(p.stem.casefold(), p)
    if map_texture_max_size > 0:
        cache_dir = world_dir / f"_texcache_{map_texture_max_size}"
        if cache_dir.is_dir():
            for p in cache_dir.rglob("*.png"):
                index[p.stem.casefold()] = p
    return index


def _find_vtex_png(
    world_dir: Path | None,
    vtex_path: str,
    map_texture_max_size: int = 0,
    vtex_index: dict[str, Path] | None = None,
) -> Path | None:
    if not vtex_path or "default_" in vtex_path.casefold():
        return None
    stem = Path(vtex_path).stem.casefold()
    if vtex_index is not None:
        return vtex_index.get(stem)
    if world_dir is None:
        return None
    fname = Path(vtex_path).stem + ".png"
    if map_texture_max_size > 0:
        cached = world_dir / f"_texcache_{map_texture_max_size}" / fname
        if cached.is_file():
            return cached
    cand = world_dir / fname
    return cand if cand.is_file() else None


def _create_vrf_npr_step_group():
    """MIT ValveResourceFormat ``NprStep(x, sharpness)`` from ``common/lighting_npr.slang``."""
    group, exists = _new_node_group(
        "Dolly | VRF NprStep",
        inputs=(
            ("X", "NodeSocketFloat", 0.5),
            ("Sharpness", "NodeSocketFloat", VRF_NPR_DIFFUSE_STEP_SHARPNESS, 0.0, 0.99),
        ),
        outputs=(("Result", "NodeSocketFloat"),),
    )
    if exists:
        return group
    b = _NB(group)
    inp, out = b.node("NodeGroupInput", (-1120, 0)), b.node("NodeGroupOutput", (980, 0))
    x_in = inp.outputs["X"]
    sharp_c = b.m("MINIMUM", 0.99, b.m("MAXIMUM", 0.0, inp.outputs["Sharpness"], loc=(-900, -200)), loc=(-720, -200))
    whole = b.m("FLOOR", x_in, loc=(-900, 180))
    frac = b.m("SUBTRACT", x_in, whole, loc=(-720, 120))
    exp = b.m("DIVIDE", 1.0, b.m("MAXIMUM", 0.01, b.m("SUBTRACT", 1.0, sharp_c, loc=(-540, -200)), loc=(-360, -200)), loc=(-180, -200))
    upper = b.m("GREATER_THAN", frac, 0.5, loc=(-540, 220))
    inv_frac = b.m("SUBTRACT", 1.0, frac, loc=(-540, 40))
    dist = b.mix("FLOAT", upper, frac, inv_frac, loc=(-320, 100))
    p_half = b.m("POWER", 0.5, b.m("SUBTRACT", 1.0, exp, loc=(0, -200)), loc=(180, -200))
    p_dist = b.m("POWER", b.m("MAXIMUM", 0.0, dist, loc=(-120, 100)), exp, loc=(180, 100))
    bent = b.m("MULTIPLY", p_half, p_dist, loc=(380, 0))
    inv_bent = b.m("SUBTRACT", 1.0, bent, loc=(560, -100))
    frac_out = b.mix("FLOAT", upper, bent, inv_bent, loc=(680, 40))
    b.link(b.m("ADD", whole, frac_out, loc=(840, 80)), out.inputs["Result"])
    return group


def _create_vrf_specular_color_group():
    """MIT ValveResourceFormat ``GetSpecularColorCitadel`` from ``common/citadel.slang``."""
    group, exists = _new_node_group(
        "Dolly | VRF Citadel Specular",
        inputs=(
            ("Albedo", "NodeSocketColor", (0.5, 0.5, 0.5, 1.0)),
            ("Metalness", "NodeSocketFloat", 0.0, 0.0, 1.0),
        ),
        outputs=(("Specular Color", "NodeSocketColor"),),
    )
    if exists:
        return group
    b = _NB(group)
    inp, out = b.node("NodeGroupInput", (-880, 0)), b.node("NodeGroupOutput", (620, 0))
    sep = b.node("ShaderNodeSeparateColor", (-640, -160), inputs={"Color": inp.outputs["Albedo"]})
    max_rg = b.m("MAXIMUM", sep.outputs["Red"], sep.outputs["Green"], loc=(-440, -140))
    max_rgb = b.m("MAXIMUM", max_rg, sep.outputs["Blue"], loc=(-260, -140))
    dark_gate = b.m("MULTIPLY", max_rgb, 25.0, loc=(-60, -140), clamp=True)
    f0_mix = b.mix("RGBA", inp.outputs["Metalness"], (0.04, 0.04, 0.04, 1.0), inp.outputs["Albedo"], loc=(-60, 120))
    b.link(b.v("SCALE", f0_mix, dark_gate, loc=(320, 0)), out.inputs["Specular Color"])
    return group


def _create_vrf_glass_transmission_group():
    """MIT ValveResourceFormat ``AddGlassTransmission`` Beer-Lambert from ``citadel/pbr.frag.slang``."""
    group, exists = _new_node_group(
        "Dolly | VRF Glass Beer-Lambert",
        inputs=(
            ("Albedo", "NodeSocketColor", (0.85, 0.92, 0.95, 1.0)),
            ("Normal", "NodeSocketVector", (0.0, 0.0, 0.0)),
        ),
        outputs=(("Transmission Color", "NodeSocketColor"),),
    )
    if exists:
        return group
    b = _NB(group)
    inp, out = b.node("NodeGroupInput", (-1020, 0)), b.node("NodeGroupOutput", (860, 0))
    geom = b.node("ShaderNodeNewGeometry", (-820, 260))
    n_unit = _select_normal_or_geom(b, inp.outputs["Normal"], geom, x=-820, y=140, normalize=True)
    nov = b.m("MAXIMUM", 0.01, b.v("DOT_PRODUCT", geom.outputs["Incoming"], n_unit, loc=(-120, 180)), loc=(60, 180))
    inv_nov = b.m("DIVIDE", 1.0, nov, loc=(240, 180))
    sep = b.node("ShaderNodeSeparateColor", (-120, -140), inputs={"Color": inp.outputs["Albedo"]})
    ch_outs = {}
    for ci, cname in enumerate(("Red", "Green", "Blue")):
        y = -40 - ci * 140
        clamped = b.m("MAXIMUM", 0.01, sep.outputs[cname], loc=(100, y))
        ch_outs[cname] = b.m("MINIMUM", 1.0, b.m("POWER", clamped, inv_nov, loc=(340, y)), loc=(520, y))
    comb = b.node("ShaderNodeCombineColor", (680, -120), inputs=ch_outs)
    b.link(comb.outputs["Color"], out.inputs["Transmission Color"])
    return group


def _create_vrf_self_illum_fresnel_group():
    """MIT ValveResourceFormat ``ApplySelfIllumFresnel`` (exponent 5.0) from ``citadel/pbr.frag.slang``."""
    group, exists = _new_node_group(
        "Dolly | VRF SelfIllum Fresnel",
        inputs=(
            ("Normal", "NodeSocketVector", (0.0, 0.0, 0.0)),
            ("Fresnel Tint", "NodeSocketColor", (1.0, 1.0, 1.0, 1.0)),
            ("Exponent", "NodeSocketFloat", VRF_SELF_ILLUM_FRESNEL_EXPONENT, 0.05, 32.0),
            ("Range Min", "NodeSocketFloat", 0.0, 0.0, 1.0),
            ("Range Max", "NodeSocketFloat", 1.0, 0.0, 1.0),
        ),
        outputs=(("Fresnel Mask", "NodeSocketColor"),),
    )
    if exists:
        return group
    b = _NB(group)
    inp, out = b.node("NodeGroupInput", (-1040, 0)), b.node("NodeGroupOutput", (920, 0))
    geom = b.node("ShaderNodeNewGeometry", (-820, 260))
    n_unit = _select_normal_or_geom(b, inp.outputs["Normal"], geom, x=-820, y=140, normalize=True)
    ndotv = b.m("MAXIMUM", 0.0, b.v("DOT_PRODUCT", geom.outputs["Incoming"], n_unit, loc=(-140, 160)), loc=(40, 160))
    fresnel = b.m("POWER", ndotv, b.m("MAXIMUM", 0.01, inp.outputs["Exponent"], loc=(40, -20)), loc=(220, 100))
    span = b.m("SUBTRACT", inp.outputs["Range Max"], inp.outputs["Range Min"], loc=(40, -200))
    has_span = b.m("GREATER_THAN", b.m("ABSOLUTE", span, loc=(220, -200)), 1e-6, loc=(380, -200))
    safe_span = b.mix("FLOAT", has_span, 1.0, span, loc=(380, -340))
    smooth_b = b.m("DIVIDE", b.m("SUBTRACT", fresnel, inp.outputs["Range Min"], loc=(380, 40)), safe_span, loc=(540, 40), clamp=True)
    step_b = b.m("GREATER_THAN", fresnel, inp.outputs["Range Min"], loc=(540, -120))
    blend = b.mix("FLOAT", has_span, step_b, smooth_b, loc=(680, -20))
    mask = b.mix("RGBA", blend, inp.outputs["Fresnel Tint"], (1.0, 1.0, 1.0, 1.0), loc=(780, 100))
    b.link(mask, out.inputs["Fresnel Mask"])
    return group


def _upgrade_source2_materials(
    objects,
    *,
    pack_images: bool = False,
    world_dir: Path | None = None,
    map_texture_max_size: int = 0,
) -> dict:
    import bpy

    visited = set()
    decal_mats = set()
    vtex_index = _build_vtex_png_index(world_dir, map_texture_max_size)
    stats = {"blend_wired": 0, "parallax_wired": 0, "overlay_wired": 0, "tint_wired": 0}

    mat_blend_attr: dict[int, str] = {}
    for obj in objects:
        if obj.type != "MESH" or not obj.data:
            continue
        col_attrs = getattr(obj.data, "color_attributes", None)
        if not col_attrs:
            continue
        b_idx = obj.data.get("dolly_blend_weights_col") if hasattr(obj.data, "get") else None
        if b_idx is None:
            b_idx = 1 if len(col_attrs) >= 2 else None
        if b_idx is not None and 0 < int(b_idx) < len(col_attrs):
            attr_name = col_attrs[int(b_idx)].name
            for slot in obj.material_slots:
                if slot.material is not None:
                    mat_blend_attr.setdefault(slot.material.as_pointer(), attr_name)

    packed_alpha_cache: dict[int, bool] = {}
    for obj in objects:
        if obj.type != "MESH" or not obj.data:
            continue
        for slot in obj.material_slots:
            mat = slot.material
            if mat is None or mat.as_pointer() in visited:
                continue
            visited.add(mat.as_pointer())
            if not mat.use_nodes or not mat.node_tree:
                continue
            nt = mat.node_tree
            b = _NB(nt)
            vd = _read_vmat_dict(mat)
            shader_name = str(vd.get("ShaderName", "")).casefold()
            int_params = vd["IntParams"] if isinstance(vd.get("IntParams"), dict) else {}
            float_params = vd["FloatParams"] if isinstance(vd.get("FloatParams"), dict) else {}
            vec_params = vd["VectorParams"] if isinstance(vd.get("VectorParams"), dict) else {}
            tex_params = vd["TextureParams"] if isinstance(vd.get("TextureParams"), dict) else {}

            mat_low = mat.name.casefold()
            is_blend = "environment_blend" in shader_name
            is_parallax = "parallax" in shader_name
            is_simple = "environment_simple" in shader_name
            is_overlay = ("overlay" in shader_name) or ("decal" in shader_name) or ("_overlay" in mat_low)
            is_translucent = bool(int_params.get("F_TRANSLUCENT"))
            has_vmat = bool(shader_name or int_params or float_params or vec_params or tex_params)
            is_glass = (
                is_translucent or bool(int_params.get("F_GLASS"))
                if has_vmat
                else ("glass" in mat_low)
            )
            is_opaque_glass = ("glass" in mat_low) and not is_glass and not is_parallax
            is_emissive_lamp_glass = is_opaque_glass and bool(int_params.get("F_SELF_ILLUM"))
            is_alpha_cut = bool(int_params.get("F_ALPHA_TEST")) or any(
                tok in mat_low for tok in ("foliage", "leaf", "leaves", "vine", "ivy", "fence", "chainlink", "grate")
            )

            bsdf = next((n for n in nt.nodes if n.type == "BSDF_PRINCIPLED"), None)
            base_tex = None
            base_socket = None
            if bsdf is not None:
                bc = bsdf.inputs.get("Base Color")
                if bc is not None and bc.is_linked:
                    base_socket = bc.links[0].from_socket
                    src_node = bc.links[0].from_node
                    if src_node.type == "TEX_IMAGE":
                        base_tex = src_node

            color_tex_ptrs: set[int] = set()
            if bsdf is not None:
                for col_sock_name in ("Base Color", "Emission Color"):
                    cs_in = bsdf.inputs.get(col_sock_name)
                    if cs_in is not None and cs_in.is_linked:
                        stk = [cs_in.links[0].from_node]
                        seen_c: set[int] = set()
                        while stk:
                            cur = stk.pop()
                            if cur.as_pointer() in seen_c:
                                continue
                            seen_c.add(cur.as_pointer())
                            if cur.type == "TEX_IMAGE":
                                color_tex_ptrs.add(cur.as_pointer())
                            elif cur.type in {"MIX", "MIX_RGB", "HUE_SAT", "BRIGHTCONTRAST", "GAMMA"}:
                                for cin in cur.inputs:
                                    if cin.type == "RGBA" and cin.is_linked:
                                        stk.append(cin.links[0].from_node)

            for node in nt.nodes:
                if node.type == "TEX_IMAGE" and node.image is not None:
                    img_low = node.image.name.casefold()
                    is_color_slot = (
                        node.as_pointer() in color_tex_ptrs
                        or node.label in {"BASE COLOR", "EMISSIVE"}
                        or any(ct in img_low for ct in ("_color", "albedo", "diffuse"))
                    )
                    if not is_color_slot and any(
                        tok in img_low for tok in ("normal", "_nrm", "_orm", "rough", "metal", "ao", "mask", "disp")
                    ):
                        try:
                            node.image.colorspace_settings.name = "Non-Color"
                        except TypeError:
                            pass
                    if pack_images and not node.image.packed_file:
                        try:
                            node.image.pack()
                        except Exception:
                            pass

            if bsdf is not None:
                bc = bsdf.inputs.get("Base Color")

                _biplanar_coords: dict[int, object] = {}

                def _apply_biplanar_if_enabled(tex_node, layer_idx: int) -> None:
                    if tex_node is None or not int_params.get(f"F_LAYER{layer_idx}_BIPLANAR"):
                        return
                    if tex_node.image is not None and tex_node.image.size[0] <= 2 and tex_node.image.size[1] <= 2:
                        return
                    coord_sock = _biplanar_coords.get(layer_idx)
                    if coord_sock is None:
                        y_bp = 260 - layer_idx * 160
                        geom_bp = b.node("ShaderNodeNewGeometry", (-1160, y_bp))
                        sc_vec = vec_params.get(f"g_vTexCoordScale{layer_idx}")
                        sx = float(sc_vec[0]) if isinstance(sc_vec, (list, tuple)) and len(sc_vec) >= 1 and abs(float(sc_vec[0])) > 1e-4 else 1.0
                        sy = float(sc_vec[1]) if isinstance(sc_vec, (list, tuple)) and len(sc_vec) >= 2 and abs(float(sc_vec[1])) > 1e-4 else sx
                        inv_tile = 1.0 / (128.0 * SOURCE_METRES)
                        coord_sock = b.v("MULTIPLY", geom_bp.outputs["Position"], (sx * inv_tile, sx * inv_tile, sy * inv_tile), (-960, y_bp))
                        _biplanar_coords[layer_idx] = coord_sock
                    tex_node.projection = "BOX"
                    tex_node.projection_blend = 0.20
                    b.link(coord_sock, tex_node.inputs["Vector"])

                if int_params.get("F_LAYER1_BIPLANAR"):
                    for n_l1 in nt.nodes:
                        if n_l1.type == "TEX_IMAGE" and n_l1.image is not None and not n_l1.inputs["Vector"].is_linked:
                            _apply_biplanar_if_enabled(n_l1, 1)

                blend_attr_name = mat_blend_attr.get(mat.as_pointer())
                if is_blend and bc is not None and base_socket is not None and world_dir is not None and blend_attr_name:
                    c1_stem = Path(str(tex_params.get("g_tColor1") or "")).stem.casefold()
                    sep_vc_node = None

                    def _get_blend_channels():
                        nonlocal sep_vc_node
                        if sep_vc_node is None:
                            vcol = b.node("ShaderNodeAttribute", (-780, 480), props={"attribute_name": blend_attr_name})
                            sep_vc_node = b.node("ShaderNodeSeparateColor", (-580, 480), inputs={"Color": vcol.outputs["Color"]})
                        return sep_vc_node

                    def _apply_layer_grade(col_sock, layer_idx: int, y_off: int):
                        out_s = col_sock
                        acsb_n = vec_params.get(f"g_vAlbedoContrastSaturationBrightness{layer_idx}")
                        if isinstance(acsb_n, (list, tuple)) and len(acsb_n) >= 3:
                            sat_n, bri_n = max(0.0, min(2.0, float(acsb_n[1]))), max(0.15, min(2.0, float(acsb_n[2])))
                            if abs(sat_n - 1.0) > 0.03 or abs(bri_n - 1.0) > 0.03:
                                out_s = b.node(
                                    "ShaderNodeHueSaturation", (-360, y_off),
                                    inputs={"Saturation": sat_n, "Value": bri_n, "Color": out_s},
                                ).outputs["Color"]
                        tint_lin = _non_trivial_tint(vec_params.get(f"g_vColorTint{layer_idx}"), check_max_one=True)
                        if tint_lin is not None:
                            out_s = b.mix("RGBA", 1.0, out_s, tint_lin, (-220, y_off), blend="MULTIPLY")
                        return out_s

                    def _blend_factor_with_reveal(vcol_chan_sock, reveal_key: str, y_off: int):
                        fac_sock = b.node("ShaderNodeClamp", (-360, y_off), inputs={"Value": vcol_chan_sock}).outputs["Result"]
                        rev_png = _find_vtex_png(world_dir, str(tex_params.get(reveal_key) or ""), map_texture_max_size, vtex_index)
                        if rev_png is not None:
                            try:
                                r_tex = _load_tex_node(nt, rev_png, (-560, y_off + 140), non_color=True)
                                _apply_biplanar_if_enabled(r_tex, 2 if reveal_key.endswith("2") else 3)
                                lo_ma = b.m("MULTIPLY_ADD", r_tex.outputs["Color"], -0.65, 0.65, loc=(-360, y_off + 140))
                                hi_add = b.m("ADD", lo_ma, 0.35, loc=(-220, y_off + 140))
                                fac_sock = b.map_range(fac_sock, lo_ma, hi_add, loc=(-220, y_off))
                            except Exception:
                                pass
                        return fac_sock

                    c2_stem = Path(str(tex_params.get("g_tColor2") or "")).stem.casefold()
                    fac2_sock = None
                    for layer_i, ch_name, col_key, rev_key, y_tex, y_rev, x_mix in (
                        (2, "Red", "g_tColor2", "g_tRevealMask2", 260, 480, -120),
                        (3, "Green", "g_tColor3", "g_tRevealMask3", 40, 340, -20),
                    ):
                        cl_path = str(tex_params.get(col_key) or "")
                        cl_png = _find_vtex_png(world_dir, cl_path, map_texture_max_size, vtex_index)
                        cl_stem = Path(cl_path).stem.casefold()
                        differs_grade = (
                            (vec_params.get("g_vAlbedoContrastSaturationBrightness2") != vec_params.get("g_vAlbedoContrastSaturationBrightness1")
                             or vec_params.get("g_vColorTint2") is not None)
                            if layer_i == 2 else
                            (vec_params.get("g_vAlbedoContrastSaturationBrightness3") is not None
                             or vec_params.get("g_vColorTint3") is not None)
                        )
                        skip_stems = {c1_stem} if layer_i == 2 else {c1_stem, c2_stem}
                        if cl_png is not None and (cl_stem not in skip_stems or differs_grade):
                            try:
                                tex_l = _load_tex_node(nt, cl_png, (-560, y_tex))
                                _apply_biplanar_if_enabled(tex_l, layer_i)
                                fac_l = _blend_factor_with_reveal(_get_blend_channels().outputs[ch_name], rev_key, y_rev)
                                graded = _apply_layer_grade(tex_l.outputs["Color"], layer_i, y_tex)
                                base_socket = b.mix("RGBA", fac_l, base_socket, graded, (x_mix, 220))
                                b.link(base_socket, bc)
                                if layer_i == 2:
                                    fac2_sock = fac_l
                                    stats["blend_wired"] += 1
                            except Exception:
                                pass
                        if layer_i == 2 and fac2_sock is not None:
                            n1_stem = Path(str(tex_params.get("g_tNormalRoughness1") or "")).stem.casefold()
                            n2_path = str(tex_params.get("g_tNormalRoughness2") or "")
                            n2_png = _find_vtex_png(world_dir, n2_path, map_texture_max_size, vtex_index)
                            nrm_in = bsdf.inputs.get("Normal")
                            if n2_png is not None and Path(n2_path).stem.casefold() != n1_stem and nrm_in is not None and nrm_in.is_linked:
                                try:
                                    n2_tex = _load_tex_node(nt, n2_png, (-560, -240), non_color=True)
                                    _apply_biplanar_if_enabled(n2_tex, 2)
                                    n2_map = b.node("ShaderNodeNormalMap", (-320, -240), inputs={"Color": n2_tex.outputs["Color"]})
                                    b.link(b.mix("VECTOR", fac2_sock, nrm_in.links[0].from_socket, n2_map.outputs["Normal"], (-120, -240)), nrm_in)
                                except Exception:
                                    pass

                    if bool(int_params.get("F_UV_OVERLAY")) and bc is not None and base_socket is not None:
                        uv_ov_png = _find_vtex_png(world_dir, str(tex_params.get("g_tColorOverlay") or ""), map_texture_max_size, vtex_index)
                        if uv_ov_png is not None:
                            try:
                                uvo_tex = _load_tex_node(nt, uv_ov_png, (-560, -40))
                                if bool(int_params.get("g_bUseSecondaryUvForOverlay")) and len(obj.data.uv_layers) >= 2:
                                    uvo_uv = b.node("ShaderNodeUVMap", (-780, -40), props={"uv_map": obj.data.uv_layers[1].name})
                                    b.link(uvo_uv.outputs["UV"], uvo_tex.inputs["Vector"])
                                ov_str = max(0.0, min(1.0, float(float_params.get("g_flOverlayStrength1") or 0.45)))
                                ov_mul = b.m("MULTIPLY", _get_blend_channels().outputs["Blue"], ov_str, loc=(-340, -40), clamp=True)
                                base_socket = b.mix("RGBA", ov_mul, base_socket, uvo_tex.outputs["Color"], (-20, 140), blend="OVERLAY")
                                b.link(base_socket, bc)
                            except Exception:
                                pass

                if (
                    bool(int_params.get("F_WORLD_OVERLAY"))
                    and bc is not None and base_socket is not None and world_dir is not None and not is_parallax
                ):
                    wov_png = _find_vtex_png(world_dir, str(tex_params.get("g_tColorWorldOverlay") or ""), map_texture_max_size, vtex_index)
                    if wov_png is not None:
                        try:
                            wov_str = max(0.0, min(1.0, float(float_params.get("g_flWorldOverlayStrength1") or 0.55))) * 0.55
                            if wov_str > 0.02:
                                wov_inv_m = 1.0 / max(1.0, float(float_params.get("g_flWorldOverlayTiling") or 720.0) * SOURCE_METRES)
                                w_geom = b.node("ShaderNodeNewGeometry", (-780, -340))
                                w_sc = b.v("SCALE", w_geom.outputs["Position"], wov_inv_m, (-600, -340))
                                w_tex = _load_tex_node(nt, wov_png, (-400, -340), props={"projection": "BOX", "projection_blend": 0.25})
                                b.link(w_sc, w_tex.inputs["Vector"])
                                base_socket = b.mix("RGBA", wov_str, base_socket, w_tex.outputs["Color"], (-120, 120), blend="OVERLAY")
                                b.link(base_socket, bc)
                        except Exception:
                            pass

                if is_parallax and bc is not None:
                    is_window_off = ("_off" in mat_low) or ("backdrop" in mat_low)
                    c2_png, c3_png, mask1_png, mask2_png = (
                        _find_vtex_png(world_dir, str(tex_params.get(k) or ""), map_texture_max_size, vtex_index)
                        for k in ("g_tColor2", "g_tColor3", "g_tMask", "g_tMask2")
                    )

                    def _make_tint_em(tex_node, level: float, tint_vec, y_loc: int):
                        if level <= 0.005:
                            return None
                        tr, tg, tb = (float(tint_vec[0]), float(tint_vec[1]), float(tint_vec[2])) if isinstance(tint_vec, (list, tuple)) and len(tint_vec) >= 3 else (1.0, 1.0, 1.0)
                        lin_t = (_srgb_to_linear(tr) * level, _srgb_to_linear(tg) * level, _srgb_to_linear(tb) * level)
                        return b.v("MULTIPLY", b.v("SCALE", tex_node.outputs["Color"], tex_node.outputs["Alpha"], (-360, y_loc)), lin_t, (-200, y_loc))

                    uv1_node = b.node("ShaderNodeUVMap", (-820, -140), props={"uv_map": obj.data.uv_layers[1].name}) if len(obj.data.uv_layers) >= 2 else None
                    l_texs = []
                    for png_l, y_l, sec_key in ((c2_png, -80, "g_bLayer2UseSecondaryUV"), (c3_png, -340, "g_bLayer3UseSecondaryUV")):
                        tex_l = None
                        if png_l is not None and not is_window_off:
                            try:
                                tex_l = _load_tex_node(nt, png_l, (-580, y_l))
                                if bool(int_params.get(sec_key)) and uv1_node is not None:
                                    b.link(uv1_node.outputs["UV"], tex_l.inputs["Vector"])
                            except Exception:
                                tex_l = None
                        l_texs.append(tex_l)
                    l2_tex, l3_tex = l_texs

                    em_lvls = []
                    for lvl_k, const_k in (("g_flEmissiveLevel2", "TextureSelfIllumMask2"), ("g_flEmissiveLevel3", "TextureLayer3SelfIllumMask")):
                        lvl = float(float_params.get(lvl_k) or 0.0)
                        mc = vec_params.get(const_k)
                        if isinstance(mc, (list, tuple)) and len(mc) >= 3 and max(float(v) for v in mc[:3]) < 0.01:
                            lvl = 0.0
                        em_lvls.append(lvl)
                    l2_em = _make_tint_em(l2_tex, em_lvls[0], vec_params.get("g_vEmissiveTint2"), -160) if l2_tex else None
                    l3_em = _make_tint_em(l3_tex, em_lvls[1], vec_params.get("g_vEmissiveTint3"), -400) if l3_tex else None

                    m2_sock = None
                    if mask2_png is not None and l2_tex is not None and l3_tex is not None:
                        try:
                            m2_tex = _load_tex_node(nt, mask2_png, (-580, -560), non_color=True)
                            if bool(int_params.get("g_bLayer2UseSecondaryUV")) and uv1_node is not None:
                                b.link(uv1_node.outputs["UV"], m2_tex.inputs["Vector"])
                            m2_sock = m2_tex.outputs["Color"]
                        except Exception:
                            m2_sock = None

                    def _mix_opt(a, b_val, fac, loc):
                        if a is not None and b_val is not None:
                            return b.mix("RGBA", fac, b_val, a, loc)
                        return a if a is not None else b_val

                    int_col_sock = _mix_opt(l2_tex.outputs["Color"] if l2_tex else None, l3_tex.outputs["Color"] if l3_tex else None, m2_sock if m2_sock is not None else 0.65, (-40, -100))
                    int_em_sock = _mix_opt(l2_em, l3_em, m2_sock if m2_sock is not None else 0.65, (-40, -280))

                    m1_sock = None
                    if mask1_png is not None:
                        try:
                            m1_sock = _load_tex_node(nt, mask1_png, (-580, 180), non_color=True).outputs["Color"]
                        except Exception:
                            m1_sock = None

                    if int_col_sock is not None and base_socket is not None:
                        base_socket = b.mix("RGBA", m1_sock if m1_sock is not None else 0.25, int_col_sock, base_socket, (120, 80))
                        b.link(base_socket, bc)

                    em_col, em_str = bsdf.inputs.get("Emission Color"), bsdf.inputs.get("Emission Strength")
                    if em_col is not None and em_str is not None:
                        if is_window_off or int_em_sock is None:
                            em_str.default_value = 0.0
                        else:
                            bloom_amt = float(float_params.get("g_flOverrideBloomAmount1") or 1.0)
                            em_boost = max(0.65, min(1.35, 0.72 + (0.08 * bloom_amt if bool(int_params.get("F_OVERRIDE_BLOOM_AMOUNT")) else 0.0)))
                            em_out = b.v("SCALE", int_em_sock, b.m("SUBTRACT", 1.0, m1_sock, loc=(-40, 120), clamp=True), (140, -240)) if m1_sock is not None else int_em_sock
                            b.link(em_out, em_col)
                            em_str.default_value = em_boost
                    if "backdrop" not in mat_low:
                        for s_name, s_val, only_unlinked in (("Coat Weight", 0.45, False), ("IOR", 1.52, False), ("Roughness", 0.06, True)):
                            sk = bsdf.inputs.get(s_name)
                            if sk is not None and (not only_unlinked or not sk.is_linked):
                                sk.default_value = s_val
                    stats["parallax_wired"] += 1

                if bc is not None and base_socket is not None and not is_parallax:
                    acsb = vec_params.get("g_vAlbedoContrastSaturationBrightness1")
                    if isinstance(acsb, (list, tuple)) and len(acsb) >= 3:
                        sat_v, bri_v = max(0.0, min(2.0, float(acsb[1]))), max(0.15, min(2.0, float(acsb[2])))
                        if abs(sat_v - 1.0) > 0.03 or abs(bri_v - 1.0) > 0.03:
                            base_socket = b.node("ShaderNodeHueSaturation", (-160, 260), inputs={"Saturation": sat_v, "Value": bri_v, "Color": base_socket}).outputs["Color"]
                            b.link(base_socket, bc)

                if bc is not None and base_socket is not None and world_dir is not None and not is_parallax:
                    ao_png = _find_vtex_png(world_dir, str(tex_params.get("g_tAmbientOcclusion") or ""), map_texture_max_size, vtex_index)
                    if ao_png is not None:
                        try:
                            ao_tex = _load_tex_node(nt, ao_png, (-360, 320), non_color=True)
                            base_socket = b.mix("RGBA", 0.85, base_socket, ao_tex.outputs["Color"], (-140, 220), blend="MULTIPLY")
                            b.link(base_socket, bc)
                        except Exception:
                            pass

                if bc is not None and base_socket is not None and not is_parallax:
                    tint_lin = _non_trivial_tint(vec_params.get("g_vColorTint1") or vec_params.get("g_vColorTint"), check_max_one=True)
                    if tint_lin is not None:
                        tmask_raw = str(tex_params.get("g_tTintMask1") or tex_params.get("g_tTintMask") or "")
                        tmask_png = _find_vtex_png(world_dir, tmask_raw, map_texture_max_size, vtex_index) if tmask_raw and "default_" not in tmask_raw.casefold() else None
                        tmask_vec = vec_params.get("TextureTintMask1") or vec_params.get("TextureTintMask")
                        tmask_disabled = (
                            bool(int_params.get("F_TINT_MASK")) and tmask_png is None
                            and isinstance(tmask_vec, (list, tuple)) and len(tmask_vec) >= 3
                            and max(float(v) for v in tmask_vec[:3]) < 0.01
                        )
                        if not tmask_disabled:
                            tmask_fac = 1.0
                            if tmask_png is not None:
                                try:
                                    tmask_fac = _load_tex_node(nt, tmask_png, (-360, 120), non_color=True).outputs["Color"]
                                except Exception:
                                    pass
                            base_socket = b.mix("RGBA", tmask_fac, base_socket, tint_lin, (-100, 180), blend="MULTIPLY")
                            b.link(base_socket, bc)
                            stats["tint_wired"] += 1

                is_matte_ground = any(
                    tok in mat_low
                    for tok in (
                        "asphalt", "cobble", "sidewalk", "concrete", "brick", "stone",
                        "plaster", "stucco", "dirt", "soil", "mud", "wood", "plank",
                        "snow", "pavement", "tarmac", "road", "ground", "roof",
                    )
                )
                is_painted_metal = "metal_painted" in mat_low
                rough = bsdf.inputs.get("Roughness")
                rcb = vec_params.get("g_vLayerRoughnessContrastBrightness1")
                if rough is not None and isinstance(rcb, (list, tuple)) and len(rcb) >= 2 and not is_glass and not is_parallax:
                    rc = float(rcb[0])
                    rb = float(rcb[1]) * (0.55 if (is_matte_ground or is_painted_metal) else 1.0)
                    r_min = 0.24 if is_matte_ground else (0.22 if is_painted_metal else 0.05)
                    if abs(rc - 1.0) > 0.03 or abs(rb) > 0.03:
                        if rough.is_linked:
                            r_ma = b.m("MULTIPLY_ADD", rough.links[0].from_socket, rc, 0.5 * (1.0 - rc) + rb, loc=(-160, -80))
                            r_cl = b.node("ShaderNodeClamp", (0, -80), inputs={"Value": r_ma, "Min": r_min, "Max": 0.96})
                            b.link(r_cl.outputs["Result"], rough)
                        else:
                            rough.default_value = max(r_min, min(0.96, (float(rough.default_value) - 0.5) * rc + 0.5 + rb))
                        stats["roughness_tuned"] = stats.get("roughness_tuned", 0) + 1

                met_in, coat_w, coat_r, coat_ior = (bsdf.inputs.get(k) for k in ("Metallic", "Coat Weight", "Coat Roughness", "Coat IOR"))
                if is_simple and not is_parallax:
                    if "simple_metal" in mat_low:
                        for sk, v in ((met_in, 0.88), (rough, 0.28)):
                            if sk is not None and not sk.is_linked:
                                sk.default_value = v
                    elif "simple_prop_painted" in mat_low:
                        for sk, v, ul in ((met_in, 0.12, True), (rough, 0.18, True), (coat_w, 0.65, False), (coat_r, 0.06, False), (coat_ior, 1.50, False)):
                            if sk is not None and (not ul or not sk.is_linked):
                                sk.default_value = v
                    elif rough is not None and not rough.is_linked and float(rough.default_value) >= 0.95:
                        rough.default_value = 0.72 if "wood" in mat_low else 0.55

                mcb = vec_params.get("g_vLayerMetalnessContrastBrightness1")
                if met_in is not None and isinstance(mcb, (list, tuple)) and len(mcb) >= 2 and not is_matte_ground and not is_parallax:
                    mc, mb = float(mcb[0]), float(mcb[1])
                    if abs(mc - 1.0) > 0.03 or abs(mb) > 0.03:
                        if met_in.is_linked:
                            b.link(b.m("MULTIPLY_ADD", met_in.links[0].from_socket, mc, 0.5 * (1.0 - mc) + mb, loc=(-120, 40), clamp=True), met_in)
                        else:
                            met_in.default_value = max(0.0, min(1.0, (float(met_in.default_value) - 0.5) * mc + 0.5 + mb))
                        stats["metalness_tuned"] = stats.get("metalness_tuned", 0) + 1

                if bool(int_params.get("F_CLEAR_COAT")) and not is_parallax:
                    cc_vec = vec_params.get("TextureClearCoatRoughness1") or vec_params.get("TextureClearCoatRoughness")
                    cc_rough = max(0.03, min(0.45, float(cc_vec[0]))) if isinstance(cc_vec, (list, tuple)) and len(cc_vec) >= 1 else 0.08
                    for sk, v in ((coat_w, 1.0), (coat_r, cc_rough), (coat_ior, 1.50)):
                        if sk is not None:
                            sk.default_value = v
                    stats["clearcoat_wired"] = stats.get("clearcoat_wired", 0) + 1
                elif is_emissive_lamp_glass and not any(tok in mat_low for tok in ("car_", "truck_", "vehicle", "vechicle", "taxi", "bus")):
                    for sk, v in ((coat_w, 0.75), (coat_r, 0.08)):
                        if sk is not None:
                            sk.default_value = v
                elif is_opaque_glass:
                    for sk, v in ((coat_w, 1.0), (coat_r, 0.05), (coat_ior, 1.50)):
                        if sk is not None:
                            sk.default_value = v

                # MIT VRF citadel/pbr.frag.slang F_SHEEN: sheen colour (tinted via tintMask) + roughness >= 0.05.
                if bool(int_params.get("F_SHEEN")) and not is_parallax:
                    sh_w, sh_r, sh_t = (bsdf.inputs.get(k) for k in ("Sheen Weight", "Sheen Roughness", "Sheen Tint"))
                    sheen_png = _find_vtex_png(world_dir, str(tex_params.get("g_tSheen") or ""), map_texture_max_size, vtex_index)
                    sheen_tint_lin = _non_trivial_tint(vec_params.get("g_vSheenColorTint1") or vec_params.get("g_vSheenColorTint"))
                    sheen_col_sock = None
                    sheen_rough_sock = None
                    if sheen_png is not None:
                        try:
                            sh_tex = _load_tex_node(nt, sheen_png, (-420, -520))
                            sheen_col_sock = sh_tex.outputs["Color"]
                            sheen_rough_sock = b.m("MAXIMUM", sh_tex.outputs["Alpha"], 0.05, loc=(-180, -560))
                        except Exception:
                            sheen_col_sock = None
                    if sheen_tint_lin is not None:
                        if sheen_col_sock is not None:
                            sheen_col_sock = b.mix("RGBA", 1.0, sheen_col_sock, sheen_tint_lin, (-160, -440), blend="MULTIPLY")
                        elif sh_t is not None:
                            sh_t.default_value = sheen_tint_lin
                    if sheen_col_sock is not None and sh_t is not None:
                        b.link(sheen_col_sock, sh_t)
                    if sheen_rough_sock is not None and sh_r is not None:
                        b.link(sheen_rough_sock, sh_r)
                    elif sh_r is not None and not sh_r.is_linked:
                        sh_vec = vec_params.get("TextureSheen1")
                        sr_val = float(sh_vec[3]) if isinstance(sh_vec, (list, tuple)) and len(sh_vec) >= 4 else 0.5
                        sh_r.default_value = max(0.05, min(1.0, sr_val))
                    if sh_w is not None:
                        sh_w.default_value = 1.0
                    stats["sheen_wired"] = stats.get("sheen_wired", 0) + 1

                em_str, em_col = bsdf.inputs.get("Emission Strength"), bsdf.inputs.get("Emission Color")
                if not is_parallax and em_str is not None and em_col is not None:
                    em_img_name = ""
                    if em_col.is_linked:
                        src_em = em_col.links[0].from_node
                        if src_em.type == "TEX_IMAGE" and src_em.image is not None:
                            em_img_name = src_em.image.name.casefold()
                    tsm_vec = vec_params.get("TextureSelfIllumMask1") or vec_params.get("TextureSelfIllumMask")
                    const_mask_zero = isinstance(tsm_vec, (list, tuple)) and len(tsm_vec) >= 3 and max(float(v) for v in tsm_vec[:3]) < 0.01
                    is_default_mask = any(tok in em_img_name for tok in ("default_mask", "default_selfillum", "default_tga", "default_white", "default_color"))
                    if bool(int_params.get("F_SELF_ILLUM")):
                        raw_scale = float_params.get("g_flSelfIllumScale1")
                        if raw_scale is None:
                            raw_scale = float_params.get("g_flSelfIllumScale")
                        scale = float(1.5 if raw_scale is None else raw_scale)
                        if scale <= 0.0 or (const_mask_zero and (is_default_mask or not em_col.is_linked)):
                            em_str.default_value = 0.0
                        else:
                            bloom_boost = 1.0
                            if bool(int_params.get("F_OVERRIDE_BLOOM_AMOUNT")):
                                b_amt = float(float_params.get("g_flOverrideBloomAmount1") or 1.0)
                                if b_amt > 1.0:
                                    bloom_boost = min(3.6, 0.85 + 0.40 * b_amt)
                            em_str.default_value = max(0.0, min(12.0, scale * bloom_boost))
                            em_sock = em_col.links[0].from_socket if em_col.is_linked else None
                            raw_alb_f = float_params.get("g_flSelfIllumAlbedoFactor1")
                            if raw_alb_f is None:
                                raw_alb_f = float_params.get("g_flSelfIllumAlbedoFactor")
                            alb_f = max(0.0, min(1.0, float(raw_alb_f))) if raw_alb_f is not None else 0.0
                            if alb_f > 0.02 and base_socket is not None:
                                alb_src = b.mix("RGBA", alb_f, (1.0, 1.0, 1.0, 1.0), base_socket, (-260, -340)) if alb_f < 0.98 else base_socket
                                em_sock = b.mix("RGBA", 1.0, em_sock, alb_src, (-180, -340), blend="MULTIPLY") if (em_sock is not None and not is_default_mask) else alb_src
                            lin_tint = _non_trivial_tint(vec_params.get("g_vSelfIllumTint1") or vec_params.get("g_vSelfIllumTint"))
                            if lin_tint is not None:
                                if em_sock is not None:
                                    em_sock = b.mix("RGBA", 1.0, em_sock, lin_tint, (-80, -340), blend="MULTIPLY")
                                else:
                                    em_col.default_value = tuple(float(em_col.default_value[i]) * lin_tint[i] for i in range(3)) + (1.0,)
                            # MIT VRF citadel/pbr.frag.slang ApplySelfIllumFresnel (default exponent 5.0).
                            ft_vec = vec_params.get("g_vSelfIllumFresnelMaskTint1") or vec_params.get("g_vSelfIllumFresnelMaskTint")
                            has_fresnel_tint = (
                                isinstance(ft_vec, (list, tuple))
                                and len(ft_vec) >= 3
                                and any(float(c) < 0.98 for c in ft_vec[:3])
                            )
                            if has_fresnel_tint:
                                f_exp_raw = float_params.get("g_flSelfIllumFresnelMaskExponent")
                                f_exp = VRF_SELF_ILLUM_FRESNEL_EXPONENT if f_exp_raw is None else max(0.05, float(f_exp_raw))
                                fr_vec = vec_params.get("g_vSelfIllumFresnelMaskRange1") or [0.0, 1.0]
                                r_min = float(fr_vec[0]) if isinstance(fr_vec, (list, tuple)) and len(fr_vec) >= 1 else 0.0
                                r_max = float(fr_vec[1]) if isinstance(fr_vec, (list, tuple)) and len(fr_vec) >= 2 else 1.0
                                f_tint_lin = tuple(_srgb_to_linear(float(ft_vec[i])) for i in range(3)) + (1.0,)
                                f_grp = _create_vrf_self_illum_fresnel_group()
                                f_inputs = {
                                    "Fresnel Tint": f_tint_lin,
                                    "Exponent": f_exp,
                                    "Range Min": r_min,
                                    "Range Max": r_max,
                                }
                                nrm_si = bsdf.inputs.get("Normal")
                                if nrm_si is not None and nrm_si.is_linked:
                                    f_inputs["Normal"] = nrm_si.links[0].from_socket
                                f_node = b.group(f_grp, (-240, -500), label="VRF SelfIllum Fresnel", inputs=f_inputs)
                                if em_sock is not None:
                                    em_sock = b.mix("RGBA", 1.0, em_sock, f_node.outputs["Fresnel Mask"], (-20, -440), blend="MULTIPLY")
                                else:
                                    em_sock = b.mix("RGBA", 1.0, tuple(em_col.default_value), f_node.outputs["Fresnel Mask"], (-20, -440), blend="MULTIPLY")
                                if bc is not None and base_socket is not None:
                                    base_socket = b.mix("RGBA", 1.0, base_socket, f_node.outputs["Fresnel Mask"], (-20, 140), blend="MULTIPLY")
                                    b.link(base_socket, bc)
                                stats["self_illum_fresnel_wired"] = stats.get("self_illum_fresnel_wired", 0) + 1
                            if em_sock is not None:
                                b.link(em_sock, em_col)
                    else:
                        layer_si1 = float(float_params.get("g_fLayerSelfIllumScale1") or 0.0)
                        ov_si_scale = float(float_params.get("g_flSelfIllumScale") or 0.0)
                        if layer_si1 > 0.08 and world_dir is not None and not is_overlay:
                            p1_raw = str(tex_params.get("g_tPacked1") or "")
                            p1_png = _find_vtex_png(world_dir, p1_raw, map_texture_max_size, vtex_index) if p1_raw and "default_" not in p1_raw.casefold() else None
                            if p1_png is not None:
                                try:
                                    p1_tex = _load_tex_node(nt, p1_png, (-440, -360), non_color=True)
                                    p1_img = p1_tex.image
                                    img_ptr = p1_img.as_pointer()
                                    use_alpha_ch = packed_alpha_cache.get(img_ptr)
                                    if use_alpha_ch is None:
                                        use_alpha_ch = False
                                        if getattr(p1_img, "channels", 0) >= 4 and p1_img.size[0] > 0:
                                            import numpy as np

                                            px_arr = np.empty(len(p1_img.pixels), dtype=np.float32)
                                            p1_img.pixels.foreach_get(px_arr)
                                            use_alpha_ch = bool(float(px_arr[3::4].min()) < 0.98)
                                        packed_alpha_cache[img_ptr] = use_alpha_ch
                                    mask_sock = (
                                        p1_tex.outputs["Alpha"]
                                        if use_alpha_ch
                                        else b.node("ShaderNodeSeparateColor", (-280, -360), inputs={"Color": p1_tex.outputs["Color"]}).outputs["Red"]
                                    )
                                    ltint = vec_params.get("g_vLayerSelfIllumTint1")
                                    if isinstance(ltint, (list, tuple)) and len(ltint) >= 3 and max(float(v) for v in ltint[:3]) > 0.02:
                                        b.link(b.v("SCALE", tuple(_srgb_to_linear(float(ltint[i])) for i in range(3)), mask_sock, (-160, -360)), em_col)
                                    elif base_socket is not None:
                                        b.link(b.v("SCALE", base_socket, mask_sock, (-160, -360)), em_col)
                                    else:
                                        b.link(mask_sock, em_col)
                                    em_str.default_value = max(0.35, min(6.5, layer_si1 * (1.0 if use_alpha_ch else 1.85)))
                                except Exception:
                                    em_str.default_value = 0.0
                            else:
                                em_str.default_value = 0.0
                        elif is_overlay and ov_si_scale > 0.05 and not const_mask_zero and base_socket is not None:
                            sitm_png = _find_vtex_png(world_dir, str(tex_params.get("g_tSelfIllumTintMask") or ""), map_texture_max_size, vtex_index)
                            ov_em_sock = None
                            if sitm_png is not None:
                                try:
                                    sm_tex = _load_tex_node(nt, sitm_png, (-360, -340), non_color=True)
                                    ov_em_sock = b.mix("RGBA", 1.0, base_socket, sm_tex.outputs["Color"], (-160, -340), blend="MULTIPLY")
                                except Exception:
                                    ov_em_sock = None
                            elif isinstance(tsm_vec, (list, tuple)) and len(tsm_vec) >= 3 and max(float(v) for v in tsm_vec[:3]) >= 0.5:
                                ov_em_sock = base_socket
                            if ov_em_sock is not None:
                                ov_tint = _non_trivial_tint(vec_params.get("g_vSelfIllumTint") or vec_params.get("g_vSelfIllumTint1"))
                                if ov_tint is not None:
                                    ov_em_sock = b.mix("RGBA", 1.0, ov_em_sock, ov_tint, (-60, -340), blend="MULTIPLY")
                                b.link(ov_em_sock, em_col)
                                em_str.default_value = max(0.0, min(6.0, ov_si_scale))
                            else:
                                em_str.default_value = 0.0
                        elif is_default_mask or (not em_col.is_linked) or float(em_str.default_value) <= 0.01:
                            em_str.default_value = 0.0

                # Source 2 cosmic_veil.vfx: translucent one-way doorway veils (otherwise opaque walls in Blender).
                if "cosmic_veil" in shader_name or "cosmic_veil" in mat_low:
                    out_v = next((n for n in nt.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output), None)
                    if out_v is not None:
                        lp_v = b.node("ShaderNodeLightPath", (-240, 260))
                        tr_v = b.node("ShaderNodeBsdfTransparent", (60, 120))
                        em_v = b.node("ShaderNodeEmission", (60, -80), inputs={"Color": (0.045, 0.038, 0.115, 1.0), "Strength": 0.85})
                        veil_mask_png = _find_vtex_png(world_dir, str(tex_params.get("g_tMasks") or ""), map_texture_max_size, vtex_index) if world_dir is not None else None
                        veil_fac = 0.12
                        if veil_mask_png is not None:
                            try:
                                vm_tex = _load_tex_node(nt, veil_mask_png, (-460, 40), non_color=True)
                                veil_fac = b.m("MULTIPLY_ADD", vm_tex.outputs["Color"], 0.16, 0.06, loc=(-180, 40), clamp=True)
                            except Exception:
                                pass
                        fac_v = b.m("MULTIPLY", lp_v.outputs["Is Camera Ray"], veil_fac, loc=(60, 260), clamp=True)
                        mix_v = b.node("ShaderNodeMixShader", (280, 100), inputs={"Fac": fac_v, 1: tr_v.outputs["BSDF"], 2: em_v.outputs["Emission"]})
                        b.link(mix_v.outputs["Shader"], out_v.inputs["Surface"])
                        if hasattr(mat, "surface_render_method"):
                            try:
                                mat.surface_render_method = "BLENDED"
                            except Exception:
                                pass
                        if hasattr(mat, "use_backface_culling"):
                            mat.use_backface_culling = False
                        decal_mats.add(mat.as_pointer())
                        continue

                if (bool(int_params.get("F_UNLIT")) or bool(int_params.get("F_ADDITIVE_BLEND"))) and not is_parallax:
                    out_n = next((n for n in nt.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output), None)
                    if out_n is not None:
                        is_add_b = bool(int_params.get("F_ADDITIVE_BLEND"))
                        op_scale = float(float_params["g_flOpacityScale1"]) if float_params.get("g_flOpacityScale1") is not None else 1.0
                        angle_pow = float(float_params["g_flAlphaAnglePower1"]) if float_params.get("g_flAlphaAnglePower1") is not None else 0.0
                        is_si_add = bool(int_params.get("F_SELF_ILLUM"))
                        unlit_scale_raw = float_params.get("g_flUnlitAdditiveScale1")
                        if unlit_scale_raw is not None:
                            add_scale = max(0.0, min(10.0, float(unlit_scale_raw) * op_scale))
                        elif is_add_b:
                            add_scale = max(0.0, min(6.0, op_scale * (1.25 if is_si_add else 0.42)))
                        else:
                            add_scale = 1.0

                        ct_u = vec_params.get("g_vColorTint1") or vec_params.get("g_vColorTint")
                        tc_u = vec_params.get("TextureColor1") or vec_params.get("TextureColor")
                        is_black_void = not is_add_b and any(
                            isinstance(v, (list, tuple)) and len(v) >= 3 and max(float(x) for x in v[:3]) < 0.005
                            for v in (ct_u, tc_u)
                        )
                        em_u = b.node("ShaderNodeEmission", (220, -360))
                        if is_black_void:
                            em_u.inputs["Color"].default_value = (0.0, 0.0, 0.0, 1.0)
                            em_u.inputs["Strength"].default_value = 0.0
                        else:
                            col_src = base_socket
                            if is_add_b and is_si_add:
                                si_t = vec_params.get("g_vSelfIllumTint1") or vec_params.get("g_vSelfIllumTint")
                                if isinstance(si_t, (list, tuple)) and len(si_t) >= 3 and max(float(v) for v in si_t[:3]) > 0.02:
                                    lin_st = tuple(_srgb_to_linear(float(si_t[i])) for i in range(3)) + (1.0,)
                                    if col_src is not None:
                                        col_src = b.mix("RGBA", 1.0, col_src, lin_st, (40, -360), blend="MULTIPLY")
                                    else:
                                        em_u.inputs["Color"].default_value = lin_st
                            if col_src is not None:
                                b.link(col_src, em_u.inputs["Color"])
                            elif bc is not None:
                                em_u.inputs["Color"].default_value = tuple(bc.default_value)

                            str_sock = None
                            if is_add_b and angle_pow < -0.05:
                                geom_a = b.node("ShaderNodeNewGeometry", (-360, -560))
                                dot_a = b.v("DOT_PRODUCT", geom_a.outputs["Normal"], geom_a.outputs["Incoming"], (-180, -560))
                                inv_a = b.m("SUBTRACT", 1.0, b.m("ABSOLUTE", dot_a, loc=(-20, -560)), loc=(120, -560), clamp=True)
                                pow_a = b.m("POWER", inv_a, max(0.25, min(6.0, abs(angle_pow))), loc=(260, -560), clamp=True)
                                str_sock = b.m("MULTIPLY", pow_a, add_scale, loc=(420, -560))

                            if is_add_b and base_tex is not None and bool(int_params.get("F_TRANSLUCENT")):
                                tt_u = vec_params.get("TextureTranslucency1")
                                const_opaque_t = isinstance(tt_u, (list, tuple)) and len(tt_u) >= 3 and min(float(v) for v in tt_u[:3]) >= 0.99
                                if not const_opaque_t:
                                    str_sock = b.m("MULTIPLY", base_tex.outputs["Alpha"], str_sock if str_sock is not None else add_scale, loc=(560, -520))

                            if str_sock is not None:
                                b.link(str_sock, em_u.inputs["Strength"])
                            else:
                                em_u.inputs["Strength"].default_value = add_scale

                        if is_add_b:
                            tr_u = b.node("ShaderNodeBsdfTransparent", (220, -220))
                            add_u = b.node("ShaderNodeAddShader", (420, -280), inputs={0: tr_u.outputs["BSDF"], 1: em_u.outputs["Emission"]})
                            b.link(add_u.outputs["Shader"], out_n.inputs["Surface"])
                            if hasattr(mat, "surface_render_method"):
                                try:
                                    mat.surface_render_method = "BLENDED"
                                except Exception:
                                    pass
                            decal_mats.add(mat.as_pointer())
                        else:
                            b.link(em_u.outputs["Emission"], out_n.inputs["Surface"])

                if (
                    rough is not None and not rough.is_linked and rough.default_value < 0.12
                    and not is_glass and not is_parallax
                    and not (isinstance(rcb, (list, tuple)) and len(rcb) >= 2 and float(rcb[1]) < -0.1)
                ):
                    rough.default_value = 0.65

                def _find_color_tex_node():
                    if base_tex is not None:
                        return base_tex
                    if bc is not None and bc.is_linked:
                        stack, seen_n = [bc.links[0].from_node], set()
                        while stack:
                            cur = stack.pop()
                            if cur.as_pointer() in seen_n:
                                continue
                            seen_n.add(cur.as_pointer())
                            if cur.type == "TEX_IMAGE" and cur.image is not None:
                                return cur
                            if cur.type in {"MIX", "MIX_RGB", "HUE_SAT"}:
                                stack.extend(inp_s.links[0].from_node for inp_s in cur.inputs if inp_s.type == "RGBA" and inp_s.is_linked)
                    color_vtex = str(tex_params.get("g_tColor") or tex_params.get("g_tColor1") or "")
                    color_stem = Path(color_vtex).stem.casefold() if color_vtex else ""
                    tex_nodes = [n for n in nt.nodes if n.type == "TEX_IMAGE" and n.image is not None]
                    if color_stem:
                        hit = next((n for n in tex_nodes if color_stem in (n.image.name + " " + (n.image.filepath or "")).casefold()), None)
                        if hit is not None:
                            return hit
                    return next(
                        (n for n in tex_nodes if not any(
                            tok in (n.image.name + " " + (n.image.filepath or "")).casefold()
                            for tok in ("normal", "_nrm", "_orm", "_ao", "occlusion", "tintmask", "selfillum", "default_mask", "_mask")
                        )),
                        None,
                    )

                def _enable_dithered_alpha():
                    for attr, val in (("surface_render_method", "DITHERED"), ("blend_method", "BLEND")):
                        if hasattr(mat, attr):
                            try:
                                setattr(mat, attr, val)
                            except Exception:
                                pass
                            break

                alpha_in = bsdf.inputs.get("Alpha")
                if is_overlay:
                    decal_mats.add(mat.as_pointer())
                    ov_tex = _find_color_tex_node()
                    if alpha_in is not None:
                        a_sock = alpha_in.links[0].from_socket if alpha_in.is_linked else (ov_tex.outputs["Alpha"] if ov_tex is not None else None)
                        if a_sock is not None:
                            ir, or_ = vec_params.get("g_vColorTranslucencyInputRange"), vec_params.get("g_vColorTranslucencyOutputRange")
                            if isinstance(ir, (list, tuple)) and len(ir) >= 2 and isinstance(or_, (list, tuple)) and len(or_) >= 2:
                                fmin, fmax, tmin, tmax = (max(0.0, min(1.0, float(v))) for v in (ir[0], ir[1], or_[0], or_[1]))
                                if abs(fmax - fmin) > 1e-6 and (fmin, fmax, tmin, tmax) != (0.0, 1.0, 0.0, 1.0):
                                    a_sock = b.map_range(a_sock, fmin, fmax, tmin, tmax, (-120, -180))
                            if not alpha_in.is_linked or alpha_in.links[0].from_socket != a_sock:
                                b.link(a_sock, alpha_in)
                    _enable_dithered_alpha()
                    stats["overlay_wired"] += 1
                elif is_alpha_cut:
                    cut_tex = _find_color_tex_node()
                    a_boost = float(float_params.get("g_flAlphaBoostStrength1") or 0.0)
                    a_ref = max(0.05, min(0.95, float(float_params.get("g_flAlphaTestReference1") or 0.5)))
                    eff_alpha_sock = None
                    if alpha_in is not None and cut_tex is not None:
                        # Camera-distance alpha coverage boost keeps distant foliage silhouettes lush.
                        cam_data = b.node("ShaderNodeCameraData", (-460, -260))
                        dist_boost = b.map_range(
                            cam_data.outputs["View Z Depth"], 6.0, 60.0, 1.0, 1.65,
                            (-280, -260), clamp=True,
                        )
                        boosted_a = b.m("MULTIPLY", cut_tex.outputs["Alpha"], dist_boost, loc=(-160, -240), clamp=True)
                        if a_boost >= 5.0:
                            eff_alpha_sock = b.map_range(boosted_a, a_ref * 0.25, a_ref * 0.80, 0.0, 1.0, (-20, -180))
                            b.link(eff_alpha_sock, alpha_in)
                        else:
                            eff_alpha_sock = boosted_a
                            b.link(eff_alpha_sock, alpha_in)
                    elif alpha_in is not None and alpha_in.is_linked:
                        eff_alpha_sock = alpha_in.links[0].from_socket
                    _enable_dithered_alpha()
                    is_foliage_leaf = bool(int_params.get("F_TRANSMISSIVE_BACKFACE_NDOTL")) or any(
                        tok in mat_low for tok in ("foliage", "leaf", "leaves", "vine", "ivy", "bush", "shrub", "tree")
                    )
                    if is_foliage_leaf:
                        out_f = next((n for n in nt.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output), None)
                        if out_f is not None and out_f.inputs["Surface"].is_linked:
                            orig_surf_f = out_f.inputs["Surface"].links[0].from_socket
                            trans_bsdf = b.node("ShaderNodeBsdfTranslucent", (160, -260))
                            if base_socket is not None:
                                b.link(base_socket, trans_bsdf.inputs["Color"])
                            elif bc is not None:
                                trans_bsdf.inputs["Color"].default_value = tuple(bc.default_value)
                            nrm_in_f = bsdf.inputs.get("Normal")
                            if nrm_in_f is not None and nrm_in_f.is_linked:
                                b.link(nrm_in_f.links[0].from_socket, trans_bsdf.inputs["Normal"])
                            trans_str = max(
                                0.08,
                                min(0.45, float(float_params.get("g_flTransmissiveStrength") or 0.22)),
                            )
                            # ShaderNodeBsdfTranslucent has no Alpha input (100% opaque); mask its mix
                            # factor by the effective alpha so cutout transparent pixels stay 0% translucent.
                            eff_trans_fac = (
                                b.m("MULTIPLY", eff_alpha_sock, trans_str, loc=(220, -140), clamp=True)
                                if eff_alpha_sock is not None
                                else trans_str
                            )
                            mix_f = b.node(
                                "ShaderNodeMixShader", (360, -120), label="Foliage Backlight Mix",
                                inputs={"Fac": eff_trans_fac, 1: orig_surf_f, 2: trans_bsdf.outputs["BSDF"]},
                            )
                            b.link(mix_f.outputs["Shader"], out_f.inputs["Surface"])
                            stats["foliage_wired"] = stats.get("foliage_wired", 0) + 1
                elif is_glass and not is_parallax and not bool(int_params.get("F_ADDITIVE_BLEND")):
                    glass_mask_png = _find_vtex_png(world_dir, str(tex_params.get("g_tGlass") or ""), map_texture_max_size, vtex_index)
                    glass_mask_sock = None
                    if glass_mask_png is not None and alpha_in is not None:
                        try:
                            gm_tex = _load_tex_node(nt, glass_mask_png, (-360, -220), non_color=True)
                            glass_mask_sock = gm_tex.outputs["Color"]
                            b.link(b.map_range(glass_mask_sock, 0.0, 1.0, 1.0, 0.22, (-140, -220)), alpha_in)
                        except Exception:
                            pass
                    else:
                        glass_tex = _find_color_tex_node()
                        if alpha_in is not None and not alpha_in.is_linked:
                            if glass_tex is not None:
                                b.link(glass_tex.outputs["Alpha"], alpha_in)
                            else:
                                alpha_in.default_value = 0.25
                    _enable_dithered_alpha()
                    if coat_w is not None:
                        coat_w.default_value = 1.0
                    if rough is not None and not rough.is_linked:
                        rough.default_value = 0.06
                    # MIT VRF citadel/pbr.frag.slang F_GLASS Beer-Lambert transmission:
                    # pow(max(0.01, Albedo), 1.0 / max(0.01, NoV)) straight-through tinted glass.
                    if bool(int_params.get("F_GLASS")):
                        out_gl = next((n for n in nt.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output), None)
                        if out_gl is not None and out_gl.inputs["Surface"].is_linked:
                            orig_surf_gl = out_gl.inputs["Surface"].links[0].from_socket
                            bl_grp = _create_vrf_glass_transmission_group()
                            bl_inputs = {}
                            if base_socket is not None:
                                bl_inputs["Albedo"] = base_socket
                            elif bc is not None:
                                bl_inputs["Albedo"] = tuple(bc.default_value)
                            nrm_gl = bsdf.inputs.get("Normal")
                            if nrm_gl is not None and nrm_gl.is_linked:
                                bl_inputs["Normal"] = nrm_gl.links[0].from_socket
                            bl_node = b.group(bl_grp, (120, -460), label="VRF Glass Beer-Lambert", inputs=bl_inputs)
                            tr_gl = b.node("ShaderNodeBsdfTransparent", (340, -460), inputs={"Color": bl_node.outputs["Transmission Color"]})
                            one_minus_met = (
                                b.m("SUBTRACT", 1.0, met_in.links[0].from_socket, loc=(120, -280), clamp=True)
                                if (met_in is not None and met_in.is_linked)
                                else max(0.0, 1.0 - float(met_in.default_value if met_in is not None else 0.0))
                            )
                            trans_fac = (
                                b.m("MULTIPLY", glass_mask_sock, b.m("MULTIPLY", one_minus_met, 0.78, loc=(240, -280)), loc=(340, -280), clamp=True)
                                if glass_mask_sock is not None
                                else (b.m("MULTIPLY", one_minus_met, 0.78, loc=(340, -280), clamp=True) if hasattr(one_minus_met, "node") else float(one_minus_met) * 0.78)
                            )
                            mix_gl = b.node(
                                "ShaderNodeMixShader", (540, -220), label="VRF Beer-Lambert Glass Mix",
                                inputs={"Fac": trans_fac, 1: orig_surf_gl, 2: tr_gl.outputs["BSDF"]},
                            )
                            b.link(mix_gl.outputs["Shader"], out_gl.inputs["Surface"])
                            stats["glass_beer_lambert_wired"] = stats.get("glass_beer_lambert_wired", 0) + 1

                if (
                    world_dir is not None and getattr(mat, "use_backface_culling", False)
                    and not bool(int_params.get("F_RENDER_BACKFACES"))
                    and not is_alpha_cut and not is_glass and not is_overlay
                ):
                    out_bf = next((n for n in nt.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output), None)
                    if out_bf is not None and out_bf.inputs["Surface"].is_linked:
                        orig_surf = out_bf.inputs["Surface"].links[0].from_socket
                        bf_geom = b.node("ShaderNodeNewGeometry", (180, 340))
                        bf_lp = b.node("ShaderNodeLightPath", (180, 500))
                        bf_mul = b.m("MULTIPLY", bf_lp.outputs["Is Camera Ray"], bf_geom.outputs["Backfacing"], loc=(360, 420), clamp=True)
                        bf_tr = b.node("ShaderNodeBsdfTransparent", (360, 260))
                        bf_mix = b.node("ShaderNodeMixShader", (540, 240), label="Single-Sided Backface Cull",
                                        inputs={"Fac": bf_mul, 1: orig_surf, 2: bf_tr.outputs["BSDF"]})
                        b.link(bf_mix.outputs["Shader"], out_bf.inputs["Surface"])
                        out_bf.location = (740, 240)

        if obj.material_slots and all(
            s.material is not None and s.material.as_pointer() in decal_mats for s in obj.material_slots
        ):
            obj.visible_shadow = False

    return stats


def _import_map_ring(
    gltf_path: str,
    target_col,
    *,
    shadow_shell: bool = False,
    world_dir: Path | None = None,
    map_texture_max_size: int = 0,
) -> tuple[int, dict]:
    import bpy

    if not gltf_path or not Path(gltf_path).is_file():
        return 0, {}
    before = set(bpy.data.objects)
    bpy.ops.import_scene.gltf(filepath=str(gltf_path))
    imported = [obj for obj in bpy.data.objects if obj not in before]
    sharp_stats = _preserve_hard_edge_normals(imported) if not shadow_shell else {}
    shader_stats = _upgrade_source2_materials(
        imported,
        pack_images=False,
        world_dir=world_dir,
        map_texture_max_size=map_texture_max_size,
    )
    if sharp_stats:
        shader_stats.update(sharp_stats)

    mesh_count = 0
    for obj in imported:
        _move_to_collection(obj, target_col)
        if obj.type == "MESH":
            mesh_count += 1
        if shadow_shell:
            obj.visible_camera = False
            obj.visible_shadow = True
            obj.visible_glossy = True
            obj.visible_diffuse = True
            obj.visible_transmission = True
            obj.hide_viewport = True
    return mesh_count, shader_stats


def _externalize_map_assets(world_dir: Path, output_blend: Path, map_slug: str, map_images: list) -> int:
    import bpy

    assets_dir = output_blend.parent / "DollyMapAssets" / map_slug
    assets_dir.mkdir(parents=True, exist_ok=True)
    copied = 0
    world_res = world_dir.resolve()

    for img in map_images:
        if img.name.startswith("Dolly | "):
            continue
        raw_path = img.filepath or ""
        src = None
        if raw_path:
            try:
                cand = Path(bpy.path.abspath(raw_path)).resolve()
                if cand.is_file():
                    src = cand
            except OSError:
                src = None

        if src is not None:
            if src.is_relative_to(world_res):
                rel = src.relative_to(world_res)
                if rel.parts and rel.parts[0].startswith("_texcache_"):
                    rel = Path(*rel.parts[1:]) if len(rel.parts) > 1 else Path(src.name)
            else:
                rel = Path(src.name)
            dst = assets_dir / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            need_link = True
            if dst.is_file():
                try:
                    if os.path.samefile(src, dst):
                        need_link = False
                except OSError:
                    pass
                if need_link and dst.stat().st_size == src.stat().st_size:
                    need_link = False
            if need_link:
                try:
                    os.chmod(src, 0o444)
                except OSError:
                    pass
                if dst.exists():
                    try:
                        os.chmod(dst, 0o666)
                    except OSError:
                        pass
                    dst.unlink(missing_ok=True)
                try:
                    os.link(src, dst)
                except OSError:
                    shutil.copy2(src, dst)
                copied += 1
            if img.packed_file is not None:
                try:
                    img.unpack(method="REMOVE")
                except Exception:
                    pass
            img.filepath = "//" + dst.relative_to(output_blend.parent).as_posix()
        elif img.packed_file is not None:
            safe_name = Path(img.name).name
            if not safe_name.lower().endswith((".png", ".exr", ".jpg", ".jpeg", ".tga")):
                safe_name += ".png"
            dst = assets_dir / safe_name
            if not dst.is_file():
                dst.write_bytes(img.packed_file.data)
                copied += 1
            try:
                img.unpack(method="REMOVE")
                img.filepath = "//" + dst.relative_to(output_blend.parent).as_posix()
            except Exception:
                pass
    return copied


def _build_camera(scene, cam_spec: dict, cam_col):
    import bpy

    cam_data = bpy.data.cameras.new("DollyCamera")
    cam_data.sensor_fit = "HORIZONTAL"
    cam_data.sensor_width = 36.0
    cam_data.clip_start = 0.05
    cam_data.clip_end = 1500.0
    cam_obj = bpy.data.objects.new("DollyCamera", cam_data)
    cam_col.objects.link(cam_obj)
    scene.camera = cam_obj

    samples = cam_spec.get("samples") or []
    if not samples:
        cam_obj.matrix_world = _camera_matrix_native((0.0, 0.0, 120.0), 0.0, 0.0, 0.0)
        return cam_obj

    first_frame = int(samples[0].get("frame", 0))
    last_frame = int(samples[-1].get("frame", first_frame))
    scene.frame_start = first_frame
    scene.frame_end = max(first_frame, last_frame)

    dof_any = any(bool(s.get("dof_enabled")) for s in samples)
    if dof_any:
        cam_data.dof.use_dof = True

    cuts = [c for c in (cam_spec.get("cuts") or ()) if isinstance(c, dict) and "frame" in c]
    cut_frames = {int(c["frame"]) for c in cuts if int(c["frame"]) > first_frame}
    sample_frames = [int(s.get("frame", 0)) for s in samples]
    hold_frames = {
        sample_frames[i - 1]
        for i in range(1, len(sample_frames))
        if sample_frames[i] in cut_frames
    }

    cam_obj.rotation_mode = "QUATERNION"
    loc_x: list[float] = []
    loc_y: list[float] = []
    loc_z: list[float] = []
    rot_w: list[float] = []
    rot_x: list[float] = []
    rot_y: list[float] = []
    rot_z: list[float] = []
    lens_vals: list[float] = []
    focus_vals: list[float] = []
    fstop_vals: list[float] = []

    prev_rot = None
    for sample in samples:
        frame = int(sample.get("frame", 0))
        if frame in cut_frames:
            prev_rot = None
        mat = _camera_matrix_native(
            sample["position"],
            float(sample.get("pitch", 0.0)),
            float(sample.get("yaw", 0.0)),
            float(sample.get("roll", 0.0)),
        )
        loc, rot, _ = mat.decompose()
        if prev_rot is not None:
            rot.make_compatible(prev_rot)
        prev_rot = rot.copy()
        loc_x.append(float(loc.x))
        loc_y.append(float(loc.y))
        loc_z.append(float(loc.z))
        rot_w.append(float(rot.w))
        rot_x.append(float(rot.x))
        rot_y.append(float(rot.y))
        rot_z.append(float(rot.z))

        hfov = max(5.0, min(170.0, float(sample.get("fov", 75.0))))
        lens_vals.append(cam_data.sensor_width / (2.0 * math.tan(math.radians(hfov) * 0.5)))

        if dof_any:
            focus_vals.append(max(0.05, float(sample.get("focus_distance_u", 256.0)) * SOURCE_METRES))
            fstop_vals.append(max(0.5, min(64.0, float(sample.get("fstop", 4.0)))))

    cam_obj.location = (loc_x[0], loc_y[0], loc_z[0])
    cam_obj.rotation_quaternion = (rot_w[0], rot_x[0], rot_y[0], rot_z[0])
    cam_data.lens = lens_vals[0]
    if dof_any:
        cam_data.dof.focus_distance = focus_vals[0]
        cam_data.dof.aperture_fstop = fstop_vals[0]

    obj_fcurves = _ensure_fcurves(cam_obj, "OBJECT", "DollyCameraAction")
    for idx, vals in enumerate((loc_x, loc_y, loc_z)):
        _write_fcurve(obj_fcurves, "location", idx, sample_frames, vals, hold_frames=hold_frames)
    for idx, vals in enumerate((rot_w, rot_x, rot_y, rot_z)):
        _write_fcurve(obj_fcurves, "rotation_quaternion", idx, sample_frames, vals, hold_frames=hold_frames)

    cam_fcurves = _ensure_fcurves(cam_data, "CAMERA", "DollyCameraDataAction")
    _write_fcurve(cam_fcurves, "lens", 0, sample_frames, lens_vals, hold_frames=hold_frames)
    if dof_any:
        _write_fcurve(cam_fcurves, "dof.focus_distance", 0, sample_frames, focus_vals, hold_frames=hold_frames)
        _write_fcurve(cam_fcurves, "dof.aperture_fstop", 0, sample_frames, fstop_vals, hold_frames=hold_frames)

    if cuts:
        seen_marker_frames = set()
        if all(int(c["frame"]) != first_frame for c in cuts):
            start_label = str(cam_spec.get("initial_camera") or "Cut_0")
            m0 = scene.timeline_markers.new(name=start_label, frame=first_frame)
            m0.camera = cam_obj
            seen_marker_frames.add(first_frame)
        for cut in cuts:
            cut_frame = int(cut["frame"])
            if cut_frame in seen_marker_frames:
                continue
            seen_marker_frames.add(cut_frame)
            cut_label = str(cut.get("camera") or f"Cut_{cut_frame}")
            marker = scene.timeline_markers.new(name=cut_label, frame=cut_frame)
            marker.camera = cam_obj

    return cam_obj


def _create_baked_light_control_group(
    scene,
    default_mix: float = 0.85,
    default_gain: float = 1.15,
    default_snow: float = 0.0,
):
    group, exists = _new_node_group(
        "Dolly | Baked Light Mix",
        outputs=(("Baked Mix", "NodeSocketFloat"), ("Baked Gain", "NodeSocketFloat"), ("Winter Snow", "NodeSocketFloat")),
    )
    if exists:
        return group
    b = _NB(group)
    out = b.node("NodeGroupOutput", (360, 0))
    for sname, lbl, prop, dval, hi, y, clamp, desc in (
        ("Baked Mix", "Baked Light Mix (0=Live, 1=Game)", "dolly_baked_light_mix", default_mix, 1.0, 120, True,
         "Blend between live Cycles/EEVEE lighting (0.0) and 1:1 Source 2 baked SH2 lightmaps (1.0)"),
        ("Baked Gain", "Baked Light Gain", "dolly_baked_light_gain", default_gain, 4.0, -40, False,
         "Exposure multiplier for Source 2 baked SH2 irradiance"),
        ("Winter Snow", "Winter Snow Coverage", "dolly_winter_snow", default_snow, 1.0, -200, True,
         "Deadlock citadel_snow coverage on sky-exposed upward surfaces (0=Off, 1=Winter)"),
    ):
        v = b.val(dval, (-160, y), label=lbl, scene_prop=(scene, prop, 0.0, hi, desc))
        src = b.node("ShaderNodeClamp", (80, y), inputs={"Value": v.outputs[0]}).outputs["Result"] if clamp else v.outputs[0]
        b.link(src, out.inputs[sname])
    return group


def _bake_snow_sky_heightmap(
    scene,
    map_col,
    cam_spec: dict,
    *,
    res: int = 256,
    world_dir: Path | None = None,
) -> dict | None:
    import bpy
    import tempfile
    from mathutils import Vector

    if world_dir is not None:
        for cand_res in (1024, 512):
            h_png = world_dir / f"snow_skyheight_{cand_res}.png"
            h_json = world_dir / f"snow_skyheight_{cand_res}.json"
            if h_png.is_file() and h_json.is_file():
                try:
                    meta = json.loads(h_json.read_text(encoding="utf-8"))
                    img = bpy.data.images.load(str(h_png), check_existing=False)
                    img.name = "Dolly | Snow SkyHeight"
                    try:
                        img.colorspace_settings.name = "Non-Color"
                    except TypeError:
                        pass
                    try:
                        img.pack()
                    except Exception:
                        pass
                    return {
                        "image": img,
                        "x0": float(meta["x0"]),
                        "dx": float(meta["dx"]),
                        "y0": float(meta["y0"]),
                        "dy": float(meta["dy"]),
                        "z0": float(meta["z0"]),
                        "dz": float(meta["dz"]),
                    }
                except Exception:
                    pass

    skip_tokens = (
        "overlay", "decal", "glass", "parallax", "sky", "nosnowocclusion",
        "wire", "cable", "foliage", "leaf", "leaves", "tree", "shrub", "bush",
        "stringlight", "zipline", "vine", "ivy",
    )
    hidden: list = []
    xs: list[float] = []
    ys: list[float] = []
    zs: list[float] = []
    for obj in list(map_col.all_objects):
        if obj.type != "MESH" or not obj.data:
            continue
        low_name = obj.name.casefold()
        mat_names = " ".join((s.material.name.casefold() for s in obj.material_slots if s.material is not None))
        if any(tok in low_name or tok in mat_names for tok in skip_tokens):
            if not obj.hide_viewport:
                obj.hide_viewport = True
                hidden.append(obj)
            continue
        for corner in obj.bound_box:
            w = obj.matrix_world @ Vector(corner)
            xs.append(float(w.x))
            ys.append(float(w.y))
            zs.append(float(w.z))

    if not xs:
        for obj in hidden:
            obj.hide_viewport = False
        return None

    map_x0, map_x1 = min(xs), max(xs)
    map_y0, map_y1 = min(ys), max(ys)
    z0, z1 = min(zs) - 2.0, max(zs) + 2.0
    dz = max(1.0, z1 - z0)

    cam_xs, cam_ys = [], []
    for s in (cam_spec.get("samples") or []):
        p = _source_pos_to_native_m(s["position"])
        cam_xs.append(p[0])
        cam_ys.append(p[1])
    if cam_xs:
        x0 = max(map_x0, min(cam_xs) - 75.0)
        x1 = min(map_x1, max(cam_xs) + 75.0)
        y0 = max(map_y0, min(cam_ys) - 75.0)
        y1 = min(map_y1, max(cam_ys) + 75.0)
        if x1 - x0 < 10.0:
            x0, x1 = map_x0, map_x1
        if y1 - y0 < 10.0:
            y0, y1 = map_y0, map_y1
    else:
        x0, x1, y0, y1 = map_x0, map_x1, map_y0, map_y1

    dx = max(1.0, x1 - x0)
    dy = max(1.0, y1 - y0)
    z_top = z1 + 12.0

    bpy.context.view_layer.update()
    dg = bpy.context.evaluated_depsgraph_get()
    down = Vector((0.0, 0.0, -1.0))
    pixels = [0.0] * (res * res * 4)
    step_x = dx / float(res)
    step_y = dy / float(res)
    inv_dz = 1.0 / dz
    try:
        for iy in range(res):
            wy = y0 + (iy + 0.5) * step_y
            row_off = iy * res * 4
            for ix in range(res):
                wx = x0 + (ix + 0.5) * step_x
                ok, loc, _nrm, _idx, _obj, _mat = scene.ray_cast(dg, Vector((wx, wy, z_top)), down)
                p_idx = row_off + ix * 4
                if ok:
                    nv = max(0.0, min(1.0, (float(loc.z) - z0) * inv_dz))
                    pixels[p_idx] = nv
                    pixels[p_idx + 1] = nv
                    pixels[p_idx + 2] = nv
                pixels[p_idx + 3] = 1.0
    finally:
        for obj in hidden:
            obj.hide_viewport = False
        bpy.context.view_layer.update()

    tmp_img = bpy.data.images.new("Dolly | Snow SkyHeight Tmp", width=res, height=res, alpha=False, float_buffer=True)
    tmp_img.pixels.foreach_set(pixels)
    img = tmp_img
    try:
        with tempfile.TemporaryDirectory() as td:
            exr_p = Path(td) / "snow_skyheight.exr"
            tmp_img.file_format = "OPEN_EXR"
            tmp_img.filepath_raw = str(exr_p)
            tmp_img.save()
            bpy.data.images.remove(tmp_img)
            img = bpy.data.images.load(str(exr_p), check_existing=False)
            img.name = "Dolly | Snow SkyHeight"
            try:
                img.colorspace_settings.name = "Non-Color"
            except TypeError:
                pass
            img.pack()
    except Exception:
        img.name = "Dolly | Snow SkyHeight"
        try:
            img.colorspace_settings.name = "Non-Color"
        except TypeError:
            pass
    return {"image": img, "x0": x0, "dx": dx, "y0": y0, "dy": dy, "z0": z0, "dz": dz}


def _create_winter_snow_group(ctrl_group, sky_height_info: dict | None):
    """Reusable ``Dolly | Winter Snow`` shader matching Deadlock ``citadel_snow.vmat_c``."""
    group, exists = _new_node_group(
        "Dolly | Winter Snow",
        inputs=(("Albedo", "NodeSocketColor"), ("Roughness", "NodeSocketFloat", 0.5), ("Metallic", "NodeSocketFloat", 0.0)),
        outputs=(("Albedo", "NodeSocketColor"), ("Roughness", "NodeSocketFloat"),
                 ("Metallic", "NodeSocketFloat"), ("Snow Factor", "NodeSocketFloat")),
    )
    if exists:
        return group
    b = _NB(group)
    inp, out = b.node("NodeGroupInput", (-920, 0)), b.node("NodeGroupOutput", (820, 0))
    ctrl = b.group(ctrl_group, (-920, -280))
    geom = b.node("ShaderNodeNewGeometry", (-920, 260))
    sep_n = b.node("ShaderNodeSeparateXYZ", (-720, 260), inputs={0: geom.outputs["Normal"]})
    # Slope cone: g_flNormalConeAngle = 53.15 deg -> cos(53.15) = 0.60.
    up_mr = b.map_range(sep_n.outputs["Z"], 0.58, 0.78, 0.0, 1.0, loc=(-520, 260))
    noise = b.node("ShaderNodeTexNoise", (-720, 460),
                   inputs={"Vector": geom.outputs["Position"], "Scale": 0.085, "Detail": 5.0, "Roughness": 0.60})
    n_mr = b.map_range(noise.outputs["Fac"], 0.22, 0.68, 0.80, 1.0, loc=(-520, 460))
    sn_vis = b.m("MULTIPLY", up_mr, n_mr, loc=(-320, 320))

    if sky_height_info is not None and sky_height_info.get("image") is not None:
        jn = b.node("ShaderNodeTexNoise", (-920, -560),
                    inputs={"Vector": geom.outputs["Position"], "Scale": 1.6, "Detail": 2.0})
        jpos = b.v("ADD", geom.outputs["Position"],
                   b.v("MULTIPLY", b.v("SUBTRACT", jn.outputs["Color"], (0.5, 0.5, 0.5), loc=(-780, -640)),
                       (0.44, 0.44, 0.0), loc=(-640, -640)), loc=(-720, -480))
        sep_p = b.node("ShaderNodeSeparateXYZ", (-580, -480), inputs={0: jpos})
        sep_pz = b.node("ShaderNodeSeparateXYZ", (-580, -340), inputs={0: geom.outputs["Position"]})
        u_mr = b.map_range(sep_p.outputs["X"], float(sky_height_info["x0"]),
                           float(sky_height_info["x0"] + sky_height_info["dx"]), loc=(-440, -420), clamp=False)
        v_mr = b.map_range(sep_p.outputs["Y"], float(sky_height_info["y0"]),
                           float(sky_height_info["y0"] + sky_height_info["dy"]), loc=(-440, -600), clamp=False)
        uv_c = b.node("ShaderNodeCombineXYZ", (-280, -500), inputs={"X": u_mr, "Y": v_mr})
        h_tex = b.node("ShaderNodeTexImage", (-140, -500), name="Dolly | Snow SkyHeight",
                       props={"image": sky_height_info["image"], "interpolation": "Closest", "extension": "EXTEND"},
                       inputs={"Vector": uv_c.outputs["Vector"]})
        sky_z = b.m("MULTIPLY_ADD", h_tex.outputs["Color"], float(sky_height_info["dz"]),
                    float(sky_height_info["z0"]), loc=(100, -500))
        sky_vis = b.map_range(b.m("SUBTRACT", sky_z, sep_pz.outputs["Z"], loc=(260, -500)),
                              0.35, 0.95, 1.0, 0.0, loc=(420, -500))
        sn_vis = b.m("MULTIPLY", sn_vis, sky_vis, loc=(-140, 320))
        # Exclude Midtown Amber & Sapphire Patron Base interior courtyards (|bx| >= 136m).
        if float(sky_height_info.get("dx", 0.0)) > 240.0:
            base_mask = b.map_range(b.m("ABSOLUTE", sep_pz.outputs["X"], loc=(260, -320)),
                                    136.0, 144.0, 1.0, 0.0, loc=(420, -320))
            sn_vis = b.m("MULTIPLY", sn_vis, base_mask, loc=(-40, 320))

    sn_fac = b.m("MULTIPLY", sn_vis, ctrl.outputs["Winter Snow"], loc=(40, 320), clamp=True)
    slush_mask = b.map_range(sn_fac, 0.06, 0.35, 0.0, 1.0, loc=(200, 180))
    snow_core = b.map_range(sn_fac, 0.28, 0.72, 0.0, 1.0, loc=(200, 360))
    slush_col = b.mix("RGBA", slush_mask, inp.outputs["Albedo"], (0.0723, 0.0976, 0.1470, 1.0), loc=(400, 160))
    b.link(b.mix("RGBA", snow_core, slush_col, (0.455, 0.515, 0.835, 1.0), loc=(600, 200)), out.inputs["Albedo"])
    r_slush = b.mix("FLOAT", slush_mask, inp.outputs["Roughness"], 0.08, loc=(400, -40))
    b.link(b.mix("FLOAT", snow_core, r_slush, 0.78, loc=(600, -40)), out.inputs["Roughness"])
    b.link(b.mix("FLOAT", snow_core, inp.outputs["Metallic"], 0.0, loc=(600, -220)), out.inputs["Metallic"])
    b.link(snow_core, out.inputs["Snow Factor"])
    return group


def _load_cached_lightmap_image(
    src_path: str,
    max_size: int,
    ext: str,
    file_format: str,
    colorspace: str,
    *,
    half_precision: bool = False,
):
    import bpy

    if not src_path:
        return None
    src = Path(src_path)
    if not src.is_file():
        return None

    def _finish(img):
        if half_precision and hasattr(img, "use_half_precision"):
            img.use_half_precision = True
        try:
            img.colorspace_settings.name = colorspace
        except TypeError:
            pass
        return img

    target = src
    if max_size > 0:
        cached = src.with_name(f"{src.stem}_{max_size}.{ext}")
        if cached.is_file() and cached.stat().st_size > 0:
            target = cached
        else:
            raw_img = bpy.data.images.load(str(src), check_existing=False)
            w, h = int(raw_img.size[0]), int(raw_img.size[1])
            if max(w, h) > max_size:
                scale = float(max_size) / float(max(w, h))
                raw_img.scale(max(64, int(round(w * scale))), max(64, int(round(h * scale))))
                raw_img.file_format = file_format
                raw_img.filepath_raw = str(cached)
                raw_img.save()
                bpy.data.images.remove(raw_img)
                if cached.is_file() and cached.stat().st_size > 0:
                    target = cached
            else:
                return _finish(raw_img)
    return _finish(bpy.data.images.load(str(target), check_existing=True))


def _load_lightmap_exr(lightmap_dc_exr: str, max_size: int = 0):
    img = _load_cached_lightmap_image(
        lightmap_dc_exr, max_size, "exr", "OPEN_EXR", "Linear Rec.709", half_precision=True
    )
    return (None, (0, 0)) if img is None else (img, (int(img.size[0]), int(img.size[1])))


def _load_lightmap_lum_png(lightmap_lum_png: str, max_size: int = 0):
    return _load_cached_lightmap_image(lightmap_lum_png, max_size, "png", "PNG", "Non-Color")


def _create_source2_baked_sh2_group(ctrl_group, *, has_lum: bool = True):
    group, exists = _new_node_group(
        "Dolly | Source 2 BakedSH2" if has_lum else "Dolly | Source 2 BakedSH2 (DC)",
        inputs=(
            ("Albedo", "NodeSocketColor", (0.5, 0.5, 0.5, 1.0)), ("Roughness", "NodeSocketFloat", 0.5),
            ("Metallic", "NodeSocketFloat", 0.0), ("Normal", "NodeSocketVector", (0.0, 0.0, 0.0)),
            ("SH2 DC", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0)), ("SH2 LUM", "NodeSocketColor", (0.5, 0.5, 1.0, 1.0)),
            ("Orig Emission", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0)), ("Orig Emission Strength", "NodeSocketFloat", 0.0),
        ),
        outputs=(("Base Color", "NodeSocketColor"), ("Emission Color", "NodeSocketColor"), ("Emission Strength", "NodeSocketFloat")),
    )
    if exists:
        return group
    b = _NB(group)
    inp, out = b.node("NodeGroupInput", (-1320, 0)), b.node("NodeGroupOutput", (1380, 0))
    ctrl = b.group(ctrl_group, (-1040, -520))
    geom = b.node("ShaderNodeNewGeometry", (-1040, -180))
    nrm_sock = _select_normal_or_geom(b, inp.outputs["Normal"], geom, x=-860, y=-120, normalize=False)

    if has_lum:
        sub1 = b.v("SUBTRACT", b.v("SCALE", inp.outputs["SH2 LUM"], 2.0, loc=(-860, -380)),
                   (1.0, 1.0, 1.0), loc=(-680, -380))
        sep_l = b.node("ShaderNodeSeparateXYZ", (-500, -380), inputs={0: sub1})
        comb_dir = b.node("ShaderNodeCombineXYZ", (-160, -380), inputs={
            "X": b.m("MULTIPLY", sep_l.outputs["X"], -1.0, loc=(-320, -340)),
            "Y": sep_l.outputs["Z"], "Z": sep_l.outputs["Y"],
        })
        ndot = b.v("DOT_PRODUCT", comb_dir.outputs["Vector"], nrm_sock, loc=(20, -340))
        sh_cl = b.m("MAXIMUM", b.m("MULTIPLY_ADD", ndot, 0.5641896, 0.2820948, loc=(180, -340)), 0.04, loc=(340, -340))
        irrad_scale = b.m("MULTIPLY", sh_cl, ctrl.outputs["Baked Gain"], loc=(500, -340))
    else:
        irrad_scale = b.m("MULTIPLY", 0.2820948, ctrl.outputs["Baked Gain"], loc=(500, -340))

    irrad = b.v("SCALE", inp.outputs["SH2 DC"], irrad_scale, loc=(660, -240))
    one_m, sh2_w = _wire_energy_split_weights(b, inp, rm_scale=0.65, x0=180, y0=-560)
    irrad_d = b.v("SCALE", irrad, sh2_w, loc=(820, -280))
    albedo_mul = b.mix("RGBA", 1.0, inp.outputs["Albedo"], irrad_d, loc=(980, -220), blend="MULTIPLY")

    sep_dc = b.node("ShaderNodeSeparateColor", (-860, 220), inputs={"Color": inp.outputs["SH2 DC"]})
    dc_max = b.m("MAXIMUM", b.m("MAXIMUM", sep_dc.outputs["Red"], sep_dc.outputs["Green"], loc=(-680, 220)),
                 sep_dc.outputs["Blue"], loc=(-500, 220))
    dc_valid = b.map_range(dc_max, 0.004, 0.028, 0.0, 1.0, loc=(-320, 220))
    eff_mix_0 = b.m("MULTIPLY", ctrl.outputs["Baked Mix"], dc_valid, loc=(500, 180), clamp=True)
    eff_mix = b.m("MULTIPLY", eff_mix_0, one_m, loc=(660, 180), clamp=True)
    dc_atten = b.map_range(dc_max, 0.04, 0.28, -0.52, -0.74, loc=(660, 340))
    live_diff = b.m("MULTIPLY_ADD", eff_mix, dc_atten, 1.0, loc=(820, 180), clamp=True)
    live_f0 = b.mix("FLOAT", inp.outputs["Metallic"], live_diff, 1.0, loc=(980, 180))
    b.link(b.v("SCALE", inp.outputs["Albedo"], live_f0, loc=(1160, 180)), out.inputs["Base Color"])

    # Preserves exact link chain: Emission Color -> Add -> Scale(vis_gate) -> Scale(eff_mix_0).
    baked_em_raw = b.v("SCALE", albedo_mul, eff_mix_0, loc=(940, -400))
    lp = b.node("ShaderNodeLightPath", (760, -720))
    lp_diff_s = b.m("MULTIPLY", b.m("MULTIPLY", lp.outputs["Is Diffuse Ray"],
                                    b.m("LESS_THAN", lp.outputs["Diffuse Depth"], 1.5, loc=(860, -820)),
                                    loc=(940, -820)), 0.25, loc=(1020, -820))
    lp_vis = b.m("MAXIMUM", lp.outputs["Is Camera Ray"],
                 b.m("MAXIMUM", lp.outputs["Is Glossy Ray"], lp_diff_s, loc=(960, -740)), loc=(1040, -680))
    baked_em = b.v("SCALE", baked_em_raw, lp_vis, loc=(1060, -400))
    orig_em = b.v("SCALE", inp.outputs["Orig Emission"], inp.outputs["Orig Emission Strength"], loc=(1000, -580))
    b.link(b.v("ADD", baked_em, orig_em, loc=(1180, -440)), out.inputs["Emission Color"])
    b.link(b.val(1.0, (1180, -620)).outputs[0], out.inputs["Emission Strength"])
    return group


def _snap_floating_overlays_to_walls(scene, map_col) -> int:
    import bpy
    from mathutils import Vector

    overlay_objs = []
    for obj in list(map_col.all_objects):
        if obj.type != "MESH" or not obj.data or not obj.material_slots or len(obj.data.vertices) == 0:
            continue
        is_ov = False
        for s in obj.material_slots:
            mat = s.material
            if mat is None:
                continue
            v = mat.get("vmat") if hasattr(mat, "get") else None
            sh = ""
            if isinstance(v, dict) or hasattr(v, "to_dict"):
                vd = v.to_dict() if hasattr(v, "to_dict") else dict(v)
                sh = str(vd.get("ShaderName", "")).casefold()
            ml = mat.name.casefold()
            if "overlay" in sh or "decal" in sh or "graffiti" in ml:
                is_ov = True
                break
        if is_ov:
            overlay_objs.append(obj)

    if not overlay_objs:
        return 0

    prev_hidden = [o.hide_viewport for o in overlay_objs]
    for o in overlay_objs:
        o.hide_viewport = True
    bpy.context.view_layer.update()
    depsgraph = bpy.context.evaluated_depsgraph_get()

    snapped_meshes = 0
    for obj in overlay_objs:
        me = obj.data
        mw = obj.matrix_world
        inv_mw = mw.inverted()
        rot_3 = mw.to_3x3()
        hits_per_v: list[tuple[int, float, Vector, Vector]] = []
        missed_v: list[tuple[int, Vector, Vector]] = []
        for idx_v, v in enumerate(me.vertices):
            wn = rot_3 @ v.normal
            if wn.length < 1e-4:
                continue
            wn.normalize()
            wp = mw @ v.co
            ok, loc, hit_nrm, _fi, hit_obj, _mat = scene.ray_cast(
                depsgraph, wp + wn * 0.02, -wn, distance=0.55
            )
            if ok and hit_obj is not None:
                dist = (loc - wp).length
                if 0.015 <= dist <= 0.52:
                    hn = hit_nrm.normalized() if hit_nrm.length > 1e-4 else wn
                    if hn.dot(wn) < 0.0:
                        hn = -hn
                    hits_per_v.append((idx_v, dist, loc, hn))
            else:
                missed_v.append((idx_v, wp, wn))
        if not hits_per_v:
            continue
        for idx_v, _dist, loc, hn in hits_per_v:
            me.vertices[idx_v].co = inv_mw @ (loc + hn * 0.004)
        # Vertices overhanging an archway/doorway inherit the mesh's median wall-snap offset so flat
        # graffiti quads stay flush and never slant across cutouts!
        if missed_v:
            dists_sorted = sorted(h[1] for h in hits_per_v)
            med_dist = dists_sorted[len(dists_sorted) // 2]
            shift = max(0.0, med_dist - 0.004)
            for idx_v, wp, wn in missed_v:
                me.vertices[idx_v].co = inv_mw @ (wp - wn * shift)
        me.update()
        snapped_meshes += 1

    for o, was_h in zip(overlay_objs, prev_hidden):
        o.hide_viewport = was_h
    bpy.context.view_layer.update()
    return snapped_meshes


def _verify_indoor_probe_sky_occlusion(
    scene,
    map_col,
    is_indoor_shot: bool,
    *,
    world_dir: Path | None = None,
) -> bool:
    import bpy
    from mathutils import Vector

    if not is_indoor_shot or scene.camera is None:
        return is_indoor_shot

    cam_pos = scene.camera.matrix_world.translation
    if world_dir is not None:
        for cand_res in (1024, 512):
            h_png = world_dir / f"snow_skyheight_{cand_res}.png"
            h_json = world_dir / f"snow_skyheight_{cand_res}.json"
            if h_png.is_file() and h_json.is_file():
                try:
                    import numpy as np

                    meta = json.loads(h_json.read_text(encoding="utf-8"))
                    u = (float(cam_pos.x) - float(meta["x0"])) / max(1e-4, float(meta["dx"]))
                    v = (float(cam_pos.y) - float(meta["y0"])) / max(1e-4, float(meta["dy"]))
                    if 0.0 <= u <= 1.0 and 0.0 <= v <= 1.0:
                        tmp_h = bpy.data.images.load(str(h_png), check_existing=False)
                        try:
                            try:
                                tmp_h.colorspace_settings.name = "Non-Color"
                            except TypeError:
                                pass
                            rw, rh = int(tmp_h.size[0]), int(tmp_h.size[1])
                            if rw > 0 and rh > 0:
                                px = np.empty(rw * rh * 4, dtype=np.float32)
                                tmp_h.pixels.foreach_get(px)
                                ix = max(0, min(rw - 1, int(u * rw)))
                                iy = max(0, min(rh - 1, int(v * rh)))
                                sky_z = float(meta["z0"]) + float(px[(iy * rw + ix) * 4]) * float(meta["dz"])
                                if (sky_z - float(cam_pos.z)) > 2.0:
                                    return True
                        finally:
                            bpy.data.images.remove(tmp_h)
                except Exception:
                    pass
                break

    skip_tokens = (
        "overlay", "decal", "glass", "parallax", "sky", "wire", "cable",
        "foliage", "leaf", "leaves", "tree", "shrub", "bush", "stringlight", "zipline",
    )
    hidden = []
    for o in list(map_col.all_objects):
        if o.type != "MESH" or not o.data or o.hide_viewport:
            continue
        nm = o.name.casefold()
        ms = " ".join(s.material.name.casefold() for s in o.material_slots if s.material is not None)
        if any(t in nm or t in ms for t in skip_tokens):
            o.hide_viewport = True
            hidden.append(o)

    bpy.context.view_layer.update()
    dg = bpy.context.evaluated_depsgraph_get()
    dirs = (
        Vector((0.0, 0.0, 1.0)),
        Vector((0.20, 0.0, 0.98)).normalized(),
        Vector((-0.20, 0.0, 0.98)).normalized(),
        Vector((0.0, 0.20, 0.98)).normalized(),
        Vector((0.0, -0.20, 0.98)).normalized(),
    )
    zenith_open = False
    open_sky_hits = 0
    try:
        for i_d, d in enumerate(dirs):
            ok, _loc, _nrm, _fi, _ho, _mat = scene.ray_cast(dg, cam_pos + d * 0.25, d, distance=160.0)
            if not ok:
                if i_d == 0:
                    zenith_open = True
                open_sky_hits += 1
    finally:
        for o in hidden:
            o.hide_viewport = False
        bpy.context.view_layer.update()

    # Require ALL 5 upward rays (zenith + 11.5 deg cone) to see open sky with zero roof hits so
    # roofed underpasses with frustum-culled overhead decks (like Secret Shop) stay strictly indoor.
    if not zenith_open or open_sky_hits < 5:
        return True

    world = scene.world
    if world is not None and world.use_nodes and world.node_tree:
        nt = world.node_tree
        bg_ibl = next((n for n in nt.nodes if n.type == "BACKGROUND" and n.label == "Sky Diffuse IBL"), None)
        bg_glossy = next((n for n in nt.nodes if n.type == "BACKGROUND" and n.label == "Sky Glossy Reflection"), None)
        bg_cam = next((n for n in nt.nodes if n.type == "BACKGROUND" and n.label == "Visible Skybox"), None)
        if bg_cam is not None and bg_cam.inputs["Color"].is_linked:
            sky_sock = bg_cam.inputs["Color"].links[0].from_socket
            if bg_ibl is not None:
                nt.links.new(sky_sock, bg_ibl.inputs["Color"])
                bg_ibl.inputs["Strength"].default_value = 0.85
                scene["dolly_sky_strength"] = 0.85
            if bg_glossy is not None:
                nt.links.new(sky_sock, bg_glossy.inputs["Color"])
                bg_glossy.inputs["Strength"].default_value = 1.95
                scene["dolly_sky_glossy_strength"] = 1.95
    return False


def _create_local_light_probe_group(ctrl_group):
    group, exists = _new_node_group(
        "Dolly | Local Light Probe",
        inputs=(
            ("Albedo", "NodeSocketColor", (0.5, 0.5, 0.5, 1.0)), ("Metallic", "NodeSocketFloat", 0.0),
            ("Roughness", "NodeSocketFloat", 0.5), ("Probe DC", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0)),
            ("Orig Emission", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0)), ("Orig Emission Strength", "NodeSocketFloat", 0.0),
        ),
        outputs=(("Base Color", "NodeSocketColor"), ("Emission Color", "NodeSocketColor"), ("Emission Strength", "NodeSocketFloat")),
    )
    if exists:
        return group
    b = _NB(group)
    inp, out = b.node("NodeGroupInput", (-920, 0)), b.node("NodeGroupOutput", (860, 0))
    ctrl = b.group(ctrl_group, (-680, -300))
    one_m, sh2_w = _wire_energy_split_weights(b, inp, rm_scale=0.55, x0=-620, y0=-320)
    w2 = b.m("MULTIPLY", b.m("MULTIPLY", b.m("MULTIPLY", ctrl.outputs["Baked Gain"], 0.2820948 * 1.50, loc=(-420, -340)),
                             sh2_w, loc=(-220, -260)), ctrl.outputs["Baked Mix"], loc=(-40, -260))
    alb_mul = b.mix("RGBA", 1.0, inp.outputs["Albedo"], b.v("SCALE", inp.outputs["Probe DC"], w2, loc=(160, -220)),
                    loc=(360, -180), blend="MULTIPLY")
    orig_em = b.v("SCALE", inp.outputs["Orig Emission"], inp.outputs["Orig Emission Strength"], loc=(360, -380))
    lp = b.node("ShaderNodeLightPath", (220, -560))
    probe_em = b.v("SCALE", alb_mul, b.m("MAXIMUM", lp.outputs["Is Camera Ray"], lp.outputs["Is Glossy Ray"], loc=(360, -560)),
                   loc=(470, -180))
    b.link(b.v("ADD", probe_em, orig_em, loc=(580, -240)), out.inputs["Emission Color"])
    live_s = b.m("MULTIPLY_ADD", b.m("MULTIPLY", ctrl.outputs["Baked Mix"], one_m, loc=(-40, 140)),
                 -0.55, 1.0, loc=(160, 140), clamp=True)
    b.link(b.v("SCALE", inp.outputs["Albedo"], b.mix("FLOAT", inp.outputs["Metallic"], live_s, 1.0, loc=(360, 140)),
               loc=(580, 140)), out.inputs["Base Color"])
    b.link(b.val(1.0, (580, -420)).outputs[0], out.inputs["Emission Strength"])
    return group


def _get_or_load_dc_pix(dc_img=None, *, lightmap_dc_exr: str = "", dc_pix_cache: dict | None = None):
    """Return cached (dc_pix_rgb[H,W,3], w, h) for the SH2 DC lightmap, reading via foreach_get at most once."""
    import bpy
    import numpy as np

    if dc_pix_cache is not None and "dc_pix" in dc_pix_cache:
        return dc_pix_cache["dc_pix"]

    loaded_temp = False
    img = dc_img
    if img is None:
        img = next(
            (im for im in bpy.data.images if "sh2_dc" in im.name.casefold() and im.size[0] > 0),
            None,
        )
    if img is None and lightmap_dc_exr and Path(lightmap_dc_exr).is_file():
        try:
            img = bpy.data.images.load(str(lightmap_dc_exr), check_existing=False)
            loaded_temp = True
        except Exception:
            img = None
    if img is None or int(img.size[0]) <= 0 or int(img.size[1]) <= 0:
        return None
    try:
        w, h = int(img.size[0]), int(img.size[1])
        buf = np.empty(w * h * 4, dtype=np.float32)
        img.pixels.foreach_get(buf)
        rgb = np.ascontiguousarray(buf.reshape(h, w, 4)[:, :, :3])
        del buf
        if loaded_temp:
            bpy.data.images.remove(img)
            img = None
        entry = (rgb, w, h)
        if dc_pix_cache is not None:
            dc_pix_cache["dc_pix"] = entry
        return entry
    except Exception:
        if loaded_temp and img is not None:
            try:
                bpy.data.images.remove(img)
            except Exception:
                pass
        return None


def _apply_local_sh2_probes_to_unlightmapped(
    scene,
    map_col,
    dc_img,
    ctrl_group,
    snow_group,
    *,
    default_snow: float = 0.0,
    dc_pix_cache: dict | None = None,
) -> int:
    import bpy
    from mathutils import Vector
    import numpy as np

    loaded_dc = _get_or_load_dc_pix(dc_img, dc_pix_cache=dc_pix_cache)
    if loaded_dc is None:
        return 0
    dc_pix, w, h = loaded_dc

    probe_group = _create_local_light_probe_group(ctrl_group)
    skip_probe = ("glass", "parallax", "sky", "cosmic_veil", "water", "neon")

    unlm_objs = []
    for obj in list(map_col.all_objects):
        if obj.type != "MESH" or not obj.data or len(obj.data.polygons) == 0:
            continue
        if len(obj.data.uv_layers) >= 3:
            continue
        if not obj.material_slots or all(s.material is None for s in obj.material_slots):
            continue
        unlm_objs.append(obj)

    if not unlm_objs:
        return 0

    prev_hidden = [o.hide_viewport for o in unlm_objs]
    for o in unlm_objs:
        o.hide_viewport = True
    bpy.context.view_layer.update()
    dg = bpy.context.evaluated_depsgraph_get()

    inv_mats: dict[int, object] = {}

    def _sample_hit_dc(hit_obj, face_idx: int, hit_loc: Vector):
        if hit_obj is None or hit_obj.type != "MESH" or not hit_obj.data:
            return None
        me_h = hit_obj.data
        if len(me_h.uv_layers) < 3 or face_idx < 0 or face_idx >= len(me_h.polygons):
            return None
        poly = me_h.polygons[face_idx]
        ptr = hit_obj.as_pointer()
        inv_m = inv_mats.get(ptr)
        if inv_m is None:
            inv_m = hit_obj.matrix_world.inverted()
            inv_mats[ptr] = inv_m
        lp = inv_m @ hit_loc
        uv_layer = me_h.uv_layers[2].data
        u_sum, v_sum, w_sum = 0.0, 0.0, 0.0
        for li in poly.loop_indices:
            vi = me_h.loops[li].vertex_index
            dist = (me_h.vertices[vi].co - lp).length
            wt = 1.0 / max(dist, 1e-4)
            uv = uv_layer[li].uv
            u_sum += float(uv[0]) * wt
            v_sum += float(uv[1]) * wt
            w_sum += wt
        if w_sum <= 0.0:
            return None
        u = max(0.0, min(1.0, u_sum / w_sum))
        v = max(0.0, min(1.0, v_sum / w_sum))
        px = int(u * (w - 1))
        py = int(v * (h - 1))
        rgb = dc_pix[py, px]
        if float(rgb.max()) < 0.005:
            return None
        return (float(rgb[0]), float(rgb[1]), float(rgb[2]))

    probed_count = 0
    probed_mat_cache: dict[tuple[int, bool, bool], object] = {}
    cardinal_dirs = (
        Vector((0.0, 0.0, -1.0)),
        Vector((0.0, 0.0, 1.0)),
        Vector((1.0, 0.0, 0.0)),
        Vector((-1.0, 0.0, 0.0)),
        Vector((0.0, 1.0, 0.0)),
        Vector((0.0, -1.0, 0.0)),
    )

    try:
        for obj in unlm_objs:
            me = obj.data
            mw = obj.matrix_world
            rot3 = mw.to_3x3()
            n_polys = len(me.polygons)
            step = max(1, n_polys // 10)
            samples_rgb: list[tuple[float, float, float]] = []
            nz_sum = 0.0
            nz_cnt = 0
            for pi in range(0, n_polys, step):
                p = me.polygons[pi]
                wc = mw @ p.center
                wn = rot3 @ p.normal
                if wn.length > 1e-4:
                    wn.normalize()
                    nz_sum += float(wn.z)
                    nz_cnt += 1
                    ok, loc, _hn, fi, ho, _m = scene.ray_cast(dg, wc + wn * 0.04, -wn, distance=10.0)
                    if ok:
                        s_rgb = _sample_hit_dc(ho, fi, loc)
                        if s_rgb is not None:
                            samples_rgb.append(s_rgb)
                if len(samples_rgb) < 16:
                    for cd in cardinal_dirs:
                        ok, loc, _hn, fi, ho, _m = scene.ray_cast(dg, wc + Vector((0.0, 0.0, 0.08)), cd, distance=10.0)
                        if ok:
                            s_rgb = _sample_hit_dc(ho, fi, loc)
                            if s_rgb is not None:
                                samples_rgb.append(s_rgb)
                                if len(samples_rgb) >= 16:
                                    break

            mean_nz = (nz_sum / nz_cnt) if nz_cnt > 0 else 0.0
            probe_rgb = None
            if samples_rgb:
                arr = np.array(samples_rgb, dtype=np.float32)
                p75 = np.percentile(arr, 75.0, axis=0)
                probe_rgb = (
                    max(0.015, min(6.0, float(p75[0]))),
                    max(0.015, min(6.0, float(p75[1]))),
                    max(0.015, min(6.0, float(p75[2]))),
                    1.0,
                )

            if probe_rgb is not None:
                obj["dolly_probe_dc"] = (float(probe_rgb[0]), float(probe_rgb[1]), float(probe_rgb[2]))

            wired_any = False
            for slot in obj.material_slots:
                mat = slot.material
                if mat is None or not mat.use_nodes or not mat.node_tree:
                    continue
                if " | BakedSH2" in mat.name or " | LocalProbe" in mat.name:
                    continue
                ml = mat.name.casefold()
                vd_p = _read_vmat_dict(mat)
                if vrf_is_npr_vmat(vd_p) or mat.get("_dolly_npr_applied"):
                    continue
                sh_u = str(vd_p.get("ShaderName", "")).casefold()
                if any(tok in ml or tok in sh_u for tok in skip_probe):
                    continue

                is_overlay_u = ("overlay" in sh_u) or ("decal" in sh_u) or any(tok in ml for tok in ("sigil", "graffiti", "overlay", "road_paint"))
                is_ground_overlay = is_overlay_u and mean_nz > 0.70 and default_snow > 0.01
                has_probe = probe_rgb is not None
                if not is_ground_overlay and not has_probe:
                    continue

                cache_key = (mat.as_pointer(), bool(is_ground_overlay), bool(has_probe))
                cached_pmat = probed_mat_cache.get(cache_key)
                if cached_pmat is not None:
                    slot.material = cached_pmat
                    wired_any = True
                    continue

                pmat = mat.copy()
                pmat.name = mat.name + (" | LocalProbeSnow" if is_ground_overlay else " | LocalProbe")
                nt = pmat.node_tree
                bsdf = next((n for n in nt.nodes if n.type == "BSDF_PRINCIPLED"), None)
                if bsdf is None:
                    bpy.data.materials.remove(pmat)
                    continue
                b = _NB(nt)
                slot_wired = False
                if is_ground_overlay:
                    alpha_u = bsdf.inputs.get("Alpha")
                    if alpha_u is not None:
                        sn_ov = b.group(snow_group, (-140, -340), label="Dolly | Snow Overlay Fade")
                        fade_ma = b.m("MULTIPLY_ADD", sn_ov.outputs["Snow Factor"], -0.82, 1.0, loc=(80, -340), clamp=True)
                        a_src = alpha_u.links[0].from_socket if alpha_u.is_linked else float(alpha_u.default_value)
                        b.link(b.m("MULTIPLY", a_src, fade_ma, loc=(240, -340), clamp=True), alpha_u)
                        slot_wired = True

                if has_probe:
                    bc, met_in, rgh_in, em_col_in, em_str_in = (
                        bsdf.inputs.get(k) for k in ("Base Color", "Metallic", "Roughness", "Emission Color", "Emission Strength")
                    )
                    if bc is not None and em_col_in is not None and em_str_in is not None:
                        attr_dc = b.node("ShaderNodeAttribute", (-140, -140), label="Object SH2 Probe DC",
                                         props={"attribute_type": "OBJECT", "attribute_name": "dolly_probe_dc"})
                        pr_node = b.group(probe_group, (120, -120), name="Dolly | Local Light Probe",
                                          label="Dolly | Local Light Probe", width=220, inputs={"Probe DC": attr_dc.outputs["Color"]})
                        _forward_socket(nt, bc, pr_node.inputs["Albedo"], is_color=True)
                        _forward_socket(nt, met_in, pr_node.inputs["Metallic"])
                        _forward_socket(nt, rgh_in, pr_node.inputs["Roughness"])
                        _wire_orig_emission(nt, em_col_in, em_str_in, pr_node)
                        for src_k, dst_sk in (("Base Color", bc), ("Emission Color", em_col_in), ("Emission Strength", em_str_in)):
                            b.link(pr_node.outputs[src_k], dst_sk)
                        slot_wired = True

                if slot_wired:
                    probed_mat_cache[cache_key] = pmat
                    slot.material = pmat
                    wired_any = True
                else:
                    bpy.data.materials.remove(pmat)
            if wired_any:
                probed_count += 1
    finally:
        if dc_pix_cache is None:
            del dc_pix
        for o, was_h in zip(unlm_objs, prev_hidden):
            o.hide_viewport = was_h
        bpy.context.view_layer.update()

    return probed_count


def _apply_source2_baked_lightmaps(
    scene,
    map_col,
    lightmap_dc_exr: str,
    lightmap_lum_png: str = "",
    *,
    lightmap_max_size: int = 0,
    default_snow: float = 0.0,
    cam_spec: dict | None = None,
    world_dir: Path | None = None,
    dc_pix_cache: dict | None = None,
) -> tuple[int, list[int]]:
    """Wire Source 2 directional SH2 irradiance (DC + LUM) and sky-occluded winter snow onto map meshes."""
    import bpy

    if not lightmap_dc_exr or not Path(lightmap_dc_exr).is_file():
        return 0, [0, 0]
    dc_img, lm_res = _load_lightmap_exr(lightmap_dc_exr, max_size=lightmap_max_size)
    if dc_img is None:
        return 0, [0, 0]
    lum_img = _load_lightmap_lum_png(lightmap_lum_png, max_size=lightmap_max_size)

    ctrl_group = _create_baked_light_control_group(
        scene, default_mix=0.88, default_gain=1.50, default_snow=default_snow
    )
    sky_height_info = (
        _bake_snow_sky_heightmap(scene, map_col, cam_spec or {}, res=256, world_dir=world_dir)
        if default_snow > 0.01
        else None
    )
    snow_group = _create_winter_snow_group(ctrl_group, sky_height_info)
    sh2_group = _create_source2_baked_sh2_group(ctrl_group, has_lum=lum_img is not None)
    lm_mat_cache = {}
    applied_meshes = 0

    for obj in list(map_col.all_objects):
        if obj.type != "MESH" or not obj.data:
            continue
        if len(obj.data.uv_layers) < 3:
            continue
        lm_uv_name = obj.data.uv_layers[2].name
        mesh_wired = False
        all_foliage_slots = bool(obj.material_slots)
        for slot in obj.material_slots:
            mat = slot.material
            if mat is None or not mat.use_nodes or not mat.node_tree:
                all_foliage_slots = False
                continue
            mat_low = mat.name.casefold()
            vd_lm = _read_vmat_dict(mat)
            if vrf_is_npr_vmat(vd_lm) or mat.get("_dolly_npr_applied"):
                all_foliage_slots = False
                continue
            sh_low = str(vd_lm.get("ShaderName", "")).casefold()
            ip_lm = vd_lm["IntParams"] if isinstance(vd_lm.get("IntParams"), dict) else {}
            if any(tok in mat_low for tok in ("overlay", "decal", "glass", "parallax", "sky")) or any(
                tok in sh_low for tok in ("overlay", "decal", "parallax", "cosmic_veil", "sky")
            ):
                all_foliage_slots = False
                continue
            is_alpha_tested = bool(ip_lm.get("F_ALPHA_TEST"))
            is_foliage_mat = is_alpha_tested or any(
                tok in mat_low for tok in ("foliage", "leaf", "leaves", "fir_", "mistletoe", "stringlight", "berry", "berries")
            )
            if not is_foliage_mat:
                all_foliage_slots = False
            key = (mat.as_pointer(), lm_uv_name)
            if key in lm_mat_cache:
                slot.material = lm_mat_cache[key]
                mesh_wired = True
                continue

            nt_src = mat.node_tree
            bsdf_src = next((n for n in nt_src.nodes if n.type == "BSDF_PRINCIPLED"), None)
            out_src = next((n for n in nt_src.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output), None)
            if bsdf_src is None or out_src is None:
                continue
            alpha_in = bsdf_src.inputs.get("Alpha")
            has_alpha = alpha_in is not None and (alpha_in.is_linked or float(alpha_in.default_value) < 0.99)
            if has_alpha and not is_alpha_tested:
                continue

            lm_mat = mat.copy()
            lm_mat.name = mat.name + " | BakedSH2"
            nt = lm_mat.node_tree
            bsdf, out_node = nt.nodes[bsdf_src.name], nt.nodes[out_src.name]
            if not out_node.inputs["Surface"].is_linked:
                continue
            b = _NB(nt)

            uv_node = b.node("ShaderNodeUVMap", (-740, -440), props={"uv_map": lm_uv_name})
            lm_props = {"interpolation": "Linear", "extension": "EXTEND"}
            dc_tex = b.node("ShaderNodeTexImage", (-500, -340), name="Dolly | Lightmap SH2 DC",
                            props={**lm_props, "image": dc_img}, inputs={"Vector": uv_node.outputs["UV"]})
            lum_tex = (
                b.node("ShaderNodeTexImage", (-500, -600), name="Dolly | Lightmap SH2 LUM",
                       props={**lm_props, "image": lum_img}, inputs={"Vector": uv_node.outputs["UV"]})
                if lum_img is not None else None
            )

            # Skip snow on alpha-tested foliage/garlands so wreaths stay crisp pine green.
            bc, r_in, met_in, nrm_in = (bsdf.inputs.get(k) for k in ("Base Color", "Roughness", "Metallic", "Normal"))
            if not is_foliage_mat:
                snow_node = b.group(snow_group, (-160, -140), label="Dolly | Winter Snow")
                if bc is not None:
                    _forward_socket(nt, bc, snow_node.inputs["Albedo"], is_color=True)
                else:
                    snow_node.inputs["Albedo"].default_value = (0.5, 0.5, 0.5, 1.0)
                for sk_in, sk_name in ((r_in, "Roughness"), (met_in, "Metallic")):
                    if sk_in is not None:
                        _forward_socket(nt, sk_in, snow_node.inputs[sk_name])
                        b.link(snow_node.outputs[sk_name], sk_in)
                snow_alb_sock, rough_snow_sock, met_snow_sock = (
                    snow_node.outputs["Albedo"], snow_node.outputs["Roughness"], snow_node.outputs["Metallic"]
                )
            else:
                snow_alb_sock = bc.links[0].from_socket if (bc is not None and bc.is_linked) else None
                rough_snow_sock = r_in.links[0].from_socket if (r_in is not None and r_in.is_linked) else None
                met_snow_sock = met_in.links[0].from_socket if (met_in is not None and met_in.is_linked) else None

            sh2_inputs = {"SH2 DC": dc_tex.outputs["Color"]}
            if lum_tex is not None:
                sh2_inputs["SH2 LUM"] = lum_tex.outputs["Color"]
            if nrm_in is not None and nrm_in.is_linked:
                sh2_inputs["Normal"] = nrm_in.links[0].from_socket
            sh2_node = b.group(sh2_group, (120, -340), name="Dolly | Source 2 BakedSH2",
                               label="Dolly | Source 2 BakedSH2", width=230, inputs=sh2_inputs)
            for sock_out, orig_in, dst_k, is_col in (
                (snow_alb_sock, bc, "Albedo", True),
                (rough_snow_sock, r_in, "Roughness", False),
                (met_snow_sock, met_in, "Metallic", False),
            ):
                if sock_out is not None:
                    b.link(sock_out, sh2_node.inputs[dst_k])
                elif orig_in is not None:
                    sh2_node.inputs[dst_k].default_value = tuple(orig_in.default_value) if is_col else float(orig_in.default_value)

            em_col_in, em_str_in = bsdf.inputs.get("Emission Color"), bsdf.inputs.get("Emission Strength")
            if em_col_in is not None and em_str_in is not None:
                _wire_orig_emission(nt, em_col_in, em_str_in, sh2_node)
                if bc is not None:
                    b.link(sh2_node.outputs["Base Color"], bc)
                b.link(sh2_node.outputs["Emission Color"], em_col_in)
                b.link(sh2_node.outputs["Emission Strength"], em_str_in)
            elif bc is not None and snow_alb_sock is not None:
                b.link(snow_alb_sock, bc)

            lm_mat_cache[key] = lm_mat
            slot.material = lm_mat
            mesh_wired = True
        if mesh_wired:
            applied_meshes += 1
            if all_foliage_slots:
                # BakedSH2 foliage crowns already bake canopy occlusion into the lightmap;
                # disabling cast shadows prevents dark double-shadows on lightmapped streets.
                obj.visible_shadow = False

    if default_snow > 0.01:
        unlm_visited = set()
        skip_unlm = (
            "glass", "parallax", "sky", "cosmic_veil", "neon", "sign", "foliage", "leaf", "leaves",
            "wire", "cable", "water", "overlay", "decal", "sigil", "graffiti", "poster",
        )
        for obj in list(map_col.all_objects):
            if obj.type != "MESH" or not obj.data:
                continue
            for slot in obj.material_slots:
                mat = slot.material
                if mat is None or mat.as_pointer() in unlm_visited or " | BakedSH2" in mat.name:
                    continue
                unlm_visited.add(mat.as_pointer())
                if not mat.use_nodes or not mat.node_tree:
                    continue
                ml = mat.name.casefold()
                vd_u = _read_vmat_dict(mat)
                if vrf_is_npr_vmat(vd_u) or mat.get("_dolly_npr_applied"):
                    continue
                sh_u = str(vd_u.get("ShaderName", "")).casefold()
                if any(tok in ml or tok in sh_u for tok in skip_unlm):
                    continue
                nt = mat.node_tree
                bsdf = next((n for n in nt.nodes if n.type == "BSDF_PRINCIPLED"), None)
                if bsdf is None:
                    continue
                alpha_u = bsdf.inputs.get("Alpha")
                if alpha_u is not None and (alpha_u.is_linked or float(alpha_u.default_value) < 0.99):
                    continue
                em_str_in = bsdf.inputs.get("Emission Strength")
                if em_str_in is not None and float(em_str_in.default_value) > 0.05:
                    continue
                bc = bsdf.inputs.get("Base Color")
                if bc is None:
                    continue
                b = _NB(nt)
                sn = b.group(snow_group, (220, 120))
                for sk, sk_name, is_col in ((bc, "Albedo", True), (bsdf.inputs.get("Roughness"), "Roughness", False), (bsdf.inputs.get("Metallic"), "Metallic", False)):
                    if sk is not None:
                        _forward_socket(nt, sk, sn.inputs[sk_name], is_color=is_col)
                        b.link(sn.outputs[sk_name], sk)

    _apply_local_sh2_probes_to_unlightmapped(
        scene,
        map_col,
        dc_img,
        ctrl_group,
        snow_group,
        default_snow=default_snow,
        dc_pix_cache=dc_pix_cache,
    )

    return applied_meshes, [lm_res[0], lm_res[1]]


def _create_hero_specular_gate_group():
    group, exists = _new_node_group(
        "Dolly | Hero Specular Gate",
        inputs=(("Roughness", "NodeSocketFloat", 0.5),),
        outputs=(("Specular IOR Level", "NodeSocketFloat"),),
    )
    if exists:
        return group
    b = _NB(group)
    inp, out = b.node("NodeGroupInput", (-420, 0)), b.node("NodeGroupOutput", (420, 0))
    r_gate = b.m("MULTIPLY_ADD", b.m("SUBTRACT", inp.outputs["Roughness"], 0.9960784, loc=(-200, 0)),
                 -255.0, 1.0, loc=(0, 0), clamp=True)
    b.link(b.m("MULTIPLY", r_gate, 0.5, loc=(200, 0)), out.inputs["Specular IOR Level"])
    return group


def _create_hero_rim_controls_group(
    hero_name: str | None = None,
    *,
    rim_strength: float = 0.0,
    rim_falloff: float = 4.4,
    rim_wrap: float = 0.22,
    direct_rim_boost: float = 0.12,
    npr_sharpness: float = 0.45,
    shadow_softness: float = 0.30,
    shadow_lift: float = 0.94,
    env_tint: tuple[float, float, float] = (1.05, 0.96, 1.00),
):
    """Per-hero Rim & NPR master control card (9 sliders/colors in 2 frames)."""
    label = (str(hero_name).strip() if hero_name else "Hero") or "Hero"
    outputs = (
        ("Rim Color", "NodeSocketColor"), ("Rim Strength", "NodeSocketFloat"), ("Rim Falloff", "NodeSocketFloat"),
        ("Rim Wrap", "NodeSocketFloat"), ("Direct Rim Boost", "NodeSocketFloat"), ("NPR Sharpness", "NodeSocketFloat"),
        ("Shadow Softness", "NodeSocketFloat"), ("Shadow Lift", "NodeSocketFloat"), ("Environment Tint", "NodeSocketColor"),
    )
    group, exists = _new_node_group(f"Dolly | {label} Rim Controls", outputs=outputs)
    if exists:
        return group
    b = _NB(group)
    out = b.node("NodeGroupOutput", (380, 0))
    fr_rim = b.node("NodeFrame", (0, 0), label="1. Rim Light (Whole Character)",
                    props={"use_custom_color": True, "color": (0.18, 0.28, 0.38)})
    fr_npr = b.node("NodeFrame", (0, 0), label="2. Deadlock NPR Shading",
                    props={"use_custom_color": True, "color": (0.24, 0.22, 0.32)})
    specs = (
        ("RGB", "Rim Color", "Rim Color (Crisp Silhouette Default)", (0.96, 0.96, 0.98, 1.0), (-260, 340), fr_rim),
        ("VAL", "Rim Strength", "Rim Strength (0 = Off / No Fresnel, 0.22 = Rim)", rim_strength, (-260, 110), fr_rim),
        ("VAL", "Rim Falloff", "Rim Falloff (Lower = Wider, Higher = Tighter)", rim_falloff, (-260, -10), fr_rim),
        ("VAL", "Rim Wrap", "Rim Wrap (0 = Top Only, 0.22 = Deadlock, 1 = 360)", rim_wrap, (-260, -130), fr_rim),
        ("VAL", "Direct Rim Boost", "Direct Light Rim Kick", direct_rim_boost, (-260, -250), fr_rim),
        ("VAL", "NPR Sharpness", "NPR Sharpness (0 = Soft, 0.45 = Deadlock, 0.9 = Cel)", npr_sharpness, (40, 220), fr_npr),
        ("VAL", "Shadow Softness", "Cast Shadow Edge Softness", shadow_softness, (40, 100), fr_npr),
        ("VAL", "Shadow Lift", "NPR Exposure & Fill Strength", shadow_lift, (40, -20), fr_npr),
        ("RGB", "Environment Tint", "Environment Tint (Local Map SH2 Bounce)",
         (float(env_tint[0]), float(env_tint[1]), float(env_tint[2]), 1.0), (40, -240), fr_npr),
    )
    for kind, sname, lbl, dval, loc, parent in specs:
        if kind == "RGB":
            n = b.node("ShaderNodeRGB", loc, label=lbl, parent=parent)
            n.outputs[0].default_value = dval
        else:
            n = b.val(dval, loc, label=lbl, parent=parent, width=240)
        b.link(n.outputs[0], out.inputs[sname])
    return group


def _create_hero_colored_ao_group():
    """Clean-room Jimenez multi-bounce colored AO polynomial for stylized Deadlock hero crevices."""
    import bpy

    name = "Dolly | Hero Colored AO"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing
    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    group.interface.new_socket(name="Albedo", in_out="INPUT", socket_type="NodeSocketColor")
    ao_in = group.interface.new_socket(name="Material AO", in_out="INPUT", socket_type="NodeSocketFloat")
    ao_in.default_value = 1.0
    amt_in = group.interface.new_socket(name="AO Amount", in_out="INPUT", socket_type="NodeSocketFloat")
    amt_in.default_value = 0.60
    group.interface.new_socket(name="Color", in_out="OUTPUT", socket_type="NodeSocketColor")

    nodes, links = group.nodes, group.links
    inp = nodes.new("NodeGroupInput")
    inp.location = (-980, 0)
    out = nodes.new("NodeGroupOutput")
    out.location = (820, 0)
    _col_y: dict[int, float] = {}

    def _put(n, col: int):
        y = _col_y.get(col, 240.0)
        n.location = (-740 + col * 210, y)
        _col_y[col] = y - 160.0
        return n

    def _m(op, a, b=None, c=None, *, clamp=False, col: int = 0):
        return _shader_math(nodes, links, lambda n: _put(n, col), op, a, b, c, clamp=clamp)

    def _v(op, a, b=None, *, col: int = 2):
        return _shader_vmath(nodes, links, lambda n: _put(n, col), op, a, b, scalar_out=False)

    c = inp.outputs["Albedo"]
    a = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Material AO"], col=0), col=1)
    a2 = _m("MULTIPLY", a, a, col=1)
    a3 = _m("MULTIPLY", a2, a, col=1)

    t1 = _v("SCALE", _v("SUBTRACT", _v("SCALE", c, 2.0404, col=2), (0.3324, 0.3324, 0.3324), col=3), a3, col=4)
    t2 = _v("SCALE", _v("SUBTRACT", _v("SCALE", c, 4.7951, col=2), (0.6417, 0.6417, 0.6417), col=3), a2, col=4)
    t3 = _v("SCALE", _v("ADD", _v("SCALE", c, 2.7552, col=2), (0.6903, 0.6903, 0.6903), col=3), a, col=4)
    poly = _v("MINIMUM", (1.0, 1.0, 1.0), _v("MAXIMUM", (0.0, 0.0, 0.0), _v("ADD", _v("SUBTRACT", t1, t2, col=5), t3, col=5), col=5), col=5)

    ao_mix = _put(nodes.new("ShaderNodeMix"), 6)
    ao_mix.data_type = "RGBA"
    ao_mix.inputs[6].default_value = (1.0, 1.0, 1.0, 1.0)
    links.new(_m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["AO Amount"], col=0), col=1), ao_mix.inputs[0])
    links.new(poly, ao_mix.inputs[7])

    mul = _put(nodes.new("ShaderNodeMix"), 6)
    mul.data_type = "RGBA"
    mul.blend_type = "MULTIPLY"
    mul.inputs[0].default_value = 1.0
    links.new(c, mul.inputs[6])
    links.new(ao_mix.outputs[2], mul.inputs[7])
    links.new(mul.outputs[2], out.inputs["Color"])
    return group


def _create_hero_npr_rim_group():
    """Deadlock Hero NPR wrap-around Fresnel rim highlight (Cycles + EEVEE; zero DIVIDE nodes)."""
    group, exists = _new_node_group(
        "Dolly | Hero NPR Rim",
        inputs=(
            ("Base Color", "NodeSocketColor"), ("Normal", "NodeSocketVector"),
            ("Rim Color", "NodeSocketColor", (0.96, 0.96, 0.98, 1.0)),
            ("Strength", "NodeSocketFloat", 0.22, 0.0, 2.0), ("Falloff", "NodeSocketFloat", 4.4, 1.0, 6.0),
            ("Wrap", "NodeSocketFloat", 0.22, 0.0, 1.0), ("Material AO", "NodeSocketFloat", 1.0),
            ("Light Factor", "NodeSocketFloat", 1.0),
        ),
        outputs=(("Rim Color", "NodeSocketColor"),),
    )
    if exists:
        return group
    b = _NB(group)
    inp, out = b.node("NodeGroupInput", (-1040, 0)), b.node("NodeGroupOutput", (1180, 0))
    geom = b.node("ShaderNodeNewGeometry", (-820, 260))
    n_norm = _select_normal_or_geom(b, inp.outputs["Normal"], geom, x=-820, y=140, normalize=True)
    ndotv = b.m("MAXIMUM", b.v("DOT_PRODUCT", n_norm, geom.outputs["Incoming"], loc=(-20, 240)), 0.0, loc=(160, 240))
    inv_nv = b.m("SUBTRACT", 1.0, ndotv, loc=(340, 240), clamp=True)
    fac = b.m("POWER", inv_nv, b.m("MAXIMUM", inp.outputs["Falloff"], 1.0, loc=(340, 60)), loc=(520, 200))
    sep = b.node("ShaderNodeSeparateXYZ", (-20, -40), inputs={0: n_norm})
    up_map = b.map_range(sep.outputs["Z"], -0.85, 0.65, inp.outputs["Wrap"], 1.0, loc=(160, -80), interp="SMOOTHSTEP")
    ao_gate = b.m("MULTIPLY_ADD", inp.outputs["Material AO"], 0.75, 0.25, loc=(160, -320), clamp=True)
    for i, sock in enumerate((up_map, ao_gate, inp.outputs["Strength"], inp.outputs["Light Factor"])):
        fac = b.m("MULTIPLY", fac, sock, loc=(700, 220 - i * 120))
    rim_gain = b.m("MULTIPLY", fac, 0.24, loc=(880, 120))
    tint = b.mix("RGBA", 0.88, inp.outputs["Base Color"], inp.outputs["Rim Color"], loc=(700, -300))
    b.link(b.v("SCALE", tint, rim_gain, loc=(1020, 0)), out.inputs["Rim Color"])
    return group


def _has_blender53_light_nodes() -> bool:
    import bpy

    return all(
        hasattr(bpy.types, name)
        for name in (
            "ShaderNodeLightAccumulation",
            "ShaderNodeLightEvaluation",
            "ShaderNodeLightInfo",
            "ShaderNodeShadowRaycast",
        )
    )


def _create_hero_npr_eevee53_per_light_group(colored_ao_group, rim_group):
    """Blender 5.3 native per-light Deadlock Hero NPR shader group."""
    import bpy

    name = "Dolly | Deadlock Hero NPR"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing

    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    has_panels = hasattr(group.interface, "new_panel")
    p_rim = group.interface.new_panel("Rim Light", default_closed=False) if has_panels else None
    p_npr = group.interface.new_panel("Deadlock NPR Shading", default_closed=False) if has_panels else None
    p_surf = group.interface.new_panel("Surface Inputs", default_closed=True) if has_panels else None

    for sname, stype, dval, parent, *bounds in (
        ("Rim Color", "NodeSocketColor", (0.96, 0.96, 0.98, 1.0), p_rim),
        ("Rim Strength", "NodeSocketFloat", 0.22, p_rim, 0.0, 2.0),
        ("Rim Falloff", "NodeSocketFloat", 4.4, p_rim, 1.0, 6.0),
        ("Rim Wrap", "NodeSocketFloat", 0.22, p_rim, 0.0, 1.0),
        ("Direct Rim Boost", "NodeSocketFloat", 0.12, p_rim, 0.0, 1.5),
        ("NPR Sharpness", "NodeSocketFloat", 0.45, p_npr, 0.0, 0.92),
        ("Shadow Softness", "NodeSocketFloat", 0.30, p_npr, 0.0, 2.0),
        ("Shadow Lift", "NodeSocketFloat", 0.94, p_npr, 0.0, 1.5),
        ("Environment Tint", "NodeSocketColor", (1.05, 0.96, 1.00, 1.0), p_npr),
        ("Transmissive Color", "NodeSocketColor", (0.42, 0.16, 0.14, 1.0), p_npr),
        ("Transmissive Strength", "NodeSocketFloat", 0.0, p_npr, 0.0, 1.5),
        ("Base Color", "NodeSocketColor", (0.8, 0.8, 0.8, 1.0), p_surf),
        ("Normal", "NodeSocketVector", (0.0, 0.0, 0.0), p_surf),
        ("Roughness", "NodeSocketFloat", 0.5, p_surf, 0.0, 1.0),
        ("Metallic", "NodeSocketFloat", 0.0, p_surf, 0.0, 1.0),
        ("Material AO", "NodeSocketFloat", 1.0, p_surf, 0.0, 1.0),
        ("AO Amount", "NodeSocketFloat", 0.60, p_surf, 0.0, 1.0),
        ("Highlight Tint", "NodeSocketColor", (1.0, 1.0, 1.0, 1.0), p_surf),
        ("Alpha", "NodeSocketFloat", 1.0, p_surf, 0.0, 1.0),
        ("Emission Color", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0), p_surf),
        ("Emission Strength", "NodeSocketFloat", 0.0, p_surf, 0.0, 20.0),
    ):
        sk = group.interface.new_socket(name=sname, in_out="INPUT", socket_type=stype, **({"parent": parent} if parent is not None else {}))
        sk.default_value = dval
        if len(bounds) == 2:
            if hasattr(sk, "min_value"):
                sk.min_value = float(bounds[0])
            if hasattr(sk, "max_value"):
                sk.max_value = float(bounds[1])
    group.interface.new_socket(name="Shader", in_out="OUTPUT", socket_type="NodeSocketShader")

    nodes, links = group.nodes, group.links
    b = _NB(group)
    inp = b.node("NodeGroupInput", (-2100, 0))
    out = b.node("NodeGroupOutput", (2200, 0))
    fr_in, fr_lit, fr_sss, fr_spec, fr_rim, fr_amb = (
        b.node("NodeFrame", (0, 0), label=lbl, color=col)
        for lbl, col in (
            ("1. Normals, Roughness & Colored AO", (0.18, 0.22, 0.28)),
            ("2. Blender 5.3 Per-Light NPR & Shadows", (0.24, 0.20, 0.30)),
            ("3. Subsurface Shadow Terminator", (0.30, 0.18, 0.18)),
            ("4. Per-Light GGX Specular", (0.20, 0.26, 0.24)),
            ("5. Per-Light Soft White Rim", (0.16, 0.28, 0.38)),
            ("6. Ambient Fill, Wrap Rim & Output", (0.20, 0.22, 0.26)),
        )
    )

    _sec = [fr_in, -1720.0, 820.0, 0]

    def _set_sec(fr, x0: float, y0: float):
        _sec[0], _sec[1], _sec[2], _sec[3] = fr, x0, y0, 0

    def _next_loc():
        idx = _sec[3]
        _sec[3] = idx + 1
        return (_sec[1] + (idx // 5) * 210.0, _sec[2] - (idx % 5) * 175.0)

    def _place(n):
        n.location = _next_loc()
        n.parent = _sec[0]
        return n

    def _m(op, a, b_val=None, c=None, *, clamp=False):
        return _shader_math(nodes, links, _place, op, a, b_val, c, clamp=clamp)

    def _v(op, a, b_val=None):
        return _shader_vmath(nodes, links, _place, op, a, b_val)

    def _mix(dtype, fac, a, b_val):
        return b.mix(dtype, fac, a, b_val, _next_loc(), parent=_sec[0])

    def _mr(val, fmin, fmax, tmin=0.0, tmax=1.0):
        return b.map_range(val, fmin, fmax, tmin, tmax, _next_loc(), interp="SMOOTHSTEP", parent=_sec[0])

    _set_sec(fr_in, -1760.0, 820.0)
    geom = _place(nodes.new("ShaderNodeNewGeometry"))
    has_n = _m("GREATER_THAN", _v("LENGTH", inp.outputs["Normal"]), 0.001)
    n_unit = _v("NORMALIZE", _mix("VECTOR", has_n, geom.outputs["Normal"], inp.outputs["Normal"]))

    albedo_ao = b.group(colored_ao_group, _next_loc(), parent=_sec[0], inputs={
        "Albedo": inp.outputs["Base Color"], "Material AO": inp.outputs["Material AO"], "AO Amount": inp.outputs["AO Amount"],
    }).outputs["Color"]
    albedo_lit = _mix("RGBA", 0.22, inp.outputs["Base Color"], albedo_ao)

    rough = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Roughness"]))
    metal = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Metallic"]))
    ao_c = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Material AO"]))
    spec_gate = _m("ADD", _m("MULTIPLY", _m("SUBTRACT", rough, 0.9960784), -255.0), 1.0, clamp=True)
    diff_w = _m("SUBTRACT", 1.0, metal, clamp=True)
    total_diff_w = _m("MAXIMUM", diff_w, _m("MULTIPLY", metal, _m("MULTIPLY_ADD", rough, 0.22, 0.28)), clamp=True)

    _set_sec(fr_lit, -760.0, 960.0)
    ev_d = b.node("ShaderNodeLightEvaluation", _next_loc(), parent=_sec[0], props={"mode": "DIFFUSE"},
                  inputs={"Position": geom.outputs["Position"], "Normal": n_unit})
    ev_atten = b.node("ShaderNodeLightEvaluation", _next_loc(), parent=_sec[0], props={"mode": "DIFFUSE"},
                      inputs={"Position": geom.outputs["Position"], "Normal": ev_d.outputs["Direction"]})
    ev_g = b.node("ShaderNodeLightEvaluation", _next_loc(), parent=_sec[0], props={"mode": "GLOSSY"},
                  inputs={"Position": geom.outputs["Position"], "Normal": n_unit, "Roughness": rough})
    l_info = _place(nodes.new("ShaderNodeLightInfo"))
    shd = b.node("ShaderNodeShadowRaycast", _next_loc(), parent=_sec[0],
                 inputs={"Position": geom.outputs["Position"], "Softness": inp.outputs["Shadow Softness"]})
    sep_shd = b.node("ShaderNodeSeparateColor", _next_loc(), parent=_sec[0], inputs={"Color": shd.outputs["Color"]})
    shd_luma = _m(
        "ADD",
        _m("ADD", _m("MULTIPLY", sep_shd.outputs["Red"], 0.2126), _m("MULTIPLY", sep_shd.outputs["Green"], 0.7152)),
        _m("MULTIPLY", sep_shd.outputs["Blue"], 0.0722),
    )
    sharp = _m("MINIMUM", 0.94, _m("MAXIMUM", 0.0, inp.outputs["NPR Sharpness"]))
    shd_hw = _m("MAXIMUM", 0.04, _m("MULTIPLY", 0.45, _m("SUBTRACT", 1.0, sharp)))
    shd_crisp = _mr(shd_luma, _m("SUBTRACT", 0.50, shd_hw), _m("ADD", 0.50, shd_hw))

    ndotl = _v("DOT_PRODUCT", n_unit, ev_d.outputs["Direction"])
    ndotl_pos = _m("MAXIMUM", 0.0, ndotl)
    # MIT VRF lighting_npr.slang NprDirectDiffuse: wrap=0.8, norm=1/(2*0.8)=0.625, pbrBlend=0.25.
    npr_step_grp = _create_vrf_npr_step_group()
    wrapped_ndotl = _m("MULTIPLY_ADD", _m("ADD", ndotl_pos, VRF_NPR_DIRECT_LIGHT_WRAP - 1.0), 2.0, 0.5, clamp=True)
    stepped_n = b.group(npr_step_grp, _next_loc(), parent=_sec[0], inputs={
        "X": wrapped_ndotl, "Sharpness": sharp,
    }).outputs["Result"]
    npr_step_norm = _m("MULTIPLY", stepped_n, 1.0 / (2.0 * VRF_NPR_DIRECT_LIGHT_WRAP))
    npr_form = _mix("FLOAT", VRF_NPR_DIFFUSE_PBR_BLEND, npr_step_norm, ndotl_pos)

    light_rgb_pow = _v("SCALE", l_info.outputs["Color"], l_info.outputs["Power"])
    light_irrad = _v("SCALE", light_rgb_pow, ev_atten.outputs["Factor"])
    shd_floor = _mix("RGBA", _m("MULTIPLY", npr_form, shd_crisp), (0.10, 0.09, 0.10, 1.0), (0.34, 0.33, 0.32, 1.0))
    direct_diff_light = _v("SCALE", _v("MULTIPLY", light_irrad, shd_floor), total_diff_w)

    _set_sec(fr_sss, -760.0, -80.0)
    sss_bell = _m("MULTIPLY", 4.0, _m("MULTIPLY", npr_form, _m("SUBTRACT", 1.0, npr_form)))
    sss_w = _m("MULTIPLY", _m("MULTIPLY", sss_bell, inp.outputs["Transmissive Strength"]), _m("MULTIPLY", _m("MULTIPLY_ADD", shd_crisp, 0.70, 0.30), diff_w))
    direct_trans_light = _v("SCALE", light_irrad, sss_w)
    trans_tint_col = _v("MULTIPLY", albedo_ao, inp.outputs["Transmissive Color"])

    _set_sec(fr_spec, 160.0, -80.0)
    # MIT VRF citadel.slang GetSpecularColorCitadel: mix(0.04, albedo, metal) * saturate(Max3(albedo) * 25).
    vrf_spec_grp = _create_vrf_specular_color_group()
    f0 = b.group(vrf_spec_grp, _next_loc(), parent=_sec[0], inputs={
        "Albedo": albedo_lit, "Metalness": metal,
    }).outputs["Specular Color"]
    ndotv = _m("MAXIMUM", 0.0, _v("DOT_PRODUCT", n_unit, geom.outputs["Incoming"]))
    spec_ao = _m("ADD", _m("SUBTRACT", _m("POWER", _m("MAXIMUM", 0.001, _m("ADD", ndotv, ao_c)), _m("MAXIMUM", 0.01, _m("MULTIPLY", rough, rough))), 1.0), ao_c, clamp=True)
    spec_w = _m("MULTIPLY", _m("MULTIPLY", ev_g.outputs["Factor"], shd_crisp), _m("MULTIPLY", spec_gate, spec_ao))
    direct_spec_light = _v("MULTIPLY", _v("SCALE", light_rgb_pow, spec_w), inp.outputs["Highlight Tint"])

    _set_sec(fr_rim, 440.0, 960.0)
    rim_fresnel = _m("POWER", _m("SUBTRACT", 1.0, ndotv, clamp=True), _m("MAXIMUM", 1.0, inp.outputs["Rim Falloff"]))
    rim_dir = _mr(ndotl, -0.25, 0.40)
    ao_rim_gate = _m("MULTIPLY_ADD", ao_c, 0.75, 0.25, clamp=True)
    rim_w = _m(
        "MULTIPLY", _m("MULTIPLY", rim_fresnel, rim_dir),
        _m("MULTIPLY", _m("MULTIPLY", _m("MULTIPLY_ADD", shd_crisp, 0.75, 0.25), ao_rim_gate), _m("MULTIPLY", inp.outputs["Rim Strength"], inp.outputs["Direct Rim Boost"])),
    )
    direct_rim_light = _v("SCALE", light_irrad, rim_w)
    rim_tint = _mix("RGBA", 0.86, albedo_ao, inp.outputs["Rim Color"])

    acc = b.node("ShaderNodeLightAccumulation", (1280, 420), parent=fr_amb, inputs={
        "Diffuse Light": direct_diff_light, "Diffuse Color": albedo_lit,
        "Glossy Light": direct_spec_light, "Glossy Color": f0,
        "Transmission Light": direct_trans_light, "Transmission Color": trans_tint_col,
    })
    acc_rim = b.node("ShaderNodeLightAccumulation", (1280, 120), parent=fr_amb, inputs={
        "Diffuse Light": direct_rim_light, "Diffuse Color": rim_tint,
    })

    _set_sec(fr_amb, 1180.0, -240.0)
    l_npr = _v("NORMALIZE", _mix("VECTOR", 0.50, (0.20, -0.25, 0.94), geom.outputs["Incoming"]))
    hemi_f = _mr(_v("DOT_PRODUCT", n_unit, l_npr), -0.68, 0.72)
    hemi_col = _mix("RGBA", hemi_f, _v("MULTIPLY", (0.56, 0.52, 0.54), inp.outputs["Environment Tint"]), _v("MULTIPLY", (1.46, 1.38, 1.24), inp.outputs["Environment Tint"]))
    alb_lit_mix = _mix("RGBA", hemi_f, albedo_ao, albedo_lit)
    amb_diff_rgb = _v("SCALE", _v("MULTIPLY", alb_lit_mix, hemi_col), _m("MULTIPLY", inp.outputs["Shadow Lift"], total_diff_w))

    sky_rim = b.group(rim_group, _next_loc(), parent=_sec[0], inputs={
        "Base Color": albedo_ao, "Normal": n_unit, "Rim Color": inp.outputs["Rim Color"],
        "Strength": inp.outputs["Rim Strength"], "Falloff": inp.outputs["Rim Falloff"],
        "Wrap": inp.outputs["Rim Wrap"], "Material AO": ao_c, "Light Factor": 0.92,
    })
    refl_sep = b.node("ShaderNodeSeparateXYZ", _next_loc(), parent=_sec[0], inputs={0: _v("REFLECT", _v("SCALE", geom.outputs["Incoming"], -1.0), n_unit)})
    refl_f = _mr(refl_sep.outputs["Z"], -0.35, 0.70, 0.28, 1.65)
    met_ibl_w = _m("MULTIPLY", _m("MULTIPLY", metal, _m("MULTIPLY_ADD", rough, -0.62, 1.0, clamp=True)), _m("MULTIPLY", refl_f, _m("MULTIPLY", ao_c, 0.72)))
    met_ibl_rgb = _v("SCALE", _v("MULTIPLY", f0, inp.outputs["Environment Tint"]), met_ibl_w)

    em_out = _v("SCALE", inp.outputs["Emission Color"], inp.outputs["Emission Strength"])
    amb_total_rgb = _v("ADD", _v("ADD", _v("ADD", amb_diff_rgb, met_ibl_rgb), sky_rim.outputs["Rim Color"]), em_out)

    amb_em = b.node("ShaderNodeEmission", (1560, -160), parent=fr_amb, inputs={"Color": amb_total_rgb, "Strength": 1.0})
    add_direct = b.node("ShaderNodeAddShader", (1560, 260), parent=fr_amb, inputs={0: acc.outputs["Shader"], 1: acc_rim.outputs["Shader"]})
    add_sh = b.node("ShaderNodeAddShader", (1760, 120), parent=fr_amb, inputs={0: add_direct.outputs["Shader"], 1: amb_em.outputs["Emission"]})
    trans_sh = b.node("ShaderNodeBsdfTransparent", (1760, -80), parent=fr_amb)
    mix_alpha = b.node("ShaderNodeMixShader", (1960, 40), parent=fr_amb, inputs={"Fac": inp.outputs["Alpha"], 1: trans_sh.outputs["BSDF"], 2: add_sh.outputs["Shader"]})
    b.link(mix_alpha.outputs["Shader"], out.inputs["Shader"])
    return group


def _create_hero_npr_eevee_group(colored_ao_group, rim_group):
    """Clean-room MIT Deadlock Hero NPR shader group for Blender EEVEE (5.3 native or 4.2-5.2 fallback)."""
    if _has_blender53_light_nodes():
        return _create_hero_npr_eevee53_per_light_group(colored_ao_group, rim_group)
    import bpy

    name = "Dolly | Deadlock Hero NPR"
    existing = bpy.data.node_groups.get(name)
    if existing is not None:
        return existing

    group = bpy.data.node_groups.new(name, "ShaderNodeTree")
    for sname, stype, dval in (
        ("Base Color", "NodeSocketColor", (0.8, 0.8, 0.8, 1.0)),
        ("Normal", "NodeSocketVector", (0.0, 0.0, 0.0)),
        ("Roughness", "NodeSocketFloat", 0.5),
        ("Metallic", "NodeSocketFloat", 0.0),
        ("Material AO", "NodeSocketFloat", 1.0),
        ("AO Amount", "NodeSocketFloat", 0.60),
        ("Alpha", "NodeSocketFloat", 1.0),
        ("Emission Color", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0)),
        ("Emission Strength", "NodeSocketFloat", 0.0),
        ("NPR Sharpness", "NodeSocketFloat", 0.32),
        ("Shadow Lift", "NodeSocketFloat", 0.46),
        ("Rim Strength", "NodeSocketFloat", 0.88),
        ("Rim Falloff", "NodeSocketFloat", 1.80),
    ):
        sk = group.interface.new_socket(name=sname, in_out="INPUT", socket_type=stype)
        sk.default_value = dval
    group.interface.new_socket(name="Shader", in_out="OUTPUT", socket_type="NodeSocketShader")

    nodes, links = group.nodes, group.links
    inp = nodes.new("NodeGroupInput")
    inp.location = (-1200, 0)
    out = nodes.new("NodeGroupOutput")
    out.location = (1200, 0)

    def _m(op, a, b=None, c=None, *, clamp=False):
        return _shader_math(nodes, links, None, op, a, b, c, clamp=clamp)

    def _v(op, a, b=None):
        return _shader_vmath(nodes, links, None, op, a, b)

    geom = nodes.new("ShaderNodeNewGeometry")
    has_n = _m("GREATER_THAN", _v("LENGTH", inp.outputs["Normal"]), 0.001)
    n_sel = nodes.new("ShaderNodeMix")
    n_sel.data_type = "VECTOR"
    links.new(has_n, n_sel.inputs["Factor"])
    links.new(geom.outputs["Normal"], n_sel.inputs["A"])
    links.new(inp.outputs["Normal"], n_sel.inputs["B"])
    n_unit = _v("NORMALIZE", n_sel.outputs["Result"])

    cao = nodes.new("ShaderNodeGroup")
    cao.node_tree = colored_ao_group
    links.new(inp.outputs["Base Color"], cao.inputs["Albedo"])
    links.new(inp.outputs["Material AO"], cao.inputs["Material AO"])
    links.new(inp.outputs["AO Amount"], cao.inputs["AO Amount"])
    albedo_ao = cao.outputs["Color"]

    diff_bsdf = nodes.new("ShaderNodeBsdfDiffuse")
    diff_bsdf.inputs["Color"].default_value = (1.0, 1.0, 1.0, 1.0)
    links.new(n_unit, diff_bsdf.inputs["Normal"])
    diff_rgb = nodes.new("ShaderNodeShaderToRGB")
    links.new(diff_bsdf.outputs["BSDF"], diff_rgb.inputs["Shader"])
    l_diff = diff_rgb.outputs["Color"]

    # 3. Luminance & light chromaticity preservation + Deadlock hero-readability exposure lift + S-curve.
    # Deadlock lifts hero diffuse illumination slightly above street ambient so heroes always read crisply
    # in overcast alleys without the S-curve crushing shadow midtones (e.g. Haze / Abrams' front coat).
    lum = _m("MAXIMUM", 0.0, _v("DOT_PRODUCT", l_diff, (0.2126, 0.7152, 0.0722)))
    lum_safe = _m("MAXIMUM", lum, 0.0005)
    light_hue = _v("MINIMUM", (3.0, 3.0, 3.0), _v("SCALE", l_diff, _m("DIVIDE", 1.0, lum_safe)))

    lum_hero = _m("MULTIPLY", lum, 2.75)
    sharp = _m("MINIMUM", 0.94, _m("MAXIMUM", 0.0, inp.outputs["NPR Sharpness"]))
    level = _m("MULTIPLY", lum_hero, 1.0, clamp=True)
    # MIT VRF lighting_npr.slang NprStep(level, sharp)
    npr_step_grp = _create_vrf_npr_step_group()
    npr_step_n = nodes.new("ShaderNodeGroup")
    npr_step_n.node_tree = npr_step_grp
    npr_step_n.location = (-200, 120)
    links.new(level, npr_step_n.inputs["X"])
    links.new(sharp, npr_step_n.inputs["Sharpness"])
    shaped = npr_step_n.outputs["Result"]

    # Blend 72% natural lifted linear diffuse + 28% sharpness-shaped diffuse so dark street canyons never
    # crush hero midtones (Abrams coat/trousers, Seven jumpsuit), while preserving Deadlock's NPR terminator!
    hdr_excess = _m("MAXIMUM", 0.0, _m("SUBTRACT", lum_hero, 1.0))
    lit_lum = _m("ADD", _m("ADD", _m("MULTIPLY", lum_hero, 0.72), _m("MULTIPLY", shaped, 0.28)), _m("MULTIPLY", hdr_excess, 0.65))
    lit_irrad = _v("SCALE", light_hue, lit_lum)

    sep_hn = nodes.new("ShaderNodeSeparateXYZ")
    links.new(n_unit, sep_hn.inputs[0])
    hemi_mr = nodes.new("ShaderNodeMapRange")
    hemi_mr.clamp = True
    hemi_mr.inputs["From Min"].default_value = -0.65
    hemi_mr.inputs["From Max"].default_value = 0.75
    links.new(sep_hn.outputs["Z"], hemi_mr.inputs["Value"])
    hemi_col = nodes.new("ShaderNodeMix")
    hemi_col.data_type = "RGBA"
    hemi_col.inputs[6].default_value = (0.36, 0.39, 0.55, 1.0)
    hemi_col.inputs[7].default_value = (0.64, 0.72, 0.90, 1.0)
    links.new(hemi_mr.outputs["Result"], hemi_col.inputs[0])

    ao_fill = _m("MULTIPLY_ADD", inp.outputs["Material AO"], 0.65, 0.35)
    shd_w = _m("MULTIPLY_ADD", shaped, -0.55, 1.0, clamp=True)
    shd_scale = _m("MULTIPLY", inp.outputs["Shadow Lift"], _m("MULTIPLY", ao_fill, shd_w))
    shadow_irrad = _v("SCALE", hemi_col.outputs[2], shd_scale)
    final_irrad = _v("ADD", lit_irrad, shadow_irrad)

    # 5. Deadlock no_specular_at_full_roughness gate + dielectric/rough-metallic energy split.
    # Rough hero conductors (e.g. Seven's weathered brass helmet/pauldrons, Abrams' revolver) receive
    # wide-lobe hemisphere irradiance bounce (metal * (0.48 + 0.50 * rough)) so they never collapse black
    # in EEVEE ShaderToRGB!
    rough = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Roughness"]))
    metal = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Metallic"]))
    spec_gate = _m("ADD", _m("MULTIPLY", _m("SUBTRACT", rough, 0.9960784), -255.0), 1.0, clamp=True)
    diff_w = _m("SUBTRACT", 1.0, _m("MULTIPLY", metal, spec_gate), clamp=True)
    metal_lobe_w = _m("MULTIPLY", metal, _m("MULTIPLY_ADD", rough, 0.50, 0.48))
    total_irrad_w = _m("MAXIMUM", diff_w, metal_lobe_w, clamp=True)
    # Soft pastel shadow veil matching Deadlock hero readability (lifts dark navy/blue cloth subtly).
    albedo_veil = nodes.new("ShaderNodeMix")
    albedo_veil.data_type = "RGBA"
    albedo_veil.inputs[7].default_value = (0.46, 0.49, 0.58, 1.0)
    veil_f = _m("MULTIPLY", 0.14, _m("SUBTRACT", 1.0, _m("MULTIPLY", metal, 0.85), clamp=True))
    links.new(veil_f, albedo_veil.inputs[0])
    links.new(albedo_ao, albedo_veil.inputs[6])
    diff_out = _v("SCALE", _v("MULTIPLY", albedo_veil.outputs[2], final_irrad), total_irrad_w)

    # MIT VRF citadel.slang GetSpecularColorCitadel: mix(0.04, albedo, metal) * saturate(Max3(albedo) * 25).
    vrf_spec_grp = _create_vrf_specular_color_group()
    spec_col_n = nodes.new("ShaderNodeGroup")
    spec_col_n.node_tree = vrf_spec_grp
    spec_col_n.location = (240, -180)
    links.new(albedo_ao, spec_col_n.inputs["Albedo"])
    links.new(metal, spec_col_n.inputs["Metalness"])
    f0 = spec_col_n.outputs["Specular Color"]

    ndotv = _m("MAXIMUM", 0.0, _v("DOT_PRODUCT", n_unit, geom.outputs["Incoming"]))
    ao_c = _m("MINIMUM", 1.0, _m("MAXIMUM", 0.0, inp.outputs["Material AO"]))
    spec_ao = _m(
        "ADD",
        _m("SUBTRACT", _m("POWER", _m("MAXIMUM", 0.001, _m("ADD", ndotv, ao_c)), _m("MAXIMUM", 0.01, _m("MULTIPLY", rough, rough))), 1.0),
        ao_c,
        clamp=True,
    )
    gloss_bsdf = nodes.new("ShaderNodeBsdfGlossy")
    links.new(f0, gloss_bsdf.inputs["Color"])
    links.new(rough, gloss_bsdf.inputs["Roughness"])
    links.new(n_unit, gloss_bsdf.inputs["Normal"])
    gloss_rgb = nodes.new("ShaderNodeShaderToRGB")
    links.new(gloss_bsdf.outputs["BSDF"], gloss_rgb.inputs["Shader"])
    spec_out = _v("SCALE", gloss_rgb.outputs["Color"], _m("MULTIPLY", spec_gate, spec_ao))

    # 7. Deadlock wrapped upward-biased Fresnel rim modulated by local light level.
    rim_lf = _m("MINIMUM", 1.45, _m("MAXIMUM", 0.35, _m("MULTIPLY_ADD", lum, 0.55, 0.42)))
    rim_n = nodes.new("ShaderNodeGroup")
    rim_n.node_tree = rim_group
    links.new(albedo_ao, rim_n.inputs["Base Color"])
    links.new(n_unit, rim_n.inputs["Normal"])
    links.new(inp.outputs["Rim Strength"], rim_n.inputs["Strength"])
    links.new(inp.outputs["Rim Falloff"], rim_n.inputs["Falloff"])
    links.new(ao_c, rim_n.inputs["Material AO"])
    links.new(rim_lf, rim_n.inputs["Light Factor"])

    em_out = _v("SCALE", inp.outputs["Emission Color"], inp.outputs["Emission Strength"])
    total_rgb = _v("ADD", _v("ADD", _v("ADD", diff_out, spec_out), rim_n.outputs["Rim Color"]), em_out)

    em_sh = nodes.new("ShaderNodeEmission")
    em_sh.inputs["Strength"].default_value = 1.0
    links.new(total_rgb, em_sh.inputs["Color"])

    trans_sh = nodes.new("ShaderNodeBsdfTransparent")
    mix_alpha = nodes.new("ShaderNodeMixShader")
    links.new(inp.outputs["Alpha"], mix_alpha.inputs["Fac"])
    links.new(trans_sh.outputs["BSDF"], mix_alpha.inputs[1])
    links.new(em_sh.outputs["Emission"], mix_alpha.inputs[2])
    links.new(mix_alpha.outputs["Shader"], out.inputs["Shader"])
    return group


def _find_gltf_orm_ao_socket(nt):
    for node in nt.nodes:
        if node.type == "SEPARATE_COLOR":
            col_in = node.inputs.get("Color")
            if col_in is not None and col_in.is_linked:
                src = col_in.links[0].from_node
                if src.type == "TEX_IMAGE" and src.image is not None and "_orm" in src.image.name.casefold():
                    return node.outputs.get("Red")
    return None


def _get_or_create_hero_outline_material(tint_srgb: tuple[float, float, float]):
    """Build shadow-safe backface-culled Deadlock ink outline material tinted by ``g_vSolidOutlineTint1``."""
    import bpy

    r = max(0.0, min(1.0, float(tint_srgb[0])))
    g = max(0.0, min(1.0, float(tint_srgb[1])))
    b = max(0.0, min(1.0, float(tint_srgb[2])))
    key = f"Dolly | Hero Outline {int(r*255):02x}{int(g*255):02x}{int(b*255):02x}"
    existing = bpy.data.materials.get(key)
    if existing is not None:
        return existing
    mat = bpy.data.materials.new(key)
    mat.use_nodes = True
    if hasattr(mat, "use_backface_culling"):
        mat.use_backface_culling = True
    if hasattr(mat, "use_backface_culling_shadow"):
        mat.use_backface_culling_shadow = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    out.location = (520, 0)
    lp = nt.nodes.new("ShaderNodeLightPath")
    lp.location = (-360, 200)
    geom = nt.nodes.new("ShaderNodeNewGeometry")
    geom.location = (-360, -20)
    front_face = nt.nodes.new("ShaderNodeMath")
    front_face.operation = "SUBTRACT"
    front_face.inputs[0].default_value = 1.0
    front_face.use_clamp = True
    front_face.location = (-160, 20)
    nt.links.new(geom.outputs["Backfacing"], front_face.inputs[1])
    cam_front = nt.nodes.new("ShaderNodeMath")
    cam_front.operation = "MULTIPLY"
    cam_front.use_clamp = True
    cam_front.location = (40, 140)
    nt.links.new(lp.outputs["Is Camera Ray"], cam_front.inputs[0])
    nt.links.new(front_face.outputs[0], cam_front.inputs[1])
    tr = nt.nodes.new("ShaderNodeBsdfTransparent")
    tr.location = (40, -80)
    em = nt.nodes.new("ShaderNodeEmission")
    # Darken g_vSolidOutlineTint1 into Deadlock's deep ink charcoal range (never glowing neon red!).
    em.inputs["Color"].default_value = (
        0.004 + _srgb_to_linear(r) * 0.10,
        0.004 + _srgb_to_linear(g) * 0.10,
        0.008 + _srgb_to_linear(b) * 0.12,
        1.0,
    )
    em.inputs["Strength"].default_value = 1.0
    em.location = (40, -220)
    mix = nt.nodes.new("ShaderNodeMixShader")
    mix.location = (280, 0)
    nt.links.new(cam_front.outputs[0], mix.inputs["Fac"])
    nt.links.new(tr.outputs["BSDF"], mix.inputs[1])
    nt.links.new(em.outputs["Emission"], mix.inputs[2])
    nt.links.new(mix.outputs["Shader"], out.inputs["Surface"])
    return mat


def _create_hero_npr_cycles_fill_group():
    """Cycles hero NPR wrap fill & rim compositor group matching EEVEE 5.3 parity."""
    group, exists = _new_node_group(
        "Dolly | Deadlock Hero NPR (Cycles)",
        inputs=(
            ("Principled Shader", "NodeSocketShader"), ("Rim Color", "NodeSocketColor"),
            ("Base Color", "NodeSocketColor"), ("AO Color", "NodeSocketColor"),
            ("Normal", "NodeSocketVector"), ("Metallic", "NodeSocketFloat", 0.0),
            ("Environment Tint", "NodeSocketColor", (1.05, 0.96, 1.00, 1.0)),
            ("Shadow Lift", "NodeSocketFloat", 0.94), ("Alpha", "NodeSocketFloat", 1.0),
            ("Enable NPR Fill", "NodeSocketFloat", 1.0),
        ),
        outputs=(("Shader", "NodeSocketShader"),),
    )
    if exists:
        return group
    b = _NB(group)
    inp, out = b.node("NodeGroupInput", (-1040, 0)), b.node("NodeGroupOutput", (1180, 0))
    geom = b.node("ShaderNodeNewGeometry", (-820, 260))
    n_unit = _select_normal_or_geom(b, inp.outputs["Normal"], geom, x=-820, y=140, normalize=True)
    l_norm = b.v("NORMALIZE", b.mix("VECTOR", 0.50, (0.20, -0.25, 0.94), geom.outputs["Incoming"], loc=(-460, -140)),
                 loc=(-280, -140))
    mr = b.map_range(b.v("DOT_PRODUCT", n_unit, l_norm, loc=(-100, 20)), -0.68, 0.72, 0.0, 1.0,
                     loc=(80, 20), interp="SMOOTHSTEP")
    sh_c = b.v("MULTIPLY", (0.44, 0.41, 0.42), inp.outputs["Environment Tint"], loc=(80, -240))
    lit_c = b.v("MULTIPLY", (1.12, 1.06, 0.96), inp.outputs["Environment Tint"], loc=(80, -400))
    fill_rgb = b.v("MULTIPLY", b.mix("RGBA", mr, inp.outputs["AO Color"], inp.outputs["Base Color"], loc=(280, 40)),
                   b.mix("RGBA", mr, sh_c, lit_c, loc=(280, -220)), loc=(480, -80))
    # Attenuate diffuse NPR wrap on Metallic=1 conductors (0.38x) for Cycles glossy parity.
    fill_gate = b.m("MULTIPLY", b.m("MULTIPLY", inp.outputs["Shadow Lift"], inp.outputs["Enable NPR Fill"], loc=(480, -280)),
                    b.m("MULTIPLY_ADD", inp.outputs["Metallic"], -0.62, 1.0, loc=(480, -440), clamp=True), loc=(580, -340))
    total_em = b.v("ADD", b.v("SCALE", fill_rgb, fill_gate, loc=(660, -120)), inp.outputs["Rim Color"], loc=(820, -120))
    lp = b.node("ShaderNodeLightPath", (660, -340))
    em_str = b.m("MULTIPLY", inp.outputs["Alpha"],
                 b.m("MAXIMUM", lp.outputs["Is Camera Ray"], lp.outputs["Is Glossy Ray"], loc=(820, -340), clamp=True),
                 loc=(880, -240))
    em = b.node("ShaderNodeEmission", (960, -120), inputs={"Color": total_em, "Strength": em_str})
    add_sh = b.node("ShaderNodeAddShader", (1040, 40), inputs={0: inp.outputs["Principled Shader"], 1: em.outputs["Emission"]})
    b.link(add_sh.outputs["Shader"], out.inputs["Shader"])
    return group


def _shader_math(nodes, links, place_fn, op, a, b=None, c=None, *, clamp=False):
    n = nodes.new("ShaderNodeMath")
    if place_fn is not None:
        place_fn(n)
    n.operation = op
    n.use_clamp = bool(clamp)
    for idx_i, val in enumerate((a, b, c)):
        if val is None:
            continue
        if hasattr(val, "node"):
            links.new(val, n.inputs[idx_i])
        else:
            n.inputs[idx_i].default_value = float(val)
    return n.outputs[0]


def _shader_vmath(nodes, links, place_fn, op, a, b=None, *, scalar_out: bool = True):
    n = nodes.new("ShaderNodeVectorMath")
    if place_fn is not None:
        place_fn(n)
    n.operation = op
    if hasattr(a, "node"):
        links.new(a, n.inputs[0])
    else:
        n.inputs[0].default_value = a
    if b is not None:
        idx = 3 if op == "SCALE" else 1
        if hasattr(b, "node"):
            links.new(b, n.inputs[idx])
        else:
            n.inputs[idx].default_value = b
    return n.outputs["Value" if (scalar_out and op in {"DOT_PRODUCT", "LENGTH"}) else "Vector"]


def _sample_sh2_dc_median(scene, probe_rays, *, lightmap_dc_exr: str = "", dc_pix_cache: dict | None = None):
    import bpy
    import numpy as np

    loaded_dc = _get_or_load_dc_pix(None, lightmap_dc_exr=lightmap_dc_exr, dc_pix_cache=dc_pix_cache)
    if loaded_dc is None:
        return None
    pix, w, h = loaded_dc
    try:
        dg = bpy.context.evaluated_depsgraph_get()
        samples = []
        for pt, direction, dist in probe_rays:
            ok, _loc, _nrm, fi, ho, _m = scene.ray_cast(dg, pt, direction, distance=dist)
            if ok and ho is not None and ho.type == "MESH" and ho.data and len(ho.data.uv_layers) >= 3:
                poly = ho.data.polygons[fi]
                uvl = ho.data.uv_layers[2].data
                uvs = [uvl[li].uv for li in poly.loop_indices]
                if not uvs:
                    continue
                u = max(0.0, min(1.0, sum(float(uv[0]) for uv in uvs) / len(uvs)))
                v = max(0.0, min(1.0, sum(float(uv[1]) for uv in uvs) / len(uvs)))
                rgb = pix[int(v * (h - 1)), int(u * (w - 1))]
                if float(rgb.max()) > 0.01:
                    samples.append(rgb)
        return np.median(np.stack(samples, axis=0), axis=0) if samples else None
    except Exception:
        return None


def _sample_hero_sh2_env_tint(
    scene,
    map_col,
    pos_native,
    *,
    lightmap_dc_exr: str = "",
    dc_pix_cache: dict | None = None,
) -> tuple[float, float, float]:
    from mathutils import Vector

    default_tint = (1.05, 0.96, 1.00)
    if map_col is None or pos_native is None:
        return default_tint
    origin = Vector((float(pos_native[0]), float(pos_native[1]), float(pos_native[2])))
    probe_rays = [
        (origin + Vector((dx, dy, 1.6)), Vector((0.0, 0.0, -1.0)), 8.0)
        for dx, dy in ((0.0, 2.0), (0.0, -2.0), (2.0, 0.0), (-2.0, 0.0), (1.5, 1.5), (-1.5, -1.5))
    ]
    chest = origin + Vector((0.0, 0.0, 1.25))
    for dx, dy in ((1.0, 0.0), (-1.0, 0.0), (0.0, 1.0), (0.0, -1.0)):
        probe_rays.append((chest, Vector((dx, dy, 0.0)), 6.0))
    med = _sample_sh2_dc_median(scene, probe_rays, lightmap_dc_exr=lightmap_dc_exr, dc_pix_cache=dc_pix_cache)
    if med is None:
        return default_tint
    lum = max(0.01, float(0.2126 * med[0] + 0.7152 * med[1] + 0.0722 * med[2]))
    norm = med / lum
    return (
        round(max(0.75, min(1.30, float(norm[0]) * 0.55 + 1.04 * 0.45)), 4),
        round(max(0.75, min(1.30, float(norm[1]) * 0.55 + 0.99 * 0.45)), 4),
        round(max(0.75, min(1.30, float(norm[2]) * 0.55 + 0.95 * 0.45)), 4),
    )


def _apply_hero_npr_shader(
    scene,
    objects,
    *,
    rim_strength: float = 0.0,
    hero_name: str | None = None,
    env_tint: tuple[float, float, float] = (1.05, 0.96, 1.00),
    only_npr_flagged: bool = False,
) -> dict:
    """Attach clean-room MIT ``Dolly | Deadlock Hero NPR`` dual-engine shader and outlines to all heroes.

    Every hero material gets a clean, artist-friendly 3-frame Shading tab layout with zero purple
    driver locks:
      - ``1. Source 2 Textures`` (left): neatly stacked glTF / Source 2 maps.
      - ``2. Deadlock Hero NPR (EEVEE 5.3)`` (top-center, teal): a gold per-hero
        ``Dolly | <Hero> Rim Controls`` card (Tab -> 9 clean sliders updating the whole hero at once;
        unplug any wire on ``Dolly | Deadlock Hero NPR`` for per-material overrides) ->
        ``Dolly | Deadlock Hero NPR`` (collapsible ``Rim Light`` / ``Deadlock NPR Shading`` drawers) ->
        ``OutputMaterial(target='EEVEE')``.
      - ``3. Cycles Fallback`` (bottom-center): matched Principled BSDF + ``Dolly | Hero NPR Rim`` +
        ``Dolly | Deadlock Hero NPR (Cycles)`` -> ``OutputMaterial(target='CYCLES')``.
    Opaque hero meshes (unless ``F_DISABLE_NPR_OUTLINE == 1``) also get a non-destructive
    ``Dolly | NPR Outline`` Solidify inverted-hull ink outline driven by ``dolly_hero_outline_width``.
    """
    import bpy

    colored_ao_group = _create_hero_colored_ao_group()
    rim_group = _create_hero_npr_rim_group()
    spec_gate_group = _create_hero_specular_gate_group()
    hero_npr_group = _create_hero_npr_eevee_group(colored_ao_group, rim_group)
    hero_npr_cycles_group = _create_hero_npr_cycles_fill_group()
    is_eevee53 = "Shadow Softness" in {s.name for s in hero_npr_group.interface.items_tree if getattr(s, "in_out", None) == "INPUT"}
    rim_ctrl_group = _create_hero_rim_controls_group(
        hero_name=hero_name,
        rim_strength=float(rim_strength),
        rim_falloff=4.4,
        rim_wrap=0.22,
        direct_rim_boost=0.12,
        npr_sharpness=0.45 if is_eevee53 else 0.32,
        shadow_softness=0.30,
        shadow_lift=0.80 if is_eevee53 else 0.42,
        env_tint=env_tint,
    )
    visited = set()
    wired_cycles = 0
    wired_eevee = 0
    outlined_meshes = 0
    mat_outline_info: dict[int, tuple[bool, tuple[float, float, float]]] = {}

    for obj in objects:
        if obj.type != "MESH" or not obj.data or obj.data.get("_dolly_vc_linearized"):
            continue
        ca = obj.data.color_attributes.get("Color")
        if ca is not None and len(ca.data) > 0:
            try:
                import numpy as np
                n_items = len(ca.data)
                buf = np.empty(n_items * 4, dtype=np.float32)
                ca.data.foreach_get("color", buf)
                rgb = buf.reshape(n_items, 4)[:, :3]
                lin = np.where(rgb <= 0.04045, rgb / 12.92, np.power(np.maximum((rgb + 0.055) / 1.055, 0.0), 2.4))
                buf.reshape(n_items, 4)[:, :3] = lin
                ca.data.foreach_set("color", buf)
                obj.data["_dolly_vc_linearized"] = 1
            except Exception:
                pass

    for obj in objects:
        if obj.type != "MESH" or not obj.data:
            continue
        for slot in obj.material_slots:
            mat = slot.material
            if mat is None or mat.as_pointer() in visited or not mat.use_nodes or not mat.node_tree:
                continue
            visited.add(mat.as_pointer())
            nt = mat.node_tree
            bsdf = next((n for n in nt.nodes if n.type == "BSDF_PRINCIPLED"), None)
            out_node = next((n for n in nt.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output), None)
            if bsdf is None or out_node is None or not out_node.inputs["Surface"].is_linked:
                continue
            live_sh = out_node.inputs["Surface"].links[0].from_socket

            ao_socket = _find_gltf_orm_ao_socket(nt)
            ao_amount = 0.60
            trans_tint_lin = (0.42, 0.16, 0.14, 1.0)
            has_trans_col = False
            hi_tint_lin = (1.0, 1.0, 1.0, 1.0)
            outline_disable = False
            outline_tint_srgb = (0.055, 0.018, 0.018)
            is_trans_smoke = any(k in mat.name.casefold() for k in ("smoke", "glow", "fx"))
            rim_mask = 0.0 if is_trans_smoke else 1.0
            rim_mat_tint = None
            vd_h = _read_vmat_dict(mat)
            if only_npr_flagged and not vrf_is_npr_vmat(vd_h):
                mat_outline_info[mat.as_pointer()] = (True, outline_tint_srgb)
                continue
            if mat.get("_dolly_npr_applied"):
                continue
            if vd_h:
                ip_h = vd_h["IntParams"] if isinstance(vd_h.get("IntParams"), dict) else {}
                if bool(ip_h.get("F_ADDITIVE_BLEND")) or bool(ip_h.get("F_UNLIT")):
                    mat_outline_info[mat.as_pointer()] = (True, outline_tint_srgb)
                    continue
                fp_h = vd_h["FloatParams"] if isinstance(vd_h.get("FloatParams"), dict) else {}
                vp_h = vd_h["VectorParams"] if isinstance(vd_h.get("VectorParams"), dict) else {}
                tp_h = vd_h["TextureParams"] if isinstance(vd_h.get("TextureParams"), dict) else {}
                if fp_h.get("g_flTexelAOAmount1") is not None:
                    ao_amount = max(0.0, min(1.0, float(fp_h["g_flTexelAOAmount1"])))
                is_trans_smoke = is_trans_smoke or bool(ip_h.get("F_TRANSLUCENT")) or bool(ip_h.get("F_ADDITIVE_BLEND"))
                outline_disable = bool(ip_h.get("F_DISABLE_NPR_OUTLINE")) or bool(ip_h.get("F_ALPHA_TEST")) or is_trans_smoke
                if is_trans_smoke:
                    rim_mask = 0.0
                else:
                    rm_vec = vp_h.get("TextureRimLightMask1")
                    if isinstance(rm_vec, (list, tuple)) and len(rm_vec) >= 1:
                        rim_mask = max(0.0, min(1.0, float(rm_vec[0])))
                    rim_mat_tint = _non_trivial_tint(vp_h.get("g_vNPRRimLightTint1"))
                t_vec = vp_h.get("TextureNprTramsissiveColor1") or vp_h.get("g_vNprTransmissiveColor1")
                if isinstance(t_vec, (list, tuple)) and len(t_vec) >= 3 and max(float(v) for v in t_vec[:3]) > 0.01:
                    has_trans_col = True
                    trans_tint_lin = tuple(_srgb_to_linear(float(t_vec[i])) for i in range(3)) + (1.0,)
                t_tex = str(tp_h.get("g_tNprTransmissiveColor") or "").casefold()
                if t_tex and "black" not in t_tex and "default_" not in t_tex:
                    has_trans_col = True
                ht_vec = vp_h.get("g_vHighlightTint1")
                ht_bri = float(fp_h["g_flHighlightTintBrightness1"]) if fp_h.get("g_flHighlightTintBrightness1") is not None else 1.0
                if isinstance(ht_vec, (list, tuple)) and len(ht_vec) >= 3:
                    hi_tint_lin = tuple(_srgb_to_linear(float(ht_vec[i])) * ht_bri for i in range(3)) + (1.0,)
                elif abs(ht_bri - 1.0) > 0.02:
                    hi_tint_lin = (ht_bri, ht_bri, ht_bri, 1.0)
                ol_vec = vp_h.get("g_vSolidOutlineTint1")
                if isinstance(ol_vec, (list, tuple)) and len(ol_vec) >= 3:
                    outline_tint_srgb = (float(ol_vec[0]), float(ol_vec[1]), float(ol_vec[2]))
            ao_amount *= 0.68
            mat_outline_info[mat.as_pointer()] = (outline_disable, outline_tint_srgb)

            b = _NB(nt)
            bc, nrm_in, rough_in, met_in, alpha_in, em_col_in, em_str_in = (
                bsdf.inputs.get(k) for k in ("Base Color", "Normal", "Roughness", "Metallic", "Alpha", "Emission Color", "Emission Strength")
            )
            orig_bc_socket = bc.links[0].from_socket if (bc is not None and bc.is_linked) else None
            orig_bc_val = tuple(bc.default_value) if bc is not None else (0.8, 0.8, 0.8, 1.0)
            nrm_socket = nrm_in.links[0].from_socket if (nrm_in is not None and nrm_in.is_linked) else None
            rough_socket = rough_in.links[0].from_socket if (rough_in is not None and rough_in.is_linked) else None
            met_socket = met_in.links[0].from_socket if (met_in is not None and met_in.is_linked) else None
            alpha_socket = alpha_in.links[0].from_socket if (alpha_in is not None and alpha_in.is_linked) else None

            fr_tex, fr_eevee, fr_cyc = (
                b.node("NodeFrame", (0, 0), label=lbl, color=col)
                for lbl, col in (
                    ("1. Source 2 Textures", (0.18, 0.20, 0.24)),
                    ("2. Deadlock Hero NPR (EEVEE 5.3)", (0.14, 0.28, 0.34)),
                    ("3. Cycles Fallback", (0.20, 0.20, 0.22)),
                )
            )

            existing_tex_nodes = [n for n in list(nt.nodes) if n not in {bsdf, out_node, fr_tex, fr_eevee, fr_cyc} and n.type != "FRAME"]
            for idx_i, n_img in enumerate(n for n in existing_tex_nodes if n.type == "TEX_IMAGE"):
                n_img.location, n_img.parent = (-1080, 560 - idx_i * 290), fr_tex
            for idx_u, n_ut in enumerate(n for n in existing_tex_nodes if n.type != "TEX_IMAGE"):
                n_ut.location, n_ut.parent = (-740, 440 - idx_u * 210), fr_tex

            rim_ctrl = b.group(
                rim_ctrl_group, (-260, 440), name="Hero Rim Controls",
                label=f"{rim_ctrl_group.name} (Tab to Edit Whole Hero)",
                width=250, parent=fr_eevee, color=(0.48, 0.36, 0.14),
            )
            rim_strength_socket = rim_ctrl.outputs["Rim Strength"]
            if rim_mask <= 0.001:
                rim_strength_socket = None
            elif rim_mask < 0.99:
                rim_strength_socket = b.m("MULTIPLY", rim_ctrl.outputs["Rim Strength"], rim_mask, loc=(-40, 620), parent=fr_eevee)

            rim_color_socket = (
                b.mix("RGBA", 0.65, rim_ctrl.outputs["Rim Color"], rim_mat_tint, (-40, 740), blend="MULTIPLY", parent=fr_eevee)
                if rim_mat_tint is not None else rim_ctrl.outputs["Rim Color"]
            )

            npr = b.group(hero_npr_group, (120, 480), name="Dolly | Deadlock Hero NPR",
                          label="Dolly | Deadlock Hero NPR", width=270, parent=fr_eevee)
            out_eevee = b.node("ShaderNodeOutputMaterial", (490, 480), label="Material Output (EEVEE)",
                               parent=fr_eevee, props={"target": "EEVEE"})

            _forward_socket(nt, bc, npr.inputs["Base Color"], is_color=True)
            if bc is None:
                npr.inputs["Base Color"].default_value = orig_bc_val
            if nrm_socket is not None:
                b.link(nrm_socket, npr.inputs["Normal"])
            _forward_socket(nt, rough_in, npr.inputs["Roughness"])
            _forward_socket(nt, met_in, npr.inputs["Metallic"])
            if ao_socket is not None:
                b.link(ao_socket, npr.inputs["Material AO"])
            npr.inputs["AO Amount"].default_value = ao_amount
            _forward_socket(nt, alpha_in, npr.inputs["Alpha"])
            if em_col_in is not None and em_str_in is not None and float(em_str_in.default_value) > 0.01:
                _forward_socket(nt, em_col_in, npr.inputs["Emission Color"], is_color=True)
                npr.inputs["Emission Strength"].default_value = float(em_str_in.default_value) * 1.45

            for k, val in (("Transmissive Color", trans_tint_lin), ("Highlight Tint", hi_tint_lin), ("Transmissive Strength", 0.22 if has_trans_col else 0.0)):
                if k in npr.inputs:
                    npr.inputs[k].default_value = val
            for ctrl_sock in ("Rim Falloff", "Rim Wrap", "Direct Rim Boost", "NPR Sharpness", "Shadow Softness", "Shadow Lift", "Environment Tint"):
                if ctrl_sock in npr.inputs and ctrl_sock in rim_ctrl.outputs:
                    b.link(rim_ctrl.outputs[ctrl_sock], npr.inputs[ctrl_sock])
            if "Rim Color" in npr.inputs:
                b.link(rim_color_socket, npr.inputs["Rim Color"])
            if "Rim Strength" in npr.inputs:
                b._wire(npr.inputs["Rim Strength"], rim_strength_socket if rim_strength_socket is not None else 0.0)
            b.link(npr.outputs["Shader"], out_eevee.inputs["Surface"])
            wired_eevee += 1

            bsdf.location, bsdf.parent = (120, -240), fr_cyc
            cycles_bc_socket = orig_bc_socket
            if ao_socket is not None and bc is not None and ao_amount > 0.01:
                cao_cyc = b.group(colored_ao_group, (-220, -180), label="Hero Colored AO", parent=fr_cyc, inputs={
                    "AO Amount": ao_amount, "Albedo": orig_bc_socket if orig_bc_socket is not None else orig_bc_val, "Material AO": ao_socket,
                })
                b.link(cao_cyc.outputs["Color"], bc)
                cycles_bc_socket = cao_cyc.outputs["Color"]

            spec_ior_in = bsdf.inputs.get("Specular IOR Level")
            if spec_ior_in is not None and not spec_ior_in.is_linked:
                if rough_socket is not None:
                    sg_node = b.group(spec_gate_group, (-220, -370), label="Specular Gate", parent=fr_cyc, inputs={"Roughness": rough_socket})
                    b.link(sg_node.outputs["Specular IOR Level"], spec_ior_in)
                elif rough_in is not None and float(rough_in.default_value) >= 0.996:
                    spec_ior_in.default_value = 0.0

            for k, val in (("Sheen Weight", 0.18), ("Sheen Roughness", 0.55)):
                sk = bsdf.inputs.get(k)
                if sk is not None and not sk.is_linked:
                    sk.default_value = val

            rim_inputs = {
                "Light Factor": 0.92, "Rim Color": rim_color_socket,
                "Strength": rim_strength_socket if rim_strength_socket is not None else 0.0,
                "Falloff": rim_ctrl.outputs["Rim Falloff"], "Wrap": rim_ctrl.outputs["Rim Wrap"],
                "Base Color": cycles_bc_socket if cycles_bc_socket is not None else orig_bc_val,
            }
            if nrm_socket is not None:
                rim_inputs["Normal"] = nrm_socket
            if ao_socket is not None:
                rim_inputs["Material AO"] = ao_socket
            rim = b.group(rim_group, (120, -760), label="Hero NPR Rim (Cycles)", parent=fr_cyc, inputs=rim_inputs)

            cyc_inputs = {
                "Principled Shader": live_sh, "Rim Color": rim.outputs["Rim Color"],
                "Base Color": orig_bc_socket if orig_bc_socket is not None else orig_bc_val,
                "AO Color": cycles_bc_socket if cycles_bc_socket is not None else orig_bc_val,
                "Environment Tint": rim_ctrl.outputs["Environment Tint"],
                "Shadow Lift": rim_ctrl.outputs["Shadow Lift"],
                "Enable NPR Fill": 0.0 if is_trans_smoke else 1.0,
            }
            if nrm_socket is not None:
                cyc_inputs["Normal"] = nrm_socket
            cyc_npr = b.group(hero_npr_cycles_group, (460, -440), name="Dolly | Deadlock Hero NPR (Cycles)",
                              label="Dolly | Deadlock Hero NPR (Cycles)", width=250, parent=fr_cyc, inputs=cyc_inputs)
            _forward_socket(nt, met_in, cyc_npr.inputs["Metallic"])
            _forward_socket(nt, alpha_in, cyc_npr.inputs["Alpha"])

            b.link(cyc_npr.outputs["Shader"], out_node.inputs["Surface"])
            out_node.target = "CYCLES"
            out_node.label = "Material Output (Cycles)"
            out_node.location, out_node.parent = (760, -440), fr_cyc
            mat["_dolly_npr_applied"] = 1
            wired_cycles += 1

        # 3. Non-destructive Deadlock inverted-hull Solidify ink outline on opaque visible hero meshes.
        if (
            not obj.hide_render
            and not obj.get("dolly_hidden_default_bodygroup")
            and obj.material_slots
            and "Dolly | NPR Outline" not in obj.modifiers
        ):
            prim_mat = next((s.material for s in obj.material_slots if s.material is not None), None)
            if prim_mat is not None:
                ol_disabled, ol_tint = mat_outline_info.get(prim_mat.as_pointer(), (True, (0.055, 0.018, 0.018)))
                is_alpha_mesh = any(
                    tok in (obj.name + " " + prim_mat.name).casefold()
                    for tok in ("smoke", "hair_card", "eyelash", "glass", "visor", "eye", "fx", "particle")
                )
                if not ol_disabled and not is_alpha_mesh and len(obj.data.polygons) > 12:
                    ol_mat = _get_or_create_hero_outline_material(ol_tint)
                    ol_slot_idx = len(obj.data.materials)
                    obj.data.materials.append(ol_mat)
                    mod = obj.modifiers.new(name="Dolly | NPR Outline", type="SOLIDIFY")
                    mod.thickness = 0.0012
                    mod.offset = 1.0
                    mod.use_flip_normals = True
                    mod.use_rim = False
                    mod.use_even_offset = False
                    if hasattr(mod, "thickness_clamp"):
                        mod.thickness_clamp = 0.25
                    mod.material_offset = ol_slot_idx
                    _drive_from_scene_prop(
                        mod,
                        "thickness",
                        scene,
                        "dolly_hero_outline_width",
                        0.0012,
                        0.0,
                        0.015,
                        "Deadlock hero inverted-hull ink outline width in metres (0.0=Off, 0.0012=Deadlock, 0.005=Bold)",
                    )
                    outlined_meshes += 1

    return {"hero_npr_cycles": wired_cycles, "hero_npr_eevee53": wired_eevee, "hero_npr_outlines": outlined_meshes}


def _apply_npr_to_flagged_props(
    scene,
    objects,
    *,
    label: str = "MapProps",
    map_col=None,
    lightmap_dc_exr: str = "",
    dc_pix_cache: dict | None = None,
) -> dict:
    """Apply VRF Deadlock NPR shading to map props & Stage props carrying ``F_USE_NPR_LIGHTING=1``."""
    flagged_objs = []
    for obj in objects:
        if getattr(obj, "type", None) != "MESH" or not getattr(obj, "data", None):
            continue
        has_npr = False
        for slot in obj.material_slots:
            mat = slot.material
            if mat is not None and not mat.get("_dolly_npr_applied") and vrf_is_npr_vmat(_read_vmat_dict(mat)):
                has_npr = True
                break
        if has_npr:
            flagged_objs.append(obj)

    if not flagged_objs:
        return {"npr_props_objects": 0, "npr_props_cycles": 0, "npr_props_eevee53": 0, "npr_props_outlines": 0}

    sample_pos = flagged_objs[0].matrix_world.translation
    env_tint = _sample_hero_sh2_env_tint(
        scene, map_col, sample_pos, lightmap_dc_exr=lightmap_dc_exr, dc_pix_cache=dc_pix_cache
    )
    st = _apply_hero_npr_shader(
        scene,
        flagged_objs,
        rim_strength=0.0,
        hero_name=label,
        env_tint=env_tint,
        only_npr_flagged=True,
    )
    return {
        "npr_props_objects": len(flagged_objs),
        "npr_props_cycles": int(st.get("hero_npr_cycles", 0)),
        "npr_props_eevee53": int(st.get("hero_npr_eevee53", 0)),
        "npr_props_outlines": int(st.get("hero_npr_outlines", 0)),
    }


def _strip_gltf_bone_helpers(raw_imported: list) -> list:
    import bpy

    cleaned = []
    for obj in raw_imported:
        in_not_exported = any(c.name == "glTF_not_exported" for c in getattr(obj, "users_collection", ()))
        is_gltf_ico = (
            obj.type == "MESH"
            and obj.name.startswith("Icosphere")
            and (in_not_exported or not getattr(obj.data, "materials", None))
        )
        if in_not_exported or is_gltf_ico:
            try:
                bpy.data.objects.remove(obj, do_unlink=True)
            except Exception:
                pass
            continue
        cleaned.append(obj)
    gne_col = bpy.data.collections.get("glTF_not_exported")
    if gne_col is not None and len(gne_col.objects) == 0:
        try:
            bpy.data.collections.remove(gne_col)
        except Exception:
            pass
    return cleaned


def _import_hero_rig_module():
    try:
        from . import blender_hero_rig  # type: ignore[no-redef]
        return blender_hero_rig
    except Exception:
        here = str(Path(__file__).resolve().parent)
        if here not in sys.path:
            sys.path.insert(0, here)
        import blender_hero_rig  # type: ignore[import-not-found]
        return blender_hero_rig


def _load_scene_bake(bake_path: str | Path | None):
    if not bake_path:
        return None
    p = Path(bake_path)
    if not p.is_file():
        return None
    import importlib.util

    sb_py = Path(__file__).resolve().with_name("scene_bake.py")
    spec = importlib.util.spec_from_file_location("dolly_scene_bake", str(sb_py))
    if spec is None or spec.loader is None:
        return None
    mod = importlib.util.module_from_spec(spec)
    sys.modules["dolly_scene_bake"] = mod
    spec.loader.exec_module(mod)
    return mod.load_bake(p)


def _create_tapered_capsule_mesh(name: str, p0, p1, r0: float, r1: float, segs: int = 12):
    import bmesh
    import bpy
    from mathutils import Vector

    v0 = Vector((float(p0[0]), float(p0[1]), float(p0[2])))
    v1 = Vector((float(p1[0]), float(p1[1]), float(p1[2])))
    rad0 = max(0.01, float(r0))
    rad1 = max(0.01, float(r1))
    axis = v1 - v0
    length = axis.length

    bm = bmesh.new()
    if length < 1e-4:
        bmesh.ops.create_uvsphere(bm, u_segments=segs, v_segments=max(6, segs // 2), radius=max(rad0, rad1))
        bmesh.ops.translate(bm, verts=bm.verts, vec=v0)
    else:
        z_dir = axis.normalized()
        rot = Vector((0.0, 0.0, 1.0)).rotation_difference(z_dir).to_matrix().to_4x4()
        ring0 = []
        ring1 = []
        for i in range(segs):
            ang = (2.0 * math.pi * i) / segs
            ca, sa = math.cos(ang), math.sin(ang)
            pt0 = v0 + (rot @ Vector((ca * rad0, sa * rad0, 0.0)))
            pt1 = v1 + (rot @ Vector((ca * rad1, sa * rad1, 0.0)))
            ring0.append(bm.verts.new(pt0))
            ring1.append(bm.verts.new(pt1))
        cap0 = bm.verts.new(v0 - z_dir * rad0)
        cap1 = bm.verts.new(v1 + z_dir * rad1)
        for i in range(segs):
            j = (i + 1) % segs
            bm.faces.new((ring0[i], ring0[j], ring1[j], ring1[i]))
            bm.faces.new((cap0, ring0[j], ring0[i]))
            bm.faces.new((cap1, ring1[i], ring1[j]))
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    return mesh


def _apply_actor_bake_to_hero(
    scene,
    armature_obj,
    mesh_objs: list,
    actor_bake,
    hero_name: str,
    *,
    fps: float = 60.0,
    bake_fps: float = 60.0,
) -> dict:
    """Apply DLYBAK01 baked bone F-curves, .vmorf_c shape-key F-curves, and PHYS cloth colliders."""
    import bpy
    from mathutils import Matrix, Quaternion, Vector
    import numpy as np

    stats = {"baked_bones": 0, "baked_morphs": 0, "cloth_colliders": 0}
    if actor_bake is None:
        return stats

    raw_js = getattr(actor_bake, "joint_samples", None)
    n_frames = len(raw_js) if raw_js is not None else 0
    if n_frames == 0:
        return stats

    ratio = float(fps) / max(1e-3, float(bake_fps))
    frame_nums = np.rint(np.arange(n_frames, dtype=np.float64) * ratio).astype(np.int64)

    # 1. Batched bone F-curves on deform pose bones (vectorized quaternion delta + foreach_set)
    if armature_obj is not None and armature_obj.pose is not None:
        js_arr = np.asarray(raw_js, dtype=np.float64)
        pb_lookup = {}
        for pb in armature_obj.pose.bones:
            pb_lookup[pb.name.casefold()] = pb
            pb_lookup[_fnv1a_bone_key_hex(pb.name)] = pb

        arm_fcurves = None
        joint_names = list(actor_bake.joint_names)
        rest_mats = list(actor_bake.rest_matrices)
        for ji, jname in enumerate(joint_names):
            pb = pb_lookup.get(jname.casefold())
            if pb is None:
                continue
            pb.rotation_mode = "QUATERNION"
            rm = rest_mats[ji] if ji < len(rest_mats) else None
            if rm is not None and len(rm) == 16:
                rest_pos_arr = np.array((float(rm[12]), float(rm[13]), float(rm[14])), dtype=np.float64)
                rest_rot = Matrix((
                    (float(rm[0]), float(rm[4]), float(rm[8])),
                    (float(rm[1]), float(rm[5]), float(rm[9])),
                    (float(rm[2]), float(rm[6]), float(rm[10])),
                )).to_quaternion()
                rest_rot.normalize()
                inv_rest_rot = rest_rot.conjugated()
            else:
                rest_pos_arr = np.zeros(3, dtype=np.float64)
                inv_rest_rot = Quaternion((1.0, 0.0, 0.0, 0.0))

            inv_rot_mat3 = np.array(inv_rest_rot.to_matrix(), dtype=np.float64)
            rw, rx, ry, rz = float(inv_rest_rot.w), float(inv_rest_rot.x), float(inv_rest_rot.y), float(inv_rest_rot.z)

            # Vectorized quaternion normalization, inv_rest_rot @ q_baked, and sign-flip continuity
            j_slice = js_arr[:, ji, :]
            pos_s = j_slice[:, :3]
            qx_b = j_slice[:, 3]
            qy_b = j_slice[:, 4]
            qz_b = j_slice[:, 5]
            qw_b = j_slice[:, 6]
            q_mag = np.sqrt(qw_b * qw_b + qx_b * qx_b + qy_b * qy_b + qz_b * qz_b)
            valid_q = q_mag > 1e-6
            inv_mag = np.where(valid_q, 1.0 / np.where(valid_q, q_mag, 1.0), 0.0)
            bw = np.where(valid_q, qw_b * inv_mag, 1.0)
            bx = np.where(valid_q, qx_b * inv_mag, 0.0)
            by = np.where(valid_q, qy_b * inv_mag, 0.0)
            bz = np.where(valid_q, qz_b * inv_mag, 0.0)

            dw = rw * bw - rx * bx - ry * by - rz * bz
            dx = rw * bx + rx * bw + ry * bz - rz * by
            dy = rw * by - rx * bz + ry * bw + rz * bx
            dz = rw * bz + rx * by - ry * bx + rz * bw
            d_mag = np.sqrt(dw * dw + dx * dx + dy * dy + dz * dz)
            d_inv = 1.0 / np.where(d_mag > 1e-12, d_mag, 1.0)
            q_delta = np.empty((n_frames, 4), dtype=np.float64)
            q_delta[:, 0] = dw * d_inv
            q_delta[:, 1] = dx * d_inv
            q_delta[:, 2] = dy * d_inv
            q_delta[:, 3] = dz * d_inv

            if n_frames > 1:
                dots = np.sum(q_delta[:-1] * q_delta[1:], axis=1)
                flips = np.cumsum(dots < 0.0) & 1
                if np.any(flips):
                    q_delta[1:, :] *= np.where(flips, -1.0, 1.0)[:, None]

            dp = ((pos_s - rest_pos_arr) @ inv_rot_mat3.T) * SOURCE_METRES
            has_pos_delta = bool(np.any((dp[:, 0] * dp[:, 0] + dp[:, 1] * dp[:, 1] + dp[:, 2] * dp[:, 2]) > 1e-10))

            rot_static = (n_frames <= 1) or bool(np.max(np.abs(q_delta - q_delta[0])) < 1e-6)
            pos_static = (not has_pos_delta) or (n_frames <= 1) or bool(np.max(np.abs(dp - dp[0])) < 1e-6)

            pb.rotation_quaternion = (
                float(q_delta[0, 0]),
                float(q_delta[0, 1]),
                float(q_delta[0, 2]),
                float(q_delta[0, 3]),
            )
            if has_pos_delta:
                pb.location = Vector((float(dp[0, 0]), float(dp[0, 1]), float(dp[0, 2])))

            if not rot_static or not pos_static:
                if arm_fcurves is None:
                    arm_fcurves = _ensure_fcurves(armature_obj, "OBJECT", f"DollyBakeRig_{hero_name}")
                escaped = pb.name.replace("\\", "\\\\").replace('"', '\\"')
                if not rot_static:
                    rpath = f'pose.bones["{escaped}"].rotation_quaternion'
                    for idx_c in range(4):
                        _write_fcurve(arm_fcurves, rpath, idx_c, frame_nums, q_delta[:, idx_c])
                if not pos_static:
                    lpath = f'pose.bones["{escaped}"].location'
                    for idx_c in range(3):
                        _write_fcurve(arm_fcurves, lpath, idx_c, frame_nums, dp[:, idx_c])
            stats["baked_bones"] += 1

    # 2. Drive .vmorf_c / glTF shape_keys.key_blocks directly via F-curves (zero Python drivers!)
    morph_names = list(getattr(actor_bake, "morph_names", ()) or ())
    raw_mw = getattr(actor_bake, "morph_weights", None)
    if morph_names and raw_mw is not None and len(raw_mw) == n_frames:
        mw_arr = np.asarray(raw_mw, dtype=np.float64)
        morph_idx_by_low = {m.casefold(): i for i, m in enumerate(morph_names)}
        for mobj in mesh_objs:
            if mobj.type != "MESH" or not mobj.data:
                continue
            sk = getattr(mobj.data, "shape_keys", None)
            if sk is None or not sk.key_blocks:
                continue
            sk_fcurves = None
            for kb in sk.key_blocks[1:]:
                mi = morph_idx_by_low.get(kb.name.casefold())
                if mi is None:
                    continue
                vals = mw_arr[:, mi]
                kb.value = float(vals[0])
                if n_frames > 1 and float(np.max(np.abs(vals - vals[0]))) >= 1e-6:
                    if sk_fcurves is None:
                        sk_fcurves = _ensure_fcurves(sk, "KEY", f"DollyBakeMorphs_{hero_name}_{mobj.name}")
                    esc_kb = kb.name.replace("\\", "\\\\").replace('"', '\\"')
                    _write_fcurve(sk_fcurves, f'key_blocks["{esc_kb}"].value', 0, frame_nums, vals)
                stats["baked_morphs"] += 1

    # 3. Build hidden COLLISION proxy capsules in DollyClothColliders parented to deform bones
    colliders = list(getattr(actor_bake, "colliders", ()) or ())
    if colliders and armature_obj is not None:
        col_group = _ensure_collection(scene, "DollyClothColliders")
        joint_names = list(actor_bake.joint_names)
        bone_by_low = {b.name.casefold(): b for b in armature_obj.data.bones}
        for ci, col in enumerate(colliders):
            bi = int(col.bone_index)
            if bi < 0 or bi >= len(joint_names):
                continue
            bone = bone_by_low.get(joint_names[bi].casefold())
            if bone is None:
                continue
            bname = bone.name
            p0_m = (
                float(col.p0[0]) * SOURCE_METRES,
                float(col.p0[1]) * SOURCE_METRES,
                float(col.p0[2]) * SOURCE_METRES,
            )
            p1_m = (
                float(col.p1[0]) * SOURCE_METRES,
                float(col.p1[1]) * SOURCE_METRES,
                float(col.p1[2]) * SOURCE_METRES,
            )
            r0_m = float(col.r0) * SOURCE_METRES
            r1_m = float(col.r1) * SOURCE_METRES
            cname = f"DollyCollider | {hero_name}_{bname}_{ci}"
            cmesh = _create_tapered_capsule_mesh(cname, p0_m, p1_m, r0_m, r1_m)
            cobj = bpy.data.objects.new(cname, cmesh)
            cobj.parent = armature_obj
            cobj.parent_type = "BONE"
            cobj.parent_bone = bname
            # Blender BONE parenting attaches at the bone tail; offset back to the bone head.
            cobj.matrix_parent_inverse = Matrix.Translation((0.0, -float(bone.length), 0.0))
            cobj.hide_viewport = True
            cobj.hide_render = True
            cobj.display_type = "WIRE"
            try:
                cobj.modifiers.new("Collision", "COLLISION")
            except Exception:
                pass
            col_group.objects.link(cobj)
            stats["cloth_colliders"] += 1

    return stats


def _build_heroes(
    scene,
    heroes: list[dict],
    heroes_col,
    *,
    map_col=None,
    lightmap_dc_exr: str = "",
    scene_bake=None,
    fps: float = 60.0,
    dc_pix_cache: dict | None = None,
) -> tuple[int, dict]:
    import bpy
    from mathutils import Quaternion, Vector

    built = 0
    npr_totals = {
        "hero_npr_cycles": 0,
        "hero_npr_eevee53": 0,
        "hero_hidden_bodygroups": 0,
        "hero_rigs": 0,
        "baked_bones": 0,
        "baked_morphs": 0,
        "cloth_colliders": 0,
    }
    baked_actors = getattr(scene_bake, "actors", {}) or {} if scene_bake is not None else {}
    baked_xforms = getattr(scene_bake, "xforms", {}) or {} if scene_bake is not None else {}
    bake_fps = float(getattr(scene_bake, "fps", fps) or fps) if scene_bake is not None else float(fps)

    for hero in heroes:
        name = str(hero.get("name") or f"Hero_{built + 1}")
        hero_uid = int(hero.get("uid") or 0)
        actor_bake = baked_actors.get(hero_uid) if hero_uid else None
        xform_bake = baked_xforms.get(hero_uid) if hero_uid else None
        glb = hero.get("glb_path")
        root = bpy.data.objects.new(f"Dolly | {name}", None)
        root.empty_display_type = "ARROWS"
        root.empty_display_size = 0.4
        if hero_uid:
            root["dolly_uid"] = hero_uid
        heroes_col.objects.link(root)

        root.rotation_mode = "QUATERNION"
        root_keys = hero.get("root_keyframes") or []
        if xform_bake is not None and xform_bake.samples:
            ratio = float(fps) / max(1e-3, bake_fps)
            root_keys = [
                {
                    "frame": int(round(fi * ratio)),
                    "position": [float(s[0]), float(s[1]), float(s[2])],
                    "angles": [float(s[3]), float(s[4]), float(s[5])],
                    "scale": [float(s[6]), float(s[6]), float(s[6])],
                }
                for fi, s in enumerate(xform_bake.samples)
            ]
        if root_keys:
            first_mat = None
            rk_frames: list[int] = []
            rk_lx: list[float] = []
            rk_ly: list[float] = []
            rk_lz: list[float] = []
            rk_rw: list[float] = []
            rk_rx: list[float] = []
            rk_ry: list[float] = []
            rk_rz: list[float] = []
            rk_sx: list[float] = []
            rk_sy: list[float] = []
            rk_sz: list[float] = []
            prev_rot = None
            for idx_rk, rk in enumerate(root_keys):
                frame = int(rk.get("frame", 0))
                mat = _source_object_matrix_native(
                    rk["position"],
                    rk.get("angles", [0.0, 0.0, 0.0]),
                    rk.get("scale", [1.0, 1.0, 1.0]),
                )
                if idx_rk == 0:
                    first_mat = mat
                loc, rot, scl = mat.decompose()
                if prev_rot is not None:
                    rot.make_compatible(prev_rot)
                prev_rot = rot.copy()
                rk_frames.append(frame)
                rk_lx.append(float(loc.x))
                rk_ly.append(float(loc.y))
                rk_lz.append(float(loc.z))
                rk_rw.append(float(rot.w))
                rk_rx.append(float(rot.x))
                rk_ry.append(float(rot.y))
                rk_rz.append(float(rot.z))
                rk_sx.append(float(scl.x))
                rk_sy.append(float(scl.y))
                rk_sz.append(float(scl.z))
            root.location = (rk_lx[0], rk_ly[0], rk_lz[0])
            root.rotation_quaternion = (rk_rw[0], rk_rx[0], rk_ry[0], rk_rz[0])
            root.scale = (rk_sx[0], rk_sy[0], rk_sz[0])
            root_fcurves = _ensure_fcurves(root, "OBJECT", f"DollyRoot_{name}")
            for idx_c, vals in enumerate((rk_lx, rk_ly, rk_lz)):
                _write_fcurve(root_fcurves, "location", idx_c, rk_frames, vals)
            for idx_c, vals in enumerate((rk_rw, rk_rx, rk_ry, rk_rz)):
                _write_fcurve(root_fcurves, "rotation_quaternion", idx_c, rk_frames, vals)
            for idx_c, vals in enumerate((rk_sx, rk_sy, rk_sz)):
                _write_fcurve(root_fcurves, "scale", idx_c, rk_frames, vals)
            hero_pos_native = first_mat.to_translation() if first_mat is not None else root.location
        else:
            mat = _source_object_matrix_native(
                hero.get("position", [0.0, 0.0, 0.0]),
                hero.get("angles", [0.0, 0.0, 0.0]),
                hero.get("scale", [1.0, 1.0, 1.0]),
            )
            loc, rot, scl = mat.decompose()
            root.location = loc
            root.rotation_quaternion = rot
            root.scale = scl
            hero_pos_native = loc

        env_tint = _sample_hero_sh2_env_tint(
            scene, map_col, hero_pos_native, lightmap_dc_exr=lightmap_dc_exr, dc_pix_cache=dc_pix_cache
        )

        armature_obj = None
        hero_meshes: list = []
        if glb and Path(glb).is_file():
            before = set(bpy.data.objects)
            bpy.ops.import_scene.gltf(filepath=str(glb))
            imported = _strip_gltf_bone_helpers([obj for obj in bpy.data.objects if obj not in before])
            _preserve_hard_edge_normals(imported)
            for obj in imported:
                if obj.type == "MESH" and (
                    obj.get("dolly_hidden_default_bodygroup")
                    or obj.name.casefold().endswith(".skeleton")
                ):
                    obj.hide_viewport = True
                    obj.hide_render = True
                    npr_totals["hero_hidden_bodygroups"] += 1
            _upgrade_source2_materials(imported, pack_images=True)
            st = _apply_hero_npr_shader(scene, imported, rim_strength=0.0, hero_name=name, env_tint=env_tint)
            npr_totals["hero_npr_cycles"] += st["hero_npr_cycles"]
            npr_totals["hero_npr_eevee53"] += st["hero_npr_eevee53"]
            for obj in imported:
                _move_to_collection(obj, heroes_col)
                if obj.parent is None:
                    obj.parent = root
                if obj.type == "MESH":
                    hero_meshes.append(obj)
                    if not obj.hide_render:
                        obj.visible_shadow = True
                    if ".vmdl_c." in obj.name:
                        short_m = obj.name.split(".vmdl_c.", 1)[1]
                        obj.name = f"{name} | {short_m}"
                if obj.type == "ARMATURE" and armature_obj is None:
                    armature_obj = obj
                    armature_obj.name = f"DollyRig | {name}"
                    if armature_obj.data is not None:
                        armature_obj.data.name = f"DollyRig | {name}"

        has_baked_anim = False
        if actor_bake is not None and armature_obj is not None:
            bst = _apply_actor_bake_to_hero(
                scene, armature_obj, hero_meshes, actor_bake, name,
                fps=fps, bake_fps=bake_fps,
            )
            npr_totals["baked_bones"] += bst["baked_bones"]
            npr_totals["baked_morphs"] += bst["baked_morphs"]
            npr_totals["cloth_colliders"] += bst["cloth_colliders"]
            has_baked_anim = bst["baked_bones"] > 0

        bone_tracks = hero.get("bone_keyframes") or {}
        if not has_baked_anim and armature_obj is not None and bone_tracks:
            lookup = {}
            for pb in armature_obj.pose.bones:
                lookup[pb.name.casefold()] = pb
                lookup[_fnv1a_bone_key_hex(pb.name)] = pb
            arm_fcurves = None
            for bone_name, keys in bone_tracks.items():
                pb = lookup.get(str(bone_name).casefold())
                if pb is None:
                    continue
                pb.rotation_mode = "QUATERNION"
                q_frames: list[int] = []
                qw: list[float] = []
                qx: list[float] = []
                qy: list[float] = []
                qz: list[float] = []
                p_frames: list[int] = []
                px: list[float] = []
                py: list[float] = []
                pz: list[float] = []
                prev_q = None
                for bk in keys:
                    frame = int(bk.get("frame", 0))
                    quat = bk.get("quat_wxyz")
                    if quat and len(quat) == 4:
                        q = Quaternion((float(quat[0]), float(quat[1]), float(quat[2]), float(quat[3])))
                        if q.magnitude > 1e-6:
                            q.normalize()
                            if prev_q is not None:
                                q.make_compatible(prev_q)
                            prev_q = q.copy()
                            q_frames.append(frame)
                            qw.append(float(q.w))
                            qx.append(float(q.x))
                            qy.append(float(q.y))
                            qz.append(float(q.z))
                    pos = bk.get("pos_u")
                    if pos and len(pos) == 3:
                        p_frames.append(frame)
                        px.append(float(pos[0]) * SOURCE_METRES)
                        py.append(float(pos[1]) * SOURCE_METRES)
                        pz.append(float(pos[2]) * SOURCE_METRES)
                if q_frames or p_frames:
                    if arm_fcurves is None:
                        arm_fcurves = _ensure_fcurves(armature_obj, "OBJECT", f"DollyRig_{name}")
                    escaped = pb.name.replace("\\", "\\\\").replace('"', '\\"')
                    if q_frames:
                        pb.rotation_quaternion = (qw[0], qx[0], qy[0], qz[0])
                        rpath = f'pose.bones["{escaped}"].rotation_quaternion'
                        for idx_c, vals in enumerate((qw, qx, qy, qz)):
                            _write_fcurve(arm_fcurves, rpath, idx_c, q_frames, vals)
                    if p_frames:
                        pb.location = Vector((px[0], py[0], pz[0]))
                        lpath = f'pose.bones["{escaped}"].location'
                        for idx_c, vals in enumerate((px, py, pz)):
                            _write_fcurve(arm_fcurves, lpath, idx_c, p_frames, vals)
            has_baked_anim = True

        if armature_obj is not None:
            try:
                rig_mod = _import_hero_rig_module()
                rig_st = rig_mod.build_hero_control_rig(
                    scene,
                    armature_obj,
                    hero_name=name,
                    has_baked_animation=has_baked_anim,
                )
                if rig_st.get("rigged"):
                    npr_totals["hero_rigs"] += 1
            except Exception as exc:
                print(f"[DollyRig] Warning: auto-rig skipped for {name}: {exc}")

        built += 1
    return built, npr_totals


def _build_stage_props(props: list[dict], props_col, *, scene_bake=None, fps: float = 60.0) -> int:
    import bpy

    baked_xforms = getattr(scene_bake, "xforms", {}) or {} if scene_bake is not None else {}
    bake_fps = float(getattr(scene_bake, "fps", fps) or fps) if scene_bake is not None else float(fps)
    built = 0
    for idx, prop in enumerate(props):
        glb = prop.get("glb_path")
        if not glb or not Path(glb).is_file():
            continue
        name = str(prop.get("name") or f"Prop_{idx + 1}")
        prop_uid = int(prop.get("uid") or 0)
        xf = baked_xforms.get(prop_uid) if prop_uid else None
        root = bpy.data.objects.new(f"DollyProp | {name}", None)
        root.rotation_mode = "QUATERNION"
        if prop_uid:
            root["dolly_uid"] = prop_uid
        moves = list(prop.get("moves") or [])
        if xf is not None and xf.samples:
            ratio = float(fps) / max(1e-3, bake_fps)
            moves = [
                {
                    "frame": int(round(fi * ratio)),
                    "position": [float(s[0]), float(s[1]), float(s[2])],
                    "angles": [float(s[3]), float(s[4]), float(s[5])],
                    "scale": [float(s[6]), float(s[6]), float(s[6])],
                    "visible": bool(xf.visible[fi]) if fi < len(xf.visible) else True,
                }
                for fi, s in enumerate(xf.samples)
            ]
        if moves:
            m_frames: list[int] = []
            lx, ly, lz, rw, rx, ry, rz, sx, sy, sz, hid = [], [], [], [], [], [], [], [], [], [], []
            prev_rot = None
            for mk in moves:
                mat = _source_object_matrix_native(
                    mk["position"],
                    mk.get("angles", [0.0, 0.0, 0.0]),
                    mk.get("scale", [1.0, 1.0, 1.0]),
                )
                loc, rot, scl = mat.decompose()
                if prev_rot is not None:
                    rot.make_compatible(prev_rot)
                prev_rot = rot.copy()
                m_frames.append(int(mk.get("frame", 0)))
                lx.append(float(loc.x)); ly.append(float(loc.y)); lz.append(float(loc.z))
                rw.append(float(rot.w)); rx.append(float(rot.x)); ry.append(float(rot.y)); rz.append(float(rot.z))
                sx.append(float(scl.x)); sy.append(float(scl.y)); sz.append(float(scl.z))
                hid.append(0.0 if mk.get("visible", True) else 1.0)
            root.location = (lx[0], ly[0], lz[0])
            root.rotation_quaternion = (rw[0], rx[0], ry[0], rz[0])
            root.scale = (sx[0], sy[0], sz[0])
            pf = _ensure_fcurves(root, "OBJECT", f"DollyProp_{name}")
            for c_i, vals in enumerate((lx, ly, lz)):
                _write_fcurve(pf, "location", c_i, m_frames, vals)
            for c_i, vals in enumerate((rw, rx, ry, rz)):
                _write_fcurve(pf, "rotation_quaternion", c_i, m_frames, vals)
            for c_i, vals in enumerate((sx, sy, sz)):
                _write_fcurve(pf, "scale", c_i, m_frames, vals)
            if any(h > 0.5 for h in hid):
                root.hide_render = hid[0] > 0.5
                root.hide_viewport = hid[0] > 0.5
                _write_fcurve(pf, "hide_render", 0, m_frames, hid, hold_frames=set(m_frames))
                _write_fcurve(pf, "hide_viewport", 0, m_frames, hid, hold_frames=set(m_frames))
        else:
            mat = _source_object_matrix_native(
                prop.get("position", [0.0, 0.0, 0.0]),
                prop.get("angles", [0.0, 0.0, 0.0]),
                prop.get("scale", [1.0, 1.0, 1.0]),
            )
            loc, rot, scl = mat.decompose()
            root.location = loc
            root.rotation_quaternion = rot
            root.scale = scl
            if not bool(prop.get("visible", True)):
                root.hide_viewport = True
                root.hide_render = True
        props_col.objects.link(root)
        before = set(bpy.data.objects)
        bpy.ops.import_scene.gltf(filepath=str(glb))
        imported = _strip_gltf_bone_helpers([obj for obj in bpy.data.objects if obj not in before])
        _preserve_hard_edge_normals(imported)
        _upgrade_source2_materials(imported, pack_images=True)
        _apply_npr_to_flagged_props(bpy.context.scene, imported, label=f"Prop_{name}")
        for obj in imported:
            _move_to_collection(obj, props_col)
            if obj.parent is None:
                obj.parent = root
            if obj.type == "MESH" and not obj.hide_render:
                obj.visible_shadow = True
        built += 1
    return built


def _drive_from_light_prop(target_struct, prop_path: str, light_data, data_path: str) -> None:
    _attach_driver(target_struct, prop_path, "SINGLE_PROP", id_type="LIGHT", id=light_data, data_path=data_path)


def _drive_from_obj_transform(target_struct, prop_path: str, obj, transform_type: str) -> None:
    _attach_driver(
        target_struct, prop_path, "TRANSFORMS",
        id=obj, transform_type=transform_type, transform_space="WORLD_SPACE",
    )


def _sample_actors_floor_sh2_dc(
    scene,
    map_col,
    actor_bases_native: list,
    *,
    lightmap_dc_exr: str = "",
    dc_pix_cache: dict | None = None,
) -> tuple[float, float, float] | None:
    from mathutils import Vector

    if map_col is None or not actor_bases_native:
        return None
    offsets = ((0.0, 0.0), (0.8, 0.0), (-0.8, 0.0), (0.0, 0.8), (0.0, -0.8))
    probe_rays = [
        (Vector((float(base[0]) + dx, float(base[1]) + dy, float(base[2]) + 1.4)), Vector((0.0, 0.0, -1.0)), 6.0)
        for base in actor_bases_native[:12]
        for dx, dy in offsets
    ]
    med = _sample_sh2_dc_median(scene, probe_rays, lightmap_dc_exr=lightmap_dc_exr, dc_pix_cache=dc_pix_cache)
    return None if med is None else (float(med[0]), float(med[1]), float(med[2]))


def _create_actor_shadow_subtractor_group(
    spot_obj,
    spot_data,
    ldir_toward_light,
    spot_deg: float,
    spot_blend: float,
):
    group, _ = _new_node_group(
        "Dolly | Actor Shadow Subtractor",
        inputs=(
            ("Base Color", "NodeSocketColor", (0.5, 0.5, 0.5, 1.0)), ("Metallic", "NodeSocketFloat", 0.0),
            ("Normal", "NodeSocketVector", (0.0, 0.0, 1.0)), ("Baked Emission", "NodeSocketColor", (0.0, 0.0, 0.0, 1.0)),
        ),
        outputs=(("Emission Color", "NodeSocketColor"),),
        replace=True,
    )
    b = _NB(group)
    inp, out = b.node("NodeGroupInput", (-1180, 0)), b.node("NodeGroupOutput", (1180, 0))
    geom = b.node("ShaderNodeNewGeometry", (-1180, -320))
    spos = b.node("ShaderNodeCombineXYZ", (-940, -180), label="Actor Shadow Light Pos",
                  inputs={"X": float(spot_obj.location.x), "Y": float(spot_obj.location.y), "Z": float(spot_obj.location.z)})
    for axis, ttype in (("X", "LOC_X"), ("Y", "LOC_Y"), ("Z", "LOC_Z")):
        _drive_from_obj_transform(spos.inputs[axis], "default_value", spot_obj, ttype)
    spow = b.val(spot_data.energy, (-940, -460), label="Actor Shadow Power (W)")
    _drive_from_light_prop(spow.outputs[0], "default_value", spot_data, "energy")
    scol = b.node("ShaderNodeCombineColor", (-940, 220), label="Actor Shadow Color",
                  inputs={"Red": float(spot_data.color[0]), "Green": float(spot_data.color[1]), "Blue": float(spot_data.color[2])})
    for ch, path in (("Red", "color[0]"), ("Green", "color[1]"), ("Blue", "color[2]")):
        _drive_from_light_prop(scol.inputs[ch], "default_value", spot_data, path)

    v_vec = b.v("SUBTRACT", spos.outputs["Vector"], geom.outputs["Position"], loc=(-720, -240))
    d2_safe = b.m("MAXIMUM", b.v("DOT_PRODUCT", v_vec, v_vec, loc=(-520, -340)), 1.0, loc=(-340, -340))
    l_vec = b.v("NORMALIZE", v_vec, loc=(-520, -140))
    cos_outer = math.cos(math.radians(spot_deg) * 0.5)
    cos_inner = cos_outer + spot_blend * (1.0 - cos_outer)
    cos_a = b.v("DOT_PRODUCT", l_vec, (float(ldir_toward_light.x), float(ldir_toward_light.y), float(ldir_toward_light.z)),
                loc=(-340, -120))
    att = b.map_range(cos_a, cos_outer, max(cos_outer + 1e-4, cos_inner), 0.0, 1.0, loc=(-140, -120), interp="SMOOTHSTEP")
    ndotl_pos = b.m("MAXIMUM", b.v("DOT_PRODUCT", inp.outputs["Normal"], l_vec, loc=(-340, 60)), 0.0, loc=(-140, 60))
    one_m = b.m("SUBTRACT", 1.0, inp.outputs["Metallic"], loc=(-140, 220), clamp=True)
    inv_d2 = b.m("DIVIDE", b.m("MULTIPLY", spow.outputs[0], 0.96 / (4.0 * math.pi * math.pi), loc=(-340, -480)),
                 d2_safe, loc=(-140, -400))
    m3 = b.m("MULTIPLY", b.m("MULTIPLY", b.m("MULTIPLY", inv_d2, att, loc=(80, -240)), ndotl_pos, loc=(260, -140)),
             one_m, loc=(440, -40))
    delta_l = b.v("SCALE", b.v("MULTIPLY", inp.outputs["Base Color"], scol.outputs["Color"], loc=(440, 180)), m3, loc=(640, 80))
    b.link(b.v("MAXIMUM", b.v("SUBTRACT", inp.outputs["Baked Emission"], delta_l, loc=(820, 40)),
               (0.0, 0.0, 0.0), loc=(1000, 40)), out.inputs["Emission Color"])
    return group


def _setup_actor_shadow_casting(
    scene,
    env: dict,
    *,
    map_col,
    heroes_col,
    props_col,
    map_lights_col,
    is_indoor_shot: bool = False,
    lightmap_dc_exr: str = "",
    dc_pix_cache: dict | None = None,
) -> dict:
    """Enable live dynamic shadows from ``DollyHeroes`` and ``DollyProps`` onto baked map floors.

    Source 2 baked SH2 lightmaps emit ~70-88% of floor illumination via ``Emission`` so live Blender
    lights alone cannot carve shadows under spawned heroes or Stage props. Adding a shadow-linked
    localized ``SPOT`` light (``blocker_collection = DollyShadowCasters`` linking ``DollyHeroes`` and
    ``DollyProps``, ``receiver_collection = DollyMap``) paired with exact analytical subtraction inside
    ``Dolly | Source 2 BakedSH2`` and ``Dolly | Local Light Probe`` produces crisp, soft, real-time
    shadows in BOTH EEVEE 5.3 and Cycles 5.3 with zero unshadowed map drift and zero shadow-pool overflow.
    """
    import bpy
    from mathutils import Vector

    if map_col is None:
        return {"actor_shadow_light": False, "actor_shadow_casters": 0}

    caster_meshes = []
    for col in (heroes_col, props_col):
        if col is None:
            continue
        for o in col.all_objects:
            if o.type == "MESH" and not o.hide_render and o.data and len(o.data.vertices) > 0:
                o.visible_shadow = True
                caster_meshes.append(o)

    if not caster_meshes:
        return {"actor_shadow_light": False, "actor_shadow_casters": 0}

    # Only wire BakedSH2/Probe radiometric subtraction when lightmapped/probed map groups exist.
    baked_groups = [
        bpy.data.node_groups.get(gname)
        for gname in ("Dolly | Source 2 BakedSH2", "Dolly | Source 2 BakedSH2 (DC)", "Dolly | Local Light Probe")
    ]
    baked_groups = [g for g in baked_groups if g is not None]
    if not baked_groups:
        return {"actor_shadow_light": False, "actor_shadow_casters": len(caster_meshes)}

    f_start = int(scene.frame_start)
    f_end = int(scene.frame_end)
    sample_frames = sorted({f_start, (f_start + f_end) // 2, f_end}) if f_end > f_start else [f_start]
    pts: list[Vector] = []
    actor_bases: list[Vector] = []
    for fr in sample_frames:
        scene.frame_set(fr)
        bpy.context.view_layer.update()
        for o in caster_meshes:
            mw = o.matrix_world
            bpts = [mw @ Vector(b) for b in o.bound_box]
            pts.extend(bpts)
            if fr == f_start and bpts:
                cx = 0.5 * (min(p.x for p in bpts) + max(p.x for p in bpts))
                cy = 0.5 * (min(p.y for p in bpts) + max(p.y for p in bpts))
                cz = min(p.z for p in bpts)
                actor_bases.append(Vector((cx, cy, cz)))
    scene.frame_set(f_start)
    bpy.context.view_layer.update()

    if not pts:
        return {"actor_shadow_light": False, "actor_shadow_casters": 0}

    cmin = Vector((min(p.x for p in pts), min(p.y for p in pts), min(p.z for p in pts)))
    cmax = Vector((max(p.x for p in pts), max(p.y for p in pts), max(p.z for p in pts)))
    center = Vector((0.5 * (cmin.x + cmax.x), 0.5 * (cmin.y + cmax.y), cmin.z))
    radius_xy = max(1.8, math.hypot(cmax.x - cmin.x, cmax.y - cmin.y) * 0.5)
    height_span = max(2.0, cmax.z - cmin.z)

    raw_sun_bright = float(env.get("sun_brightness", 0.0) or 0.0)
    ldir = Vector((0.08, -0.06, 0.995)).normalized()
    if raw_sun_bright > 0.05 and not is_indoor_shot:
        raw_sdir = env.get("sun_direction_source")
        if raw_sdir and len(raw_sdir) >= 3:
            sv = Vector(_source_vec_to_native(raw_sdir))
            if sv.length > 1e-4:
                sv.normalize()
                if sv.z < 0.45:
                    sv.z = 0.45
                    sv.normalize()
                ldir = sv

    baked_gain = float(scene.get("dolly_baked_light_gain", 1.0))
    baked_mix = float(scene.get("dolly_baked_light_mix", 0.88))
    floor_dc = _sample_actors_floor_sh2_dc(
        scene, map_col, actor_bases, lightmap_dc_exr=lightmap_dc_exr, dc_pix_cache=dc_pix_cache
    )
    if floor_dc is not None:
        baked_em_f = [c * 0.2820948 * 1.50 * baked_gain * baked_mix for c in floor_dc]
        target_rgb = [c * 8.4 for c in baked_em_f]
        peak = max(target_rgb)
        max_e = 0.78 if is_indoor_shot else 1.15
        e_floor = max(0.42, min(max_e, peak))
        if peak > 1e-4:
            lcolor = tuple(max(0.58, min(1.0, c / peak)) for c in target_rgb)
        else:
            lcolor = (1.0, 0.90, 0.78) if is_indoor_shot else (0.76, 0.80, 1.0)
    else:
        e_floor = 0.65 if is_indoor_shot else 0.95
        lcolor = (1.0, 0.90, 0.78) if is_indoor_shot else (0.76, 0.80, 1.0)

    casters_col = bpy.data.collections.get("DollyShadowCasters")
    if casters_col is None:
        casters_col = bpy.data.collections.new("DollyShadowCasters")
    for sub_col in (heroes_col, props_col):
        if sub_col is not None and sub_col.name not in casters_col.children:
            casters_col.children.link(sub_col)

    spot_deg = 56.0
    spot_blend = 0.35
    dist = max(20.0, min(85.0, radius_xy * 2.6 + height_span * 1.5))
    spot_pos = center + ldir * dist
    power_w = e_floor * 4.0 * math.pi * (dist ** 2)
    soft_radius = max(0.85, min(2.2, dist * 0.052))

    ld = bpy.data.lights.new("Dolly | Actor Shadow Light", type="SPOT")
    ld.energy = power_w
    ld.color = lcolor
    ld.spot_size = math.radians(spot_deg)
    ld.spot_blend = spot_blend
    ld.shadow_soft_size = soft_radius
    if hasattr(ld, "use_shadow"):
        ld.use_shadow = True
    if hasattr(ld, "specular_factor"):
        ld.specular_factor = 0.0
    if hasattr(ld, "volume_factor"):
        ld.volume_factor = 0.0
    if hasattr(ld, "shadow_maximum_resolution"):
        ld.shadow_maximum_resolution = max(0.012, min(0.04, dist * 0.00075))

    lo = bpy.data.objects.new("Dolly | Actor Shadow Light", ld)
    lo.rotation_mode = "QUATERNION"
    lo.rotation_quaternion = (-ldir).to_track_quat("-Z", "Y")
    lo.location = spot_pos
    if hasattr(lo, "visible_volume_scatter"):
        lo.visible_volume_scatter = False
    (map_lights_col or scene.collection).objects.link(lo)
    if hasattr(lo, "light_linking"):
        lo.light_linking.blocker_collection = casters_col
        lo.light_linking.receiver_collection = map_col

    sub_grp = _create_actor_shadow_subtractor_group(lo, ld, ldir, spot_deg, spot_blend)

    # Wire the single compact Dolly | Actor Shadow Subtractor node into BakedSH2 & Local Light Probe.
    for grp in baked_groups:
        nt = grp
        out = next((n for n in nt.nodes if n.type == "GROUP_OUTPUT"), None)
        inp = next((n for n in nt.nodes if n.type == "GROUP_INPUT"), None)
        if out is None or inp is None:
            continue
        bc_in = out.inputs.get("Base Color")
        em_in = out.inputs.get("Emission Color")
        if not bc_in or not bc_in.is_linked or not em_in or not em_in.is_linked:
            continue
        bc_sock = bc_in.links[0].from_socket
        em_sock = em_in.links[0].from_socket
        em_sum_node = em_sock.node
        if em_sum_node.type == "VECT_MATH" and em_sum_node.operation == "ADD" and em_sum_node.inputs[0].is_linked:
            baked_em_sock = em_sum_node.inputs[0].links[0].from_socket
            target_em_input = em_sum_node.inputs[0]
        else:
            baked_em_sock = em_sock
            target_em_input = em_in

        geom = next((n for n in nt.nodes if n.type == "NEW_GEOMETRY"), None)
        if geom is None:
            geom = nt.nodes.new("ShaderNodeNewGeometry")
            geom.location = (640, -760)
        n_sock = geom.outputs["Normal"]
        if "Normal" in inp.outputs:
            n_len = nt.nodes.new("ShaderNodeVectorMath")
            n_len.operation = "LENGTH"
            n_len.location = (640, -640)
            nt.links.new(inp.outputs["Normal"], n_len.inputs[0])
            has_n = nt.nodes.new("ShaderNodeMath")
            has_n.operation = "GREATER_THAN"
            has_n.inputs[1].default_value = 0.001
            has_n.location = (800, -640)
            nt.links.new(n_len.outputs["Value"], has_n.inputs[0])
            nsel = nt.nodes.new("ShaderNodeMix")
            nsel.data_type = "VECTOR"
            nsel.location = (960, -680)
            nt.links.new(has_n.outputs[0], nsel.inputs["Factor"])
            nt.links.new(geom.outputs["Normal"], nsel.inputs["A"])
            nt.links.new(inp.outputs["Normal"], nsel.inputs["B"])
            n_sock = nsel.outputs["Result"]

        sub_node = nt.nodes.new("ShaderNodeGroup")
        sub_node.name = "Dolly | Actor Shadow Subtractor"
        sub_node.label = "Dolly | Actor Shadow Subtractor"
        sub_node.node_tree = sub_grp
        sub_node.location = (1080, -320)
        nt.links.new(bc_sock, sub_node.inputs["Base Color"])
        if "Metallic" in inp.outputs:
            nt.links.new(inp.outputs["Metallic"], sub_node.inputs["Metallic"])
        nt.links.new(n_sock, sub_node.inputs["Normal"])
        nt.links.new(baked_em_sock, sub_node.inputs["Baked Emission"])
        nt.links.new(sub_node.outputs["Emission Color"], target_em_input)

    return {
        "actor_shadow_light": True,
        "actor_shadow_irradiance": round(e_floor, 3),
        "actor_shadow_casters": len(caster_meshes),
    }


def _update_eevee_volumetric_end(scene, env: dict, cam_spec: dict | None = None) -> float:
    """Dynamically scale EEVEE ``volumetric_end`` from active fog volumes / shot far distance."""
    eevee = getattr(scene, "eevee", None)
    if eevee is None or not hasattr(eevee, "volumetric_end"):
        return 150.0

    cam_samples = (cam_spec or {}).get("samples") or []
    cam_pts = [
        _source_pos_to_native_m(s["position"])
        for s in cam_samples
        if isinstance(s, dict) and s.get("position")
    ]
    far_candidates: list[float] = []
    fvs = (env or {}).get("active_fog_volumes") or []
    for fv in fvs:
        org = fv.get("origin") or [0.0, 0.0, 0.0]
        bmin = fv.get("box_mins") or [-256.0, -256.0, -256.0]
        bmax = fv.get("box_maxs") or [256.0, 256.0, 256.0]
        c_nat = _source_pos_to_native_m((
            float(org[0]) + 0.5 * (float(bmin[0]) + float(bmax[0])),
            float(org[1]) + 0.5 * (float(bmin[1]) + float(bmax[1])),
            float(org[2]) + 0.5 * (float(bmin[2]) + float(bmax[2])),
        ))
        rad_m = 0.5 * math.sqrt(
            (float(bmax[0]) - float(bmin[0])) ** 2
            + (float(bmax[1]) - float(bmin[1])) ** 2
            + (float(bmax[2]) - float(bmin[2])) ** 2
        ) * SOURCE_METRES
        if cam_pts:
            for cp in cam_pts:
                d = math.sqrt((c_nat[0] - cp[0]) ** 2 + (c_nat[1] - cp[1]) ** 2 + (c_nat[2] - cp[2]) ** 2)
                far_candidates.append(d + rad_m + 12.0)
        else:
            far_candidates.append(rad_m * 2.0 + 32.0)

    fog_end_u = float((env or {}).get("fog_end_u") or 0.0)
    if fog_end_u > 0.0:
        far_candidates.append(fog_end_u * SOURCE_METRES)

    if far_candidates:
        vol_end = max(40.0, min(600.0, max(far_candidates)))
    else:
        vol_end = 150.0
    try:
        eevee.volumetric_end = float(vol_end)
    except Exception:
        pass
    return float(vol_end)


def _wire_stage_light_cycles_nodes(ldata, color_rgb, range_m: float) -> None:
    """Wire direct-only (Diffuse Depth < 0.5) + SMOOTHSTEP range cutoff on Cycles Stage lights."""
    try:
        ldata.use_nodes = True
        nt = ldata.node_tree
        if nt is None:
            return
        nt.nodes.clear()
        b = _NB(nt)
        lp = b.node("ShaderNodeLightPath", (-520, 120))
        direct_only = b.m("LESS_THAN", lp.outputs["Diffuse Depth"], 0.5, loc=(-300, 180))
        fade_start = max(0.5, float(range_m) * 0.72)
        fade_end = max(fade_start + 0.5, float(range_m))
        range_fade = b.map_range(
            lp.outputs["Ray Length"], fade_start, fade_end, 1.0, 0.0,
            (-300, -40), interp="SMOOTHSTEP", clamp=True,
        )
        eff_str = b.m("MULTIPLY", direct_only, range_fade, loc=(-80, 60))
        em = b.node(
            "ShaderNodeEmission", (120, 60),
            inputs={"Color": (1.0, 1.0, 1.0, 1.0), "Strength": eff_str},
        )
        out = b.node("ShaderNodeOutputLight", (340, 60))
        b.link(em.outputs["Emission"], out.inputs["Surface"])
    except Exception:
        pass


def _build_stage_lights(
    lights: list[dict],
    lights_col,
    *,
    scene=None,
    scene_bake=None,
    fps: float = 60.0,
) -> int:
    import bpy

    baked_xforms = getattr(scene_bake, "xforms", {}) or {} if scene_bake is not None else {}
    bake_fps = float(getattr(scene_bake, "fps", fps) or fps) if scene_bake is not None else float(fps)
    built = 0
    for idx, lspec in enumerate(lights):
        kind = str(lspec.get("kind", "POINT")).upper()
        if kind not in {"POINT", "SPOT", "AREA", "SUN"}:
            kind = "POINT"
        name = str(lspec.get("name") or f"Light_{idx + 1}")
        l_uid = int(lspec.get("uid") or 0)
        ldata = bpy.data.lights.new(f"DollyLight | {name}", type=kind)
        col = lspec.get("color", [1.0, 1.0, 1.0])
        ldata.color = (float(col[0]), float(col[1]), float(col[2]))
        ldata.energy = max(0.0, float(lspec.get("energy", 100.0)))
        radius_u = max(16.0, float(lspec.get("radius", 512.0) or 512.0))
        range_m = max(1.0, radius_u * SOURCE_METRES)
        softness = max(0.0, min(1.0, float(lspec.get("softness", 0.0) or 0.0)))
        lum_scale = max(0.1, float(lspec.get("luminaire_scale", 1.0) or 1.0))
        cast_shadows = bool(lspec.get("cast_shadows", True))

        if hasattr(ldata, "use_shadow"):
            ldata.use_shadow = cast_shadows
        if hasattr(ldata, "shadow_soft_size"):
            ldata.shadow_soft_size = max(0.04, (0.12 + softness * 0.65) * lum_scale)
        if hasattr(ldata, "volume_factor"):
            ldata.volume_factor = 0.0
        if hasattr(ldata, "use_custom_distance") and kind != "SUN":
            ldata.use_custom_distance = True
            ldata.cutoff_distance = range_m

        if kind == "SPOT":
            outer_deg = float(lspec.get("outer_cone") or (float(lspec.get("spot_angle_deg", 60.0)) * 0.5))
            inner_deg = float(lspec.get("inner_cone", 0.0) or 0.0)
            ldata.spot_size = math.radians(max(5.0, min(175.0, outer_deg * 2.0)))
            cone_ratio = max(0.0, min(1.0, (outer_deg - inner_deg) / max(1e-3, outer_deg))) if outer_deg > 0.0 else 0.25
            ldata.spot_blend = max(0.0, min(1.0, max(softness, cone_ratio)))
        elif kind == "AREA":
            ldata.size = max(0.15, 0.8 * lum_scale)

        if kind != "SUN":
            _wire_stage_light_cycles_nodes(ldata, col, range_m)

        lobj = bpy.data.objects.new(f"DollyLight | {name}", ldata)
        lobj.rotation_mode = "QUATERNION"
        if hasattr(lobj, "visible_volume_scatter"):
            lobj.visible_volume_scatter = False

        xf = baked_xforms.get(l_uid) if l_uid else None
        moves = list(lspec.get("moves") or [])
        if xf is not None and xf.samples:
            ratio = float(fps) / max(1e-3, bake_fps)
            base_by_frame = {int(m.get("frame", 0)): m for m in moves}
            merged_moves = []
            for fi, s in enumerate(xf.samples):
                fr = int(round(fi * ratio))
                entry = dict(base_by_frame.get(fr, {}))
                entry["frame"] = fr
                entry["position"] = [float(s[0]), float(s[1]), float(s[2])]
                entry["angles"] = [float(s[3]), float(s[4]), float(s[5])]
                entry["visible"] = bool(xf.visible[fi]) if fi < len(xf.visible) else True
                merged_moves.append(entry)
            moves = merged_moves

        m_frames: list[int] = []
        hid: list[float] = []
        e_frames: list[int] = []
        e_vals: list[float] = []
        if moves:
            lx, ly, lz, rw, rx, ry, rz = [], [], [], [], [], [], []
            prev_rot = None
            for mk in moves:
                fr = int(mk.get("frame", 0))
                ang = mk.get("angles") or [float(lspec.get("pitch", 0.0)), float(lspec.get("yaw", 0.0)), float(lspec.get("roll", 0.0))]
                mat = _camera_matrix_native(mk["position"], float(ang[0]), float(ang[1]), float(ang[2]))
                loc, rot, _scl = mat.decompose()
                if prev_rot is not None:
                    rot.make_compatible(prev_rot)
                prev_rot = rot.copy()
                m_frames.append(fr)
                lx.append(float(loc.x)); ly.append(float(loc.y)); lz.append(float(loc.z))
                rw.append(float(rot.w)); rx.append(float(rot.x)); ry.append(float(rot.y)); rz.append(float(rot.z))
                hid.append(0.0 if mk.get("visible", True) else 1.0)
                if "energy" in mk:
                    e_frames.append(fr)
                    e_vals.append(max(0.0, float(mk["energy"])))
            lobj.location = (lx[0], ly[0], lz[0])
            lobj.rotation_quaternion = (rw[0], rx[0], ry[0], rz[0])
            lf = _ensure_fcurves(lobj, "OBJECT", f"DollyLight_{name}")
            for c_i, vals in enumerate((lx, ly, lz)):
                _write_fcurve(lf, "location", c_i, m_frames, vals)
            for c_i, vals in enumerate((rw, rx, ry, rz)):
                _write_fcurve(lf, "rotation_quaternion", c_i, m_frames, vals)
            if any(h > 0.5 for h in hid):
                lobj.hide_render = hid[0] > 0.5
                lobj.hide_viewport = hid[0] > 0.5
                _write_fcurve(lf, "hide_render", 0, m_frames, hid, hold_frames=set(m_frames))
                _write_fcurve(lf, "hide_viewport", 0, m_frames, hid, hold_frames=set(m_frames))
            if e_frames:
                ldata.energy = e_vals[0]
                df = _ensure_fcurves(ldata, "LIGHT", f"DollyLightData_{name}")
                _write_fcurve(df, "energy", 0, e_frames, e_vals)
        else:
            mat = _camera_matrix_native(
                lspec.get("position", [0.0, 0.0, 80.0]),
                float(lspec.get("pitch", 0.0)),
                float(lspec.get("yaw", 0.0)),
                float(lspec.get("roll", 0.0)),
            )
            loc, rot, _scl = mat.decompose()
            lobj.location = loc
            lobj.rotation_quaternion = rot
            if not bool(lspec.get("visible", True)):
                lobj.hide_viewport = True
                lobj.hide_render = True

        lights_col.objects.link(lobj)

        # When volumetric_fog is enabled on a Stage light, spawn a dedicated volume-twin light
        # linked strictly to DollyVolumetricFog so surface lights stay fog-isolated.
        if bool(lspec.get("volumetric_fog", False)):
            vdata = bpy.data.lights.new(f"DollyLightVol | {name}", type=kind)
            vdata.color = ldata.color
            vdata.energy = ldata.energy * 0.35
            if kind == "SPOT":
                vdata.spot_size = ldata.spot_size
                vdata.spot_blend = max(0.5, ldata.spot_blend)
            for attr, val in (
                ("diffuse_factor", 0.0),
                ("specular_factor", 0.0),
                ("transmission_factor", 0.0),
                ("volume_factor", 1.0),
                ("use_shadow", False),
                ("shadow_soft_size", max(0.5, getattr(ldata, "shadow_soft_size", 0.5))),
            ):
                if hasattr(vdata, attr):
                    setattr(vdata, attr, val)
            vobj = bpy.data.objects.new(f"DollyLightVol | {name}", vdata)
            vobj.rotation_mode = "QUATERNION"
            vobj.parent = lobj
            vobj.location = (0.0, 0.0, 0.0)
            vobj.rotation_quaternion = (1.0, 0.0, 0.0, 0.0)
            vobj.hide_viewport = lobj.hide_viewport
            vobj.hide_render = lobj.hide_render
            if moves:
                if any(h > 0.5 for h in hid):
                    vf = _ensure_fcurves(vobj, "OBJECT", f"DollyLightVol_{name}")
                    _write_fcurve(vf, "hide_render", 0, m_frames, hid, hold_frames=set(m_frames))
                    _write_fcurve(vf, "hide_viewport", 0, m_frames, hid, hold_frames=set(m_frames))
                if e_frames:
                    vdf = _ensure_fcurves(vdata, "LIGHT", f"DollyLightVolData_{name}")
                    _write_fcurve(vdf, "energy", 0, e_frames, [ev * 0.35 for ev in e_vals])
            vobj.visible_camera = False
            vobj.visible_diffuse = False
            vobj.visible_glossy = False
            vobj.visible_transmission = False
            if hasattr(vobj, "visible_volume_scatter"):
                vobj.visible_volume_scatter = True
            if scene is not None:
                fog_col = _ensure_collection(scene, "DollyVolumetricFog")
                if hasattr(vobj, "light_linking"):
                    vobj.light_linking.receiver_collection = fog_col
                fog_col.objects.link(vobj)
            else:
                lights_col.objects.link(vobj)

        built += 1
    return built


def _decimate_keep_centers(keep_centers: list, cell_m: float) -> list:
    """Spatially decimate ``keep_centers`` on a voxel grid so replay occlusion culling stays O(N)."""
    if len(keep_centers) <= 1 or cell_m <= 0.0:
        return list(keep_centers)
    inv = 1.0 / float(cell_m)
    seen: set[tuple[int, int, int]] = set()
    out = []
    for pt in keep_centers:
        key = (
            int(math.floor(float(pt[0]) * inv)),
            int(math.floor(float(pt[1]) * inv)),
            int(math.floor(float(pt[2]) * inv)),
        )
        if key not in seen:
            seen.add(key)
            out.append(pt)
    return out


def _build_map_bvh(map_objs: list):
    """Build a combined world-space BVHTree over visible map meshes for fast raycasting."""
    from mathutils.bvhtree import BVHTree

    verts = []
    polys = []
    v_off = 0
    for o in map_objs:
        if o.hide_viewport or not o.data or len(o.data.polygons) == 0:
            continue
        mw = o.matrix_world
        me = o.data
        nv = len(me.vertices)
        verts.extend(mw @ v.co for v in me.vertices)
        for p in me.polygons:
            if len(p.vertices) == 3:
                polys.append((p.vertices[0] + v_off, p.vertices[1] + v_off, p.vertices[2] + v_off))
            elif len(p.vertices) > 3:
                v0 = p.vertices[0] + v_off
                for i in range(1, len(p.vertices) - 1):
                    polys.append((v0, p.vertices[i] + v_off, p.vertices[i + 1] + v_off))
        v_off += nv
    if not polys:
        return None
    return BVHTree.FromPolygons(verts, polys)


def _occlusion_cull_map(
    scene,
    map_col,
    shell_col,
    cam_obj,
    actor_positions_source: list,
    sun_dir_source: list | tuple | None = None,
    *,
    voxel_m: float = 4.0,
    shadow_voxel_m: float = 8.0,
    near_keep_m: float = 20.0,
    far_m: float = 260.0,
) -> dict:
    import bmesh
    import bpy
    from mathutils import Vector
    import numpy as np

    started = time.monotonic()
    map_objs = [o for o in list(map_col.all_objects) if o.type == "MESH" and o.data and len(o.data.polygons) > 0]
    if not map_objs or cam_obj is None:
        return {"occlusion_culled": False}

    temp_hidden = []
    for o in map_objs:
        if o.material_slots and all(
            s.material is not None and any(
                tok in s.material.name.casefold()
                for tok in (
                    "overlay", "decal", "glass", "cosmic_veil", "veil",
                    "foliage", "leaf", "leaves", "vine", "ivy", "wire", "cable",
                )
            )
            for s in o.material_slots
        ):
            o.hide_viewport = True
            temp_hidden.append(o)

    f_start = int(scene.frame_start)
    f_end = int(scene.frame_end)
    if f_end > f_start:
        n_frames = min(8, (f_end - f_start) + 1)
        sample_frames = sorted({int(round(f_start + i * (f_end - f_start) / max(1, n_frames - 1))) for i in range(n_frames)})
    else:
        sample_frames = [f_start]

    sun_dir = None
    if sun_dir_source and len(sun_dir_source) >= 3:
        sv = Vector(_source_vec_to_native(sun_dir_source))
        if sv.length > 1e-4:
            sun_dir = sv.normalized()

    hit_voxels: set[tuple[int, int, int]] = set()
    shadow_voxels: set[tuple[int, int, int]] = set()
    cam_points: list[np.ndarray] = []
    inv_vox = 1.0 / float(voxel_m)
    inv_shd = 1.0 / float(shadow_voxel_m)

    bvh = None
    try:
        bvh = _build_map_bvh(map_objs)
    except Exception:
        bvh = None

    for fi, frame_idx in enumerate(sample_frames):
        scene.frame_set(frame_idx)
        depsgraph = None if bvh is not None else bpy.context.evaluated_depsgraph_get()
        cmat = cam_obj.matrix_world
        cpos = cmat.translation
        cam_points.append(np.array([cpos.x, cpos.y, cpos.z], dtype=np.float32))
        vframe = [cmat @ Vector(v) for v in cam_obj.data.view_frame(scene=scene)]
        tr, br, bl, tl = vframe[0], vframe[1], vframe[2], vframe[3]
        right = (cmat.to_3x3() @ Vector((1.0, 0.0, 0.0))).normalized()
        up = (cmat.to_3x3() @ Vector((0.0, 1.0, 0.0))).normalized()
        fwd = (cmat.to_3x3() @ Vector((0.0, 0.0, -1.0))).normalized()

        probes: list[tuple[Vector, int, int, bool]] = [(Vector((0.0, 0.0, 0.0)), 160, 90, True)]
        if fi == 0 or fi == len(sample_frames) - 1:
            probes.extend([
                (right * 2.0, 64, 36, False),
                (-right * 2.0, 64, 36, False),
                (up * 1.5, 64, 36, False),
                (fwd * 3.0, 64, 36, False),
            ])

        for off, w, h, trace_sun in probes:
            o_pos = cpos + off
            for y in range(h):
                v = (y + 0.5) / h
                left_p = tl.lerp(bl, v)
                right_p = tr.lerp(br, v)
                for x in range(w):
                    u = (x + 0.5) / w
                    pt = left_p.lerp(right_p, u) + off
                    direction = (pt - o_pos).normalized()
                    if bvh is not None:
                        loc, nrm, _fidx, _dist = bvh.ray_cast(o_pos, direction, far_m)
                        ok = loc is not None
                    else:
                        ok, loc, nrm, _fidx, hit_obj, _mat = scene.ray_cast(depsgraph, o_pos, direction, distance=far_m)
                        ok = ok and hit_obj is not None
                    if ok:
                        hit_voxels.add((
                            int(math.floor(loc.x * inv_vox)),
                            int(math.floor(loc.y * inv_vox)),
                            int(math.floor(loc.z * inv_vox)),
                        ))
                        if trace_sun and sun_dir is not None and (x % 3 == 0) and (y % 3 == 0):
                            s_orig = loc + nrm * 0.12
                            if bvh is not None:
                                s_loc, _sn, _sf, _sd = bvh.ray_cast(s_orig, sun_dir, 220.0)
                                s_ok = s_loc is not None
                            else:
                                s_ok, s_loc, _sn, _sf, s_obj, _sm = scene.ray_cast(
                                    depsgraph, s_orig, sun_dir, distance=220.0
                                )
                                s_ok = s_ok and s_obj is not None
                            if s_ok:
                                shadow_voxels.add((
                                    int(math.floor(s_loc.x * inv_shd)),
                                    int(math.floor(s_loc.y * inv_shd)),
                                    int(math.floor(s_loc.z * inv_shd)),
                                ))
    del bvh

    for o in temp_hidden:
        o.hide_viewport = False

    if not hit_voxels:
        return {"occlusion_culled": False}

    bias = 32768
    stride = 65536

    def _pack_dilated(vset: set[tuple[int, int, int]]) -> np.ndarray:
        dil: set[tuple[int, int, int]] = set()
        for vx, vy, vz in vset:
            for dx in (-1, 0, 1):
                for dy in (-1, 0, 1):
                    for dz in (-1, 0, 1):
                        dil.add((vx + dx, vy + dy, vz + dz))
        arr = np.array(
            [((vx + bias) * stride + (vy + bias)) * stride + (vz + bias) for vx, vy, vz in dil],
            dtype=np.int64,
        )
        arr.sort()
        return arr

    dilated_keys = _pack_dilated(hit_voxels)
    shadow_keys = _pack_dilated(shadow_voxels) if shadow_voxels else np.empty(0, dtype=np.int64)

    keep_centers = list(cam_points)
    for ap in actor_positions_source or []:
        if len(ap) >= 3:
            keep_centers.append(np.array(_source_pos_to_native_m(ap), dtype=np.float32))
    # Spatially decimate keep_centers so long replay captures stay O(verts * unique cells).
    keep_centers = _decimate_keep_centers(keep_centers, max(2.0, 0.25 * float(near_keep_m)))
    near_r2 = float(near_keep_m) ** 2

    polys_before = 0
    polys_after = 0
    objs_removed = 0
    shd_verts_list: list[np.ndarray] = []
    shd_faces_list: list[np.ndarray] = []
    shd_voff = 0

    for o in map_objs:
        mesh = o.data
        n = len(mesh.polygons)
        polys_before += n
        centers = np.empty(n * 3, dtype=np.float32)
        mesh.polygons.foreach_get("center", centers)
        centers = centers.reshape(n, 3)

        nv_m = len(mesh.vertices)
        vco = np.empty(nv_m * 3, dtype=np.float32)
        mesh.vertices.foreach_get("co", vco)
        vco = vco.reshape(nv_m, 3)

        vert_keep = np.zeros(nv_m, dtype=bool)
        for pt in keep_centers:
            vdiff = vco - pt
            vert_keep |= (np.sum(vdiff * vdiff, axis=1) <= near_r2)
        vrem = np.flatnonzero(~vert_keep)
        if vrem.size > 0:
            vvox = np.floor(vco[vrem] * inv_vox).astype(np.int64)
            vkeys = ((vvox[:, 0] + bias) * stride + (vvox[:, 1] + bias)) * stride + (vvox[:, 2] + bias)
            vpos = np.searchsorted(dilated_keys, vkeys)
            vpos_c = np.minimum(vpos, dilated_keys.size - 1)
            vert_keep[vrem[(vpos < dilated_keys.size) & (dilated_keys[vpos_c] == vkeys)]] = True

        lstart = np.empty(n, dtype=np.int32)
        ltotal = np.empty(n, dtype=np.int32)
        mesh.polygons.foreach_get("loop_start", lstart)
        mesh.polygons.foreach_get("loop_total", ltotal)
        lverts = np.empty(len(mesh.loops), dtype=np.int32)
        mesh.loops.foreach_get("vertex_index", lverts)

        keep = np.zeros(n, dtype=bool)
        is_tri = (ltotal == 3)
        if np.any(is_tri):
            ls_tri = lstart[is_tri]
            keep[is_tri] = vert_keep[lverts[ls_tri]] | vert_keep[lverts[ls_tri + 1]] | vert_keep[lverts[ls_tri + 2]]
        if not np.all(is_tri):
            for fi_p in np.flatnonzero(~is_tri):
                s0 = int(lstart[fi_p])
                s1 = s0 + int(ltotal[fi_p])
                if np.any(vert_keep[lverts[s0:s1]]):
                    keep[fi_p] = True

        for pt in keep_centers:
            diff = centers - pt
            keep |= (np.sum(diff * diff, axis=1) <= near_r2)

        rem_idx = np.flatnonzero(~keep)
        if rem_idx.size > 0:
            vox = np.floor(centers[rem_idx] * inv_vox).astype(np.int64)
            keys = ((vox[:, 0] + bias) * stride + (vox[:, 1] + bias)) * stride + (vox[:, 2] + bias)
            pos = np.searchsorted(dilated_keys, keys)
            pos_clamped = np.minimum(pos, dilated_keys.size - 1)
            hit_mask = (pos < dilated_keys.size) & (dilated_keys[pos_clamped] == keys)
            keep[rem_idx[hit_mask]] = True

        dead_idx = np.flatnonzero(~keep)
        if dead_idx.size > 0 and shadow_keys.size > 0 and shell_col is not None:
            svox = np.floor(centers[dead_idx] * inv_shd).astype(np.int64)
            skeys = ((svox[:, 0] + bias) * stride + (svox[:, 1] + bias)) * stride + (svox[:, 2] + bias)
            spos = np.searchsorted(shadow_keys, skeys)
            spos_c = np.minimum(spos, shadow_keys.size - 1)
            smask = (spos < shadow_keys.size) & (shadow_keys[spos_c] == skeys)
            shd_face_ids = dead_idx[smask]
            if shd_face_ids.size > 0:
                tri_ids = shd_face_ids[ltotal[shd_face_ids] == 3]
                if tri_ids.size > 0:
                    ls = lstart[tri_ids]
                    tri_vi = np.stack([lverts[ls], lverts[ls + 1], lverts[ls + 2]], axis=1)
                    used_v, inv_v = np.unique(tri_vi.ravel(), return_inverse=True)
                    shd_verts_list.append(vco[used_v])
                    shd_faces_list.append(inv_v.reshape(-1, 3).astype(np.int32) + shd_voff)
                    shd_voff += used_v.size

        kept_n = int(np.sum(keep))
        if kept_n == 0:
            bpy.data.objects.remove(o, do_unlink=True)
            objs_removed += 1
        elif kept_n < n:
            bm = bmesh.new()
            bm.from_mesh(mesh)
            bm.faces.ensure_lookup_table()
            dead_faces = [bm.faces[int(i)] for i in dead_idx]
            bmesh.ops.delete(bm, geom=dead_faces, context="FACES")
            bm.to_mesh(mesh)
            bm.free()
            mesh.update()
            polys_after += len(mesh.polygons)
        else:
            polys_after += n

    shadow_blocker_polys = 0
    if shd_verts_list and shell_col is not None:
        all_sv = np.concatenate(shd_verts_list, axis=0)
        all_sf = np.concatenate(shd_faces_list, axis=0)
        shadow_blocker_polys = int(all_sf.shape[0])
        shd_mesh = bpy.data.meshes.new("DollyShadowShell | SunBlockers")
        shd_mesh.from_pydata(all_sv.tolist(), [], all_sf.tolist())
        shd_mesh.update()
        shd_obj = bpy.data.objects.new("DollyShadowShell | SunBlockers", shd_mesh)
        shd_obj.visible_camera = False
        shd_obj.visible_shadow = True
        shd_obj.visible_glossy = False
        shd_obj.visible_diffuse = True
        shd_obj.visible_transmission = False
        shd_obj.hide_viewport = False
        shd_obj.hide_select = True
        shd_obj.display_type = "BOUNDS"
        shell_col.objects.link(shd_obj)

    try:
        bpy.data.orphans_purge(do_local_ids=True, do_linked_ids=True, do_recursive=True)
    except Exception:
        pass

    return {
        "occlusion_culled": True,
        "occlusion_s": round(time.monotonic() - started, 2),
        "occlusion_polys_before": polys_before,
        "occlusion_polys_after": polys_after,
        "occlusion_objs_removed": objs_removed,
        "shadow_blocker_polys": shadow_blocker_polys,
    }


def _build_stage_fx_emitters(
    scene,
    fx_cues: list[dict],
    fx_col,
    *,
    uid_to_root: dict | None = None,
    fps: float = 60.0,
) -> dict:
    """Create lightweight keyframed Blender Empty + optional Light emitters for Stage FX cues."""
    import bpy

    if not fx_cues:
        return {"stage_fx_emitters": 0, "stage_fx_lights": 0}

    f_start_scene = int(getattr(scene, "frame_start", 0))
    uid_map = uid_to_root or {}
    built_emitters = 0
    built_lights = 0

    for idx, cue in enumerate(fx_cues):
        vpcf = str(cue.get("vpcf_path") or cue.get("path") or "").strip()
        if not vpcf:
            continue
        cue_id = int(cue.get("id", idx + 1) or (idx + 1))
        name = str(cue.get("name") or Path(vpcf).stem or f"FX_{cue_id}")
        sf = int(cue.get("start_frame", int(round(float(cue.get("start_s", 0.0) or 0.0) * fps))))
        ef = max(sf + 1, int(cue.get("end_frame", int(round((float(cue.get("start_s", 0.0) or 0.0) + float(cue.get("duration_s", 1.0) or 1.0)) * fps)))))
        scale = max(0.05, float(cue.get("scale", 1.0) or 1.0))
        cp1_r = max(0.0, float(cue.get("cp1_radius", 0.0) or 0.0))
        attach_uid = int(cue.get("attach_uid", cue.get("uid", 0)) or 0)
        attach_anchor = str(cue.get("attach_anchor", cue.get("anchor", "origin")) or "origin")

        emp = bpy.data.objects.new(f"DollyFX | {name}", None)
        emp.empty_display_type = "SPHERE"
        emp.empty_display_size = max(0.15, min(2.5, (cp1_r * SOURCE_METRES) if cp1_r > 0.0 else (0.35 * scale)))
        emp.rotation_mode = "QUATERNION"

        pos = cue.get("position") or [0.0, 0.0, 0.0]
        ang = cue.get("angles") or [0.0, 0.0, 0.0]
        mat = _source_object_matrix_native(pos, ang, (scale, scale, scale))
        loc, rot, scl = mat.decompose()
        emp.location = loc
        emp.rotation_quaternion = rot
        emp.scale = scl

        parent_root = uid_map.get(attach_uid) if attach_uid else None
        if parent_root is not None:
            emp.parent = parent_root

        emp["dolly_vpcf"] = vpcf
        emp["dolly_fx_id"] = cue_id
        emp["dolly_fx_start_s"] = float(cue.get("start_s", 0.0) or 0.0)
        emp["dolly_fx_duration_s"] = float(cue.get("duration_s", 1.0) or 1.0)
        emp["dolly_fx_start_frame"] = sf
        emp["dolly_fx_end_frame"] = ef
        emp["dolly_fx_anchor"] = attach_anchor
        emp["dolly_fx_attach_uid"] = attach_uid
        emp["dolly_fx_cp1_radius"] = cp1_r
        emp["dolly_fx_scale"] = scale
        emp["dolly_fx_active"] = 1.0 if sf <= f_start_scene < ef else 0.0

        pre_frame = min(f_start_scene, sf - 1) if sf > f_start_scene else None
        if pre_frame is not None:
            vis_frames = [pre_frame, sf, ef]
            hid_vals = [1.0, 0.0, 1.0]
            act_vals = [0.0, 1.0, 0.0]
            emp.hide_viewport = True
            emp.hide_render = True
        else:
            vis_frames = [sf, ef]
            hid_vals = [0.0, 1.0]
            act_vals = [1.0, 0.0]
            emp.hide_viewport = False
            emp.hide_render = False

        fx_col.objects.link(emp)
        ef_curves = _ensure_fcurves(emp, "OBJECT", f"DollyFX_{cue_id}_{name}")
        hold_set = set(vis_frames)
        _write_fcurve(ef_curves, "hide_viewport", 0, vis_frames, hid_vals, hold_frames=hold_set)
        _write_fcurve(ef_curves, "hide_render", 0, vis_frames, hid_vals, hold_frames=hold_set)
        _write_fcurve(ef_curves, '["dolly_fx_active"]', 0, vis_frames, act_vals, hold_frames=hold_set)
        built_emitters += 1

        if bool(cue.get("emit_light", False)):
            l_energy = max(1.0, float(cue.get("light_energy", 180.0) or 180.0))
            l_col = cue.get("light_color") or [1.0, 0.72, 0.34]
            ldata = bpy.data.lights.new(f"DollyFXLight | {name}", type="POINT")
            ldata.color = (float(l_col[0]), float(l_col[1]), float(l_col[2]))
            ldata.energy = l_energy if sf <= f_start_scene < ef else 0.0
            if hasattr(ldata, "use_shadow"):
                ldata.use_shadow = False
            if hasattr(ldata, "shadow_soft_size"):
                ldata.shadow_soft_size = max(0.08, emp.empty_display_size * 0.5)
            if hasattr(ldata, "use_custom_distance"):
                ldata.use_custom_distance = True
                ldata.cutoff_distance = max(2.0, (cp1_r * SOURCE_METRES * 2.0) if cp1_r > 0.0 else (6.0 * scale))
            lobj = bpy.data.objects.new(f"DollyFXLight | {name}", ldata)
            lobj.parent = emp
            lobj.location = (0.0, 0.0, 0.0)
            lobj.hide_viewport = emp.hide_viewport
            lobj.hide_render = emp.hide_render
            fx_col.objects.link(lobj)

            lo_fc = _ensure_fcurves(lobj, "OBJECT", f"DollyFXLightObj_{cue_id}_{name}")
            _write_fcurve(lo_fc, "hide_viewport", 0, vis_frames, hid_vals, hold_frames=hold_set)
            _write_fcurve(lo_fc, "hide_render", 0, vis_frames, hid_vals, hold_frames=hold_set)
            ld_fc = _ensure_fcurves(ldata, "LIGHT", f"DollyFXLightData_{cue_id}_{name}")
            en_vals = [v * l_energy for v in act_vals]
            _write_fcurve(ld_fc, "energy", 0, vis_frames, en_vals, hold_frames=hold_set)
            built_lights += 1

    return {"stage_fx_emitters": built_emitters, "stage_fx_lights": built_lights}


def _vse_new_effect_strip(strips, name: str, stype: str, channel: int, frame_start: int, length: int):
    """Cross-version (Blender 4.2 - 5.3+) VSE effect strip creator."""
    dur = max(1, int(length))
    try:
        return strips.new_effect(name=name, type=stype, channel=int(channel), frame_start=int(frame_start), length=dur)
    except TypeError:
        return strips.new_effect(
            name=name, type=stype, channel=int(channel), frame_start=int(frame_start), frame_end=int(frame_start) + dur
        )


def _setup_vse_strips(scene, vse_spec: dict, cam_obj, *, fps: float = 60.0) -> dict:
    """Populate Blender's Video Sequence Editor (``scene.sequence_editor``) with cut-camera & Stage audio/SFX strips."""
    if not isinstance(vse_spec, dict):
        return {"vse_camera_strips": 0, "vse_audio_strips": 0, "vse_audio_placeholders": 0}
    cam_strips = list(vse_spec.get("camera_strips") or [])
    audio_strips = list(vse_spec.get("audio_strips") or [])
    markers = list(vse_spec.get("markers") or [])
    if not cam_strips and not audio_strips and not markers:
        return {"vse_camera_strips": 0, "vse_audio_strips": 0, "vse_audio_placeholders": 0}

    seq_ed = scene.sequence_editor or scene.sequence_editor_create()
    strips = getattr(seq_ed, "strips", None)
    if strips is None:
        strips = getattr(seq_ed, "sequences", None)
    if strips is None:
        return {"vse_camera_strips": 0, "vse_audio_strips": 0, "vse_audio_placeholders": 0}

    cam_built = 0
    audio_built = 0
    placeholders = 0
    added_visual = False

    for cspec in cam_strips:
        cname = str(cspec.get("name") or "Cut")
        cam_label = str(cspec.get("camera") or cname)
        sf = int(cspec.get("start_frame", 0))
        dur = max(1, int(cspec.get("duration_frames", max(1, int(cspec.get("end_frame", sf + 1)) - sf))))
        ch = max(1, int(cspec.get("channel", 1)))
        strip = None
        for stype in ("TEXT", "COLOR"):
            try:
                strip = _vse_new_effect_strip(strips, cname, stype, ch, sf, dur)
                break
            except Exception:
                strip = None
        if strip is None:
            continue
        if hasattr(strip, "text"):
            try:
                strip.text = cam_label
            except Exception:
                pass
        # Keep cut-camera guide strips muted so 3D viewport/compositor rendering is never obscured.
        strip.mute = True
        strip["dolly_camera"] = cam_label
        strip["dolly_cut_start_frame"] = sf
        strip["dolly_cut_end_frame"] = sf + dur
        strip["dolly_blend_frames"] = int(cspec.get("blend_frames", 0))
        if cam_obj is not None:
            strip["dolly_camera_obj"] = cam_obj.name
        cam_built += 1
        added_visual = True

    for aspec in audio_strips:
        aname = str(aspec.get("name") or "Audio")
        apath = str(aspec.get("path") or "").strip()
        bus = str(aspec.get("bus") or "music")
        sf = int(aspec.get("start_frame", 0))
        dur = int(aspec.get("duration_frames", 0))
        ch = max(2, int(aspec.get("channel", 2)))
        vol = max(0.0, float(aspec.get("volume", 1.0)))
        muted = bool(aspec.get("muted", False))
        gain_db = float(aspec.get("gain_db", 0.0))

        p_obj = Path(apath) if apath else None
        if p_obj is not None and p_obj.is_file():
            try:
                sstrip = strips.new_sound(name=aname, filepath=str(p_obj.resolve()), channel=ch, frame_start=sf)
                if hasattr(sstrip, "volume"):
                    sstrip.volume = vol
                sstrip.mute = muted
                if hasattr(sstrip, "show_waveform"):
                    try:
                        sstrip.show_waveform = True
                    except Exception:
                        pass
                sstrip["dolly_audio_bus"] = bus
                sstrip["dolly_gain_db"] = gain_db
                audio_built += 1
                continue
            except Exception:
                pass

        # Preserve exact timeline alignment & bus channel even when audio file is offline/unpacked.
        ph = None
        ph_len = max(1, dur if dur > 0 else max(1, int(round(fps))))
        for stype in ("TEXT", "COLOR"):
            try:
                ph = _vse_new_effect_strip(strips, f"{aname} [{bus}]", stype, ch, sf, ph_len)
                break
            except Exception:
                ph = None
        if ph is not None:
            if hasattr(ph, "text"):
                try:
                    ph.text = f"{bus.upper()}: {aname}"
                except Exception:
                    pass
            ph.mute = True
            ph["dolly_audio_path"] = apath
            ph["dolly_audio_bus"] = bus
            ph["dolly_gain_db"] = gain_db
            ph["dolly_volume"] = vol
            ph["dolly_audio_muted"] = muted
            ph["dolly_audio_missing"] = True
            placeholders += 1
            added_visual = True

    if added_visual and hasattr(scene.render, "use_sequencer"):
        scene.render.use_sequencer = False

    existing_markers = {(m.name, int(m.frame)) for m in scene.timeline_markers}
    for mk in markers:
        mf = int(mk.get("frame", 0))
        mlbl = str(mk.get("label") or "AudioMarker")
        if (mlbl, mf) not in existing_markers:
            scene.timeline_markers.new(name=mlbl, frame=mf)
            existing_markers.add((mlbl, mf))

    return {
        "vse_camera_strips": cam_built,
        "vse_audio_strips": audio_built,
        "vse_audio_placeholders": placeholders,
    }


def assemble_scene(manifest_path: Path) -> dict:
    import bpy

    started = time.monotonic()
    tbb_info = configure_tbbmalloc_soft_heap_limit()
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    output_blend = Path(manifest["output_blend"]).resolve()
    output_blend.parent.mkdir(parents=True, exist_ok=True)

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene

    cam_spec = manifest.get("camera") or {}
    width = int(cam_spec.get("width", 1920))
    height = int(cam_spec.get("height", 1080))
    fps = float(cam_spec.get("fps", 60.0))

    engine_used = _configure_render_engine(scene, manifest.get("render_engine", "cycles"), width, height, fps)

    cam_col = _ensure_collection(scene, "DollyCamera")
    heroes_col = _ensure_collection(scene, "DollyHeroes")
    props_col = _ensure_collection(scene, "DollyProps")
    lights_col = _ensure_collection(scene, "DollyLights")
    map_lights_col = _ensure_collection(scene, "DollyMapLights")
    map_col = _ensure_collection(scene, "DollyMap")
    shell_col = _ensure_collection(scene, "DollyShadowShell")

    world_dir_str = manifest.get("world_dir") or ""
    world_dir_path = Path(world_dir_str) if world_dir_str and Path(world_dir_str).is_dir() else None
    lightmap_max_size = int(manifest.get("lightmap_max_size", 0))
    map_tex_max_size = int(manifest.get("map_texture_max_size", 1024))

    _build_camera(scene, cam_spec, cam_col)
    env_cfg = manifest.get("environment") or {}
    map_lights_built, is_indoor_shot = _setup_world_and_map_lights(scene, env_cfg, map_lights_col, cam_spec=cam_spec)
    compositor_ready = _setup_deadlock_compositor(scene, env_cfg)
    ring1_meshes, r1_shader_stats = _import_map_ring(
        manifest.get("ring1_gltf") or "",
        map_col,
        shadow_shell=False,
        world_dir=world_dir_path,
        map_texture_max_size=map_tex_max_size,
    )
    ring2_meshes, _ = _import_map_ring(
        manifest.get("ring2_gltf") or "",
        shell_col,
        shadow_shell=True,
        world_dir=world_dir_path,
        map_texture_max_size=map_tex_max_size,
    )

    env_cfg = manifest.get("environment") or {}
    occ_stats = {}
    if manifest.get("occlusion_cull") and ring1_meshes > 0:
        occ_stats = _occlusion_cull_map(
            scene,
            map_col,
            shell_col,
            scene.camera,
            manifest.get("actor_positions_source") or [],
            sun_dir_source=env_cfg.get("sun_direction_source"),
        )
        ring1_meshes = sum(1 for o in map_col.all_objects if o.type == "MESH")
        ring2_meshes = sum(1 for o in shell_col.all_objects if o.type == "MESH")
    release_tbbmalloc_buffers()

    if ring1_meshes > 0:
        is_indoor_shot = _verify_indoor_probe_sky_occlusion(
            scene, map_col, is_indoor_shot, world_dir=world_dir_path
        )

    overlays_snapped = _snap_floating_overlays_to_walls(scene, map_col) if ring1_meshes > 0 else 0

    # Wire verified Source 2 directional SH2 baked lightmaps (DC + LUM normal modulation)
    # and sky-occluded citadel_snow.vmat winter snow (enabled on outdoor winter shots after
    # _verify_indoor_probe_sky_occlusion confirms open sky overhead, keeping roofed interiors dry!).
    is_winter_map = (
        not is_indoor_shot
        and (
            "winter" in str(env_cfg.get("sky_name") or "").casefold()
            or "winter" in str(env_cfg.get("skybox_exr") or "").casefold()
        )
    )
    dc_pix_cache: dict = {}
    lightmapped_meshes, lightmap_res = _apply_source2_baked_lightmaps(
        scene,
        map_col,
        str(env_cfg.get("lightmap_dc_exr") or ""),
        str(env_cfg.get("lightmap_lum_png") or ""),
        lightmap_max_size=lightmap_max_size,
        default_snow=1.0 if is_winter_map else 0.0,
        cam_spec=cam_spec,
        world_dir=world_dir_path,
        dc_pix_cache=dc_pix_cache,
    )
    map_npr_stats = (
        _apply_npr_to_flagged_props(
            scene,
            list(map_col.all_objects),
            label="MapProps",
            map_col=map_col,
            lightmap_dc_exr=str(env_cfg.get("lightmap_dc_exr") or ""),
            dc_pix_cache=dc_pix_cache,
        )
        if ring1_meshes > 0 else {}
    )

    atmo_stats = _setup_volumetric_atmosphere(scene, env_cfg, scene.camera, map_col) if ring1_meshes > 0 else {}
    _update_eevee_volumetric_end(scene, env_cfg, cam_spec)

    map_images = list(bpy.data.images)
    copied_assets = 0
    if world_dir_path is not None and map_images and (ring1_meshes or ring2_meshes):
        copied_assets = _externalize_map_assets(
            world_dir_path, output_blend, str(manifest.get("map_slug") or "map"), map_images
        )

    loaded_bake = _load_scene_bake(manifest.get("scene_bake_bin"))
    heroes_built, hero_npr_stats = _build_heroes(
        scene,
        manifest.get("heroes") or [],
        heroes_col,
        map_col=map_col,
        lightmap_dc_exr=str(env_cfg.get("lightmap_dc_exr") or ""),
        scene_bake=loaded_bake,
        fps=fps,
        dc_pix_cache=dc_pix_cache,
    )
    props_built = _build_stage_props(
        manifest.get("props") or [], props_col, scene_bake=loaded_bake, fps=fps
    )
    stage_lights_built = _build_stage_lights(
        manifest.get("lights") or [], lights_col, scene=scene, scene_bake=loaded_bake, fps=fps
    )
    uid_to_root = {}
    for col in (heroes_col, props_col):
        for o in col.objects:
            ouid = o.get("dolly_uid") if hasattr(o, "get") else None
            if ouid:
                uid_to_root[int(ouid)] = o
    stage_fx_list = manifest.get("stage_fx") or []
    stage_fx_stats = (
        _build_stage_fx_emitters(
            scene,
            stage_fx_list,
            _ensure_collection(scene, "DollyStageFX"),
            uid_to_root=uid_to_root,
            fps=fps,
        )
        if stage_fx_list else {"stage_fx_emitters": 0, "stage_fx_lights": 0}
    )
    vse_stats = _setup_vse_strips(scene, manifest.get("vse") or {}, scene.camera, fps=fps)
    actor_shadow_stats = _setup_actor_shadow_casting(
        scene,
        env_cfg,
        map_col=map_col,
        heroes_col=heroes_col,
        props_col=props_col,
        map_lights_col=map_lights_col,
        is_indoor_shot=is_indoor_shot,
        lightmap_dc_exr=str(env_cfg.get("lightmap_dc_exr") or ""),
        dc_pix_cache=dc_pix_cache,
    )
    dc_pix_cache.clear()

    scene.frame_set(scene.frame_start)
    bpy.ops.wm.save_as_mainfile(filepath=str(output_blend), compress=True, relative_remap=False)

    for img in bpy.data.images:
        if img.packed_file is None and img.size[0] == 0 and img.filepath:
            try:
                img.reload()
            except Exception:
                pass

    map_mesh_objs = [o for o in map_col.all_objects if o.type == "MESH"]
    total_polys = sum(len(o.data.polygons) for o in map_mesh_objs)
    total_verts = sum(len(o.data.vertices) for o in map_mesh_objs)
    parity_audit = {
        "total_materials": len(bpy.data.materials),
        "total_images": len(bpy.data.images),
        "packed_images": sum(1 for i in bpy.data.images if i.packed_file is not None),
        "external_images": sum(1 for i in bpy.data.images if i.packed_file is None),
        "zero_size_images": sum(1 for i in bpy.data.images if i.size[0] == 0),
        "map_polygons": total_polys,
        "map_vertices": total_verts,
        "lightmap_resolution": lightmap_res,
        "meshes_with_color0": sum(1 for o in map_mesh_objs if o.data.color_attributes),
        "meshes_with_uv1": sum(1 for o in map_mesh_objs if len(o.data.uv_layers) >= 2),
        "meshes_with_lightmap_uv": sum(1 for o in map_mesh_objs if len(o.data.uv_layers) >= 3),
        "lightmapped_meshes_wired": lightmapped_meshes,
        "skybox_hdri_loaded": bool(env_cfg.get("skybox_exr")),
        "lightmap_dc_loaded": bool(env_cfg.get("lightmap_dc_exr")),
        "compositor_postprocess": bool(compositor_ready),
        "tbbmalloc_soft_limit_applied": bool(tbb_info.get("applied", False)),
        **map_npr_stats,
        **stage_fx_stats,
        **vse_stats,
        **atmo_stats,
        **hero_npr_stats,
        **actor_shadow_stats,
        **occ_stats,
        **r1_shader_stats,
    }

    preview_render = manifest.get("preview_render_path")
    if preview_render:
        scene.render.filepath = str(preview_render)
        scene.render.image_settings.file_format = "PNG"
        if scene.render.engine == "CYCLES" and hasattr(scene, "cycles"):
            scene.cycles.samples = int(manifest.get("preview_samples", 32))
        scene.render.resolution_x = int(manifest.get("preview_width", 960))
        scene.render.resolution_y = int(manifest.get("preview_height", 540))
        bpy.ops.render.render(write_still=True)

    report = {
        "status": "ok",
        "output_blend": str(output_blend),
        "blender_version": list(bpy.app.version),
        "render_engine": engine_used,
        "heroes": heroes_built,
        "props": props_built,
        "lights": stage_lights_built + map_lights_built,
        "map_ring1_objects": ring1_meshes,
        "map_ring2_shadow_shell_objects": ring2_meshes,
        "copied_map_assets": copied_assets,
        "parity_audit": parity_audit,
        "frame_start": int(scene.frame_start),
        "frame_end": int(scene.frame_end),
        "seconds": round(time.monotonic() - started, 3),
    }
    report_path = manifest.get("report_path")
    if report_path:
        Path(report_path).write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return report


def main(argv: list[str] | None = None) -> int:
    manifest_path = _parse_manifest_path(list(sys.argv if argv is None else argv))
    report = assemble_scene(manifest_path)
    print("DOLLY_BLENDER_EXPORT_OK " + json.dumps(report), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
