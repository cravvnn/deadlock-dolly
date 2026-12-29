"""Pillar 1 Cinema HDR EXR & AOV export: profile, journals, Emission, Shadows, and multi-part assembly.

Implements the AOV pass state-transition and restoration journals modeled in
``dolly/MultiLayerMatteRecovery.tla`` alongside live-verified Deadlock DX11
ConVars and scene classes:

- ``AovProfile``: project-persisted (Schema v29, default-omitted) AOV export settings.
- ``AovPassSession``: journaled ConVar/debug-view/scene-class transitions for
  ``normal_ws``, ``emission``, and ``shadows`` (unshadowed pass) with honest
  pending-restore tracking on partial failure.
- ``analyze_emission_residual``: static-lightmap residual preflight detector so
  maps with baked diffuse light report an honest warning instead of faking
  emission with ``beauty - fullbright``.
- ``compute_shadow_multiply`` & ``generate_shadow_exr_sequence``: linear
  dynamic cast-shadow multiply ``S = clamp(max(0, L_lit - E) / max(eps, L_unsh - E), 0, 1)``
  with a smooth floor ramp below ``5e-4`` to prevent black-albedo division blow-ups.
- ``assemble_multipart_exr_sequence``: packs per-frame AOV sequences into a
  single OpenEXR 2.0 multi-part file per frame for Nuke, Blender, AE, and Resolve.
"""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from dataclasses import dataclass
import json
import math
import os
from pathlib import Path
import re
from typing import Any, Mapping, Sequence

import numpy as np

from . import aov_normals, depth_exr, exr_io, media_wire as wire
from .aov_profile import (
    AOV_PROFILE_DEFAULT,
    AovProfile,
    EXR_COMPRESSIONS,
    HDR_TAP_MODES,
    NORMAL_MODES,
)
from .convar_response import read_cvar_value
from .path import format_cvar_value

# Live-verified scene classes from `sc_showclasses` in Deadlock DX11.
EMISSION_HIDE_CLASSES = (
    "BarnLight",
    "OmniLight",
    "DirectionalLight",
    "LightProbeVolume",
    "EnvMap",
    "Skybox",
)

# Live-verified ConVars (Gate 0 probe):
# - r_indirectlighting (cheat): disables indirect/bounce lighting when 0.
# - r_citadel_shadow_quality (client): 0 disables dynamic citadel shadows.
# - r_shadows (cheat): 0 disables Source 2 dynamic shadows.
# - r_citadel_distancefield_shadows (client): 0 disables DF shadows.
# - r_citadel_ssao_quality (client) & r_citadel_distancefield_ao_quality (client): AO.
EMISSION_INDIRECT_CVARS = ("r_indirectlighting",)
SHADOW_CVARS = (
    ("r_citadel_shadow_quality", "0", False),
    ("r_citadel_distancefield_shadows", "0", False),
    ("r_shadows", "0", True),
)
SHADOW_AO_CVARS = (
    ("r_citadel_ssao_quality", "0", False),
    ("r_citadel_distancefield_ao_quality", "0", False),
)
SHADOW_HIDE_CLASSES = ("ShadowDecal",)

DEFAULT_EMISSION_RESIDUAL_THRESHOLD = 1.0e-3
DEFAULT_SHADOW_FLOOR_RAMP = 5.0e-4
DEFAULT_SHADOW_EPS = 1.0e-6


def _atomic_write_json(path: Path, payload: Mapping[str, Any]) -> Path:
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(f".{path.name}.dolly_tmp")
    try:
        tmp.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
        os.replace(tmp, path)
    except BaseException:
        try:
            tmp.unlink(missing_ok=True)
        except OSError:
            pass
        raise
    return path


def analyze_emission_residual(
    rgb_linear: np.ndarray,
    *,
    warn_threshold: float = DEFAULT_EMISSION_RESIDUAL_THRESHOLD,
) -> dict[str, Any]:
    """Static-lightmap residual preflight detector for the Emission AOV pass.

    Inspects non-emissive matte surface radiance using the 25th and 50th
    percentiles of linear Rec.709 luminance. If static baked lightmaps keep
    matte surfaces brighter than ``warn_threshold`` (default 1e-3), returns an
    honest warning rather than substituting ``beauty - fullbright``.
    """
    arr = np.asarray(rgb_linear, dtype=np.float32)
    if arr.ndim != 3 or arr.shape[2] < 3:
        raise ValueError(f"Expected (H, W, 3|4) linear RGB array, got {arr.shape}")
    r = arr[:, :, 0]
    g = arr[:, :, 1]
    b = arr[:, :, 2]
    lum = 0.2126 * r + 0.7152 * g + 0.0722 * b
    finite = lum[np.isfinite(lum)]
    if finite.size == 0:
        return {
            "p25_luminance": 0.0,
            "median_luminance": 0.0,
            "max_luminance": 0.0,
            "residual_detected": False,
            "warning": "",
        }
    non_neg = np.maximum(finite, 0.0)
    p25 = float(np.percentile(non_neg, 25))
    median = float(np.percentile(non_neg, 50))
    peak = float(np.max(non_neg))
    detected = median > float(warn_threshold)
    warning = (
        f"Static baked lightmap/ambient residual detected (median linear luminance "
        f"{median:.4f} > {warn_threshold:g}); this map bakes diffuse bounce that "
        f"cannot be turned off at runtime, so Emission EXR includes residual baked light."
        if detected
        else ""
    )
    return {
        "p25_luminance": p25,
        "median_luminance": median,
        "max_luminance": peak,
        "residual_detected": detected,
        "warning": warning,
    }


def compute_shadow_multiply(
    lit_rgb: np.ndarray,
    unshadowed_rgb: np.ndarray,
    emission_rgb: np.ndarray | None = None,
    *,
    floor_ramp: float = DEFAULT_SHADOW_FLOOR_RAMP,
    eps: float = DEFAULT_SHADOW_EPS,
) -> np.ndarray:
    """Compute linear dynamic shadows-only multiply ratio in [0, 1] float32 (H, W, 3).

    Formula:
        ``S = clamp(max(0, L_lit - E) / max(eps, L_unsh - E), 0, 1)``
    blended smoothly toward ``1.0`` where ``L_unsh - E < floor_ramp`` (default
    ``5e-4``) using Hermite smoothstep so black albedos and pure-emissive pixels
    yield a neutral ``1.0`` multiplier with zero NaN or division fireflies.
    """
    lit = np.asarray(lit_rgb, dtype=np.float32)
    unsh = np.asarray(unshadowed_rgb, dtype=np.float32)
    if lit.ndim != 3 or lit.shape[2] < 3 or unsh.shape[:2] != lit.shape[:2] or unsh.shape[2] < 3:
        raise ValueError(f"Mismatched lit {lit.shape} and unshadowed {unsh.shape} RGB shapes")
    lit3 = lit[:, :, :3]
    unsh3 = unsh[:, :, :3]
    if emission_rgb is not None:
        em = np.asarray(emission_rgb, dtype=np.float32)
        if em.ndim != 3 or em.shape[:2] != lit.shape[:2] or em.shape[2] < 3:
            raise ValueError(f"Mismatched emission {em.shape} and lit {lit.shape} RGB shapes")
        em3 = np.where(np.isfinite(em[:, :, :3]), np.maximum(0.0, em[:, :, :3]), np.float32(0.0))
    else:
        em3 = np.float32(0.0)

    finite_in = np.all(np.isfinite(lit3), axis=2) & np.all(np.isfinite(unsh3), axis=2)
    lit_safe = np.where(finite_in[:, :, None], lit3, np.float32(0.0))
    unsh_safe = np.where(finite_in[:, :, None], unsh3, np.float32(0.0))

    num = np.maximum(np.float32(0.0), lit_safe - em3)
    den = np.maximum(np.float32(0.0), unsh_safe - em3)
    raw = np.clip(num / np.maximum(den, np.float32(eps)), np.float32(0.0), np.float32(1.0))

    ramp = np.float32(max(float(floor_ramp), float(eps)))
    t = np.clip(den / ramp, np.float32(0.0), np.float32(1.0))
    smooth_t = t * t * (np.float32(3.0) - np.float32(2.0) * t)
    shadow = (np.float32(1.0) - smooth_t) + raw * smooth_t
    shadow = np.where(finite_in[:, :, None], np.clip(shadow, np.float32(0.0), np.float32(1.0)), np.float32(1.0))
    return shadow.astype(np.float32, copy=False)


def _part_rgb32(part: exr_io.ExrPart) -> np.ndarray:
    for ch in ("R", "G", "B"):
        if ch not in part.channels:
            raise exr_io.ExrError(f"EXR part {part.name!r} is missing required channel {ch!r}")
    return np.stack(
        [
            part.channels["R"].astype(np.float32, copy=False),
            part.channels["G"].astype(np.float32, copy=False),
            part.channels["B"].astype(np.float32, copy=False),
        ],
        axis=2,
    )


def generate_shadow_exr_sequence(
    beauty_dir: str | Path,
    unshadowed_dir: str | Path,
    output_dir: str | Path,
    *,
    emission_dir: str | Path | None = None,
    include_ao: bool = False,
    compression: str = "zip",
    floor_ramp: float = DEFAULT_SHADOW_FLOOR_RAMP,
    cancelled=lambda: False,
) -> dict[str, Any]:
    """Compute per-frame dynamic Shadows-Only Multiply EXRs from Beauty + Unshadowed (+ Emission)."""
    b_dir = Path(beauty_dir)
    u_dir = Path(unshadowed_dir)
    e_dir = Path(emission_dir) if emission_dir is not None else None
    out_dir = Path(output_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    beauty_files = sorted(b_dir.glob("frame_*.exr"))
    if not beauty_files:
        raise RuntimeError(f"No Beauty HDR EXR frames found in {b_dir}")

    scope = "dynamic_cast_shadows_plus_ao" if include_ao else "dynamic_cast_shadows_only"
    pass_name = "shadows_dynamic_ao" if include_ao else "shadows_dynamic"

    def _process_shadow_frame(bf: Path) -> tuple[int, int, bool]:
        if cancelled():
            raise InterruptedError("Shadow AOV computation cancelled.")
        uf = u_dir / bf.name
        if not uf.is_file():
            raise RuntimeError(f"Missing paired unshadowed EXR frame {bf.name} in {u_dir}")
        lit_part = exr_io.read_exr(bf)
        unsh_part = exr_io.read_exr(uf)
        if (lit_part.width, lit_part.height) != (unsh_part.width, unsh_part.height):
            raise RuntimeError(
                f"Shadow ratio dimension mismatch on {bf.name}: "
                f"beauty {lit_part.width}x{lit_part.height} vs unshadowed {unsh_part.width}x{unsh_part.height}"
            )
        w, h = lit_part.width, lit_part.height
        em_rgb = None
        used_em = False
        if e_dir is not None:
            ef = e_dir / bf.name
            if ef.is_file():
                em_part = exr_io.read_exr(ef)
                if (em_part.width, em_part.height) == (w, h):
                    em_rgb = _part_rgb32(em_part)
                    used_em = True

        shadow = compute_shadow_multiply(
            _part_rgb32(lit_part),
            _part_rgb32(unsh_part),
            em_rgb,
            floor_ramp=floor_ramp,
        )
        half = shadow.astype(np.float16)
        exr_io.write_exr(
            out_dir / bf.name,
            {
                "shadow.R": np.ascontiguousarray(half[:, :, 0]),
                "shadow.G": np.ascontiguousarray(half[:, :, 1]),
                "shadow.B": np.ascontiguousarray(half[:, :, 2]),
            },
            compression=compression,
            string_attrs={
                "dollyAovPass": pass_name,
                "dollyShadowScope": scope,
                "dollyColorSpace": "data_linear",
                "dollyEmissionSubtracted": "1" if em_rgb is not None else "0",
            },
            float_attrs={"dollyShadowFloorRamp": float(floor_ramp)},
            write_rec709=False,
        )
        return w, h, used_em

    written = 0
    width = height = 0
    used_emission = False
    workers = min(4, len(beauty_files), max(1, (os.cpu_count() or 2) // 2))
    if workers <= 1:
        for bf in beauty_files:
            w, h, u_em = _process_shadow_frame(bf)
            width, height = w, h
            used_emission = used_emission or u_em
            written += 1
    else:
        max_inflight = workers * 2
        with ThreadPoolExecutor(max_workers=workers, thread_name_prefix="dolly-shadow") as pool:
            inflight: list = []
            try:
                for bf in beauty_files:
                    if cancelled():
                        raise InterruptedError("Shadow AOV computation cancelled.")
                    inflight.append(pool.submit(_process_shadow_frame, bf))
                    if len(inflight) >= max_inflight:
                        w, h, u_em = inflight.pop(0).result()
                        width, height = w, h
                        used_emission = used_emission or u_em
                        written += 1
                for fut in inflight:
                    w, h, u_em = fut.result()
                    width, height = w, h
                    used_emission = used_emission or u_em
                    written += 1
            except BaseException:
                for fut in inflight:
                    fut.cancel()
                raise

    manifest = {
        "format": "deadlock-dolly-aov",
        "version": 1,
        "pass": pass_name,
        "shadow_scope": scope,
        "include_ao": bool(include_ao),
        "emission_subtracted": used_emission,
        "width": width,
        "height": height,
        "frames_written": written,
        "compression": str(compression).lower(),
        "color_space": "data_linear",
        "pattern": "frame_%06d.exr",
    }
    _atomic_write_json(out_dir / "aov_manifest.json", manifest)
    return manifest


def assemble_multipart_exr_sequence(
    pass_dirs: Mapping[str, Path],
    output_dir: str | Path,
    *,
    depth_exr_dir: str | Path | None = None,
    compression: str = "zip",
    cancelled=lambda: False,
) -> dict[str, Any]:
    """Assemble aligned single-pass AOV EXRs into one OpenEXR 2.0 multi-part file per frame.

    ``pass_dirs`` maps OpenEXR part names (for example ``"beauty"``, ``"players"``,
    ``"normal"``, ``"emission"``, ``"shadows"``) to folders containing 1-based
    ``frame_000001.exr`` files. If ``depth_exr_dir`` is provided, 0-based
    ``00000000.exr`` float Z frames are included as a ``"depth"`` part.
    """
    ordered_passes = [(name, Path(folder)) for name, folder in pass_dirs.items() if Path(folder).is_dir()]
    if not ordered_passes:
        raise RuntimeError("No AOV pass directories available for multi-part assembly")

    anchor_name, anchor_dir = ordered_passes[0]
    anchor_files = sorted(anchor_dir.glob("frame_*.exr"))
    if not anchor_files:
        raise RuntimeError(f"No frame_*.exr files found in anchor pass {anchor_name!r} ({anchor_dir})")

    d_dir = Path(depth_exr_dir) if depth_exr_dir is not None and Path(depth_exr_dir).is_dir() else None
    out_dir = Path(output_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    def _assemble_one_frame(zero_idx: int, anchor_file: Path) -> tuple[int, int, list[str]]:
        if cancelled():
            raise InterruptedError("Multi-part EXR assembly cancelled.")
        match = re.fullmatch(r"frame_(\d+)", anchor_file.stem)
        frame_index = int(match.group(1)) if match else (zero_idx + 1)
        depth_index = max(0, frame_index - 1)
        frame_w = frame_h = 0
        with ExitStack() as mmap_stack:
            parts: list[exr_io.ExrPart | exr_io.RawExrPart] = []
            for pname, pdir in ordered_passes:
                fpath = pdir / anchor_file.name
                if not fpath.is_file():
                    raise RuntimeError(
                        f"Missing aligned AOV frame {anchor_file.name} in pass {pname!r} ({pdir})"
                    )
                file_parts = exr_io.load_exr_parts_for_assembly(
                    fpath, target_compression=compression, mmap_stack=mmap_stack
                )
                for part in file_parts:
                    if len(file_parts) == 1:
                        part.name = pname
                    parts.append(part)
                    if frame_w == 0:
                        frame_w, frame_h = part.width, part.height

            if d_dir is not None:
                df = d_dir / f"{depth_index:08d}.exr"
                if not df.is_file():
                    raise RuntimeError(
                        f"Missing aligned depth EXR {df.name} for {anchor_file.name} in {d_dir}"
                    )
                raw_depth = exr_io.try_load_depth_part_raw(
                    df, target_compression=compression, mmap_stack=mmap_stack
                )
                if raw_depth is not None:
                    parts.append(raw_depth)
                else:
                    z = depth_exr.read_distances(df)
                    parts.append(
                        exr_io.ExrPart(
                            name="depth",
                            width=int(z.shape[1]),
                            height=int(z.shape[0]),
                            channels={"Z": z},
                            compression=compression,
                            string_attrs={"dollyAovPass": "depth", "dollyColorSpace": "data_linear"},
                            write_rec709=False,
                        )
                    )

            if not parts:
                return 0, 0, []
            pnames = [p.name for p in parts]
            exr_io.write_multipart_exr(out_dir / anchor_file.name, parts, fsync=False)
            parts.clear()
        return frame_w, frame_h, pnames

    written = 0
    part_names_final: list[str] = []
    width = height = 0
    workers = min(4, len(anchor_files), max(1, (os.cpu_count() or 2) // 2))
    if workers <= 1:
        for zero_idx, anchor_file in enumerate(anchor_files):
            fw, fh, pnames = _assemble_one_frame(zero_idx, anchor_file)
            if pnames:
                if not part_names_final:
                    part_names_final = pnames
                if width == 0:
                    width, height = fw, fh
                written += 1
    else:
        max_inflight = workers * 2
        with ThreadPoolExecutor(max_workers=workers, thread_name_prefix="dolly-mpexr") as pool:
            inflight: list = []
            try:
                for zero_idx, anchor_file in enumerate(anchor_files):
                    if cancelled():
                        raise InterruptedError("Multi-part EXR assembly cancelled.")
                    inflight.append(pool.submit(_assemble_one_frame, zero_idx, anchor_file))
                    if len(inflight) >= max_inflight:
                        fw, fh, pnames = inflight.pop(0).result()
                        if pnames:
                            if not part_names_final:
                                part_names_final = pnames
                            if width == 0:
                                width, height = fw, fh
                            written += 1
                for fut in inflight:
                    fw, fh, pnames = fut.result()
                    if pnames:
                        if not part_names_final:
                            part_names_final = pnames
                        if width == 0:
                            width, height = fw, fh
                        written += 1
            except BaseException:
                for fut in inflight:
                    fut.cancel()
                raise

    manifest = {
        "format": "deadlock-dolly-aov",
        "version": 1,
        "pass": "multipart",
        "parts": part_names_final,
        "width": width,
        "height": height,
        "frames_written": written,
        "compression": str(compression).lower(),
        "pattern": "frame_%06d.exr",
    }
    _atomic_write_json(out_dir / "aov_manifest.json", manifest)
    return manifest


class AovPassSession:
    """Journaled game-state transitions for multi-pass AOV capture.

    Implements the strict state-recovery discipline proven in
    ``dolly/MultiLayerMatteRecovery.tla``:
    - Records original ConVar/class/debug-view journals BEFORE mutating game state.
    - Guarantees prior pass state is restored before starting the next pass.
    - On restore failure, retains pending restore channels and raises an honest
      error so the caller can retry via Stop / restore.
    """

    def __init__(
        self,
        *,
        request,
        scene_classes_fn=None,
        reset_classes_fn=None,
        mark_classes_dirty_fn=None,
        restore_classes_fn=None,
    ):
        self._request = request
        self._scene_classes_fn = scene_classes_fn
        self._reset_classes_fn = reset_classes_fn
        self._mark_classes_dirty_fn = mark_classes_dirty_fn
        self._restore_classes_fn = restore_classes_fn
        self.debug_journal: bool = False
        self.hidden_classes: set[str] = set()
        self.cvar_journal: dict[str, tuple[str, bool]] = {}  # name -> (orig_value_str, is_bool_like)
        self.cheats_owned: bool = False
        self.render_scale_pinned: bool = False
        self.pending_restores: set[str] = set()
        self.active_pass: str | None = None

    def has_pending_state(self) -> bool:
        return bool(
            self.debug_journal
            or self.hidden_classes
            or self.cvar_journal
            or self.cheats_owned
            or self.pending_restores
            or self.active_pass is not None
        )

    def _read_cvar_raw(self, name: str) -> str | None:
        try:
            output = str(self._request(name) or "")
        except Exception:
            return None
        stripped = output.strip()
        if not stripped or stripped == '""':
            return None
        try:
            val = read_cvar_value(name, output)
            return format_cvar_value(val)
        except (ValueError, TypeError):
            lower = stripped.lower()
            if f"{name.lower()} = true" in lower:
                return "1"
            if f"{name.lower()} = false" in lower:
                return "0"
            return None

    def _ensure_cheats(self) -> None:
        if self.cheats_owned:
            return
        cur = self._read_cvar_raw("sv_cheats")
        if cur in ("1", "1.0"):
            return
        self._request("sv_cheats 1")
        self.cheats_owned = True

    def _journal_and_set_cvars(self, specs: Sequence[tuple[str, str, bool]]) -> dict[str, str]:
        applied: dict[str, str] = {}
        needs_cheats = any(need for _n, _v, need in specs)
        if needs_cheats:
            self._ensure_cheats()
        for name, target_value, _need_cheat in specs:
            if name not in self.cvar_journal:
                orig = self._read_cvar_raw(name)
                if orig is None:
                    continue
                self.cvar_journal[name] = (orig, False)
            self._request(f"{name} {target_value}")
            applied[name] = target_value
        return applied

    def _hide_scene_classes(self, class_names: Sequence[str]) -> list[str]:
        if self._scene_classes_fn is None:
            return []
        available = set(self._scene_classes_fn())
        targets = [c for c in class_names if c in available]
        if not targets:
            return []
        # Record hidden classes BEFORE mutating game state (DirtyClassesNeverUncached).
        self.hidden_classes.update(targets)
        if self._mark_classes_dirty_fn is not None:
            self._mark_classes_dirty_fn(targets)
        for name in targets:
            self._request(f"sc_setclassflags {name} 8")
        return targets

    def pin_render_scale(self) -> None:
        """Record render-scale pinning before entering any AOV pass."""
        self.render_scale_pinned = True

    def begin_normal_ws(self) -> None:
        if not self.render_scale_pinned:
            raise RuntimeError("AOV passes require render scale pinned to 100% before capture.")
        if self.active_pass is not None:
            self.restore_all()
        self._ensure_cheats()
        # Journal BEFORE sending mat_debug NORMAL_WS (DebugViewRestoredOrJournaled).
        self.debug_journal = True
        self.active_pass = "normal_ws"
        self._request("mat_debug NORMAL_WS")

    def begin_emission(self) -> dict[str, Any]:
        if not self.render_scale_pinned:
            raise RuntimeError("AOV passes require render scale pinned to 100% before capture.")
        if self.active_pass is not None:
            self.restore_all()
        self.active_pass = "emission"
        hidden = self._hide_scene_classes(EMISSION_HIDE_CLASSES)
        cvars = self._journal_and_set_cvars([(name, "0", True) for name in EMISSION_INDIRECT_CVARS])
        return {"hidden_classes": hidden, "cvars": cvars}

    def begin_unshadowed(self, *, include_ao: bool = False) -> dict[str, Any]:
        if not self.render_scale_pinned:
            raise RuntimeError("AOV passes require render scale pinned to 100% before capture.")
        if self.active_pass is not None:
            self.restore_all()
        self.active_pass = "unshadowed"
        specs = list(SHADOW_CVARS)
        if include_ao:
            specs.extend(SHADOW_AO_CVARS)
        cvars = self._journal_and_set_cvars(specs)
        hidden = self._hide_scene_classes(SHADOW_HIDE_CLASSES)
        return {"cvars": cvars, "hidden_classes": hidden}

    def restore_all(self, *, release_render_scale: bool = False) -> None:
        """Attempt restoration of every active journal; retain failures in ``pending_restores``."""
        errors: list[str] = []

        if self.debug_journal:
            try:
                self._request("mat_debug NONE")
                self.debug_journal = False
                self.pending_restores.discard("debug_view")
            except Exception as exc:  # noqa: BLE001 - continue restoring other journals
                self.pending_restores.add("debug_view")
                errors.append(f"debug_view ({exc})")

        if self.hidden_classes:
            if self._restore_classes_fn is not None:
                try:
                    remaining, class_errors = self._restore_classes_fn(sorted(self.hidden_classes))
                    self.hidden_classes = set(remaining)
                    if self.hidden_classes or class_errors:
                        self.pending_restores.add("classes")
                        errors.append("classes (" + ", ".join(class_errors or sorted(self.hidden_classes)) + ")")
                    else:
                        self.pending_restores.discard("classes")
                except Exception as exc:  # noqa: BLE001
                    self.pending_restores.add("classes")
                    errors.append(f"classes ({exc})")
            elif self._reset_classes_fn is not None:
                try:
                    self._reset_classes_fn()
                    self.hidden_classes.clear()
                    self.pending_restores.discard("classes")
                except Exception as exc:  # noqa: BLE001
                    self.pending_restores.add("classes")
                    errors.append(f"classes ({exc})")
            else:
                failed_classes: set[str] = set()
                for name in sorted(self.hidden_classes):
                    try:
                        self._request(f"sc_setclassflags {name} 0")
                    except Exception as exc:  # noqa: BLE001
                        failed_classes.add(name)
                        errors.append(f"classes:{name} ({exc})")
                self.hidden_classes = failed_classes
                if failed_classes:
                    self.pending_restores.add("classes")
                else:
                    self.pending_restores.discard("classes")

        if self.cvar_journal:
            failed_cvars: dict[str, tuple[str, bool]] = {}
            for name, (orig, flag) in list(self.cvar_journal.items()):
                try:
                    self._request(f"{name} {orig}")
                except Exception as exc:  # noqa: BLE001
                    failed_cvars[name] = (orig, flag)
                    errors.append(f"{name} ({exc})")
            self.cvar_journal = failed_cvars
            if failed_cvars:
                self.pending_restores.add("shadows")
            else:
                self.pending_restores.discard("shadows")

        if self.cheats_owned and not self.cvar_journal and not self.debug_journal:
            try:
                self._request("sv_cheats 0")
                self.cheats_owned = False
            except Exception as exc:  # noqa: BLE001
                self.pending_restores.add("shadows")
                errors.append(f"sv_cheats ({exc})")

        self.active_pass = None
        if release_render_scale:
            self.render_scale_pinned = False

        if errors:
            raise RuntimeError("AOV pass restoration remains pending: " + "; ".join(errors))


def finalize_take_aovs(
    take_folder: str | Path,
    profile: AovProfile,
    *,
    log=None,
    cancelled=lambda: False,
) -> dict[str, Any]:
    """Run post-capture AOV derivation, preflight checks, and optional multi-part packing."""
    folder = Path(take_folder)
    aov_root = folder / "aov"
    summary: dict[str, Any] = {"passes": {}, "warnings": []}
    if not profile.any_enabled():
        return summary

    def _emit(msg: str) -> None:
        if callable(log):
            log(msg)

    # 1. Zero-pass geometric world normals from depth EXR + camera.json
    if profile.normal_mode == "depth_geometric":
        depth_dir = folder / "depth" / "exr"
        cam_path = folder / "depth" / "camera.json"
        if depth_dir.is_dir() and cam_path.is_file():
            manifest = aov_normals.reconstruct_depth_normal_sequence(
                depth_dir,
                cam_path,
                aov_root / "normal_depth",
                compression=profile.compression,
                cancelled=cancelled,
            )
            summary["passes"]["normal_depth"] = manifest
            _emit(f"AOV Depth Normals (0-pass): wrote {manifest['frames_written']} EXR frames.")

    # 2. Emission static-lightmap residual preflight inspection
    emission_dir = aov_root / "emission"
    emission_residual_detected = False
    if profile.emission and emission_dir.is_dir():
        em_frames = sorted(emission_dir.glob("frame_*.exr"))
        if em_frames:
            first_em = exr_io.read_exr(em_frames[0])
            preflight = analyze_emission_residual(_part_rgb32(first_em))
            emission_residual_detected = bool(preflight["residual_detected"])
            summary["passes"]["emission_preflight"] = preflight
            if emission_residual_detected:
                summary["warnings"].append(preflight["warning"])
                _emit("AOV Emission warning: " + preflight["warning"])
            mpath = emission_dir / "aov_manifest.json"
            try:
                mdata = json.loads(mpath.read_text(encoding="utf-8")) if mpath.is_file() else {}
                if isinstance(mdata, dict):
                    mdata["residual_preflight"] = preflight
                    _atomic_write_json(mpath, mdata)
            except (OSError, ValueError):
                pass

    # 3. Dynamic Shadows-Only Multiply ratio from Beauty HDR + Unshadowed (+ pure Emission)
    if profile.shadows:
        beauty_dir = aov_root / "beauty_hdr"
        unsh_dir = aov_root / "unshadowed"
        if beauty_dir.is_dir() and unsh_dir.is_dir():
            use_em_dir = (
                emission_dir
                if (profile.emission and emission_dir.is_dir() and not emission_residual_detected)
                else None
            )
            manifest = generate_shadow_exr_sequence(
                beauty_dir,
                unsh_dir,
                aov_root / "shadows",
                emission_dir=use_em_dir,
                include_ao=profile.include_ao_in_shadows,
                compression=profile.compression,
                cancelled=cancelled,
            )
            summary["passes"]["shadows"] = manifest
            _emit(f"AOV Dynamic Shadows: wrote {manifest['frames_written']} EXR frames ({manifest['shadow_scope']}).")

    # 4. Optional OpenEXR 2.0 Multi-Part assembly
    if profile.multipart:
        part_map: dict[str, Path] = {}
        for pname, subdir in (
            ("beauty", aov_root / "beauty_hdr"),
            ("players", aov_root / "players_hdr"),
            ("normal", aov_root / ("normal_ws" if profile.normal_mode == "normal_ws" else "normal_depth")),
            ("emission", aov_root / "emission"),
            ("shadows", aov_root / "shadows"),
            ("cryptomatte", aov_root / "cryptomatte"),
        ):
            if subdir.is_dir() and any(subdir.glob("frame_*.exr")):
                part_map[pname] = subdir
        if part_map:
            depth_dir = folder / "depth" / "exr"
            manifest = assemble_multipart_exr_sequence(
                part_map,
                aov_root / "aov_multipart",
                depth_exr_dir=depth_dir if depth_dir.is_dir() else None,
                compression=profile.compression,
                cancelled=cancelled,
            )
            summary["passes"]["multipart"] = manifest
            _emit(f"AOV Multi-Part EXR: packed {len(manifest['parts'])} parts across {manifest['frames_written']} frames.")

    # 5. Remove temporary dummy companion videos created only to drive AOV sub-passes.
    for subpass in ("normal_ws", "emission", "unshadowed"):
        sub_dir = aov_root / subpass
        if not sub_dir.is_dir():
            continue
        for ext in (".mp4", ".mkv", ".mov"):
            for candidate in (sub_dir / (subpass + ext), sub_dir / (subpass + ext + ".shot.json")):
                if candidate.is_file() and not candidate.is_symlink():
                    try:
                        candidate.unlink()
                    except OSError:
                        pass

    return summary
